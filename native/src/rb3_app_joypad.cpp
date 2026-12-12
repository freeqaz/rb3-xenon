// rb3-app joypad layer (lane A14, 2026-11-22). Native only, rb3-app only; it
// replaces native/src/platform/Joypad_Stub.cpp in rb3-app (native/CMakeLists.txt).
//
// Retail's 360 joypad back end is Joypad_Xbox.cpp over Joypad_Xinput.cpp
// (band.exe TU5, base 0x82000000):
//   JoypadInit      0x8252A440  SystemConfig("joypad") -> JoypadInitCommon
//                               (0x82526760) -> JoypadInitXboxPCDeadzone
//                               (0x82531D90) -> JoypadResetXboxPC(4) (0x825323C0)
//                               -> XinputJoypadThreadStart (0x8252A3D8)
//   JoypadReset     0x82529AB0  `li r3,4 ; b JoypadResetXboxPC`; UserMgr's
//                               SetTheUserMgr tail-calls it (0x825231E0), which
//                               is when the local users exist to be bound
//   JoypadPoll      0x82529AE0  `b JoypadPollCommon` (0x82526A00)
//   JoypadTerminate 0x82529AB8  XinputJoypadThreadDestruction (0x82529A60) ->
//                               JoypadTerminateCommon (0x82524838)
//   ReadSingleJoypad 0x82529AF8 copies the raw HID report, then defers to
//                               ReadSingleXinputJoypad(pad, pad, ...)
// JoypadPollCommon calls ReadSingleJoypad for each pad and turns the result
// into JoypadData and ButtonDown/ButtonUp/JoypadConnection messages, with the
// pad's bound user (JoypadResetXboxPC: local user i <-> pad i). All of that is
// src/ code compiled into rb3-app unchanged (os/Joypad.cpp, os/Joypad_Xinput.cpp).
//
// This file supplies only what Joypad_Xbox.cpp's XInput thread did, with the
// native input source in place of the hardware: GetXinputSinceLastFrame
// (retail 0x825298E0) hands back pad state, and XInputGetCapabilities describes
// the pad. Nothing else is invented, so binding, actions and messages are
// retail's.
//
// The native input sources are the shared engine's, through its game-agnostic
// platform/JoypadNativeSource.h (JoypadNativeSourceAdvance once per poll,
// JoypadNativeSourceRead once per pad): headless, the MILO_INPUT_SCRIPT script
// on pad 0 (`N button`, `+N button`, `wait_screen name`, `wake`, `highlight`;
// MILO_INPUT_LOG=1 logs each scripted poll here); in a GLFW window, the
// keyboard as pad 0 and a GLFW gamepad on any pad. A pad no source drives
// reads as unplugged (dwPacketNumber -1), which is retail with no controller:
// a headless run with no script boots unchanged.
#include "os/Joypad.h"
#include "os/Joypad_Xbox.h"
#include "os/Joypad_Xinput.h"
#include "os/System.h"
#include "os/UserMgr.h"
#include "os/User.h"
#include "os/Debug.h"
#include "ui/UI.h"
#include "platform/JoypadKeyMap.h"
#include "platform/JoypadNativeSource.h"
#include "platform/JoypadScriptHook.h"
#if defined(__APPLE__) || defined(__linux__)
#include "CrkdGuitar.h"
#endif
#ifdef __linux__
#include "HxDrums.h"
#endif
#include "xdk/xapilibi/xinput.h"
#ifdef __EMSCRIPTEN__
#include <emscripten/em_asm.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// The A14 gate (rb3_app_joypad_gate.cpp): a no-op unless RB3_APP_JOYPAD_GATE=1.
void RB3AppJoypadGateInstall();
void RB3AppJoypadGatePoll(int poll);
// rb3_app_chartplay.cpp (lane chartplay): RB3_APP_CHARTPLAY=1 plays pad 0's chart.
bool RB3AppChartPlayOn();
unsigned int RB3AppChartPlayButtons(int pad, int poll);
bool RB3AppChartPlayLog();
void RB3AppChartPlayAfterPoll(int poll);
const unsigned char *RB3AppChartPlayRaw(int pad); // lane chartplay2: keys / pro guitar report
bool RB3AppChartPlayAxes(int pad, short *rx, short *ry); // lane codawalk: whammy / tilt

#if defined(__APPLE__) || defined(__linux__)
extern GLFWwindow *gNativeWindow;
#endif

namespace {
JoypadNativePadState gPad[kNumJoypads];
int gKeyboardPad = -1; // lane rbx-kbd: the keyboard's pad in a window; -1 none
bool IsKeyboardPad(int pad) { return pad >= 0 && pad == gKeyboardPad; }
#if defined(__APPLE__) || defined(__linux__)
BYTE PadSubType();
milo::CrkdGuitars<kNumJoypads> gCrkdGuitars;
bool gCrkdActive[kNumJoypads];
unsigned gLastOverdriveInputs[kNumJoypads];
#endif
#ifdef __linux__
milo::HxDrumKits<kNumJoypads> gHxDrums;
bool gDrumActive[kNumJoypads];

// A Harmonix 360 drum kit (HxDrums.h) drives its pad as the XInput drum kit it
// is: XInputGetCapabilities reports subtype 8, which SetupHXDrums reads as
// kJoypadXboxDrumsRb2 (hx_drums_xbox_rb2), and the buttons and velocity sticks
// pass through in 360 order.
void ReadHxDrums(int pad, const milo::HxDrumState &kit, bool assign) {
    const bool active = assign && kit.connected;
    if (gDrumActive[pad] != active) {
        gDrumActive[pad] = active;
        JoypadInvalidateXinputCaps(pad);
    }
    if (!active) return;
    static const int kBits[11] = {kPad_Xbox_A,  kPad_Xbox_B, kPad_Xbox_X, kPad_Xbox_Y,
                                  kPad_Xbox_LB, kPad_Xbox_RB, kPad_Select, kPad_Start,
                                  -1 /* Guide */, kPad_Xbox_LS, kPad_Xbox_RS};
    JoypadNativePadState &state = gPad[pad];
    state = JoypadNativePadState{};
    state.connected = true;
    state.hasSticks = true;
    memcpy(state.sticks, kit.sticks, sizeof state.sticks);
    for (int i = 0; i < 11; ++i)
        if ((kit.buttons & (1u << i)) && kBits[i] >= 0) state.buttons |= 1u << kBits[i];
    if (kit.hat & GLFW_HAT_UP) state.buttons |= 1u << kPad_DUp;
    if (kit.hat & GLFW_HAT_DOWN) state.buttons |= 1u << kPad_DDown;
    if (kit.hat & GLFW_HAT_LEFT) state.buttons |= 1u << kPad_DLeft;
    if (kit.hat & GLFW_HAT_RIGHT) state.buttons |= 1u << kPad_DRight;
}

#endif // __linux__
#if defined(__APPLE__) || defined(__linux__)
// (The drum kit is Linux-only; everything below is both platforms'. Until
// rbx-kbd the __linux__ block above ran on to here, so a macOS build of
// rb3-app had no ReadCrkdGuitar or ReadKeyboardGuitar, which JoypadPoll calls.)

void ReadCrkdGuitar(int pad, const milo::CrkdGuitarState &guitar, bool assign, int poll) {
    const bool active = assign && guitar.connected;
    if (gCrkdActive[pad] != active) {
        gCrkdActive[pad] = active;
        JoypadInvalidateXinputCaps(pad);
    }
    using Guitar = milo::CrkdGuitarState;
    const unsigned sources = active ? guitar.buttons & (Guitar::Tilt | Guitar::Select) : 0;
    if (sources != gLastOverdriveInputs[pad]) {
        gLastOverdriveInputs[pad] = sources;
        static const bool trace = getenv("RB3_APP_PLAYTEST_DIR") != nullptr;
        if (trace) fprintf(stderr, "rb3-playtest: poll %d crkd pad %d tilt=%d select=%d\n",
                           poll, pad, !!(sources & Guitar::Tilt), !!(sources & Guitar::Select));
    }
    if (!active) return;

    const unsigned b = guitar.buttons;
    JoypadNativePadState &state = gPad[pad];
    state = JoypadNativePadState{};
    state.connected = true;
    state.hasSticks = true;
    state.sticks[0][1] = -guitar.whammy;
    // TU5's Xbox guitar uses traditional_whammy_val = -(RX + 1) / 2.
    state.sticks[1][0] = 2.0f * guitar.whammy - 1.0f;
    // The Xbox guitar reads tilt from RY in gameplay. Select is a separate
    // button so tilting never emits the menu's lefty-toggle action.
    state.sticks[1][1] = b & Guitar::Tilt ? -1.0f : 0.0f;
    state.buttons = (b & Guitar::Green ? 1u << kPad_Xbox_A : 0) |
                    (b & Guitar::Red ? 1u << kPad_Xbox_B : 0) |
                    (b & Guitar::Yellow ? 1u << kPad_Xbox_Y : 0) |
                    (b & Guitar::Blue ? 1u << kPad_Xbox_X : 0) |
                    (b & Guitar::Orange ? 1u << kPad_Xbox_LB : 0) |
                    (b & Guitar::Select ? 1u << kPad_Select : 0) |
                    (b & Guitar::Start ? 1u << kPad_Start : 0) |
                    (b & Guitar::Up ? 1u << kPad_DUp : 0) |
                    (b & Guitar::Down ? 1u << kPad_DDown : 0) |
                    (b & Guitar::Left ? 1u << kPad_DLeft : 0) |
                    (b & Guitar::Right ? 1u << kPad_DRight : 0);
}
#endif

DWORD gPacket = 0;
unsigned int gChart[kNumJoypads]; // this poll's RB3_APP_CHARTPLAY levels, per pad

bool InputLogEnabled() {
    static const bool on = [] {
        const char *v = getenv("MILO_INPUT_LOG");
        return v && v[0] && strcmp(v, "0") != 0;
    }();
    return on;
}

// The script's waits (wait_screen, highlight) see TheUI: the current screen's
// name and whether a transition is running.
bool ScriptUi(const char **screen, bool *inTransition) {
    if (!TheUI) return false;
    *screen = TheUI->CurrentScreen() ? TheUI->CurrentScreen()->Name() : nullptr;
    *inTransition = TheUI->InTransition();
    return true;
}

short StickToThumb(float v, bool flip) {
    // GLFW: -1..1, y positive down. XInput: -32768..32767, y positive up.
    const float axis = flip ? -v : v;
    float f = axis * (axis < 0.0f ? 32768.0f : 32767.0f);
    if (f > 32767.0f) f = 32767.0f;
    if (f < -32768.0f) f = -32768.0f;
    return (short)f;
}

BYTE TriggerByte(const JoypadNativePadState &s, int i, JoypadButton bit) {
    // ReadSingleXinputJoypad (Joypad_Xinput.cpp) presses kPad_L2/kPad_R2 for any
    // nonzero trigger on an analog pad and clears them at zero, so the byte is
    // nonzero exactly when the engine's source pressed the trigger's button (its
    // 0.3 threshold): a scripted or keyboard LT/RT is a fully pulled trigger, a
    // GLFW trigger past the threshold keeps its analog value.
    if (!(s.buttons & (1u << bit))) return 0;
    if (!s.hasTriggers) return 0xFF;
    float f = s.triggers[i] * 255.0f;
    if (f < 1.0f) f = 1.0f;
    if (f > 255.0f) f = 255.0f;
    return (BYTE)f;
}
} // namespace

