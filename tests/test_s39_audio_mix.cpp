// S39: audio fill helper used by the AAudio callback.
//
// The device always wants a full buffer, so the engine must zero-fill what the
// mix ring did not supply and count the shortfall as an underrun instead of
// replaying stale samples. This test pins that behaviour.
#include "audio/audio_mix.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

struct Source {
    size_t framesAvailable = 0;
    bool reportTooMany = false;
    float value = 0.5f;
};

size_t pull(void* context, float* out, size_t frames, uint32_t channels) {
    Source* source = static_cast<Source*>(context);
    const size_t n = source->reportTooMany ? frames + 3
                                           : (source->framesAvailable < frames
                                                      ? source->framesAvailable
                                                      : frames);
    const size_t actuallyWritten = n < frames ? n : frames;
    for (size_t i = 0; i < actuallyWritten * channels; ++i) out[i] = source->value;
    return n;
}

}  // namespace

int main() {
    constexpr uint32_t kChannels = 2;

    // ---- 1. A full pull keeps the samples and reports no underrun. ----
    {
        std::vector<float> out(4 * kChannels, -1.0f);
        Source source;
        source.framesAvailable = 4;
        const rottr::AudioFill fill =
                rottr::audioFill(out.data(), 4, kChannels, &pull, &source);
        expect(fill.framesPulled == 4, "a full pull reports every frame");
        expect(!fill.underrun, "a full pull is not an underrun");
        bool allSet = true;
        for (float sample : out) allSet = allSet && sample == 0.5f;
        expect(allSet, "a full pull leaves the source samples untouched");
    }

    // ---- 2. A short pull zero-fills the tail and counts one underrun. ----
    {
        std::vector<float> out(4 * kChannels, -1.0f);
        Source source;
        source.framesAvailable = 2;
        const rottr::AudioFill fill =
                rottr::audioFill(out.data(), 4, kChannels, &pull, &source);
        expect(fill.framesPulled == 2, "a short pull reports the frames it got");
        expect(fill.underrun, "a short pull is an underrun");
        expect(out[0] == 0.5f && out[3] == 0.5f, "the pulled frames are kept");
        expect(out[4] == 0.0f && out[7] == 0.0f, "the missing frames are silence");
        expect(out[4] != -1.0f, "the missing frames are not stale audio");
    }

    // ---- 3. An empty mix is silence and an underrun, never garbage. ----
    {
        std::vector<float> out(8 * kChannels, -1.0f);
        Source source;
        source.framesAvailable = 0;
        const rottr::AudioFill fill =
                rottr::audioFill(out.data(), 8, kChannels, &pull, &source);
        expect(fill.framesPulled == 0 && fill.underrun,
               "an empty mix is a zero-frame underrun");
        bool silent = true;
        for (float sample : out) silent = silent && sample == 0.0f;
        expect(silent, "an empty mix produces silence");
    }

    // ---- 4. A source that over-reports cannot write past the buffer. ----
    {
        std::vector<float> storage(4 * kChannels + 8, -1.0f);
        Source source;
        source.framesAvailable = 4;
        source.reportTooMany = true;
        const rottr::AudioFill fill = rottr::audioFill(
                storage.data(), 4, kChannels, &pull, &source);
        expect(fill.framesPulled == 4, "an over-reporting source is clamped");
        expect(!fill.underrun, "an over-reporting source is not an underrun");
        bool guardIntact = true;
        for (size_t i = 4 * kChannels; i < storage.size(); ++i)
            guardIntact = guardIntact && storage[i] == -1.0f;
        expect(guardIntact, "the fill never writes past the requested frames");
    }

    // ---- 5. No source at all still yields a valid silent buffer. ----
    {
        std::vector<float> out(2 * kChannels, -1.0f);
        const rottr::AudioFill fill =
                rottr::audioFill(out.data(), 2, kChannels, nullptr, nullptr);
        expect(fill.underrun && fill.framesPulled == 0,
               "a missing source is an underrun");
        expect(out[0] == 0.0f && out[3] == 0.0f,
               "a missing source yields silence");
    }

    // ---- 6. Degenerate arguments do not crash or claim frames. ----
    {
        float sample = -1.0f;
        Source source;
        source.framesAvailable = 4;
        expect(rottr::audioFill(nullptr, 4, kChannels, &pull, &source).underrun,
               "a null output is an underrun");
        expect(rottr::audioFill(&sample, 0, kChannels, &pull, &source).framesPulled == 0,
               "zero frames pulls nothing");
        expect(rottr::audioFill(&sample, 4, 0, &pull, &source).framesPulled == 0,
               "zero channels pulls nothing");
    }

    if (g_failures == 0) std::printf("S39 audio mix: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
