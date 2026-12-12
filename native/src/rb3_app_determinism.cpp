// rb3-app deterministic walk (lane detwalk, 2026-11-23). Native only, opt-in.
//
// RB3_APP_DETERMINISTIC=1 makes two runs of one rb3-app binary on one input
// script reach the same state at every frame, so a walk can A/B two builds
// frame by frame. Unset (the default), every hook below passes straight
// through to the real call and the run is what it was before this file.
//
// Three inputs are fixed; nothing in src/ is changed:
//   1. The RNG seed. Retail SystemInit seeds the game RNG from the clock
//      (`SeedRand(time.wMilliseconds)`, os/System.cpp; SeedRand is Rand.cpp's
//      Rand::sRand.Seed). -Wl,--wrap=_Z8SeedRandi routes that one call here,
//      which seeds with RB3_APP_SEED (default 0, a value wMilliseconds can
//      take) instead. Every later draw (shell music loop, FileMergerOrganizer,
//      song_select's pick) is the game's own Rand::sRand path, unchanged.
//   2. The clock. Every native Timer reads __mftb() (os/Timer.h), which is
//      std::chrono::steady_clock::now(); so does the game's song clock
//      (Game::Poll's mTime in realtime mode), LoadMgr::CheckSplit's per-frame
//      load budget and UIManager's timer. -Wl,--wrap of steady_clock::now
//      routes every call in the link here. On the main thread it returns a
//      virtual clock: frame N starts at kBaseNs + N * kFrameNs (1/30 s, the
//      step headless TaskMgr::Poll and UIManager::Poll already use; since lane
//      framerate 1/60 s, retail's rate, see RB3AppHz), and each
//      call advances it by kTickNs (1 us, __mftb's resolution) so a loop that
//      waits on a timer still ends. A frame that consumes more than kFrameNs
//      of ticks pushes the next frame's start later (the clock never goes
//      backwards). Other threads keep the real clock: their timed waits
//      (condition_variable deadlines) must stay real.
//   3. ThreadCall's worker. native/src/platform/ThreadCall_Native.cpp runs
//      each queued job (DTA loads and the like) on a pthread and delivers its
//      done callback at the first ThreadCallPoll after it finishes, so the
//      frame a job lands on depends on scheduling. With the flag set, the
//      --wrap'ed ThreadCall/ThreadCallPoll keep their own 12-slot queue (the
//      real one's size) and run the job on the main thread: a poll first
//      delivers the done callback of the job started at the previous poll,
//      then starts the next queued job. That is the threaded path's shortest
//      latency (start released at poll k, done seen at poll k+1), made fixed.
//      The real worker is still created and simply never released.
//
// Per frame, at the SystemPoll wrapper (main_app.cpp), it prints
//   rb3-app-det: frame N state XXXXXXXX chain XXXXXXXXXXXXXXXX rand A/B seconds S beat B ui U screen S1 transition S2
// where state hashes the RNG object's bytes, the three TaskMgr clocks and the
// screen names, and chain folds every earlier frame's state in. Two runs are
// identical iff their rb3-app-det lines are (wall-clock lines such as
// `world_poll took` and the `(%.2f s)` suffixes are not part of the record).
// Record: docs/decomp/DETWALK_DETERMINISTIC_RB3APP_WALK_2026-11-23.md.
//
// Scoring walk (lane scorewalk, 2026-11-23). RB3_APP_AUTOPLAY=1 turns on the
// game's own autoplay for every local band user: each frame, before the poll,
// it sets BandUser::mAutoplay (the `autoplay` sync property). Retail
// GemPlayer::Start (0x826BC460) reads that byte (`lbz r4,0x7c(mUser)`) and
// passes it to SetAutoplay for a local player, so the beatmatcher hits the
// chart and the real scoring path (score, streak, multiplier, overdrive
// phrases, stars, crowd) runs. Nothing else is forced. With the walk flag
// also set, every frame inside a Game appends to its rb3-app-det line
//   band acc A stars T mult M score .. p<i> track T en E auto <0|1> energy E deploy D
//   long L score S hit H miss M streak K stars F crowd C ...
// and folds the same values into `state`; outside a Game the line is as before.
// Record: docs/decomp/SCOREWALK_DETERMINISTIC_SCORING_WALK_2026-11-23.md.
//
// Band walk (lane bandwalk, 2026-11-23). With RB3_APP_EXTRA_PADS naming extra
// pads (rb3_app_joypad.cpp), the line and `state` also carry the band's shared
// state (bmult, bonus, crowd ratings, the unison CommonPhraseCapturer), each
// player's unison / overdrive phrase and deploy counts, every overshell slot's
// state and every local band user's part / controller / difficulty, so a
// multi-player walk is hashed per player and per band. Without extra pads the
// line is byte-for-byte the scorewalk one.
// Record: docs/decomp/BANDWALK_MULTIPLAYER_SCORING_WALK_2026-11-23.md.
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#ifdef __APPLE__
#include <dlfcn.h>
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif
#include "math/Rand.h"
#include "os/ThreadCall.h"
#include "obj/Task.h"
#include "game/Band.h"
#include "game/BandUser.h"
#include "game/BandUserMgr.h"
#include "game/Game.h"
#include "game/Player.h"
#include "game/Scoring.h"
#include "game/VocalPlayer.h"
#include "game/GemPlayer.h"
#include "game/SongDB.h"
#include "beatmatch/BeatMatchController.h"
#include "ui/UI.h"
#include <string>
#include "ui/UIScreen.h"
#include "game/CommonPhraseCapturer.h"
#include "game/Stats.h"
#include "game/VocalPart.h"
#include "game/Singer.h"
#include "meta_band/MetaPerformer.h"
#include "meta_band/BandUI.h"
#include "meta_band/OvershellPanel.h"
#include "meta_band/OvershellSlot.h"
#include "meta_band/OvershellSlotState.h"
#include "bandobj/BandWardrobe.h"
#include "bandobj/BandCharacter.h"
#include "rndobj/Mesh.h"
#include "rndobj/Group.h"

int RB3AppExtraPadCount(); // rb3_app_joypad.cpp (RB3_APP_EXTRA_PADS)

