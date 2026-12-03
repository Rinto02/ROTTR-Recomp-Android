// S35: D3D11/DXGI interface coverage audit.
//
// Checks the generated COM tables against the interfaces the game actually
// references (ROTTR.exe carries these IID bytes; the names were recovered from
// a byte scan of bin_input/ROTTR.exe) and against the rules the proxy relies
// on: contiguous vtable slots, one thunk per method, and an IID for every
// dispatchable interface. Also resolves every generated IID through guest
// memory, the same path a guest QueryInterface takes.
#include "rottr/com_coverage.h"
#include "rottr/com_proxy.h"
#include "rottr/guest_mem.h"

#include "com_thunks_gen.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

bool ifaceIdForName(const char* name, uint32_t& id) {
    for (uint32_t i = 0; i < rottr::kComIfaceCount; ++i) {
        if (std::strcmp(name, rottr::kComIfaceNames[i]) == 0) {
            id = i;
            return true;
        }
    }
    return false;
}

// Interfaces whose IIDs appear in ROTTR.exe. The D3D11/DXGI objects behind
// these are the ones the proxy has to wrap.
const char* const kGameReferencedInterfaces[] = {
    "ID3D11ComputeShader", "ID3D11DomainShader", "ID3D11GeometryShader",
    "ID3D11HullShader",    "ID3D11PixelShader",   "ID3D11Texture2D",
    "ID3D11Texture3D",     "ID3D11VertexShader",  "ID3DUserDefinedAnnotation",
    "IDXGIDevice",         "IDXGIDevice1",        "IDXGIFactory",
    "IDXGIFactory1",       "IDXGIFactory2",       "IDXGIFactory5",
    "IDXGISwapChain3",
};

}  // namespace