// RB3_APP_EXTRA_PADS (lane bandwalk, 2026-11-23): opt-in extra natively driven
// pads, so one headless walk can play a 2-4 player band. Unset, nothing below
// runs and pads 1-3 read as unplugged, as before.
//
//   RB3_APP_EXTRA_PADS=KIND=SCRIPT[,KIND=SCRIPT...]
//
// names pads 1, 2, 3 in order. KIND is gamepad, guitar, drums, keys or proguitar, the same
// XInput subtypes RB3_APP_JOYPAD_KIND gives pad 0 (a bass player is a guitar pad
// that picks bass in the overshell). SCRIPT is that pad's own input script in
// the engine's MILO_INPUT_SCRIPT grammar, subset: `wait_screen NAME`, `+N
// button` (N polls after this pad's last satisfied wait), `N button` (poll N),
// `#` comments, and the engine's button names. A press lasts one poll, a wait
// gives up after 1800 polls and goes on, as the engine's do. The pad's state goes
// through the same retail path as pad 0: GetXinputSinceLastFrame here, then
// ReadSingleXinputJoypad and JoypadPollCommon, so the press reaches the game as
// a ButtonDownMsg from local user N (JoypadResetXboxPC binds user N to pad N).
// Joining the band is the game's own overshell flow, driven by those presses.
namespace {
struct ExtraStep {
    bool wait; // wait_screen
    bool relative;
    int frame;
    int button;
    char screen[64];
};
struct ExtraPad {
    bool on;
    BYTE subtype;
    std::vector<ExtraStep> steps;
    size_t cursor;
    bool waiting;
    int waitStart;
    int satisfied; // poll of the last satisfied (or timed-out) wait, -1 before any
};
ExtraPad gExtra[kNumJoypads];
int gNumExtra = 0;

int ExtraButtonBit(const char *n) {
    // The engine's ParseButtonName (JoypadNativeSource.cpp), name for name.
    static const struct { const char *name; int bit; } kNames[] = {
        {"confirm", kPad_X}, {"a", kPad_X}, {"cancel", kPad_Circle}, {"b", kPad_Circle},
        {"start", kPad_Start}, {"option", kPad_Select}, {"back", kPad_Select},
        {"select", kPad_Select}, {"up", kPad_DUp}, {"down", kPad_DDown}, {"left", kPad_DLeft},
        {"right", kPad_DRight}, {"l1", kPad_L1}, {"lb", kPad_L1}, {"r1", kPad_R1},
        {"rb", kPad_R1}, {"l2", kPad_L2}, {"lt", kPad_L2}, {"r2", kPad_R2}, {"rt", kPad_R2},
        {"x", kPad_Square}, {"y", kPad_Tri}, {"l3", kPad_L3}, {"ls", kPad_L3},
        {"r3", kPad_R3}, {"rs", kPad_R3},
    };
    for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++)
        if (!strcmp(n, kNames[i].name)) return kNames[i].bit;
    return -1;
}

[[noreturn]] void ExtraFail(const char *what, const char *arg) {
    fprintf(stderr, "rb3-app joypad: RB3_APP_EXTRA_PADS: %s '%s'\n", what, arg);
    fflush(stderr);
    _Exit(2);
}

// The XInput subtype of each pad kind (RB3_APP_JOYPAD_KIND and
// RB3_APP_EXTRA_PADS share it); 0 for an unknown kind.
BYTE KindToSubType(const char *v) {
    if (!strcmp(v, "gamepad")) return 1;  // XINPUT_DEVSUBTYPE_GAMEPAD
    if (!strcmp(v, "guitar")) return 6;   // XINPUT_DEVSUBTYPE_GUITAR
    if (!strcmp(v, "drums")) return 8;    // XINPUT_DEVSUBTYPE_DRUM_KIT
    if (!strcmp(v, "keys")) return 15;    // the keytar's subtype (SetupHXKeytar)
    if (!strcmp(v, "proguitar")) return 25; // the pro guitar's (SetupHXRealGuitar)
    return 0;
}
#define RB3_APP_KINDS "gamepad, guitar, drums, keys or proguitar"

BYTE KindSubType(const char *v) {
    BYTE sub = KindToSubType(v);
    if (!sub) ExtraFail("kind is not " RB3_APP_KINDS ":", v);
    return sub;
}

void LoadExtraScript(ExtraPad &x, int pad, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) ExtraFail("cannot open script", path);
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (char *h = strchr(line, '#')) *h = 0;
        ExtraStep st = {};
        char a[64];
        if (sscanf(line, " wait_screen %63s", st.screen) == 1) {
            st.wait = true;
            x.steps.push_back(st);
            continue;
        }
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n' || *p == '\r') continue;
        if (*p == '+') {
            st.relative = true;
            p++;
        }
        if (sscanf(p, "%d %63s", &st.frame, a) != 2) ExtraFail("cannot parse line", line);
        st.button = ExtraButtonBit(a);
        if (st.button < 0) ExtraFail("unknown button", a);
        x.steps.push_back(st);
    }
    fclose(f);
    printf("rb3-app joypad: extra pad %d (subtype %d): %d directives from '%s'\n", pad,
           (int)x.subtype, (int)x.steps.size(), path);
    fflush(stdout);
}

