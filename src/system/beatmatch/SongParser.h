#pragma once
#include "beatmatch/TrackType.h"
#include "midi/Midi.h"
#include "beatmatch/InternalSongParserSink.h"
#include "beatmatch/BeatMatchUtl.h"
#include "obj/Data.h"
#include "os/Timer.h"
#include "utl/BinStream.h"
#include "utl/SongInfoCopy.h"
#include "beatmatch/VocalNote.h"
#include "beatmatch/RGChords.h"
#include "beatmatch/GemInfo.h"
#include "utl/MBT.h"

enum ReadingState {
    kReadingBeat,
    kReadingNonParts,
    kReadingParts,
    kDoneReading
};

struct PartInfo {
    PartInfo(Symbol s1, BeatmatchAudioType i1, TrackType i2, Symbol s2)
        : part(s1), audio_type(i1), original_name(s2), audio_track_num(AudioTrackNum(-1)),
          type(i2), song_data_track(-1), overwritten(false) {}

    bool ContainsTrackName(const char *track_name) const {
        const char *orig = original_name.Str();
        int origlen = strlen(orig);
        if (strlen(track_name) > origlen + 2)
            return false;
        else
            return strneq(orig, track_name, origlen);
    }
    bool operator==(const PartInfo &info) const {
        return original_name == info.original_name;
    }

    bool NoSongDataTrack() const { return song_data_track == -1; }
    bool FakeAudio() const { return audio_type == kAudioFake; }

    Symbol part; // 0x0
    BeatmatchAudioType audio_type; // 0x4
    Symbol original_name; // 0x8
    AudioTrackNum audio_track_num; // 0xc
    TrackType type; // 0x10
    int song_data_track; // 0x14
    bool overwritten; // 0x18
};

class SongParser : public MidiReceiver {
public:
    class GemInProgress {
    public:
        GemInProgress(int tick = -1, int players = 0, unsigned int cymbalslots = 28)
            : mTick(tick), mPlayers(players), mCymbalSlots(cymbalslots) {}

        void SetNegTick(int tick) {
            mTick = -tick;
            mPlayers = 0;
        }

        int mTick; // 0x0
        int unk4; // 0x4
        int mPlayers; // 0x8
        unsigned int mCymbalSlots; // 0xc
    };

    class RGGemInfo {
    public:
        RGGemInfo(int tick = -1, int players = 0, int fret = 0, int channel = 0)
            : mGem(tick, players, 28), mFret(fret), mChannel(channel), unk18(-1) {}

        GemInProgress mGem; // 0x0
        int mFret; // 0x10
        int mChannel; // 0x14
        int unk18; // 0x18
    };

    // size: 0x13C holy moly
    class DifficultyInfo {
    public:
        DifficultyInfo(int num_gems)
            : mActivePlayers(0), mForceHopoOnStart(-1), mForceHopoOnEnd(-1),
              mForceHopoOffStart(-1), mForceHopoOffEnd(-1), mRGArpeggioStartTick(-1),
              unkc8(-1), mRGAreaStrumType(kRGNoStrum), mRGAreaStrumStartTick(-1),
              mRGAreaStrumEndTick(-1), mRGLooseStrumStartTick(-1),
              mRGLooseStrumEndTick(-1), mRGChordTextTick(-1), mRGChordNumsStartTick(-1),
              mRGChordNumsEndTick(-1), mRGLeftHandSlideStartTick(-1),
              mRGLeftHandSlideEndTick(-1) {
            mGemsInProgress.reserve(num_gems);
            for (int i = 0; i < num_gems; i++)
                mGemsInProgress.push_back(GemInProgress());
        }

        std::vector<GemInProgress> mGemsInProgress; // 0x0
        bool mActivePlayers; // 0xc
        int mForceHopoOnStart; // 0x10
        int mForceHopoOnEnd; // 0x14
        int mForceHopoOffStart; // 0x18
        int mForceHopoOffEnd; // 0x1c

        // RG string info?
        RGGemInfo mRGGemsInfo[6]; // 0x20, 0x38, 0x54, 0x70, 0x8c, 0xa8

        int mRGArpeggioStartTick; // 0xc8
        int unkc8, unkcc;

