#include "rottr/com_proxy.h"

#ifdef ROTTR_HAVE_COM_GEN

#include "com_thunks_gen.h"

#include "rottr/d3d11_dispatch.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_bridge.h"

#include <array>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace rottr {
namespace {

constexpr uint64_t kProxyVtable = 0;
constexpr uint64_t kProxyHostObject = 8;
constexpr uint64_t kProxyRefCount = 16;
constexpr uint64_t kProxySize = 24;

extern "C" uint64_t rottr_call_aapcs64(
    void* function, const uint64_t* gpArgs, const uint64_t* fpArgs,
    const uint64_t* stackArgs, size_t stackArgCount);

std::mutex g_mu;
bool g_init = false;
std::vector<uint64_t> g_thunkAddr;  // per kComMethodTable index
std::unordered_map<uint32_t, std::vector<uint32_t>> g_ifaceSlots;  // ifaceId -> slot->methodIndex
std::unordered_map<uint64_t, uint64_t> g_proxyToHost;
std::unordered_map<uint64_t, uint64_t> g_hostToProxy;

uint32_t ifaceIdForName(const std::string& name) {
    for (uint32_t i = 0; i < kComIfaceCount; ++i) {
        if (name == kComIfaceNames[i]) return i;
    }
    return 0xffffffffu;
}

bool guestWrite(uint64_t addr, const void* src, size_t n) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(addr), src, n) == 0;
}

bool guestRead(uint64_t addr, void* dst, size_t n) {
    return rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(addr), dst, n) == 0;
}

void buildIfaceSlots() {
    for (size_t i = 0; i < kComMethodCount; ++i) {
        const ComMethodMeta& m = kComMethodTable[i];
        uint32_t id = ifaceIdForName(m.iface);
        if (id == 0xffffffffu) continue;
        auto& slots = g_ifaceSlots[id];
        if (m.slot >= slots.size()) slots.resize(m.slot + 1, 0xffffffffu);
        slots[m.slot] = static_cast<uint32_t>(i);
    }
}
bool callAapcs64Method(void* function, const ComMethodMeta& method,
                       uint64_t thisPtr,
                       const std::array<uint64_t, 15>& win64Args,
                       const std::array<uint64_t, 4>& xmmArgs,
                       uint64_t& result) {
    if (function == nullptr || method.argCount == 0 ||
        method.argCount > 16)
        return false;

    std::array<uint64_t, 8> gpArgs{};
    std::array<uint64_t, 8> fpArgs{};
    std::array<uint64_t, 16> stackArgs{};
    size_t gpCount = 0;
    size_t fpCount = 0;
    size_t stackCount = 0;

    for (size_t i = 0; i < method.argCount; ++i) {
        const bool isFloat = method.argKinds[i] == COM_ARG_FLOAT;
        uint64_t value = 0;
        if (i == 0) value = thisPtr;
        else if (isFloat && i < xmmArgs.size()) value = xmmArgs[i];
        else value = win64Args[i - 1U];

        if (isFloat && fpCount < fpArgs.size()) fpArgs[fpCount++] = value;
        else if (!isFloat && gpCount < gpArgs.size()) gpArgs[gpCount++] = value;
        else {
            if (stackCount >= stackArgs.size()) return false;
            stackArgs[stackCount++] = value;
        }
    }

    result = rottr_call_aapcs64(function, gpArgs.data(), fpArgs.data(),
                                stackArgs.data(), stackCount);
    return true;
}


}  // namespace

void com_proxy_init() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_init) return;
    g_init = true;
    g_thunkAddr.assign(kComMethodCount, 0);
    for (size_t i = 0; i < kComMethodCount; ++i) {
        const ComMethodMeta& m = kComMethodTable[i];
        std::string sym = std::string(m.iface) + "::" + m.name;
        // The thunk preserves all Win64 positional arguments and XMM0-3.
        // HostComProc carries those raw values through the host-call bridge.
        HostComProc proc = nullptr;
        std::memcpy(&proc, &kComThunkTable[i], sizeof(proc));
        g_thunkAddr[i] = addHostComCallProc(proc, "com", sym);
    }
    buildIfaceSlots();
}

