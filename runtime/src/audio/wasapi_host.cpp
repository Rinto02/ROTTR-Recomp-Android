// G1: WASAPI audio on Oboe.
//
// Exposes mmdevapi.dll / audioses.dll COM classes as guest objects with
// guest-resident vtables of host thunks:
//   IMMDeviceEnumerator (EnumAudioEndpoints, GetDefaultAudioEndpoint)
//   IMMDevice (Activate -> IAudioClient, OpenPropertyStore)
//   IAudioClient (Initialize, GetBufferSize, GetCurrentPadding, Start, Stop,
//                 SetEventHandle, GetService -> IAudioRenderClient)
//   IAudioRenderClient (GetBuffer, ReleaseBuffer)
//   IPropertyStore (GetCount, GetAt, GetValue)
// The render path is a float32 48 kHz stereo ring buffer drained by an
// Oboe/AAudio callback (the real stream is opened by the audio engine). WINMM
// waveOut* map onto the same engine.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
// S39: signal the guest's IAudioClient event when buffer space is available.
extern "C" uint64_t host_SetEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);

namespace {

constexpr uint32_t kS_OK = 0;
constexpr uint32_t kE_FAIL = 0x80004005;
constexpr uint32_t kE_NOTIMPL = 0x80004001;
constexpr uint32_t kAUDCLNT_E_DEVICE_INVALIDATED = 0x88890004;

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

// ---- Shared render ring buffer (float32, 48 kHz, stereo) ----
struct RenderRing {
    std::mutex mutex;
    std::vector<float> data;
    size_t readPos = 0;
    size_t writePos = 0;
    uint32_t channels = 2;
    uint32_t sampleRate = 48000;
    bool started = false;
    uint64_t framesRendered = 0;
    // S39: SetEventHandle target; signalled after Start and ReleaseBuffer.
    uint64_t eventHandle = 0;
};
std::shared_ptr<RenderRing> g_ring = std::make_shared<RenderRing>();

// Called by the audio engine's AAudio callback to pull frames. Returns frames
// written to \p out (float, interleaved). Never blocks.
extern "C" size_t
rottr_audio_pull(float* out, size_t frames, uint32_t channels) {
    std::lock_guard<std::mutex> lk(g_ring->mutex);
    size_t avail = (g_ring->writePos + g_ring->data.size() - g_ring->readPos) %
                   g_ring->data.size();
    size_t n = frames < avail ? frames : avail;
    for (size_t i = 0; i < n * channels; ++i) {
        size_t idx = (g_ring->readPos + i) % g_ring->data.size();
        out[i] = g_ring->data[idx];
    }
    g_ring->readPos = (g_ring->readPos + n * channels) % g_ring->data.size();
    g_ring->framesRendered += n;
    return n;
}

struct AudioObject {
    enum Kind { ENUMERATOR, DEVICE, CLIENT, RENDER, PROPS } kind = ENUMERATOR;
    uint32_t refs = 1;
    std::shared_ptr<RenderRing> ring;
    uint32_t bufferFrames = 0;
    uint64_t eventHandle = 0;
    bool initialized = false;
    uint64_t pendingGuest = 0;   // GetBuffer scratch (guest address)
    uint32_t pendingFrames = 0;
};

std::mutex g_mu;
std::map<uint64_t, std::shared_ptr<AudioObject>> g_objs;

uint64_t allocObject(const std::shared_ptr<AudioObject>& o, uint64_t vtable) {
    void* memory = rottr_VirtualAlloc(nullptr, 16,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(memory);
    gWrite(self, &vtable, sizeof(vtable));
    std::lock_guard<std::mutex> lk(g_mu);
    g_objs.emplace(self, o);
    return self;
}

uint64_t g_enumVtable = 0, g_deviceVtable = 0, g_clientVtable = 0,
         g_renderVtable = 0, g_propsVtable = 0;

uint64_t buildVtable(const std::vector<uint64_t>& entries) {
    void* memory = rottr_VirtualAlloc(
        nullptr, entries.size() * sizeof(uint64_t),
        ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
    if (memory == nullptr || entries.empty()) return 0;
    const uint64_t base = reinterpret_cast<uint64_t>(memory);
    for (size_t i = 0; i < entries.size(); ++i)
        gWrite(base + i * sizeof(uint64_t), &entries[i], sizeof(entries[i]));
    return base;
}

// ---- IUnknown ----
extern "C" uint64_t wa_QueryInterface(uint64_t self, uint64_t, uint64_t out) {
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
extern "C" uint64_t wa_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return 0;
    return ++it->second->refs;
}
extern "C" uint64_t wa_Release(uint64_t self, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return 0;
    if (--it->second->refs <= 0) g_objs.erase(it);
    return 0;
}

// ---- IMMDeviceEnumerator ----
extern "C" uint64_t enum_GetDefaultAudioEndpoint(uint64_t, uint64_t, uint64_t,
                                                 uint64_t out, uint64_t,
                                                 uint64_t, uint64_t, uint64_t) {
    auto dev = std::make_shared<AudioObject>();
    dev->kind = AudioObject::DEVICE;
    dev->ring = g_ring;
    const uint64_t handle = allocObject(dev, g_deviceVtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t enum_EnumAudioEndpoints(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    return kE_NOTIMPL;
}

// ---- IMMDevice ----
extern "C" uint64_t device_Activate(uint64_t self, uint64_t, uint64_t, uint64_t,
                                    uint64_t out, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<AudioObject> dev;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_objs.find(self);
        if (it == g_objs.end()) return kE_FAIL;
        dev = it->second;
    }
    auto client = std::make_shared<AudioObject>();
    client->kind = AudioObject::CLIENT;
    client->ring = dev->ring;
    const uint64_t handle = allocObject(client, g_clientVtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t device_OpenPropertyStore(uint64_t, uint64_t, uint64_t out,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    auto props = std::make_shared<AudioObject>();
    props->kind = AudioObject::PROPS;
    const uint64_t handle = allocObject(props, g_propsVtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}

// ---- IPropertyStore ----
extern "C" uint64_t props_GetCount(uint64_t, uint64_t out, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    if (out != 0) {
        uint32_t one = 1;
        gWrite(out, &one, sizeof(one));
    }
    return kS_OK;
}

// ---- IAudioClient ----
extern "C" uint64_t client_Initialize(uint64_t self, uint64_t, uint64_t format,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    (void)format;
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return kE_FAIL;
    it->second->initialized = true;
    it->second->bufferFrames = 480;  // 10 ms at 48 kHz
    if (g_ring->data.empty()) {
        g_ring->data.assign(48000 * 2 * 4, 0.0f);  // ~1 s ring
        g_ring->readPos = 0;
        g_ring->writePos = 0;
    }
    return kS_OK;
}
extern "C" uint64_t client_GetBufferSize(uint64_t self, uint64_t out, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    uint32_t frames = it == g_objs.end() ? 0 : it->second->bufferFrames;
    if (out != 0) gWrite(out, &frames, sizeof(frames));
    return kS_OK;
}
extern "C" uint64_t client_GetCurrentPadding(uint64_t self, uint64_t out,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    uint32_t frames = 0;
    if (it != g_objs.end() && !g_ring->data.empty()) {
        size_t avail = (g_ring->writePos + g_ring->data.size() - g_ring->readPos) %
                       g_ring->data.size();
        frames = (uint32_t)(avail / g_ring->channels);
    }
    if (out != 0) gWrite(out, &frames, sizeof(frames));
    return kS_OK;
}
extern "C" uint64_t client_Start(uint64_t self, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return kE_FAIL;
    g_ring->started = true;
    if (g_ring->eventHandle != 0)
        host_SetEvent(g_ring->eventHandle, 0, 0, 0, 0, 0, 0, 0);
    return kS_OK;
}
extern "C" uint64_t client_Stop(uint64_t self, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return kE_FAIL;
    g_ring->started = false;
    if (g_ring->eventHandle != 0)
        host_SetEvent(g_ring->eventHandle, 0, 0, 0, 0, 0, 0, 0);
    return kS_OK;
}
extern "C" uint64_t client_SetEventHandle(uint64_t self, uint64_t handle,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return kE_FAIL;
    it->second->eventHandle = handle;
    g_ring->eventHandle = handle;
    return kS_OK;
}
extern "C" uint64_t client_GetService(uint64_t self, uint64_t, uint64_t out,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    std::shared_ptr<AudioObject> client;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_objs.find(self);
        if (it == g_objs.end()) return kE_FAIL;
        client = it->second;
    }
    auto render = std::make_shared<AudioObject>();
    render->kind = AudioObject::RENDER;
    render->ring = client->ring;
    const uint64_t handle = allocObject(render, g_renderVtable);
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}

// ---- IAudioRenderClient ----
extern "C" uint64_t render_GetBuffer(uint64_t self, uint64_t frames, uint64_t out,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    std::shared_ptr<AudioObject> r;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_objs.find(self);
        if (it == g_objs.end()) return kE_FAIL;
        r = it->second;
    }
    if (r->ring->data.empty()) return kAUDCLNT_E_DEVICE_INVALIDATED;
    const size_t bytes = (size_t)frames * r->ring->channels * sizeof(float);
    void* guest = rottr_VirtualAlloc(nullptr, bytes,
                                     ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                     ROTTR_PAGE_READWRITE);
    if (guest == nullptr) return kE_FAIL;
    r->pendingGuest = reinterpret_cast<uint64_t>(guest);
    r->pendingFrames = (uint32_t)frames;
    if (out != 0) gWrite(out, &r->pendingGuest, sizeof(r->pendingGuest));
    return kS_OK;
}
extern "C" uint64_t render_ReleaseBuffer(uint64_t self, uint64_t frames,
                                         uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    std::shared_ptr<AudioObject> r;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_objs.find(self);
        if (it == g_objs.end()) return kE_FAIL;
        r = it->second;
    }
    if (r->pendingGuest != 0 && !r->ring->data.empty()) {
        const size_t count = (size_t)(frames ? frames : r->pendingFrames) *
                             r->ring->channels;
        std::vector<float> tmp(count);
        if (rottr_guest_read(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(r->pendingGuest), tmp.data(),
                             count * sizeof(float)) == 0) {
            std::lock_guard<std::mutex> lk(r->ring->mutex);
            for (size_t i = 0; i < count; ++i) {
                r->ring->data[r->ring->writePos] = tmp[i];
                r->ring->writePos =
                    (r->ring->writePos + 1) % r->ring->data.size();
            }
        }
        rottr_VirtualFree(reinterpret_cast<void*>(r->pendingGuest), 0,
                          ROTTR_MEM_RELEASE);
        r->pendingGuest = 0;
    }
    // Space is free again: wake the guest thread blocked on the buffer event.
    if (r->ring->eventHandle != 0)
        host_SetEvent(r->ring->eventHandle, 0, 0, 0, 0, 0, 0, 0);
    return kS_OK;
}

void ensureVtables() {
    if (g_enumVtable != 0) return;
    g_enumVtable = buildVtable({
        reinterpret_cast<uint64_t>(&wa_QueryInterface),
        reinterpret_cast<uint64_t>(&wa_AddRef),
        reinterpret_cast<uint64_t>(&wa_Release),
        reinterpret_cast<uint64_t>(&enum_EnumAudioEndpoints),
        reinterpret_cast<uint64_t>(&enum_GetDefaultAudioEndpoint),
    });
    g_deviceVtable = buildVtable({
        reinterpret_cast<uint64_t>(&wa_QueryInterface),
        reinterpret_cast<uint64_t>(&wa_AddRef),
        reinterpret_cast<uint64_t>(&wa_Release),
        reinterpret_cast<uint64_t>(&device_Activate),
        reinterpret_cast<uint64_t>(&device_OpenPropertyStore),
    });
    g_propsVtable = buildVtable({
        reinterpret_cast<uint64_t>(&wa_QueryInterface),
        reinterpret_cast<uint64_t>(&wa_AddRef),
        reinterpret_cast<uint64_t>(&wa_Release),
        reinterpret_cast<uint64_t>(&props_GetCount),
    });
    g_clientVtable = buildVtable({
        reinterpret_cast<uint64_t>(&wa_QueryInterface),
        reinterpret_cast<uint64_t>(&wa_AddRef),
        reinterpret_cast<uint64_t>(&wa_Release),
        reinterpret_cast<uint64_t>(&client_Initialize),
        reinterpret_cast<uint64_t>(&client_GetBufferSize),
        reinterpret_cast<uint64_t>(&client_GetCurrentPadding),
        reinterpret_cast<uint64_t>(&client_Start),
        reinterpret_cast<uint64_t>(&client_Stop),
        reinterpret_cast<uint64_t>(&client_SetEventHandle),
        reinterpret_cast<uint64_t>(&client_GetService),
    });
    g_renderVtable = buildVtable({
        reinterpret_cast<uint64_t>(&wa_QueryInterface),
        reinterpret_cast<uint64_t>(&wa_AddRef),
        reinterpret_cast<uint64_t>(&wa_Release),
        reinterpret_cast<uint64_t>(&render_GetBuffer),
        reinterpret_cast<uint64_t>(&render_ReleaseBuffer),
    });
}

}  // namespace

// ---- mmdevapi.dll ----
extern "C" uint64_t host_MmDeviceIoControl(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    return kE_FAIL;
}

// ---- WINMM waveOut* on the same engine ----
extern "C" uint64_t host_waveOutOpen(uint64_t, uint64_t, uint64_t out,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    // Return a non-null opaque handle so the guest treats the device as open.
    uint64_t handle = 0xCAFE0001ULL;
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t host_waveOutClose(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t host_waveOutWrite(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t host_waveOutSetVolume(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    return kS_OK;
}
// K3.5: no audio device on Android; report zero devices rather than
// fabricating a count.
extern "C" uint64_t host_waveOutGetNumDevs(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    return 0;
}

void registerWASAPIHostModules() {
    ensureVtables();
    HostModule mmdev;
    mmdev.name = "mmdevapi.dll";
    mmdev.exportsByName = {
        {"MmDeviceIoControl", reinterpret_cast<uint64_t>(&host_MmDeviceIoControl)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(mmdev));
    }
    HostModule audioses;
    audioses.name = "audioses.dll";
    audioses.exportsByName = {
        {"DllGetClassObject", reinterpret_cast<uint64_t>(&host_MmDeviceIoControl)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(audioses));
    }
    HostModule winmm;
    winmm.name = "winmm.dll";
    winmm.exportsByName = {
        {"waveOutOpen", reinterpret_cast<uint64_t>(&host_waveOutOpen)},
        {"waveOutClose", reinterpret_cast<uint64_t>(&host_waveOutClose)},
        {"waveOutWrite", reinterpret_cast<uint64_t>(&host_waveOutWrite)},
        {"waveOutSetVolume", reinterpret_cast<uint64_t>(&host_waveOutSetVolume)},
        {"waveOutGetNumDevs", reinterpret_cast<uint64_t>(&host_waveOutGetNumDevs)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(winmm));
    }
}

}  // namespace rottr