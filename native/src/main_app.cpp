// rb3-app native driver (lanes A1, A7, 2026-11-22). Native only.
//
// Retail main (src/Main.cpp, 0x82272E68) is `App app(argc, argv); app.Run();`.
// This driver replaces Main.cpp in rb3-app (Main.cpp stays the X360 TU,
// untouched) and does the same two calls, bounded:
//
//   1. the data dir: retail runs with game:\ at the disc root, and SystemInit
//      opens gen/main_xbox.hdr relative to it. Natively the disc root is
//      argv[1], else $RB3_ASSETS; the driver chdir()s there (rc 2 if absent).
//   2. headless: MILO_HEADLESS=1 is forced for the engine (no window, no
//      swapchain; the engine still renders offscreen, and MILO_SCREENSHOT_DIR /
//      MILO_SCREENSHOT_FRAMES capture frames). RB3_APP_WINDOWED=1 leaves
//      MILO_HEADLESS unset for an interactive launch.
//   3. App::App(argc, argv) with argv[0] and any arguments after the data dir.
//      Every init step prints its own gate (rb3_app_gates.cpp).
//   4. By default: print `RESULT: APP CONSTRUCTED` and _exit(0) right after
//      the constructor (the A1 milestone; RB3_APP_CONSTRUCT_ONLY=1 still asks
//      for it explicitly and wins over RB3_APP_RUN).
//      RB3_APP_RUN=1: App::Run(), the retail frame loop (App::RunWithoutDebugging,
//      `while (true)`; App.cpp's HX_NATIVE arm only drops the SEH trampoline).
//
// The loop has no exit, so the bound sits OUTSIDE it, at the one call every
// frame starts with: SystemPoll(false) is -Wl,--wrap'ed (native/CMakeLists.txt;
// App.cpp:76 is its only caller in src/). The wrapper counts frames, logs each
// UI screen change, and ends the process at a frame boundary:
//   RB3_APP_FRAMES=N   (default 300) after N whole frames:
//                      `RESULT: APP RAN N FRAMES screen=<name>`, rc 0.
//   RB3_APP_SECONDS=S  (default 120) wall clock since App::Run, checked at each
//                      frame start: `RESULT: APP RAN N FRAMES (wall-clock cap)`,
//                      rc 4. A frame still running S+15 s after App::Run is
//                      killed by SIGALRM: `RESULT: APP STALLED IN FRAME N`, rc 5.
// Setting a cap to zero disables it.
// No teardown runs (_exit), as at the construct-only exit: ~App is not reached
// in retail either.
// Game defaults rb3-app sets differently from a retail first boot:
//   RB3_APP_BREAKNECK=0  Breakneck Speed (mod_doublespeed, 1.5x track speed)
//                        as on a retail console: off at every boot (retail TU5
//                        saves the modifier but never restores it). Default: it
//                        starts ON for a fresh save (TU5: no stored global
//                        options; Deluxe: no dx_settings.dta) and the stored
//                        choice is restored at boot, so turning it off sticks
//                        (rb3_app_native_glue.cpp Rb3AppApplyBreakneckDefault).
// Input in a window (rb3_app_joypad.cpp; the key table is printed when the
// window opens and is in README.md):
//   the keyboard is a controller of its own, on the first pad no controller
//   (CRKD guitar, drum kit, GLFW gamepad) owns, connected but not joined:
//   Enter (A, green) or Space (Start) joins it through the overshell, so a
//   guitar player and a keyboard player can play together.
//   RB3_APP_KEYBOARD_KIND=K  the keyboard pad's kind: guitar (default),
//                        gamepad, drums, keys or proguitar.
//   RB3_APP_JOYPAD_KIND=K    a GLFW gamepad's kind (and headless, the
//                        MILO_INPUT_SCRIPT pad 0's): default gamepad.
//   Menus: arrows = D-pad, Enter = A, Esc/Backspace = B, X, Y, Q/E = LB/RB,
//   Z/C = LT/RT, Space = Start, Tab = Back. A guitar keyboard in a song adds
//   1-5 or A S D F G = green..orange frets and J/K = strum up/down (arrows
//   Up/Down strum too); Tab = overdrive, Space = pause. Ctrl+Q quits.
//   RB3_APP_FAKE_INSTRUMENT=guitar|drums (test seam): an idle CRKD guitar or
//                        drum kit on pad 0.
//   RB3_APP_FAKE_INSTRUMENT_INPUT=FILE (test seam, with =guitar): the fake
//                        guitar holds the buttons named in FILE, re-read every
//                        poll (green red yellow blue orange start select up
//                        down left right tilt), so a driver can play it.
// A gate that checks state after an init step (rb3_app_gates.cpp) and finds it
// wrong prints `[FAIL]`, then `RESULT: GATE FAILED (<what>)`, rc 7.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <csignal>
#include <unistd.h>
#include <GLFW/glfw3.h>
#include <vector>
#ifdef __EMSCRIPTEN__
#include <algorithm>
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include "os/Timer.h"
#endif
#include "rb3_app_rb3e.h"
#include "App.h"
#include "ui/UI.h"
#include "ui/UIScreen.h"
#include "ui/UIPanel.h"
#include "ui/UIComponent.h"
#include "ui/PanelDir.h"
#include "ui/UIList.h"
#include "meta_band/OvershellPanel.h"
#include "meta_band/OvershellSlot.h"
#include "meta_band/OvershellSlotState.h"
#include "tour/Tour.h"
#include "tour/TourProgress.h"
#include "tour/TourPerformer.h"
#include "tour/TourDesc.h"
#include "meta_band/AccomplishmentProgress.h"
#include "meta_band/Accomplishment.h"
#include "meta_band/AccomplishmentManager.h"
#include "meta_band/Campaign.h"
#include "meta_band/ModifierMgr.h"
#include "meta_band/MetaPerformer.h"
#include "game/Game.h"
#include "game/GemPlayer.h"
#include "bandtrack/TrackPanel.h"
#include "bandobj/TrackPanelDirBase.h"
#include "bandobj/GemTrackDir.h"
#include "beatmatch/BeatMatcher.h"
#include "meta_band/MusicLibrary.h"
#include "meta_band/SongSortMgr.h"
#include "meta_band/BandSongMgr.h"
#include "meta_band/ProfileMgr.h"
#include "meta_band/BandProfile.h"
#include "meta_band/SavedSetlist.h"
#include "meta_band/GameplayOptions.h"
#include "game/BandUser.h"
#include "bandtrack/GemManager.h"
#include "bandtrack/NowBar.h"
#include "beatmatch/MasterAudio.h"
#include "synth/StandardStream.h"
#include "audio/AudioDevice.h"
#include "rndobj/Rnd.h"
#include "synth/Synth.h"
#include "synth/Faders.h"
#include "synth/FxSend.h"
#include "obj/Task.h"

