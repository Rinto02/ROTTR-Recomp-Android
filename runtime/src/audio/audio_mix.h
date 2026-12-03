// S39: mixes a pull source into an output buffer for the audio engine.
//
// The AAudio callback must always hand the device a full buffer. This helper
// pulls what the WASAPI/XAudio2 mix has, zero-fills the rest and reports the
// shortfall so the engine can count a real underrun instead of hiding it.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rottr {

// Pulls `frames` interleaved frames of `channels` floats into `out`.
// `out` must be zeroed by the caller or by this function when `pull` is null.
struct AudioFill {
    size_t framesPulled = 0;
    bool underrun = false;
};

using AudioPullFn = size_t (*)(void* context, float* out, size_t frames,
                               uint32_t channels);

AudioFill audioFill(float* out, size_t frames, uint32_t channels,
                    AudioPullFn pull, void* context);

}  // namespace rottr
