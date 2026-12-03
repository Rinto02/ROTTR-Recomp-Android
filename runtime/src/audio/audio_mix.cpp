// S39: audio mix helper (see audio_mix.h).
#include "audio/audio_mix.h"

#include <cstring>

namespace rottr {

AudioFill audioFill(float* out, size_t frames, uint32_t channels,
                    AudioPullFn pull, void* context) {
    AudioFill result;
    if (out == nullptr || frames == 0 || channels == 0) {
        result.underrun = true;
        return result;
    }
    if (pull == nullptr) {
        std::memset(out, 0, frames * channels * sizeof(float));
        result.underrun = true;
        return result;
    }
    const size_t pulled = pull(context, out, frames, channels);
    result.framesPulled = pulled < frames ? pulled : frames;
    if (pulled < frames) {
        // The device still expects `frames` samples: fill the remainder with
        // silence and let the caller count one underrun.
        std::memset(out + pulled * channels, 0,
                    (frames - pulled) * channels * sizeof(float));
        result.underrun = true;
    }
    return result;
}

}  // namespace rottr
