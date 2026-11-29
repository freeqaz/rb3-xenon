#pragma once
// Native RB3Enhanced seams (HX_NATIVE only; the X360 match build never sees
// these). RB3Enhanced hooks retail functions from a DLL; natively the same
// features are a few lines at each hooked function, asking rb3-app's RB3E
// layer (native/src/rb3_app_rb3e.cpp) what to do. Every hook is WEAK: only
// rb3-app defines them, every other native target links none, and a null
// hook means retail behaviour. rb3-app's own definitions answer "retail"
// unless its RB3E layer is on (RB3 Deluxe mounted or RB3_APP_RB3E=1) AND the
// matching modifier or rb3.ini setting is set.
#ifdef HX_NATIVE
#include "utl/Symbol.h"

// GameGemList::WillBeNoStrum: true = mod_force_hopos (RB3E GemHooks.c WillBeNoStrumHook).
bool NativeRb3EForceHopo() __attribute__((weak));
// GameGemList::AddGameGem: a gem's slot bits after mod_gem_shuffle and
// mod_mirror_mode (RB3E GemHooks.c AddGameGemHook); identity when both are off.
unsigned int NativeRb3EGemSlots(unsigned int slots) __attribute__((weak));
// GemManager::GetWidgetByName: the widget a gem draws with under
// mod_color_shuffle (RB3E GetWidgetByNameHook); identity when off.
Symbol NativeRb3EGemWidget(Symbol name) __attribute__((weak));
// TrackConfig::GetSlotColor: a slot's color under mod_color_shuffle
// (RB3E GetSlotColorHook); identity when off.
const char *NativeRb3ESlotColor(const char *color) __attribute__((weak));
// SongParser::PitchToSlot: mod_double_bass maps expert 2x-kick pitch 95 to
// the kick (RB3E SongParserHooks.c). Returns true and rewrites slot/diff
// when it applies.
bool NativeRb3EPitchToSlot(int trackType, int pitch, int &diff, int &slot) __attribute__((weak));
// MasterAudio::MuteTrack(AudioTrackNum, int, DontPlayReason, float): true =
// never mute (rb3.ini DisableMissMuting or mod_no_miss_mute; RB3E MA_MuteTrackHook).
bool NativeRb3ENoMissMute() __attribute__((weak));
// MetaPerformer::SetVenue: the venue after mod_black_background ("none") and
// rb3.ini ForcedVenue (RB3E rb3enhanced.c SetVenueHook); identity when off.
Symbol NativeRb3EVenue(Symbol venue) __attribute__((weak));
#endif
