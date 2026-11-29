#include "synth/Synth.h"
#include "math/Utl.h"
#include "AudioDucker.h"
#include "Emitter.h"
#include "FxSendBitCrush.h"
#include "FxSendChorus.h"
#include "FxSendCompress.h"
#include "FxSendDistortion.h"
#include "FxSendEQ.h"
#include "FxSendFlanger.h"
#include "FxSendMeterEffect.h"
#include "FxSendSynapse.h"
#include "FxSendWah.h"
#include "KeyChain.h"
#include "MeterEffectMonitor.h"
#include "MidiInstrument.h"
#include "MoggClip.h"
#include "Sound.h"
#include "ThreeDSound.h"
#include "Utl.h"
#include "flow/Flow.h"
#include "math/Decibels.h"
#include "obj/Data.h"
#include "obj/DataFile.h"
#include "obj/DataFunc.h"
#include "obj/Dir.h"
#include "obj/Object.h"
#include "os/BufFile.h"
#include "os/Debug.h"
#include "os/Platform.h"
#include "os/System.h"
#include "rndobj/Overlay.h"
#include "rndobj/Rnd.h"
#include "synth/ADSR.h"
#include "synth/FxSend.h"
#include "synth/FxSendDelay.h"
#include "synth/FxSendPitchShift.h"
#include "synth/FxSendReverb.h"
#include "synth/MicNull.h"
#include "synth/Pollable.h"
#include "synth/Sequence.h"
#include "synth/Sfx.h"
#include "synth/StreamNull.h"
#include "synth/SynthSample.h"
#ifdef HX_NATIVE
#include "synth/StandardStream.h"
#include "synth/VorbisReader.h"
#endif
#include "synth/WavMgr.h"
#include "utl/Cache.h"
#include "utl/Loader.h"
#include <cstdio>

namespace {
    struct DebugGraph {
        DebugGraph(const Hmx::Color &c) {
            unk0.resize(200);
            unk8 = 0;
            unkc = c;
        }

        std::vector<float> unk0;
        int unk8;
        Hmx::Color unkc;
    };

    std::vector<DebugGraph> gDebugGraphs;
}

Loader *WavFactory(const FilePath &path, LoaderPos pos) {
    CacheResourceResult res;
    return new FileLoader(path, CacheWav(path.c_str(), res), pos, 0, false, true, nullptr);
}

DataNode returnMasterKey(DataArray *a) {
    unsigned char str[16];
    unsigned char masher[64];
    if (a->Size() > 1) {
        KeyChain::getMasher(masher);
        str[0] = 'z';
        str[1] = 'M';
        str[2] = '`';
        str[3] = '|';
        str[4] = '\xFF';
        for (int i = 0; i < 5; i++) {
            str[i]++;
        }
        DataArray *data = DataReadString((char *)str);
        int i2 = data->Evaluate(0).Int();
        data->Release();
        int i3 = a->Int(1);
        memcpy((void *)(i3 ^ i2), masher, 0x40);
    }
    return 0;
}

Synth *TheSynth;

// Retail RB3-360 Synth has no instance slots for these (sizeof(Synth)=0x88);
// they live as class statics — see Synth.h.
std::list<Hmx::Object *> Synth::mPlayHandlers;
bool Synth::mTrackLevels;
int Synth::unk98;
#ifdef RB3_SYNTH_DC3_LISTS
Stream *Synth::mDebugStream;
#endif
ADSRImpl *Synth::mADSR;
String Synth::unka8;

