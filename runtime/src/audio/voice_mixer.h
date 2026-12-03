// S40: PCM voices shared by the XAudio2 and DirectSound hosts.
//
// Both guest APIs hand the host real PCM: XAudio2 through SubmitSourceBuffer
// (a guest XAUDIO2_BUFFER pointing at sample data) and DirectSound through the
// IDirectSoundBuffer memory the guest writes under Lock/Unlock. This module
// decodes that PCM to float32 and mixes every playing voice into the buffer the
// AAudio callback fills, so guest submissions really reach the speaker.
//
// It is deliberately independent of guest memory and of Android: the hosts
// register a GuestReader, and tests drive the mixer with an ordinary vector.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

namespace rottr {

// A decoded WAVEFORMATEX (plus the WAVEFORMATEXTENSIBLE SubFormat tag).
struct PcmFormat {
    uint16_t formatTag = 1;     // 1 = PCM, 3 = IEEE float, 0xFFFE = extensible
    uint16_t subFormatTag = 0;  // SubFormat Data1 for extensible formats
    uint16_t channels = 2;
    uint32_t sampleRate = 48000;
    uint16_t blockAlign = 4;  // bytes per frame
    uint16_t bitsPerSample = 16;
};

// Parses WAVEFORMATEX / WAVEFORMATEXTENSIBLE from `bytes`. Returns false for
// short, inconsistent or unsupported descriptions.
bool parsePcmFormat(const void* bytes, size_t size, PcmFormat* out);

// True when the mixer can decode this format to float32.
bool pcmSupported(const PcmFormat& format);

// Bytes per frame implied by the sample format.
uint32_t pcmFrameBytes(const PcmFormat& format);

// Converts `srcBytes` of PCM into interleaved float32. Writes at most
// `outSamples` samples and reports how many whole frames it decoded.
bool pcmToFloat(const PcmFormat& format, const void* src, size_t srcBytes,
                float* out, size_t outSamples, size_t* framesDecoded);

// DirectSound volume is hundredths of a decibel, -10000 (silence) .. 0 (full).
float pcmVolumeToGain(int32_t hundredthsDb);

// Reads guest memory for DirectSound buffer voices. Returns false on fault.
using GuestReader = bool (*)(void* context, uint64_t address, void* dst,
                             size_t bytes);

class VoiceMixer {
public:
    using VoiceId = uint32_t;
    static constexpr uint32_t kInfiniteLoops = 255;

    VoiceId addVoice(const PcmFormat& format, float volume = 1.0f);
    bool removeVoice(VoiceId id);
    bool hasVoice(VoiceId id) const;

    // XAudio2: append decoded float frames to the voice queue.
    bool submitSamples(VoiceId id, const float* samples, size_t sampleCount,
                       size_t frames, uint32_t loopCount);
    // DirectSound: play the guest buffer in place (the guest writes it under
    // Lock, so the mixer reads the same memory while it plays).
    bool attachGuestBuffer(VoiceId id, uint64_t address, size_t bytes);
    bool setFormat(VoiceId id, const PcmFormat& format);

    // Starts from the current position (restarting at 0 when it ended).
    bool start(VoiceId id);
    // 0 = play once, kInfiniteLoops = loop forever, otherwise that many extra
    // repetitions. XAudio2 takes it from XAUDIO2_BUFFER::LoopCount, DirectSound
    // from DSBPLAY_LOOPING.
    bool setLoop(VoiceId id, uint32_t loopCount);
    bool seek(VoiceId id, uint64_t frame);
    bool stop(VoiceId id);
    bool flush(VoiceId id);

    bool setVolume(VoiceId id, float volume);
    float volume(VoiceId id) const;
    bool setFrequencyRatio(VoiceId id, float ratio);
    bool setMasterVolume(float volume);
    float masterVolume() const;

    bool playing(VoiceId id) const;
    bool looping(VoiceId id) const;
    uint64_t samplesPlayed(VoiceId id) const;
    uint32_t buffersQueued(VoiceId id) const;
    uint32_t channels(VoiceId id) const;
    uint32_t sampleRate(VoiceId id) const;
    // Byte offset of the playback cursor inside a guest buffer.
    uint64_t guestBytesPosition(VoiceId id) const;

    void setGuestReader(GuestReader reader, void* context);

    // Adds every playing voice into `out` (interleaved float32) at
    // `outSampleRate`. Returns the number of voices that contributed.
    size_t mix(float* out, size_t frames, uint32_t outChannels,
               uint32_t outSampleRate);
    size_t activeVoices() const;
    void clear();

private:
    struct Voice {
        PcmFormat format;
        float volume = 1.0f;
        float ratio = 1.0f;
        bool playing = false;
        bool loop = false;
        uint32_t loopsRemaining = 0;
        uint32_t loopStartFrame = 0;
        uint32_t loopEndFrame = 0;  // 0 means "end of the submitted samples"
        bool guest = false;
        uint64_t guestAddress = 0;
        size_t guestBytes = 0;
        std::vector<float> samples;  // XAudio2 queue, interleaved float32
        size_t sampleFrames = 0;
        uint32_t queuedBuffers = 0;
        uint64_t samplesPlayed = 0;
        double position = 0.0;
        // Guest read window so the audio thread reads blocks, not frames.
        mutable std::vector<uint8_t> window;
        mutable size_t windowFrame = 0;
        mutable size_t windowFrames = 0;
        mutable bool windowValid = false;
    };

    static size_t sourceFrames(const Voice& voice);
    bool fetchFrame(const Voice& voice, size_t index, float* frame) const;
    bool advanceLoop(Voice& voice, size_t totalFrames);

    mutable std::mutex mutex_;
    std::map<VoiceId, Voice> voices_;
    VoiceId nextId_ = 1;
    float masterVolume_ = 1.0f;
    GuestReader reader_ = nullptr;
    void* readerContext_ = nullptr;
};

// The process-wide mixer the audio host modules and the audio engine share.
VoiceMixer& audioVoiceMixer();

// Adds the host voices into the engine's output buffer.
void audioVoiceMix(float* out, size_t frames, uint32_t channels);

}  // namespace rottr