        RGStrumType mRGAreaStrumType; // 0xd4
        int mRGAreaStrumStartTick; // 0xd8
        int mRGAreaStrumEndTick; // 0xdc
        int mRGLooseStrumStartTick; // 0xe0
        int mRGLooseStrumEndTick; // 0xe4
        char mRGChordText[64]; // 0xe8
        int mRGChordTextTick; // 0x128
        int mRGChordNumsStartTick; // 0x12c
        int mRGChordNumsEndTick; // 0x130
        int mRGLeftHandSlideStartTick; // 0x134
        int mRGLeftHandSlideEndTick; // 0x138
        bool mRGFlipSlideDirection; // 0x13c
    };

    SongParser(InternalSongParserSink &, int, TempoMap *&, MeasureMap *&, int);
    // NOTE: no user-declared destructor. Retail's ~SongParser emits no vptr
    // store, which cl 10224 only omits for an implicitly-generated dtor; an
    // empty `virtual ~SongParser() {}` costs 3 surplus instructions here.
    virtual void OnNewTrack(int);
    virtual void OnEndOfTrack();
    virtual void OnAllTracksRead();
    virtual void OnMidiMessage(int, unsigned char, unsigned char, unsigned char);
    virtual void OnText(int, const char *, unsigned char);
    virtual bool OnAcceptMaps(TempoMap *, MeasureMap *);
    virtual void SetMidiReader(MidiReader *);

    void ReadMidiFile(BinStream &, const char *, SongInfo *);
    void MergeMidiFile(BinStream &, const char *);
    void AddReceiver(MidiReceiver *);
    void CheckDrumSubmixes();
    bool TrackAllowsOverlappingNotes(TrackType) const;
    bool CheckDrumMapMarker(int, int, bool);
    bool CheckDrumFillMarker(int, bool);
    bool CheckDrumCymbalMarker(int, int, bool);
    bool CheckForceHopoMarker(int, int, bool);
    bool CheckKeyboardRangeMarker(int, int, bool);
    void OnFillStart(int, unsigned char);
    bool HandlePhraseEnd(int, unsigned char);
    bool HandleFillEnd(int, unsigned char);
    bool HandleRollEnd(int, unsigned char);
    bool HandleTrillEnd(int, unsigned char);
    void OnGemEnd(int, unsigned char);
    void OnCommonPhraseEnd(int);
    void OnSoloPhraseEnd(int);
    void AddPhrase(BeatmatchPhraseType, int, int &, int);
    TempoMap *GetTempoMap();
    void OnFillEnd(int, unsigned char);
    bool CheckFillMarker(int, bool);
    void AnalyzeTrackList();
    void InitReadingState();
    void UpdateReadingState();
    void Poll();
    void Reset();
    void SetNumPlayers(int);
    bool CheckRollMarker(int, int, bool);
    bool CheckTrillMarker(int, bool);
    int PitchToSlot(int, int &, int) const;
#ifdef HX_NATIVE
    int PitchToSlotRetail(int, int &, int) const; // native RB3E seam (SongParser.cpp)
#endif
    bool OnTrackName(int, const char *);
    bool ShouldReadTrack(Symbol);
    bool IsPartTrackName(const char *, const char **) const;
    void PrepareTrack(const char *, PartInfo *);
    PartInfo *UsePartTrack(const char *);
    int PartNumThatMatchesTrackName(const char *) const;
    void SetSectionBounds(int, int);
    NoStrumState GetNoStrumState(int, DifficultyInfo &);
    unsigned int ComputeSlots(int, int, int, std::vector<GemInProgress> &);
    bool ParseAndStripLyricText(const char *, VocalNote &);
    void ParseText(int, const char *);
    void ParseRGText(int, const char *);

    void HandlePitchOffsetCC(int, unsigned char);
    void StartVocalNote(int, unsigned char, const char *);
    void EndVocalNote(int);

    void OnMidiMessageGem(int, unsigned char, unsigned char, unsigned char);
    void OnMidiMessageVocals(int, unsigned char, unsigned char, unsigned char);
    void OnMidiMessageBeat(int, unsigned char, unsigned char, unsigned char);
    void OnMidiMessageRealGuitar(int, unsigned char, unsigned char, unsigned char);
    void OnMidiMessageRealGuitarOn(int, unsigned char, unsigned char, unsigned char);
    void OnMidiMessageRealGuitarOff(int, unsigned char, unsigned char, unsigned char);
    void OnMidiMessageGemOn(int, unsigned char, unsigned char);
    void OnMidiMessageGemOff(int, unsigned char);
    bool OnMidiMessageCommonOn(int, unsigned char);
    bool OnMidiMessageCommonOff(int, unsigned char);

