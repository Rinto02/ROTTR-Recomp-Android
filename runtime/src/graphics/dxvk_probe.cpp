// S33: actively load DXVK Native libraries and probe their entry points.
// The handles stay open for the process lifetime: DXVK is needed by the guest,
// and closing a library after resolving its function pointer would invalidate it.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "rottr/dxvk_probe.h"

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace rottr {
namespace {

#if defined(ROTTR_HAVE_DXVK) && defined(__linux__)
std::mutex gDxvkLoadMutex;
void* gD3d11Handle = nullptr;
void* gDxgiHandle = nullptr;

void appendDetail(std::string& detail, const std::string& message) {
    if (message.empty()) return;
    if (!detail.empty()) detail += "; ";
    detail += message;
}

void releaseComObject(void* object) {
    if (object == nullptr) return;
    void** vtable = *reinterpret_cast<void***>(object);
    if (vtable == nullptr || vtable[2] == nullptr) return;
    using ReleaseFn = uint32_t (*)(void*);
    reinterpret_cast<ReleaseFn>(vtable[2])(object);
}
#endif

}  // namespace

DxvkLibraryProbe probeDxvkLibraries() {
    DxvkLibraryProbe probe;
#if defined(ROTTR_HAVE_DXVK) && defined(__linux__)
    probe.builtIn = true;
    std::lock_guard<std::mutex> lock(gDxvkLoadMutex);

    if (gD3d11Handle == nullptr) {
        dlerror();
        gD3d11Handle = dlopen("libdxvk_d3d11.so", RTLD_NOW | RTLD_LOCAL);
        if (gD3d11Handle == nullptr) {
            const char* error = dlerror();
            probe.d3d11Error = error != nullptr ? error : "dlopen returned null";
        }
    }
    if (gD3d11Handle != nullptr) {
        probe.d3d11Loaded = true;
        dlerror();
        void* entry = dlsym(gD3d11Handle, "D3D11CreateDevice");
        const char* error = dlerror();
        if (entry != nullptr && error == nullptr) {
            probe.d3d11EntryResolved = true;
            Dl_info info{};
            if (dladdr(entry, &info) != 0 && info.dli_fname != nullptr)
                probe.d3d11Path = info.dli_fname;
            else
                probe.d3d11Error = "dladdr could not identify D3D11CreateDevice";
        } else {
            probe.d3d11Error = error != nullptr
                    ? error : "D3D11CreateDevice was not exported";
        }
    }

    if (gDxgiHandle == nullptr) {
        dlerror();
        gDxgiHandle = dlopen("libdxvk_dxgi.so", RTLD_NOW | RTLD_LOCAL);
        if (gDxgiHandle == nullptr) {
            const char* error = dlerror();
            probe.dxgiError = error != nullptr ? error : "dlopen returned null";
        }
    }
    if (gDxgiHandle != nullptr) {
        probe.dxgiLoaded = true;
        dlerror();
        void* factory1 = dlsym(gDxgiHandle, "CreateDXGIFactory1");
        const char* factory1Error = dlerror();
        void* factory = factory1;
        if (factory == nullptr || factory1Error != nullptr) {
            dlerror();
            factory = dlsym(gDxgiHandle, "CreateDXGIFactory2");
            const char* factory2Error = dlerror();
            if (factory == nullptr || factory2Error != nullptr) {
                probe.dxgiError = factory2Error != nullptr
                        ? factory2Error
                        : (factory1Error != nullptr
                                   ? factory1Error
                                   : "CreateDXGIFactory1/2 was not exported");
            } else if (factory1Error != nullptr) {
                probe.dxgiError = std::string("CreateDXGIFactory1 unavailable; using CreateDXGIFactory2: ") +
                                  factory1Error;
            }
        }
        if (factory != nullptr) {
            probe.dxgiEntryResolved = true;
            Dl_info info{};
            if (dladdr(factory, &info) != 0 && info.dli_fname != nullptr)
                probe.dxgiPath = info.dli_fname;
            else if (probe.dxgiError.empty())
                probe.dxgiError = "dladdr could not identify DXGI factory entry";
        }
    }

    appendDetail(probe.detail, probe.d3d11Error.empty()
            ? std::string() : "D3D11: " + probe.d3d11Error);
    appendDetail(probe.detail, probe.dxgiError.empty()
            ? std::string() : "DXGI: " + probe.dxgiError);
#elif defined(ROTTR_HAVE_DXVK)
    probe.builtIn = true;
    probe.detail = "library probe needs a Linux loader (dlopen/dlsym)";
#else
    probe.detail = "DXVK is not built into this binary";
#endif
    return probe;
}

DxvkDeviceCreationProbe probeDxvkDeviceCreation() {
    DxvkDeviceCreationProbe result;
#if defined(ROTTR_HAVE_DXVK) && defined(__linux__)
    void* handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(gDxvkLoadMutex);
        handle = gD3d11Handle;
    }
    if (handle == nullptr) {
        result.detail = "libdxvk_d3d11.so was not loaded";
        return result;
    }

    dlerror();
    using D3D11CreateDeviceFn = int32_t (*)(
            void*, uint32_t, void*, uint32_t, const uint32_t*, uint32_t,
            uint32_t, void**, uint32_t*, void**);
    auto createDevice = reinterpret_cast<D3D11CreateDeviceFn>(
            dlsym(handle, "D3D11CreateDevice"));
    const char* error = dlerror();
    if (createDevice == nullptr || error != nullptr) {
        result.detail = error != nullptr
                ? error : "D3D11CreateDevice was not exported";
        return result;
    }

    result.attempted = true;
    void* device = nullptr;
    void* immediateContext = nullptr;
    uint32_t featureLevel = 0;
    const int32_t hr = createDevice(
            nullptr, 1, nullptr, 0, nullptr, 0, 7,
            &device, &featureLevel, &immediateContext);
    result.hr = static_cast<uint32_t>(hr);
    result.succeeded = hr >= 0;
    if (device != nullptr) releaseComObject(device);
    if (immediateContext != nullptr) releaseComObject(immediateContext);

    char line[128];
    std::snprintf(line, sizeof(line),
                  "D3D11CreateDevice returned HRESULT 0x%08X",
                  static_cast<unsigned>(result.hr));
    result.detail = line;
#elif defined(ROTTR_HAVE_DXVK)
    result.detail = "D3D11 device probe needs a Linux loader";
#else
    result.detail = "DXVK is not built into this binary";
#endif
    return result;
}

}  // namespace rottr