// The loop's frame rate (lane framerate, 2026-11-23). Retail paces App::RunWithoutDebugging
// with the GPU: system default.dta `(rnd (sync 1))` (no TU5 dtb overrides it or sends
// `set_sync`), Rnd::PreInit reads it and DxRnd::SetSync (0x8273B108) sets
// D3DRS_PRESENTINTERVAL 1, and DxRnd::Present (0x82739830) waits for that interval before
// each swap: one frame per 60 Hz refresh at most. JoypadPoll runs once per frame
// (SystemPoll 0x82510270), so every per-poll count in the game (the tilt filter's
// `num_frames 12`, UIComponent's `select_frames 15`) is a count of 60 Hz frames.
// Decided once, at the first call (main's first line), and printed:
//   RB3_APP_HZ=N        N frames a second (N > 0): a deterministic walk's virtual frame
//                       is 1/N s, a normal launch sleeps to N frames a second
//                       (main_app.cpp), and the UI / task clocks read their Timers.
//   RB3_APP_HZ=legacy   (or 0) the loop as it was before this lane: virtual frame 1/30 s,
//                       unpaced, MILO_HEADLESS fixed-step UI and task clocks. Returns 0.
//   unset: 60, retail's rate, for a normal launch and a harness run alike (MILO_INPUT_SCRIPT,
//                       RB3_APP_DETERMINISTIC or RB3_APP_JOYPAD_GATE set; since 2026-11-24,
//                       once both sessions' walk suites counted 60 Hz frames; before that a
//                       harness run defaulted to legacy). A walk script written in 30 Hz
//                       frames needs RB3_APP_HZ=legacy, or tools/rb3_app_walks/hz60.py.
int RB3AppHz() { // ring: native-real
    static int hz = -1;
    if (hz < 0) {
        const char *e = getenv("RB3_APP_HZ");
        const char *why;
        if (e && *e) {
            hz = !strcmp(e, "legacy") || atoi(e) < 0 ? 0 : atoi(e);
            why = "RB3_APP_HZ";
        } else {
            auto set = [](const char *n) {
                const char *v = getenv(n);
                return v && *v && strcmp(v, "0") != 0;
            };
            const char *s = getenv("MILO_INPUT_SCRIPT");
            bool harness = (s && *s) || set("RB3_APP_DETERMINISTIC") || set("RB3_APP_JOYPAD_GATE");
            hz = 60;
            why = harness ? "harness default since 2026-11-24, retail's rate; a 30 Hz-frame "
                            "walk script needs RB3_APP_HZ=legacy"
                          : "default: retail's rnd sync 1, one frame per 60 Hz vsync";
        }
        if (hz > 0)
            printf("rb3-app: frame rate %d Hz, UI/task clocks from Timer (%s)\n", hz, why);
        else
            printf("rb3-app: frame rate legacy 30 Hz, fixed-step UI/task clocks (%s)\n", why);
        fflush(stdout);
    }
    return hz;
}
bool RB3AppDeterministic(); // below

