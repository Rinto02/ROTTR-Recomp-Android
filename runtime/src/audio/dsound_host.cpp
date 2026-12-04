// G2/S40: DirectSound (dsound.dll) host module.
//
// DirectSoundCreate8 returns an IDirectSound; CreateSoundBuffer allocates the
// real guest buffer described by DSBUFFERDESC, so Lock hands the guest the very
// memory playback reads and Unlock commits the samples it wrote. Play/Stop,
// GetStatus, GetCurrentPosition, SetCurrentPosition, SetVolume, SetFrequency
// and SetFormat drive a voice in the shared mixer (voice_mixer.h), which the
// AAudio callback mixes with the WASAPI ring and the XAudio2 voices.
//
// Vtable slots follow dsound.h exactly and every slot is a registered host COM
// thunk, so guest calls reach these methods.
#include "audio/guest_audio_structs.h"
#include "audio/voice_mixer.h"
#include "rottr/boot_report.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);

namespace {

constexpr uint32_t kS_OK = 0;
constexpr uint32_t kE_FAIL = 0x80004005;
constexpr uint32_t kE_NOTIMPL = 0x80004001;
constexpr uint32_t kE_INVALIDARG = 0x80070057;
constexpr uint32_t kE_OUTOFMEMORY = 0x8007000E;

constexpr uint32_t kDsbcapsPrimaryBuffer = 0x00000008;
constexpr uint32_t kDsbplayLooping = 0x00000001;
constexpr uint32_t kDsbstatusPlaying = 0x00000008;
constexpr uint32_t kDsbstatusLooping = 0x00000001;
constexpr size_t kDefaultBufferBytes = 16384;

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

bool gRead(uint64_t address, void* dst, size_t size) {
    return address != 0 &&
           rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(address), dst, size) == 0;
}

bool guestReader(void*, uint64_t address, void* dst, size_t bytes) {
    return gRead(address, dst, bytes);
}

int32_t dbFromGain(float gain) {
    if (gain <= 0.0f) return -10000;
    if (gain >= 1.0f) return 0;
    const double db = 20.0 * std::log10(static_cast<double>(gain));
    const long value = std::lround(db * 100.0);
    return static_cast<int32_t>(value < -10000 ? -10000 : value);
}

struct DsObject {
    enum Kind { SOUND, BUFFER } kind = SOUND;
    uint32_t refs = 1;
    // Buffer state.
    VoiceMixer::VoiceId voice = 0;
    uint64_t address = 0;
    uint32_t bytes = 0;
    uint32_t flags = 0;
    PcmFormat format{};
};

std::mutex g_mu;
std::map<uint64_t, std::shared_ptr<DsObject>> g_objs;

uint64_t g_soundVtable = 0;
uint64_t g_bufferVtable = 0;

uint64_t allocObj(const std::shared_ptr<DsObject>& o, uint64_t vt) {
    void* m = rottr_VirtualAlloc(nullptr, 16, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                 ROTTR_PAGE_READWRITE);
    if (m == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(m);
    gWrite(self, &vt, sizeof(vt));
    std::lock_guard<std::mutex> lk(g_mu);
    g_objs.emplace(self, o);
    return self;
}

std::shared_ptr<DsObject> lookup(uint64_t self) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    return it == g_objs.end() ? nullptr : it->second;
}

uint64_t ds_QueryInterface(uint64_t self, uint64_t, uint64_t out, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t) {
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
uint64_t ds_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    return it == g_objs.end() ? 0 : ++it->second->refs;
}
uint64_t ds_Release(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<DsObject> removed;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_objs.find(self);
        if (it == g_objs.end()) return 0;
        if (--it->second->refs != 0) return it->second->refs;
        removed = it->second;
        g_objs.erase(it);
    }
    if (removed->voice != 0) audioVoiceMixer().removeVoice(removed->voice);
    if (removed->address != 0) {
        rottr_VirtualFree(reinterpret_cast<void*>(removed->address), 0,
                          ROTTR_MEM_RELEASE);
        removed->address = 0;
    }
    return 0;
}
uint64_t ds_NotImplemented(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return kE_NOTIMPL;
}