    int RGGetDifficultyLevel(unsigned char);
    bool HandleRGHandPos(unsigned char, unsigned char);
    bool HandleRGRootNote(unsigned char);
    bool HandleRGChordNaming(int, unsigned char);
    bool HandleRGEnharmonic(int, unsigned char);
    bool HandleRGSlashes(int, unsigned char);
    bool HandleRGChordMarkup(int, unsigned char);
    bool HandleRGRollStart(int, unsigned char, unsigned char);
    bool HandleRGTrillStart(int, unsigned char, unsigned char);
    bool HandleRGHopoStart(int, DifficultyInfo &, unsigned char, unsigned char);
    bool HandleRGGemStart(
        int, DifficultyInfo &, unsigned char, unsigned char, unsigned char, int
    );
    bool HandleRGArpeggioStart(int, DifficultyInfo &, unsigned char);
    bool HandleRGAreaStrumStart(int, DifficultyInfo &, unsigned char, unsigned char);
    bool HandleRGLooseStrumStart(int, DifficultyInfo &, unsigned char);
    bool HandleRGChordNumsStart(int, DifficultyInfo &, unsigned char);
    bool HandleRGLeftHandSlide(int, DifficultyInfo &, unsigned char, unsigned char);
    bool HandleRGChordNamingStop(int, unsigned char);
    bool HandleRGEnharmonicStop(int, unsigned char);
    bool HandleRGSlashesStop(int, unsigned char);
    bool HandleRGChordMarkupStop(int, unsigned char);
    bool HandleRGRollStop(int, unsigned char);
    bool HandleRGTrillStop(int, unsigned char);
    bool HandleRGLooseStrumStop(int, DifficultyInfo &, unsigned char);
    bool HandleRGAreaStrumStop(int, DifficultyInfo &, unsigned char, unsigned char);
    bool HandleRGHopoStop(int, DifficultyInfo &, unsigned char, unsigned char);
    bool HandleRGGemStop(int, DifficultyInfo &, unsigned char, int);
    bool HandleRGArpeggioStop(int, DifficultyInfo &, unsigned char, int);
    bool HandleRGChordNumsStop(int, DifficultyInfo &, unsigned char);
    bool HandleRGLeftHandSlideStop(int, DifficultyInfo &, unsigned char);
    bool AudioTrackUsed(SongInfoAudioType);

    const char *PrintTick(int tick) const { return TickFormat(tick, *mMeasureMap); }

    unsigned char GetFret(unsigned char pitch) const { return pitch - 100; }

    bool IsOverdrive(int pitch) const { return pitch == 116; }
    bool IsSolo(int pitch) const { return pitch == mSoloPitch; }
    bool IsInSection(int tick) const {
        return mSectionStartTick == -1
            || (tick >= mSectionStartTick && tick < mSectionEndTick);
    }
    bool NoMidiReader() const { return !mMidiReader; }

