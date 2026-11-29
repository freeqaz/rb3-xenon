// rb3-app native RB3Enhanced layer (lane rb3e-native, 2026-11-29). Native only, rb3-app only.
//
// RB3Enhanced (the owner's fork is RB3Overdrive, ../RB3Enhanced) is a DLL of
// hooks and pokes for the retail TU5 xex. Natively there is no xex to patch:
// every RB3E feature becomes ordinary C++ here (or a small HX_NATIVE arm in
// the decomp source), behind a setting read from an rb3.ini-style file. The
// first consumer is Rock Band 3 Deluxe, whose DTA takes `#ifdef RB3E`
// branches (about 110 sites) that call the RB3E DTA functions below.
//
// When the layer is ON (Rb3ENativeEnabled):
//   - RB3_APP_RB3E=1 forces it on, RB3_APP_RB3E=0 forces it off;
//   - otherwise it is on exactly when RB3 Deluxe is mounted (RB3_DELUXE_DIR).
// So a plain TU5 boot defines nothing and registers nothing: byte-for-byte the
// boot it was before this file existed.
//
// What ON does:
//   1. The DTA macros RB3E and RB3E_HAS_VERSION are defined before the system
//      config is read. RB3E does it by hooking the OptionStr("define") call in
//      PreInitSystem (RB3Enhanced/source/rb3enhanced.c:16-31, DefinesHook at
//      PORT_OPTIONSTR_DEFINE), so the game's own `while (OptionStr("define"))
//      DataSetMacro(...)` loop (src/system/os/System.cpp) sets them. Natively
//      main_app.cpp appends `-define RB3E -define RB3E_HAS_VERSION` to App's
//      argv, which reaches the same loop. RB3E_EMULATOR is NOT defined: RB3E
//      returns it only under Xenia/Dolphin, and native is not an emulator
//      (Deluxe's `#ifdef RB3E_EMULATOR` arms are emulator workarounds).
//      `#ifdef` is evaluated when a .dtb is LOADED (DataArray::Load), so this
//      has to happen before the first .dtb read; it does.
//   2. RB3E's DTA functions are registered at the tail of DataInitFuncs, where
//      RB3E's AddDTAFunctions runs (DTAFunctions.c; -Wl,--wrap=_Z13DataInitFuncsv).
//   3. Settings come from rb3.ini (Rb3ENativeConfig), same keys as RB3E's
//      assets/xbox_default_rb3.ini.
#include "rb3_app_rb3e.h"
#include "meta_band/BandSongMgr.h"
#include "meta_band/BandSongMetadata.h"
#include "meta_band/ModifierMgr.h"
#include "beatmatch/TrackType.h"
#include "math/Rand.h"
#include "utl/NativeRb3E.h"
#include "obj/Data.h"
#include "obj/DataFunc.h"
#include "os/System.h"
#include "utl/Symbol.h"
#include "xdk/xapilibi/xbase.h"
#include <arpa/inet.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <string>
#include <unistd.h>
#include <vector>

bool Rb3NativeTitleContentIsDeluxe(); // rb3_app_native_glue.cpp

// What {rb3e_build_tag} / {rb3e_commit} report. RB3E's are `git describe` of
// the DLL; natively there is no DLL, so the tag names the native layer and
// its API level instead. Deluxe prints it under "RB3Enhanced" on the title.
#define RB3E_NATIVE_BUILDTAG "native-rb3-app"
#define RB3E_NATIVE_COMMIT "rb3-xenon-native"

