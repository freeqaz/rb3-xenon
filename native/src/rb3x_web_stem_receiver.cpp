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
// Fallbacks (engine StreamReceiverNative, main-thread mix): off-main disabled
// in the engine (RB3_WEB_OFFMAIN_MIX=0), RB3_WEB_OFFMAIN_STEMS=0, a SAB ring
// size mismatch, or all 16 SAB slots taken by live stems.
#ifdef __EMSCRIPTEN__

#include "audio/AudioDevice.h"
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
const int kEndPadBytes = 44100;          // ~0.5 s of silence kept queued after EndData

int gLiveStems = 0;
int gNextId = 1;
long long gCreated = 0, gFallbacks = 0;

class RB3XWebStemReceiver : public StreamReceiver, public WebMusicStem {
public:
    RB3XWebStemReceiver(int numBuffers, int sampleRate, bool slip, int channel)
        : StreamReceiver(numBuffers, slip), mRing(nullptr), mSampleRate(sampleRate),
          mChannel(channel), mId(gNextId++), mVolume(1.0f), mPan(0.0f), mPlaying(false),
          mPaused(false), mRegistered(false), mWriteTotal(0), mReadTotal(0), mRealEnd(-1) {
        mRing = static_cast<int16_t *>(std::calloc(kRingFrames, sizeof(int16_t)));
        mState = kReady; // as StreamReceiverNative: no kInit prime on native
        gLiveStems++;
    }
    ~RB3XWebStemReceiver() override {
        if (mRegistered)
            AudioDevice::GetInstance().UnregisterMusicStem(this);
        gLiveStems--;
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
        if (!mRegistered) {
            AudioDevice::GetInstance().RegisterMusicStem(this);
            mRegistered = true;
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
        long long room = kRingBytes - 2 - used; // keep one frame: avail <= ringFrames-1
        return room > 0 ? (int)room : 0;
    }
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
    int16_t *mRing;
    int mSampleRate;
    int mChannel;
    int mId;
    float mVolume;
    float mPan;
    bool mPlaying;
    bool mPaused;
    bool mRegistered;
    long long mWriteTotal; // bytes written (decoded PCM, then end padding)
    long long mReadTotal;  // bytes the worklet consumed (mirrored by the pump)
    long long mRealEnd;    // mWriteTotal at EndData (-1 before)
};

// 1 = use stems, 0 = engine receiver. Decided once, at the first stream.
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

// StreamReceiver::sFactory on the web (rb3_app_native_glue.cpp).
StreamReceiver *rb3x_web_stream_receiver_create(int numBuffers, int sampleRate, bool slip,
                                                int channel) {
    gCreated++;
    if (StemsMode() == 1 && gLiveStems < kMaxLiveStems)
        return new RB3XWebStemReceiver(numBuffers, sampleRate, slip, channel);
    if (StemsMode() == 1) {
        gFallbacks++;
        std::printf("rb3x-stems: %d live stems, channel %d falls back to the main-thread mix "
                    "(%lld of %lld receivers so far)\n",
                    gLiveStems, channel, gFallbacks, gCreated);
    }
    return StreamReceiverNative::Create(numBuffers, sampleRate, slip, channel);
}

#endif // __EMSCRIPTEN__
