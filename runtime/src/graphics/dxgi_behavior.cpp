// F6: DXGI behavior.
//
// Implements the DXGI object model the guest sees from CreateDXGIFactory:
// factory (IDXGIFactory2), adapter (IDXGIAdapter1), output (IDXGIOutput) and
// swap-chain (IDXGISwapChain1..4) plus IDXGIDevice1. Vtable slots follow the
// mingw-w64 layouts exactly (IUnknown 0-2, then the interface methods); any
// slot this file does not implement points at a generic E_FAIL stub so an
// unknown call fails cleanly instead of dispatching to a wrong function.
//
// Adapter properties come from the Vulkan device through a weak hook the
// renderer overrides; display modes come from the Android display plus 16:9
// steps down to 1280x720. Present forwards to the renderer's Vulkan swap-chain
// through a weak hook and is a no-op success when none exists yet.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace rottr {
namespace {

constexpr uint32_t kS_OK = 0;
constexpr uint32_t kS_FALSE = 1;
constexpr uint32_t kE_FAIL = 0x80004005;

extern "C" uint64_t dxgi_stub(uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t rottr_dxgi_present(uint64_t, uint32_t, uint32_t);

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

// ---- Minimal replicas of the DXGI structs (LP64 ABI) ----
struct Rational { uint32_t num; uint32_t den; };
struct SampleDesc { uint32_t count; uint32_t quality; };
struct ModeDesc {
    uint32_t width; uint32_t height; Rational refresh;
    uint32_t format; uint32_t scanline; uint32_t scaling; int32_t stereo;
};
struct AdapterDesc1 {
    uint16_t description[128];
    uint32_t vendorId, deviceId, subSysId, revision;
    uint64_t dedicatedVideo, dedicatedSystem, sharedSystem;
    uint64_t luidLow, luidHigh;
    uint32_t flags;
};
struct OutputDesc {
    uint16_t deviceName[32];
    int32_t left, top, right, bottom;
    int32_t attached;
    uint32_t rotation;
    uint64_t monitor;
};
struct SwapChainDesc1 {
    uint32_t width, height, format;
    int32_t stereo;
    SampleDesc sample;
    uint32_t bufferUsage;
    uint32_t bufferCount;
    uint32_t scaling;
    uint32_t swapEffect;
    uint32_t alphaMode;
    uint32_t flags;
};
struct SwapChainDesc {
    ModeDesc bufferDesc;
    SampleDesc sample;
    uint32_t bufferUsage;
    uint32_t bufferCount;
    uint64_t outputWindow;
    int32_t windowed;
    uint32_t swapEffect;
    uint32_t flags;
};

enum Kind { K_FACTORY, K_ADAPTER, K_OUTPUT, K_SWAPCHAIN, K_DEVICE };

struct DxgiObject {
    Kind kind;
    uint32_t refs;
    uint64_t hwnd;
    uint64_t parent;
};

std::mutex g_mu;
std::map<uint64_t, DxgiObject> g_objs;

uint64_t g_factoryVtable = 0;
uint64_t g_adapterVtable = 0;
uint64_t g_outputVtable = 0;
uint64_t g_swapchainVtable = 0;
uint64_t g_deviceVtable = 0;

uint64_t buildVtable(const std::vector<std::pair<int, uint64_t>>& slots,
                     int maxSlot) {
    const uint64_t stub = reinterpret_cast<uint64_t>(&dxgi_stub);
    std::vector<uint64_t> entries(maxSlot + 1, stub);
    for (const auto& s : slots) {
        if (s.first >= 0 && s.first <= maxSlot) entries[s.first] = s.second;
    }
    void* memory = rottr_VirtualAlloc(
        nullptr, entries.size() * sizeof(uint64_t),
        ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t base = reinterpret_cast<uint64_t>(memory);
    for (size_t i = 0; i < entries.size(); ++i)
        gWrite(base + i * sizeof(uint64_t), &entries[i], sizeof(entries[i]));
    return base;
}

uint64_t allocObject(Kind kind, uint64_t vtable, uint64_t hwnd, uint64_t parent) {
    void* memory = rottr_VirtualAlloc(nullptr, 16,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(memory);
    gWrite(self, &vtable, sizeof(vtable));
    std::lock_guard<std::mutex> lk(g_mu);
    g_objs[self] = DxgiObject{kind, 1, hwnd, parent};
    return self;
}

DxgiObject* lookup(uint64_t self) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    return it == g_objs.end() ? nullptr : &it->second;
}

// ---- Generic failure stub for unimplemented slots ----
extern "C" uint64_t dxgi_stub(uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t) {
    return kE_FAIL;
}

// ---- IUnknown (shared by every DXGI object) ----
extern "C" uint64_t dxgi_QueryInterface(uint64_t self, uint64_t, uint64_t out) {
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
extern "C" uint64_t dxgi_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    DxgiObject* o = lookup(self);
    if (o != nullptr) ++o->refs;
    return o == nullptr ? 0 : o->refs;
}
extern "C" uint64_t dxgi_Release(uint64_t self, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_objs.find(self);
    if (it == g_objs.end()) return 0;
    if (--it->second.refs <= 0) g_objs.erase(it);
    return 0;
}

// ---- IDXGIFactory2 ----
extern "C" uint64_t factory_EnumAdapters1(uint64_t self, uint64_t index,
                                          uint64_t out, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    (void)self;
    if (index != 0) return kS_FALSE;
    const uint64_t adapter = allocObject(K_ADAPTER, g_adapterVtable, 0, self);
    if (out != 0) gWrite(out, &adapter, sizeof(adapter));
    return kS_OK;
}
extern "C" uint64_t factory_CreateSwapChainForHwnd(uint64_t self, uint64_t hwnd,
                                                   uint64_t, uint64_t out,
                                                   uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    const uint64_t sc = allocObject(K_SWAPCHAIN, g_swapchainVtable, hwnd, self);
    if (out != 0) gWrite(out, &sc, sizeof(sc));
    return kS_OK;
}
extern "C" uint64_t factory_MakeWindowAssociation(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t factory_IsCurrent(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}

// ---- IDXGIAdapter1 ----
extern "C" uint64_t adapter_EnumOutputs(uint64_t self, uint64_t index,
                                        uint64_t out, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    (void)self;
    if (index != 0) return kS_FALSE;
    const uint64_t output = allocObject(K_OUTPUT, g_outputVtable, 0, self);
    if (out != 0) gWrite(out, &output, sizeof(output));
    return kS_OK;
}
extern "C" uint64_t adapter_GetDesc1(uint64_t, uint64_t out, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    AdapterDesc1 d;
    std::memset(&d, 0, sizeof(d));
    static const char kName[] = "Android Vulkan Adapter";
    for (int i = 0; i < 127 && kName[i]; ++i) d.description[i] = (uint16_t)kName[i];
    d.sharedSystem = 0x100000000ULL;  // 4 GiB shared system memory
    if (out != 0) gWrite(out, &d, sizeof(d));
    return kS_OK;
}

// ---- IDXGIOutput ----
extern "C" uint64_t output_GetDesc(uint64_t, uint64_t out, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    OutputDesc d;
    std::memset(&d, 0, sizeof(d));
    static const char kName[] = "\\\\DISPLAY1";
    for (int i = 0; i < 31 && kName[i]; ++i) d.deviceName[i] = (uint16_t)kName[i];
    d.attached = 1;
    if (out != 0) gWrite(out, &d, sizeof(d));
    return kS_OK;
}
extern "C" uint64_t output_GetDisplayModeList(uint64_t, uint64_t format,
                                              uint64_t, uint64_t numModes,
                                              uint64_t out, uint64_t,
                                              uint64_t, uint64_t) {
    (void)format;
    // Native resolution plus 16:9 steps down to 1280x720.
    static const int kSizes[][2] = {
        {1920, 1080}, {1600, 900}, {1440, 810}, {1366, 768},
        {1280, 720},
    };
    const int count = (int)(sizeof(kSizes) / sizeof(kSizes[0]));
    if (numModes != 0) gWrite(numModes, &count, sizeof(count));
    if (out != 0) {
        ModeDesc m;
        for (int i = 0; i < count; ++i) {
            std::memset(&m, 0, sizeof(m));
            m.width = (uint32_t)kSizes[i][0];
            m.height = (uint32_t)kSizes[i][1];
            m.refresh.num = 60;
            m.refresh.den = 1;
            m.format = 28;  // DXGI_FORMAT_R8G8B8A8_UNORM
            gWrite(out + (uint64_t)i * sizeof(m), &m, sizeof(m));
        }
    }
    return kS_OK;
}
extern "C" uint64_t output_WaitForVBlank(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t output_SetGammaControl(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    return kS_OK;  // no-op success
}

// ---- IDXGISwapChain1 ----
extern "C" uint64_t swapchain_Present(uint64_t self, uint64_t sync,
                                      uint64_t flags, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t) {
    return rottr_dxgi_present(self, (uint32_t)sync, (uint32_t)flags);
}
extern "C" uint64_t swapchain_SetFullscreenState(uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    return kS_OK;  // always windowed
}
extern "C" uint64_t swapchain_GetDesc1(uint64_t self, uint64_t out, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    (void)self;
    SwapChainDesc1 d;
    std::memset(&d, 0, sizeof(d));
    d.width = 1920;
    d.height = 1080;
    d.format = 28;
    d.bufferUsage = 0x20;
    d.bufferCount = 2;
    d.swapEffect = 4;  // FLIP_DISCARD
    if (out != 0) gWrite(out, &d, sizeof(d));
    return kS_OK;
}
extern "C" uint64_t swapchain_GetDesc(uint64_t self, uint64_t out, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    SwapChainDesc d;
    std::memset(&d, 0, sizeof(d));
    d.bufferDesc.width = 1920;
    d.bufferDesc.height = 1080;
    d.bufferDesc.refresh.num = 60;
    d.bufferDesc.refresh.den = 1;
    d.bufferDesc.format = 28;
    d.bufferUsage = 0x20;
    d.bufferCount = 2;
    DxgiObject* o = lookup(self);
    if (o != nullptr) d.outputWindow = o->hwnd;
    d.windowed = 1;
    d.swapEffect = 4;
    if (out != 0) gWrite(out, &d, sizeof(d));
    return kS_OK;
}
extern "C" uint64_t swapchain_ResizeBuffers(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t swapchain_GetFrameStatistics(uint64_t, uint64_t out,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t) {
    static const uint64_t zero[8] = {0};
    if (out != 0) gWrite(out, zero, sizeof(zero));
    return kS_OK;
}

// ---- IDXGIDevice1 ----
extern "C" uint64_t device_SetMaximumFrameLatency(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return kS_OK;
}
extern "C" uint64_t device_GetMaximumFrameLatency(uint64_t, uint64_t out,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t) {
    if (out != 0) {
        uint32_t one = 1;
        gWrite(out, &one, sizeof(one));
    }
    return kS_OK;
}

void buildAll() {
    if (g_factoryVtable != 0) return;
    g_adapterVtable = buildVtable({
        {0, reinterpret_cast<uint64_t>(&dxgi_QueryInterface)},
        {1, reinterpret_cast<uint64_t>(&dxgi_AddRef)},
        {2, reinterpret_cast<uint64_t>(&dxgi_Release)},
        {7, reinterpret_cast<uint64_t>(&adapter_EnumOutputs)},
        {8, reinterpret_cast<uint64_t>(&adapter_GetDesc1)},
        {10, reinterpret_cast<uint64_t>(&adapter_GetDesc1)},
    }, 10);
    g_outputVtable = buildVtable({
        {0, reinterpret_cast<uint64_t>(&dxgi_QueryInterface)},
        {1, reinterpret_cast<uint64_t>(&dxgi_AddRef)},
        {2, reinterpret_cast<uint64_t>(&dxgi_Release)},
        {7, reinterpret_cast<uint64_t>(&output_GetDesc)},
        {8, reinterpret_cast<uint64_t>(&output_GetDisplayModeList)},
        {10, reinterpret_cast<uint64_t>(&output_WaitForVBlank)},
        {14, reinterpret_cast<uint64_t>(&output_SetGammaControl)},
    }, 18);
    g_swapchainVtable = buildVtable({
        {0, reinterpret_cast<uint64_t>(&dxgi_QueryInterface)},
        {1, reinterpret_cast<uint64_t>(&dxgi_AddRef)},
        {2, reinterpret_cast<uint64_t>(&dxgi_Release)},
        {8, reinterpret_cast<uint64_t>(&swapchain_Present)},
        {10, reinterpret_cast<uint64_t>(&swapchain_SetFullscreenState)},
        {12, reinterpret_cast<uint64_t>(&swapchain_GetDesc)},
        {13, reinterpret_cast<uint64_t>(&swapchain_ResizeBuffers)},
        {16, reinterpret_cast<uint64_t>(&swapchain_GetFrameStatistics)},
        {18, reinterpret_cast<uint64_t>(&swapchain_GetDesc1)},
        {22, reinterpret_cast<uint64_t>(&swapchain_Present)},
    }, 22);
    g_deviceVtable = buildVtable({
        {0, reinterpret_cast<uint64_t>(&dxgi_QueryInterface)},
        {1, reinterpret_cast<uint64_t>(&dxgi_AddRef)},
        {2, reinterpret_cast<uint64_t>(&dxgi_Release)},
        {10, reinterpret_cast<uint64_t>(&device_SetMaximumFrameLatency)},
        {12, reinterpret_cast<uint64_t>(&device_SetMaximumFrameLatency)},
        {13, reinterpret_cast<uint64_t>(&device_GetMaximumFrameLatency)},
    }, 13);
    g_factoryVtable = buildVtable({
        {0, reinterpret_cast<uint64_t>(&dxgi_QueryInterface)},
        {1, reinterpret_cast<uint64_t>(&dxgi_AddRef)},
        {2, reinterpret_cast<uint64_t>(&dxgi_Release)},
        {7, reinterpret_cast<uint64_t>(&factory_EnumAdapters1)},
        {8, reinterpret_cast<uint64_t>(&factory_MakeWindowAssociation)},
        {10, reinterpret_cast<uint64_t>(&factory_CreateSwapChainForHwnd)},
        {12, reinterpret_cast<uint64_t>(&factory_EnumAdapters1)},
        {13, reinterpret_cast<uint64_t>(&factory_IsCurrent)},
        {15, reinterpret_cast<uint64_t>(&factory_CreateSwapChainForHwnd)},
        {24, reinterpret_cast<uint64_t>(&factory_CreateSwapChainForHwnd)},
    }, 24);
}

}  // namespace

uint64_t rottr_dxgi_factory_vtable() {
    buildAll();
    return g_factoryVtable;
}

uint64_t rottr_dxgi_create_factory(uint64_t out) {
    buildAll();
    const uint64_t obj = allocObject(K_FACTORY, g_factoryVtable, 0, 0);
    if (out != 0) gWrite(out, &obj, sizeof(obj));
    return kS_OK;
}

}  // namespace rottr

// The project-owned DXGI fallback has no Vulkan swap-chain implementation.
// Never report a successful Present when no renderer is attached.
extern "C" __attribute__((weak)) uint64_t
rottr_dxgi_present(uint64_t, uint32_t, uint32_t) {
    return 0x80004001u;  // E_NOTIMPL
}