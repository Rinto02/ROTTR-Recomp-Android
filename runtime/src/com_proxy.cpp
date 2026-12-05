#include "rottr/com_proxy.h"

#ifdef ROTTR_HAVE_COM_GEN

#include "com_thunks_gen.h"

#include "rottr/boot_report.h"
#include "rottr/com_coverage.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_bridge.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <string>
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

// C1: a method that returns an interface (CreateTexture2D, GetImmediateContext,
// IDXGIFactory::CreateSwapChain, ...) must hand the guest a proxy. The raw host
// pointer would be an AAPCS64 vtable that the guest calls with the Win64
// convention. QueryInterface is special-cased by the dispatch path, so here we
// probe the returned object for each generated IID to learn what it implements.
uint64_t wrapReturnedHostInterface(uint64_t hostInterface) {
    if (hostInterface == 0) return 0;
    void** vtbl = *reinterpret_cast<void***>(hostInterface);
    if (vtbl == nullptr || vtbl[0] == nullptr) return 0;
    for (size_t i = 0; i < kComIfaceIidCount; ++i) {
        const uint32_t ifaceId = ifaceIdForName(kComIfaceIids[i].iface);
        if (ifaceId == kUnknownIfaceId) continue;
        std::array<uint64_t, 8> gpArgs{};
        std::array<uint64_t, 8> fpArgs{};
        std::array<uint64_t, 1> stackArgs{};
        uint64_t queried = 0;
        gpArgs[0] = hostInterface;
        gpArgs[1] = reinterpret_cast<uint64_t>(kComIfaceIids[i].bytes);
        gpArgs[2] = reinterpret_cast<uint64_t>(&queried);
        const uint64_t hr = rottr_call_aapcs64(
                vtbl[0], gpArgs.data(), fpArgs.data(), stackArgs.data(), 0);
        if (static_cast<int32_t>(hr) < 0 || queried == 0) continue;

        bool alreadyWrapped = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            const auto hostEntry = g_hostIfaceToProxy.find(queried);
            alreadyWrapped = hostEntry != g_hostIfaceToProxy.end() &&
                    hostEntry->second.count(ifaceId) != 0;
        }
        const uint64_t proxy = com_proxy_create(
                reinterpret_cast<void*>(queried), ifaceId);
        if (proxy == 0) {
            releaseHostInterface(queried);
            continue;
        }
        if (alreadyWrapped) {
            // An existing proxy already owns a reference; drop the one
            // QueryInterface added.
            releaseHostInterface(queried);
        }
        return proxy;
    }
    return 0;
}

// Rewrites every COM_ARG_IFACE_OUT slot of a successful call from a host
// pointer to a guest proxy. Returns false (and turns the result into
// E_NOINTERFACE) when a returned object implements no generated interface.
bool wrapInterfaceOutArguments(const ComMethodMeta& method,
                               const std::array<uint64_t, 15>& win64Args,
                               uint64_t& result) {
    bool ok = true;
    const uint32_t limit = method.argCount < 16 ? method.argCount : 16;
    for (uint32_t i = 1; i < limit; ++i) {
        if (method.argKinds[i] != COM_ARG_IFACE_OUT) continue;
        const uint64_t slotAddress = win64Args[i - 1];
        if (slotAddress == 0) continue;
        uint64_t hostInterface = 0;
        if (!guestRead(slotAddress, &hostInterface, sizeof(hostInterface)))
            continue;
        if (hostInterface == 0) continue;

        const uint64_t proxy = wrapReturnedHostInterface(hostInterface);
        // The method handed over one reference. When a new proxy took the QI
        // reference this releases the method's; when the object was already
        // wrapped only the method's reference is left, so the same call is
        // correct.
        releaseHostInterface(hostInterface);
        if (proxy == 0) {
            const uint64_t nullInterface = 0;
            guestWrite(slotAddress, &nullInterface, sizeof(nullInterface));
            std::string message = method.iface;
            message += "::";
            message += method.name;
            message += " (returned interface is not in the generated table)";
            rottrUnimplemented("com", message.c_str());
            result = 0x80004002u;  // E_NOINTERFACE
            ok = false;
            continue;
        }
        if (!guestWrite(slotAddress, &proxy, sizeof(proxy))) {
            result = 0x80004005u;  // E_FAIL
            ok = false;
        }
    }
    return ok;
}

// ---- S34: host surrogates for guest-implemented COM objects ----
//
// A guest object that implements an interface (for example ID3DInclude) can be
// handed to host code. `GuestComObject` is a native object whose first field is
// a vtable of generated AAPCS64 thunks. Each thunk forwards its arguments to
// rottr_com_guest_dispatch, which calls the guest vtable slot through the x64
// executor with the Windows x64 convention.
struct GuestComObject {
    void** vtable;  // must stay first: host code reads the vtable at offset 0
    uint64_t guestThis;
    uint64_t guestVtable;
    uint32_t ifaceId;
    uint32_t refs;
};

