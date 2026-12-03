// G1/S39: audio output engine.
//
// One AAudio output stream (float32, 48 kHz, stereo on the game path) is opened
// by audio_init(). Its callback drains the WASAPI/XAudio2 mix ring through
// rottr_audio_pull() (wasapi_host.cpp), mixes in the int16 fallback ring fed by
// audio_write(), applies the master volume and hands AAudio a full buffer.
// Frames the mix does not supply are zero-filled and counted as underruns, and
// the start/stop lines go into the boot report so a phone log proves real
// output. When AAudio cannot open the stream audio_init() returns false and the
// boot report says why; it never claims output that does not exist.
//
// OpenSL ES is not used: AAudio exists on every Android version this app
// supports (minSdk 31), and the old OpenSL path never had a feeder.
#include "audio/audio_types.h"

#include "audio/audio_mix.h"
#include "audio/voice_mixer.h"
#include "rottr/boot_report.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#if defined(__ANDROID__)
#include <aaudio/AAudio.h>
#endif

// The WASAPI/XAudio2 mix ring (wasapi_host.cpp). Declared here because the
// audio engine is the consumer of the guest's render client.
extern "C" size_t rottr_audio_pull(float* out, size_t frames, uint32_t channels);

namespace {

struct AudioEngineState {
    std::atomic<bool> initialized{false};
    std::atomic<bool> running{false};
    std::atomic<uint32_t> sampleRate{48000};
    std::atomic<uint32_t> channels{2};
    std::atomic<float> volume{1.0f};
    std::atomic<uint64_t> framesPlayed{0};
    std::atomic<uint64_t> underruns{0};
    std::atomic<int> backend{0};  // 0=unknown, 2=AAudio

    // Fallback ring: int16 samples pushed by audio_write().
    std::mutex fallbackMutex;
    std::vector<float> fallback;
    size_t fallbackRead = 0;
    size_t fallbackWrite = 0;

#if defined(__ANDROID__)
    AAudioStream* stream = nullptr;
    int32_t framesPerBurst = 0;
#endif
};

AudioEngineState g_engine;

void report(const char* line) {
    rottr::logBootReport(line);
}

#if defined(__ANDROID__)
void drainFallback(float* out, size_t samples) {
    std::lock_guard<std::mutex> lock(g_engine.fallbackMutex);
    const size_t size = g_engine.fallback.size();
    if (size == 0) return;
    size_t available = (g_engine.fallbackWrite + size - g_engine.fallbackRead) % size;
    const size_t take = std::min(samples, available);
    for (size_t i = 0; i < take; ++i) {
        out[i] += g_engine.fallback[(g_engine.fallbackRead + i) % size];
    }
    g_engine.fallbackRead = (g_engine.fallbackRead + take) % size;
}

// Pulls the mix for the device. Called on AAudio's high-priority thread.
size_t pullForDevice(void*, float* out, size_t frames, uint32_t channels) {
    return rottr_audio_pull(out, frames, channels);
}

aaudio_data_callback_result_t dataCallback(AAudioStream*,
                                           void*,
                                           void* audioData,
                                           int32_t numFrames) {
    if (audioData == nullptr || numFrames <= 0 || !g_engine.running.load()) {
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    float* out = static_cast<float*>(audioData);
    const uint32_t channels = g_engine.channels.load();
    const rottr::AudioFill fill = rottr::audioFill(
            out, static_cast<size_t>(numFrames), channels, &pullForDevice, nullptr);
    if (fill.underrun) g_engine.underruns.fetch_add(1, std::memory_order_relaxed);
    // S40: mix the XAudio2 and DirectSound voices the guest submitted.
    rottr::audioVoiceMix(out, static_cast<size_t>(numFrames), channels);
    drainFallback(out, static_cast<size_t>(numFrames) * channels);

    const float volume = g_engine.volume.load(std::memory_order_relaxed);
    const size_t samples = static_cast<size_t>(numFrames) * channels;
    for (size_t i = 0; i < samples; ++i) {
        float sample = out[i] * volume;
        if (sample > 1.0f) sample = 1.0f;
        if (sample < -1.0f) sample = -1.0f;
        out[i] = sample;
    }
    g_engine.framesPlayed.fetch_add(static_cast<uint64_t>(numFrames),
                                    std::memory_order_relaxed);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void errorCallback(AAudioStream*, void*, aaudio_result_t error) {
    char line[96];
    std::snprintf(line, sizeof(line), "S39 AUDIO: AAudio error %d",
                  static_cast<int>(error));
    report(line);
}

bool openStream(uint32_t sampleRate, uint32_t channels, int32_t performanceMode) {
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || builder == nullptr)
        return false;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder, performanceMode);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(sampleRate));
    AAudioStreamBuilder_setChannelCount(builder, static_cast<int32_t>(channels));
    AAudioStreamBuilder_setDataCallback(builder, &dataCallback, &g_engine);
    AAudioStreamBuilder_setErrorCallback(builder, &errorCallback, &g_engine);

    AAudioStream* stream = nullptr;
    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK || stream == nullptr) return false;

    g_engine.framesPerBurst = AAudioStream_getFramesPerBurst(stream);
    g_engine.stream = stream;
    const size_t ringFrames = static_cast<size_t>(std::max(g_engine.framesPerBurst, 128)) * 8;
    {
        std::lock_guard<std::mutex> lock(g_engine.fallbackMutex);
        g_engine.fallback.assign(ringFrames * channels, 0.0f);
        g_engine.fallbackRead = 0;
        g_engine.fallbackWrite = 0;
    }
    g_engine.running.store(true);
    if (AAudioStream_requestStart(stream) != AAUDIO_OK) {
        g_engine.running.store(false);
        AAudioStream_close(stream);
        g_engine.stream = nullptr;
        return false;
    }
    return true;
}
#endif

}  // namespace

