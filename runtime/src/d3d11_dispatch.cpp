#include "rottr/d3d11_dispatch.h"

#ifdef ROTTR_HAVE_COM_GEN

#include "com_thunks_gen.h"
#include "rottr/com_proxy.h"

#include "graphics/d3d11_device.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_bridge.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(ROTTR_HAVE_DXVK)
extern "C" int32_t D3D11CreateDevice(
    void*, uint32_t, void*, uint32_t, const uint32_t*, uint32_t, uint32_t,
    void**, uint32_t*, void**);
extern "C" int32_t D3D11CreateDeviceAndSwapChain(
    void*, uint32_t, void*, uint32_t, const uint32_t*, uint32_t, uint32_t,
    const void*, void**, void**, uint32_t*, void**);
#endif

namespace rottr {
namespace {

constexpr uint32_t kS_OK = 0;
constexpr uint32_t kE_FAIL = 0x80004005;

extern "C" uint64_t d3d11_stub(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    return kE_FAIL;
}

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}
bool gRead(uint64_t address, void* dst, size_t size) {
    return rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(address), dst, size) == 0;
}

// A minimal backend until the Vulkan-backed one is attached (H5). Resource
// creation fails cleanly; the device object still dispatches.
class NullBackend : public gfx::d3d11::Backend {
public:
    bool createBuffer(const gfx::d3d11::BufferDesc&, const void*,
                      uint64_t&) override { return false; }
    bool createTexture2D(const gfx::d3d11::Texture2DDesc&,
                         const gfx::d3d11::SubresourceData*,
                         uint64_t&) override { return false; }
    void destroyResource(uint64_t) override {}
    bool uploadBuffer(uint64_t, uint32_t, const void*, uint32_t) override {
        return false;
    }
    bool copyResource(uint64_t, uint64_t) override { return false; }
    bool draw(uint32_t, uint32_t, uint32_t, uint32_t) override { return false; }
    bool drawIndexed(uint32_t, uint32_t, int32_t, uint32_t) override {
        return false;
    }
};

struct D3d11Host {
    std::shared_ptr<gfx::d3d11::Device> device;
    std::shared_ptr<gfx::d3d11::ImmediateContext> context;
    uint32_t refs = 1;
};

std::mutex g_mu;
std::map<uint64_t, std::shared_ptr<D3d11Host>> g_hosts;  // guest proxy -> host
bool g_init = false;
// (ifaceId, slot) -> method table index.
std::unordered_map<uint64_t, uint32_t> g_methodIndex;

uint64_t key(uint32_t ifaceId, uint32_t slot) {
    return (static_cast<uint64_t>(ifaceId) << 32) | slot;
}

void init() {
    if (g_init) return;
    g_init = true;
    for (size_t i = 0; i < kComMethodCount; ++i) {
        const ComMethodMeta& m = kComMethodTable[i];
        for (uint32_t id = 0; id < kComIfaceCount; ++id) {
            if (std::strcmp(m.iface, kComIfaceNames[id]) == 0) {
                g_methodIndex.emplace(key(id, m.slot), static_cast<uint32_t>(i));
                break;
            }
        }
    }
}

