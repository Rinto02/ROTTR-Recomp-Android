// S34: host-to-guest COM callbacks.
//
// A guest-implemented interface (ID3DInclude plus ID3D11DeviceChild) is
// wrapped in a native surrogate. Host code runs it from inside a guest->host
// call, so the active guest CPU/memory provide the call context, and the guest
// x64 methods execute through the executor. Covers register and stack
// arguments, QueryInterface wrapping, AddRef and Release.
#include "rottr/com_proxy.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include "com_thunks_gen.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

void writeGuest(uintptr_t address, const void* source, size_t size);

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

uint64_t g_includeVtable = 0;
uint64_t g_includeObject = 0;
uint64_t g_childVtable = 0;
uint64_t g_childObject = 0;
uint64_t g_childIid = 0;
uint64_t g_childOut = 0;

// Results recorded by the host callback for the test to assert.
uint64_t g_openResult = 0;
uint64_t g_closeResult = 0;
uint64_t g_queryResult = 0xffffffffffffffffull;
uint64_t g_queryOut = 0;
uint64_t g_childSurrogate = 0;
uint64_t g_addRefResult = 0;
uint64_t g_releaseResult = 0;

// C1: a host object that returns another interface from one of its methods.
// The guest must receive a proxy for the returned object, never the raw host
// pointer.
struct FakeHostObject {
    void** vtable;
};
FakeHostObject g_fakeTexture{};
FakeHostObject g_fakeDevice{};
uint64_t g_fakeTextureIid[2];
uint64_t g_fakeTextureRefs = 1;

bool fakeTextureMatches(const void* iid) {
    return iid != nullptr &&
           std::memcmp(iid, &g_fakeTextureIid[0], 16) == 0;
}

uint64_t fakeTextureQueryInterface(uint64_t self, uint64_t iid, uint64_t out) {
    if (!fakeTextureMatches(reinterpret_cast<const void*>(iid)))
        return 0x80004002u;  // E_NOINTERFACE
    *reinterpret_cast<uint64_t*>(out) = self;
    return 0;
}

uint64_t fakeTextureAddRef(uint64_t, uint64_t, uint64_t) {
    return ++g_fakeTextureRefs;
}

uint64_t fakeTextureRelease(uint64_t, uint64_t, uint64_t) {
    return --g_fakeTextureRefs;
}

uint64_t fakeDeviceQueryInterface(uint64_t, uint64_t iid, uint64_t out) {
    if (fakeTextureMatches(reinterpret_cast<const void*>(iid))) {
        *reinterpret_cast<uint64_t*>(out) =
                reinterpret_cast<uint64_t>(&g_fakeTexture);
        return 0;
    }
    *reinterpret_cast<uint64_t*>(out) = 0;
    return 0x80004002u;  // E_NOINTERFACE
}

uint64_t fakeDeviceAddRef(uint64_t, uint64_t, uint64_t) { return 1; }
uint64_t fakeDeviceRelease(uint64_t, uint64_t, uint64_t) { return 0; }

uint64_t fakeCreateTexture2D(uint64_t, uint64_t, uint64_t, uint64_t out) {
    *reinterpret_cast<uint64_t*>(out) =
            reinterpret_cast<uint64_t>(&g_fakeTexture);
    return 0;
}

void* g_fakeDeviceVtable[4];
void* g_fakeTextureVtable[3];

