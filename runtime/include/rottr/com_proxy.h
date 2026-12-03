// F3: COM proxy runtime.
//
// A GuestComProxy lives in guest memory as { vtable*, hostObject*, refcount }.
// Its vtable slots point at the per-method guest-callable trap thunks produced
// by F2 (registered through addHostCallProc). A guest call traps, reaches
// rottr_com_dispatch, which forwards to the real host (DXVK) object's vtable,
// translating `this` and marshalling arguments. AddRef/Release/QueryInterface
// forward to the host object and keep the proxy refcount in sync. Returned
// interface pointers are wrapped in new proxies through a host->guest map so
// the same host object always yields the same guest pointer.
#pragma once

#include <cstdint>

namespace rottr {

// Registers the per-method host call thunks and builds the per-interface vtable
// templates. Idempotent; safe to call before any proxy is created.
void com_proxy_init();

// Creates a guest proxy for \p hostObj of interface \p ifaceId (a kIface_*).
// Returns the guest proxy address, or 0 on failure.
uint64_t com_proxy_create(void* hostObj, uint32_t ifaceId);

// Returns the host object behind a guest proxy, or nullptr.
void* com_proxy_host_object(uint64_t guestProxy);

// ---- S34: host-to-guest COM callbacks ----
// Creates a native COM object that forwards calls to a guest-implemented
// interface. `guestThis` points at the guest object and `guestVtable` at its
// vtable (both guest addresses). The returned pointer is a native object whose
// vtable entries marshal their arguments to the guest method and execute it.
// Returns 0 for an unknown interface or bad arguments.
uint64_t com_guest_object_create(uint64_t guestVtable, uint64_t guestThis,
                                 uint32_t ifaceId);

// Dispatch behind the generated native thunks. Called on the host thread that
// is already executing guest code (the active guest CPU and memory provide the
// call context). Arguments follow the method metadata; float arguments are
// refused with E_NOTIMPL rather than reading the wrong register class.
uint64_t rottr_com_guest_dispatch(uint32_t ifaceId, uint32_t slot,
                                  uint64_t hostObject, const uint64_t* args,
                                  uint32_t argCount);

// Resolves a guest GUID pointer to a generated interface id, or 0xffffffff.
uint32_t com_proxy_iface_id_from_iid(uint64_t iidAddress);

// Strong dispatch (overrides the weak stub in com_dispatch_stub.cpp). Defined
// only when the generated tables are compiled in (ROTTR_HAVE_COM_GEN).
uint64_t rottr_com_dispatch(uint32_t ifaceId, uint32_t slot, uint64_t thisPtr,
                            uint64_t r1, uint64_t r2, uint64_t r3, uint64_t r4,
                            uint64_t r5, uint64_t r6, uint64_t r7, uint64_t r8,
                            uint64_t r9, uint64_t r10, uint64_t r11, uint64_t r12,
                            uint64_t r13, uint64_t r14, uint64_t r15,
                            uint64_t xmm0, uint64_t xmm1, uint64_t xmm2,
                            uint64_t xmm3);

}  // namespace rottr