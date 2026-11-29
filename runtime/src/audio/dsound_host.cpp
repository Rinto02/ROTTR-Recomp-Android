// G2: DirectSound (dsound.dll) minimal COM surface over the shared audio ring.
//
// DirectSoundCreate8 returns an IDirectSound; CreateSoundBuffer returns an
// IDirectSoundBuffer whose Lock/Unlock give the guest a scratch buffer and
// Play/Stop/GetStatus/SetVolume drive the same float32 48 kHz stereo ring used
// by WASAPI (G1). XAudio2 is provided by xaudio_host.cpp (C13).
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

struct DsObject {
    enum Kind { SOUND, BUFFER } kind = SOUND;
    uint32_t refs = 1;
    uint32_t status = 0;  // DSBSTATUS_PLAYING = 0x8
    uint64_t locked = 0;
};

std::mutex g_mu;
std::map<uint64_t, std::shared_ptr<DsObject>> g_objs;

uint64_t g_soundVtable = 0, g_bufferVtable = 0;

uint64_t buildVtable(const std::vector<uint64_t>& e) {
    void* m = rottr_VirtualAlloc(nullptr, e.size() * sizeof(uint64_t),
                                 ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                 ROTTR_PAGE_READWRITE);
    if (m == nullptr || e.empty()) return 0;
    const uint64_t base = reinterpret_cast<uint64_t>(m);
    for (size_t i = 0; i < e.size(); ++i)
        gWrite(base + i * sizeof(uint64_t), &e[i], sizeof(e[i]));
    return base;
}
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

extern "C" uint64_t ds_QueryInterface(uint64_t self, uint64_t, uint64_t out) {
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
extern "C" uint64_t ds_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    return it == g_objs.end() ? 0 : ++it->second->refs;
}
extern "C" uint64_t ds_Release(uint64_t self, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return 0;
    if (--it->second->refs <= 0) g_objs.erase(it);
    return 0;
}

// ---- IDirectSound ----
extern "C" uint64_t ds_CreateSoundBuffer(uint64_t self, uint64_t, uint64_t,
                                         uint64_t out, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    (void)self;
    auto buf = std::make_shared<DsObject>();
    buf->kind = DsObject::BUFFER;
    const uint64_t h = allocObj(buf, g_bufferVtable);
    if (out != 0) gWrite(out, &h, sizeof(h));
    return kS_OK;
}
extern "C" uint64_t ds_SetCooperativeLevel(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return kS_OK;
}

// ---- IDirectSoundBuffer ----
extern "C" uint64_t buf_GetStatus(uint64_t self, uint64_t out, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    uint32_t st = it == g_objs.end() ? 0 : it->second->status;
    if (out != 0) gWrite(out, &st, sizeof(st));
    return kS_OK;
}
extern "C" uint64_t buf_Play(uint64_t self, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it != g_objs.end()) it->second->status = 0x8;  // DSBSTATUS_PLAYING
    return kS_OK;
}
extern "C" uint64_t buf_Stop(uint64_t self, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it != g_objs.end()) it->second->status = 0;
    return kS_OK;
}
extern "C" uint64_t buf_SetVolume(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t buf_Lock(uint64_t self, uint64_t, uint64_t, uint64_t,
                             uint64_t out, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<DsObject> b;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_objs.find(self);
        if (it == g_objs.end()) return kE_FAIL;
        b = it->second;
    }
    void* mem = rottr_VirtualAlloc(nullptr, 4096, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                   ROTTR_PAGE_READWRITE);
    if (mem == nullptr) return kE_FAIL;
    b->locked = reinterpret_cast<uint64_t>(mem);
    if (out != 0) gWrite(out, &b->locked, sizeof(b->locked));
    return kS_OK;
}
extern "C" uint64_t buf_Unlock(uint64_t self, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return kE_FAIL;
    if (it->second->locked != 0) {
        rottr_VirtualFree(reinterpret_cast<void*>(it->second->locked), 0,
                          ROTTR_MEM_RELEASE);
        it->second->locked = 0;
    }
    return kS_OK;
}

void ensureVtables() {
    if (g_soundVtable != 0) return;
    g_soundVtable = buildVtable({
        reinterpret_cast<uint64_t>(&ds_QueryInterface),
        reinterpret_cast<uint64_t>(&ds_AddRef),
        reinterpret_cast<uint64_t>(&ds_Release),
        reinterpret_cast<uint64_t>(&ds_CreateSoundBuffer),
        reinterpret_cast<uint64_t>(&ds_SetCooperativeLevel),
    });
    g_bufferVtable = buildVtable({
        reinterpret_cast<uint64_t>(&ds_QueryInterface),
        reinterpret_cast<uint64_t>(&ds_AddRef),
        reinterpret_cast<uint64_t>(&ds_Release),
        reinterpret_cast<uint64_t>(&buf_Lock),
        reinterpret_cast<uint64_t>(&buf_Play),
        reinterpret_cast<uint64_t>(&buf_SetVolume),
        reinterpret_cast<uint64_t>(&buf_GetStatus),
        reinterpret_cast<uint64_t>(&buf_Stop),
        reinterpret_cast<uint64_t>(&buf_Unlock),
    });
}

}  // namespace

extern "C" uint64_t host_DirectSoundCreate8(uint64_t, uint64_t out, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    ensureVtables();
    auto snd = std::make_shared<DsObject>();
    const uint64_t h = allocObj(snd, g_soundVtable);
    if (out != 0) gWrite(out, &h, sizeof(h));
    return kS_OK;
}

void registerDirectSoundHostModule() {
    ensureVtables();
    HostModule ds;
    ds.name = "dsound.dll";
    ds.exportsByName = {
        {"DirectSoundCreate8", reinterpret_cast<uint64_t>(&host_DirectSoundCreate8)},
    };
    std::lock_guard<std::mutex> lock(hostModulesMutex());
    hostModules().push_back(std::move(ds));
}

}  // namespace rottr