std::unordered_map<uint64_t, GuestComObject*> g_guestObjects;
std::unordered_map<uint32_t, std::vector<void*>> g_hostVtables;

// Slots without a generated method still need a callable native entry point.
// A host call there fails with E_NOTIMPL instead of jumping through null.
uint64_t com_host_notimpl() {
    rottrUnimplemented("com", "guest object has no method for this vtable slot");
    return 0x80004001u;
}

// Builds (once) the native vtable for `ifaceId`. Caller holds g_mu.
const std::vector<void*>& hostVtableFor(uint32_t ifaceId) {
    std::vector<void*>& slots = g_hostVtables[ifaceId];
    if (!slots.empty()) return slots;
    const auto iface = g_ifaceSlots.find(ifaceId);
    if (iface == g_ifaceSlots.end()) return slots;
    slots.assign(iface->second.size(),
                 reinterpret_cast<void*>(&com_host_notimpl));
    for (size_t slot = 0; slot < iface->second.size(); ++slot) {
        const uint32_t methodIndex = iface->second[slot];
        if (methodIndex < kComMethodCount)
            slots[slot] = const_cast<void*>(kComHostThunkTable[methodIndex]);
    }
    return slots;
}

// Registers a guest object as a host-callable surrogate. Caller holds g_mu.
// The guest pointer must already carry its own reference (COM QueryInterface
// and create both hand over a referenced interface).
uint64_t registerGuestObject(uint64_t guestThis, uint64_t guestVtable,
                             uint32_t ifaceId) {
    const std::vector<void*>& vt = hostVtableFor(ifaceId);
    if (vt.empty() || guestThis == 0 || guestVtable == 0) return 0;
    GuestComObject* object = new (std::nothrow) GuestComObject;
    if (object == nullptr) return 0;
    object->vtable = const_cast<void**>(vt.data());
    object->guestThis = guestThis;
    object->guestVtable = guestVtable;
    object->ifaceId = ifaceId;
    object->refs = 1;
    const uint64_t host = reinterpret_cast<uint64_t>(object);
    g_guestObjects[host] = object;
    return host;
}

bool guestVtableSlot(uint64_t guestVtable, uint32_t slot, uint64_t& function) {
    function = 0;
    return guestRead(guestVtable + static_cast<uint64_t>(slot) * 8U, &function,
                     sizeof(function)) && function != 0;
}

// Calls Release on a guest interface pointer the host is not going to keep.
// Uses the active guest CPU; silently does nothing when there is none.
void releaseGuestPointer(uint64_t guestPointer) {
    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr || guestPointer == 0) return;
    uint64_t guestVtable = 0;
    uint64_t release = 0;
    if (!guestRead(guestPointer, &guestVtable, sizeof(guestVtable)) ||
        !guestVtableSlot(guestVtable, 2, release))
        return;
    const uint64_t args[1] = {guestPointer};
    uint64_t ignored = 0;
    const rottr_cpu outer = *cpu;
    if (!callGuestProcArgs(release, *cpu, *memory, args, 1, ignored))
        *cpu = outer;  // a failed callback must not clobber the caller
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
    // S35: record the generated interface/method/IID coverage once so the boot
    // report shows a gap instead of a guest call falling into a stub.
    log_com_coverage();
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
    // Every generated interface, including D3D11 device/context, uses the
    // same metadata-driven Win64 -> AAPCS64 forwarding path to its real host vtable.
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

    // C1: interface out-parameters are host pointers until they are wrapped.
    if (static_cast<int32_t>(result) >= 0 &&
        !wrapInterfaceOutArguments(kComMethodTable[methodIndex], win64Args,
                                   result))
        return result;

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

// ---- S34: host-to-guest COM calls ----

uint64_t com_guest_object_create(uint64_t guestVtable, uint64_t guestThis,
                                 uint32_t ifaceId) {
    if (guestVtable == 0 || guestThis == 0) return 0;
    com_proxy_init();
    std::lock_guard<std::mutex> lk(g_mu);
    return registerGuestObject(guestThis, guestVtable, ifaceId);
}

