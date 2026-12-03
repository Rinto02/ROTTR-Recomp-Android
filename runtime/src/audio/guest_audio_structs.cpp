// S40: guest audio structure decoding (see guest_audio_structs.h).
#include "audio/guest_audio_structs.h"

#include <cstring>

namespace rottr {

bool parseXAudio2Buffer(const void* bytes, size_t size,
                        XAudio2BufferInfo* out) {
    if (out == nullptr) return false;
    *out = XAudio2BufferInfo{};
    if (bytes == nullptr || size < 48) return false;
    const uint8_t* raw = static_cast<const uint8_t*>(bytes);
    XAudio2BufferInfo info;
    std::memcpy(&info.flags, raw + 0, 4);
    std::memcpy(&info.audioBytes, raw + 4, 4);
    std::memcpy(&info.pAudioData, raw + 8, 8);
    std::memcpy(&info.playBegin, raw + 16, 4);
    std::memcpy(&info.playLength, raw + 20, 4);
    std::memcpy(&info.loopBegin, raw + 24, 4);
    std::memcpy(&info.loopLength, raw + 28, 4);
    std::memcpy(&info.loopCount, raw + 32, 4);
    std::memcpy(&info.pContext, raw + 40, 8);
    *out = info;
    return true;
}

void writeXAudio2VoiceState(void* bytes, size_t size,
                            uint64_t currentBufferContext,
                            uint32_t buffersQueued, uint64_t samplesPlayed) {
    if (bytes == nullptr || size == 0) return;
    uint8_t* raw = static_cast<uint8_t*>(bytes);
    const size_t capacity = size < 24 ? size : 24;
    std::memset(raw, 0, capacity);
    const size_t contextSize = sizeof(currentBufferContext) < capacity
                                       ? sizeof(currentBufferContext)
                                       : capacity;
    std::memcpy(raw + 0, &currentBufferContext, contextSize);
    if (capacity >= 12)
        std::memcpy(raw + 8, &buffersQueued, sizeof(buffersQueued));
    if (capacity >= 24)
        std::memcpy(raw + 16, &samplesPlayed, sizeof(samplesPlayed));
}

bool parseDirectSoundBufferDesc(const void* bytes, size_t size,
                                DirectSoundBufferDesc* out) {
    if (out == nullptr) return false;
    *out = DirectSoundBufferDesc{};
    if (bytes == nullptr || size < 40) return false;
    const uint8_t* raw = static_cast<const uint8_t*>(bytes);
    DirectSoundBufferDesc desc;
    std::memcpy(&desc.size, raw + 0, 4);
    std::memcpy(&desc.flags, raw + 4, 4);
    std::memcpy(&desc.bufferBytes, raw + 8, 4);
    std::memcpy(&desc.reserved, raw + 12, 4);
    std::memcpy(&desc.formatPtr, raw + 16, 8);
    // dwSize is the caller's sizeof(DSBUFFERDESC): it must at least cover the
    // fixed fields before lpwfxFormat.
    if (desc.size != 0 && desc.size < 24) return false;
    *out = desc;
    return true;
}

}  // namespace rottr