namespace {
const int64_t kBaseNs = 1000000000000LL; // 1000 s: __mftb's 32-bit us counter stays far from wrap
// One virtual frame: 1 / RB3AppHz() s (lane framerate: 1/60 s, retail's vsync rate, by
// default; 1/30 s under RB3_APP_HZ=legacy, the pre-framerate step).
int64_t kFrameNs = 33333333;
const int64_t kTickNs = 1000; // 1 us per main-thread clock read

bool gDet = false;
bool gAutoplay = false;
bool gBandWalk = false; // RB3_APP_EXTRA_PADS names at least one extra pad
// RB3_APP_DET_OD=1 (lane deploywalk): the overdrive state of every player and the
// band -- phrases, deploy count, failed-deploy flag, the player's and band's
// multipliers, saves -- in the det line, with or without extra pads. Off, the line
// is byte-for-byte the earlier walks'.
bool gOdWalk = false;
// RB3_APP_DET_SCORE=1 (lane codawalk): the in-song bonus state of every gem
// player and the band -- solo (GemPlayer's solo start tick / in-solo / solo-data
// read / disabled-in-solo flags, Stats' solo bonus, percentage and best-solo
// count), big rock ending (in coda, finished, blown, GemPlayer::mCodaPoints,
// Stats' coda points; Band's coda-checked flag and result 1 won / 2 blown) and
// whammy (GemPlayer's whammy-active flag, the controller's GetWhammyBar). Plus
// one `rb3-app-det: song coda tick` line whenever the song's coda start changes.
// Off, the line is byte-for-byte the earlier walks'.
bool gScoreWalk = false;
// RB3_APP_DET_HARM=1 (lane harmwalk): the vocal player's harmony state in the det
// line -- whether harmonies are on (MetaPerformer::IsNowUsingVocalHarmony, the
// user's preferred score type), each VocalPart's phrase index / phrase score / cap
// / rank / spotlight phrase id / scoring flag, each Singer's autoplay part and
// assigned part, and the Stats harmony counters (mHarmony, double / triple
// harmony hit / count, the per-part percentages). Off, the line is unchanged.
bool gHarmWalk = false;
// RB3_APP_AUTODEPLOY=1 (lane deploywalk): stand-in for the guitarist's tilt /
// Select. Retail ignores the mercury switch while the beatmatcher autoplays
// (BeatMatcher::ForceMercurySwitch 0x82791490 and MercurySwitch 0x827913D8 both
// test mAutoplay, `lbz 0xb1` + `bne`), so an autoplayed gem player never deploys
// from input. With this set, every frame each local autoplayed GemPlayer that
// CanDeployOverdrive() is sent `deploy_if_possible` -- Player's own handler
// (DeployBandEnergyIfPossible(false)), the message retail Game::OnMsg(ButtonDownMsg)
// sends every player for its R2 action -- so the deploy, the band multiplier,
// the drain and saves all run through retail code. Vocal players are left to
// input (Select in a freestyle section, VocalPlayer::OnMsg), which autoplay does
// not block.
bool gAutoDeploy = false;
// RB3_APP_AUTOPLAY_SKIP=<pad digits>, e.g. "3": local users on those pads are not
// autoplayed, so they miss, fail and become saveable (band saves).
const char *gAutoplaySkip = "";
pthread_t gMainThread;
int64_t gVirtNs = kBaseNs; // main thread only
uint64_t gChain = 0xcbf29ce484222325ULL;

uint64_t Fnv(uint64_t h, const void *p, size_t n) {
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

const char *Name(const UIScreen *s) {
    if (!s) return "(none)";
    const char *n = s->Name();
    return n && *n ? n : "(unnamed)";
}

// RB3_APP_AUTOPLAY: set the retail autoplay byte on every local band user.
void ArmAutoplay() {
    if (!gAutoplay || !TheBandUserMgr) return;
    std::vector<BandUser *> &users = TheBandUserMgr->GetBandUsers();
    for (size_t i = 0; i < users.size(); i++) {
        BandUser *u = users[i];
        if (!u || !u->IsLocal() || u->mAutoplay) continue;
        if (*gAutoplaySkip && u->GetLocalUser()) {
            char pad = (char)('0' + u->GetLocalUser()->GetPadNum());
            if (strchr(gAutoplaySkip, pad)) continue;
        }
        u->SetAutoplay(true);
    }
}

// RB3_APP_AUTODEPLOY: see gAutoDeploy.
void AutoDeploy(int frame) {
    if (!gAutoDeploy || !TheGame) return;
    std::vector<Player *> &players = TheGame->GetActivePlayers();
    for (size_t i = 0; i < players.size(); i++) {
        Player *p = players[i];
        if (!p || !p->IsLocal() || !p->IsAutoplay() || !dynamic_cast<GemPlayer *>(p)) continue;
        if (!p->CanDeployOverdrive()) continue;
        static Message deploy("deploy_if_possible");
        float before = p->GetBandEnergy();
        p->Handle(deploy, true);
        printf("rb3-app-det: autodeploy frame %d p%d track %d energy %.4f -> deploying %d\n",
               frame, (int)i, (int)p->GetTrackType(), before, p->IsDeployingBandEnergy());
    }
}

// RB3_APP_HEAPSNAP (lane leaks, 2026-11-23): a heap snapshot a fixed number of
// frames after each entry into a named screen. Value "1" means
// coop_endgame_screen; otherwise one screen name. RB3_APP_HEAPSNAP_DELAY frames
// (default 100) after the entry it prints `rb3-app-heap: snap K frame N ...`
// with glibc mallinfo2 and, in an ASan build, the sanitizer's live-heap byte
// count. RB3_APP_HEAPSNAP_PROFILE=1 adds ASan's live-heap profile (every
// allocation stack, largest first) and RB3_APP_HEAPSNAP_LSAN=1 a recoverable
// LeakSanitizer check. rb3-app ends with _exit, so LSan's own at-exit check
// never runs; this is the only leak check it gets. Independent of
// RB3_APP_DETERMINISTIC; unset, HeapSnapFrame returns at its first test.
#ifndef __APPLE__
extern "C" size_t __sanitizer_get_current_allocated_bytes() __attribute__((weak));
extern "C" void __sanitizer_print_memory_profile(size_t, size_t) __attribute__((weak));
extern "C" int __lsan_do_recoverable_leak_check() __attribute__((weak));
#endif

int gSnapMode = -1; // -1 unread, 0 off, 1 on
std::string gSnapScreen;
int gSnapDelay = 100;
bool gSnapProfile = false, gSnapLsan = false;
bool gSnapWasIn = false;
int gSnapAt = -1, gSnapCount = 0;

void HeapSnapFrame(int frame, const char *curName) {
    if (gSnapMode < 0) {
        const char *v = getenv("RB3_APP_HEAPSNAP");
        gSnapMode = v && *v && strcmp(v, "0") != 0;
        if (!gSnapMode) return;
        gSnapScreen = strcmp(v, "1") == 0 ? "coop_endgame_screen" : v;
        const char *d = getenv("RB3_APP_HEAPSNAP_DELAY");
        if (d && *d) gSnapDelay = atoi(d);
        const char *pr = getenv("RB3_APP_HEAPSNAP_PROFILE");
        gSnapProfile = pr && *pr && strcmp(pr, "0") != 0;
        const char *ls = getenv("RB3_APP_HEAPSNAP_LSAN");
        gSnapLsan = ls && *ls && strcmp(ls, "0") != 0;
    }
    if (!gSnapMode) return;
    bool in = gSnapScreen == curName;
    if (in && !gSnapWasIn) gSnapAt = frame + gSnapDelay;
    gSnapWasIn = in;
    if (frame != gSnapAt) return;
    gSnapCount++;
#ifdef __APPLE__
    static const auto currentAllocatedBytes = reinterpret_cast<size_t (*)()>(
        dlsym(RTLD_DEFAULT, "__sanitizer_get_current_allocated_bytes"));
    static const auto printMemoryProfile = reinterpret_cast<void (*)(size_t, size_t)>(
        dlsym(RTLD_DEFAULT, "__sanitizer_print_memory_profile"));
    static const auto recoverableLeakCheck = reinterpret_cast<int (*)()>(
        dlsym(RTLD_DEFAULT, "__lsan_do_recoverable_leak_check"));
#else
    const auto currentAllocatedBytes = __sanitizer_get_current_allocated_bytes;
    const auto printMemoryProfile = __sanitizer_print_memory_profile;
    const auto recoverableLeakCheck = __lsan_do_recoverable_leak_check;
#endif
    size_t asan = currentAllocatedBytes ? currentAllocatedBytes() : 0;
#ifdef __APPLE__
    malloc_statistics_t stats{};
    malloc_zone_statistics(nullptr, &stats);
    printf("rb3-app-heap: snap %d frame %d screen %s arena %zu inuse %zu asan_live %zu\n",
           gSnapCount, frame, curName, stats.size_allocated, stats.size_in_use, asan);
#elif defined(__EMSCRIPTEN__)
    // emscripten's dlmalloc has the old int-field mallinfo, not glibc's mallinfo2.
    struct mallinfo mi0 = mallinfo();
    printf("rb3-app-heap: snap %d frame %d screen %s arena %zu inuse %zu free %zu asan_live %zu\n",
           gSnapCount, frame, curName, (size_t)mi0.arena, (size_t)mi0.uordblks, (size_t)mi0.fordblks,
           asan);
#else
    struct mallinfo2 mi = mallinfo2();
    printf("rb3-app-heap: snap %d frame %d screen %s arena %zu inuse %zu mmap %zu mmapn %zu free %zu "
           "asan_live %zu\n",
           gSnapCount, frame, curName, mi.arena, mi.uordblks, mi.hblkhd, mi.hblks, mi.fordblks, asan);
#endif
    fflush(stdout);
    if (gSnapProfile && printMemoryProfile) {
        fprintf(stderr, "rb3-app-heap: profile %d begin\n", gSnapCount);
        printMemoryProfile(100, 1000000);
        fprintf(stderr, "rb3-app-heap: profile %d end\n", gSnapCount);
    }
    if (gSnapLsan && recoverableLeakCheck) {
        fprintf(stderr, "rb3-app-heap: lsan %d begin\n", gSnapCount);
        int r = recoverableLeakCheck();
        fprintf(stderr, "rb3-app-heap: lsan %d end leaks=%d\n", gSnapCount, r);
    }
    fflush(stderr);
}

void AddPerf(uint64_t &h, std::string &out, const Performer *p, bool withStars) {
    const Stats &st = p->GetStats();
    int score = (int)p->mScore;
    int hit = st.GetHitCount(), miss = st.GetMissCount();
    int streak = st.GetCurrentStreak();
    float crowd = p->Crowd() ? p->Crowd()->GetValue() : -1.0f;
    // Scoring::GetNumStarsFloat asserts its thresholds are non-empty before it
    // returns 0 for a zero score, and during the song load they are still empty:
    // ask only once there is a score, so the record never trips the assert.
    float stars = !withStars || !TheScoring ? -1.0f : score ? p->GetNumStarsFloat() : 0.0f;
    h = Fnv(h, &score, sizeof score);
    h = Fnv(h, &hit, sizeof hit);
    h = Fnv(h, &miss, sizeof miss);
    h = Fnv(h, &streak, sizeof streak);
    h = Fnv(h, &crowd, sizeof crowd);
    h = Fnv(h, &stars, sizeof stars);
    char buf[160];
    snprintf(buf, sizeof buf, " score %d hit %d miss %d streak %d stars %.4f crowd %.4f", score, hit,
             miss, streak, stars, crowd);
    out += buf;
}

// Band and per-player scoring state while a Game exists ("" otherwise).
std::string ScoreState(uint64_t &h) {
    std::string out;
    if (!TheGame) return out;
    Band *band = TheGame->GetBand();
    if (band) {
        int acc = band->AccumulatedScore();
        float total = band->GetTotalStars();
        int mult = band->EnergyMultiplier();
        bool multOn = band->IsMultiplierActive();
        h = Fnv(h, &acc, sizeof acc);
        h = Fnv(h, &total, sizeof total);
        h = Fnv(h, &mult, sizeof mult);
        h = Fnv(h, &multOn, sizeof multOn);
        char buf[96];
        snprintf(buf, sizeof buf, " band acc %d stars %.4f mult %d%s", acc, total, mult,
                 multOn ? "" : "(off)");
        out += buf;
        if (Performer *bp = band->GetBand()) AddPerf(h, out, bp, true);
        if (gScoreWalk) {
            int c[2] = {(int)band->unk40, band->unk44};
            h = Fnv(h, c, sizeof c);
            snprintf(buf, sizeof buf, " bcoda %d/%d", c[0], c[1]);
            out += buf;
            static int sCodaTick = -2;
            int ct = TheSongDB ? TheSongDB->GetCodaStartTick() : -3;
            if (ct != sCodaTick) {
                sCodaTick = ct;
                printf("rb3-app-det: song coda tick %d\n", ct);
            }
        }
        if (gBandWalk || gOdWalk) {
            // Band walk (RB3_APP_EXTRA_PADS): the band's shared overdrive /
            // unison state too -- multiplier and bonus level (Band::Poll's
            // deploy sum), the crowd ratings, and the CommonPhraseCapturer
            // (unison phrases across tracks).
            int v[4] = {band->mMultiplier, band->mMaxMultiplier, band->mBonusLevel,
                        band->mMaxBonusLevel};
            h = Fnv(h, v, sizeof v);
            snprintf(buf, sizeof buf, " bmult %d/%d bonus %d/%d crowds", v[0], v[1], v[2], v[3]);
            out += buf;
            for (size_t i = 0; i < band->mCrowdRatings.size(); i++) {
                float c = band->mCrowdRatings[i];
                h = Fnv(h, &c, sizeof c);
                snprintf(buf, sizeof buf, "%s%.4f", i ? "/" : " ", c);
                out += buf;
            }
            if (CommonPhraseCapturer *cp = band->mCommonPhraseCapturer) {
                int u[5] = {cp->mDisabledTracks, cp->mFinishedTracks, cp->mInUnisonPhrase,
                            cp->mLastStartedPhraseID, (int)cp->mPhraseStates.size()};
                h = Fnv(h, u, sizeof u);
                if (!cp->mPhraseStates.empty())
                    h = Fnv(h, &cp->mPhraseStates[0],
                            cp->mPhraseStates.size() * sizeof cp->mPhraseStates[0]);
                snprintf(buf, sizeof buf, " unison dis %x fin %x in %d last %d phrases %d", u[0],
                         u[1], u[2], u[3], u[4]);
                out += buf;
            }
        }
    }
    std::vector<Player *> &players = TheGame->GetActivePlayers();
    for (size_t i = 0; i < players.size(); i++) {
        Player *p = players[i];
        if (!p) continue;
        int track = (int)p->GetTrackType();
        bool autoOn = p->IsAutoplay();
        float energy = p->GetBandEnergy();
        bool deploy = p->IsDeployingBandEnergy();
        int longest = p->GetStats().GetLongestStreak();
        int enabled = (int)p->GetEnabledState();
        h = Fnv(h, &enabled, sizeof enabled);
        h = Fnv(h, &track, sizeof track);
        h = Fnv(h, &autoOn, sizeof autoOn);
        h = Fnv(h, &energy, sizeof energy);
        h = Fnv(h, &deploy, sizeof deploy);
        h = Fnv(h, &longest, sizeof longest);
        char buf[192];
        snprintf(buf, sizeof buf, " p%d track %d en %d auto %d energy %.4f deploy %d long %d",
                 (int)i, track, enabled, autoOn, energy, deploy, longest);
        out += buf;
        if (VocalPlayer *vp = dynamic_cast<VocalPlayer *>(p)) {
            // Vocal-only: whether Poll has a track to run (VocalPlayer::Poll returns
            // early without one), and the singer / part counts it scores over.
            int vt = vp->mTrack != nullptr, ns = (int)vp->mSingers.size(),
                np = (int)vp->mVocalParts.size(), se = vp->mScoringEnabled;
            h = Fnv(h, &vt, sizeof vt);
            h = Fnv(h, &ns, sizeof ns);
            h = Fnv(h, &np, sizeof np);
            h = Fnv(h, &se, sizeof se);
            snprintf(buf, sizeof buf, " vtrack %d singers %d parts %d scoring %d", vt, ns, np, se);
            out += buf;
            if (gHarmWalk) {
                MetaPerformer *mp = MetaPerformer::Current();
                int hv[2] = {mp ? (int)mp->IsNowUsingVocalHarmony() : -1,
                             vp->GetUser() ? (int)vp->GetUser()->GetPreferredScoreType() : -1};
                h = Fnv(h, hv, sizeof hv);
                snprintf(buf, sizeof buf, " harm %d pst %d", hv[0], hv[1]);
                out += buf;
                static const void *sListed = nullptr;
                static size_t sListedW = 0;
                size_t wsz = 0;
                for (int k = 0; k < np; k++)
                    if (vp->mVocalParts[k]) wsz += vp->mVocalParts[k]->mNoteWeights.size() + 1;
                if (sListed != vp || sListedW != wsz) {
                    // When a VocalPlayer's parts (re)load: each part's note list (notes,
                    // phrases, phrases holding notes, summed note weight), outside the hash.
                    sListed = vp;
                    sListedW = wsz;
                    for (int k = 0; k < np; k++) {
                        VocalPart *pt = vp->mVocalParts[k];
                        if (!pt || !pt->mVocalNoteList) continue;
                        VocalNoteList *nl = pt->mVocalNoteList;
                        int full = 0;
                        for (size_t q = 0; q < nl->mPhrases.size(); q++)
                            full += nl->mPhrases[q].unk10 != nl->mPhrases[q].unk14;
                        float w = 0;
                        for (size_t q = 0; q < pt->mNoteWeights.size(); q++) w += pt->mNoteWeights[q];
                        printf("rb3-app-det: vocal part %d notes %d phrases %d with-notes %d weights %d "
                               "sum %.2f\n",
                               k, (int)nl->mNotes.size(), (int)nl->mPhrases.size(), full,
                               (int)pt->mNoteWeights.size(), w);
                    }
                }
                for (int k = 0; k < np; k++) {
                    VocalPart *pt = vp->mVocalParts[k];
                    if (!pt) continue;
                    int pi[4] = {pt->mVocalNoteList && pt->mThisPhrase ? pt->CurrentPhraseIndex() : -1,
                                 pt->mPhraseRank, pt->mSpotlightPhraseID,
                                 (int)pt->mScoringEnabled};
                    float pf[2] = {pt->mPhraseScore, pt->mPhraseScoreMax};
                    h = Fnv(h, pi, sizeof pi);
                    h = Fnv(h, pf, sizeof pf);
                    snprintf(buf, sizeof buf, " vp%d ph %d sc %.1f/%.1f rk %d sp %d en %d", k, pi[0],
                             pf[0], pf[1], pi[1], pi[2], pi[3]);
                    out += buf;
                }
                for (int k = 0; k < ns; k++) {
                    Singer *sg = vp->mSingers[k];
                    if (!sg) continue;
                    int si[2] = {sg->GetAutoplayToPart(), sg->mFrameAssignedPart};
                    h = Fnv(h, si, sizeof si);
                    snprintf(buf, sizeof buf, " s%d ap %d as %d", k, si[0], si[1]);
                    out += buf;
                }
                const Stats &st = vp->GetStats();
                int hs[6] = {st.GetHarmony(), st.GetDoubleHarmonyHit(), st.GetDoubleHarmonyPhraseCount(),
                             st.GetTripleHarmonyHit(), st.GetTripleHarmonyPhraseCount(),
                             st.GetNumberOfVocalParts()};
                h = Fnv(h, hs, sizeof hs);
                snprintf(buf, sizeof buf, " hstat %d dbl %d/%d tri %d/%d vpc", hs[0], hs[1], hs[2],
                         hs[3], hs[4]);
                out += buf;
                for (int k = 0; k < hs[5]; k++) {
                    float f = st.GetVocalPartPercentage(k);
                    h = Fnv(h, &f, sizeof f);
                    snprintf(buf, sizeof buf, "%s%.4f", k ? "/" : " ", f);
                    out += buf;
                }
            }
        }
        if (gBandWalk || gOdWalk) {
            const Stats &st = p->GetStats();
            int o[5] = {st.GetUnisonPhrasesCompleted(), st.GetUnisonPhraseCount(),
                        st.GetOverdrivePhrasesCompleted(), st.GetOverdrivePhraseCount(),
                        st.GetDeployCount()};
            h = Fnv(h, o, sizeof o);
            snprintf(buf, sizeof buf, " uni %d/%d od %d/%d deploys %d", o[0], o[1], o[2], o[3], o[4]);
            out += buf;
        }
        if (gOdWalk) {
            // Player::GetMultiplier(true, ...): the player's own scoring multiplier
            // (streak x band overdrive multiplier) as AddPoints applies it; the
            // individual (streak) multiplier; Stats' failed-deploy flag and
            // players-saved count (Player::LocalDeployBandEnergy); the per-player
            // overdrive bookkeeping DeployOverdrive / StopDeployingOverdrive keep.
            const Stats &st = p->GetStats();
            int m1 = 0, m2 = 0, m3 = 0;
            int mult = p->GetMultiplier(true, m1, m2, m3);
            int ind = p->GetIndividualMultiplier();
            int q[7] = {mult, m1, m2, m3, ind, (int)st.GetFailedDeploy(), st.GetPlayersSaved()};
            h = Fnv(h, q, sizeof q);
            snprintf(buf, sizeof buf, " mult %d (%d,%d,%d) ind %d faildep %d saved %d", q[0], q[1],
                     q[2], q[3], q[4], q[5], q[6]);
            out += buf;
        }
        if (gScoreWalk) {
            if (GemPlayer *gp = dynamic_cast<GemPlayer *>(p)) {
                const Stats &st = gp->GetStats();
                int whammy = gp->mController ? (int)(gp->mController->GetWhammyBar() * -100.0f) : -1;
                int q[13] = {(int)gp->unk310, (int)gp->unk315, (int)gp->unk316, (int)gp->unk314,
                             (int)gp->mIsInCoda, (int)gp->mHasFinishedCoda, (int)gp->mHasBlownCoda,
                             gp->mCodaPoints, st.GetSolo(), st.GetSoloPercentage(),
                             st.GetCodaPoints(), (int)gp->unk348, whammy};
                h = Fnv(h, q, sizeof q);
                snprintf(buf, sizeof buf,
                         " solo %d/%d/%d/%d coda %d/%d/%d pts %d ssolo %d spct %d scoda %d whm %d/%d",
                         q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], q[8], q[9], q[10], q[11],
                         q[12]);
                out += buf;
            }
        }
        AddPerf(h, out, p, true);
    }
    return out;
}

// Band walk only: every local band user's part, controller, difficulty and
// overshell slot state, and each overshell slot's state, in and out of a Game,
// so a join through the overshell is in the record frame by frame.
std::string BandState(uint64_t &h) {
    std::string out;
    char buf[96];
    if (OvershellPanel *os = TheBandUI.GetOvershell()) {
        out += " os";
        for (size_t i = 0; i < os->mSlots.size(); i++) {
            OvershellSlot *sl = os->mSlots[i];
            int id = sl && sl->mState ? (int)sl->mState->GetStateID() : -1;
            h = Fnv(h, &id, sizeof id);
            snprintf(buf, sizeof buf, "%s%d", i ? "/" : " ", id);
            out += buf;
        }
    }
    if (TheBandUserMgr) {
        std::vector<BandUser *> &users = TheBandUserMgr->GetBandUsers();
        for (size_t i = 0; i < users.size(); i++) {
            BandUser *u = users[i];
            if (!u || !u->IsLocal()) continue;
            int v[5] = {(int)u->mTrackType, (int)u->mControllerType, (int)u->mDifficulty,
                        (int)u->mOvershellState, u->mPlayer != nullptr};
            h = Fnv(h, v, sizeof v);
            snprintf(buf, sizeof buf, " u%d tt %d ct %d diff %d os %d pl %d", (int)i, v[0], v[1],
                     v[2], v[3], v[4]);
            out += buf;
        }
    }
    return out;
}
} // namespace