void ExtraPadsInit() {
    static bool done = false;
    if (done) return;
    done = true;
    const char *v = getenv("RB3_APP_EXTRA_PADS");
    if (!v || !v[0]) return;
    std::string all(v);
    size_t pos = 0;
    int pad = 1;
    while (pos <= all.size()) {
        size_t comma = all.find(',', pos);
        std::string item = all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = comma == std::string::npos ? all.size() + 1 : comma + 1;
        if (item.empty()) continue;
        if (pad >= kNumJoypads) ExtraFail("more than three extra pads:", v);
        size_t eq = item.find('=');
        if (eq == std::string::npos) ExtraFail("item is not KIND=SCRIPT:", item.c_str());
        ExtraPad &x = gExtra[pad];
        x.on = true;
        x.subtype = KindSubType(item.substr(0, eq).c_str());
        x.cursor = 0;
        x.waiting = false;
        x.satisfied = -1;
        LoadExtraScript(x, pad, item.substr(eq + 1).c_str());
        pad++;
    }
    gNumExtra = pad - 1;
}

// The engine's GetScriptedButtons, for one extra pad.
unsigned int ExtraButtons(int pad, int poll) {
    ExtraPad &x = gExtra[pad];
    unsigned int buttons = 0;
    while (x.cursor < x.steps.size()) {
        ExtraStep &st = x.steps[x.cursor];
        if (st.wait) {
            if (!x.waiting) {
                x.waiting = true;
                x.waitStart = poll;
            }
            const char *screen = nullptr;
            bool tr = false;
            bool ok = ScriptUi(&screen, &tr) && screen && !tr && !strcmp(screen, st.screen);
            if (ok || poll - x.waitStart > 1800) {
                printf("rb3-app joypad: pad %d wait_screen '%s' %s at poll %d\n", pad, st.screen,
                       ok ? "satisfied" : "TIMEOUT", poll);
                x.waiting = false;
                x.satisfied = poll;
                x.cursor++;
                continue;
            }
            break;
        }
        int target = st.relative ? (x.satisfied >= 0 ? x.satisfied + st.frame : st.frame) : st.frame;
        if (poll < target) break;
        if (poll == target) buttons |= 1u << st.button;
        x.cursor++;
    }
    return buttons;
}
} // namespace

int RB3AppExtraPadCount() {
    ExtraPadsInit();
    return gNumExtra;
}

void JoypadInit() {
    DataArray *cfg = SystemConfig("joypad");
    JoypadInitCommon(cfg);
    JoypadInitXboxPCDeadzone(cfg);
    JoypadReset();
    // XinputJoypadThreadStart: no XInput thread natively. The sources are read
    // on the frame, in JoypadPoll.
    JoypadScriptSetUiQuery(ScriptUi);
    JoypadNativeSourceInit();
    ExtraPadsInit();
    RB3AppJoypadGateInstall();
}

void JoypadReset() { JoypadResetXboxPC(4); }

#if defined(__APPLE__) || defined(__linux__)
namespace {
// RB3_APP_FAKE_INSTRUMENT=guitar|drums (lane rbx-kbd, test seam): pad 0 reads as
// an idle CRKD guitar (its USB dongle plugged in, the guitar away: the owner's
// GPD) or an idle Harmonix drum kit, when no real one is on pad 0. Window mode
// only, as the real instruments are. Lets a real-window run on a box with no
// instrument check what the keyboard does next to one; unset, nothing changes.
int FakeInstrument() { // 0 none, 1 guitar, 2 drums
    static const int kind = [] {
        const char *v = getenv("RB3_APP_FAKE_INSTRUMENT");
        if (!v || !v[0]) return 0;
        int k = !strcmp(v, "guitar") ? 1 : !strcmp(v, "drums") ? 2 : -1;
        if (k < 0) {
            fprintf(stderr, "rb3-app joypad: RB3_APP_FAKE_INSTRUMENT=%s is not guitar or drums\n", v);
            fflush(stderr);
            _Exit(2);
        }
        fprintf(stderr, "rb3-app joypad: RB3_APP_FAKE_INSTRUMENT=%s: an idle %s on pad 0\n", v,
                k == 1 ? "CRKD guitar" : "Harmonix drum kit");
        return k;
    }();
    return kind;
}

// RB3_APP_FAKE_INSTRUMENT_INPUT=FILE (lane rbx-kbd2, test seam, with
// RB3_APP_FAKE_INSTRUMENT=guitar): the fake guitar's held buttons, re-read from
// FILE once a poll: names separated by spaces, of green red yellow blue orange
// start select up down left right tilt (up / down strum in a song); an empty
// file holds nothing. A driver outside the process plays the guitar player who
// owns pad 0 and leads, as the owner's CRKD guitar does, while the keyboard
// drops in beside it. Unset, the guitar stays idle.
milo::CrkdGuitarState gFakeGuitar = [] {
    milo::CrkdGuitarState g;
    g.connected = true;
    return g;
}();

void FakeGuitarRefresh() {
    static const char *path = getenv("RB3_APP_FAKE_INSTRUMENT_INPUT");
    gFakeGuitar = milo::CrkdGuitarState{};
    gFakeGuitar.connected = true;
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[256];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    using Guitar = milo::CrkdGuitarState;
    static const struct { const char *name; unsigned bit; } kNames[] = {
        {"green", Guitar::Green}, {"red", Guitar::Red},       {"yellow", Guitar::Yellow},
        {"blue", Guitar::Blue},   {"orange", Guitar::Orange}, {"start", Guitar::Start},
        {"select", Guitar::Select}, {"up", Guitar::Up},       {"down", Guitar::Down},
        {"left", Guitar::Left},   {"right", Guitar::Right},   {"tilt", Guitar::Tilt},
    };
    char *save = nullptr;
    for (char *t = strtok_r(buf, " \t\r\n", &save); t; t = strtok_r(nullptr, " \t\r\n", &save)) {
        bool known = false;
        for (const auto &k : kNames)
            if (!strcmp(t, k.name)) {
                gFakeGuitar.buttons |= k.bit;
                known = true;
            }
        if (!known) {
            fprintf(stderr, "rb3-app joypad: RB3_APP_FAKE_INSTRUMENT_INPUT: unknown button '%s'\n", t);
            fflush(stderr);
        }
    }
}

const milo::CrkdGuitarState &CrkdGuitarOn(int pad) {
    if (pad == 0 && !gCrkdGuitars[0].connected && FakeInstrument() == 1) return gFakeGuitar;
    return gCrkdGuitars[pad];
}
} // namespace
#endif
#ifdef __linux__
namespace {
const milo::HxDrumState &HxDrumsOn(int pad) {
    static milo::HxDrumState fake;
    if (pad == 0 && !gHxDrums[0].connected && FakeInstrument() == 2) {
        fake = milo::HxDrumState{};
        fake.connected = true;
        return fake;
    }
    return gHxDrums[pad];
}
} // namespace
#endif