Synth::Synth()
    : mMuted(false), mMicClientMapper(nullptr), mMidiInstrumentMgr(nullptr), unk7c(0),
      mDebugStream(nullptr) {
    // Retail (0x82700e18): no track_levels lookup and
    // no ADSRImpl; it allocates the MidiInstrumentMgr (0x18) into +0x78 here.
    SetName("synth", ObjectDir::Main());
    DataArray *cfg = SystemConfig("synth");
    cfg->FindData("mics", mNumMics, true);
#ifdef HX_NATIVE
    cfg->FindData("track_levels", mTrackLevels, false);
#endif
    mMidiSynth = new MidiSynth();
    gDebugGraphs.push_back(DebugGraph(Hmx::Color(1, 0, 0)));
    gDebugGraphs.push_back(DebugGraph(Hmx::Color(0, 1, 0)));
    gDebugGraphs.push_back(DebugGraph(Hmx::Color(1, 1, 0)));
    gDebugGraphs.push_back(DebugGraph(Hmx::Color(1, 1, 1)));
    mMicClientMapper = new MicClientMapper();
    mMidiInstrumentMgr = new MidiInstrumentMgr();
    MILO_ASSERT(!TheSynth, 0xC0);
#ifdef HX_NATIVE
    mADSR = new ADSRImpl();
#endif
}

BEGIN_HANDLERS(Synth)
    HANDLE(play, OnPassthrough)
    HANDLE(stop, OnPassthrough)
    HANDLE(start_mic, OnStartMic)
    HANDLE(stop_mic, OnStopMic)
    HANDLE_ACTION(stop_playback_all_mics, StopPlaybackAllMics())
    HANDLE(num_connected_mics, OnNumConnectedMics)
    HANDLE_EXPR(did_mics_change, DidMicsChange())
    HANDLE_ACTION(reset_mics_changed, ResetMicsChanged())
    HANDLE(set_mic_volume, OnSetMicVolume)
    HANDLE(set_fx, OnSetFX)
    HANDLE(set_fx_vol, OnSetFXVol)
    HANDLE_ACTION(stop_all_sfx, StopAllSfx(_msg->Size() == 3 ? _msg->Int(2) : false))
    HANDLE_ACTION(pause_all_sfx, PauseAllSfx(_msg->Int(2)))
    HANDLE_EXPR(master_vol, GetMasterVolume())
    HANDLE_ACTION(set_master_vol, SetMasterVolume(_msg->Float(2)))
    HANDLE_EXPR(find, Find<Hmx::Object>(_msg->Str(2), true))
    HANDLE_ACTION(toggle_hud, ToggleHud())
    HANDLE_EXPR(
        get_sample_mem, GetSampleMem(_msg->Obj<ObjectDir>(2), (Platform)_msg->Int(3))
    )
    HANDLE_EXPR(spu_overhead, GetSPUOverhead())
    HANDLE_ACTION(set_headset_target, 0)
    HANDLE_SUPERCLASS(Hmx::Object)
END_HANDLERS

void Synth::Init() {
    REGISTER_OBJ_FACTORY(Fader);
    Sfx::Init();
    REGISTER_OBJ_FACTORY(MidiInstrument)
    SynthSample::Init();
    Sequence::Init();
    SynthEmitter::Init();
    REGISTER_OBJ_FACTORY(FxSendReverb)
    REGISTER_OBJ_FACTORY(FxSendDelay)
    REGISTER_OBJ_FACTORY(FxSendDistortion)
    REGISTER_OBJ_FACTORY(FxSendCompress)
    REGISTER_OBJ_FACTORY(FxSendEQ)
    REGISTER_OBJ_FACTORY(FxSendFlanger)
    REGISTER_OBJ_FACTORY(FxSendChorus)
    REGISTER_OBJ_FACTORY(FxSendMeterEffect)
    REGISTER_OBJ_FACTORY(FxSendPitchShift)
    REGISTER_OBJ_FACTORY(FxSendSynapse)
    REGISTER_OBJ_FACTORY(FxSendWah)
    REGISTER_OBJ_FACTORY(MoggClip)
    mMasterFader = Hmx::Object::New<Fader>();
    mSfxFader = Hmx::Object::New<Fader>();
    mMidiInstrumentFader = Hmx::Object::New<Fader>();
    DataArray *cfg = SystemConfig("synth");
    mMuted = cfg->FindInt("mute");
    TheLoadMgr.RegisterFactory("wav", WavFactory);
    mMics.resize(mNumMics);
    for (int i = 0; i < mMics.size(); i++) {
        mMics[i] = new MicNull();
    }
    mHud = RndOverlay::Find("synth_hud", true);
    mHud->SetCallback(this);
    InitSecurity();
    mMidiInstrumentMgr->Init();
}

