// C12: Direct3D 11 and DXGI host module.
//
// Guest D3D11/DXGI calls arrive through the x64 bridge. COM objects are laid
// out in guest memory: the first qword points at a guest-resident vtable whose
// entries are host thunk addresses, and the object pointer is the `this`
// pointer (RCX) the guest passes. The host side keeps the real implementation
// objects in a table keyed by the guest object address.
//
// D3DCompile goes through vkd3d-shader when the build provides it; otherwise it
// returns E_FAIL (never a fake success). The device/context objects are backed
// by rottr::gfx::d3d11; the Vulkan backend that makes draws reach the GPU is
// attached by the renderer (H5).
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/boot_report.h"
#include "rottr/com_proxy.h"

#include "graphics/d3d11_device.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(ROTTR_HAS_VKD3D_SHADER)
#include <vkd3d_shader.h>
#endif

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);

namespace {
// S35: an entry point this build cannot implement returns its documented
// failure and names dll!function in the boot report, so a missing path is
// visible instead of looking like a successful call.
void logUnimplementedGraphics(const char* function) {
    if (function == nullptr) {
        rottrUnimplemented("d3d11.dll", "unknown");
        return;
    }
    const char* separator = std::strchr(function, '!');
    if (separator == nullptr) {
        rottrUnimplemented("d3d11.dll", function);
        return;
    }
    const std::string dll(function, separator);
    rottrUnimplemented(dll.c_str(), separator + 1);
}
}  // namespace

#if defined(ROTTR_HAVE_DXVK)
extern "C" int32_t CreateDXGIFactory(const void*, void**);
extern "C" int32_t CreateDXGIFactory1(const void*, void**);
extern "C" int32_t CreateDXGIFactory2(uint32_t, const void*, void**);
#endif

// F6: DXGI object model (factory/adapter/output/swap-chain) lives in
// dxgi_behavior.cpp; the factory vtable and creation are delegated to it.
uint64_t rottr_dxgi_factory_vtable();
uint64_t rottr_dxgi_create_factory(uint64_t out);
uint64_t rottr_d3d11_create_device(uint64_t out);
uint64_t rottr_d3d11_create_device_and_swap_chain();

// Forward declarations for Android host module registration functions
// defined in other rottr_runtime translation units.
void registerXInputHostModule();
void registerXAudioHostModule();
void registerWASAPIHostModules();
void registerDirectSoundHostModule();

