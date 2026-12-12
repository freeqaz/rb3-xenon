// rb3x_web_stem_receiver.cpp - web only (Emscripten): song stems mixed OFF the
// main thread.
//
// Why: on the web the engine's StreamReceiverNative keeps 64 KB (0.74 s) of
// decoded PCM per channel and the main thread mixes it into the AudioWorklet's
// output ring. A main-thread frame longer than that ring (100-860 ms frames
// happen around song start and loads) underruns the worklet, and the stream's
// clock (StandardStream::GetRawTime, bytes rendered) loses the stalled time:
// the song clock ran at ~0.976 of wall clock (slice 4).
//
// The engine already has the cure (AudioDevice "off-main mix"): a receiver that
// implements WebMusicStem publishes its decoded int16 ring into a ~9 s
// SharedArrayBuffer per stem and the AudioWorklet mixes the stems on the audio
// thread. rb3 (Wii) does this in its own receiver
// (rb3/native/src/rb3_stream_receiver_native.cpp). rb3-xenon used the engine's
// StreamReceiverNative, which has no WebMusicStem side, so nothing was
// published. This is rb3-xenon's equivalent, shaped for rb3-xenon's native
// StreamReceiver path (StandardStream::ConsumeData -> WriteData ->
// StartSendImpl, flow control through AvailableWriteBytes()).
//
// The producer ring is exactly the engine's per-stem SAB ring (0xC0000 bytes,
// kStemRingFrames in AudioDevice_Web.cpp): the publish copies ring frame N to
// SAB frame N. rb3x_web_stem_receiver_create checks that size against the live
// SAB pool once and falls back to the engine receiver if it ever differs.
//
// Clock: GetPlayCursor/GetBytesPlayed count the frames the WORKLET consumed
// (AudioDevice::PumpAudioOffMainStems mirrors its monotonic readTotal back via
// OffMainAdvanceConsumed each pump), so a long main-thread frame no longer
// loses song time; the clock catches up at the next pump.
//
// End of data: like the engine receiver (whose RenderAudio keeps advancing the
// play cursor through silence after mEndData), the clock must run on past the
// last decoded sample, or a song whose MIDI [end] is after its audio never
// ends. Poll() therefore keeps ~0.5 s of silence queued after EndData.
//
// One stream, one path. A stream's channels are created together
// (StandardStream::InitInfo's loop, channel 0..n-1) and its decode is gated by
// the FULLEST channel (ConsumeData takes the minimum AvailableWriteBytes), so a
// stream must not be split between the worklet and the main-thread mix: in
// run s5-stem2 the engine's 16 SAB slots were full, one song channel fell back
// to StreamReceiverNative, decode followed that channel, the stems ran dry and
// the song clock ran at 0.50. So every channel is this class, and the stream
// (the "group") picks its path once, at its first Play: stems when the
// off-main mix is usable, the group has more than 2 channels (song and preview
// moggs; 1-2 channel streams, crowd and menu loops, stay on the main mix as
// before) and all of its channels fit in the free SAB slots; otherwise the
// whole group renders as an AudioSource on the main-thread mix from a 64 KB
// window of the ring, which is StreamReceiverNative's behaviour.
// RB3_WEB_OFFMAIN_STEMS=0 forces the main-thread mix for every stream.
#ifdef __EMSCRIPTEN__

#include "audio/AudioDevice.h"
#include "platform/ImagePan_Native.h"
#include "platform/StreamReceiver_Native.h"
#include "synth/StreamReceiver.h"

#include <emscripten.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef MILO_WEB_AUDIO_NS
#define MILO_WEB_AUDIO_NS milo
#endif
#define RB3X_STEM_STR_(x) #x
#define RB3X_STEM_STR(x) RB3X_STEM_STR_(x)