    int mNumSlots; // 0x8
    int mPlayerSlot; // 0xc
    int mLowVocalPitch; // 0x10
    int mHighVocalPitch; // 0x14
    TempoMap *&mTempoMap; // 0x18
    MeasureMap *&mMeasureMap; // 0x1c
    MidiReader *mMidiReader; // 0x20
    BinStream *mFile; // 0x24
    String mFilename; // 0x28
    bool mMerging; // 0x34
    std::vector<MidiReceiver *> mReceivers; // 0x38
    InternalSongParserSink *mSink; // 0x44
    SongInfo *mSongInfo; // 0x48
    DataArray *mTrackNameMapping; // 0x4c
    int mNumPlayers; // 0x50
    int mNumDifficulties; // 0x54
    int mTrack; // 0x58
    int mCurTrackIndex; // 0x5c
    int mTrackPartNum; // 0x60
    int mNextRealTrack; // 0x64
    int mNextFakeTrack; // 0x68
    DataArray *mSubMixes; // 0x6c
    DataArray *mRollIntervals; // 0x70
    DataArray *mTrillIntervals; // 0x74
    std::vector<PartInfo> mParts; // 0x78
    std::vector<DifficultyInfo> mDifficultyInfos; // 0x84
    int mCommonPhraseInProgress; // 0x90
    int mSoloPhraseInProgress; // 0x94
    int mDrumFillInProgress; // 0x98
    int mRollInProgress; // 0x9c
    int mTrillInProgress; // 0xa0
    int mPlayerFocusInProgress[2]; // 0xa4, 0x9c
    unsigned char mTrillMask; // 0xac
    unsigned char mRollMask; // 0xad
    std::vector<unsigned int> mRollSlotsArray; // 0xb0
    std::vector<std::pair<int, int> > mTrillSlotsArray; // 0xbc
    std::vector<RGRollChord> mRGRollArray; // 0xc8
    std::vector<RGTrill> mRGTrillArray; // 0xd4
    int mVocalRangeShiftStartTick; // 0xe0
    int mSoloPhraseEndTick; // 0xe4
    int mDrumFillEndTick; // 0xe8
    int mNumSoloPhrases; // 0xec
    enum {
        kIgnore = 0,
        kGems = 1,
        kVocalNotes = 2,
        kBeat = 3,
        kEvents = 4,
        kRealGuitar = 5
    } mState; // 0xd4
    Symbol mTrackName; // 0xf4
    TrackType mTrackType; // 0xf8
    PartInfo *mTrackPart; // 0xfc
    bool mTrackAllowsHopos; // 0x100
    int mKeyboardDifficulty; // 0x104
    int mKeyboardRangeFirstPitch; // 0x108
    int mKeyboardRangeSecondPitch; // 0x10c
    int mKeyboardRangeStartTick; // 0x110
    float mKeyboardRangeShiftDuration; // 0x114
    unsigned int mCurrentFillLanes; // 0x118
    unsigned int mCurrentCymbalSlots; // 0x11c
    bool mIgnoreGemDurations; // 0x120
    bool mSeparateParts; // 0x121
    std::list<TrackType> mDrumStyleInstruments; // 0x124
    std::list<TrackType> mVocalStyleInstruments; // 0x12c
    bool mDrumStyleGems; // 0x134
    bool mForceDrumStyleGems; // 0x135
    int mSectionStartTick; // 0x138
    int mSectionEndTick; // 0x13c
    std::vector<Symbol> mTrackNames; // 0x140
    bool mLyricPitchSet; // 0x14c
    bool mLyricTextSet; // 0x14d
    bool mLyricBends; // 0x14e
    int mNextLyricTextTick; // 0x150
    String mNextLyric; // 0x154
    VocalNote mCurVocalNote; // 0x160
    VocalNote mPrevVocalNote; // 0x194
    ReadingState mReadingState; // 0x1c8
    int mNumDrumChannels; // 0x1cc
    int mDrumSubmixDifficultyMask; // 0x1d0
    bool mReportedMissingDrumSubmix[4]; // 0x1d4, 0x1b5, 0x1b6, 0x1b7
    int mCodaStartTick; // 0x1d8
    int mCodaEndTick; // 0x1dc
    int mSoloGemDifficultyMask; // 0x1e0
    int mVocalPhraseStartTick; // 0x1e4
    int mLastTambourineGemTick; // 0x1e8
    int mLastTambourineAutoTick; // 0x1ec
    int mLastBeatTick; // 0x1f0
    int mLastBeatType; // 0x1f4
    bool mHaveBeatFailure; // 0x1f8
    int mPartToReadIdx; // 0x1fc
    unsigned char mSoloPitch; // 0x200
    int mRGHandPos; // 0x204
    int mRGRootNote; // 0x208
    int mChordMarkupMedInProgress; // 0x20c
    int mChordMarkupHrdInProgress; // 0x210
    int mChordMarkupExpInProgress; // 0x214
    int mRGSlashesStartTick; // 0x218
    int mRGSlashesEndTick; // 0x21c
    int mRGChordNamingStartTick; // 0x220
    int mRGChordNamingEndTick; // 0x224
    int mRGEnharmonicStartTick; // 0x228
    int mRGEnharmonicEndTick; // 0x22c
};

class MidiTrackLister : public MidiReceiver {
public:
    MidiTrackLister(std::vector<Symbol> &, BinStream &);
    virtual ~MidiTrackLister();
    virtual void OnNewTrack(int) {}
    virtual void OnEndOfTrack() {}
    virtual void OnAllTracksRead() {}
    virtual void OnMidiMessage(int, unsigned char, unsigned char, unsigned char) {}
    virtual void OnText(int, const char *, unsigned char);

    void FillTrackList(std::vector<Symbol> &, BinStream &);

    std::vector<Symbol> *mTrackList; // 0x8
};

extern Timer gSongLoadTimer;