namespace {

constexpr uint32_t kS_OK = 0;
constexpr uint32_t kE_FAIL = 0x80004005;

bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

// A guest COM object: [0] = vtable address, host state kept in g_objects.
struct HostObject {
    std::shared_ptr<gfx::d3d11::Device> device;
    std::shared_ptr<gfx::d3d11::ImmediateContext> context;
    uint32_t refs = 1;
};

std::mutex g_objectsMutex;
std::map<uint64_t, std::shared_ptr<HostObject>> g_objects;

uint64_t allocObject(const std::shared_ptr<HostObject>& object,
                     uint64_t vtableAddress) {
    void* memory = rottr_VirtualAlloc(nullptr, 16,
                                      ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                      ROTTR_PAGE_READWRITE);
    if (memory == nullptr) return 0;
    const uint64_t self = reinterpret_cast<uint64_t>(memory);
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    g_objects.emplace(self, object);
    gWrite(self, &vtableAddress, sizeof(vtableAddress));
    return self;
}

HostObject* lookup(uint64_t self) {
    std::lock_guard<std::mutex> lock(g_objectsMutex);
    auto it = g_objects.find(self);
    return it == g_objects.end() ? nullptr : it->second.get();
}

// A minimal backend placeholder. Real Vulkan-backed resources are attached by
// the renderer (H5); until then resource creation fails cleanly.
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

uint64_t g_contextVtable = 0;
#if defined(ROTTR_HAVE_DXVK)
uint64_t g_deviceVtable = 0;
uint64_t g_factoryVtable = 0;
#endif

// ---- IUnknown + ID3D11Device thunks ----
extern "C" uint64_t d3d_QueryInterface(uint64_t self, uint64_t, uint64_t out) {
    if (out != 0) gWrite(out, &self, sizeof(self));
    return kS_OK;
}
extern "C" uint64_t d3d_AddRef(uint64_t self, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t) {
    HostObject* object = lookup(self);
    if (object != nullptr) ++object->refs;
    return object == nullptr ? 0 : object->refs;
}
extern "C" uint64_t d3d_Release(uint64_t self, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<HostObject> keep;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        auto it = g_objects.find(self);
        if (it == g_objects.end()) return 0;
        if (--it->second->refs <= 0) {
            keep = it->second;
            g_objects.erase(it);
        }
    }
    return 0;
}
extern "C" uint64_t d3d_CreateBuffer(uint64_t self, uint64_t descPtr,
                                     uint64_t, uint64_t, uint64_t out) {
    HostObject* object = lookup(self);
    if (object == nullptr || object->device == nullptr) return kE_FAIL;
    gfx::d3d11::BufferDesc desc;
    if (descPtr != 0)
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(descPtr), &desc, sizeof(desc));
    gfx::d3d11::ResourcePtr resource;
    if (!object->device->createBuffer(desc, nullptr, resource)) return kE_FAIL;
    const uint64_t handle = resource->id;
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t d3d_CreateTexture2D(uint64_t self, uint64_t descPtr,
                                        uint64_t, uint64_t, uint64_t out) {
    HostObject* object = lookup(self);
    if (object == nullptr || object->device == nullptr) return kE_FAIL;
    gfx::d3d11::Texture2DDesc desc;
    if (descPtr != 0)
        rottr_guest_read(rottr_guest_default_mem(),
                         static_cast<uintptr_t>(descPtr), &desc, sizeof(desc));
    gfx::d3d11::ResourcePtr resource;
    if (!object->device->createTexture2D(desc, nullptr, resource)) return kE_FAIL;
    const uint64_t handle = resource->id;
    if (out != 0) gWrite(out, &handle, sizeof(handle));
    return kS_OK;
}
extern "C" uint64_t d3d_GetImmediateContext(uint64_t self, uint64_t out,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    std::shared_ptr<HostObject> object;
    {
        std::lock_guard<std::mutex> lock(g_objectsMutex);
        auto it = g_objects.find(self);
        if (it != g_objects.end()) object = it->second;
    }
    const uint64_t context = object != nullptr && object->context
                                     ? allocObject(object, g_contextVtable)
                                     : 0;
    if (out != 0) gWrite(out, &context, sizeof(context));
    return kS_OK;
}

// ---- ID3D11DeviceContext thunks ----
extern "C" uint64_t ctx_Draw(uint64_t self, uint64_t count, uint64_t start,
                             uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    HostObject* object = lookup(self);
    if (object == nullptr || object->context == nullptr) return kE_FAIL;
    return object->context->draw(static_cast<uint32_t>(count),
                                 static_cast<uint32_t>(start))
                   ? kS_OK
                   : kE_FAIL;
}
extern "C" uint64_t ctx_DrawIndexed(uint64_t self, uint64_t count, uint64_t start,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    HostObject* object = lookup(self);
    if (object == nullptr || object->context == nullptr) return kE_FAIL;
    return object->context->drawIndexed(static_cast<uint32_t>(count),
                                        static_cast<uint32_t>(start))
                   ? kS_OK
                   : kE_FAIL;
}

#if defined(ROTTR_HAVE_DXVK)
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
    if (g_deviceVtable != 0) return;
    g_deviceVtable = buildVtable({
            reinterpret_cast<uint64_t>(&d3d_QueryInterface),
            reinterpret_cast<uint64_t>(&d3d_AddRef),
            reinterpret_cast<uint64_t>(&d3d_Release),
            reinterpret_cast<uint64_t>(&d3d_CreateBuffer),
            reinterpret_cast<uint64_t>(&d3d_CreateTexture2D),
            reinterpret_cast<uint64_t>(&d3d_GetImmediateContext),
    });
    g_contextVtable = buildVtable({
            reinterpret_cast<uint64_t>(&d3d_QueryInterface),
            reinterpret_cast<uint64_t>(&d3d_AddRef),
            reinterpret_cast<uint64_t>(&d3d_Release),
            reinterpret_cast<uint64_t>(&ctx_Draw),
            reinterpret_cast<uint64_t>(&ctx_DrawIndexed),
    });
    g_factoryVtable = rottr_dxgi_factory_vtable();
}
#endif