namespace {

const int kRingBytes = 0xC0000;          // == AudioDevice_Web.cpp kStemRingFrames * 2
const int kRingFrames = kRingBytes / 2;  // int16 mono frames (~8.9 s at 44.1 kHz)
const int kMaxLiveStems = 16;            // == AudioDevice_Web.cpp kMaxStems
const int kMainMixBytes = 0x10000;       // main-mix window = StreamReceiverNative's kPCMBufSize
const int kEndPadBytes = 44100;          // ~0.5 s of silence kept queued after EndData

int StemsMode();
int gRegisteredStems = 0; // SAB slots held by our stems (we are the pool's only user)
long long gGroups = 0, gStemGroups = 0, gMainGroups = 0;

// The channels of one stream (see the header comment).
struct Group {
    int id;
    int size = 0;
    int live = 0;
    int mode = -1; // -1 undecided, 0 main-thread mix, 1 stems
};
Group *gCurrentGroup = nullptr; // the group channel 0 opened; later channels join it

class RB3XWebStemReceiver : public StreamReceiver, public AudioSource, public WebMusicStem {
public:
    RB3XWebStemReceiver(int numBuffers, int sampleRate, bool slip, int channel)
        : StreamReceiver(numBuffers, slip), mRing(nullptr), mGroup(nullptr),
          mSampleRate(sampleRate), mChannel(channel), mVolume(1.0f), mPan(0.0f),
          mPlaying(false), mPaused(false), mRegistered(false), mInMixer(false),
          mWriteTotal(0), mReadTotal(0), mRealEnd(-1) {
        mRing = static_cast<int16_t *>(std::calloc(kRingFrames, sizeof(int16_t)));
        mState = kReady; // as StreamReceiverNative: no kInit prime on native
        if (channel == 0 || !gCurrentGroup) {
            gCurrentGroup = new Group();
            gCurrentGroup->id = (int)++gGroups;
        }
        mGroup = gCurrentGroup;
        mGroup->size++;
        mGroup->live++;
    }
    ~RB3XWebStemReceiver() override {
        if (mRegistered) {
            AudioDevice::GetInstance().UnregisterMusicStem(this);
            gRegisteredStems--;
            PublishLive();
        }
        if (mInMixer)
            AudioDevice::GetInstance().RemoveSource(this);
        if (--mGroup->live == 0) {
            if (gCurrentGroup == mGroup)
                gCurrentGroup = nullptr;
            delete mGroup;
        }
        std::free(mRing);
    }

    void SetVolume(float v) override { mVolume = v; }
    void SetPan(float p) override { mPan = p; }
    void SetSpeed(float) override {} // the engine's web receiver ignores speed too
    void SetSlipOffset(float) override {}
    void SlipStop() override {}
    void SetSlipSpeed(float) override {}
    float GetSlipOffset() override { return 0.0f; }

    void PlayImpl() override {
        mPlaying = true;
        mPaused = false;
        if (mGroup->mode < 0)
            DecideGroup(mGroup);
        if (mGroup->mode == 1 && !mRegistered) {
            AudioDevice::GetInstance().RegisterMusicStem(this);
            mRegistered = true;
            gRegisteredStems++;
            PublishLive();
        } else if (mGroup->mode == 0 && !mInMixer) {
            AudioDevice::GetInstance().AddSource(this);
            mInMixer = true;
        }
    }
    void PauseImpl(bool pause) override { mPaused = pause; }

    // Base GetBytesPlayed (HX_NATIVE) reads mLastPlayCursor after this call.
    int GetPlayCursor() override {
        mLastPlayCursor = (int)mReadTotal;
        return (int)(mReadTotal % kStreamRcvrBufSize);
    }

    void StartSendImpl(unsigned char *data, int size, int) override {
        int room = AvailableWriteBytes();
        if (size > room)
            size = room; // ConsumeData already limits to AvailableWriteBytes
        size &= ~1;
        if (size <= 0 || !mRing)
            return;
        int pos = (int)(mWriteTotal % kRingBytes);
        int first = kRingBytes - pos;
        if (first > size)
            first = size;
        unsigned char *ring = reinterpret_cast<unsigned char *>(mRing);
        std::memcpy(ring + pos, data, first);
        if (size > first)
            std::memcpy(ring, data + first, size - first);
        mWriteTotal += size;
        mSending = true;
        mWantToSend = false;
    }
    bool SendDoneImpl() override { return true; }