// ---- IDirectSound ----
uint64_t ds_CreateSoundBuffer(uint64_t self, uint64_t descPtr, uint64_t out,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t) {
    auto sound = lookup(self);
    if (sound == nullptr || sound->kind != DsObject::SOUND || out == 0)
        return kE_INVALIDARG;
    uint8_t raw[40] = {0};
    if (!gRead(descPtr, raw, sizeof(raw))) return kE_INVALIDARG;
    DirectSoundBufferDesc desc;
    if (!parseDirectSoundBufferDesc(raw, sizeof(raw), &desc))
        return kE_INVALIDARG;
    const uint32_t flags = desc.flags;
    const uint64_t formatPtr = desc.formatPtr;
    uint32_t bufferBytes = desc.bufferBytes;

    PcmFormat format;
    if (formatPtr != 0) {
        uint8_t wfx[40] = {0};
        if (!gRead(formatPtr, wfx, sizeof(wfx))) return kE_INVALIDARG;
        if (!parsePcmFormat(wfx, sizeof(wfx), &format)) {
            logBootReport(
                "S40 DSOUND: CreateSoundBuffer rejected an unsupported format");
            return kE_INVALIDARG;
        }
    } else {
        format.formatTag = 1;
        format.channels = 2;
        format.sampleRate = 48000;
        format.bitsPerSample = 16;
        format.blockAlign = 4;
    }
    if ((flags & kDsbcapsPrimaryBuffer) != 0 || bufferBytes == 0)
        bufferBytes = static_cast<uint32_t>(kDefaultBufferBytes);
    const uint32_t frameBytes = pcmFrameBytes(format);
    if (frameBytes == 0 || bufferBytes < frameBytes) return kE_INVALIDARG;
    bufferBytes -= bufferBytes % frameBytes;

    void* memory = rottr_VirtualAlloc(nullptr, bufferBytes,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return kE_OUTOFMEMORY;
    const uint64_t address = reinterpret_cast<uint64_t>(memory);

    const VoiceMixer::VoiceId id = audioVoiceMixer().addVoice(format);
    if (id == 0 ||
        !audioVoiceMixer().attachGuestBuffer(id, address, bufferBytes)) {
        audioVoiceMixer().removeVoice(id);
        rottr_VirtualFree(memory, 0, ROTTR_MEM_RELEASE);
        return kE_FAIL;
    }
    auto buffer = std::make_shared<DsObject>();
    buffer->kind = DsObject::BUFFER;
    buffer->voice = id;
    buffer->address = address;
    buffer->bytes = bufferBytes;
    buffer->flags = flags;
    buffer->format = format;
    const uint64_t handle = allocObj(buffer, g_bufferVtable);
    if (handle == 0) {
        audioVoiceMixer().removeVoice(id);
        rottr_VirtualFree(memory, 0, ROTTR_MEM_RELEASE);
        return kE_OUTOFMEMORY;
    }
    if (!gWrite(out, &handle, sizeof(handle))) return kE_FAIL;
    return kS_OK;
}
uint64_t ds_GetCaps(uint64_t self, uint64_t caps, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t) {
    auto sound = lookup(self);
    if (sound == nullptr || sound->kind != DsObject::SOUND)
        return kE_INVALIDARG;
    if (caps == 0) return kE_INVALIDARG;
    uint32_t size = 0;
    if (!gRead(caps, &size, sizeof(size))) return kE_INVALIDARG;
    // DSCAPS begins with dwSize, dwFlags, dwBufferBytes, dwReserved.
    uint32_t header[3] = {sizeof(uint32_t) * 3, 0, 0};
    const size_t writeSize = size < sizeof(header) ? size : sizeof(header);
    if (!gWrite(caps, header, writeSize)) return kE_FAIL;
    return kS_OK;
}
uint64_t ds_SetCooperativeLevel(uint64_t self, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    auto sound = lookup(self);
    return sound == nullptr ? kE_INVALIDARG : kS_OK;
}

// ---- IDirectSoundBuffer ----
uint64_t buf_GetCaps(uint64_t self, uint64_t caps, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    if (caps == 0) return kE_INVALIDARG;
    uint32_t size = 0;
    if (!gRead(caps, &size, sizeof(size))) return kE_INVALIDARG;
    // DSBCAPS: dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate,
    //          dwPlayCpuOverhead.
    uint32_t header[5] = {sizeof(uint32_t) * 5, buffer->flags, buffer->bytes,
                          0, 0};
    const size_t writeSize = size < sizeof(header) ? size : sizeof(header);
    if (!gWrite(caps, header, writeSize)) return kE_FAIL;
    return kS_OK;
}
uint64_t buf_GetCurrentPosition(uint64_t self, uint64_t playOut,
                                uint64_t writeOut, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    const uint32_t position = static_cast<uint32_t>(
        audioVoiceMixer().guestBytesPosition(buffer->voice));
    // The mixer has no separate write-ahead cursor: the guest buffer is
    // written by the guest under Lock, so the write cursor equals the play
    // cursor instead of being invented.
    if (playOut != 0 && !gWrite(playOut, &position, sizeof(position)))
        return kE_FAIL;
    if (writeOut != 0 && !gWrite(writeOut, &position, sizeof(position)))
        return kE_FAIL;
    return kS_OK;
}
uint64_t buf_GetFormat(uint64_t self, uint64_t formatOut, uint64_t sizeAlloc,
                       uint64_t writtenOut, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    // WAVEFORMATEX is 18 bytes.
    uint8_t wfx[18] = {0};
    const uint32_t frameBytes = pcmFrameBytes(buffer->format);
    std::memcpy(wfx + 0, &buffer->format.formatTag, 2);
    std::memcpy(wfx + 2, &buffer->format.channels, 2);
    std::memcpy(wfx + 4, &buffer->format.sampleRate, 4);
    const uint32_t avgBytes =
        buffer->format.sampleRate * frameBytes;
    std::memcpy(wfx + 8, &avgBytes, 4);
    std::memcpy(wfx + 12, &buffer->format.blockAlign, 2);
    std::memcpy(wfx + 14, &buffer->format.bitsPerSample, 2);
    const uint16_t cbSize = 0;
    std::memcpy(wfx + 16, &cbSize, 2);
    const uint32_t written =
        static_cast<uint32_t>(sizeAlloc < sizeof(wfx) ? sizeAlloc
                                                      : sizeof(wfx));
    if (formatOut != 0 && written != 0 &&
        !gWrite(formatOut, wfx, written))
        return kE_FAIL;
    if (writtenOut != 0 && !gWrite(writtenOut, &written, sizeof(written)))
        return kE_FAIL;
    return kS_OK;
}
uint64_t buf_GetVolume(uint64_t self, uint64_t out, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    if (out == 0) return kE_INVALIDARG;
    const int32_t volume = dbFromGain(audioVoiceMixer().volume(buffer->voice));
    if (!gWrite(out, &volume, sizeof(volume))) return kE_FAIL;
    return kS_OK;
}
uint64_t buf_GetFrequency(uint64_t self, uint64_t out, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    if (out == 0) return kE_INVALIDARG;
    const uint32_t rate = buffer->format.sampleRate;
    if (!gWrite(out, &rate, sizeof(rate))) return kE_FAIL;
    return kS_OK;
}
uint64_t buf_GetStatus(uint64_t self, uint64_t out, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    if (out == 0) return kE_INVALIDARG;
    uint32_t status = 0;
    if (audioVoiceMixer().playing(buffer->voice)) {
        status |= kDsbstatusPlaying;
        // Looping is reported only while the buffer really plays.
        if (audioVoiceMixer().looping(buffer->voice)) status |= kDsbstatusLooping;
    }
    if (!gWrite(out, &status, sizeof(status))) return kE_FAIL;
    return kS_OK;
}
uint64_t buf_Initialize(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // Secondary buffers are fully created by CreateSoundBuffer; re-initialising
    // one is not a supported operation.
    rottrUnimplemented("dsound.dll", "IDirectSoundBuffer::Initialize");
    return kE_NOTIMPL;
}
uint64_t buf_Lock(uint64_t self, uint64_t offset, uint64_t bytes,
                  uint64_t out1, uint64_t bytes1Out, uint64_t out2,
                  uint64_t bytes2Out, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    if (offset >= buffer->bytes) return kE_INVALIDARG;
    uint64_t count = bytes;
    if (count == 0 || count > buffer->bytes) count = buffer->bytes;
    if (offset + count > buffer->bytes) count = buffer->bytes - offset;
    const uint64_t start = buffer->address + offset;
    const uint32_t first = static_cast<uint32_t>(count);
    const uint32_t second = 0;
    const uint64_t secondPtr = 0;
    if (out1 != 0 && !gWrite(out1, &start, sizeof(start))) return kE_FAIL;
    if (bytes1Out != 0 && !gWrite(bytes1Out, &first, sizeof(first)))
        return kE_FAIL;
    if (out2 != 0 && !gWrite(out2, &secondPtr, sizeof(secondPtr)))
        return kE_FAIL;
    if (bytes2Out != 0 && !gWrite(bytes2Out, &second, sizeof(second)))
        return kE_FAIL;
    return kS_OK;
}
uint64_t buf_Play(uint64_t self, uint64_t, uint64_t, uint64_t flags,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    const bool looping = (flags & kDsbplayLooping) != 0;
    audioVoiceMixer().setLoop(buffer->voice,
                              looping ? VoiceMixer::kInfiniteLoops : 0);
    if (!audioVoiceMixer().start(buffer->voice)) return kE_INVALIDARG;
    return kS_OK;
}
uint64_t buf_SetCurrentPosition(uint64_t self, uint64_t position, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    const uint32_t frameBytes = pcmFrameBytes(buffer->format);
    if (frameBytes == 0 || position >= buffer->bytes) return kE_INVALIDARG;
    audioVoiceMixer().seek(buffer->voice, position / frameBytes);
    return kS_OK;
}
uint64_t buf_SetFormat(uint64_t self, uint64_t formatPtr, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    uint8_t wfx[40] = {0};
    if (!gRead(formatPtr, wfx, sizeof(wfx))) return kE_INVALIDARG;
    PcmFormat format;
    if (!parsePcmFormat(wfx, sizeof(wfx), &format)) return kE_INVALIDARG;
    if (pcmFrameBytes(format) == 0 ||
        buffer->bytes % pcmFrameBytes(format) != 0)
        return kE_INVALIDARG;
    if (!audioVoiceMixer().setFormat(buffer->voice, format))
        return kE_INVALIDARG;
    buffer->format = format;
    return kS_OK;
}
uint64_t buf_SetVolume(uint64_t self, uint64_t volume, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    const int32_t hundredthsDb = static_cast<int32_t>(volume);
    if (hundredthsDb < -10000 || hundredthsDb > 0) return kE_INVALIDARG;
    audioVoiceMixer().setVolume(buffer->voice,
                                pcmVolumeToGain(hundredthsDb));
    return kS_OK;
}
uint64_t buf_SetFrequency(uint64_t self, uint64_t rate, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    if (rate < 100 || rate > 384000) return kE_INVALIDARG;
    if (buffer->format.sampleRate == 0) return kE_INVALIDARG;
    const float ratio =
        static_cast<float>(rate) / static_cast<float>(buffer->format.sampleRate);
    if (!audioVoiceMixer().setFrequencyRatio(buffer->voice, ratio))
        return kE_INVALIDARG;
    return kS_OK;
}
uint64_t buf_Stop(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                  uint64_t, uint64_t, uint64_t) {
    auto buffer = lookup(self);
    if (buffer == nullptr || buffer->kind != DsObject::BUFFER)
        return kE_INVALIDARG;
    audioVoiceMixer().stop(buffer->voice);
    return kS_OK;
}
uint64_t buf_Unlock(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto buffer = lookup(self);
    return buffer == nullptr ? kE_INVALIDARG : kS_OK;
}
uint64_t buf_Restore(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto buffer = lookup(self);
    return buffer == nullptr ? kE_INVALIDARG : kS_OK;
}

uint64_t buildVtable(const std::vector<HostComProc>& entries,
                     const char* interfaceName) {
    std::vector<uint64_t> slots;
    slots.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        char name[96];
        std::snprintf(name, sizeof(name), "%s::slot%zu", interfaceName, i);
        slots.push_back(addHostComCallProc(entries[i], "dsound.dll", name));
    }
    void* memory = rottr_VirtualAlloc(
        nullptr, slots.size() * sizeof(uint64_t),
        ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
    if (memory == nullptr || slots.empty()) return 0;
    const uint64_t base = reinterpret_cast<uint64_t>(memory);
    for (size_t i = 0; i < slots.size(); ++i)
        gWrite(base + i * sizeof(uint64_t), &slots[i], sizeof(slots[i]));
    return base;
}

void ensureVtables() {
    if (g_soundVtable != 0) return;
    g_soundVtable = buildVtable({
        &ds_QueryInterface,       // 0
        &ds_AddRef,               // 1
        &ds_Release,              // 2
        &ds_CreateSoundBuffer,    // 3
        &ds_GetCaps,              // 4
        &ds_NotImplemented,       // 5  DuplicateSoundBuffer
        &ds_SetCooperativeLevel,  // 6
        &ds_NotImplemented,       // 7  Compact
        &ds_NotImplemented,       // 8  GetSpeakerConfig
        &ds_NotImplemented,       // 9  SetSpeakerConfig
        &ds_NotImplemented,       // 10 Initialize
    }, "IDirectSound");
    g_bufferVtable = buildVtable({
        &ds_QueryInterface,        // 0
        &ds_AddRef,                // 1
        &ds_Release,               // 2
        &buf_GetCaps,              // 3
        &buf_GetCurrentPosition,   // 4
        &buf_GetFormat,            // 5
        &buf_GetVolume,            // 6
        &ds_NotImplemented,        // 7  GetPan
        &buf_GetFrequency,         // 8
        &buf_GetStatus,            // 9
        &buf_Initialize,           // 10
        &buf_Lock,                 // 11
        &buf_Play,                 // 12
        &buf_SetCurrentPosition,   // 13
        &buf_SetFormat,            // 14
        &buf_SetVolume,            // 15
        &ds_NotImplemented,        // 16 SetPan
        &buf_SetFrequency,         // 17
        &buf_Stop,                 // 18
        &buf_Unlock,               // 19
        &buf_Restore,              // 20
    }, "IDirectSoundBuffer");
}

}  // namespace