void Synth::InitSecurity() {
#ifndef HX_NATIVE
    // Letter-function DTA handlers (A-M) for masterKey obfuscation.
    // Not needed on native — setupCypher bypasses the DTA address dance.
    char buf[256];
    buf[1] = '\0';
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) {
            buf[0] = j + ('A' + i * 4);
            DataRegisterFunc(buf, returnMasterKey);
        }
    }
    buf[0] = 'M';
    DataRegisterFunc(buf, returnMasterKey);
#endif
    // ByteGrinder must init on ALL platforms — registers Na, ha, O## DTA functions
    // needed by setupCypher (GrindArray, magic hash generation).
    mByteGrinder.Init();
}

void Synth::Terminate() {
    MILO_ASSERT(mZombieInsts.empty(), 0x116);
    DeleteAll(mMics);
    RELEASE(mMidiSynth);
    RELEASE(mMasterFader);
    RELEASE(mSfxFader);
    RELEASE(mMidiInstrumentFader);
    RELEASE(mMicClientMapper);
    // Retail ends with RELEASE(mMidiInstrumentMgr) (+0x78), not SynthUtlTerm().
    RELEASE(mMidiInstrumentMgr);
}

void Synth::Poll() {
    for (int i = 0; i < mLevelData.size(); i++) {
        LevelData &data = mLevelData[i];
        if ((data.mPeak > data.mPeakHold) || ++data.mPeakAge >= 0x3C) {
            data.mPeakHold = data.mPeak;
            data.mPeakAge = 0;
        }
    }
    FaderTask::PollAll();
    if (mMuted)
        mMasterFader->SetVal(-96.0f);
    SynthPollable::PollAll();
    mMidiInstrumentMgr->Poll();
    if (DidMicsChange()) {
        MILO_ASSERT(mMicClientMapper, 0x14E);
        mMicClientMapper->HandleMicsChanged();
        ResetMicsChanged();
    }
}

Stream *Synth::NewStream(const char *filename, float f1, float f2, bool) {
#ifdef HX_NATIVE
    File *file;
    Symbol ext;
    NewStreamFile(filename, file, ext);
    // A missing file has no decoder. Use the silent stream while DLC is offline.
    if (ext == "fake") {
        delete file;
        return new StreamNull(f1);
    }
    return new StandardStream(file, f1, f2, ext, true, true);
#else
    return new StreamNull(f1);
#endif
}

Stream *Synth::NewBufStream(
    const void *buf, int size, Symbol ext, float f1, bool floatSamples, bool pollingEnabled
) {
#ifdef HX_NATIVE
    // f1 is the start time in ms. Retail Synth360::NewBufStream (0x82B5B608)
    // builds StandardStream(BufFile, startMs, 0.0f, ...): the buffer length is
    // 0, which StandardStream::Init replaces with synth stream_buf_size. This
    // used to pass (0, f1), so a start point became the buffer length in
    // seconds and the stream started at 0 (W16-TR, metamusic-start-point).
    if (ext == "fake")
        return new StreamNull(f1);
    File *file = new BufFile(buf, size);
    return new StandardStream(file, f1, 0.0f, ext, floatSamples, pollingEnabled);
#else
    return new StreamNull(f1);
#endif
}