#if defined(__APPLE__) || defined(__linux__)
// The keyboard as its own player (lane rbx-kbd, 2026-12-12). In a window the
// engine reads the keyboard as part of pad 0 (JoypadNativeSourceRead), and
// until rbx-kbd that was rb3-app's keyboard too, so a CRKD guitar or drum kit
// that took pad 0 (ReadCrkdGuitar / ReadHxDrums replace the pad's state) left
// the keyboard with no pad at all: the owner's GPD session, guitar dongle
// plugged in and guitar away, sat on splash_screen for 1,802 frames.
//
// Now the keyboard is a controller of its own, on the first pad no real
// controller owns (a CRKD guitar, a drum kit, a GLFW gamepad on that
// joystick, an RB3_APP_EXTRA_PADS script): pad 0 with nothing plugged in, pad 1
// next to a guitar on pad 0. It stays on that pad until a controller claims
// it, then moves to the next free one (a controller always wins; two sources
// never share a pad). It does not move back down when a lower pad frees up:
// its player would change seats mid-session. Like any controller it is
// connected but not joined: Enter (A, green) or Space (Start) joins it through
// the game's own overshell, as on a console.
//
// It reports as a guitar (XInput subtype 6, strat_xbox) whatever
// RB3_APP_JOYPAD_KIND says about gamepads: RB3_APP_KEYBOARD_KIND takes the same
// kinds, default guitar. The engine's map (platform/JoypadKeyMap.h) gives the
// menu keys; on a gameplay screen a guitar keyboard adds the fret row and the
// strum keys below, the Wii port's keys (../rb3 rb3_joypad_native.cpp and its
// web build): frets 1-5 or A S D F G, strum J / K (and Up / Down, the D-pad).
//
// The keyboard is read HERE, before the engine's pad-0 read: GLFW sticky keys
// keep a tap "pressed" until one read, so the first reader gets the taps. The
// engine's read then holds only gamepad 0 (recomputed below, as the engine
// maps it) and the keyboard's held keys, which are dropped. Ctrl+Q (the
// engine's quit chord) closes the window.
namespace {

const struct KeyboardGuitarKey {
    int key;
    JoypadButton button;
} kKeyboardGuitarKeys[] = {
    {GLFW_KEY_1, kPad_Xbox_A},  {GLFW_KEY_A, kPad_Xbox_A},  // green
    {GLFW_KEY_2, kPad_Xbox_B},  {GLFW_KEY_S, kPad_Xbox_B},  // red
    {GLFW_KEY_3, kPad_Xbox_Y},  {GLFW_KEY_D, kPad_Xbox_Y},  // yellow
    {GLFW_KEY_4, kPad_Xbox_X},  {GLFW_KEY_F, kPad_Xbox_X},  // blue
    {GLFW_KEY_5, kPad_Xbox_LB}, {GLFW_KEY_G, kPad_Xbox_LB}, // orange
    {GLFW_KEY_J, kPad_DUp},     {GLFW_KEY_K, kPad_DDown},   // strum up / down
};

BYTE KeyboardSubType() {
    static const BYTE sub = [] {
        const char *v = getenv("RB3_APP_KEYBOARD_KIND");
        if (!v || !v[0]) return (BYTE)6;
        BYTE k = KindToSubType(v);
        if (k) return k;
        fprintf(stderr, "rb3-app joypad: RB3_APP_KEYBOARD_KIND=%s is not " RB3_APP_KINDS "\n", v);
        fflush(stderr);
        _Exit(2);
    }();
    return sub;
}

struct KeySnapshot {
    bool read[GLFW_KEY_LAST + 1];
    bool down[GLFW_KEY_LAST + 1];
};

bool SnapshotKey(int key, void *ctx) { // each key read at most once per poll
    KeySnapshot *s = (KeySnapshot *)ctx;
    if (key < GLFW_KEY_SPACE || key > GLFW_KEY_LAST) return false;
    if (!s->read[key]) {
        s->read[key] = true;
        s->down[key] = glfwGetKey(gNativeWindow, key) == GLFW_PRESS;
    }
    return s->down[key];
}

void QuitKey() { glfwSetWindowShouldClose(gNativeWindow, GLFW_TRUE); }

// The keyboard pad's buttons this poll. Every guitar key is read on every poll,
// so a tap in a menu does not linger as a sticky press into the song.
unsigned ReadKeyboard() {
    static GLFWwindow *sticky = nullptr;
    if (sticky != gNativeWindow) {
        glfwSetInputMode(gNativeWindow, GLFW_STICKY_KEYS, GLFW_TRUE);
        sticky = gNativeWindow;
    }
    static KeySnapshot snap;
    memset(&snap, 0, sizeof snap);
    unsigned buttons = JoypadKeyboardButtons(SnapshotKey, &snap); // 0 under Ctrl/Alt/Super
    static bool quitWasHeld = false;
    const bool quit = JoypadKeyboardQuitChordHeld(SnapshotKey, &snap);
    if (quit && !quitWasHeld) {
        printf("rb3-app joypad: Ctrl+Q: quitting\n");
        fflush(stdout);
        QuitKey();
    }
    quitWasHeld = quit;
    unsigned guitar = 0;
    for (const auto &k : kKeyboardGuitarKeys)
        if (SnapshotKey(k.key, &snap)) guitar |= 1u << k.button;
    const bool hostChord = SnapshotKey(GLFW_KEY_LEFT_CONTROL, &snap) ||
                           SnapshotKey(GLFW_KEY_RIGHT_CONTROL, &snap) ||
                           SnapshotKey(GLFW_KEY_LEFT_ALT, &snap) ||
                           SnapshotKey(GLFW_KEY_RIGHT_ALT, &snap) ||
                           SnapshotKey(GLFW_KEY_LEFT_SUPER, &snap) ||
                           SnapshotKey(GLFW_KEY_RIGHT_SUPER, &snap);
    if (!guitar || hostChord) return buttons;
    if (KeyboardSubType() != 6 || !TheUI || !TheUI->CurrentScreen()) return buttons;
    const char *screen = TheUI->CurrentScreen()->Name();
    if (strcmp(screen, "game_screen") && strcmp(screen, "practice_game_screen")) return buttons;
    return buttons | guitar;
}

// A GLFW gamepad's buttons, as the engine's JoypadNativeSourceRead maps them
// (milo-native-engine src/platform/JoypadNativeSource.cpp, "Windowed mode: GLFW
// Gamepad", trigger threshold 0.3): needed for joystick 0 only, whose engine
// read also carries the keyboard.
unsigned GamepadButtons(int jid) {
    GLFWgamepadstate g;
    if (!glfwJoystickIsGamepad(jid) || !glfwGetGamepadState(jid, &g)) return 0;
    static const struct { int glfw; JoypadButton button; } kMap[] = {
        {GLFW_GAMEPAD_BUTTON_A, kPad_X},          {GLFW_GAMEPAD_BUTTON_B, kPad_Circle},
        {GLFW_GAMEPAD_BUTTON_X, kPad_Square},     {GLFW_GAMEPAD_BUTTON_Y, kPad_Tri},
        {GLFW_GAMEPAD_BUTTON_LEFT_BUMPER, kPad_L1}, {GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER, kPad_R1},
        {GLFW_GAMEPAD_BUTTON_BACK, kPad_Select},  {GLFW_GAMEPAD_BUTTON_START, kPad_Start},
        {GLFW_GAMEPAD_BUTTON_LEFT_THUMB, kPad_L3}, {GLFW_GAMEPAD_BUTTON_RIGHT_THUMB, kPad_R3},
        {GLFW_GAMEPAD_BUTTON_DPAD_UP, kPad_DUp},  {GLFW_GAMEPAD_BUTTON_DPAD_DOWN, kPad_DDown},
        {GLFW_GAMEPAD_BUTTON_DPAD_LEFT, kPad_DLeft}, {GLFW_GAMEPAD_BUTTON_DPAD_RIGHT, kPad_DRight},
    };
    unsigned buttons = 0;
    for (const auto &m : kMap)
        if (g.buttons[m.glfw]) buttons |= 1u << m.button;
    if ((g.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] + 1.0f) * 0.5f > 0.3f) buttons |= 1u << kPad_L2;
    if ((g.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] + 1.0f) * 0.5f > 0.3f) buttons |= 1u << kPad_R2;
    return buttons;
}

// Which pads a real controller owns this poll, and so where the keyboard goes.
void ChooseKeyboardPad() {
    bool owned[kNumJoypads];
    for (int pad = 0; pad < kNumJoypads; pad++) {
        owned[pad] = gExtra[pad].on || CrkdGuitarOn(pad).connected ||
                     glfwJoystickIsGamepad(pad) == GLFW_TRUE;
#ifdef __linux__
        owned[pad] = owned[pad] || HxDrumsOn(pad).connected;
#endif
    }
    int pad = gKeyboardPad;
    if (pad < 0 || owned[pad]) {
        pad = -1;
        for (int p = 0; p < kNumJoypads && pad < 0; p++)
            if (!owned[p]) pad = p;
    }
    if (pad == gKeyboardPad) return;
    if (pad >= 0)
        printf("rb3-app joypad: the keyboard is pad %d (XInput subtype %d)\n", pad,
               (int)KeyboardSubType());
    else
        printf("rb3-app joypad: every pad has a controller: the keyboard has none\n");
    fflush(stdout);
    if (gKeyboardPad >= 0) JoypadInvalidateXinputCaps(gKeyboardPad);
    if (pad >= 0) JoypadInvalidateXinputCaps(pad);
    gKeyboardPad = pad;
}
} // namespace
#endif