int main() {
    // ---- 1. Counts come straight from the generated arrays. ----
    const rottr::ComCoverage coverage = rottr::com_coverage();
    expect(coverage.interfaces == rottr::kComIfaceCount,
           "coverage interface count matches the generated interface enum");
    expect(coverage.methods == rottr::kComMethodCount,
           "coverage method count matches the generated method table");
    expect(coverage.iids == rottr::kComIfaceIidCount,
           "coverage IID count matches the generated IID table");
    expect(coverage.methodsWithoutThunk == 0,
           "every generated method has a Win64 thunk");
    expect(coverage.methodsWithoutHostThunk == 0,
           "every generated method has a host-to-guest thunk");
    // ID3DInclude is a callback interface and has no IID in the SDK headers.
    expect(coverage.interfacesWithoutIid == 1,
           "only ID3DInclude lacks an IID");
    expect(coverage.firstInterfaceWithoutIid == "ID3DInclude",
           "the interface without an IID is ID3DInclude");

    // ---- 2. Vtable layout: slots are 0..N-1, each method once. ----
    std::vector<std::vector<const char*>> slotNames(coverage.interfaces);
    std::vector<std::vector<uint32_t>> slotMethods(coverage.interfaces);
    for (size_t i = 0; i < rottr::kComMethodCount; ++i) {
        const rottr::ComMethodMeta& method = rottr::kComMethodTable[i];
        uint32_t ifaceId = 0;
        expect(ifaceIdForName(method.iface, ifaceId),
               "every method names a generated interface");
        if (ifaceId >= coverage.interfaces) continue;
        std::vector<const char*>& names = slotNames[ifaceId];
        std::vector<uint32_t>& methods = slotMethods[ifaceId];
        if (method.slot >= names.size()) {
            names.resize(method.slot + 1, nullptr);
            methods.resize(method.slot + 1, 0xffffffffu);
        }
        expect(names[method.slot] == nullptr,
               "no two methods share an interface slot");
        names[method.slot] = method.name;
        methods[method.slot] = static_cast<uint32_t>(i);
        expect(rottr::kComThunkTable[i] != nullptr,
               "Win64 thunk is present for every method");
        expect(rottr::kComHostThunkTable[i] != nullptr,
               "host thunk is present for every method");
    }
    for (uint32_t ifaceId = 0; ifaceId < coverage.interfaces; ++ifaceId) {
        const std::vector<const char*>& names = slotNames[ifaceId];
        expect(!names.empty(), "every interface has at least one method");
        for (size_t slot = 0; slot < names.size(); ++slot)
            expect(names[slot] != nullptr,
                   "every vtable slot below the method count is filled");
    }

    // Interface names are unique, so an IID resolves to one interface.
    for (uint32_t a = 0; a < coverage.interfaces; ++a) {
        for (uint32_t b = a + 1; b < coverage.interfaces; ++b) {
            expect(std::strcmp(rottr::kComIfaceNames[a],
                               rottr::kComIfaceNames[b]) != 0,
                   "interface names are unique");
        }
    }

    // ---- 3. Every interface but ID3DInclude has an IID. ----
    rottr_guest_mem* mem = rottr_guest_default_mem();
    const uintptr_t base = reinterpret_cast<uintptr_t>(rottr_guest_base(mem));
    const uintptr_t iidAddress = base + 0x200000;
    expect(rottr_guest_commit_pages(mem, iidAddress, 0x1000) == 0,
           "guest page for the IID fixtures is committed");
    expect(rottr_guest_protect_pages(mem, iidAddress, 0x1000,
                                     ROTTR_MEM_READ | ROTTR_MEM_WRITE) == 0,
           "guest page for the IID fixtures is writable");

    for (uint32_t ifaceId = 0; ifaceId < coverage.interfaces; ++ifaceId) {
        const char* name = rottr::kComIfaceNames[ifaceId];
        uint8_t iid[16] = {};
        const bool hasIid = rottr::com_coverage_iid(ifaceId, iid);
        if (std::strcmp(name, "ID3DInclude") == 0) {
            expect(!hasIid, "ID3DInclude reports no IID");
            continue;
        }
        expect(hasIid, "every dispatchable interface has an IID");
        if (!hasIid) continue;

        std::memcpy(reinterpret_cast<void*>(iidAddress), iid, sizeof(iid));
        const uint32_t resolved =
            rottr::com_proxy_iface_id_from_iid(iidAddress);
        expect(resolved == ifaceId,
               "the guest IID resolves back to its interface id");
    }
    // A GUID no interface claims must not resolve to one.
    uint8_t unknownIid[16] = {0xde, 0xad, 0xbe, 0xef};
    std::memcpy(reinterpret_cast<void*>(iidAddress), unknownIid,
                sizeof(unknownIid));
    expect(rottr::com_proxy_iface_id_from_iid(iidAddress) == 0xffffffffu,
           "an unknown IID does not resolve");

    // ---- 4. The interfaces the game references are all covered. ----
    for (const char* name : kGameReferencedInterfaces) {
        uint32_t ifaceId = 0;
        if (!expect(ifaceIdForName(name, ifaceId),
                    "a game-referenced interface is generated")) {
            continue;
        }
        uint8_t iid[16] = {};
        expect(rottr::com_coverage_iid(ifaceId, iid),
               "a game-referenced interface has an IID");
        expect(!slotNames[ifaceId].empty(),
               "a game-referenced interface has methods");
    }

    // ---- 5. The boot-report text carries the counts and the one gap. ----
    char expected[96];
    const std::string summary = rottr::com_coverage_summary();
    std::snprintf(expected, sizeof(expected), "%u interfaces",
                  coverage.interfaces);
    expect(summary.find(expected) != std::string::npos,
           "summary reports the interface count");
    std::snprintf(expected, sizeof(expected), "%u methods", coverage.methods);
    expect(summary.find(expected) != std::string::npos,
           "summary reports the method count");
    expect(summary.find("ID3DInclude") != std::string::npos,
           "summary names the interface without an IID");
    const std::string json = rottr::com_coverage_json();
    std::snprintf(expected, sizeof(expected), "\"interfaces\":%u",
                  coverage.interfaces);
    expect(json.find(expected) != std::string::npos,
           "JSON reports the interface count");
    expect(json.find("\"interfaces_without_iid\":[\"ID3DInclude\"]") !=
               std::string::npos,
           "JSON lists the interface without an IID");

    if (g_failures != 0) {
        std::fprintf(stderr, "s35_interface_coverage: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("s35_interface_coverage: %u interfaces, %u methods, %u IIDs\n",
                coverage.interfaces, coverage.methods, coverage.iids);
    return 0;
}