uint64_t com_proxy_create(void* hostObj, uint32_t ifaceId) {
    com_proxy_init();
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_ifaceSlots.find(ifaceId);
    if (it == g_ifaceSlots.end() || hostObj == nullptr) return 0;
    const std::vector<uint32_t>& slots = it->second;
    const uint64_t vtblBytes = slots.size() * sizeof(uint64_t);
    void* vtbl = rottr_VirtualAlloc(
        nullptr, vtblBytes, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
        ROTTR_PAGE_READWRITE);
    if (vtbl == nullptr) return 0;
    for (size_t s = 0; s < slots.size(); ++s) {
        uint64_t thunk = slots[s] == 0xffffffffu ? 0 : g_thunkAddr[slots[s]];
        if (!guestWrite(reinterpret_cast<uint64_t>(vtbl) + s * sizeof(uint64_t),
                        &thunk, sizeof(thunk))) {
            rottr_VirtualFree(vtbl, 0, ROTTR_MEM_RELEASE);
            return 0;
        }
    }
    void* proxy = rottr_VirtualAlloc(
        nullptr, kProxySize, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
        ROTTR_PAGE_READWRITE);
    if (proxy == nullptr) {
        rottr_VirtualFree(vtbl, 0, ROTTR_MEM_RELEASE);
        return 0;
    }
    const uint64_t p = reinterpret_cast<uint64_t>(proxy);
    uint64_t vtblAddr = reinterpret_cast<uint64_t>(vtbl);
    uint64_t host = reinterpret_cast<uint64_t>(hostObj);
    uint32_t ref = 1;
    guestWrite(p + kProxyVtable, &vtblAddr, sizeof(vtblAddr));
    guestWrite(p + kProxyHostObject, &host, sizeof(host));
    guestWrite(p + kProxyRefCount, &ref, sizeof(ref));
    g_proxyToHost[p] = host;
    g_hostToProxy[host] = p;
    return p;
}

void* com_proxy_host_object(uint64_t guestProxy) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_proxyToHost.find(guestProxy);
    return it == g_proxyToHost.end() ? nullptr
                                     : reinterpret_cast<void*>(it->second);
}

uint64_t rottr_com_dispatch(uint32_t ifaceId, uint32_t slot, uint64_t thisPtr,
                            uint64_t r1, uint64_t r2, uint64_t r3, uint64_t r4,
                            uint64_t r5, uint64_t r6, uint64_t r7, uint64_t r8,
                            uint64_t r9, uint64_t r10, uint64_t r11, uint64_t r12,
                            uint64_t r13, uint64_t r14, uint64_t r15,
                            uint64_t xmm0, uint64_t xmm1, uint64_t xmm2,
                            uint64_t xmm3) {
    // F7: device/context interfaces are handled by the D3D11 dispatch.
    if (rottr_d3d11_is_iface(ifaceId))
        return rottr_d3d11_dispatch(ifaceId, slot, thisPtr,
                                    r1, r2, r3, r4, r5, r6, r7, r8);
    com_proxy_init();
    uint32_t methodIndex = 0xffffffffu;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        const auto iface = g_ifaceSlots.find(ifaceId);
        if (iface == g_ifaceSlots.end() || slot >= iface->second.size())
            return 0x80004001u;  // E_NOTIMPL
        methodIndex = iface->second[slot];
    }
    if (methodIndex == 0xffffffffu || methodIndex >= kComMethodCount)
        return 0x80004001u;  // E_NOTIMPL

    uint64_t host = 0;
    if (!guestRead(thisPtr + kProxyHostObject, &host, sizeof(host)))
        return 0x80004005u;  // E_FAIL
    if (host == 0) return 0x80004005u;
    void** vtbl = *reinterpret_cast<void***>(host);
    if (vtbl == nullptr || vtbl[slot] == nullptr) return 0x80004005u;

    const std::array<uint64_t, 15> win64Args = {
        r1, r2, r3, r4, r5, r6, r7, r8,
        r9, r10, r11, r12, r13, r14, r15
    };
    const std::array<uint64_t, 4> xmmArgs = {xmm0, xmm1, xmm2, xmm3};
    uint64_t result = 0;
    if (!callAapcs64Method(vtbl[slot], kComMethodTable[methodIndex],
                           host, win64Args, xmmArgs, result))
        return 0x80004005u;  // E_FAIL

    if (slot == 2 && result == 0) {
        std::lock_guard<std::mutex> lk(g_mu);
        g_proxyToHost.erase(thisPtr);
        g_hostToProxy.erase(host);
        rottr_VirtualFree(reinterpret_cast<void*>(thisPtr), 0,
                          ROTTR_MEM_RELEASE);
    }
    return result;
}

}  // namespace rottr

#endif  // ROTTR_HAVE_COM_GEN