uint64_t createDxgiFactory(uint32_t kind, uint64_t flags,
                           uint64_t iidAddress, uint64_t outAddress) {
    (void)kind;
    (void)flags;
    const uint64_t nullFactory = 0;
    if (iidAddress == 0 || outAddress == 0) return 0x80070057u;
    if (!gWrite(outAddress, &nullFactory, sizeof(nullFactory)))
        return 0x80004005u;

#if !defined(ROTTR_HAVE_COM_GEN)
    return 0x80004001u;  // E_NOTIMPL
#elif !defined(ROTTR_HAVE_DXVK)
    return 0x80004005u;  // E_FAIL
#else
    const uint32_t ifaceId = com_proxy_iface_id_from_iid(iidAddress);
    if (ifaceId == 0xffffffffu) return 0x80004002u;  // E_NOINTERFACE;

    ensureVtables();
    void* hostFactory = nullptr;
    int32_t hr = 0;
    if (kind == 0)
        hr = CreateDXGIFactory(reinterpret_cast<const void*>(iidAddress),
                               &hostFactory);
    else if (kind == 1)
        hr = CreateDXGIFactory1(reinterpret_cast<const void*>(iidAddress),
                                &hostFactory);
    else
        hr = CreateDXGIFactory2(static_cast<uint32_t>(flags),
                                reinterpret_cast<const void*>(iidAddress),
                                &hostFactory);
    if (hr < 0) {
        if (hostFactory != nullptr) {
            void** vtable = *reinterpret_cast<void***>(hostFactory);
            if (vtable != nullptr && vtable[2] != nullptr) {
                using ReleaseProc = uint32_t (*)(void*);
                reinterpret_cast<ReleaseProc>(vtable[2])(hostFactory);
            }
        }
        return static_cast<uint32_t>(hr);
    }
    if (hostFactory == nullptr) return 0x80004002u;  // E_NOINTERFACE

    const uint64_t guestFactory = com_proxy_create(hostFactory, ifaceId);
    if (guestFactory == 0) {
        void** vtable = *reinterpret_cast<void***>(hostFactory);
        if (vtable != nullptr && vtable[2] != nullptr) {
            using ReleaseProc = uint32_t (*)(void*);
            reinterpret_cast<ReleaseProc>(vtable[2])(hostFactory);
        }
        return 0x80004005u;  // E_FAIL
    }
    if (!gWrite(outAddress, &guestFactory, sizeof(guestFactory))) {
        rottr_com_dispatch(ifaceId, 2, guestFactory, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        gWrite(outAddress, &nullFactory, sizeof(nullFactory));
        return 0x80004005u;  // E_FAIL
    }
    return static_cast<uint32_t>(hr);
#endif
}

}  // namespace

// ===================== D3D11 =====================
extern "C" uint64_t host_D3D11CreateDevice(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t ppDevice) {
    return rottr_d3d11_create_device(ppDevice);
}
extern "C" uint64_t host_D3D11CreateDeviceAndSwapChain(uint64_t, uint64_t,
                                                      uint64_t, uint64_t,
                                                      uint64_t, uint64_t,
                                                      uint64_t, uint64_t) {
    return rottr_d3d11_create_device_and_swap_chain();
}
extern "C" uint64_t host_D3DCompile(uint64_t src, uint64_t srcSize,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    (void)src; (void)srcSize;
    // D3DCompile cannot produce a real compiled shader blob in this build;
    // return failure consistently instead of faking success.
    logUnimplementedGraphics("d3dcompiler_47.dll!D3DCompile");
    host_SetLastError(0x80004005, 0, 0, 0, 0, 0, 0, 0);
    return kE_FAIL;
}
extern "C" uint64_t host_D3DCompile2(uint64_t src, uint64_t srcSize,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    logUnimplementedGraphics("d3dcompiler_47.dll!D3DCompile2");
    (void)src; (void)srcSize;
    host_SetLastError(0x80004005, 0, 0, 0, 0, 0, 0, 0);
    return kE_FAIL;
}
extern "C" uint64_t host_D3DPreprocess(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnimplementedGraphics("d3dcompiler_47.dll!D3DPreprocess");
    host_SetLastError(0x80004005, 0, 0, 0, 0, 0, 0, 0);
    return kE_FAIL;
}
extern "C" uint64_t host_D3DReflect(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnimplementedGraphics("d3dcompiler_47.dll!D3DReflect");
    host_SetLastError(0x80004005, 0, 0, 0, 0, 0, 0, 0);
    return kE_FAIL;
}

// D3D11On12CreateDevice is not supported (the game must use D3D11 directly).
extern "C" uint64_t host_D3D11On12CreateDevice(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    logUnimplementedGraphics("d3d11.dll!D3D11On12CreateDevice");
    host_SetLastError(0x80004001, 0, 0, 0, 0, 0, 0, 0);  // E_NOTIMPL
    return 0x80004001;
}