#ifdef __EMSCRIPTEN__
// The keyboard as a guitar in the browser (lane rbx-web3, 2026-12-12). There is
// no GLFW window on the web: the engine's web key map (JoypadNativeSource.cpp,
// window._dc3Keys) is pad 0's menu keys, so the keyboard is pad 0 and reports
// RB3_APP_KEYBOARD_KIND (default guitar, XInput subtype 6) as natively. On a
// gameplay screen the fret row and strum keys of the native keyboard guitar are
// added from a listener of their own: frets 1-5 or A S D F G, strum J / K.
// The engine's map also binds W A S D to the D-pad, and on a guitar the D-pad
// is the strum bar, so on a gameplay screen the D-pad bits a held letter key
// contributed are dropped. A key pressed and released between two polls is
// latched until the next poll, so a short strum tap is not lost.
namespace {
BYTE KeyboardSubType() {
    static const BYTE sub = [] {
        const char *v = getenv("RB3_APP_KEYBOARD_KIND");
        if (!v || !v[0]) return (BYTE)6;
        BYTE k = KindToSubType(v);
        if (k) return k;
        fprintf(stderr, "rb3-app joypad: RB3_APP_KEYBOARD_KIND=%s is not " RB3_APP_KINDS "\n", v);
        fflush(stderr);
        _Exit(2);
    }();
    return sub;
}

// Bits are JoypadButton positions: A(green)=6 kPad_Xbox_A, B(red)=5, Y(yellow)=4,
// X(blue)=7, LB(orange)=2, DUp=12, DDown=14; checked against the enum below.
static_assert(kPad_Xbox_A == 6 && kPad_Xbox_B == 5 && kPad_Xbox_Y == 4 && kPad_Xbox_X == 7 &&
                  kPad_Xbox_LB == 2 && kPad_DUp == 12 && kPad_DDown == 14,
              "web keyboard guitar bit table");

// Returns the guitar bits held or tapped since the last call; *wasd gets the
// D-pad bits that W A S D (held) put into the engine's map; *menuTap the engine-map
// bits (window._dc3Keys) set by a key pressed since the last call. The engine's map
// is level-only: a tap that goes down and up between two polls never reaches the
// game, and a poll can be seconds apart while an ark read waits on a slow link
// (slice 6: the throttled title screen lost its Space). This listener runs after
// the engine's (both capture phase, registered later), so it sees the bit it set; it
// latches only the bits this keydown added, and never W A S D's (on a guitar's
// gameplay screen those D-pad bits are dropped, and a latched one would strum).
unsigned ReadWebGuitarKeys(unsigned *wasd, unsigned *menuTap) {
    static bool installed = false;
    if (!installed) {
        installed = true;
        EM_ASM({
            var m = new Object();
            m['Digit1'] = 1<<6; m['KeyA'] = 1<<6;
            m['Digit2'] = 1<<5; m['KeyS'] = 1<<5;
            m['Digit3'] = 1<<4; m['KeyD'] = 1<<4;
            m['Digit4'] = 1<<7; m['KeyF'] = 1<<7;
            m['Digit5'] = 1<<2; m['KeyG'] = 1<<2;
            m['KeyJ'] = 1<<12; m['KeyK'] = 1<<14;
            var w = new Object();
            w['KeyW'] = 1<<12; w['KeyA'] = 1<<15; w['KeyS'] = 1<<14; w['KeyD'] = 1<<13;
            window._rb3xGtrHeld = 0; window._rb3xGtrTap = 0; window._rb3xWasd = 0;
            window._rb3xGtrCodes = new Object();
            window._rb3xWasdCodes = new Object();
            window._rb3xMenuTap = 0; window._rb3xLastKeys = 0;
            document.addEventListener('keydown', function(e) {
                var now = window._dc3Keys || 0;
                if (!w[e.code]) window._rb3xMenuTap |= now & ~window._rb3xLastKeys;
                window._rb3xLastKeys = now;
                if (e.ctrlKey || e.altKey || e.metaKey) return;
                if (m[e.code]) { window._rb3xGtrCodes[e.code] = m[e.code]; window._rb3xGtrTap |= m[e.code]; }
                if (w[e.code]) window._rb3xWasdCodes[e.code] = w[e.code];
            }, true);
            document.addEventListener('keyup', function(e) {
                window._rb3xLastKeys = window._dc3Keys || 0;
                delete window._rb3xGtrCodes[e.code];
                delete window._rb3xWasdCodes[e.code];
            }, true);
        });
        printf("rb3-app joypad: web keyboard guitar keys (XInput subtype %d): frets 1-5 / ASDFG, strum J/K; "
               "Gamepad API pads take their own pads\n",
               (int)KeyboardSubType());
        fflush(stdout);
    }
    *wasd = (unsigned)EM_ASM_INT({
        var b = 0;
        for (var k in window._rb3xWasdCodes) b |= window._rb3xWasdCodes[k];
        return b;
    });
    *menuTap = (unsigned)EM_ASM_INT({
        var b = window._rb3xMenuTap;
        window._rb3xMenuTap = 0;
        return b;
    });
    return (unsigned)EM_ASM_INT({
        var b = window._rb3xGtrTap;
        for (var k in window._rb3xGtrCodes) b |= window._rb3xGtrCodes[k];
        window._rb3xGtrTap = 0;
        return b;
    });
}

bool OnGameplayScreen() {
    if (!TheUI || !TheUI->CurrentScreen()) return false;
    const char *screen = TheUI->CurrentScreen()->Name();
    return !strcmp(screen, "game_screen") || !strcmp(screen, "practice_game_screen");
}

// Gamepad API controllers in the browser (lane rbx-web6, 2026-12-12), modelled on
// the native window: every controller owns a pad of its own and the keyboard sits
// on the first pad no controller owns (ChooseKeyboardPad's rule: a controller
// always wins, the keyboard never moves back down). A controller keeps its seat:
// the first time a Gamepad (index + id) is seen it takes the lowest free pad, and
// it frees that pad when it disconnects. Classification and the guitar families
// are the Wii web build's (../rb3 native/src/rb3_joypad_native.cpp InitWebGuitar):
// an id naming a guitar (guitar / harmonix / santroller / 12ba / 1bad / 0738 /
// 1430) is a guitar, `xinput_rb` with the standard mapping (an Xbox 360 guitar via
// xpad, or guitar-webusb.js's synthetic pad), else `gh_ps3` / `ps3wii_rb` (HID hat
// strum). window.rb3GuitarMap overrides family fields, as on the Wii build. The
// JS half (classification, families, seats) is rb3xReadPads in rb3x_pre.js.
//  - A guitar pad reports XInput subtype 6 and the CRKD guitar's state
//    (ReadCrkdGuitar above): frets on Xbox A/B/Y/X/LB, Select (star power), Start,
//    strum on the D-pad, whammy on LY and RX (RX rests at -1), tilt on RY.
//  - Any other pad is a standard gamepad: the engine's GLFW / web map
//    (GamepadButtons above), sticks and triggers, subtype RB3_APP_JOYPAD_KIND
//    (default gamepad, as a GLFW gamepad natively).
// Per pad: kind (0 none, 1 gamepad, 6 guitar), buttons; floats: 4 stick axes, 2 triggers.
int gWebKind[kNumJoypads];
int gWebInts[kNumJoypads * 2];
float gWebFloats[kNumJoypads * 6];
unsigned gWebPad0EngineBits; // the bits the engine ORed into pad 0 from getGamepads()[0]

void ReadWebGamepads() {
    // native/web/rb3x_pre.js rb3xReadPads: classifies and decodes every Gamepad
    // (the JS lives there because EM_ASM's macro splits a block on bare commas).
    gWebPad0EngineBits = (unsigned)EM_ASM_INT({
        return window.rb3xReadPads ? window.rb3xReadPads($0, $1, $2) : 0;
    }, gWebInts, gWebFloats, kNumJoypads);
    for (int pad = 0; pad < kNumJoypads; pad++) {
        if (gWebKind[pad] != gWebInts[2 * pad]) {
            gWebKind[pad] = gWebInts[2 * pad];
            JoypadInvalidateXinputCaps(pad);
        }
    }
}

// This poll's state of a pad a Gamepad API controller owns.
void WebGamepadState(int pad, JoypadNativePadState *out) {
    *out = JoypadNativePadState{};
    out->connected = true;
    out->buttons = (unsigned)gWebInts[2 * pad + 1];
    out->hasSticks = true;
    const float *f = &gWebFloats[6 * pad];
    out->sticks[0][0] = f[0];
    out->sticks[0][1] = f[1];
    out->sticks[1][0] = f[2];
    out->sticks[1][1] = f[3];
    if (gWebKind[pad] == 1) {
        out->hasTriggers = true;
        out->triggers[0] = f[4];
        out->triggers[1] = f[5];
    }
}

// ChooseKeyboardPad's rule over the Gamepad API pads.
void ChooseWebKeyboardPad() {
    int pad = gKeyboardPad;
    if (pad < 0 || gWebKind[pad]) {
        pad = -1;
        for (int p = 0; p < kNumJoypads && pad < 0; p++)
            if (!gWebKind[p]) pad = p;
    }
    if (pad == gKeyboardPad) return;
    if (pad >= 0)
        printf("rb3-app joypad: the web keyboard is pad %d (XInput subtype %d)\n", pad,
               (int)KeyboardSubType());
    else
        printf("rb3-app joypad: every pad has a controller: the web keyboard has none\n");
    fflush(stdout);
    if (gKeyboardPad >= 0) JoypadInvalidateXinputCaps(gKeyboardPad);
    if (pad >= 0) JoypadInvalidateXinputCaps(pad);
    gKeyboardPad = pad;
}
} // namespace
#endif // __EMSCRIPTEN__