uint64_t buildVtable(uint32_t ifaceId, int maxSlot) {
    const uint64_t stub = reinterpret_cast<uint64_t>(&d3d11_stub);
    std::vector<uint64_t> entries(maxSlot + 1, stub);
    for (int s = 0; s <= maxSlot; ++s) {
        auto it = g_methodIndex.find(key(ifaceId, (uint32_t)s));
        if (it != g_methodIndex.end())
            entries[s] = reinterpret_cast<uint64_t>(kComThunkTable[it->second]);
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

uint64_t allocHost(const std::shared_ptr<D3d11Host>& host, uint32_t ifaceId,
                   int maxSlot) {
    const uint64_t vtbl = buildVtable(ifaceId, maxSlot);
    if (vtbl == 0) return 0;
    void* memory = rottr_VirtualAlloc(nullptr, 24,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(memory);
    uint64_t hostPtr = reinterpret_cast<uint64_t>(host.get());
    uint32_t refs = 1;
    gWrite(self, &vtbl, sizeof(vtbl));
    gWrite(self + 8, &hostPtr, sizeof(hostPtr));
    gWrite(self + 16, &refs, sizeof(refs));
    std::lock_guard<std::mutex> lk(g_mu);
    g_hosts[self] = host;
    return self;
}

const char* methodName(uint32_t ifaceId, uint32_t slot) {
    auto it = g_methodIndex.find(key(ifaceId, slot));
    if (it == g_methodIndex.end()) return nullptr;
    return kComMethodTable[it->second].name;
}

std::shared_ptr<D3d11Host> hostFor(uint64_t self) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_hosts.find(self);
    return it == g_hosts.end() ? nullptr : it->second;
}

#if defined(ROTTR_HAVE_DXVK)
constexpr uint32_t kNoIface = 0xffffffffu;

uint32_t ifaceIdForName(const char* name) {
    for (uint32_t i = 0; i < kComIfaceCount; ++i) {
        if (std::strcmp(name, kComIfaceNames[i]) == 0) return i;
    }
    return kNoIface;
}

bool readGuestStackArgument(size_t index, uint64_t& value) {
    rottr_cpu* cpu = activeGuestCpu();
    const uint64_t maxAddress = ~static_cast<uint64_t>(0);
    if (cpu == nullptr || index > (maxAddress - 0x28U) / sizeof(uint64_t))
        return false;
    const uint64_t offset = 0x28U + static_cast<uint64_t>(index) * sizeof(uint64_t);
    if (cpu->gpr[4] > maxAddress - offset) return false;
    return gRead(cpu->gpr[4] + offset, &value, sizeof(value));
}

void releaseHostObject(void* object) {
    if (object == nullptr) return;
    void** vtable = *reinterpret_cast<void***>(object);
    if (vtable == nullptr || vtable[2] == nullptr) return;
    using ReleaseProc = uint32_t (*)(void*);
    reinterpret_cast<ReleaseProc>(vtable[2])(object);
}

void releaseGuestProxy(uint32_t ifaceId, uint64_t proxy) {
    if (proxy == 0) return;
    rottr_com_dispatch(ifaceId, 2, proxy, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}

bool wrapHostObject(void* host, const char* ifaceName,
                    uint32_t& ifaceId, uint64_t& guestProxy) {
    if (host == nullptr) {
        ifaceId = kNoIface;
        guestProxy = 0;
        return true;
    }
    ifaceId = ifaceIdForName(ifaceName);
    if (ifaceId == kNoIface) return false;
    guestProxy = com_proxy_create(host, ifaceId);
    return guestProxy != 0;
}

void releaseWrappedObject(void* host, uint32_t ifaceId, uint64_t guestProxy) {
    if (guestProxy != 0) releaseGuestProxy(ifaceId, guestProxy);
    else releaseHostObject(host);
}
#endif  // ROTTR_HAVE_DXVK

}  // namespace

bool rottr_d3d11_is_iface(uint32_t ifaceId) {
    (void)ifaceId;
    // D3D11 interfaces use the generic COM proxy so every vtable slot reaches
    // the real DXVK object through the AAPCS64 bridge.
    return false;
}

uint64_t rottr_d3d11_create_device(uint64_t out) {
#if !defined(ROTTR_HAVE_DXVK)
    (void)out;
    return kE_FAIL;
#else
    rottr_cpu* cpu = activeGuestCpu();
    if (cpu == nullptr) return kE_FAIL;

    uint64_t featureLevels = 0, featureLevelCount = 0, sdkVersion = 0;
    uint64_t featureLevelOut = 0, contextOut = 0;
    if (!readGuestStackArgument(0, featureLevels) ||
        !readGuestStackArgument(1, featureLevelCount) ||
        !readGuestStackArgument(2, sdkVersion) ||
        !readGuestStackArgument(4, featureLevelOut) ||
        !readGuestStackArgument(5, contextOut))
        return kE_FAIL;

    const uint64_t adapterGuest = cpu->gpr[1];
    void* hostAdapter = adapterGuest != 0
        ? com_proxy_host_object(adapterGuest) : nullptr;
    if (adapterGuest != 0 && hostAdapter == nullptr) return 0x80070057u;

    void* hostDevice = nullptr;
    void* hostContext = nullptr;
    uint32_t hostFeatureLevel = 0;
    const int32_t hr = D3D11CreateDevice(
        hostAdapter, static_cast<uint32_t>(cpu->gpr[2]),
        reinterpret_cast<void*>(cpu->gpr[8]),
        static_cast<uint32_t>(cpu->gpr[9]),
        reinterpret_cast<const uint32_t*>(featureLevels),
        static_cast<uint32_t>(featureLevelCount),
        static_cast<uint32_t>(sdkVersion),
        out != 0 ? &hostDevice : nullptr,
        featureLevelOut != 0 ? &hostFeatureLevel : nullptr,
        contextOut != 0 ? &hostContext : nullptr);
    if (hr < 0) {
        releaseHostObject(hostDevice);
        releaseHostObject(hostContext);
        return static_cast<uint32_t>(hr);
    }

    uint32_t deviceIface = kNoIface, contextIface = kNoIface;
    uint64_t guestDevice = 0, guestContext = 0;
    const bool deviceWrapped = out == 0 ||
        wrapHostObject(hostDevice, "ID3D11Device", deviceIface, guestDevice);
    const bool contextWrapped = contextOut == 0 ||
        wrapHostObject(hostContext, "ID3D11DeviceContext", contextIface, guestContext);
    if ((out != 0 && hostDevice == nullptr) ||
        (contextOut != 0 && hostContext == nullptr) ||
        !deviceWrapped || !contextWrapped) {
        releaseWrappedObject(hostDevice, deviceIface, guestDevice);
        releaseWrappedObject(hostContext, contextIface, guestContext);
        return kE_FAIL;
    }

    if ((out != 0 && !gWrite(out, &guestDevice, sizeof(guestDevice))) ||
        (contextOut != 0 && !gWrite(contextOut, &guestContext, sizeof(guestContext))) ||
        (featureLevelOut != 0 &&
         !gWrite(featureLevelOut, &hostFeatureLevel, sizeof(hostFeatureLevel)))) {
        const uint64_t zero = 0;
        if (out != 0) gWrite(out, &zero, sizeof(zero));
        if (contextOut != 0) gWrite(contextOut, &zero, sizeof(zero));
        releaseWrappedObject(hostDevice, deviceIface, guestDevice);
        releaseWrappedObject(hostContext, contextIface, guestContext);
        return kE_FAIL;
    }
    return static_cast<uint32_t>(hr);
#endif
}

uint64_t rottr_d3d11_create_device_and_swap_chain() {
#if !defined(ROTTR_HAVE_DXVK)
    return kE_FAIL;
#else
    rottr_cpu* cpu = activeGuestCpu();
    if (cpu == nullptr) return kE_FAIL;

    uint64_t featureLevels = 0, featureLevelCount = 0, sdkVersion = 0;
    uint64_t swapChainDesc = 0, swapChainOut = 0, deviceOut = 0;
    uint64_t featureLevelOut = 0, contextOut = 0;
    if (!readGuestStackArgument(0, featureLevels) ||
        !readGuestStackArgument(1, featureLevelCount) ||
        !readGuestStackArgument(2, sdkVersion) ||
        !readGuestStackArgument(3, swapChainDesc) ||
        !readGuestStackArgument(4, swapChainOut) ||
        !readGuestStackArgument(5, deviceOut) ||
        !readGuestStackArgument(6, featureLevelOut) ||
        !readGuestStackArgument(7, contextOut))
        return kE_FAIL;

    const uint64_t adapterGuest = cpu->gpr[1];
    void* hostAdapter = adapterGuest != 0
        ? com_proxy_host_object(adapterGuest) : nullptr;
    if (adapterGuest != 0 && hostAdapter == nullptr) return 0x80070057u;

    void* hostSwapChain = nullptr;
    void* hostDevice = nullptr;
    void* hostContext = nullptr;
    uint32_t hostFeatureLevel = 0;
    const int32_t hr = D3D11CreateDeviceAndSwapChain(
        hostAdapter, static_cast<uint32_t>(cpu->gpr[2]),
        reinterpret_cast<void*>(cpu->gpr[8]),
        static_cast<uint32_t>(cpu->gpr[9]),
        reinterpret_cast<const uint32_t*>(featureLevels),
        static_cast<uint32_t>(featureLevelCount),
        static_cast<uint32_t>(sdkVersion),
        reinterpret_cast<const void*>(swapChainDesc),
        swapChainOut != 0 ? &hostSwapChain : nullptr,
        deviceOut != 0 ? &hostDevice : nullptr,
        featureLevelOut != 0 ? &hostFeatureLevel : nullptr,
        contextOut != 0 ? &hostContext : nullptr);
    if (hr < 0) {
        releaseHostObject(hostSwapChain);
        releaseHostObject(hostDevice);
        releaseHostObject(hostContext);
        return static_cast<uint32_t>(hr);
    }

    uint32_t swapIface = kNoIface, deviceIface = kNoIface, contextIface = kNoIface;
    uint64_t guestSwapChain = 0, guestDevice = 0, guestContext = 0;
    const bool swapWrapped = swapChainOut == 0 ||
        wrapHostObject(hostSwapChain, "IDXGISwapChain", swapIface, guestSwapChain);
    const bool deviceWrapped = deviceOut == 0 ||
        wrapHostObject(hostDevice, "ID3D11Device", deviceIface, guestDevice);
    const bool contextWrapped = contextOut == 0 ||
        wrapHostObject(hostContext, "ID3D11DeviceContext", contextIface, guestContext);
    if ((swapChainOut != 0 && hostSwapChain == nullptr) ||
        (deviceOut != 0 && hostDevice == nullptr) ||
        (contextOut != 0 && hostContext == nullptr) ||
        !swapWrapped || !deviceWrapped || !contextWrapped) {
        releaseWrappedObject(hostSwapChain, swapIface, guestSwapChain);
        releaseWrappedObject(hostDevice, deviceIface, guestDevice);
        releaseWrappedObject(hostContext, contextIface, guestContext);
        return kE_FAIL;
    }

    if ((swapChainOut != 0 && !gWrite(swapChainOut, &guestSwapChain, sizeof(guestSwapChain))) ||
        (deviceOut != 0 && !gWrite(deviceOut, &guestDevice, sizeof(guestDevice))) ||
        (contextOut != 0 && !gWrite(contextOut, &guestContext, sizeof(guestContext))) ||
        (featureLevelOut != 0 &&
         !gWrite(featureLevelOut, &hostFeatureLevel, sizeof(hostFeatureLevel)))) {
        const uint64_t zero = 0;
        if (swapChainOut != 0) gWrite(swapChainOut, &zero, sizeof(zero));
        if (deviceOut != 0) gWrite(deviceOut, &zero, sizeof(zero));
        if (contextOut != 0) gWrite(contextOut, &zero, sizeof(zero));
        releaseWrappedObject(hostSwapChain, swapIface, guestSwapChain);
        releaseWrappedObject(hostDevice, deviceIface, guestDevice);
        releaseWrappedObject(hostContext, contextIface, guestContext);
        return kE_FAIL;
    }
    return static_cast<uint32_t>(hr);
#endif
}

uint64_t rottr_d3d11_dispatch(uint32_t ifaceId, uint32_t slot, uint64_t thisPtr,
                              uint64_t r1, uint64_t r2, uint64_t r3, uint64_t r4,
                              uint64_t r5, uint64_t r6, uint64_t r7, uint64_t r8) {
    (void)r5; (void)r6; (void)r7; (void)r8; (void)r4;
    init();
    uint64_t hostPtr = 0;
    if (!gRead(thisPtr + 8, &hostPtr, sizeof(hostPtr)) || hostPtr == 0)
        return kE_FAIL;
    D3d11Host* host = reinterpret_cast<D3d11Host*>(hostPtr);
    const char* name = methodName(ifaceId, slot);
    if (name == nullptr) return kE_FAIL;

    if (std::strcmp(name, "AddRef") == 0) {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_hosts.find(thisPtr);
        if (it != g_hosts.end()) return ++it->second->refs;
        return 0;
    }
    if (std::strcmp(name, "Release") == 0) {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_hosts.find(thisPtr);
        if (it == g_hosts.end()) return 0;
        if (--it->second->refs <= 0) g_hosts.erase(it);
        return 0;
    }
    if (std::strcmp(name, "QueryInterface") == 0) {
        if (r2 != 0) gWrite(r2, &thisPtr, sizeof(thisPtr));
        return kS_OK;
    }
    if (std::strcmp(name, "CheckFormatSupport") == 0) {
        if (r2 != 0) {
            uint32_t all = 0xffffffffu;
            gWrite(r2, &all, sizeof(all));
        }
        return kS_OK;
    }
    if (std::strcmp(name, "CheckMultisampleQualityLevels") == 0) {
        if (r3 != 0) {
            uint32_t one = 1;
            gWrite(r3, &one, sizeof(one));
        }
        return kS_OK;
    }
    if (std::strcmp(name, "CheckFeatureSupport") == 0) {
        if (r2 != 0) {
            uint32_t supported = 1;
            gWrite(r2, &supported, sizeof(supported));
        }
        return kS_OK;
    }
    if (std::strcmp(name, "GetFeatureLevel") == 0) {
        if (r1 != 0) {
            uint32_t level = 0xb100;  // D3D_FEATURE_LEVEL_11_1
            gWrite(r1, &level, sizeof(level));
        }
        return kS_OK;
    }
    if (std::strcmp(name, "CreateBuffer") == 0) {
        gfx::d3d11::BufferDesc desc;
        if (r1 != 0) gRead(r1, &desc, sizeof(desc));
        gfx::d3d11::ResourcePtr res;
        if (!host->device->createBuffer(desc, nullptr, res)) return kE_FAIL;
        if (r3 != 0) {
            uint64_t h = res->id;
            gWrite(r3, &h, sizeof(h));
        }
        return kS_OK;
    }
    if (std::strcmp(name, "CreateTexture2D") == 0) {
        gfx::d3d11::Texture2DDesc desc;
        if (r1 != 0) gRead(r1, &desc, sizeof(desc));
        gfx::d3d11::ResourcePtr res;
        if (!host->device->createTexture2D(desc, nullptr, res)) return kE_FAIL;
        if (r3 != 0) {
            uint64_t h = res->id;
            gWrite(r3, &h, sizeof(h));
        }
        return kS_OK;
    }
    if (std::strcmp(name, "GetImmediateContext") == 0) {
        std::shared_ptr<D3d11Host> sp = hostFor(thisPtr);
        if (!sp) return kE_FAIL;
        uint64_t ctx = allocHost(sp, kIface_ID3D11DeviceContext, 34);
        if (r1 != 0) gWrite(r1, &ctx, sizeof(ctx));
        return kS_OK;
    }
    if (std::strcmp(name, "Draw") == 0) {
        return host->context->draw((uint32_t)r1, (uint32_t)r2) ? kS_OK : kE_FAIL;
    }
    if (std::strcmp(name, "DrawIndexed") == 0) {
        return host->context->drawIndexed((uint32_t)r1, (uint32_t)r2,
                                          (int32_t)r3)
                       ? kS_OK
                       : kE_FAIL;
    }
    // Every other method is a documented failure (no UNIMPL stub).
    return kE_FAIL;
}

}  // namespace rottr

#else
namespace rottr {
bool rottr_d3d11_is_iface(uint32_t) { return false; }
uint64_t rottr_d3d11_create_device(uint64_t) { return 0x80004001u; }
uint64_t rottr_d3d11_create_device_and_swap_chain() { return 0x80004001u; }
}  // namespace rottr
#endif  // ROTTR_HAVE_COM_GEN