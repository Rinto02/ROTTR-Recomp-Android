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
constexpr uint64_t kProxyIfaceId = 20;
constexpr uint64_t kProxySize = 24;
constexpr uint32_t kUnknownIfaceId = 0xffffffffu;
constexpr uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46
};

extern "C" uint64_t rottr_call_aapcs64(
    void* function, const uint64_t* gpArgs, const uint64_t* fpArgs,
    const uint64_t* stackArgs, size_t stackArgCount);

std::mutex g_mu;
bool g_init = false;
std::vector<uint64_t> g_thunkAddr;  // per kComMethodTable index
std::unordered_map<uint32_t, std::vector<uint32_t>> g_ifaceSlots;  // ifaceId -> slot->methodIndex
std::unordered_map<uint64_t, uint64_t> g_proxyToHost;
std::unordered_map<uint64_t, uint64_t> g_hostToProxy;  // canonical IUnknown identity
std::unordered_map<uint64_t, std::unordered_map<uint32_t, uint64_t>>
    g_hostIfaceToProxy;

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

uint32_t ifaceIdForIid(uint64_t iidAddress) {
    uint8_t iid[16] = {};
    if (!guestRead(iidAddress, iid, sizeof(iid))) return kUnknownIfaceId;
    if (std::memcmp(iid, kIidUnknown, sizeof(iid)) == 0)
        return kUnknownIfaceId;
    for (size_t i = 0; i < kComIfaceIidCount; ++i) {
        if (std::memcmp(iid, kComIfaceIids[i].bytes, sizeof(iid)) == 0)
            return ifaceIdForName(kComIfaceIids[i].iface);
    }
    return kUnknownIfaceId;
}

void releaseHostInterface(uint64_t hostObject) {
    if (hostObject == 0) return;
    void** hostVtable = *reinterpret_cast<void***>(hostObject);
    if (hostVtable == nullptr || hostVtable[2] == nullptr) return;
    std::array<uint64_t, 8> gpArgs{};
    std::array<uint64_t, 8> fpArgs{};
    std::array<uint64_t, 1> stackArgs{};
    gpArgs[0] = hostObject;
    rottr_call_aapcs64(hostVtable[2], gpArgs.data(), fpArgs.data(),
                       stackArgs.data(), 0);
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

    // Guest allocations are identity-mapped (F2.2), so host writes through
    // struct/scalar out and in-out pointers are immediately visible to guest code.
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
    const uint64_t host = reinterpret_cast<uint64_t>(hostObj);
    auto& byInterface = g_hostIfaceToProxy[host];
    const auto existing = byInterface.find(ifaceId);
    if (existing != byInterface.end()) {
        uint32_t refs = 0;
        if (!guestRead(existing->second + kProxyRefCount, &refs, sizeof(refs)))
            return 0;
        ++refs;
        if (!guestWrite(existing->second + kProxyRefCount, &refs, sizeof(refs)))
            return 0;
        return existing->second;
    }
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
    uint32_t ref = 1;
    if (!guestWrite(p + kProxyVtable, &vtblAddr, sizeof(vtblAddr)) ||
        !guestWrite(p + kProxyHostObject, &host, sizeof(host)) ||
        !guestWrite(p + kProxyRefCount, &ref, sizeof(ref)) ||
        !guestWrite(p + kProxyIfaceId, &ifaceId, sizeof(ifaceId))) {
        rottr_VirtualFree(proxy, 0, ROTTR_MEM_RELEASE);
        rottr_VirtualFree(vtbl, 0, ROTTR_MEM_RELEASE);
        return 0;
    }
    g_proxyToHost[p] = host;
    byInterface[ifaceId] = p;
    if (g_hostToProxy.find(host) == g_hostToProxy.end())
        g_hostToProxy[host] = p;
    return p;
}

void* com_proxy_host_object(uint64_t guestProxy) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_proxyToHost.find(guestProxy);
    return it == g_proxyToHost.end() ? nullptr
                                     : reinterpret_cast<void*>(it->second);
}