bool RB3AppDeterministic() { return gDet; } // ring: native-real

// Called first thing in main(), before App::App (SystemInit seeds the RNG).
void rb3_app_determinism_init() { // ring: native-real
    const char *v = getenv("RB3_APP_DETERMINISTIC");
    gDet = v && *v && strcmp(v, "0") != 0;
    if (RB3AppHz() > 0) kFrameNs = 1000000000LL / RB3AppHz();
    const char *a = getenv("RB3_APP_AUTOPLAY");
    gAutoplay = a && *a && strcmp(a, "0") != 0;
    if (gAutoplay) {
        printf("rb3-app-det: autoplay on (BandUser::mAutoplay for every local user)\n");
        fflush(stdout);
    }
    const char *ad = getenv("RB3_APP_AUTODEPLOY");
    gAutoDeploy = gAutoplay && ad && *ad && strcmp(ad, "0") != 0;
    if (const char *sk = getenv("RB3_APP_AUTOPLAY_SKIP")) gAutoplaySkip = sk;
    if (gAutoDeploy || *gAutoplaySkip)
        printf("rb3-app-det: autodeploy %d, autoplay skips pads '%s'\n", gAutoDeploy, gAutoplaySkip);
    if (!gDet) return;
    gBandWalk = RB3AppExtraPadCount() > 0;
    const char *od = getenv("RB3_APP_DET_OD");
    gOdWalk = od && *od && strcmp(od, "0") != 0;
    if (gOdWalk) printf("rb3-app-det: overdrive fields on (RB3_APP_DET_OD)\n");
    const char *sc = getenv("RB3_APP_DET_SCORE");
    gScoreWalk = sc && *sc && strcmp(sc, "0") != 0;
    if (gScoreWalk) printf("rb3-app-det: bonus fields on (RB3_APP_DET_SCORE)\n");
    const char *hm = getenv("RB3_APP_DET_HARM");
    gHarmWalk = hm && *hm && strcmp(hm, "0") != 0;
    if (gHarmWalk) printf("rb3-app-det: harmony fields on (RB3_APP_DET_HARM)\n");
    gMainThread = pthread_self();
    printf("rb3-app-det: deterministic walk on (seed %d, frame %lld ns, tick %lld ns)\n",
           atoi(getenv("RB3_APP_SEED") ? getenv("RB3_APP_SEED") : "0"), (long long)kFrameNs,
           (long long)kTickNs);
    fflush(stdout);
}