void JoypadPoll() {
    int poll = JoypadNativeSourceAdvance(); // loads MILO_INPUT_SCRIPT at poll 0
#if defined(__APPLE__) || defined(__linux__)
    if (gNativeWindow) gCrkdGuitars.Poll();
    if (gNativeWindow && FakeInstrument() == 1) FakeGuitarRefresh();
#endif
#ifdef __linux__
    if (gNativeWindow) {
        bool taken[kNumJoypads];
        for (int pad = 0; pad < kNumJoypads; pad++)
            taken[pad] = CrkdGuitarOn(pad).connected || gExtra[pad].on;
        gHxDrums.Poll(taken);
    }
#endif
#if defined(__APPLE__) || defined(__linux__)
    unsigned keyboard = 0;
    if (gNativeWindow) {
        ExtraPadsInit();
        ChooseKeyboardPad();
        keyboard = ReadKeyboard(); // before the engine's pad-0 read takes the taps
    }
#endif
#ifdef __EMSCRIPTEN__
    ReadWebGamepads();
    ChooseWebKeyboardPad();
    unsigned webWasd = 0, webEngine0 = 0, webMenuTap = 0;
    const unsigned webGuitar = ReadWebGuitarKeys(&webWasd, &webMenuTap); // every poll: clears the latches
#endif
    for (int pad = 0; pad < kNumJoypads; pad++) {
        JoypadNativeSourceRead(pad, &gPad[pad]);
#if defined(__APPLE__) || defined(__linux__)
        if (gNativeWindow && pad == 0) {
            // The engine's pad 0 is gamepad 0 ORed with the keyboard: keep the
            // gamepad (its sticks and triggers are its own when there is one).
            if (glfwJoystickIsGamepad(0) == GLFW_TRUE) gPad[0].buttons = GamepadButtons(0);
            else gPad[0] = JoypadNativePadState();
        }
        ReadCrkdGuitar(pad, CrkdGuitarOn(pad), gNativeWindow && !gExtra[pad].on, poll);
#ifdef __linux__
        ReadHxDrums(pad, HxDrumsOn(pad), gNativeWindow && !gExtra[pad].on && !gCrkdActive[pad]);
#endif
        if (gNativeWindow && pad == gKeyboardPad) { // a pad no controller owns
            gPad[pad] = JoypadNativePadState();
            gPad[pad].connected = true;
            gPad[pad].buttons = keyboard;
        }
#endif
#ifdef __EMSCRIPTEN__
        // The engine's pad 0 is the web keyboard ORed with getGamepads()[0] (and
        // any scripted presses); every pad is rebuilt here from its own source.
        if (pad == 0) webEngine0 = gPad[0].buttons & ~gWebPad0EngineBits;
        if (gWebKind[pad]) {
            WebGamepadState(pad, &gPad[pad]);
        } else if (pad == gKeyboardPad) {
            gPad[pad] = JoypadNativePadState{};
            gPad[pad].connected = true;
            gPad[pad].buttons = webEngine0 | webMenuTap;
            if (KeyboardSubType() == 6 && OnGameplayScreen())
                gPad[pad].buttons = (gPad[pad].buttons & ~webWasd) | webGuitar;
        } else {
            gPad[pad] = JoypadNativePadState{};
        }
#endif
        if (gExtra[pad].on) { // RB3_APP_EXTRA_PADS: this pad is its own script's
            gPad[pad] = JoypadNativePadState();
            gPad[pad].connected = true;
            gPad[pad].buttons = ExtraButtons(pad, poll);
        }
        // RB3_APP_CHARTPLAY: the chart player's fret / strum / drum levels join
        // the pad's scripted presses; from here on it is the retail path.
        // MILO_INPUT_LOG logs the scripted presses only (gChart is not logged).
        gChart[pad] = 0;
        if (pad == 0 && gPad[0].connected && RB3AppChartPlayOn())
            gChart[0] = RB3AppChartPlayButtons(0, poll) & ~gPad[0].buttons;
        if (gPad[pad].buttons && InputLogEnabled() && (pad == 0 || gExtra[pad].on || IsKeyboardPad(pad)))
            printf("rb3-app joypad: poll %d pad %d %s buttons 0x%x\n", poll, pad,
                   IsKeyboardPad(pad) ? "keyboard" : "scripted", gPad[pad].buttons);
        gPad[pad].buttons |= gChart[pad];
    }
    JoypadPollCommon();
    if (gChart[0] && RB3AppChartPlayLog()) {
        // What the retail path made of the chart player's levels on pad 0.
        JoypadData *d = JoypadGetPadData(0);
        printf("rb3-app-chartplay: poll %d pad 0 levels 0x%x -> JoypadData type %d buttons 0x%x "
               "newly 0x%x\n",
               poll, gChart[0], (int)d->mType, d->mButtons, d->mNewPressed);
        RB3AppChartPlayAfterPoll(poll);
    }
    if (InputLogEnabled()) {
        // Lane keyswalk: what the retail path made of each press -- the pad's
        // JoypadType, its joypad.dta controller and the button's action there.
        for (int pad = 0; pad < kNumJoypads; pad++) {
            unsigned scripted = gPad[pad].buttons & ~gChart[pad];
            if (!scripted || !(pad == 0 || gExtra[pad].on || IsKeyboardPad(pad))) continue;
            Symbol ct = JoypadControllerTypePadNum(pad);
            for (int b = 0; b < 32; b++)
                if (scripted & (1u << b))
                    printf("rb3-app joypad: poll %d pad %d type %d controller %s button %d "
                           "action %d\n",
                           poll, pad, (int)JoypadGetPadData(pad)->mType, ct.Str(), b,
                           (int)ButtonToAction((JoypadButton)b, ct));
        }
    }
    RB3AppJoypadGatePoll(poll);
}

void JoypadTerminate() { JoypadTerminateCommon(); }

// Retail 0x825298E0 reads the XInput thread's latest XINPUT_STATE and ORs in the
// buttons that went down since the last frame. Natively the state is this poll's
// JoypadNativeSourceRead of the pad.
namespace {
BYTE PadSubType(); // below: the XInput subtype RB3_APP_JOYPAD_KIND gives pad 0
BYTE SubTypeOf(int pad); // below: the subtype `pad` reports
} // namespace