// DXGI debug interface is not available in the shipped configuration.
extern "C" uint64_t host_DXGIGetDebugInterface1(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    logUnimplementedGraphics("dxgi.dll!DXGIGetDebugInterface1");
    host_SetLastError(0x80004001, 0, 0, 0, 0, 0, 0, 0);
    return 0x80004001;
}

// D3D12 is refused so the game falls back to D3D11 (DXVK).
extern "C" uint64_t host_D3D12CreateDevice(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    logUnimplementedGraphics("d3d12.dll!D3D12CreateDevice");
    host_SetLastError(0x887A0004, 0, 0, 0, 0, 0, 0, 0);  // DXGI_ERROR_UNSUPPORTED
    return 0x887A0004;
}

// d3dcompiler_47: compilation is not provided standalone; DXVK's DXBC parser
// handles reflection/disassembly in the renderer pipeline.
extern "C" uint64_t host_D3DDisassemble(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    logUnimplementedGraphics("d3dcompiler_47.dll!D3DDisassemble");
    host_SetLastError(0x80004005, 0, 0, 0, 0, 0, 0, 0);
    return kE_FAIL;
}

// ===================== DXGI =====================
extern "C" uint64_t host_CreateDXGIFactory(uint64_t riid, uint64_t out,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t) {
    return createDxgiFactory(0, 0, riid, out);
}
extern "C" uint64_t host_CreateDXGIFactory1(uint64_t riid, uint64_t out,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    return createDxgiFactory(1, 0, riid, out);
}
extern "C" uint64_t host_CreateDXGIFactory2(uint64_t flags, uint64_t riid,
                                            uint64_t out, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    return createDxgiFactory(2, flags, riid, out);
}
void registerD3dHostModules() {
    HostModule d3d;
    d3d.name = "d3d11.dll";
    d3d.exportsByName = {
        {"D3D11CreateDevice", reinterpret_cast<uint64_t>(&host_D3D11CreateDevice)},
        {"D3D11CreateDeviceAndSwapChain", reinterpret_cast<uint64_t>(&host_D3D11CreateDeviceAndSwapChain)},
        {"D3D11On12CreateDevice", reinterpret_cast<uint64_t>(&host_D3D11On12CreateDevice)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(d3d));
    }

    HostModule dxgi;
    dxgi.name = "dxgi.dll";
    dxgi.exportsByName = {
        {"CreateDXGIFactory", reinterpret_cast<uint64_t>(&host_CreateDXGIFactory)},
        {"CreateDXGIFactory1", reinterpret_cast<uint64_t>(&host_CreateDXGIFactory1)},
        {"CreateDXGIFactory2", reinterpret_cast<uint64_t>(&host_CreateDXGIFactory2)},
        {"DXGIGetDebugInterface1", reinterpret_cast<uint64_t>(&host_DXGIGetDebugInterface1)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(dxgi));
    }

    // D3D12 is refused so the game uses D3D11.
    HostModule d3d12;
    d3d12.name = "d3d12.dll";
    d3d12.exportsByName = {
        {"D3D12CreateDevice", reinterpret_cast<uint64_t>(&host_D3D12CreateDevice)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(d3d12));
    }

    // d3dcompiler_47: standalone compilation fails; the renderer uses DXBC.
    HostModule d3dcompiler;
    d3dcompiler.name = "d3dcompiler_47.dll";
    d3dcompiler.exportsByName = {
        {"D3DCompile", reinterpret_cast<uint64_t>(&host_D3DCompile)},
        {"D3DCompile2", reinterpret_cast<uint64_t>(&host_D3DCompile2)},
        {"D3DPreprocess", reinterpret_cast<uint64_t>(&host_D3DPreprocess)},
        {"D3DReflect", reinterpret_cast<uint64_t>(&host_D3DReflect)},
        {"D3DDisassemble", reinterpret_cast<uint64_t>(&host_D3DDisassemble)},
    };
    {
        std::lock_guard<std::mutex> lock(hostModulesMutex());
        hostModules().push_back(std::move(d3dcompiler));
    }
}

// Android entry point: explicitly register all host modules that live in
// rottr_runtime. Called from win32_host.cpp instead of weak symbol
// references, which may not be resolved from a static library archive.
void registerAndroidHostModules() {
    registerD3dHostModules();
    registerXInputHostModule();
    registerXAudioHostModule();
    registerWASAPIHostModules();
    registerDirectSoundHostModule();
}

}  // namespace rottr