    int AvailableWriteBytes() const override {
        long long used = mWriteTotal - mReadTotal;
        // Stems: the whole ring less one frame (avail <= ringFrames-1). Main
        // mix (and undecided, i.e. the pre-Play prime): StreamReceiverNative's
        // 64 KB, so the main-mix path decodes ahead exactly as before.
        long long cap = mGroup->mode == 1 ? kRingBytes - 2 : kMainMixBytes;
        long long room = cap - used;
        return room > 0 ? (int)room : 0;
    }

    // ---- AudioSource (main-thread mix groups; AudioDevice::MixSources) ----
    int RenderAudio(float *output, int frameCount) override {
        std::memset(output, 0, frameCount * 2 * sizeof(float));
        if (!mPlaying || mPaused || !mRing)
            return frameCount;
        long long avail = (mWriteTotal - mReadTotal) / 2;
        int n = avail < frameCount ? (int)avail : frameCount;
        float volL, volR;
        ImagePan::Mono(mVolume, mPan, volL, volR);
        int pos = (int)((mReadTotal / 2) % kRingFrames);
        for (int i = 0; i < n; i++) {
            float smp = mRing[(pos + i) % kRingFrames] * (1.0f / 32768.0f);
            output[i * 2 + 0] = smp * volL;
            output[i * 2 + 1] = smp * volR;
        }
        mReadTotal += 2LL * n;
        return frameCount;
    }
    bool IsFinished() const override { return false; } // as StreamReceiverNative
    bool IsOutputDrained() const override {
        long long end = mRealEnd >= 0 ? mRealEnd : mWriteTotal;
        return mReadTotal >= end;
    }

    void Poll() override {
        StreamReceiver::Poll();
        if (mEndData && mRing) {
            if (mRealEnd < 0)
                mRealEnd = mWriteTotal;
            long long queued = mWriteTotal - mReadTotal;
            int pad = kEndPadBytes - (int)(queued > kEndPadBytes ? kEndPadBytes : queued);
            int room = AvailableWriteBytes();
            if (pad > room)
                pad = room;
            pad &= ~1;
            while (pad > 0) {
                int pos = (int)(mWriteTotal % kRingBytes);
                int n = kRingBytes - pos;
                if (n > pad)
                    n = pad;
                std::memset(reinterpret_cast<unsigned char *>(mRing) + pos, 0, n);
                mWriteTotal += n;
                pad -= n;
            }
        }
    }

    // ---- WebMusicStem (AudioDevice::PumpAudioOffMainStems, main thread) ----
    bool OffMainActive() const override { return mPlaying; }
    bool OffMainArmed() const override { return mPlaying; }
    void OffMainSnapshot(OffMainStemState *out) const override {
        out->ringPcm = mRing;
        out->ringFrames = kRingFrames;
        out->writeFrame = (int)((mWriteTotal / 2) % kRingFrames);
        out->readFrame = (int)((mReadTotal / 2) % kRingFrames);
        long long avail = (mWriteTotal - mReadTotal) / 2;
        if (avail < 0)
            avail = 0;
        if (avail > kRingFrames - 1)
            avail = kRingFrames - 1;
        out->availFrames = (int)avail;
        out->startFrame = out->readFrame;
        out->gain = mVolume;
        out->pan = mPan;
        out->paused = mPaused;
        out->finished = false; // as StreamReceiverNative::IsFinished
    }
    void OffMainAdvanceConsumed(int frameDelta) override {
        if (frameDelta <= 0)
            return;
        long long next = mReadTotal + 2LL * frameDelta;
        if (next > mWriteTotal)
            next = mWriteTotal; // never count frames the producer did not write
        mReadTotal = next;
    }

private:
    // rb3x-web10: rb3x_pre.js holds the AudioContext during a starved data read only
    // while song stems are playing (Module.rb3xStemsLive).
    static void PublishLive() {
        EM_ASM({ Module.rb3xStemsLive = $0; }, gRegisteredStems);
    }
    static void DecideGroup(Group *g) {
        int freeSlots = kMaxLiveStems - gRegisteredStems;
        bool stems = StemsMode() == 1 && g->size > 2 && g->size <= freeSlots;
        g->mode = stems ? 1 : 0;
        if (stems)
            gStemGroups++;
        else
            gMainGroups++;
        if (g->size > 2 || stems) {
            std::printf("rb3x-stems: stream #%d (%d channels) -> %s (%d of %d SAB slots held; "
                        "%lld stem / %lld main streams so far)\n",
                        g->id, g->size, stems ? "AudioWorklet stems" : "main-thread mix",
                        gRegisteredStems, kMaxLiveStems, gStemGroups, gMainGroups);
            std::fflush(stdout);
        }
    }