void GetXinputSinceLastFrame(int pad, XINPUT_STATE *state, unsigned int *buttons) {
    memset(state, 0, sizeof(*state));
    *buttons = 0;
    if (pad < 0 || pad >= kNumJoypads || !gPad[pad].connected) {
        state->dwPacketNumber = (DWORD)-1; // retail's "nothing plugged in"
        return;
    }
    const JoypadNativePadState &s = gPad[pad];
    state->dwPacketNumber = ++gPacket;
    state->Gamepad.bLeftTrigger = TriggerByte(s, 0, kPad_L2);
    state->Gamepad.bRightTrigger = TriggerByte(s, 1, kPad_R2);
    if (s.hasSticks) {
        state->Gamepad.sThumbLX = StickToThumb(s.sticks[0][0], false);
        state->Gamepad.sThumbLY = StickToThumb(s.sticks[0][1], true);
        state->Gamepad.sThumbRX = StickToThumb(s.sticks[1][0], false);
        state->Gamepad.sThumbRY = StickToThumb(s.sticks[1][1], true);
    }
    // A guitar's whammy rests at full negative sThumbRX (lane codawalk): joypad.dta's
    // Xbox guitar entry reads it as traditional_whammy_val, -(RX + 1) / 2
    // (GuitarController::GetWhammyBar), so a stickless native guitar pad that left
    // RX at 0 held the whammy half down for the whole song (GetWhammyBar -0.5,
    // the sustain pitch bend at half travel, send_whammy -0.5).
    if (!s.hasSticks && SubTypeOf(pad) == 6)
        state->Gamepad.sThumbRX = -32768;
    // RB3_APP_CHARTPLAY_WHAMMY / _TILT (lane codawalk): the chart player's whammy
    // (sThumbRX) and tilt (sThumbRY) axes on pad 0.
    RB3AppChartPlayAxes(pad, &state->Gamepad.sThumbRX, &state->Gamepad.sThumbRY);
    *buttons = s.buttons;
}

// Retail 0x82529AF8.
int ReadSingleJoypad(int pad, unsigned int *buttons, char *lx, char *ly, char *rx, char *ry,
                     char *lt, char *rt, float *sensors, float *pressures,
                     unsigned char *pro_guitar) {
    if (pad >= kNumJoypads) return kJoypadNone;
    for (int i = 0; i < 16; i++) pro_guitar[i] = 0; // no raw HID report natively
    // RB3_APP_CHARTPLAY on a keytar or pro guitar (lane chartplay2): the chart
    // player's report bytes (keys, string frets and velocities) stand in for the
    // HID report; UsbMidiKeyboard / UsbMidiGuitar::Poll read them as retail's.
    if (const unsigned char *raw = RB3AppChartPlayRaw(pad))
        for (int i = 0; i < 16; i++) pro_guitar[i] = raw[i];
    return ReadSingleXinputJoypad(pad, pad, buttons, lx, ly, rx, ry, lt, rt, sensors,
                                  pressures, pro_guitar);
}

namespace {
// RB3_APP_JOYPAD_KIND picks the XInput subtype a natively driven pad reports
// (lane gemwalk, 2026-11-23): the headless script's pad 0 and, in a window, a
// GLFW gamepad (since lane rbx-kbd the keyboard is its own pad, whose kind is
// RB3_APP_KEYBOARD_KIND, default guitar; see SubTypeOf). Unset or `gamepad`: a standard controller,
// XINPUT_DEVSUBTYPE_GAMEPAD (1), which ReadSingleXinputJoypad reads as
// kJoypadAnalog and the joypad config's `analog` entry maps to vocals.
// `guitar`: XINPUT_DEVSUBTYPE_GUITAR (6) with Flags 0 and sThumbRX/LX 0, which
// SetupHXGuitar (Joypad_Xbox.cpp) reads as kJoypadXboxHxGuitar -- the wired
// first-generation guitar, `strat_xbox` (GUITAR_WITHOUT_CALBERT, so calibration
// stays the manual screens: there is no Calbert sensor to read natively).
// `drums`: XINPUT_DEVSUBTYPE_DRUM_KIT (8), Flags 0, which SetupHXDrums reads as
// kJoypadXboxDrums, `hx_drums_xbox`. Lane keyswalk (2026-11-23): `keys`:
// subtype 15 with sThumbLY 0, which SetupHXKeytar reads as kJoypadXboxKeytar
// (not the MIDI Pro Adapter's keyboard, 0x1730); `proguitar`: subtype 25 with
// caps sThumbLY 0x1530, which SetupHXRealGuitar reads as
// kJoypadXboxRealGuitar22Fret (the 22-fret guitar). Not the button guitar
// (any other sThumbLY, kJoypadXboxButtonGuitar): JoypadIsCalbertGuitar is true
// for it, so cal_welcome starts automatic calibration, which reads the sensor
// from the raw pro-guitar report that is all zeros natively, fails and
// re-offers itself (measured, keyswalk dg walk). Any other value fails at the
// first query.
BYTE PadSubType() {
    static const BYTE sub = [] {
        const char *v = getenv("RB3_APP_JOYPAD_KIND");
        if (!v || !v[0]) return (BYTE)1;
        BYTE k = KindToSubType(v);
        if (k) return k;
        fprintf(stderr, "rb3-app joypad: RB3_APP_JOYPAD_KIND=%s is not " RB3_APP_KINDS "\n", v);
        fflush(stderr);
        _Exit(2);
    }();
    return sub;
}

// The XInput subtype `pad` reports: an RB3_APP_EXTRA_PADS pad its KIND, a CRKD
// guitar 6, a drum kit 8, the keyboard RB3_APP_KEYBOARD_KIND (default guitar),
// any other pad (a gamepad, the headless script) RB3_APP_JOYPAD_KIND.
BYTE SubTypeOf(int pad) {
    if (pad >= 0 && pad < kNumJoypads && gExtra[pad].on) return gExtra[pad].subtype;
#if defined(__APPLE__) || defined(__linux__)
    if (pad >= 0 && pad < kNumJoypads && gCrkdActive[pad]) return 6;
#endif
#ifdef __linux__
    if (pad >= 0 && pad < kNumJoypads && gDrumActive[pad]) return 8;
#endif
#ifdef __EMSCRIPTEN__
    if (pad >= 0 && pad < kNumJoypads && gWebKind[pad] == 6) return 6; // a Gamepad API guitar
#endif
#if defined(__APPLE__) || defined(__linux__) || defined(__EMSCRIPTEN__)
    if (IsKeyboardPad(pad)) return KeyboardSubType();
#endif
    return PadSubType();
}

// Whether the engine's sources drive `pad`. In a window the engine counts pad 0
// as connected for its keyboard; here the keyboard is its own pad, so a window
// pad is connected when it has a GLFW gamepad or is the keyboard's.
bool NativeSourceConnected(int pad) {
#if defined(__APPLE__) || defined(__linux__)
    if (gNativeWindow) return IsKeyboardPad(pad) || glfwJoystickIsGamepad(pad) == GLFW_TRUE;
#endif
#ifdef __EMSCRIPTEN__
    return IsKeyboardPad(pad) || (pad >= 0 && pad < kNumJoypads && gWebKind[pad] != 0);
#endif
    return JoypadNativeSourceConnected(pad);
}
} // namespace

// ReadSingleXinputJoypad (Joypad_Xinput.cpp) classifies a guitar (subtype 6/11),
// drum kit (8), keytar (15) or pro guitar (25) through these four Joypad_Xbox.cpp
// functions. That TU
// is not in rb3-app (its XInput2 thread and JoypadInit/Poll are this file's job),
// so the four bodies are here, as retail:
//   SetupHXGuitar 0x82529E20: Flags bit 1 -> JoypadData +0x4b (mIsWireless),
//     bit 0 -> +0x4a (mHasCapFlag1); sThumbLX (caps+8) == 0x1BAD -> GetBreedData,
//     return 0x1d (kJoypadXboxCoreGuitar); else bit1 && (bit0 || sThumbRX
//     (caps+0xc) >= 0x100) ? 6 (Rb2) : 5.
//   SetupHXDrums 0x82529EB8: the same two flag stores; 0x1BAD -> GetBreedData,
//     0x21 (kJoypadXboxMidiBoxDrums); bit0 || sThumbRX >= 0x100 -> 9 (Rb2);
//     bit1 && !bit0 -> kJoypadXboxRoDrums; else kJoypadXboxDrums.
// The one difference: the 0x1BAD arm does not call GetBreedData (0x82529D18),
// which reads the per-pad breed table Joypad_Xbox.cpp's XInput2 raw-data thread
// fills; that thread does not exist natively and XInputGetCapabilities below
// zeroes the caps, so the arm is never taken here.
JoypadType SetupHXGuitar(int pad, const XINPUT_CAPABILITIES &c) {
    bool wireless = c.Flags & 0x2;
    bool flag1 = c.Flags & 1;
    bool rb2 = wireless && (flag1 || c.Gamepad.sThumbRX >= 0x100);
    JoypadGetPadData(pad)->mIsWireless = wireless;
    JoypadGetPadData(pad)->mHasCapFlag1 = flag1;
    if (c.Gamepad.sThumbLX == 0x1BAD) return kJoypadXboxCoreGuitar;
    return rb2 ? kJoypadXboxHxGuitarRb2 : kJoypadXboxHxGuitar;
}

