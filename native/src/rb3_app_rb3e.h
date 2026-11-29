// rb3-app native RB3Enhanced layer: see rb3_app_rb3e.cpp. Native only, rb3-app only.
#pragma once
#include <string>
#include <vector>

// RB3E's rb3.ini settings that mean something natively. Defaults are the
// values RB3E ships in assets/xbox_default_rb3.ini (a missing file reads as
// that file), not the zeroes of its InitDefaultConfig.
struct Rb3ENativeConfig {
    // [General]
    float trackSpeedMultiplier = 1.0f;
    float songSpeedMultiplier = 1.0f;
    std::string forcedVenue; // empty = "false" = the game picks
    bool gameOriginIcons = true;
    bool unlockClothing = false;
    bool goldStarsOnAllDifficulties = false;
    bool disableMenuMusic = false;
    std::string languageOverride; // 3 letters, or empty
    bool allowSameInstrument = false;
    bool disableMissMuting = false;
    bool restoreLastSong = true;
    // Native-only [General] keys (the console gets these from xex pokes).
    bool fastStart = false;
    bool skipStrapScreens = false;
};

// True when the layer is on: RB3_APP_RB3E=1 (or =0 to force off), else when
// RB3 Deluxe is mounted. Decided once; prints one line on first call.
bool Rb3ENativeEnabled();
const Rb3ENativeConfig &Rb3ENativeSettings();
// main(): keep the original argv for {rb3e_relaunch_game}.
void Rb3ENativeSaveArgv(int argc, char **argv);
// main(): when enabled, append `-define RB3E -define RB3E_HAS_VERSION`.
void Rb3ENativeAppendDefines(std::vector<char *> &argv);