void Synth::NewStreamFile(const char *cc, File *&file, Symbol &sym) {
#ifdef HX_NATIVE
    // Resolve mogg file from ark/filesystem
    String path(MakeString("%s.mogg", cc));
    file = NewFile(path.c_str(), 2); // 2 = kRead
    sym = "mogg";
    if (!file) {
        // Fallback: try without .mogg extension
        file = NewFile(cc, 2);
        sym = "mogg";
    }
    if (!file) {
        static char gFakeFile[16];
        file = new BufFile(gFakeFile, sizeof(gFakeFile));
        sym = "fake";
    }
#else
    static char gFakeFile[16];
    file = new BufFile(gFakeFile, sizeof(gFakeFile));
    sym = "fake";
#endif
}

StreamReader *Synth::NewStreamDecoder(
    File *file, StandardStream *stream, Symbol ext, bool floatSamples
) {
#ifdef HX_NATIVE
    if (ext == "mogg" || ext == "main") {
        return new VorbisReader(file, true, stream, floatSamples, true);
    }
#endif
    return nullptr;
}

FxSendPitchShift *Synth::CreatePitchShift(int stage, SendChannels channels) {
    FxSendPitchShift *pitchShift = Hmx::Object::New<FxSendPitchShift>();
    pitchShift->SetStage(stage);
    pitchShift->SetChannels(channels);
    return pitchShift;
}

void Synth::DestroyPitchShift(FxSendPitchShift *shift) { delete shift; }

float Synth::UpdateOverlay(RndOverlay *o, float y) {
    Hmx::Color white(1, 1, 1, 1);
    // retail writes the pixel y back into the parameter's home slot (0x114)
    y = (float)TheRnd.Height() * (y + 0.265f);
    if (mDebugStream) {
        DrawMeterScale(y);
        float volume = mDebugStream->Faders()->GetVal();
        DrawMeter(y, volume, 0, "stream");
        for (int i = 0; i < mDebugStream->GetNumChannels(); i++) {
            DrawMeter(
                y,
                mDebugStream->ChannelFaders(i)->GetVal(),
                0,
                MakeString("chan %i", i)
            );
        }
    }
    if (!mLevelData.empty()) {
        DrawMeterScale(y);
    }
    for (int i = 0; i < mLevelData.size(); i++) {
        float rms = RatioToDb(mLevelData[i].mRMS);
        float peakhold = RatioToDb(mLevelData[i].mPeakHold);
        if (rms > 2) {
            rms = -30;
        }
        DrawMeter(y, rms, peakhold, mLevelData[i].mName.c_str());
    }
    // retail's frame is 0xf0: buf is 0x20 bytes at 0x70 (a 64-byte buf
    // makes it 0x110 with every other slot unchanged).
    char buf[32];
    int count = 0;
    std::list<SynthPollable *>::iterator it = SynthPollable::Pollables().begin();
    for (std::list<SynthPollable *>::iterator it2 = it;
         it2 != SynthPollable::Pollables().end();
         ++it2) {
        ++count;
    }
    sprintf(buf, "Total active Sequences: %d", count);
    TheRnd.DrawString(buf, Vector2(100, y), white, true);
    float f12 = y + 12.0f;
    for (; it != SynthPollable::Pollables().end(); ++it) {
        const char *name = (*it)->GetSoundDisplayName();
        if (*name != '\0') {
            TheRnd.DrawString(name, Vector2(100, f12), white, true);
            f12 += 12.0f;
        }
    }
    return f12 / (float)TheRnd.Height();
}

void Synth::SetMasterVolume(float volume) { mMasterFader->SetVal(volume); }

float Synth::GetMasterVolume() { return mMasterFader->GetVal(); }

void Synth::ToggleHud() {
    mHud->SetShowing(!mHud->Showing());
    EnableLevels(mHud->Showing());
}

const ADSRImpl *Synth::DefaultADSR() {
    MILO_ASSERT(mADSR, 0x498);
    return mADSR;
}

// Meter layout shared by DrawMeter and DrawMeterScale: bar left edge and bar width as
// fractions of the screen width, and the dB offset that maps -40 dB to the bar's left edge.
// Retail reads all three from one table.
static const float sMeterLayout[3] = { 0.2f, 40.0f, 0.7f };

