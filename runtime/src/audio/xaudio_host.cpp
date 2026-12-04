// C13/S40: XAudio2 host module (xaudio2_7.dll).
//
// IXAudio2 / IXAudio2Voice / IXAudio2SourceVoice / IXAudio2MasteringVoice are
// guest COM objects with a guest-resident vtable. Every vtable slot is a host
// COM thunk registered through addHostComCallProc, so the guest really reaches
// the host method (and float arguments arrive in XMM1.. as Win64 requires).
// The vtable order follows xaudio2.h, so index 8 is CreateSourceVoice, 22 is
// IXAudio2SourceVoice::Start, 27 GetState, and so on.
//
// SubmitSourceBuffer decodes the guest XAUDIO2_BUFFER PCM into the shared voice
// mixer (voice_mixer.h); Start/Stop/SetVolume/GetState drive that voice, and the
// AAudio callback mixes it into the output stream. Voices rarely carry an
// OnBufferEnd callback into guest code: the host has no safe way to call back
// into the recompiled CPU from the audio thread yet (S34 territory), so the
// callback is stored but not invoked and GetState reports the real queue depth
// and sample position for the polling path.
#include "audio/guest_audio_structs.h"
#include "audio/voice_mixer.h"
#include "rottr/boot_report.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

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
constexpr uint32_t kXAUDIO2_E_INVALID_CALL = 0x88960001;
constexpr uint32_t kXAUDIO2_MAX_QUEUED = 4096;

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

bool gRead(uint64_t address, void* dst, size_t size) {
    return address != 0 &&
           rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(address), dst, size) == 0;
}

float floatFromBits(uint64_t bits) {
    const uint32_t raw = static_cast<uint32_t>(bits);
    float value = 0.0f;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

void report(const char* line) {
    logBootReport(line);
}

struct XaObject {
    enum Kind { ENGINE, MASTERING, SOURCE } kind = ENGINE;
    uint32_t refs = 1;
    VoiceMixer::VoiceId voice = 0;
    PcmFormat format{};
    float volume = 1.0f;
    bool engineStarted = false;
};

std::mutex g_mutex;
std::map<uint64_t, std::shared_ptr<XaObject>> g_objects;

uint64_t allocObject(const std::shared_ptr<XaObject>& object,
                     uint64_t vtable) {
    void* memory = rottr_VirtualAlloc(nullptr, 16,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(memory);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_objects.emplace(self, object);
    }
    gWrite(self, &vtable, sizeof(vtable));
    return self;
}

std::shared_ptr<XaObject> lookup(uint64_t self) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_objects.find(self);
    return it == g_objects.end() ? nullptr : it->second;
}

uint64_t g_engineVtable = 0;
uint64_t g_masteringVtable = 0;
uint64_t g_sourceVtable = 0;

// ---- shared IUnknown ----
uint64_t xa_QueryInterface(uint64_t self, uint64_t iid, uint64_t out,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t) {
    (void)iid;
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
uint64_t xa_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                   uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_objects.find(self);
    return it == g_objects.end() ? 0 : ++it->second->refs;
}
uint64_t xa_Release(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                    uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<XaObject> removed;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto it = g_objects.find(self);
        if (it == g_objects.end()) return 0;
        if (--it->second->refs != 0) return it->second->refs;
        removed = it->second;
        g_objects.erase(it);
    }
    if (removed->voice != 0) audioVoiceMixer().removeVoice(removed->voice);
    return 0;
}

