#pragma once

// Harmonix Xbox 360 drum kits on Linux (rb3-app, native only).
//
// Linux binds a wired 360 drum kit to xpad, which presents it as a plain 360
// pad ("Generic X-Box pad" for 1BAD:1138, the owner's kit). GLFW has no
// gamepad mapping for its GUID, so the engine's gamepad source reads the pad
// as unplugged. This reads the raw joystick in xpad's 360 layout and hands back
// the XInput buttons and sticks a 360 drum kit reports; joypad.dta's
// hx_drums_xbox_rb2 entry (XBOX_DRUM_MASKS, HX_XBOX_DRUM_SHIFT_BUTTONS: pad
// shift RS, cymbal shift RB, secondary pedal LS) gives them their meaning.
//
// xpad's 360 layout, GLFW numbering (buttons in BTN code order, axes in ABS
// code order, the d-pad as hat 0):
//   buttons 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 Back, 7 Start, 8 Guide, 9 LS, 10 RS
//   axes    0 LX, 1 LY, 2 LT, 3 RX, 4 RY, 5 RT  (xpad negates Y)
// Drum kit meaning: A green, B red, X blue, Y yellow, LB kick, LS second kick,
// RS pad hit, RB cymbal hit (yellow cymbal adds d-pad up, blue d-pad down);
// LX/LY/RX/RY carry the red/yellow/blue/green velocities (RB2 and later).

#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace milo {

struct HxDrumState {
    bool connected = false;
    // GLFW button indices that were down, in xpad's order (see above).
    unsigned buttons = 0;
    unsigned char hat = 0;
    float sticks[2][2] = {}; // GLFW convention: -1..1, y positive down
};

template <size_t PadCount>
class HxDrumKits {
public:
    HxDrumKits() { mJoysticks.fill(kUnassigned); }

    // taken[pad]: another device (a CRKD guitar) already drives that pad.
    void Poll(const bool *taken) {
        for (size_t pad = 0; pad < PadCount; ++pad) {
            int &id = mJoysticks[pad];
            if (id != kUnassigned && (!IsDrumKit(id) || taken[pad])) id = kUnassigned;
        }
        for (int id = GLFW_JOYSTICK_1; id <= GLFW_JOYSTICK_LAST; ++id) {
            if (std::find(mJoysticks.begin(), mJoysticks.end(), id) != mJoysticks.end()) continue;
            if (!IsDrumKit(id)) continue;
            size_t pad = 0;
            while (pad < PadCount && (taken[pad] || mJoysticks[pad] != kUnassigned)) ++pad;
            if (pad == PadCount) break;
            mJoysticks[pad] = id;
            std::fprintf(stderr, "Harmonix drum kit (%s): joystick %d assigned to pad %zu\n",
                         glfwGetJoystickGUID(id), id, pad);
        }
        for (size_t pad = 0; pad < PadCount; ++pad) {
            const int id = mJoysticks[pad];
            mStates[pad] = id == kUnassigned ? HxDrumState{} : Read(id);
        }
    }

    const HxDrumState &operator[](size_t pad) const { return mStates[pad]; }

    static bool IsDrumKit(int id) {
        if (!glfwJoystickPresent(id)) return false;
        const char *guid = glfwGetJoystickGUID(id);
        if (!guid || std::strlen(guid) < 24) return false;
        // Linux GUID: bus (USB 0003), vendor and product, little-endian.
        if (std::strncmp(guid, "03000000ad1b0000", 16) != 0) return false;
        // Harmonix 360 drum kits. 1138 is measured (the owner's kit, 2026-11-29);
        // 0003 is xpad's "Harmonix Rock Band Drumkit".
        static const char *const kProducts[] = {"38110000", "03000000"};
        for (const char *p : kProducts)
            if (std::strncmp(guid + 16, p, 8) == 0) return true;
        if (const char *extra = std::getenv("RB3_APP_DRUM_GUIDS")) // comma-separated prefixes
            for (const char *s = extra; *s;) {
                const char *e = std::strchr(s, ',');
                size_t n = e ? (size_t)(e - s) : std::strlen(s);
                if (n && std::strncmp(guid, s, n) == 0) return true;
                if (!e) break;
                s = e + 1;
            }
        return false;
    }

private:
    static constexpr int kUnassigned = GLFW_JOYSTICK_LAST + 1;

    static HxDrumState Read(int id) {
        int buttonCount = 0, hatCount = 0, axisCount = 0;
        const auto *buttons = glfwGetJoystickButtons(id, &buttonCount);
        const auto *hats = glfwGetJoystickHats(id, &hatCount);
        const auto *axes = glfwGetJoystickAxes(id, &axisCount);
        if (!buttons || buttonCount < 11) return {};
        HxDrumState s;
        s.connected = true;
        for (int i = 0; i < 11; ++i)
            if (buttons[i]) s.buttons |= 1u << i;
        if (hats && hatCount > 0) s.hat = hats[0];
        if (axes && axisCount >= 5) {
            s.sticks[0][0] = axes[0];
            s.sticks[0][1] = axes[1];
            s.sticks[1][0] = axes[3];
            s.sticks[1][1] = axes[4];
        }
        return s;
    }

    std::array<int, PadCount> mJoysticks;
    std::array<HxDrumState, PadCount> mStates{};
};

} // namespace milo