// Wraps a host object's returned interface out-parameter and checks what the
// guest received. Runs after the guest run, with guest memory still bound.
bool checkHostInterfaceOut(uintptr_t data) {
    for (size_t i = 0; i < rottr::kComIfaceIidCount; ++i) {
        if (std::strcmp(rottr::kComIfaceIids[i].iface, "ID3D11Texture2D") == 0)
            std::memcpy(g_fakeTextureIid, rottr::kComIfaceIids[i].bytes, 16);
    }
    g_fakeTextureVtable[0] = reinterpret_cast<void*>(&fakeTextureQueryInterface);
    g_fakeTextureVtable[1] = reinterpret_cast<void*>(&fakeTextureAddRef);
    g_fakeTextureVtable[2] = reinterpret_cast<void*>(&fakeTextureRelease);
    g_fakeTexture.vtable = g_fakeTextureVtable;
    g_fakeTextureRefs = 1;
    g_fakeDeviceVtable[0] = reinterpret_cast<void*>(&fakeDeviceQueryInterface);
    g_fakeDeviceVtable[1] = reinterpret_cast<void*>(&fakeDeviceAddRef);
    g_fakeDeviceVtable[2] = reinterpret_cast<void*>(&fakeDeviceRelease);
    g_fakeDeviceVtable[3] = reinterpret_cast<void*>(&fakeCreateTexture2D);
    g_fakeDevice.vtable = g_fakeDeviceVtable;

    uint32_t createSlot = 0xffffffffu;
    for (size_t i = 0; i < rottr::kComMethodCount; ++i) {
        const rottr::ComMethodMeta& meta = rottr::kComMethodTable[i];
        if (std::strcmp(meta.iface, "ID3D11Device") == 0 &&
            std::strcmp(meta.name, "CreateTexture2D") == 0)
            createSlot = meta.slot;
    }
    if (!expect(createSlot != 0xffffffffu,
                "the generated table must contain ID3D11Device::CreateTexture2D"))
        return false;

    const uint64_t deviceProxy = rottr::com_proxy_create(
            &g_fakeDevice, rottr::kIface_ID3D11Device);
    if (!expect(deviceProxy != 0, "the host device must get a guest proxy"))
        return false;
    const uint64_t outSlot = data + 0x300;
    const uint64_t zero = 0;
    writeGuest(outSlot, &zero, sizeof(zero));
    const uint64_t hr = rottr::rottr_com_dispatch(
            rottr::kIface_ID3D11Device, createSlot, deviceProxy,
            /*r1=*/0x1234, /*r2=*/0, /*r3=*/outSlot,
            /*r4..r15=*/0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            /*xmm0..3=*/0, 0, 0, 0);
    uint64_t returned = 0;
    std::memcpy(&returned, reinterpret_cast<const void*>(outSlot),
                sizeof(returned));
    if (!expect(hr == 0, "CreateTexture2D must report S_OK"))
        return false;
    if (!expect(returned != 0, "CreateTexture2D must return an interface"))
        return false;
    if (!expect(returned != reinterpret_cast<uint64_t>(&g_fakeTexture),
                "the raw host pointer must never reach the guest"))
        return false;
    if (!expect(rottr::com_proxy_host_object(returned) == &g_fakeTexture,
                "the guest pointer must proxy the returned host texture"))
        return false;
    return true;
}

// Host code that calls the guest-implemented interfaces. Runs inside a guest
// call (active guest CPU/memory are set by callHostProc).
uint64_t hostCallbacks(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t) {
    using OpenFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t);
    using CloseFn = uint64_t (*)(uint64_t);
    using QueryFn = uint64_t (*)(uint64_t, uint64_t, uint64_t);
    using RefFn = uint64_t (*)(uint64_t);

    const uint64_t include =
            rottr::com_guest_object_create(g_includeVtable, g_includeObject,
                                           rottr::kIface_ID3DInclude);
    if (include == 0) return 1;
    void** includeVtbl = *reinterpret_cast<void***>(include);
    g_openResult = reinterpret_cast<OpenFn>(includeVtbl[0])(
            include, 1, 2, 3, 5, 7);
    g_closeResult = reinterpret_cast<CloseFn>(includeVtbl[1])(include);

    const uint64_t child =
            rottr::com_guest_object_create(g_childVtable, g_childObject,
                                           rottr::kIface_ID3D11DeviceChild);
    if (child == 0) return 2;
    void** childVtbl = *reinterpret_cast<void***>(child);
    g_childSurrogate = child;
    g_queryResult = reinterpret_cast<QueryFn>(childVtbl[0])(
            child, g_childIid, g_childOut);
    g_queryOut = *reinterpret_cast<uint64_t*>(g_childOut);
    g_addRefResult = reinterpret_cast<RefFn>(childVtbl[1])(child);
    g_releaseResult = reinterpret_cast<RefFn>(childVtbl[2])(child);
    return 0;
}