extern GLFWwindow *gNativeWindow;

void rb3_app_check_ui_sink(); // rb3_app_gates.cpp
void Rb3AppApplyBreakneckDeluxeDefault(); // rb3_app_native_glue.cpp
void rb3_app_check_tex_movie(); // rb3_app_gates.cpp
void rb3_app_check_net_cache_offline(); // rb3_app_gates.cpp
void rb3_app_check_tex_gpu_cleanup(); // rb3_app_gates.cpp
void rb3_app_check_clip_driver_prune(); // rb3_app_gates.cpp
void rb3_app_check_music_library_exit(); // rb3_app_gates.cpp
void rb3_app_check_object_copy(); // rb3_app_gates.cpp
void rb3_app_check_pre_clear_unregister(); // rb3_app_gates.cpp
void rb3_app_check_offline_game_start(); // rb3_app_gates.cpp
void rb3_app_check_trans_parent_replace(); // rb3_app_gates.cpp
void rb3_app_check_sphere_base_replace(); // rb3_app_gates.cpp
void rb3_app_check_owner_ptr_replace(); // rb3_app_gates.cpp
void rb3_app_check_bones_typeprops_replace(); // rb3_app_gates.cpp
void rb3_app_check_reserved_vocal_slot(); // rb3_app_gates.cpp
void rb3_app_check_spotlight_disk(); // rb3_app_gates.cpp
void rb3_app_check_glyph_atlas_rgb(); // rb3_app_gates.cpp
void rb3_app_check_album_art_path(); // rb3_app_gates.cpp
void rb3_app_check_lyric_line_color_kept(); // rb3_app_gates.cpp
void rb3_app_check_environ_lr_fade(); // rb3_app_gates.cpp
void rb3_app_check_world_end_depth_clear(); // rb3_app_gates.cpp
void rb3_app_check_music_library_on_exit(); // rb3_app_gates.cpp
void rb3_app_check_clip_group_replace(); // rb3_app_gates.cpp
void rb3_app_check_clip_transition_drop(); // rb3_app_gates.cpp
void rb3_app_check_drum_venue_lookup(); // rb3_app_gates.cpp
void rb3_app_check_replace_refs_shifted_entry(); // rb3_app_gates.cpp
void rb3_app_check_bones_ref_dying_compare(); // rb3_app_gates.cpp
void rb3_app_check_typeprops_remove_one(); // rb3_app_gates.cpp
void rb3_app_check_poll_sorter_search_id(); // rb3_app_gates.cpp
void rb3_app_check_cube_tex_gpu_cleanup(); // rb3_app_gates.cpp
void rb3_app_check_session_settings_unranked(); // rb3_app_gates.cpp
void rb3_app_check_compress_queue_drain(); // rb3_app_gates.cpp
void rb3_app_check_campaign_screen_push(); // rb3_app_gates.cpp
void rb3_app_check_nonull_list_replace_drain(); // rb3_app_gates.cpp
void rb3_app_check_bone_merge_repoint(); // rb3_app_gates.cpp
void rb3_app_check_credits_auto_scroll(); // rb3_app_gates.cpp
void rb3_app_check_postproc_noise_map(); // rb3_app_gates.cpp
void rb3_app_check_retail_post_chain(); // rb3_app_gates.cpp
void rb3_app_check_retail_post_noise(); // rb3_app_gates.cpp
void rb3_app_check_gamma_space_shading(); // rb3_app_gates.cpp
void rb3_app_check_retail_light_model(); // rb3_app_gates.cpp
void rb3_app_check_environ_ambient_alpha(); // rb3_app_gates.cpp
void rb3_app_check_unnamed_mesh_not_text(); // rb3_app_gates.cpp
void rb3_app_check_cam_screen_y_down(); // rb3_app_gates.cpp
void rb3_app_check_crowd_force_3d(); // rb3_app_gates.cpp
void SetGameMarksTextGlyphMeshes(bool marks); // milo-native-engine platform/MeshGpuCache.h
void SetGameGlyphAtlasesKeepRGB(bool keepRGB); // milo-native-engine platform/MeshGpuCache.h

extern "C" void rb3_app_gate(const char *step);
void rb3_app_determinism_init(); // rb3_app_determinism.cpp (RB3_APP_DETERMINISTIC)
void RB3AppPlaytestFrame(int frame, double now, const char *screen, const char *next, bool changed);
void rb3_app_determinism_frame(int frame); // rb3_app_determinism.cpp
int RB3AppHz(); // rb3_app_determinism.cpp (RB3_APP_HZ; 0 = legacy)
void RB3AppKeyboardInit(); // rb3_app_joypad.cpp (lane rbx-kbd)
bool RB3AppDeterministic(); // rb3_app_determinism.cpp
void TaskMgrSetHeadlessFixedStep(bool on); // obj/Task.cpp (HX_NATIVE)
void UIManagerSetHeadlessFixedStep(bool on); // ui/UI.cpp (HX_NATIVE)

#ifdef __EMSCRIPTEN__
// rb3x-web: the retail loop (App::RunWithoutDebugging, `while (true)`) keeps
// running inside main(); main is JSPI-exported, so awaiting the next animation
// frame here suspends it and hands the browser one turn of its event loop:
// WebGPU presents, input and fetch callbacks run. The browser's rAF is the
// vsync, so this replaces the clock_nanosleep pacing below.
EM_ASYNC_JS(void, rb3xYieldFrame, (), {
    await new Promise(function (r) { requestAnimationFrame(function () { r(); }); });
});