    int16_t *mRing;
    Group *mGroup;
    int mSampleRate;
    int mChannel;
    float mVolume;
    float mPan;
    bool mPlaying;
    bool mPaused;
    bool mRegistered;
    bool mInMixer;
    long long mWriteTotal; // bytes written (decoded PCM, then end padding)
    long long mReadTotal;  // bytes the worklet consumed (mirrored by the pump)
    long long mRealEnd;    // mWriteTotal at EndData (-1 before)
};

} // namespace

namespace {
// 1 = stems allowed, 0 = main-thread mix only. Decided once, at the first Play.
int StemsMode() {
    static int sMode = -1;
    if (sMode >= 0)
        return sMode;
    sMode = 0;
    const char *env = std::getenv("RB3_WEB_OFFMAIN_STEMS");
    if (env && env[0] == '0') {
        std::printf("rb3x-stems: off (RB3_WEB_OFFMAIN_STEMS=0); music mixed on the main thread\n");
    } else if (!AudioDevice::OffMainMixEnabled()) {
        std::printf("rb3x-stems: off (engine off-main mix disabled); music mixed on the main thread\n");
    } else {
        int sabFrames = EM_ASM_INT(
            {
                var a = window[UTF8ToString($0)];
                return (a && a.offmain) ? (a.offmain.ringFrames | 0) : -1;
            },
            "_" RB3X_STEM_STR(MILO_WEB_AUDIO_NS) "Audio"
        );
        if (sabFrames != kRingFrames) {
            std::printf("rb3x-stems: off (SAB ring %d frames, receiver ring %d); main-thread mix\n",
                        sabFrames, kRingFrames);
        } else {
            sMode = 1;
            std::printf("rb3x-stems: ON - song stems mixed by the AudioWorklet from %d-frame rings\n",
                        kRingFrames);
        }
    }
    std::fflush(stdout);
    return sMode;
}

} // namespace

// rb3x-web10: StandardStream::UpdateTime's headless-device detector (HX_NATIVE) compares
// the device clock with a wall timer and, under 10% of real time, switches the stream to
// the wall clock for good. While rb3x_pre.js holds the AudioContext for a starved read
// (the song hold) the device clock stops ON PURPOSE; a hold longer than ~9x the song time
// played so far would latch that switch and jump the song by the hold. The detector
// restarts its window while this returns 1 (a hold is on or ended under 2 s ago).
extern "C" int rb3x_web_audio_held_recently() {
    return EM_ASM_INT({ var h = Module.rb3xHold; return (h && h.recent()) ? 1 : 0; });
}

// StreamReceiver::sFactory on the web (rb3_app_native_glue.cpp).
StreamReceiver *rb3x_web_stream_receiver_create(int numBuffers, int sampleRate, bool slip,
                                                int channel) {
    return new RB3XWebStemReceiver(numBuffers, sampleRate, slip, channel);
}

#endif // __EMSCRIPTEN__
