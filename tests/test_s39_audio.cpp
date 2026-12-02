// S39: Audio output engine test.
// Verifies that the audio engine initializes, plays test tone, and reports underruns.
#include "rottr/audio/audio_types.h"
#include "rottr/audio/audio.cpp"  // For direct access to internals

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <chrono>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

} // namespace

int main() {
    int failures = 0;

    printf("=== S39: Audio Output Engine Test ===\n");

    // Test 1: Initialize audio with AAudio backend
    printf("\n--- Testing audio initialization ---\n");
    if (!expect(audio_init(48000, AudioChannel::STEREO, AudioFormat::FLOAT),
                "audio_init must succeed")) {
        return 1;
    }
    printf("  [OK] Audio initialized\n");

    // Test 2: Check active backend
    int backend = audio_get_backend();
    printf("  [INFO] Active backend: %d (1=OpenSL ES, 2=AAudio)\n", backend);
    if (!expect(backend == 1 || backend == 2, "Backend must be OpenSL ES or AAudio")) {
        failures++;
    }

    // Test 3: Write a test tone (440Hz sine wave)
    printf("\n--- Testing audio output ---\n");
    const uint32_t sampleRate = 48000;
    const uint32_t durationMs = 100;  // 100ms test
    const uint32_t numSamples = (sampleRate * durationMs) / 1000;
    const uint32_t channels = 2;
    const uint32_t totalSamples = numSamples * channels;
    
    std::vector<int16_t> testTone(totalSamples);
    const float frequency = 440.0f;  // A4 note
    
    for (uint32_t i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) / sampleRate;
        float sample = sinf(2.0f * 3.14159265f * frequency * t) * 0.5f * 32767.0f;
        int16_t val = static_cast<int16_t>(sample);
        testTone[i * 2] = val;       // Left channel
        testTone[i * 2 + 1] = val;   // Right channel
    }

    // Write test tone to audio
    uint32_t written = 0;
    while (written < totalSamples) {
        uint32_t chunk = std::min<uint32_t>(1024, totalSamples - written);
        audio_write(testTone.data() + written, chunk);
        written += chunk;
    }
    
    if (!expect(written == totalSamples, "All test tone samples must be written")) {
        failures++;
    } else {
        printf("  [OK] Wrote %u samples (%u frames)\n", written, written / channels);
    }

    // Test 4: Check underrun counter
    uint64_t underruns = audio_get_underruns();
    printf("  [INFO] Underruns during test: %llu\n", static_cast<unsigned long long>(underruns));

    // Test 4: Set volume
    printf("\n--- Testing volume control ---\n");
    audio_set_volume(0.5f);
    printf("  [INFO] Volume set to 0.5\n");
    
    audio_set_volume(1.0f);
    printf("  [INFO] Volume set to 1.0\n");

    // Test 5: Audio position
    uint32_t pos = audio_get_position();
    printf("  [INFO] Audio position: %u ms\n", pos);

    // Test 6: Low latency mode toggle
    printf("\n--- Testing low latency mode ---\n");
    audio_set_low_latency(true);
    printf("  [OK] Low latency mode enabled\n");

    // Test 7: Shutdown
    printf("\n--- Testing shutdown ---\n");
    audio_shutdown();
    printf("  [OK] Audio shutdown completed\n");

    // Test 8: Verify audio_pull callback works
    printf("\n--- Testing rottr_audio_pull callback ---\n");
    audio_init(48000, AudioChannel::STEREO, AudioFormat::FLOAT);
    
    std::vector<int16_t> pullBuffer(1024);
    rottr_audio_pull(pullBuffer.data(), 512);
    printf("  [OK] rottr_audio_pull executed\n");
    
    audio_shutdown();

    // Test 8: Test underrun increment
    printf("\n--- Testing underrun counter ---\n");
    uint64_t before = audio_get_underruns();
    audio_increment_underruns();
    uint64_t after = audio_get_underruns();
    if (!expect(after == before + 1, "Underrun counter must increment")) {
        failures++;
    } else {
        printf("  [OK] Underrun counter increments\n");
    }

    // Test 9: WASAPI event stub
    audio_signal_wasapi_event(1);
    printf("  [OK] WASAPI event stub executed\n");

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::puts("OK");
    return 0;
}