// rb3x-web phase timers (RB3_WEB_TIMERS=1, off by default). The browser's CPU
// profiler cannot attribute samples on JSPI's secondary stack, where the whole
// retail loop runs, so this measures from inside: per second, the frame's own
// work (SystemPoll entry to the next yield), the yield (rAF wait), and every
// retail AutoTimer (world_draw, char_draw, ui_poll_raw, ...) as ms per frame.
// AutoTimer::Timers() is the retail registry; mCycles only grows until a
// Reset/Restart, so a per-frame delta (or the value itself after a reset) is
// that frame's time in the section. Nested timers overlap (char_draw is inside
// world_draw).
namespace {
struct WebPhaseTimers {
    bool on = false;
    double secStart = 0, frameStart = 0, workMs = 0, yieldMs = 0, workMax = 0;
    int frames = 0;
    std::vector<std::pair<Timer *, float> > last; // timer, its Ms() at the last frame
    std::vector<double> accum;
    void Init() {
        const char *v = getenv("RB3_WEB_TIMERS");
        on = v && v[0] && strcmp(v, "0") != 0;
    }
    void SampleTimers() {
        auto &all = AutoTimer::Timers();
        if (last.size() != all.size()) { // a timer registered since: rebuild, keep sums by pointer
            std::vector<std::pair<Timer *, float> > nl;
            std::vector<double> na;
            for (auto &p : all) {
                double a = 0;
                float lv = p.first.Ms();
                for (size_t i = 0; i < last.size(); i++)
                    if (last[i].first == &p.first) { a = accum[i]; lv = last[i].second; }
                nl.push_back({&p.first, lv});
                na.push_back(a);
            }
            last.swap(nl);
            accum.swap(na);
        }
        for (size_t i = 0; i < last.size(); i++) {
            float now = last[i].first->Ms();
            float d = now >= last[i].second ? now - last[i].second : now;
            accum[i] += d;
            last[i].second = now;
        }
    }
    void BeforeYield(double now) {
        if (!on) return;
        double w = frameStart > 0 ? now - frameStart : 0;
        if (frameStart > 0) {
            workMs += w;
            if (w > workMax) workMax = w;
            frames++;
        }
        std::vector<double> before(accum);
        SampleTimers();
        if (w >= 100.0 && before.size() == accum.size()) { // a long frame: where did it go (AutoTimer deltas of this frame only)
            char buf[1024];
            int n = snprintf(buf, sizeof buf, "rb3x-timers: long frame %.1f ms |", w);
            for (size_t i = 0; i < accum.size() && n < (int)sizeof buf - 64; i++) {
                double d = accum[i] - (i < before.size() ? before[i] : 0);
                if (d >= 1.0) n += snprintf(buf + n, sizeof buf - n, " %s=%.1f", last[i].first->Name().Str(), d);
            }
            puts(buf);
        }
    }
    void AfterYield(double before, double now) {
        if (!on) return;
        if (frameStart > 0) yieldMs += now - before;
        frameStart = now;
        if (secStart == 0) secStart = now;
        if (now - secStart >= 1000.0 && frames > 0) {
            std::vector<size_t> idx;
            for (size_t i = 0; i < accum.size(); i++)
                if (accum[i] / frames >= 0.05) idx.push_back(i);
            std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return accum[a] > accum[b]; });
            char buf[1536];
            int n = snprintf(buf, sizeof buf,
                             "rb3x-timers: fps=%.1f work=%.2f (max %.1f) yield=%.2f ms/frame |",
                             frames * 1000.0 / (now - secStart), workMs / frames, workMax,
                             yieldMs / frames);
            for (size_t k = 0; k < idx.size() && k < 16 && n < (int)sizeof buf - 64; k++)
                n += snprintf(buf + n, sizeof buf - n, " %s=%.2f", last[idx[k]].first->Name().Str(),
                              accum[idx[k]] / frames);
            puts(buf);
            fflush(stdout);
            secStart = now;
            frames = 0;
            workMs = yieldMs = workMax = 0;
            for (auto &a : accum) a = 0;
        }
    }
} gWebTimers;
} // namespace
#endif

namespace {
int gFramesStarted = 0; // SystemPoll calls since App::Run (frame N starts at call N)
int gFrameCap = 300;
double gSecondsCap = 120.0;
bool gInRun = false;
timespec gRunStart;
const UIScreen *gLastScreen = nullptr;
bool gLastTransition = false;

// Frame pacing (lane framerate, 2026-11-23). Retail's loop runs at most one frame per
// 60 Hz refresh (DxRnd::Present waits for D3DRS_PRESENTINTERVAL 1; see RB3AppHz). A
// normal rb3-app launch is headless and had no pacer, so it ran as fast as it could
// (~170-700 frames a second on the dev box), and every per-frame count in the game
// (tilt filter, UI select delay) passed that many times faster. PaceFrame holds each
// frame start to the next 1/RB3AppHz() s boundary since App::Run. A frame that overran
// waits for the boundary after it, as a missed vblank does on the console (no catch-up
// burst). A deterministic walk does not sleep: its virtual clock already steps 1/hz s.
timespec gPaceNext; // next frame boundary (CLOCK_MONOTONIC)
bool gPaceArmed = false;

void PaceFrame() {
#ifdef __EMSCRIPTEN__
    // The web AudioDevice is push-model: nothing mixes unless someone pumps it
    // once a frame (rb3's and dc3's App loops do; natively miniaudio's callback
    // thread pulls). Without this the worklet played silence and the song
    // stream's clock fell back to the wall timer (pclock raw=0.0 fb=1).
    static bool timersInit = (gWebTimers.Init(), true);
    (void)timersInit;
    AudioDevice::GetInstance().PumpAudio();
    double before = emscripten_get_now();
    gWebTimers.BeforeYield(before);
    rb3xYieldFrame();
    gWebTimers.AfterYield(before, emscripten_get_now());
    return;
#endif
    int hz = RB3AppHz();
    if (hz <= 0 || RB3AppDeterministic()) return;
    const long period = 1000000000L / hz;
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!gPaceArmed) {
        gPaceNext = now;
        gPaceArmed = true;
        return;
    }
    auto ns = [](const timespec &t) { return (long long)t.tv_sec * 1000000000LL + t.tv_nsec; };
    long long next = ns(gPaceNext) + period;
    if (ns(now) > next) // overran: wait for the next boundary on the same grid
        next += ((ns(now) - next) / period + 1) * period;
    gPaceNext.tv_sec = next / 1000000000LL;
    gPaceNext.tv_nsec = next % 1000000000LL;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &gPaceNext, nullptr) != 0) {
    }
}

double SecondsSinceRun() {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - gRunStart.tv_sec) + (now.tv_nsec - gRunStart.tv_nsec) * 1e-9;
}

const char *ScreenName(const UIScreen *s) {
    if (!s) return "(none)";
    const char *n = s->Name();
    return n && *n ? n : "(unnamed)";
}

void Finish(int framesDone, const char *why, int rc) {
    UIScreen *cur = TheUI ? TheUI->CurrentScreen() : nullptr;
    UIScreen *next = TheUI ? TheUI->TransitionScreen() : nullptr;
    printf("RESULT: APP RAN %d FRAMES screen=%s transition=%s%s (%.1f s)\n", framesDone,
           ScreenName(cur), TheUI && TheUI->InTransition() ? ScreenName(next) : "none", why,
           SecondsSinceRun());
    fflush(stdout);
    fflush(stderr);
    _exit(rc);
}

void OnStall(int) {
    // async-signal-safe: write() only
    char buf[128];
    int n = snprintf(buf, sizeof buf, "RESULT: APP STALLED IN FRAME %d\n", gFramesStarted);
    if (n > 0) (void)!write(1, buf, (size_t)n);
    _exit(5);
}

