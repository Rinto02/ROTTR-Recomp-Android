// S33: DXVK Native library load probe.
//
// d3d11_dispatch.cpp calls D3D11CreateDevice through the link-time symbol, so a
// missing library would kill the process at load time rather than produce a
// boot report. This probe instead asks the loader whether each library is
// mapped, which library file owns the entry point, and whether the symbol
// resolves, so the boot report can show the real state.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "rottr/dxvk_probe.h"

#include <cstdint>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace rottr {
namespace {

#if defined(ROTTR_HAVE_DXVK)
extern "C" int32_t D3D11CreateDevice(
    void*, uint32_t, void*, uint32_t, const uint32_t*, uint32_t, uint32_t,
    void**, uint32_t*, void**);
#endif

}  // namespace

DxvkLibraryProbe probeDxvkLibraries() {
    DxvkLibraryProbe probe;
#if defined(ROTTR_HAVE_DXVK) && defined(__linux__)
    probe.builtIn = true;

    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&D3D11CreateDevice), &info) != 0 &&
        info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
        probe.d3d11Loaded = true;
        probe.d3d11EntryResolved = info.dli_saddr != nullptr ||
                                   info.dli_fbase != nullptr;
        probe.d3d11Path = info.dli_fname;
    } else {
        probe.detail = "dladdr could not resolve D3D11CreateDevice";
    }

    // RTLD_NOLOAD never loads the library; it only reports whether it is
    // already mapped, which is exactly what "DXVK loads" means here.
    void* dxgi = dlopen("libdxvk_dxgi.so", RTLD_LAZY | RTLD_NOLOAD);
    if (dxgi != nullptr) {
        probe.dxgiLoaded = true;
        if (dlsym(dxgi, "CreateDXGIFactory2") != nullptr)
            probe.dxgiEntryResolved = true;
        Dl_info dxgiInfo{};
        if (dladdr(dlsym(dxgi, "CreateDXGIFactory2"), &dxgiInfo) != 0 &&
            dxgiInfo.dli_fname != nullptr)
            probe.dxgiPath = dxgiInfo.dli_fname;
        dlclose(dxgi);
        if (!probe.dxgiEntryResolved && probe.detail.empty())
            probe.detail = "CreateDXGIFactory2 missing from libdxvk_dxgi.so";
    } else if (probe.detail.empty()) {
        probe.detail = "libdxvk_dxgi.so is not mapped in this process";
    }
#elif defined(ROTTR_HAVE_DXVK)
    probe.builtIn = true;
    probe.detail = "library probe needs a Linux loader (dladdr/dlopen)";
#else
    probe.detail = "DXVK is not built into this binary";
#endif
    return probe;
}

}  // namespace rottr