void Synth::DrawMeter(float &y, float level, float peakHold, const char *name) {
    Hmx::Color grey(0.5f, 0.5f, 0.5f, 1.0f);
    Hmx::Color black(0.0f, 0.0f, 0.0f, 1.0f);
    Hmx::Color white(1.0f, 1.0f, 1.0f, 1.0f);
    Hmx::Color green(0.5f, 1.0f, 0.0f, 1.0f);
    Hmx::Color red(1.0f, 0.5f, 0.5f, 1.0f);

    TheRnd.DrawString(name, Vector2((float)TheRnd.Width() * 0.1f, y), white, true);

    float rndWidth = (float)TheRnd.Width();
    float barLeft = rndWidth * sMeterLayout[0];
    float barWidth = rndWidth * sMeterLayout[2];
    float levelNorm = (level + sMeterLayout[1]) * 0.025f;
    if (levelNorm < 0.0f)
        levelNorm = 0.0f;
    else if (levelNorm > 1.0f)
        levelNorm = 1.0f;
    TheRnd.DrawRect(Hmx::Rect(barLeft, y, barWidth, 12.0f), black, 0, 0, 0);
    TheRnd.DrawRect(Hmx::Rect(barLeft, y, barWidth * levelNorm, 12.0f), grey, 0, 0, 0);

    float peakNorm = (peakHold + sMeterLayout[1]) * 0.025f;
    if (peakNorm < 0.0f)
        peakNorm = 0.0f;
    else if (peakNorm > 1.0f)
        peakNorm = 1.0f;
    Hmx::Rect peakRect(peakNorm * barWidth + barLeft, y, 8.0f, 12.0f);
    TheRnd.DrawRect(peakRect, peakNorm == 1.0f ? red : green, 0, 0, 0);

    TheRnd.DrawString(
        MakeString("%i", (int)peakHold),
        Vector2(barWidth + barLeft, y),
        Hmx::Color(1.0f, 1.0f, 1.0f, 1.0f),
        true
    );
    y += 16.0f;
}

void Synth::DrawMeterScale(float &y) {
    int db = -40;
    float height = (float)TheRnd.Width();
    Hmx::Color color(1.0f, 1.0f, 1.0f, 1.0f);
    float left = height * sMeterLayout[0];
    float width = height * sMeterLayout[2];
    Vector2 pos(left, y);
    TheRnd.DrawString(MakeString("%i", db), pos, color, true);
    db = -20;
    Vector2 pos2(left + width * 0.5f, y);
    TheRnd.DrawString(MakeString("%i", db), pos2, color, true);
    Vector2 pos3(left + width, y);
    TheRnd.DrawString("0", pos3, color, true);
    y += 16.0f;
}

void Synth::SetFX(const DataArray *data) {
    MILO_ASSERT(data, 0x165);
    SetFXChain(data->FindInt("chain"));
    for (int i = 0; i < 2; i++) {
        DataArray *coreArr = data->FindArray(MakeString("core_%i", i));
        int mode = coreArr->FindArray("mode")->Int(1);
        float volume = coreArr->FindArray("volume")->Float(1);
        float delay = coreArr->FindArray("delay")->Float(1);
        float feedback = coreArr->FindArray("feedback")->Float(1);
        SetFXMode(i, (FXMode)mode);
        SetFXVolume(i, volume);
        SetFXDelay(i, delay);
        SetFXFeedback(i, feedback);
    }
}

void Synth::SetMic(const DataArray *data) {
    for (int i = 0; i < mNumMics; i++) {
        Mic *mic = GetMic(i);
        if (mic)
            mic->Set(data);
    }
    SetMicFX(data->FindInt("fx"));
    SetMicVolume(data->FindFloat("volume"));
}

bool Synth::CheckCommonBank(bool notify) {
    bool loaded = mCommonBank && mCommonBank.IsLoaded();
    if (!loaded && notify) {
        MILO_LOG("Synth::Find() - Common sound bank not loaded!\n");
    }
    return loaded;
}

