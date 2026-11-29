#include "TrackConfig.h"
#include "game/Defines.h"
#include "utl/Symbol.h"

#include "decomp.h"
#ifdef HX_NATIVE
#include "utl/NativeRb3E.h"
#endif


// RB3_TRACKCONFIG_SCATTER_MIN: retail scattered only TrackConfig::Type,
// IsDrumTrack and IsKeyboardTrack into default/VocalTrack's .text span. A TU
// that scatter-includes this file only to emit those three COMDATs defines this
// macro so the rest of the file stays out -- pulling the whole file in gives
// MSVC extra /Ob2 inline candidates and cost the host TU real matches.
#ifndef RB3_TRACKCONFIG_SCATTER_MIN
TrackConfig::TrackConfig(BandUser *bu)
    : mUser(bu), kDualPerspective(true), mTrackNum(0), mMaxSlots(0), mNumSlots(0),
      mName(), mLefty(false), mCymbalLanes(0), mDisableHopos(0) {}

const BandUser *TrackConfig::GetBandUser() const { return mUser; }

int TrackConfig::TrackNum() const { return mTrackNum; }

#pragma push
#pragma force_active on
CPP_INLINE int TrackConfig::GetMaxSlots() const { return mMaxSlots; }
#pragma pop

DECOMP_FORCEFUNC(TrackConfig, TrackConfig, GetMaxSlots())
#endif

Symbol TrackConfig::Type() const { return mUser->GetTrackSym(); }
#ifndef RB3_TRACKCONFIG_SCATTER_MIN
bool TrackConfig::IsLefty() const { return mLefty; }
uint TrackConfig::GetGameCymbalLanes() const { return mCymbalLanes; }
bool TrackConfig::GetDisableHopos() const { return mDisableHopos; }
bool TrackConfig::UseLeftyGems() const { return mLefty; }
#endif

bool TrackConfig::IsDrumTrack() const { return mUser->GetTrackType() == kTrackDrum; }
bool TrackConfig::IsKeyboardTrack() const {
    return mUser->GetTrackType() == kTrackRealKeys;
}

#ifndef RB3_TRACKCONFIG_SCATTER_MIN
bool TrackConfig::AllowsOverlappingGems() const {
    return mUser->GetTrackType() == kTrackRealKeys || mUser->GetTrackType() == 4;
}

bool TrackConfig::AllowsPartialHits() const {
    return mUser->GetControllerType() == kControllerKeys;
}

bool TrackConfig::IsRealGuitarTrack() const {
    TrackType t = mUser->GetTrackType();
    return t == kTrackRealGuitar || t == kTrackRealBass;
}

const char *TrackConfig::GetSlotColor(int slot) const {
    MILO_ASSERT(slot >= 0 && slot <= GetMaxSlots(), 156);
    Symbol s = TrackTypeToSym(mUser->GetTrackType());
    DataArray *syscfg = SystemConfig("track_graphics", "slot_colors", s);
    if (IsDrumTrack() && UseLeftyGems() && slot != 0)
        slot = mMaxSlots - slot;
#ifdef HX_NATIVE
    if (NativeRb3ESlotColor) // native RB3E: mod_color_shuffle
        return NativeRb3ESlotColor(syscfg->Str(slot + 1));
#endif
    return syscfg->Str(slot + 1);
}

void TrackConfig::SetMaxSlots(int i) { mMaxSlots = i; }
void TrackConfig::SetLefty(bool b) { mLefty = b; }
void TrackConfig::SetGameCymbalLanes(uint ui) { mCymbalLanes = ui; }
void TrackConfig::SetDisableHopos(bool b) { mDisableHopos = b; }
void TrackConfig::SetTrackNum(int i) { mTrackNum = i; }
#ifdef MILO_DEBUG
DECOMP_FORCEACTIVE(
    TrackConfig,
    "slot >= 0 && slot <= mMaxSlots\0\0R\0L\0numSlots <= mMaxSlots\0left\0right"
)
#else
DECOMP_FORCEACTIVE(TrackConfig, "\0R\0L\0left\0right")
#endif
#endif