namespace {

Rb3ENativeConfig gConfig;
bool gConfigLoaded = false;
std::string gConfigPath;
bool gConfigFileFound = false;
std::vector<std::string> gSavedArgv; // for {rb3e_relaunch_game}

void Rb3EMsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void Rb3EMsg(const char *fmt, ...) {
    // RB3E_MSG prints "[RB3E:MSG] ..." (RB3Enhanced/include/ports.h:11).
    va_list ap;
    va_start(ap, fmt);
    printf("[RB3E:MSG] ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

// RB3E_CONFIG_BOOL (RB3Enhanced/include/config.h:14): only these spell true.
bool IniBool(const char *v) {
    return !strcmp(v, "true") || !strcmp(v, "TRUE") || !strcmp(v, "True") || !strcmp(v, "1");
}
// RB3E_CONFIG_FALSE (config.h:15): only these spell false.
bool IniFalse(const char *v) {
    return !strcmp(v, "false") || !strcmp(v, "FALSE") || !strcmp(v, "False") || !strcmp(v, "0");
}

std::string Trim(const std::string &s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// The [General] keys RB3E's INIHandler reads (RB3Enhanced/source/config.c)
// that mean something natively. Console-only sections ([Xbox360], [GoCentral],
// [Network], [HTTP], [Events], watchdog/raw-FATX) are accepted and ignored:
// they configure console plumbing the native port does not have.
void IniSet(const std::string &section, const std::string &name, const std::string &value) {
    const char *v = value.c_str();
    if (section != "General") return;
    if (name == "SongSpeedMultiplier") gConfig.songSpeedMultiplier = (float)atof(v);
    else if (name == "TrackSpeedMultiplier") gConfig.trackSpeedMultiplier = (float)atof(v);
    else if (name == "ForcedVenue") gConfig.forcedVenue = IniFalse(v) ? std::string() : value;
    else if (name == "GameOriginIcons") gConfig.gameOriginIcons = IniBool(v);
    else if (name == "UnlockClothing") gConfig.unlockClothing = IniBool(v);
    // The shipped ini spells it EnableGoldStarsOnAllDifficulties, RB3E's parser
    // reads AllowGoldOnAllDifficulties (config.c), so on a console the shipped
    // key does nothing. Both spellings are accepted here.
    else if (name == "AllowGoldOnAllDifficulties" || name == "EnableGoldStarsOnAllDifficulties")
        gConfig.goldStarsOnAllDifficulties = IniBool(v);
    else if (name == "DisableMenuMusic") gConfig.disableMenuMusic = IniBool(v);
    else if (name == "LanguageOverride") {
        if (value.size() == 3) gConfig.languageOverride = value; // RB3E_LANG_LEN
    } else if (name == "AllowSameInstrument") gConfig.allowSameInstrument = IniBool(v);
    else if (name == "DisableMissMuting") gConfig.disableMissMuting = IniBool(v);
    else if (name == "RestoreLastSong") gConfig.restoreLastSong = IniBool(v);
    // Native-only keys (not in RB3E; the console equivalents are xex pokes).
    else if (name == "FastStart") gConfig.fastStart = IniBool(v);
    else if (name == "SkipStrapScreens") gConfig.skipStrapScreens = IniBool(v);
}

void LoadConfig() {
    if (gConfigLoaded) return;
    gConfigLoaded = true;
    const char *over = getenv("RB3_APP_RB3E_INI");
    if (over && *over) {
        gConfigPath = over;
    } else {
        const char *xdg = getenv("XDG_DATA_HOME");
        if (xdg && *xdg) {
            gConfigPath = std::string(xdg) + "/rb3-app/rb3.ini";
        } else {
            const char *home = getenv("HOME");
            gConfigPath = std::string(home ? home : ".") + "/.local/share/rb3-app/rb3.ini";
        }
    }
    FILE *f = fopen(gConfigPath.c_str(), "r");
    if (!f) return; // missing file = RB3E defaults (the shipped ini's values)
    gConfigFileFound = true;
    char line[1024];
    std::string section;
    while (fgets(line, sizeof(line), f)) {
        std::string s = Trim(line);
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        if (s[0] == '[') {
            size_t close = s.find(']');
            section = Trim(s.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            continue;
        }
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        IniSet(section, Trim(s.substr(0, eq)), Trim(s.substr(eq + 1)));
    }
    fclose(f);
}

// ---- DTA functions (RB3Enhanced/source/DTAFunctions.c) ---------------------

// {print_debug x}: RB3E's DTAPrintToDebugger. RB3E prints float/int/string and
// a pointer for anything else; a symbol is printed by name here (RB3E would
// print its address). Returns 1.
DataNode DTAPrintToDebugger(DataArray *args) {
    const DataNode &n = args->Evaluate(1);
    switch (n.Type()) {
    case kDataFloat: Rb3EMsg("print_debug: %f", n.LiteralFloat()); break;
    case kDataInt: Rb3EMsg("print_debug: %i", n.LiteralInt()); break;
    case kDataString:
    case kDataSymbol: Rb3EMsg("print_debug: %s", n.LiteralStr()); break;
    default: Rb3EMsg("print_debug: (type %d)", (int)n.Type()); break;
    }
    return 1;
}

// {rb3e_api_version}: 0 (DTAGetAPIVersion, "0 - 29/09/2025 - Initial API
// version"). Deluxe's rb3e_allowed requires exactly 0.
DataNode DTAGetAPIVersion(DataArray *) { return 0; }

// {rb3e_build_tag} / {rb3e_commit}: symbols (DTAGetRB3EBuildTag/Commit).
DataNode DTAGetRB3EBuildTag(DataArray *) { return Symbol(RB3E_NATIVE_BUILDTAG); }
DataNode DTAGetRB3ECommit(DataArray *) { return Symbol(RB3E_NATIVE_COMMIT); }

// {rb3e_is_emulator}: 0 natively (RB3E_IsEmulator is a Xenia/Dolphin probe).
DataNode DTAIsEmulator(DataArray *) { return 0; }

// Speed get/set (DTAGetMusicSpeed etc.): the multipliers are stored and read
// back as RB3E does. Applying them (SpeedHooks.c) is not implemented yet.
float SpeedArg(DataArray *args, const char *fn) {
    const DataNode &n = args->Evaluate(1);
    if (n.Type() == kDataFloat) return n.LiteralFloat();
    if (n.Type() == kDataInt) return (float)n.LiteralInt();
    Rb3EMsg("Invalid type %i for %s", (int)n.Type(), fn);
    return 1.0f;
}
DataNode DTAGetMusicSpeed(DataArray *) { return gConfig.songSpeedMultiplier; }
DataNode DTAGetTrackSpeed(DataArray *) { return gConfig.trackSpeedMultiplier; }
DataNode DTAChangeMusicSpeed(DataArray *args) {
    gConfig.songSpeedMultiplier = SpeedArg(args, "rb3e_change_music_speed");
    return 1;
}
DataNode DTAChangeTrackSpeed(DataArray *args) {
    gConfig.trackSpeedMultiplier = SpeedArg(args, "rb3e_change_track_speed");
    return 1;
}

// {rb3e_set_venue "name"}: DTASetVenue; a string of at most 29 chars is
// stored as the forced venue. Returns 1 whatever happened, as RB3E does.
DataNode DTASetVenue(DataArray *args) {
    const DataNode &n = args->Evaluate(1);
    if (n.Type() == kDataString) {
        const char *venue = n.LiteralStr();
        if (!venue || strlen(venue) > 29)
            Rb3EMsg("Invalid venue string value for rb3e_set_venue");
        else
            gConfig.forcedVenue = venue;
    } else {
        Rb3EMsg("Invalid type %i for rb3e_set_venue", (int)n.Type());
    }
    return 1;
}

// {rb3e_send_event_string id data}: RB3E sends it to its events socket and
// returns 1. Natively there is no events socket: 0 (= RB3E's failure value).
DataNode DTASendModData(DataArray *) { return 0; }

// Song metadata lookups (DTAGetSongName/Artist/Album/Origin/Genre): an int
// song id in; a symbol out, or the rb3e_no_<field> symbol when the argument
// is not an int or the song manager has no metadata for the id.
BandSongMetadata *SongArg(DataArray *args, const char *fn) {
    const DataNode &n = args->Evaluate(1);
    if (n.Type() != kDataInt) {
        Rb3EMsg("Invalid types for arguments to %s! 1st: %i", fn, (int)n.Type());
        return nullptr;
    }
    if (!TheSongMgrPtr) return nullptr;
    BandSongMetadata *m = static_cast<BandSongMetadata *>(TheSongMgr.Data(n.LiteralInt()));
    if (!m) Rb3EMsg("!! FAILED TO GET SONG METADATA FOR %i !!", n.LiteralInt());
    return m;
}
DataNode DTAGetSongName(DataArray *args) {
    BandSongMetadata *m = SongArg(args, "rb3e_get_song_name");
    return m ? Symbol(m->Title()) : Symbol("rb3e_no_song_name");
}
DataNode DTAGetArtist(DataArray *args) {
    BandSongMetadata *m = SongArg(args, "rb3e_get_artist");
    return m ? Symbol(m->Artist()) : Symbol("rb3e_no_artist");
}
DataNode DTAGetAlbum(DataArray *args) {
    BandSongMetadata *m = SongArg(args, "rb3e_get_album");
    return m ? Symbol(m->Album()) : Symbol("rb3e_no_album");
}
DataNode DTAGetGenre(DataArray *args) {
    BandSongMetadata *m = SongArg(args, "rb3e_get_genre");
    return m ? m->Genre() : Symbol("rb3e_no_genre");
}
DataNode DTAGetOrigin(DataArray *args) {
    BandSongMetadata *m = SongArg(args, "rb3e_get_origin");
    return m ? m->GameOrigin() : Symbol("rb3e_no_origin");
}

// {rb3e_delete_songcache}: RB3E (xbox360_content.c RB3E_DeleteSongCache)
// XContentDelete's the song cache container it saw mounted and returns 1 on
// success, 0 otherwise; Deluxe then relaunches. Natively the container is the
// one BandSongMgr::CreateSongCacheID names (`net cache file_name` in the
// system config: user 0xFF, HDD, content type 1), deleted through the same
// XContentDelete shim the CacheMgr uses (xdk_shims.cpp).
DataNode DTADeleteSongCache(DataArray *) {
    DataArray *cfg = SystemConfig("net", "cache");
    const char *name = cfg ? cfg->FindStr("file_name") : nullptr;
    if (!name || !*name) {
        Rb3EMsg("Tried to delete a song cache, but we don't have one...");
        return 0;
    }
    XCONTENT_DATA cd;
    memset(&cd, 0, sizeof(cd));
    cd.DeviceID = 0; // the shim's hard drive
    cd.dwContentType = 1; // XCONTENTTYPE_SAVEDGAME, as CreateCacheIDForChosenDevice
    strncpy(cd.szFileName, name, sizeof(cd.szFileName));
    DWORD r = XContentDelete(0xFF, &cd, nullptr);
    if (r != 0) {
        Rb3EMsg("Song cache delete failed (%u)", (unsigned)r);
        return 0;
    }
    Rb3EMsg("Deleted song cache '%s'", name);
    return 1;
}

// {rb3e_relaunch_game}: RB3E XLaunchNewImage("default.xex") (xbox360.c).
// Natively: re-exec this binary with its original argv and environment.
// RB3_APP_RB3E_NO_RELAUNCH=1 turns it into a logged no-op (harness runs).
DataNode DTARelaunchGame(DataArray *) {
    const char *no = getenv("RB3_APP_RB3E_NO_RELAUNCH");
    if ((no && *no && strcmp(no, "0")) || gSavedArgv.empty()) {
        Rb3EMsg("rb3e_relaunch_game: relaunch suppressed%s",
                gSavedArgv.empty() ? " (argv not saved)" : " (RB3_APP_RB3E_NO_RELAUNCH)");
        return 0;
    }
    Rb3EMsg("rb3e_relaunch_game: re-executing %s", gSavedArgv[0].c_str());
    fflush(stdout);
    fflush(stderr);
    std::vector<char *> argv;
    for (std::string &a : gSavedArgv) argv.push_back(&a[0]);
    argv.push_back(nullptr);
    execv("/proc/self/exe", argv.data());
    execvp(argv[0], argv.data()); // non-Linux (no /proc): the original argv[0]
    Rb3EMsg("rb3e_relaunch_game: exec failed");
    return 0;
}

// {rb3e_local_ip}: the first up, non-loopback IPv4 address as a symbol, or
// "(not connected)" (DTALocalIP). Deluxe shows it with ":21070" on the music
// library for RB3E's HTTP server, which native does not run.
DataNode DTALocalIP(DataArray *) {
    std::string ip;
    struct ifaddrs *ifs = nullptr;
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
            if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
            char buf[INET_ADDRSTRLEN];
            const struct sockaddr_in *sin = (const struct sockaddr_in *)i->ifa_addr;
            if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
                ip = buf;
                break;
            }
        }
        freeifaddrs(ifs);
    }
    return Symbol(ip.empty() ? "(not connected)" : ip.c_str());
}

void AddDTAFunctions() {
    DataRegisterFunc("print_debug", DTAPrintToDebugger);
    DataRegisterFunc("rb3e_api_version", DTAGetAPIVersion);
    DataRegisterFunc("rb3e_build_tag", DTAGetRB3EBuildTag);
    DataRegisterFunc("rb3e_commit", DTAGetRB3ECommit);
    DataRegisterFunc("rb3e_change_music_speed", DTAChangeMusicSpeed);
    DataRegisterFunc("rb3e_change_track_speed", DTAChangeTrackSpeed);
    DataRegisterFunc("rb3e_get_music_speed", DTAGetMusicSpeed);
    DataRegisterFunc("rb3e_get_track_speed", DTAGetTrackSpeed);
    DataRegisterFunc("rb3e_set_venue", DTASetVenue);
    DataRegisterFunc("rb3e_is_emulator", DTAIsEmulator);
    DataRegisterFunc("rb3e_relaunch_game", DTARelaunchGame);
    DataRegisterFunc("rb3e_send_event_string", DTASendModData);
    DataRegisterFunc("rb3e_get_song_name", DTAGetSongName);
    DataRegisterFunc("rb3e_get_artist", DTAGetArtist);
    DataRegisterFunc("rb3e_get_album", DTAGetAlbum);
    DataRegisterFunc("rb3e_get_origin", DTAGetOrigin);
    DataRegisterFunc("rb3e_get_genre", DTAGetGenre);
    DataRegisterFunc("rb3e_delete_songcache", DTADeleteSongCache);
    DataRegisterFunc("rb3e_local_ip", DTALocalIP);
    // Not registered: rb3e_get_song_count (RB3E counts InitSongMetadata calls
    // through a hook; nothing in Deluxe reads it), and the Xbox-only
    // rb3e_test_nav / rb3e_vc_* / rb3e_hid_install / rb3e_content_stats.
    Rb3EMsg("Added DTA functions!");
}

} // namespace

bool Rb3ENativeEnabled() {
    static int sState = -1;
    if (sState >= 0) return sState != 0;
    const char *env = getenv("RB3_APP_RB3E");
    const char *why;
    if (env && *env) {
        sState = strcmp(env, "0") != 0;
        why = sState ? "RB3_APP_RB3E=1" : "RB3_APP_RB3E=0";
    } else {
        sState = Rb3NativeTitleContentIsDeluxe() ? 1 : 0;
        why = sState ? "RB3 Deluxe is mounted" : "no Deluxe, RB3_APP_RB3E unset";
    }
    if (sState) {
        LoadConfig();
        printf("rb3-app RB3E layer: ON (%s); settings %s (%s)\n", why, gConfigPath.c_str(),
               gConfigFileFound ? "read" : "not found: RB3E defaults");
    } else if (env && *env) {
        // Off by default prints nothing, so a plain TU5 boot's log is unchanged.
        printf("rb3-app RB3E layer: off (%s)\n", why);
    }
    fflush(stdout);
    return sState != 0;
}

const Rb3ENativeConfig &Rb3ENativeSettings() {
    LoadConfig();
    return gConfig;
}

void Rb3ENativeSaveArgv(int argc, char **argv) {
    gSavedArgv.clear();
    for (int i = 0; i < argc; i++) gSavedArgv.push_back(argv[i] ? argv[i] : "");
}

void Rb3ENativeAppendDefines(std::vector<char *> &argv) {
    if (!Rb3ENativeEnabled()) return;
    // RB3E's DefinesHook answers the first three OptionStr("define") calls with
    // RB3E, RB3E_HAS_VERSION and (on an emulator only) RB3E_EMULATOR.
    static char kDefine[] = "-define";
    static char kRb3e[] = "RB3E";
    static char kHasVersion[] = "RB3E_HAS_VERSION";
    argv.push_back(kDefine);
    argv.push_back(kRb3e);
    argv.push_back(kDefine);
    argv.push_back(kHasVersion);
}

// -Wl,--wrap=_Z13DataInitFuncsv: RB3E's AddDTAFunctions runs at the tail of
// the engine's DataInitFuncs (DTAFunctions.c), so every stock DataFunc is
// registered first and an RB3E name can never be overwritten by one.
extern "C" void __real__Z13DataInitFuncsv();
extern "C" void __wrap__Z13DataInitFuncsv() {
    __real__Z13DataInitFuncsv();
    if (Rb3ENativeEnabled()) AddDTAFunctions();
}

// ---- Extra modifiers (RB3Enhanced/source/rb3enhanced.c ModifierManagerConstructorHook) ----
// RB3E push_backs its modifiers onto `$syscfg modifiers modifiers` right
// before the ModifierMgr constructor reads that list, so they appear in the
// modifier screen and `{modifier_mgr is_modifier_active ...}` knows them.
// rb3_app_gates.cpp's ModifierMgr::Init wrapper (MetaPanel::Init calls it)
// calls Rb3ENativeBeforeModifierMgrInit first, which does the same.
// No save_value / use_save_value, as RB3E (its comment: they would make
// vanilla profiles unloadable). mod_no_miss_mute is RB3E's Xbox-only one.
namespace {
const char *const kRb3EModifiers[] = {"mod_black_background", "mod_force_hopos", "mod_mirror_mode",
                                      "mod_color_shuffle",    "mod_gem_shuffle", "mod_double_bass",
                                      "mod_no_miss_mute"};

void AddRb3EModifiers() {
    DataArray *mods = SystemConfig("modifiers", "modifiers");
    if (!mods) return;
    int added = 0;
    for (const char *name : kRb3EModifiers) {
        Symbol sym(name);
        bool present = false;
        for (int i = 1; i < mods->Size() && !present; i++) {
            DataArray *m = mods->Node(i).Type() == kDataArray ? mods->Array(i) : nullptr;
            present = m && m->Size() > 0 && m->Node(0).Type() == kDataSymbol && m->Sym(0) == sym;
        }
        if (present) continue;
        DataArray *entry = new DataArray(1);
        entry->Node(0) = sym;
        mods->Insert(mods->Size(), DataNode(entry, kDataArray));
        entry->Release();
        added++;
    }
    Rb3EMsg("Adding custom modifiers... (%d added)", added);
}

bool ModActive(const char *name) {
    if (!Rb3ENativeEnabled() || !TheModifierMgr) return false;
    Modifier *m = TheModifierMgr->GetModifier(Symbol(name), false);
    return m && TheModifierMgr->IsModifierActive(m);
}
} // namespace

void Rb3ENativeBeforeModifierMgrInit() {
    if (Rb3ENativeEnabled()) AddRb3EModifiers();
}

// Test seam: RB3_APP_RB3E_MODS=mod_a,mod_b turns those modifiers on right
// after ModifierMgr::Init, as the modifier screen's toggle_modifier_enabled
// would (layer on only), so a headless walk can play with a modifier set.
void Rb3ENativeAfterModifierMgrInit() {
    const char *env = getenv("RB3_APP_RB3E_MODS");
    if (!env || !*env || !Rb3ENativeEnabled() || !TheModifierMgr) return;
    std::string list(env);
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t comma = list.find(',', pos);
        std::string name = Trim(list.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos));
        if (!name.empty()) {
            Modifier *m = TheModifierMgr->GetModifier(Symbol(name.c_str()), false);
            if (m && !m->mDefaultEnabled) TheModifierMgr->ToggleModifierEnabled(Symbol(name.c_str()));
            Rb3EMsg("RB3_APP_RB3E_MODS: %s %s", name.c_str(), m ? "enabled" : "is not a modifier");
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
}

// ---- Gem / audio / venue seams (src/system/utl/NativeRb3E.h) ---------------

// RB3E GemHooks.c WillBeNoStrumHook.
bool NativeRb3EForceHopo() { return ModActive("mod_force_hopos"); }

// RB3E GemHooks.c AddGameGemHook. Bits 0..4 of GameGem::mSlots are RB3E's
// green/red/yellow/blue/orange bitfield (its GameGem byte 0xF, MSB-first).
// Shuffle (Fisher-Yates with RandomInt(0, 0x7FFFFFFF) % (i+1), as RB3E's
// shuffleColors), then mirror (green<->orange, red<->blue).
unsigned int NativeRb3EGemSlots(unsigned int slots) {
    bool shuffle = ModActive("mod_gem_shuffle");
    bool mirror = ModActive("mod_mirror_mode");
    if (!shuffle && !mirror) return slots;
    unsigned int lane[5];
    for (int i = 0; i < 5; i++) lane[i] = (slots >> i) & 1;
    const unsigned int orig[5] = {lane[0], lane[1], lane[2], lane[3], lane[4]};
    if (shuffle) {
        for (int i = 4; i > 0; i--) {
            int j = RandomInt(0, 0x7FFFFFFF) % (i + 1);
            unsigned int t = lane[i];
            lane[i] = lane[j];
            lane[j] = t;
        }
    }
    if (mirror) {
        // RB3E mirrors from the ORIGINAL colors (origGreen etc. are read
        // before the shuffle), so with both on, mirror wins for 4 of 5 lanes.
        lane[0] = orig[4];
        lane[1] = orig[3];
        lane[3] = orig[1];
        lane[4] = orig[0];
    }
    unsigned int out = slots & ~0x1Fu;
    for (int i = 0; i < 5; i++) out |= lane[i] << i;
    static int sLogged = 0; // the first few rewrites, so a run shows the modifier acted
    if (sLogged < 6 && out != slots) {
        sLogged++;
        Rb3EMsg("gem slots 0x%02x -> 0x%02x (%s%s)", slots & 0x1F, out & 0x1F, shuffle ? "shuffle " : "",
                mirror ? "mirror" : "");
    }
    return out;
}

// RB3E GemHooks.c GetWidgetByNameHook: a gem widget name is replaced by a
// random one of its own family (5 guitar, 5 guitar-HOPO, 4 drum, 4 cymbal).
Symbol NativeRb3EGemWidget(Symbol name) {
    if (!ModActive("mod_color_shuffle")) return name;
    static const char *const kGuitar[] = {"gem_green.wid", "gem_red.wid", "gem_yellow.wid", "gem_blue.wid",
                                          "gem_orange.wid"};
    static const char *const kHopo[] = {"gem_green_hopo.wid", "gem_red_hopo.wid", "gem_yellow_hopo.wid",
                                        "gem_blue_hopo.wid", "gem_orange_hopo.wid"};
    static const char *const kDrum[] = {"drum_red.wid", "drum_yellow.wid", "drum_blue.wid", "drum_green.wid"};
    static const char *const kCymbal[] = {"cymbal_gem_red.wid", "cymbal_gem_yellow.wid", "cymbal_gem_blue.wid",
                                          "cymbal_gem_green.wid"};
    struct Family {
        const char *const *names;
        int n;
    };
    const Family families[] = {{kGuitar, 5}, {kHopo, 5}, {kDrum, 4}, {kCymbal, 4}};
    const char *s = name.Str();
    for (const Family &f : families) {
        for (int i = 0; i < f.n; i++) {
            if (!strcmp(s, f.names[i])) return Symbol(f.names[RandomInt(0, f.n)]);
        }
    }
    return name;
}

// RB3E GemHooks.c GetSlotColorHook: one of the five guitar colors becomes a
// random one of the five (other slot colors, e.g. pro keys, are kept).
const char *NativeRb3ESlotColor(const char *color) {
    if (!color || !ModActive("mod_color_shuffle")) return color;
    static const char *const kColors[] = {"green", "red", "yellow", "blue", "orange"};
    for (const char *c : kColors) {
        if (!strcmp(color, c)) return kColors[RandomInt(0, 5)];
    }
    return color;
}

// RB3E SongParserHooks.c SongParserPitchToSlotHook: with mod_double_bass, on
// a drum track, MIDI pitch 95 (the 2x-bass note) that the retail mapping put
// at difficulty 4 becomes expert (3), slot 0 (the kick).
bool NativeRb3EPitchToSlot(int trackType, int pitch, int &diff, int &slot) {
    if (trackType != kTrackDrum || pitch != 95 || diff != 4) return false;
    if (!ModActive("mod_double_bass")) return false;
    diff = 3;
    slot = 0;
    return true;
}

// RB3E GemHooks.c MA_MuteTrackHook (Xbox): rb3.ini DisableMissMuting or the
// mod_no_miss_mute modifier.
bool NativeRb3ENoMissMute() {
    if (!Rb3ENativeEnabled()) return false;
    return gConfig.disableMissMuting || ModActive("mod_no_miss_mute");
}

// RB3E rb3enhanced.c SetVenueHook: mod_black_background -> "none", then a
// non-empty rb3.ini ForcedVenue (or {rb3e_set_venue}) wins.
Symbol NativeRb3EVenue(Symbol venue) {
    if (!Rb3ENativeEnabled()) return venue;
    if (ModActive("mod_black_background")) venue = Symbol("none");
    if (!gConfig.forcedVenue.empty()) venue = Symbol(gConfig.forcedVenue.c_str());
    return venue;
}