uint64_t rottr_com_guest_dispatch(uint32_t ifaceId, uint32_t slot,
                                  uint64_t hostObject, const uint64_t* args,
                                  uint32_t argCount) {
    if (hostObject == 0 || args == nullptr || argCount == 0)
        return 0x80070057u;  // E_INVALIDARG
    com_proxy_init();

    GuestComObject* object = nullptr;
    uint32_t methodIndex = 0xffffffffu;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        const auto found = g_guestObjects.find(hostObject);
        if (found != g_guestObjects.end()) object = found->second;
        const auto iface = g_ifaceSlots.find(ifaceId);
        if (iface != g_ifaceSlots.end() && slot < iface->second.size())
            methodIndex = iface->second[slot];
    }
    if (object == nullptr || object->ifaceId != ifaceId)
        return 0x80004005u;  // E_FAIL
    if (methodIndex >= kComMethodCount) return 0x80004001u;  // E_NOTIMPL

    const ComMethodMeta& method = kComMethodTable[methodIndex];
    if (method.argCount != argCount) return 0x80070057u;  // E_INVALIDARG
    for (uint32_t i = 0; i < method.argCount; ++i) {
        if (method.argKinds[i] == COM_ARG_FLOAT) {
            std::string message = method.iface;
            message += "::";
            message += method.name;
            message += " (float argument needs FP-register marshalling)";
            rottrUnimplemented("com", message.c_str());
            return 0x80004001u;  // E_NOTIMPL
        }
    }

    rottr_cpu* cpu = activeGuestCpu();
    const X64GuestMemory* memory = activeGuestMemory();
    if (cpu == nullptr || memory == nullptr) {
        rottrUnimplemented("com", "host-to-guest call outside a guest call");
        return 0x80004005u;  // E_FAIL
    }

    uint64_t function = 0;
    if (!guestVtableSlot(object->guestVtable, slot, function)) {
        rottrUnimplemented("com", "guest object has no method for this slot");
        return 0x80004001u;  // E_NOTIMPL
    }

    std::array<uint64_t, 16> guestArgs{};
    const uint32_t count = std::min<uint32_t>(argCount, 16);
    for (uint32_t i = 1; i < count; ++i) guestArgs[i] = args[i];
    guestArgs[0] = object->guestThis;

    uint64_t result = 0;
    const rottr_cpu outer = *cpu;
    if (!callGuestProcArgs(function, *cpu, *memory, guestArgs.data(), count,
                           result)) {
        // A faulting COM method fails this call only; give the caller back
        // the guest state it had before the callback.
        *cpu = outer;
        std::string message = method.iface;
        message += "::";
        message += method.name;
        message += " (guest method did not return)";
        rottrUnimplemented("com", message.c_str());
        return 0x80004005u;  // E_FAIL
    }

    if (std::strcmp(method.name, "QueryInterface") == 0 &&
        static_cast<int32_t>(result) >= 0) {
        uint64_t returned = 0;
        if (!guestRead(args[2], &returned, sizeof(returned)) || returned == 0)
            return 0x80004005u;  // E_FAIL
        uint8_t requestedIid[16] = {};
        const bool haveIid = guestRead(args[1], requestedIid, sizeof(requestedIid));
        const bool wantsUnknown =
            haveIid && std::memcmp(requestedIid, kIidUnknown,
                                   sizeof(requestedIid)) == 0;
        const uint32_t requested = haveIid ? ifaceIdForIid(args[1])
                                           : kUnknownIfaceId;
        uint64_t surrogate = 0;
        if (returned == object->guestThis &&
            (wantsUnknown || requested == object->ifaceId)) {
            surrogate = hostObject;
        } else if (requested != kUnknownIfaceId) {
            uint64_t returnedVtable = 0;
            if (guestRead(returned, &returnedVtable, sizeof(returnedVtable)) &&
                returnedVtable != 0) {
                std::lock_guard<std::mutex> lk(g_mu);
                surrogate = registerGuestObject(returned, returnedVtable,
                                                requested);
            }
        }
        if (surrogate == 0) {
            const uint64_t nullInterface = 0;
            releaseGuestPointer(returned);
            guestWrite(args[2], &nullInterface, sizeof(nullInterface));
            return 0x80004002u;  // E_NOINTERFACE
        }
        if (!guestWrite(args[2], &surrogate, sizeof(surrogate)))
            return 0x80004005u;  // E_FAIL
        return result;
    }

    if (std::strcmp(method.name, "AddRef") == 0) {
        std::lock_guard<std::mutex> lk(g_mu);
        ++object->refs;
        return result;
    }
    if (std::strcmp(method.name, "Release") == 0) {
        bool drop = result == 0;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (object->refs != 0) --object->refs;
            if (object->refs == 0) drop = true;
            if (drop) g_guestObjects.erase(hostObject);
        }
        if (drop) delete object;
    }
    return result;
}

}  // namespace rottr

#endif  // ROTTR_HAVE_COM_GEN