// The selected entry of a focused UIList, for the focus log ("" for any other component).
const char *ListSel(UIComponent *c, char *buf, size_t n) {
    UIList *l = dynamic_cast<UIList *>(c);
    buf[0] = 0;
    if (l && l->NumProviderData() > 0)
        snprintf(buf, n, " sel=%d:%s", l->SelectedPos(), l->SelectedSym(false).Str());
    return buf;
}

// RB3_APP_FOCUS_LOG=1: one `rb3-app: frame N focus=<panel>/<component>` line whenever the
// current screen's focused panel or that panel's focused component changes, so a menu walk can
// see where its d-pad presses land (the det hash does not cover focus). Read-only: FocusPanel
// and UIPanel::FocusComponent only read members.
void LogFocus(UIScreen *cur) {
    static const bool on = [] {
        const char *v = getenv("RB3_APP_FOCUS_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    if (!on) return;
    static const void *lastPanel = nullptr, *lastComp = nullptr;
    UIPanel *panel = cur ? cur->FocusPanel() : nullptr;
    UIComponent *comp = panel ? panel->FocusComponent() : nullptr;
    char sel[96];
    ListSel(comp, sel, sizeof sel);
    // A panel with an `is_showing_filters` property (the tour gig guide's QuestFilterPanel) also
    // logs it: while it is FALSE the panel's BUTTON_DOWN_MSG eats every action but confirm.
    if (panel) {
        const DataNode *f = panel->Property("is_showing_filters", false);
        if (f) {
            size_t n = strlen(sel);
            snprintf(sel + n, sizeof sel - n, " filters=%d", f->Int() != 0);
        }
    }
    static char lastSel[96];
    if (panel != lastPanel || comp != lastComp || strcmp(sel, lastSel)) {
        lastPanel = panel;
        lastComp = comp;
        strcpy(lastSel, sel);
        printf("rb3-app: frame %d focus=%s/%s%s\n", gFramesStarted,
               panel && panel->Name() ? panel->Name() : "(none)",
               comp && comp->Name() ? comp->Name() : "(none)", sel);
        fflush(stdout);
    }
    // The overshell's slots (an overlay, not a screen): state id, view and focused component.
    OvershellPanel *os = ObjectDir::Main()
        ? ObjectDir::Main()->Find<OvershellPanel>("overshell", false) : nullptr;
    for (int i = 0; i < 4; i++) {
        static int lastId[4] = {-2, -2, -2, -2};
        static const void *lastOsComp[4];
        static const char *lastView[4];
        static char lastOsSel[4][96];
        char osel[96];
        OvershellSlot *slot = os ? os->GetSlot(i) : nullptr;
        int id = slot && slot->mState ? (int)slot->mState->GetStateID() : -1;
        const char *view = slot ? slot->GetCurrentView().Str() : nullptr;
        PanelDir *pd = slot ? dynamic_cast<PanelDir *>(slot->DataDir()) : nullptr;
        UIComponent *oc = pd ? pd->FocusComponent() : nullptr;
        ListSel(oc, osel, sizeof osel);
        if (id == lastId[i] && oc == lastOsComp[i] && view == lastView[i]
            && !strcmp(osel, lastOsSel[i]))
            continue;
        strcpy(lastOsSel[i], osel);
        lastId[i] = id;
        lastOsComp[i] = oc;
        lastView[i] = view;
        printf("rb3-app: frame %d overshell%d state=%d view=%s focus=%s%s\n", gFramesStarted, i,
               id, view && *view ? view : "(none)", oc && oc->Name() ? oc->Name() : "(none)", osel);
        fflush(stdout);
    }
}

// RB3_APP_FOCUS_LOG=1 also logs the tour state on change: `rb3-app: frame N tour=<desc>
// on=<0|1> gigs=<completed>/<total> cur=<gig> stars=<total> won=<last quest won>`, so a
// tour walk can check progression across gigs and boots. Read-only accessors only.
void LogTour() {
    static const bool on = [] {
        const char *v = getenv("RB3_APP_FOCUS_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    if (!on || !TheTour) return;
    TourProgress *p = TheTour->GetTourProgress();
    char buf[512];
    if (!p)
        snprintf(buf, sizeof buf, "tour=(no progress)");
    else {
        Symbol desc = p->GetTourDesc();
        bool hasDesc = desc != "" && TheTour->GetTourDesc(desc);
        int k = snprintf(buf, sizeof buf, "tour=%s on=%d gigs=%d/%d cur=%d stars=%d won=%d",
                         desc.Str(), p->IsOnTour(), p->GetNumCompletedGigs(),
                         hasDesc ? p->GetNumTotalGigs() : -1, p->GetCurrentGigNum(),
                         p->GetNumStars(), (int)p->GetWonQuest());
        // Lane tourwalk2: the performer's quest, its filter and setlist kind, the
        // stars the quest has paid so far, the tour's best-ever stars and medal state
        // (Tour::Has*Medal reads TourProgress::GetTourMostStars against the desc's goals),
        // and whether the primary profile holds the three tour-star accomplishments.
        TourPerformerImpl *perf = TheTour->HasPerformer() ? TheTour->m_pTourPerformer : nullptr;
        if (perf && k > 0 && k < (int)sizeof buf)
        {
            k += snprintf(buf + k, sizeof buf - k, " quest=%s filter=%s custom=%d random=%d",
                          perf->GetCurrentQuest().Str(), perf->GetCurrentQuestFilter().Str(),
                          (int)perf->GetCurrentQuestFilterIsCustom(), (int)perf->IsRandomSetList());
            // the setlist the meta performer holds (random/fixed/custom picks)
            if (MetaPerformer *mp = MetaPerformer::Current()) {
                k += snprintf(buf + k, sizeof buf - k, "%s set=", "");
                for (size_t i = 0; i < mp->mSongs.size() && k < (int)sizeof buf - 64; i++)
                    k += snprintf(buf + k, sizeof buf - k, "%s%s", i ? "," : "",
                                  mp->mSongs[i].Str());
                k += snprintf(buf + k, sizeof buf - k, " gig=");
            }
            // per song of the gig so far: song:base+quest=total (GigData +4/+8/+c)
            for (size_t i = 0; i < perf->mGigData.size() && k < (int)sizeof buf - 64; i++) {
                const GigData &g = perf->mGigData[i];
                k += snprintf(buf + k, sizeof buf - k, "%s%s:%d+%d=%d", i ? "," : "",
                              g.unk0.Str(), g.unk4, g.unk8, g.unkc);
            }
        }
        if (hasDesc && k > 0 && k < (int)sizeof buf) {
            TourDesc *td = TheTour->GetTourDesc(desc);
            BandProfile *prof = TheProfileMgr.GetPrimaryProfile();
            int accs = 0, awards = 0, assets = -1, meta = -1;
            const char *level = "";
            if (prof) {
                const AccomplishmentProgress &ap = prof->GetAccomplishmentProgress();
                accs = ap.IsAccomplished(td->GetTourBronzeGoal())
                    | ap.IsAccomplished(td->GetTourSilverGoal()) << 1
                    | ap.IsAccomplished(td->GetTourGoldGoal()) << 2;
                // Lane tourwalk3: whether the profile holds each medal accomplishment's
                // award (acc_tourbronzelocal1 -> uncommon_nightin ...), how many closet
                // assets it holds, and its meta score and campaign level (the level gates
                // the later tours, TourDesc required_campaign_level).
                Symbol goals[3] = {td->GetTourBronzeGoal(), td->GetTourSilverGoal(),
                                   td->GetTourGoldGoal()};
                for (int g = 0; g < 3; g++) {
                    Accomplishment *a = TheAccomplishmentMgr
                        ? TheAccomplishmentMgr->GetAccomplishment(goals[g]) : nullptr;
                    if (a && ap.HasAward(a->GetAward())) awards |= 1 << g;
                }
                assets = (int)prof->mProfileAssets.mAssets.size();
                meta = ap.GetMetaScore();
                if (TheCampaign) level = TheCampaign->GetCampaignLevelForMetaScore(meta).Str();
            }
            snprintf(buf + k, sizeof buf - k,
                     " most=%d medals=%d%d%d accs=%d awards=%d assets=%d meta=%d level=%s",
                     p->GetTourMostStars(desc), (int)TheTour->HasBronzeMedal(desc),
                     (int)TheTour->HasSilverMedal(desc), (int)TheTour->HasGoldMedal(desc), accs,
                     awards, assets, meta, level);
        }
    }
    static char last[512];
    if (strcmp(buf, last)) {
        strcpy(last, buf);
        printf("rb3-app: frame %d %s\n", gFramesStarted, buf);
        fflush(stdout);
    }
}

// RB3_APP_SONGSEL_LOG=1 (lane songselwalk): one `rb3-app: frame N songsel sort=<short name>
// n=<rows> hl=<ix>:<node type>:<token> making=<0|1> setlist=<song,...> filter=<task filter>`
// line whenever any of those change while the music library is on screen, and one `songsel list
// <sort> <n>: T:token ...` dump of the current sort's whole row list whenever the sort, its row
// count or the filter changes, so a walk can check sort order, filters and setlist contents
// (the focus log's list rows carry no DataSymbol here). Read-only: every call only reads.
void LogSongSel() {
    static const bool on = [] {
        const char *v = getenv("RB3_APP_SONGSEL_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    if (!on || !TheMusicLibrary || !TheSongSortMgr || !TheMusicLibrary->unk40) return;
    NodeSort *sort = TheMusicLibrary->GetCurrentSort();
    if (!sort) return;
    static const char kType[] = "-CHUSFLT";
    String filter;
    TheMusicLibrary->mTask.GetSongFilterAsString(filter);
    int n = (int)sort->mList.size();
    int hl = TheMusicLibrary->mCurrentHighlightIndex;
    SortNode *node = hl >= 0 && hl < n ? sort->mList[hl] : nullptr;
    char set[512];
    int k = 0;
    set[0] = 0;
    const std::vector<int> &sl = TheMusicLibrary->mSetlist;
    for (size_t i = 0; i < sl.size() && k < (int)sizeof set - 64; i++)
        k += snprintf(set + k, sizeof set - k, "%s%s", i ? "," : "",
                      TheSongMgr.GetShortNameFromSongID(sl[i], false).Str());
    // The primary profile's saved setlists: title (song count).
    char saved[512];
    int m = snprintf(saved, sizeof saved, "-");
    if (BandProfile *prof = TheProfileMgr.GetPrimaryProfile()) {
        const std::vector<LocalSavedSetlist *> &ss = prof->GetSavedSetlists();
        m = snprintf(saved, sizeof saved, "%d", (int)ss.size());
        for (size_t i = 0; i < ss.size() && m < (int)sizeof saved - 96; i++)
            m += snprintf(saved + m, sizeof saved - m, "%s\"%s\"(%d)", i ? "," : ":",
                          ss[i]->GetTitle(), (int)ss[i]->mSongs.size());
    }
    char buf[1536];
    snprintf(buf, sizeof buf,
             "songsel sort=%s n=%d hl=%d:%c:%s making=%d setlist=%s filter=%s saved=%s",
             sort->GetName().Str(), n, hl, node ? kType[node->GetType() & 7] : '-',
             node ? node->GetToken().Str() : "-", TheMusicLibrary->GetMakingSetlist(false), set,
             filter.c_str(), saved);
    static char last[1536];
    static std::string lastList;
    if (strcmp(buf, last)) {
        strcpy(last, buf);
        printf("rb3-app: frame %d %s\n", gFramesStarted, buf);
        char key[256];
        snprintf(key, sizeof key, "%s|%d|%s", sort->GetName().Str(), n, filter.c_str());
        if (lastList != key) {
            lastList = key;
            printf("rb3-app: frame %d songsel list %s %d:", gFramesStarted, sort->GetName().Str(), n);
            for (int i = 0; i < n; i++)
                printf(" %c:%s", kType[sort->mList[i]->GetType() & 7],
                       sort->mList[i]->GetToken().Str());
            printf("\n");
        }
        fflush(stdout);
    }
}

// RB3_APP_MOD_LOG=1: one `rb3-app: frame N mods ...` line whenever the modifier state or any
// value a modifier sets changes, so a walk can check each modifier's effect (lane modwalk):
// active= the modifiers ModifierMgr::IsModifierActive reports; nofail= MetaPerformer::
// IsNoFailActive; fills= Game::mDrumFillsMod; hud= TrackPanelDirBase mPerformanceMode (nohud),
// mDoubleSpeedActive, mIndependentTrackSpeeds; view= each in-use gem track's instrument and
// ViewTimeSeconds; p= each GemPlayer's miss-sound flag (unk408) and BeatMatcher fill logic.
// Read-only: every call below only reads members (IsModifierActive(Modifier*) writes only when
// a modifier is locked, and IsModifierUnlocked is always true in retail).
void LogModifiers() {
    static const bool on = [] {
        const char *v = getenv("RB3_APP_MOD_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    if (!on || !TheModifierMgr) return;
    char buf[1024];
    int n = snprintf(buf, sizeof buf, "active=");
    for (Modifier *m : TheModifierMgr->mModifiers)
        if (TheModifierMgr->IsModifierActive(m))
            n += snprintf(buf + n, sizeof buf - n, "%s,", m->mData->Sym(0).Str());
    if (MetaPerformer::Current())
        n += snprintf(buf + n, sizeof buf - n, " nofail=%d", MetaPerformer::Current()->IsNoFailActive());
    if (TheGame) {
        n += snprintf(buf + n, sizeof buf - n, " fills=%d p=", TheGame->DrumFillsMod());
        for (Player *pl : TheGame->mAllActivePlayers) {
            GemPlayer *gp = dynamic_cast<GemPlayer *>(pl);
            if (gp && n < (int)sizeof buf - 64)
                n += snprintf(buf + n, sizeof buf - n, "miss%d/fill%d,", gp->unk408,
                              gp->mMatcher ? (int)gp->mMatcher->mFillLogic : -1);
        }
    }
    TrackPanelDirBase *tpd = TheTrackPanel ? TheTrackPanel->mTrackPanelDir : nullptr;
    if (tpd) {
        n += snprintf(buf + n, sizeof buf - n, " hud=perf%d/dbl%d/indep%d view=",
                      tpd->mPerformanceMode, tpd->mDoubleSpeedActive, tpd->mIndependentTrackSpeeds);
        for (int i = 0; i < (int)tpd->mGemTracks.size() && n < (int)sizeof buf - 64; i++) {
            GemTrackDir *g = tpd->mGemTracks[i];
            if (g && g->InUse())
                n += snprintf(buf + n, sizeof buf - n, "%s:%.3f,", g->GetInstrumentSymbol().Str(),
                              g->ViewTimeSeconds());
        }
    }
    static char last[1024];
    if (strcmp(buf, last)) {
        strcpy(last, buf);
        printf("rb3-app: frame %d mods %s\n", gFramesStarted, buf);
        fflush(stdout);
    }
}

// RB3_APP_OPTIONS_LOG=1 (lane optwalk): one `rb3-app: frame N opts ...` line whenever a global
// option, its pushed effect, a profile's gameplay options or an in-game timing input changes, so
// a walk can check calibration, volumes, overscan, dolby, bass boost and lefty flip end to end:
// alag/vlag= ProfileMgr GetExcessAudioLag/GetExcessVideoLag, sync/s2t= the raw saved fields,
// vol= bg/fg/fx/crowd/cue/chat slider indices, fade= the dB the synth faders hold
// (background_music_level, crowd_level, sfx_level, instrument_level) and bass_boost.send's wet
// gain, shrink= TheRnd's safe-area flag, pK= profile K's lefty/vocal style/vocal volume, and in
// game av= TaskMgr AV offset (ms), game s2t= Game::GetSongToTaskMgrMs, p= per GemPlayer
// BeatMatcher sync offset / track lefty / smasher-0 world x. Every 600 frames in game it also
// prints `opts clock song-audio=<ms>`. Read-only.
void LogOptions() {
    static const bool on = [] {
        const char *v = getenv("RB3_APP_OPTIONS_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    if (!on || !TheSynth) return;
    ProfileMgr &pm = TheProfileMgr;
    char buf[1536];
    auto fade = [](const char *name) -> float {
        Fader *f = TheSynth->Find<Fader>(name, false);
        return f ? f->GetVal() : -999.0f;
    };
    FxSend *bass = TheSynth->Find<FxSend>("bass_boost.send", false);
    int n = snprintf(buf, sizeof buf,
                     "alag=%g vlag=%g sync=%g s2t=%g vol=%d/%d/%d/%d/%d/%d bass=%d dolby=%d "
                     "overscan=%d shrink=%d fade=%g/%g/%g/%g bassw=%g gstate=%d gdirty=%d mic=%d/%d/%d",
                     pm.GetExcessAudioLag(), pm.GetExcessVideoLag(), pm.GetSyncOffsetRaw(),
                     pm.GetSongToTaskMgrMsRaw(), pm.GetBackgroundVolume(),
                     pm.GetForegroundVolume(), pm.GetFxVolume(), pm.GetCrowdVolume(),
                     pm.GetVocalCueVolume(), pm.GetVoiceChatVolume(), pm.GetBassBoost(),
                     pm.GetDolby(), pm.GetOverscan(), TheRnd.ShrinkToSafeArea(),
                     fade("background_music_level.fade"), fade("crowd_level.fade"),
                     fade("sfx_level.fade"), fade("instrument_level.fade"),
                     bass ? bass->mWetGain : -999.0f, (int)pm.mGlobalOptionsSaveState,
                     (int)pm.mGlobalOptionsDirty, pm.GetMicVol(0), pm.GetMicVol(1), pm.GetMicVol(2));
    for (int i = 0; i < 4 && n < (int)sizeof buf - 64; i++) {
        BandProfile *p = pm.GetProfileFromPad(i);
        if (p && p->HasValidSaveData()) {
            GameplayOptions *o = p->GetGameplayOptions();
            n += snprintf(buf + n, sizeof buf - n, " p%d=lefty%d/vs%d/vv%d/unsaved%d/st%d", i,
                          o->GetLefty(), (int)o->GetVocalStyle(), o->mVocalVolume,
                          (int)p->IsUnsaved(), (int)p->GetSaveState());
            if (LocalBandUser *u = p->GetAssociatedLocalBandUser())
                n += snprintf(buf + n, sizeof buf - n, "/as%d", (int)pm.IsAutosaveEnabled(u));
        }
    }
    if (TheGame) {
        n += snprintf(buf + n, sizeof buf - n, " av=%.1f gs2t=%g p=", (TheTaskMgr.Seconds(TaskMgr::kRealTime) - TheTaskMgr.Seconds(TaskMgr::kDelayedTime)) * 1000.0f,
                      TheGame->GetSongToTaskMgrMs());
        for (Player *pl : TheGame->mAllActivePlayers) {
            GemPlayer *gp = dynamic_cast<GemPlayer *>(pl);
            if (!gp || n > (int)sizeof buf - 96) continue;
            float sx = -999.0f;
            GemManager *gm = gp->mTrack ? gp->mTrack->mGemManager : nullptr;
            if (gm && gm->mNowBar && gm->mNowBar->FindSmasher(0))
                sx = gm->mNowBar->FindSmasher(0)->Dir()->WorldXfm().v.x;
            n += snprintf(buf + n, sizeof buf - n, "sync%g/lefty%d/sx%.2f,",
                          gp->mMatcher ? gp->mMatcher->mSyncOffset : -999.0f,
                          gp->mTrack ? (int)gp->mTrack->Lefty() : -1, sx);
        }
    }
    static char last[1536];
    if (strcmp(buf, last)) {
        strcpy(last, buf);
        printf("rb3-app: frame %d opts %s\n", gFramesStarted, buf);
        fflush(stdout);
    }
    if (TheGame && TheGame->GetBeatMaster() && TheGame->GetBeatMaster()->GetAudio()
        && gFramesStarted % 600 == 0) {
        float audio = TheGame->GetBeatMaster()->GetAudio()->GetTime();
        printf("rb3-app: frame %d opts clock song=%.1f audio=%.1f song-audio=%.1f\n",
               gFramesStarted, TheTaskMgr.Seconds(TaskMgr::kRealTime) * 1000.0f, audio,
               TheTaskMgr.Seconds(TaskMgr::kRealTime) * 1000.0f - audio);
        fflush(stdout);
    }
}

// RB3_APP_PAUSE_CLOCK_LOG=1 (lane rbx-pause): while a Game exists, one `rb3-app: frame N
// pclock ...` line a wall-clock second, on every Game pause change and on the 12 frames after
// one, with every candidate song clock side by side: wall= seconds since App::Run; dev= 1
// when an audio output device is open (MILO_AUDIO=1; 0 headless, no device); paused= Game::mIsPaused; song= TaskMgr kRealTime (the clock the gem track
// and scoring read), delayed= kDelayedTime, beat= TaskMgr beat; audio= MasterAudio::GetTime
// (stream time + offset, what Game::Poll feeds the song clock); the song stream's raw=
// device position (GetRawTime, bytes the receivers consumed), timer= its VarTimer (run=),
// st= its state (2 playing, 3 stopped), fb= the native wall-clock fallback flag and wall= its
// detection timer; s2t= Game::GetSongToTaskMgrMs; d.song-audio and d.raw-timer are the two
// differences a pause must leave unchanged. Read-only (the probe Splits two running Timers,
// which only folds elapsed cycles, as every Ms() read does), but it reads the clock, and under
// RB3_APP_DETERMINISTIC every clock read is a virtual tick on a wall-second cadence, so a
// deterministic walk with this log on is not state-identical to one without: leave it off there.
void LogPauseClock() {
    static const bool on = [] {
        const char *v = getenv("RB3_APP_PAUSE_CLOCK_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    if (!on) return;
    static double lastWall = -1.0;
    static int lastPaused = -1, burst = 0;
    if (!TheGame || !TheGame->GetBeatMaster() || !TheGame->GetBeatMaster()->GetAudio()) {
        lastPaused = -1;
        return;
    }
    const double wall = SecondsSinceRun();
    const int paused = TheGame->mIsPaused;
    const char *why = nullptr;
    if (paused != lastPaused) {
        why = lastPaused < 0 ? "game" : (paused ? "PAUSE" : "UNPAUSE");
        burst = paused ? 0 : 12;
        lastPaused = paused;
    } else if (burst > 0) {
        --burst;
        why = "after";
    } else if (wall - lastWall >= 1.0) {
        why = "tick";
    }
    if (!why) return;
    lastWall = wall;
    MasterAudio *ma = TheGame->GetBeatMaster()->GetAudio();
    float audio = ma->GetTime();
    StandardStream *ss = dynamic_cast<StandardStream *>(ma->GetSongStream());
    StandardStream::NativeClockProbe p = {};
    if (ss) ss->ProbeClocks(p);
    const float song = TheTaskMgr.Seconds(TaskMgr::kRealTime) * 1000.0f;
    printf("rb3-app: frame %d pclock %s wall=%.3f dev=%d paused=%d song=%.1f delayed=%.1f "
           "beat=%.3f audio=%.1f raw=%.1f timer=%.1f run=%d st=%d fb=%d wall=%.1f/%d s2t=%.1f "
           "lastpoll=%.1f d.song-audio=%.1f d.raw-timer=%.1f\n",
           gFramesStarted, why, wall,
           (int)AudioDevice::GetInstance().IsInitialized(),
           paused, song, TheTaskMgr.Seconds(TaskMgr::kDelayedTime) * 1000.0f,
           TheTaskMgr.Beat(), audio, p.raw, p.timer, (int)p.timerRunning, p.state, (int)p.fallback,
           p.wallMs, (int)p.wallRunning, TheGame->GetSongToTaskMgrMs(), TheGame->mLastPollMs,
           song - audio, p.raw - p.timer);
    fflush(stdout);
}

int EnvInt(const char *name, int dflt) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : dflt;
}
} // namespace

extern "C" void __real__Z10SystemPollb(bool);
extern "C" void __wrap__Z10SystemPollb(bool b) { // ring: native-real
    if (gInRun) {
        int framesDone = gFramesStarted; // every earlier frame ran to its DrawRegular
        if (gNativeWindow && glfwWindowShouldClose(gNativeWindow))
            Finish(framesDone, " (window closed)", 0);
        if (gFrameCap && framesDone >= gFrameCap) Finish(framesDone, "", 0);
        if (gSecondsCap && SecondsSinceRun() >= gSecondsCap)
            Finish(framesDone, " (wall-clock cap)", 4);
        PaceFrame();
        ++gFramesStarted;
        rb3_app_determinism_frame(gFramesStarted);
        UIScreen *cur = TheUI ? TheUI->CurrentScreen() : nullptr;
        bool tr = TheUI && TheUI->InTransition();
        const bool changed = cur != gLastScreen || tr != gLastTransition || framesDone == 0;
        RB3AppPlaytestFrame(gFramesStarted, SecondsSinceRun(), ScreenName(cur),
                            tr ? ScreenName(TheUI->TransitionScreen()) : "none", changed);
        if (changed) {
            printf("rb3-app: frame %d screen=%s transition=%s (%.2f s)\n", gFramesStarted,
                   ScreenName(cur), tr ? ScreenName(TheUI->TransitionScreen()) : "none",
                   SecondsSinceRun());
            fflush(stdout);
            gLastScreen = cur;
            gLastTransition = tr;
        }
        LogFocus(cur);
        LogTour();
        LogModifiers();
        LogSongSel();
        LogOptions();
        LogPauseClock();
    }
    __real__Z10SystemPollb(b);
}

int main(int argc, char **argv) {
    rb3_app_determinism_init();
    const char *data = argc > 1 ? argv[1] : getenv("RB3_ASSETS");
    if (!data || chdir(data) != 0) {
        fprintf(stderr, "rb3-app: no data dir (argv[1] or $RB3_ASSETS): %s\n",
                data ? data : "(unset)");
        return 2;
    }
    if (access("gen/main_xbox.hdr", R_OK) != 0) {
        fprintf(stderr, "rb3-app: cannot read %s/gen/main_xbox.hdr\n", data);
        return 2;
    }
    // RB3_APP_WINDOWED=1 (Mac playtest) leaves MILO_HEADLESS unset for an interactive window.
    if (EnvInt("RB3_APP_WINDOWED", 0) == 0) setenv("MILO_HEADLESS", "1", 0);
    // Lane framerate: the clock source, chosen once. At a real frame rate (RB3AppHz() > 0)
    // TaskMgr::Poll and UIManager::Poll read their Timers as retail does (natively steady_clock, which a
    // deterministic walk makes the 1/hz-per-frame virtual clock) instead of MILO_HEADLESS's
    // fixed +1/30 s per poll, which equals time only at 30 frames a second. Chosen before
    // App::App because TaskMgr::Poll first runs inside it (Splash::Draw). MILO_HEADLESS
    // itself stays set (the engine's window and audio read it). Legacy: not called, so
    // Task.cpp and UI.cpp read MILO_HEADLESS at their first poll as before.
    if (RB3AppHz() > 0) {
        TaskMgrSetHeadlessFixedStep(false);
        UIManagerSetHeadlessFixedStep(false);
    }
    printf("rb3-app: data %s\n", data);
    rb3_app_gate("main.chdir");
    // argv for App: the program name plus everything after the data dir.
    Rb3ENativeSaveArgv(argc, argv); // {rb3e_relaunch_game} re-execs with this
    std::vector<char *> appArgs(1, argv[0]);
    for (int i = 2; i < argc; i++) appArgs.push_back(argv[i]);
    // Native RB3Enhanced layer (rb3_app_rb3e.cpp): when it is on, App's argv
    // carries `-define RB3E -define RB3E_HAS_VERSION`, which PreInitSystem's
    // OptionStr("define") loop turns into DTA macros -- where RB3E's own
    // DefinesHook injects them. Off (plain TU5): nothing is appended.
    Rb3ENativeAppendDefines(appArgs);
    int appArgc = (int)appArgs.size();
    appArgs.push_back(nullptr);
    char **appArgv = appArgs.data();
    // A49: rb3-app marks its RndText glyph pages (rndobj/Text.cpp, HX_NATIVE), so
    // the engine draws only those as text; an unnamed mesh that is not a page
    // (WorldCrowd's impostor cards, spotlight beams, ribbons, gem tails) shades
    // with its own material instead of as an alpha atlas.
    SetGameMarksTextGlyphMeshes(true);
    // A56: and every glyph page samples its atlas RGB. Retail RndText draws a
    // page with the font's own material (Text.cpp SetMat(font->GetMat())) and
    // the standard shader samples the texel's RGBA like any texture's; the
    // engine's text default routes atlas alpha into colour, which drew the
    // coloured button and icon glyphs (Y/A/RB, star, mic) as white discs.
    SetGameGlyphAtlasesKeepRGB(true);
#ifdef __EMSCRIPTEN__
    extern bool Rb3AppWebGpuPreInit(); // rb3_app_web.cpp
    if (!Rb3AppWebGpuPreInit()) {
        fprintf(stderr, "rb3-app: no WebGPU device\n");
        return 3;
    }
#endif
    App *app = new App(appArgc, appArgv);
    rb3_app_gate("App::App.complete");
    Rb3AppApplyBreakneckDeluxeDefault(); // rb3_app_native_glue.cpp (Deluxe: track speeds x1.5)
    if (gNativeWindow) glfwSetWindowTitle(gNativeWindow, "Rock Band 3 (Xbox 360)");
    const char *co = getenv("RB3_APP_CONSTRUCT_ONLY");
    const char *run = getenv("RB3_APP_RUN");
    bool wantRun = run && *run && strcmp(run, "0") != 0;
    if ((co && *co && strcmp(co, "0") != 0) || !wantRun) {
        rb3_app_check_ui_sink(); // A16 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_tex_movie(); // A17 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_net_cache_offline(); // A19 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_tex_gpu_cleanup(); // A20 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_clip_driver_prune(); // A20 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_music_library_exit(); // A21 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_object_copy(); // A21 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_pre_clear_unregister(); // A22 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_offline_game_start(); // A23 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_trans_parent_replace(); // A24 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_sphere_base_replace(); // A24 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_owner_ptr_replace(); // A26 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_bones_typeprops_replace(); // A27 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_reserved_vocal_slot(); // A25 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_spotlight_disk(); // A25 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_music_library_on_exit(); // A28 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_clip_group_replace(); // A28 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_clip_transition_drop(); // A29 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_drum_venue_lookup(); // A30 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_replace_refs_shifted_entry(); // A31 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_bones_ref_dying_compare(); // A32 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_typeprops_remove_one(); // A33 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_poll_sorter_search_id(); // A34 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_cube_tex_gpu_cleanup(); // A36 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_session_settings_unranked(); // A36 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_compress_queue_drain(); // A35 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_campaign_screen_push(); // A38 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_nonull_list_replace_drain(); // A37 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_bone_merge_repoint(); // A41 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_credits_auto_scroll(); // credits lane (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_postproc_noise_map(); // A49 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_retail_post_chain(); // A55 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_retail_post_noise(); // A58 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_gamma_space_shading(); // A60 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_retail_light_model(); // A62 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_environ_ambient_alpha(); // A73 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_unnamed_mesh_not_text(); // A49 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_cam_screen_y_down(); // A51 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_crowd_force_3d(); // A53 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_glyph_atlas_rgb(); // A56 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_lyric_line_color_kept(); // A57 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_environ_lr_fade(); // A59 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_world_end_depth_clear(); // A64 (rb3_app_gates.cpp): exits rc 7 on a failure
        rb3_app_check_album_art_path(); // A56 (rb3_app_gates.cpp): exits rc 7 on a failure
        printf("RESULT: APP CONSTRUCTED\n");
        fflush(stdout);
        fflush(stderr);
        _exit(0);
    }
    RB3AppKeyboardInit(); // rb3_app_joypad.cpp: in a window, print the keys; Ctrl+Q quits
    gFrameCap = EnvInt("RB3_APP_FRAMES", 300);
    gSecondsCap = EnvInt("RB3_APP_SECONDS", 120);
    printf("rb3-app: App::App constructed; App::Run (cap %d frames, %.0f s)\n", gFrameCap,
           gSecondsCap);
    fflush(stdout);
    signal(SIGALRM, OnStall);
    if (gSecondsCap > 0) alarm((unsigned)gSecondsCap + 15);
    clock_gettime(CLOCK_MONOTONIC, &gRunStart);
    gInRun = true;
    app->Run();
    // App::Run never returns in retail; the SystemPoll wrapper exits.
    printf("RESULT: APP RUN RETURNED after %d frames\n", gFramesStarted);
    fflush(stdout);
    _exit(6);
}