extern "C" uint64_t host_DirectSoundCreate8(uint64_t, uint64_t out, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    ensureVtables();
    audioVoiceMixer().setGuestReader(&guestReader, nullptr);
    auto sound = std::make_shared<DsObject>();
    sound->kind = DsObject::SOUND;
    const uint64_t handle = allocObj(sound, g_soundVtable);
    if (handle == 0) return kE_OUTOFMEMORY;
    if (out != 0 && !gWrite(out, &handle, sizeof(handle))) return kE_FAIL;
    return kS_OK;
}

extern "C" uint64_t host_DirectSoundCreate(uint64_t guid, uint64_t out,
                                           uint64_t outer, uint64_t a4,
                                           uint64_t a5, uint64_t a6,
                                           uint64_t a7, uint64_t a8) {
    return host_DirectSoundCreate8(guid, out, outer, a4, a5, a6, a7, a8);
}

void registerDirectSoundHostModule() {
    ensureVtables();
    HostModule ds;
    ds.name = "dsound.dll";
    ds.exportsByName = {
        {"DirectSoundCreate", reinterpret_cast<uint64_t>(&host_DirectSoundCreate)},
        {"DirectSoundCreate8",
         reinterpret_cast<uint64_t>(&host_DirectSoundCreate8)},
    };
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    hostModules().push_back(std::move(ds));
}

}  // namespace rottr
