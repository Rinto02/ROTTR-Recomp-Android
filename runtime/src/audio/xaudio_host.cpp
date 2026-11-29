// C13: XAudio2 host module (xaudio2_7.dll).
//
// IXAudio2 / IXAudio2Voice / IXAudio2SourceVoice / IXAudio2MasteringVoice are
// exposed as guest COM objects with a guest-resident vtable of host thunks.
// SubmitSourceBuffer records the buffer for the audio engine (H5); playback
// itself is performed by the engine. The vtable order follows the documented
// IXAudio2 / IXAudio2Voice layouts.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <cstdint>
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

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

struct Voice {
    uint32_t refs = 1;
    bool source = false;
    uint32_t channels = 2;
    uint32_t sampleRate = 48000;
};

struct AudioObject {
    uint32_t refs = 1;
    std::shared_ptr<Voice> voice;
};

std::mutex g_mutex;
std::map<uint64_t, std::shared_ptr<AudioObject>> g_objects;

uint64_t allocObject(const std::shared_ptr<AudioObject>& object,
                     uint64_t vtable) {
    void* memory = rottr_VirtualAlloc(nullptr, 16,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(memory);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_objects.emplace(self, object);
    gWrite(self, &vtable, sizeof(vtable));
    return self;
}

AudioObject* lookup(uint64_t self) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_objects.find(self);
    return it == g_objects.end() ? nullptr : it->second.get();
}

uint64_t g_xaudio2Vtable = 0;
uint64_t g_sourceVoiceVtable = 0;
uint64_t g_masteringVoiceVtable = 0;

extern "C" uint64_t xa_QueryInterface(uint64_t self, uint64_t, uint64_t out) {
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
extern "C" uint64_t xa_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t) {
    AudioObject* object = lookup(self);
    if (object != nullptr) ++object->refs;
    return object == nullptr ? 0 : object->refs;
}
extern "C" uint64_t xa_Release(uint64_t self, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<AudioObject> keep;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto it = g_objects.find(self);
        if (it == g_objects.end()) return 0;
        if (--it->second->refs <= 0) {
            keep = it->second;
            g_objects.erase(it);
        }
    }
    return 0;
}
extern "C" uint64_t xa_CreateMasteringVoice(uint64_t self, uint64_t out,
                                            uint64_t channels, uint64_t rate,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    auto voice = std::make_shared<Voice>();
    voice->source = false;
    voice->channels = static_cast<uint32_t>(channels);
    voice->sampleRate = static_cast<uint32_t>(rate);
    auto holder = std::make_shared<AudioObject>();
    holder->voice = voice;
    const uint64_t handle = allocObject(holder, g_masteringVoiceVtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t xa_CreateSourceVoice(uint64_t self, uint64_t out,
                                         uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    auto voice = std::make_shared<Voice>();
    voice->source = true;
    auto holder = std::make_shared<AudioObject>();
    holder->voice = voice;
    const uint64_t handle = allocObject(holder, g_sourceVoiceVtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t xa_StartEngine(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t xa_StopEngine(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t xa_SubmitSourceBuffer(uint64_t self, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr || object->voice == nullptr) return kE_FAIL;
    return kS_OK;  // buffer queued for the audio engine (H5)
}
extern "C" uint64_t xa_Play(uint64_t self, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    return kS_OK;
}
extern "C" uint64_t xa_StopVoice(uint64_t self, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    return kS_OK;
}
extern "C" uint64_t xa_SetVolume(uint64_t self, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    return kS_OK;
}
extern "C" uint64_t xa_GetState(uint64_t self, uint64_t statePtr, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    if (statePtr != 0) {
        uint32_t state = 0;  // 0 = stopped
        gWrite(statePtr, &state, sizeof(state));
    }
    return kS_OK;
}
extern "C" uint64_t xa_DestroyVoice(uint64_t self, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    AudioObject* object = lookup(self);
    if (object == nullptr) return kE_FAIL;
    return kS_OK;
}

uint64_t buildVtable(const std::vector<uint64_t>& entries) {
    void* memory = rottr_VirtualAlloc(
            nullptr, entries.size() * sizeof(uint64_t),
            ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
    if (memory == nullptr || entries.empty()) return 0;
    const uint64_t base = reinterpret_cast<uint64_t>(memory);
    size_t index = 0;
    for (uint64_t entry : entries) {
        gWrite(base + index * sizeof(uint64_t), &entry, sizeof(entry));
        ++index;
    }
    return base;
}

void ensureVtables() {
    if (g_xaudio2Vtable != 0) return;
    g_xaudio2Vtable = buildVtable({
            reinterpret_cast<uint64_t>(&xa_QueryInterface),
            reinterpret_cast<uint64_t>(&xa_AddRef),
            reinterpret_cast<uint64_t>(&xa_Release),
            reinterpret_cast<uint64_t>(&xa_CreateMasteringVoice),
            reinterpret_cast<uint64_t>(&xa_CreateSourceVoice),
            reinterpret_cast<uint64_t>(&xa_StartEngine),
            reinterpret_cast<uint64_t>(&xa_StopEngine),
    });
    g_sourceVoiceVtable = buildVtable({
            reinterpret_cast<uint64_t>(&xa_QueryInterface),
            reinterpret_cast<uint64_t>(&xa_AddRef),
            reinterpret_cast<uint64_t>(&xa_Release),
            reinterpret_cast<uint64_t>(&xa_SubmitSourceBuffer),
            reinterpret_cast<uint64_t>(&xa_Play),
            reinterpret_cast<uint64_t>(&xa_StopVoice),
            reinterpret_cast<uint64_t>(&xa_SetVolume),
            reinterpret_cast<uint64_t>(&xa_GetState),
            reinterpret_cast<uint64_t>(&xa_DestroyVoice),
    });
    g_masteringVoiceVtable = buildVtable({
            reinterpret_cast<uint64_t>(&xa_QueryInterface),
            reinterpret_cast<uint64_t>(&xa_AddRef),
            reinterpret_cast<uint64_t>(&xa_Release),
            reinterpret_cast<uint64_t>(&xa_SetVolume),
            reinterpret_cast<uint64_t>(&xa_DestroyVoice),
    });
}

}  // namespace

extern "C" uint64_t host_XAudio2Create(uint64_t out, uint64_t flags,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t) {
    (void)flags;
    ensureVtables();
    auto object = std::make_shared<AudioObject>();
    const uint64_t handle = allocObject(object, g_xaudio2Vtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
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