uintptr_t allocateGuest(uintptr_t address, size_t size) {
    rottr_guest_mem* mem = rottr_guest_default_mem();
    if (rottr_guest_commit_pages(mem, address, size) != 0) return 0;
    if (rottr_guest_protect_pages(mem, address, size,
                                  ROTTR_MEM_READ | ROTTR_MEM_WRITE |
                                          ROTTR_MEM_EXEC) != 0)
        return 0;
    return address;
}

void writeGuest(uintptr_t address, const void* source, size_t size) {
    std::memcpy(reinterpret_cast<void*>(address), source, size);
}

}  // namespace

int main() {
    rottr_guest_mem* mem = rottr_guest_default_mem();
    const uintptr_t base = reinterpret_cast<uintptr_t>(rottr_guest_base(mem));
    const uintptr_t page = allocateGuest(base + 0x100000, 0x4000);
    if (!expect(page != 0, "guest pages for the COM fixtures must be committed"))
        return 1;

    const uintptr_t code = page;
    const uintptr_t data = page + 0x1000;
    const uintptr_t stackTop = page + 0x3800;

    uint8_t* bytes = reinterpret_cast<uint8_t*>(code);
    std::memset(bytes, 0, 0x1000);
    size_t at = 0;

    // ID3DInclude::Open: sum the five arguments (EDX, R8D, R9D and the two
    // stack slots) and return it.
    const uintptr_t open = code + at;
    const uint8_t openCode[] = {
        0x8b, 0xc2,              // mov eax, edx
        0x44, 0x01, 0xc0,        // add eax, r8d
        0x44, 0x01, 0xc8,        // add eax, r9d
        0x03, 0x44, 0x24, 0x28,  // add eax, [rsp+0x28]
        0x03, 0x44, 0x24, 0x30,  // add eax, [rsp+0x30]
        0xc3                     // ret
    };
    std::memcpy(bytes + at, openCode, sizeof(openCode));
    at += sizeof(openCode);
    at = 0x20;
    const uintptr_t close = code + at;
    const uint8_t closeCode[] = {
        0xb8, 0x10, 0x7c, 0x00, 0x00,  // mov eax, 0x7c10
        0xc3                           // ret
    };
    std::memcpy(bytes + at, closeCode, sizeof(closeCode));

    // ID3D11DeviceChild: QueryInterface writes the guest object to the out
    // pointer, AddRef returns 2 and Release returns 1.
    at = 0x80;
    const uintptr_t query = code + at;
    const uint8_t queryCode[] = {
        0x49, 0x89, 0x08,  // mov [r8], rcx  (guest this)
        0x31, 0xc0,        // xor eax, eax   (S_OK)
        0xc3               // ret
    };
    std::memcpy(bytes + at, queryCode, sizeof(queryCode));
    at = 0x90;
    const uintptr_t addRef = code + at;
    const uint8_t addRefCode[] = {0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3};
    std::memcpy(bytes + at, addRefCode, sizeof(addRefCode));
    at = 0xa0;
    const uintptr_t release = code + at;
    const uint8_t releaseCode[] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3};
    std::memcpy(bytes + at, releaseCode, sizeof(releaseCode));

    // Guest vtables and objects (the object's first field is its vtable).
    g_includeVtable = data;
    g_includeObject = data + 0x40;
    const std::array<uint64_t, 2> includeVtableEntries = {open, close};
    writeGuest(g_includeVtable, includeVtableEntries.data(), 16);
    writeGuest(g_includeObject, &g_includeVtable, sizeof(g_includeVtable));

    g_childVtable = data + 0x80;
    g_childObject = data + 0x100;
    const std::array<uint64_t, 3> childVtableEntries = {query, addRef, release};
    writeGuest(g_childVtable, childVtableEntries.data(), 24);
    writeGuest(g_childObject, &g_childVtable, sizeof(g_childVtable));

    // QueryInterface IID buffer and out slot live in guest memory.
    g_childIid = data + 0x180;
    g_childOut = data + 0x1c0;
    const rottr::ComIfaceIid* childIid = nullptr;
    for (size_t i = 0; i < rottr::kComIfaceIidCount; ++i) {
        if (std::strcmp(rottr::kComIfaceIids[i].iface, "ID3D11DeviceChild") == 0)
            childIid = &rottr::kComIfaceIids[i];
    }
    if (!expect(childIid != nullptr,
                "the generated IID table must contain ID3D11DeviceChild"))
        return 1;
    writeGuest(g_childIid, childIid->bytes, 16);
    const uint64_t zero = 0;
    writeGuest(g_childOut, &zero, sizeof(zero));

    const uint64_t hostProcGuest =
            rottr::addHostCallProc(&hostCallbacks, "test", "com_guest_callbacks");
    if (!expect(hostProcGuest != 0, "the host callback must be registered"))
        return 1;

    // Guest entry point: call the host callback, then halt.
    at = 0x200;
    const uintptr_t entry = code + at;
    uint8_t mainCode[32] = {0};
    mainCode[0] = 0x49;  // mov r10, imm64
    mainCode[1] = 0xba;
    std::memcpy(mainCode + 2, &hostProcGuest, 8);
    mainCode[10] = 0x41;  // call r10
    mainCode[11] = 0xff;
    mainCode[12] = 0xd2;
    mainCode[13] = 0xf4;  // hlt
    std::memcpy(bytes + at, mainCode, sizeof(mainCode));

    // An unknown interface id must be refused, not guessed.
    if (!expect(rottr::com_guest_object_create(g_includeVtable, g_includeObject,
                                               0xffffffffu) == 0,
                "an unknown interface must not create a surrogate"))
        return 1;

    rottr::X64GuestMemory guest{base,
                                reinterpret_cast<uint8_t*>(base),
                                rottr_guest_size(mem), true, true};
    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, entry, stackTop);
    rottr::resetX64ExecutionStop();
    rottr::resetExitRequest();
    const auto result = rottr::runX64Exec(cpu, guest, 10000);

    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "the guest entry point must reach HLT") ||
        !expect(cpu.gpr[0] == 0, "the host callback must complete") ||
        !expect(g_openResult == 18,
                "Open must receive This + four register args + two stack args") ||
        !expect(g_closeResult == 0x7c10, "Close must run the second vtable slot") ||
        !expect(g_queryResult == 0,
                "QueryInterface must forward the guest S_OK") ||
        !expect(g_queryOut == g_childSurrogate,
                "QueryInterface must return the same host surrogate") ||
        !expect(g_addRefResult == 2, "AddRef must return the guest count") ||
        !expect(g_releaseResult == 1, "Release must return the guest count")) {
        std::fprintf(stderr,
                     "  open=%llu close=0x%llx qi=0x%llx out=0x%llx "
                     "surrogate=0x%llx addref=%llu release=%llu\n",
                     static_cast<unsigned long long>(g_openResult),
                     static_cast<unsigned long long>(g_closeResult),
                     static_cast<unsigned long long>(g_queryResult),
                     static_cast<unsigned long long>(g_queryOut),
                     static_cast<unsigned long long>(g_childSurrogate),
                     static_cast<unsigned long long>(g_addRefResult),
                     static_cast<unsigned long long>(g_releaseResult));
        return 1;
    }

    if (!checkHostInterfaceOut(data)) return 1;

    std::puts("OK (guest ID3DInclude/ID3D11DeviceChild called from host code, "
              "host interface out-parameter wrapped)");
    return 0;
}