// Band prop dump (lane rbx-props, 2026-12-12). RB3_APP_PROPS_DUMP=<frame,frame,...> prints,
// at the start of each named frame, every wardrobe target's character, its instrument
// sub-character ("instrument", BandCharacter::mInstDir) and each instrument mesh: showing,
// world position, bone count, and for each bone slot the bound transform's name, dir,
// world position and whether the character's own Find(name) resolves to the same object.
namespace {
void PrintXfm(const char *tag, RndTransformable *t) {
    if (!t) { printf("    %s: null\n", tag); return; }
    const Vector3 &v = t->WorldXfm().v;
    printf("    %s: %s dir=%s parent=%s world (%.2f %.2f %.2f)\n", tag, t->Name(),
           t->Dir() ? t->Dir()->Name() : "-",
           t->TransParent() ? t->TransParent()->Name() : "-", v.x, v.y, v.z);
}
void DumpMesh(BandCharacter *c, RndMesh *m, int depth) {
    const Vector3 &v = m->WorldXfm().v;
    printf("%*smesh %s dir=%s showing %d world (%.2f %.2f %.2f) parent=%s bones %d verts %d\n",
           depth * 2, "", m->Name(), m->Dir() ? m->Dir()->Name() : "-", (int)m->Showing(), v.x, v.y, v.z,
           m->TransParent() ? m->TransParent()->Name() : "-", m->NumBones(), m->NumVerts());
    for (int b = 0; b < m->NumBones() && b < 6; b++) {
        RndTransformable *bt = m->BoneTransAt(b);
        if (!bt) { printf("%*s  bone[%d] null\n", depth * 2, "", b); continue; }
        RndTransformable *own = c->Find<RndTransformable>(bt->Name(), false);
        const Vector3 &bv = bt->WorldXfm().v;
        printf("%*s  bone[%d] %s dir=%s parent=%s world (%.2f %.2f %.2f) own=%s", depth * 2, "",
               b, bt->Name(), bt->Dir() ? bt->Dir()->Name() : "-",
               bt->TransParent() ? bt->TransParent()->Name() : "-", bv.x, bv.y, bv.z,
               own == bt ? "same" : (own ? "DIFFERENT" : "none"));
        if (own && own != bt) {
            const Vector3 &ov = own->WorldXfm().v;
            printf(" ownworld (%.2f %.2f %.2f)", ov.x, ov.y, ov.z);
        }
        printf("\n");
    }
}
void DumpDraw(BandCharacter *c, RndDrawable *d, int depth, int &budget) {
    if (!d || budget-- <= 0 || depth > 6) return;
    if (RndMesh *m = dynamic_cast<RndMesh *>(d)) { DumpMesh(c, m, depth); return; }
    printf("%*s%s %s dir=%s showing %d\n", depth * 2, "", d->ClassName().Str(), d->Name(),
           d->Dir() ? d->Dir()->Name() : "-", (int)d->Showing());
    if (RndGroup *g = dynamic_cast<RndGroup *>(d)) {
        for (int i = 0; i < (int)g->Draws().size(); i++) DumpDraw(c, g->Draws()[i], depth + 1, budget);
    }
}
} // namespace

