#include "rottr/d3d11_dispatch.h"

#ifdef ROTTR_HAVE_COM_GEN

#include "com_thunks_gen.h"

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

}  // namespace

bool rottr_d3d11_is_iface(uint32_t ifaceId) {
    if (ifaceId >= kComIfaceCount) return false;
    const char* n = kComIfaceNames[ifaceId];
    return std::strncmp(n, "ID3D11Device", 12) == 0;
}

uint64_t rottr_d3d11_create_device(uint64_t out) {
    init();
    auto host = std::make_shared<D3d11Host>();
    host->device = std::make_shared<gfx::d3d11::Device>(
        std::make_shared<NullBackend>());
    host->context = std::make_shared<gfx::d3d11::ImmediateContext>(*host->device);
    const uint64_t self = allocHost(host, kIface_ID3D11Device, 42);
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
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

#endif  // ROTTR_HAVE_COM_GEN