JoypadType SetupHXDrums(int pad, const XINPUT_CAPABILITIES &c) {
    bool flag1 = c.Flags & 1;
    bool wireless = c.Flags & 0x2;
    bool rb2 = flag1 || c.Gamepad.sThumbRX >= 0x100;
    bool rockOfAges = wireless && !flag1;
    JoypadGetPadData(pad)->mIsWireless = wireless;
    JoypadGetPadData(pad)->mHasCapFlag1 = flag1;
    if (c.Gamepad.sThumbLX == 0x1BAD) return kJoypadXboxMidiBoxDrums;
    if (rb2) return kJoypadXboxDrumsRb2;
    if (rockOfAges) return kJoypadXboxRoDrums;
    return kJoypadXboxDrums;
}

// SetupHXKeytar 0x82529BA0 (lane keyswalk): `lhz r11,0xa(r4)` (sThumbLY),
// `rlwinm r11,r11,0,0,27` (& ~0xF), `cmplwi 0x1730`: 0x20
// (kJoypadXboxMidiBoxKeyboard, the MIDI Pro Adapter in keyboard mode) on a
// match, else 0x22 (kJoypadXboxKeytar). It never touches the pad's JoypadData
// (r3 is dead), unlike the guitar and drums bodies above.
JoypadType SetupHXKeytar(int, const XINPUT_CAPABILITIES &c) {
    if (((unsigned short)c.Gamepad.sThumbLY & ~0xFu) == 0x1730) return kJoypadXboxMidiBoxKeyboard;
    return kJoypadXboxKeytar;
}

// SetupHXRealGuitar 0x82529DC8 (lane keyswalk): the same masked sThumbLY. 0x1530
// returns 0x1f (kJoypadXboxRealGuitar22Fret); otherwise retail computes
// `is1430 || !is1530` into r10 and returns `r10 ? 0x1e : 2` through
// subfic/subfe/rlwinm/addi. With 0x1530 already handled, r10 is always 1, so
// every other value is 0x1e (kJoypadXboxButtonGuitar) and the `2` arm is dead.
// No JoypadData store either.
JoypadType SetupHXRealGuitar(int, const XINPUT_CAPABILITIES &c) {
    if (((unsigned short)c.Gamepad.sThumbLY & ~0xFu) == 0x1530) return kJoypadXboxRealGuitar22Fret;
    return kJoypadXboxButtonGuitar;
}

// A natively driven pad reports XINPUT_DEVTYPE_GAMEPAD with PadSubType()'s
// subtype; everything ReadSingleXinputJoypad derives from it is retail's.
DWORD XInputGetCapabilities(DWORD pad, DWORD, XINPUT_CAPABILITIES *caps) {
    ExtraPadsInit();
    if (pad >= kNumJoypads) return 1167; // ERROR_DEVICE_NOT_CONNECTED
    const bool extra = gExtra[pad].on;
#if defined(__APPLE__) || defined(__linux__)
    const bool guitar = gCrkdActive[pad];
#else
    const bool guitar = false;
#endif
#ifdef __linux__
    const bool drums = !extra && !guitar && gDrumActive[pad];
#else
    const bool drums = false;
#endif
    if (!extra && !guitar && !drums && !NativeSourceConnected((int)pad)) return 1167;
    memset(caps, 0, sizeof(*caps));
    caps->Type = 1;
    caps->SubType = SubTypeOf((int)pad);
    // SetupHXDrums: sThumbRX >= 0x100 is an RB2-or-later kit (kJoypadXboxDrumsRb2,
    // velocities on LX/LY/RX/RY for red/yellow/blue/green).
    if (drums) caps->Gamepad.sThumbRX = 0x100;
    if (caps->SubType == 25) caps->Gamepad.sThumbLY = 0x1530; // the 22-fret pro guitar
    return 0;
}

// Retail 0x82529AF0 is `b XamInputSendStayAliveRequest`, a wireless-pad keepalive:
// nothing to keep alive natively.
void JoypadSendKeepAlive(int) {}

// Retail requestBreedWrite (Joypad_Xbox.cpp) writes a breed packet to a Harmonix
// peripheral over XInput2 (SendRawData, 0x82529BC0); JoypadPollCommon only calls it for a pad with an
// EEPROM write pending, which a standard pad never has.
bool requestBreedWrite(int, unsigned char *) { return false; }

// Empty in retail too (the call lands on a shared `blr`, Joypad_Xbox.cpp).
void JoypadSetActuatorsImp(int, int, int) {}

// stubring: JoypadSetRumble (retail 0x82529AE8) is a lone `b` into
// JoypadSetXinputActuators (0x82532378, Joypad_Xinput.cpp, compiled here),
// which fills an XINPUT_VIBRATION and calls XInputSetState. Retail's callers
// are JoypadStageKitSetRaw and the Calbert-mode rumble fallback
// (JoypadSetXinputCalbertMode, Joypad_Xinput.cpp).
void JoypadSetRumble(int pad, int left, int right) { JoypadSetXinputActuators(pad, left, right); }

// stubring: retail 0x82529C98. Calbert-capable pads (JoypadData::mType
// 0x1e..0x2e) take the mode as a downstream 0x83 report through SendRawData
// (0x82529BC0, XInput2); every other pad approximates it with the right
// rumble motor. No native pad has an XInput2 report channel (see
// requestBreedWrite above), so the report arm sends nothing.
void JoypadSetCalbertMode(int pad, int mode) {
    int type = JoypadGetPadData(pad)->mType;
    if (type >= 0x1e && type <= 0x2e) {
        return; // retail: SendRawData(pad, 0x83, mode, 0, 0, 0, 0, 0)
    }
    JoypadSetXinputCalbertMode(pad, mode);
}

// stubring: the vibration sink. A native pad has no motors; the call reports
// a changed motor pair once (MILO_INPUT_LOG lines are what a walk greps) and
// succeeds, as XInputSetState does for a connected pad.
DWORD XInputSetState(DWORD pad, XINPUT_VIBRATION *vib) {
    static int sLast[kNumJoypads][2] = { { -1, -1 }, { -1, -1 }, { -1, -1 }, { -1, -1 } };
    if (pad >= kNumJoypads)
        return 1167; // ERROR_DEVICE_NOT_CONNECTED
    int l = vib ? vib->wLeftMotorSpeed : 0, r = vib ? vib->wRightMotorSpeed : 0;
    if (sLast[pad][0] != l || sLast[pad][1] != r) {
        fprintf(stderr, "rb3-app: XInputSetState pad %u left 0x%04x right 0x%04x\n", pad, l, r);
        sLast[pad][0] = l;
        sLast[pad][1] = r;
    }
    return 0;
}

// Lane rbx-kbd: in a window, print the keyboard's keys once, and let Ctrl+Q
// (the engine's quit chord, read in ReadKeyboard and by the engine) close the
// window: the frame cap's "window closed" exit, rc 0. Before rbx-kbd rb3-app
// registered no quit handler, so Ctrl+Q did nothing.
void RB3AppKeyboardInit() {
#if defined(__APPLE__) || defined(__linux__)
    if (!gNativeWindow) return;
    JoypadSetQuitKeyHandler(QuitKey);
    printf("rb3-app keys: the keyboard is its own controller, on the first pad no controller "
           "owns; press Enter or Space to join it\n");
    JoypadPrintKeyMap("rb3-app keys (menus and play): ");
    if (KeyboardSubType() == 6)
        printf("rb3-app keys (a guitar, in a song): 1/A = green, 2/S = red, 3/D = yellow, "
               "4/F = blue, 5/G = orange, J/Up = strum up, K/Down = strum down, "
               "Tab = overdrive, Space = pause\n");
    fflush(stdout);
#endif
}