void PropsDumpFrame(int frame) {
    static const char *spec = getenv("RB3_APP_PROPS_DUMP");
    if (!spec) return;
    char key[32];
    snprintf(key, sizeof key, ",%d,", frame);
    std::string list = std::string(",") + spec + ",";
    if (list.find(key) == std::string::npos) return;
    printf("rb3-props: frame %d wardrobe %p\n", frame, (void *)TheBandWardrobe);
    if (!TheBandWardrobe) { fflush(stdout); return; }
    for (int i = 0; i < 4; i++) {
        BandCharacter *c = TheBandWardrobe->GetCharacter(i);
        if (!c) { printf("  target %d: null\n", i); continue; }
        const Vector3 &v = c->WorldXfm().v;
        printf("  target %d: %s dir=%s inst %s showing %d world (%.2f %.2f %.2f)\n", i, c->Name(),
               c->Dir() ? c->Dir()->Name() : "-", c->InstrumentType().Str(), (int)c->Showing(), v.x, v.y, v.z);
        PrintXfm("pelvis", c->Find<RndTransformable>("bone_pelvis.mesh", false));
        PrintXfm("R-hand", c->Find<RndTransformable>("bone_R-hand.mesh", false));
        PrintXfm("L-hand", c->Find<RndTransformable>("bone_L-hand.mesh", false));
        Character *inst = c->Find<Character>("instrument", false);
        if (!inst) { printf("    instrument: none\n"); continue; }
        const Vector3 &iv = inst->WorldXfm().v;
        printf("    instrument %p dir=%s showing %d world (%.2f %.2f %.2f) parent=%s draws %d lods %d\n",
               (void *)inst, inst->Dir() ? inst->Dir()->Name() : "-", (int)inst->Showing(), iv.x, iv.y, iv.z,
               inst->TransParent() ? inst->TransParent()->Name() : "-", inst->NumDraws(), (int)inst->Lods().size());
        int budget = 60;
        for (int d = 0; d < inst->NumDraws(); d++) DumpDraw(c, inst->GetDraw(d), 3, budget);
        for (int l = 0; l < (int)inst->Lods().size(); l++) {
            printf("      lod %d group %s\n", l, inst->Lods()[l].Group() ? inst->Lods()[l].Group()->Name() : "-");
            if (l == 0 && inst->Lods()[l].Group()) DumpDraw(c, inst->Lods()[l].Group(), 4, budget);
        }
        int nm = 0;
        for (ObjDirItr<RndMesh> it(inst, true); it != 0; ++it) {
            if (nm++ < 40) DumpMesh(c, it, 3);
        }
        printf("    instrument meshes in dir: %d\n", nm);
    }
    fflush(stdout);
}