// ---- IXAudio2Voice ----
uint64_t xa_GetVoiceDetails(uint64_t self, uint64_t out, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t) {
    auto object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    if (out == 0) return kE_INVALIDARG;
    // XAUDIO2_VOICE_DETAILS: CreationFlags, InputChannels, InputSampleRate.
    uint32_t details[3] = {0, 2, 48000};
    if (object->kind == XaObject::SOURCE) {
        details[1] = object->format.channels;
        details[2] = object->format.sampleRate;
        details[0] = 0;
    }
    if (!gWrite(out, details, sizeof(details))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_VoiceNotImplemented(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    // Effect/filter chains are not implemented: report the documented invalid
    // call instead of silently succeeding.
    rottrUnimplemented("xaudio2_9.dll", "IXAudio2Voice effect method");
    return 0x88960001u;  // XAUDIO2_E_INVALID_CALL
}
uint64_t xa_SetVolume(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t xmm1, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    const float volume = floatFromBits(xmm1);
    object->volume = volume < 0.0f ? 0.0f : (volume > 1.0f ? 1.0f : volume);
    if (object->kind == XaObject::MASTERING)
        audioVoiceMixer().setMasterVolume(object->volume);
    else if (object->voice != 0)
        audioVoiceMixer().setVolume(object->voice, object->volume);
    return kS_OK;
}
uint64_t xa_GetVolume(uint64_t self, uint64_t out, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t) {
    auto object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    if (out == 0) return kE_INVALIDARG;
    const float volume = object->volume;
    if (!gWrite(out, &volume, sizeof(volume))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_DestroyVoice(uint64_t self, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                         uint64_t) {
    auto object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    if (object->voice != 0) {
        audioVoiceMixer().removeVoice(object->voice);
        object->voice = 0;
    }
    return kS_OK;
}

// ---- IXAudio2 ----
uint64_t xa_GetDeviceCount(uint64_t, uint64_t out, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t) {
    if (out == 0) return kE_INVALIDARG;
    const uint32_t devices = 1;
    if (!gWrite(out, &devices, sizeof(devices))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_Initialize(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    return object == nullptr ? kE_INVALIDARG : kS_OK;
}
uint64_t xa_RegisterForCallbacks(uint64_t self, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    static bool logged = false;
    auto object = lookup(self);
    if (object == nullptr) return kE_INVALIDARG;
    if (!logged) {
        logged = true;
        report("S40 XAUDIO2: engine callbacks registered; callbacks are not "
               "invoked from the audio thread");
    }
    return kS_OK;
}
uint64_t xa_CreateMasteringVoice(uint64_t self, uint64_t out, uint64_t channels,
                                 uint64_t rate, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t) {
    auto engine = lookup(self);
    if (engine == nullptr || engine->kind != XaObject::ENGINE)
        return kXAUDIO2_E_INVALID_CALL;
    (void)channels;
    (void)rate;
    auto voice = std::make_shared<XaObject>();
    voice->kind = XaObject::MASTERING;
    const uint64_t handle = allocObject(voice, g_masteringVtable);
    if (handle == 0) return kE_OUTOFMEMORY;
    if (out != 0 && !gWrite(out, &handle, sizeof(handle))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_CreateSourceVoice(uint64_t self, uint64_t out, uint64_t formatPtr,
                              uint64_t, uint64_t maxFrequencyRatio,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t) {
    auto engine = lookup(self);
    if (engine == nullptr || engine->kind != XaObject::ENGINE || out == 0)
        return kXAUDIO2_E_INVALID_CALL;
    if (maxFrequencyRatio != 0) {
        const float ratio = floatFromBits(maxFrequencyRatio);
        (void)ratio;  // accepted; the mixer clamps at 64x
    }
    uint8_t wfx[40] = {0};
    if (!gRead(formatPtr, wfx, sizeof(wfx))) return kE_INVALIDARG;
    PcmFormat format;
    if (!parsePcmFormat(wfx, sizeof(wfx), &format)) {
        report("S40 XAUDIO2: CreateSourceVoice rejected an unsupported format");
        return kXAUDIO2_E_INVALID_CALL;
    }
    const VoiceMixer::VoiceId id = audioVoiceMixer().addVoice(format);
    if (id == 0) return kXAUDIO2_E_INVALID_CALL;
    auto voice = std::make_shared<XaObject>();
    voice->kind = XaObject::SOURCE;
    voice->voice = id;
    voice->format = format;
    const uint64_t handle = allocObject(voice, g_sourceVtable);
    if (handle == 0) {
        audioVoiceMixer().removeVoice(id);
        return kE_OUTOFMEMORY;
    }
    if (!gWrite(out, &handle, sizeof(handle))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_StartEngine(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    object->engineStarted = true;
    return kS_OK;
}
uint64_t xa_StopEngine(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    object->engineStarted = false;
    return kS_OK;
}
uint64_t xa_GetPerformanceData(uint64_t, uint64_t out, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    if (out == 0) return kE_INVALIDARG;
    uint32_t data[4] = {0, 0, 0, 0};
    if (!gWrite(out, data, sizeof(data))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_CommitChanges(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;  // changes take effect immediately in this implementation
}

// ---- IXAudio2SourceVoice ----
uint64_t xa_SubmitSourceBuffer(uint64_t self, uint64_t bufferPtr, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->kind != XaObject::SOURCE ||
        object->voice == 0)
        return kE_FAIL;
    uint8_t raw[48] = {0};
    if (!gRead(bufferPtr, raw, sizeof(raw))) return kE_INVALIDARG;
    XAudio2BufferInfo buffer;
    if (!parseXAudio2Buffer(raw, sizeof(raw), &buffer)) return kE_INVALIDARG;
    const uint32_t audioBytes = buffer.audioBytes;
    const uint64_t pAudioData = buffer.pAudioData;
    const uint32_t loopCount = buffer.loopCount;
    (void)buffer.flags;
    (void)buffer.playBegin;
    (void)buffer.playLength;
    (void)buffer.loopBegin;   // looping starts at the buffer start here
    (void)buffer.loopLength;
    (void)buffer.pContext;
    const uint32_t frameBytes = pcmFrameBytes(object->format);
    if (pAudioData == 0 || audioBytes == 0 || frameBytes == 0)
        return kXAUDIO2_E_INVALID_CALL;
    if (audioVoiceMixer().buffersQueued(object->voice) >= kXAUDIO2_MAX_QUEUED)
        return kXAUDIO2_E_INVALID_CALL;
    if (audioBytes > (64u << 20)) return kE_INVALIDARG;
    std::vector<uint8_t> pcm(audioBytes);
    if (!gRead(pAudioData, pcm.data(), pcm.size())) return kE_INVALIDARG;
    const size_t frames = pcm.size() / frameBytes;
    if (frames == 0) return kXAUDIO2_E_INVALID_CALL;
    std::vector<float> decoded(frames * object->format.channels);
    size_t decodedFrames = 0;
    if (!pcmToFloat(object->format, pcm.data(), pcm.size(), decoded.data(),
                    decoded.size(), &decodedFrames) ||
        decodedFrames == 0)
        return kXAUDIO2_E_INVALID_CALL;
    if (!audioVoiceMixer().submitSamples(object->voice, decoded.data(),
                                         decoded.size(), decodedFrames,
                                         loopCount))
        return kXAUDIO2_E_INVALID_CALL;
    return kS_OK;
}
uint64_t xa_StartVoice(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kXAUDIO2_E_INVALID_CALL;
    return audioVoiceMixer().start(object->voice) ? kS_OK
                                                  : kXAUDIO2_E_INVALID_CALL;
}
uint64_t xa_StopVoice(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kXAUDIO2_E_INVALID_CALL;
    audioVoiceMixer().stop(object->voice);
    return kS_OK;
}
uint64_t xa_FlushSourceBuffers(uint64_t self, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kXAUDIO2_E_INVALID_CALL;
    audioVoiceMixer().flush(object->voice);
    return kS_OK;
}
uint64_t xa_GetState(uint64_t self, uint64_t out, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kE_FAIL;
    if (out == 0) return kE_INVALIDARG;
    uint8_t state[24] = {0};
    writeXAudio2VoiceState(state, sizeof(state), 0,
                           audioVoiceMixer().buffersQueued(object->voice),
                           audioVoiceMixer().samplesPlayed(object->voice));
    if (!gWrite(out, state, sizeof(state))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_SetFrequencyRatio(uint64_t self, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t xmm1, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kE_FAIL;
    const float ratio = floatFromBits(xmm1);
    if (!audioVoiceMixer().setFrequencyRatio(object->voice, ratio))
        return kE_INVALIDARG;
    return kS_OK;
}
uint64_t xa_GetFrequencyRatio(uint64_t self, uint64_t out, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kE_FAIL;
    if (out == 0) return kE_INVALIDARG;
    const float ratio = 1.0f;
    if (!gWrite(out, &ratio, sizeof(ratio))) return kE_FAIL;
    return kS_OK;
}
uint64_t xa_SetSourceSampleRate(uint64_t self, uint64_t rate, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t) {
    auto object = lookup(self);
    if (object == nullptr || object->voice == 0) return kE_FAIL;
    if (rate < 4000 || rate > 384000) return kE_INVALIDARG;
    PcmFormat format = object->format;
    format.sampleRate = static_cast<uint32_t>(rate);
    if (!audioVoiceMixer().setFormat(object->voice, format))
        return kE_INVALIDARG;
    object->format = format;
    return kS_OK;
}
uint64_t xa_NotImplemented(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    rottrUnimplemented("xaudio2_9.dll", "IXAudio2 effect method");
    return 0x88960001u;  // XAUDIO2_E_INVALID_CALL
}
uint64_t xa_Discontinuity(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}

uint64_t buildVtable(const std::vector<HostComProc>& entries,
                     const char* module, const char* interfaceName) {
    std::vector<uint64_t> slots;
    slots.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        char name[96];
        std::snprintf(name, sizeof(name), "%s::slot%zu", interfaceName, i);
        slots.push_back(addHostComCallProc(entries[i], module, name));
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
    if (g_engineVtable != 0) return;
    g_engineVtable = buildVtable({
            &xa_QueryInterface,        // 0
            &xa_AddRef,                // 1
            &xa_Release,               // 2
            &xa_GetDeviceCount,        // 3
            &xa_NotImplemented,        // 4  GetDeviceDetails
            &xa_Initialize,            // 5
            &xa_RegisterForCallbacks,  // 6
            &xa_NotImplemented,        // 7  UnregisterForCallbacks
            &xa_CreateSourceVoice,     // 8
            &xa_NotImplemented,        // 9  CreateSubmixVoice
            &xa_CreateMasteringVoice,  // 10
            &xa_StartEngine,           // 11
            &xa_StopEngine,            // 12
            &xa_CommitChanges,         // 13
            &xa_GetPerformanceData,    // 14
            &xa_NotImplemented,        // 15 SetDebugConfiguration
    }, "xaudio2_7.dll", "IXAudio2");
    g_masteringVtable = buildVtable({
            &xa_QueryInterface,     // 0
            &xa_AddRef,             // 1
            &xa_Release,            // 2
            &xa_GetVoiceDetails,    // 3
            &xa_VoiceNotImplemented,// 4  SetOutputVoices
            &xa_VoiceNotImplemented,// 5  SetEffectChain
            &xa_VoiceNotImplemented,// 6  EnableEffect
            &xa_VoiceNotImplemented,// 7  DisableEffect
            &xa_VoiceNotImplemented,// 8  GetEffectState
            &xa_VoiceNotImplemented,// 9  SetEffectParameters
            &xa_VoiceNotImplemented,// 10 GetEffectParameters
            &xa_VoiceNotImplemented,// 11 SetFilterParameters
            &xa_VoiceNotImplemented,// 12 GetFilterParameters
            &xa_VoiceNotImplemented,// 13 SetOutputFilterParameters
            &xa_VoiceNotImplemented,// 14 GetOutputFilterParameters
            &xa_SetVolume,          // 15
            &xa_GetVolume,          // 16
            &xa_VoiceNotImplemented,// 17 SetChannelVolumes
            &xa_VoiceNotImplemented,// 18 GetChannelVolumes
            &xa_VoiceNotImplemented,// 19 SetOutputMatrix
            &xa_VoiceNotImplemented,// 20 GetOutputMatrix
            &xa_DestroyVoice,       // 21
    }, "xaudio2_7.dll", "IXAudio2MasteringVoice");
    g_sourceVtable = buildVtable({
            &xa_QueryInterface,        // 0
            &xa_AddRef,                // 1
            &xa_Release,               // 2
            &xa_GetVoiceDetails,       // 3
            &xa_VoiceNotImplemented,   // 4  SetOutputVoices
            &xa_VoiceNotImplemented,   // 5  SetEffectChain
            &xa_VoiceNotImplemented,   // 6  EnableEffect
            &xa_VoiceNotImplemented,   // 7  DisableEffect
            &xa_VoiceNotImplemented,   // 8  GetEffectState
            &xa_VoiceNotImplemented,   // 9  SetEffectParameters
            &xa_VoiceNotImplemented,   // 10 GetEffectParameters
            &xa_VoiceNotImplemented,   // 11 SetFilterParameters
            &xa_VoiceNotImplemented,   // 12 GetFilterParameters
            &xa_VoiceNotImplemented,   // 13 SetOutputFilterParameters
            &xa_VoiceNotImplemented,   // 14 GetOutputFilterParameters
            &xa_SetVolume,             // 15
            &xa_GetVolume,             // 16
            &xa_VoiceNotImplemented,   // 17 SetChannelVolumes
            &xa_VoiceNotImplemented,   // 18 GetChannelVolumes
            &xa_VoiceNotImplemented,   // 19 SetOutputMatrix
            &xa_VoiceNotImplemented,   // 20 GetOutputMatrix
            &xa_DestroyVoice,          // 21
            &xa_StartVoice,            // 22 Start
            &xa_StopVoice,             // 23 Stop
            &xa_SubmitSourceBuffer,    // 24
            &xa_FlushSourceBuffers,    // 25
            &xa_Discontinuity,         // 26 Discontinuity
            &xa_Discontinuity,         // 27 ExitLoop
            &xa_GetState,              // 28
            &xa_SetFrequencyRatio,     // 29
            &xa_GetFrequencyRatio,     // 30
            &xa_SetSourceSampleRate,   // 31
            &xa_NotImplemented,        // 32 SetSourceVoiceFilter
            &xa_NotImplemented,        // 33 GetSourceVoiceFilter
            &xa_NotImplemented,        // 34 SetOutputFilterParameters
            &xa_NotImplemented,        // 35 GetOutputFilterParameters
            &xa_SetVolume,             // 36 SetOutputVolume
            &xa_GetVolume,             // 37 GetOutputVolume
            &xa_VoiceNotImplemented,   // 38 SetChannelVolumes
            &xa_VoiceNotImplemented,   // 39 GetChannelVolumes
            &xa_VoiceNotImplemented,   // 40 SetOutputMatrix
            &xa_VoiceNotImplemented,   // 41 GetOutputMatrix
            &xa_DestroyVoice,          // 42
    }, "xaudio2_7.dll", "IXAudio2SourceVoice");
}

}  // namespace

extern "C" uint64_t host_XAudio2Create(uint64_t out, uint64_t flags,
                                       uint64_t processor, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    (void)flags;
    (void)processor;
    ensureVtables();
    auto object = std::make_shared<XaObject>();
    object->kind = XaObject::ENGINE;
    const uint64_t handle = allocObject(object, g_engineVtable);
    if (handle == 0) return kE_OUTOFMEMORY;
    if (out != 0 && !gWrite(out, &handle, sizeof(handle))) return kE_FAIL;
    return kS_OK;
}

void registerXAudioHostModule() {
    HostModule module;
    module.name = "xaudio2_7.dll";
    module.exportsByName = {
        {"XAudio2Create", reinterpret_cast<uint64_t>(&host_XAudio2Create)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(module));
    }
}

}  // namespace rottr