int Synth::GetFXOverhead() {
    int overheads[10] = { 0x80,   0x26c0, 8000,    0x4c28,  0x6fe0,
                          0xade0, 0xf6c0, 0x18040, 0x18040, 0x3c00 };
    DataArray *cfg = SystemConfig("synth");
    int mode = cfg->FindArray("fx")->FindArray("core_0")->FindInt("mode");
    return overheads[mode] + 0x20000;
}

int Synth::GetSPUOverhead() {
    DataArray *cfg = SystemConfig("synth");
    int spuBufs = cfg->FindArray("iop")->FindInt("spu_buffers");
    spuBufs *= 0x800;
    spuBufs += 0x5010;
    return spuBufs + GetFXOverhead();
}

void Synth::StopPlaybackAllMics() {
    if (mMicClientMapper->GetMicMgrInterface()) {
        mMicClientMapper->GetMicMgrInterface()->SetPlayback(false);
    }
}

void Synth::AddPlayHandler(Hmx::Object *obj) { mPlayHandlers.push_back(obj); }
void Synth::RemovePlayHandler(Hmx::Object *obj) { mPlayHandlers.remove(obj); }

void Synth::SendToPlayHandlers(Sound *sound) {
    SoundPlayMsg msg(sound);
    auto end_it = mPlayHandlers.end();
    for (auto it = mPlayHandlers.begin(); it != end_it; ++it) {
        (*it)->Handle(msg, false);
    }
}

void Synth::RunFlow(const char *flowName) {
    if (CheckCommonBank(false)) {
        Flow *flow = Find<Flow>(flowName, false);
        if (flow) {
            flow->Activate();
        } else {
            MILO_NOTIFY(
                "Synth::RunFlow() - %s not found in %s", flowName, mCommonBank->GetPathName()
            );
        }
    }
}

void Synth::StopAllSfx(bool stop) {
    FOREACH (it, SynthPollable::Pollables()) {
        Sequence *seq = dynamic_cast<Sequence *>(*it);
        if (seq) {
            seq->Stop(stop);
        }
    }
}

void Synth::PauseAllSfx(bool pause) {
    FOREACH (it, SynthPollable::Pollables()) {
        Sfx *sfx = dynamic_cast<Sfx *>(*it);
        if (sfx) {
            sfx->Pause(pause);
        }
        // RB3 retail (fn_826FE780) pauses Sfx only. DC3 also pauses its Sound
        // objects; RB3 has no Sound class (no Sound.cpp in the X360 build, no
        // factory registers one), so native follows retail. W16-TM.
    }
}

void Synth::PlaySound(const char *name, float f1, float f2, float f3) {
    if (CheckCommonBank(false)) {
        Sound *sound = Find<Sound>(name, false);
        if (sound) {
            sound->Play(f1, f2, f3, nullptr, 0);
        } else {
            MILO_NOTIFY(
                "Synth::PlaySound() - Sound %s not found in %s",
                name,
                mCommonBank->GetPathName()
            );
        }
    }
}

void Synth::StopAllSounds() {
    FOREACH (it, SynthPollable::Pollables()) {
        Sound *sound = dynamic_cast<Sound *>(*it);
        if (sound) {
            sound->Stop(nullptr, true);
        }
    }
}

int Synth::GetNumMics() const { return mNumMics; }

int Synth::GetSampleMem(ObjectDir *dir, Platform p) {
    int num = 0;
    for (ObjDirItr<SynthSample> it(dir, true); it != nullptr; ++it) {
        num += it->GetPlatformSize(p);
    }
    return num;
}

void Synth::AddZombie(SampleInst *inst) {
    inst->Stop();
    mZombieInsts.push_back(inst);
}

void Synth::CullZombies() {
    std::list<SampleInst *>::iterator next = mZombieInsts.begin();
    std::list<SampleInst *>::iterator it;
    while (next != mZombieInsts.end()) {
        it = next;
        ++next;
        if ((*it)->DonePlaying()) {
            mZombieInsts.erase(it);
        }
    }
}