uint32_t com_proxy_iface_id_from_iid(uint64_t iidAddress) {
    return ifaceIdForIid(iidAddress);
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
    if (slot == 0) {  // QueryInterface
        const uint64_t nullInterface = 0;
        if (r1 == 0 || r2 == 0) return 0x80070057u;  // E_INVALIDARG
        if (!guestWrite(r2, &nullInterface, sizeof(nullInterface)))
            return 0x80004005u;  // E_FAIL

        uint8_t requestedIid[16] = {};
        if (!guestRead(r1, requestedIid, sizeof(requestedIid)))
            return 0x80004002u;  // E_NOINTERFACE
        const bool requestUnknown =
            std::memcmp(requestedIid, kIidUnknown, sizeof(requestedIid)) == 0;
        const uint32_t requestedIfaceId = requestUnknown
            ? kUnknownIfaceId : ifaceIdForIid(r1);
        if (requestedIfaceId == kUnknownIfaceId && !requestUnknown)
            return 0x80004002u;  // E_NOINTERFACE
        if (!callAapcs64Method(vtbl[slot], kComMethodTable[methodIndex],
                               host, win64Args, xmmArgs, result))
            return 0x80004005u;  // E_FAIL
        if (static_cast<int32_t>(result) < 0) {
            guestWrite(r2, &nullInterface, sizeof(nullInterface));
            return result;
        }

        uint64_t queriedHost = 0;
        if (!guestRead(r2, &queriedHost, sizeof(queriedHost)) ||
            queriedHost == 0)
            return 0x80004002u;  // E_NOINTERFACE

        uint64_t queriedProxy = 0;
        if (requestUnknown) {
            {
                std::lock_guard<std::mutex> lk(g_mu);
                const auto canonical = g_hostToProxy.find(queriedHost);
                if (canonical != g_hostToProxy.end()) {
                    uint32_t refs = 0;
                    if (guestRead(canonical->second + kProxyRefCount,
                                  &refs, sizeof(refs))) {
                        ++refs;
                        if (guestWrite(canonical->second + kProxyRefCount,
                                       &refs, sizeof(refs)))
                            queriedProxy = canonical->second;
                    }
                }
            }
            if (queriedProxy == 0)
                queriedProxy = com_proxy_create(
                    reinterpret_cast<void*>(queriedHost), ifaceId);
        } else {
            queriedProxy = com_proxy_create(
                reinterpret_cast<void*>(queriedHost), requestedIfaceId);
        }
        if (queriedProxy == 0) {
            releaseHostInterface(queriedHost);
            guestWrite(r2, &nullInterface, sizeof(nullInterface));
            return 0x80004005u;  // E_FAIL
        }
        if (!guestWrite(r2, &queriedProxy, sizeof(queriedProxy)))
            return 0x80004005u;  // E_FAIL
        return result;
    }

    if (!callAapcs64Method(vtbl[slot], kComMethodTable[methodIndex],
                           host, win64Args, xmmArgs, result))
        return 0x80004005u;  // E_FAIL

    if (slot == 1) {  // AddRef: keep the guest proxy count in step.
        std::lock_guard<std::mutex> lk(g_mu);
        uint32_t refs = 0;
        if (guestRead(thisPtr + kProxyRefCount, &refs, sizeof(refs))) {
            if (refs != UINT32_MAX) ++refs;
            guestWrite(thisPtr + kProxyRefCount, &refs, sizeof(refs));
        }
        return result;
    }

    if (slot == 2) {  // Release
        std::vector<uint64_t> proxiesToFree;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            uint32_t refs = 0;
            const bool haveProxyRefCount =
                guestRead(thisPtr + kProxyRefCount, &refs, sizeof(refs));
            if (haveProxyRefCount && refs != 0) --refs;
            if (haveProxyRefCount)
                guestWrite(thisPtr + kProxyRefCount, &refs, sizeof(refs));

            if (result == 0) {
                const auto hostInterfaces = g_hostIfaceToProxy.find(host);
                if (hostInterfaces != g_hostIfaceToProxy.end()) {
                    for (const auto& entry : hostInterfaces->second) {
                        proxiesToFree.push_back(entry.second);
                        g_proxyToHost.erase(entry.second);
                    }
                    g_hostIfaceToProxy.erase(hostInterfaces);
                }
                g_hostToProxy.erase(host);
                if (proxiesToFree.empty()) {
                    g_proxyToHost.erase(thisPtr);
                    proxiesToFree.push_back(thisPtr);
                }
            } else if (haveProxyRefCount && refs == 0) {
                uint32_t proxyIfaceId = kUnknownIfaceId;
                guestRead(thisPtr + kProxyIfaceId, &proxyIfaceId,
                          sizeof(proxyIfaceId));
                g_proxyToHost.erase(thisPtr);
                auto hostInterfaces = g_hostIfaceToProxy.find(host);
                if (hostInterfaces != g_hostIfaceToProxy.end()) {
                    const auto iface = hostInterfaces->second.find(proxyIfaceId);
                    if (iface != hostInterfaces->second.end() &&
                        iface->second == thisPtr)
                        hostInterfaces->second.erase(iface);
                    if (hostInterfaces->second.empty()) {
                        g_hostIfaceToProxy.erase(hostInterfaces);
                        g_hostToProxy.erase(host);
                    } else if (g_hostToProxy[host] == thisPtr) {
                        g_hostToProxy[host] =
                            hostInterfaces->second.begin()->second;
                    }
                }
                proxiesToFree.push_back(thisPtr);
            }
        }

        for (uint64_t proxy : proxiesToFree) {
            uint64_t vtable = 0;
            if (guestRead(proxy + kProxyVtable, &vtable, sizeof(vtable)) &&
                vtable != 0)
                rottr_VirtualFree(reinterpret_cast<void*>(vtable), 0,
                                  ROTTR_MEM_RELEASE);
            rottr_VirtualFree(reinterpret_cast<void*>(proxy), 0,
                              ROTTR_MEM_RELEASE);
        }
        return result;
    }
    return result;
}

}  // namespace rottr

#endif  // ROTTR_HAVE_COM_GEN