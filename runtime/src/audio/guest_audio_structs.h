// S40: guest-side audio structures read by the XAudio2 and DirectSound hosts.
//
// XAUDIO2_BUFFER and DSBUFFERDESC are read straight out of guest memory, so
// their Win64 field offsets are an ABI contract. Keeping the decoding here lets
// a host test pin the offsets without a guest CPU or guest memory.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rottr {

// XAUDIO2_BUFFER (xaudio2.h, Win64): Flags, AudioBytes, pAudioData, PlayBegin,
// PlayLength, LoopBegin, LoopLength, LoopCount, pContext. Size 48.
struct XAudio2BufferInfo {
    uint32_t flags = 0;
    uint32_t audioBytes = 0;
    uint64_t pAudioData = 0;
    uint32_t playBegin = 0;
    uint32_t playLength = 0;
    uint32_t loopBegin = 0;
    uint32_t loopLength = 0;
    uint32_t loopCount = 0;
    uint64_t pContext = 0;
};

// Parses a raw XAUDIO2_BUFFER image. Returns false when the image is shorter
// than the structure.
bool parseXAudio2Buffer(const void* bytes, size_t size,
                        XAudio2BufferInfo* out);

// Keys written into an XAUDIO2_VOICE_STATE (24 bytes) image.
void writeXAudio2VoiceState(void* bytes, size_t size,
                            uint64_t currentBufferContext,
                            uint32_t buffersQueued, uint64_t samplesPlayed);

// DSBUFFERDESC (dsound.h, Win64): dwSize, dwFlags, dwBufferBytes, dwReserved,
// lpwfxFormat, guid3DAlgorithm. Size 40.
struct DirectSoundBufferDesc {
    uint32_t size = 0;
    uint32_t flags = 0;
    uint32_t bufferBytes = 0;
    uint32_t reserved = 0;
    uint64_t formatPtr = 0;
};

// Parses a raw DSBUFFERDESC image. Returns false when the image is shorter than
// the structure or announces a size smaller than its fixed fields.
bool parseDirectSoundBufferDesc(const void* bytes, size_t size,
                                DirectSoundBufferDesc* out);

}  // namespace rottr