DataNode Synth::OnPassthrough(DataArray *a) {
    if (!CheckCommonBank(false))
        return 0;
    else {
        const char *name = a->Str(2);
        Hmx::Object *obj = Find<Hmx::Object>(name, false);
        if (obj)
            obj->Handle(a, true);
        else
            MILO_NOTIFY(
                "Synth::OnPassthrough() - %s not found in %s", name, mCommonBank->GetPathName()
            );
        return 0;
    }
}

// Retail 0x826FE8A8, laid out right after OnPassthrough. Plays a cue from the
// common bank by name; GamePanel::PlayBandDiedCue is the caller. The not-found
// path does nothing: retail evaluates no warning arguments there (no
// GetPathName call), unlike OnPassthrough and PlaySound.
void Synth::Play(const char *name, float f1, float f2, float f3) {
    if (CheckCommonBank(false)) {
        Sequence *seq = Find<Sequence>(name, false);
        if (seq)
            seq->Play(f1, f2, f3);
    }
}

DataNode Synth::OnStartMic(const DataArray *a) {
    GetMic(a->Int(2))->Start();
    return 0;
}

DataNode Synth::OnStopMic(const DataArray *a) {
    GetMic(a->Int(2))->Stop();
    return 0;
}

DataNode Synth::OnNumConnectedMics(const DataArray *) { return GetNumConnectedMics(); }

DataNode Synth::OnSetMicVolume(const DataArray *a) {
    SetMicVolume(a->Float(2));
    return 0;
}

DataNode Synth::OnSetFX(const DataArray *a) {
    SetFX(a->Array(2));
    return 0;
}

DataNode Synth::OnSetFXVol(const DataArray *a) {
    SetFXVolume(a->Int(2), a->Float(3));
    return 0;
}


#ifdef HX_NATIVE
extern Synth *CreateNativeSynth();
#endif

void SynthPreInit() {
    MILO_ASSERT(!TheSynth, 0x283);
    DataArray *cfg = SystemConfig("synth");
    bool useNullSynth = cfg->FindInt("use_null_synth");
    if (useNullSynth) {
        TheSynth = new Synth();
    } else {
#ifdef HX_NATIVE
        TheSynth = CreateNativeSynth();
#else
        TheSynth = Synth::New();
#endif
    }
    if (TheSynth->Fail()) {
        RELEASE(TheSynth);
        TheSynth = new Synth();
    }
    TheSynth->PreInit();
#ifdef HX_NATIVE
    InitWavMgr();
#endif
}

void SynthInit() {
    if (!TheSynth)
        SynthPreInit();
    DataArray *cfg = SystemConfig("synth");
    TheSynth->Init();
    TheSynth->SetMic(cfg->FindArray("mic"));
    TheSynth->SetFX(cfg->FindArray("fx"));
#ifdef HX_NATIVE
    // DC3-era; retail 0x82701710 does not read master_vol here. RB3's synth
    // config (config/band_keep.dta) has no master_vol, so the required
    // FindFloat failed and crashed rb3-app's SynthInit (lane A1b): read it
    // only when present, as retail never reads it at all.
    float masterVol;
    if (cfg->FindData("master_vol", masterVol, false)) {
        TheSynth->MasterFader()->SetVal(masterVol);
    }
#endif
    TheDebug.AddExitCallback(SynthTerminate);
    PreloadSharedSubdirs("synth");
}

void SynthTerminate() {
    // Retail has no StopAllSounds() here: the first TheSynth load feeds the
    // Poll() vcall directly (single `lwz r3, TheSynth` before `lwz r11,0x70`).
    TheSynth->Poll();
    TheDebug.RemoveExitCallback(SynthTerminate);
    TheSynth->Terminate();
    delete TheSynth;
    TheSynth = nullptr;
}