extern "C" bool audio_init(UINT32 sampleRate, AudioChannel channels, AudioFormat format) {
    if (g_engine.initialized.load()) return true;
    if (format != AudioFormat::FLOAT) return false;  // the engine outputs float32
    const uint32_t requestedChannels = static_cast<uint32_t>(channels);
    if (sampleRate == 0 || requestedChannels == 0 || requestedChannels > 8) return false;
    g_engine.sampleRate.store(sampleRate);
    g_engine.channels.store(requestedChannels);
    g_engine.framesPlayed.store(0);
    g_engine.underruns.store(0);

#if defined(__ANDROID__)
    bool opened = openStream(sampleRate, requestedChannels,
                             AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    if (!opened) {
        report("S39 AUDIO: low-latency AAudio open failed; retrying without low latency");
        opened = openStream(sampleRate, requestedChannels,
                            AAUDIO_PERFORMANCE_MODE_NONE);
    }
    if (!opened) {
        report("S39 AUDIO: AAudio output stream could not be opened; no audio output");
        return false;
    }
    g_engine.backend.store(2);
    g_engine.initialized.store(true);
    char line[128];
    std::snprintf(line, sizeof(line),
                  "S39 AUDIO: AAudio started rate=%u channels=%u burst=%d",
                  sampleRate, requestedChannels,
                  static_cast<int>(g_engine.framesPerBurst));
    report(line);
    return true;
#else
    // Host builds have no output device; report the documented failure.
    return false;
#endif
}

extern "C" void audio_shutdown(void) {
    if (!g_engine.initialized.load()) return;
#if defined(__ANDROID__)
    g_engine.running.store(false);
    if (g_engine.stream != nullptr) {
        AAudioStream_requestStop(g_engine.stream);
        AAudioStream_close(g_engine.stream);
        g_engine.stream = nullptr;
    }
#endif
    const uint64_t frames = g_engine.framesPlayed.load();
    const uint64_t underruns = g_engine.underruns.load();
    g_engine.initialized.store(false);
    g_engine.backend.store(0);
    {
        std::lock_guard<std::mutex> lock(g_engine.fallbackMutex);
        g_engine.fallback.clear();
        g_engine.fallbackRead = 0;
        g_engine.fallbackWrite = 0;
    }
    char line[160];
    std::snprintf(line, sizeof(line),
                  "S39 AUDIO: stopped frames=%llu underruns=%llu",
                  static_cast<unsigned long long>(frames),
                  static_cast<unsigned long long>(underruns));
    report(line);
}

// Pushes int16 samples into the fallback ring. Returns the number of samples
// accepted; a full ring drops the excess instead of blocking the caller.
extern "C" UINT32 audio_write(const int16_t* samples, UINT32 sampleCount) {
    if (!g_engine.initialized.load() || samples == nullptr || sampleCount == 0) return 0;
    std::lock_guard<std::mutex> lock(g_engine.fallbackMutex);
    const size_t size = g_engine.fallback.size();
    if (size == 0) return 0;
    const size_t available =
            (g_engine.fallbackRead + size - g_engine.fallbackWrite - 1) % size;
    const size_t take = std::min(static_cast<size_t>(sampleCount), available);
    for (size_t i = 0; i < take; ++i) {
        g_engine.fallback[(g_engine.fallbackWrite + i) % size] =
                static_cast<float>(samples[i]) / 32768.0f;
    }
    g_engine.fallbackWrite = (g_engine.fallbackWrite + take) % size;
    return static_cast<UINT32>(take);
}

// No capture path is implemented; return 0 rather than fabricating samples.
extern "C" UINT32 audio_read(int16_t* samples, UINT32 sampleCount) {
    (void)samples;
    (void)sampleCount;
    return 0;
}

extern "C" UINT32 audio_get_position(void) {
    if (!g_engine.initialized.load()) return 0;
    const uint32_t rate = g_engine.sampleRate.load();
    if (rate == 0) return 0;
    const uint64_t frames = g_engine.framesPlayed.load();
    return static_cast<UINT32>((frames * 1000) / rate);
}

extern "C" void audio_set_volume(float volume) {
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    g_engine.volume.store(volume);
}

extern "C" void audio_set_low_latency(bool enable) {
    (void)enable;  // chosen when the stream is opened
}

extern "C" int audio_get_backend(void) {
    return g_engine.initialized.load() ? g_engine.backend.load() : 0;
}

extern "C" uint64_t audio_get_underruns(void) {
    return g_engine.underruns.load();
}

extern "C" uint64_t audio_get_frames(void) {
    return g_engine.framesPlayed.load();
}

extern "C" UINT32 audio_map_xaudio2_flags(UINT32 xaudio2Flags) {
    (void)xaudio2Flags;  // no native flag equivalents on AAudio
    return 0;
}

extern "C" AudioFormat audio_convert_format(UINT32 formatTag) {
    switch (formatTag) {
        case 0x0001:  // WAVE_FORMAT_PCM
            return AudioFormat::PCM;
        case 0x0003:  // WAVE_FORMAT_IEEE_FLOAT
            return AudioFormat::FLOAT;
        case 0x0002:  // WAVE_FORMAT_ADPCM
            return AudioFormat::ADPCM;
        case 0xFFFE:  // WAVE_FORMAT_EXTENSIBLE
            return AudioFormat::PCM;
        default:
            return AudioFormat::UNKNOWN;
    }
}