// Called by the SystemPoll wrapper at the start of frame `frame` (1-based).
void rb3_app_determinism_frame(int frame) { // ring: native-real
    ArmAutoplay();
    AutoDeploy(frame);
    HeapSnapFrame(frame, Name(TheUI ? TheUI->CurrentScreen() : nullptr));
    PropsDumpFrame(frame);
#ifdef __EMSCRIPTEN__
    // RB3_APP_SCORE_LOG=1 (web, lane rbx-web3): the band and per-player score
    // state once a second of wall clock while a Game exists, outside the
    // deterministic walk (the browser cannot run one), so a keyboard-played song
    // shows its hits and misses in the console.
    static const bool scoreLog = [] {
        const char *v = getenv("RB3_APP_SCORE_LOG");
        return v && *v && strcmp(v, "0") != 0;
    }();
    if (scoreLog && TheGame) {
        static double last = 0;
        const double now = emscripten_get_now() / 1000.0;
        if (now - last >= 1.0) {
            last = now;
            uint64_t h = 0;
            std::string game = ScoreState(h);
            printf("rb3-app: frame %d score song=%.3f%s\n", frame,
                   TheTaskMgr.Seconds(TaskMgr::kRealTime), game.c_str());
            fflush(stdout);
        }
    }
#endif
    if (!gDet) return;
    if (RB3AppHz() > 0) {
        // Lane framerate: frame N starts one frame after frame N-1, or, when frame N-1's
        // clock reads ran past that, at the next 1/hz boundary after them -- the vsync
        // schedule (a frame that misses a refresh presents at the next one). The legacy
        // absolute grid (below) made a long frame (a load's clock reads at 1 us each)
        // freeze the clock for every following frame until the grid caught up: 570
        // frames at 44 us each on the calibration screen's load, which the fixed-step
        // UI clock had hidden.
        static int64_t prevStart = kBaseNs;
        int64_t start = prevStart + kFrameNs;
        if (gVirtNs > start) start += ((gVirtNs - start) / kFrameNs + 1) * kFrameNs;
        prevStart = start;
        gVirtNs = start;
    } else {
        int64_t start = kBaseNs + (int64_t)frame * kFrameNs;
        if (gVirtNs < start) gVirtNs = start;
    }
    UIScreen *cur = TheUI ? TheUI->CurrentScreen() : nullptr;
    bool tr = TheUI && TheUI->InTransition();
    const char *curName = Name(cur);
    const char *trName = tr ? Name(TheUI->TransitionScreen()) : "none";
    float secs = TheTaskMgr.Seconds(TaskMgr::kRealTime);
    float beat = TheTaskMgr.Beat();
    float ui = TheTaskMgr.UISeconds();
    uint64_t h = 0xcbf29ce484222325ULL;
    h = Fnv(h, &frame, sizeof frame);
    h = Fnv(h, &Rand::sRand, sizeof(Rand));
    h = Fnv(h, &secs, sizeof secs);
    h = Fnv(h, &beat, sizeof beat);
    h = Fnv(h, &ui, sizeof ui);
    h = Fnv(h, curName, strlen(curName));
    h = Fnv(h, trName, strlen(trName));
    std::string game = ScoreState(h);
    if (gBandWalk) game += BandState(h);
    gChain = Fnv(gChain, &h, sizeof h);
    unsigned int idx[2];
    memcpy(idx, &Rand::sRand, sizeof idx); // mRandIndex1, mRandIndex2 (Rand.h)
    printf("rb3-app-det: frame %d state %08x chain %016llx rand %u/%u seconds %.4f beat %.4f "
           "ui %.4f screen %s transition %s%s\n",
           frame, (unsigned)(h ^ (h >> 32)), (unsigned long long)gChain, idx[0], idx[1], secs,
           beat, ui, curName, trName, game.c_str());
    fflush(stdout);
}

