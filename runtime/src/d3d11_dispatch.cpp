#include "rottr/d3d11_dispatch.h"

#ifdef ROTTR_HAVE_COM_GEN

#include "com_thunks_gen.h"
#include "rottr/com_proxy.h"

#include "rottr/boot_report.h"

#include "rottr/dxvk_probe.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_bridge.h"

#include <cstdint>
#include <cstring>
#include <mutex>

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

constexpr uint32_t kE_FAIL = 0x80004005;

#if defined(ROTTR_HAVE_DXVK)
bool gWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}
bool gRead(uint64_t address, void* dst, size_t size) {
    return rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(address), dst, size) == 0;
}

constexpr uint32_t kNoIface = 0xffffffffu;

// S33: record the loader state once per process so boot_report.json shows
// whether DXVK was actually mapped before the first device creation.
void recordDxvkProbeOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        rottr::recordDxvkLibraryProbe(rottr::probeDxvkLibraries());
    });
}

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
    recordDxvkProbeOnce();
    rottr::logDxvkDeviceCreationStart();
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
    rottr::logDxvkDeviceCreationResult(hr >= 0, static_cast<uint32_t>(hr));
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
    recordDxvkProbeOnce();
    rottr::logDxvkDeviceCreationStart();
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
    rottr::logDxvkDeviceCreationResult(hr >= 0, static_cast<uint32_t>(hr));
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


}  // namespace rottr

#else
namespace rottr {
uint64_t rottr_d3d11_create_device(uint64_t) { return 0x80004001u; }
uint64_t rottr_d3d11_create_device_and_swap_chain() { return 0x80004001u; }
}  // namespace rottr
#endif  // ROTTR_HAVE_COM_GEN