extern "C" void __real__Z8SeedRandi(int);
extern "C" void __wrap__Z8SeedRandi(int seed) { // ring: native-real
    if (gDet) {
        const char *s = getenv("RB3_APP_SEED");
        int fixed = s && *s ? atoi(s) : 0;
        printf("rb3-app-det: SeedRand(%d) -> SeedRand(%d)\n", seed, fixed);
        fflush(stdout);
        seed = fixed;
    }
    __real__Z8SeedRandi(seed);
}

// std::chrono::steady_clock::now() (libstdc++ _V2). time_point<steady_clock,
// nanoseconds> is one int64 returned in a register, so int64_t is its ABI.
extern "C" int64_t __real__ZNSt6chrono3_V212steady_clock3nowEv();
extern "C" int64_t __wrap__ZNSt6chrono3_V212steady_clock3nowEv() { // ring: native-real
    if (!gDet || !pthread_equal(pthread_self(), gMainThread))
        return __real__ZNSt6chrono3_V212steady_clock3nowEv();
    gVirtNs += kTickNs;
    return gVirtNs;
}

// ThreadCall (os/ThreadCall.h). Deterministic mode only; otherwise the real
// queue and worker (ThreadCall_Native.cpp) run as before.
namespace {
ThreadCallData gJobs[12];
int gJobHead = 0; // next job to start
int gJobTail = 0; // next free slot
bool gJobStarted = false; // gJobs[gJobHead] ran ThreadStart / mFunc at the previous poll
int gJobResult = 0;
} // namespace

extern "C" void __real__Z10ThreadCallPFivEPFviE(ThreadCallFunc *, ThreadCallCallbackFunc *);
extern "C" void __wrap__Z10ThreadCallPFivEPFviE(ThreadCallFunc *f, ThreadCallCallbackFunc *cb) { // ring: native-real
    if (!gDet) return __real__Z10ThreadCallPFivEPFviE(f, cb);
    ThreadCallData &d = gJobs[gJobTail];
    if (d.mType != kTCDT_None) {
        printf("rb3-app-det: ThreadCall queue full\n");
        fflush(stdout);
        abort();
    }
    d.mType = kTCDT_Func;
    d.mFunc = f;
    d.mCallback = cb;
    d.mClass = nullptr;
    gJobTail = (gJobTail + 1) % 12;
}

extern "C" void __real__Z10ThreadCallP14ThreadCallback(ThreadCallback *);
extern "C" void __wrap__Z10ThreadCallP14ThreadCallback(ThreadCallback *c) { // ring: native-real
    if (!gDet) return __real__Z10ThreadCallP14ThreadCallback(c);
    ThreadCallData &d = gJobs[gJobTail];
    if (d.mType != kTCDT_None) {
        printf("rb3-app-det: ThreadCall queue full\n");
        fflush(stdout);
        abort();
    }
    d.mType = kTCDT_Class;
    d.mFunc = nullptr;
    d.mCallback = nullptr;
    d.mClass = c;
    gJobTail = (gJobTail + 1) % 12;
}

extern "C" void __real__Z14ThreadCallPollv();
extern "C" void __wrap__Z14ThreadCallPollv() { // ring: native-real
    if (!gDet) return __real__Z14ThreadCallPollv();
    if (gJobStarted) {
        ThreadCallData d = gJobs[gJobHead];
        gJobs[gJobHead].mType = kTCDT_None;
        gJobHead = (gJobHead + 1) % 12;
        gJobStarted = false;
        if (d.mType == kTCDT_Func) d.mCallback(gJobResult);
        else d.mClass->ThreadDone(gJobResult);
    }
    if (!gJobStarted && gJobs[gJobHead].mType != kTCDT_None) {
        ThreadCallData &d = gJobs[gJobHead];
        gJobResult = d.mType == kTCDT_Func ? d.mFunc() : d.mClass->ThreadStart();
        gJobStarted = true;
    }
}
