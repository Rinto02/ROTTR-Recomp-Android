// Roadmap step 14: Load guest DLLs with dependencies and reference counts.
// Pass: your EXE calls your DLL; a dependency cycle does not hang.
#include "rottr/boot_report.h"
#include "rottr/pe_loader.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include "pe_fixture.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

using namespace pe_fixture;

namespace rottr {
extern "C" uint64_t host_K32EnumProcessModules(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_K32GetModuleBaseNameA(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_K32GetModuleFileNameExA(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_K32GetModuleInformation(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_K32GetProcessMemoryInfo(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_CreateToolhelp32Snapshot(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_Process32FirstW(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_Process32NextW(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_CloseHandle(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetLastError(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t);
}  // namespace rottr

// .text at RVA 0x1000/rawOffset 0x200, .idata at RVA 0x2000/rawOffset 0x400
// File offset for .idata RVA r: 0x400 + (r - 0x2000)

static void addSingleExport(Builder& builder, uint32_t directoryRva,
                            size_t rawOffset, uint32_t functionRva,
                            const char* functionName) {
    put<uint32_t>(builder.file, rawOffset + 16U, 1U);
    put<uint32_t>(builder.file, rawOffset + 20U, 1U);
    put<uint32_t>(builder.file, rawOffset + 24U, 1U);
    put<uint32_t>(builder.file, rawOffset + 28U, directoryRva + 0x100U);
    put<uint32_t>(builder.file, rawOffset + 32U, directoryRva + 0x120U);
    put<uint32_t>(builder.file, rawOffset + 36U, directoryRva + 0x140U);
    put<uint32_t>(builder.file, rawOffset + 0x100U, functionRva);
    put<uint32_t>(builder.file, rawOffset + 0x120U, directoryRva + 0x160U);
    put<uint16_t>(builder.file, rawOffset + 0x140U, 0U);
    text(builder.file, rawOffset + 0x160U, functionName);
    builder.directory(0, directoryRva, 0x400U);
}

static std::vector<uint8_t> buildForwarderDll(const char* exportName,
                                              const char* forwarder) {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".edata", 0x2000, 0x800, 0x600, 0x800, 0x40000040U);
    addSingleExport(builder, 0x2000U, 0x600U, 0x2180U, exportName);
    text(builder.file, 0x780U, forwarder);
    return builder.build();
}

// Build "base.dll" exporting "BaseFunc" at RVA 0x1000.
static std::vector<uint8_t> buildBaseDll() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".edata", 0x2000, 0x800, 0x600, 0x400, 0x40000040U);
    builder.raw(0x200, {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3});
    addSingleExport(builder, 0x2000U, 0x600U, 0x1000U, "BaseFunc");
    return builder.build();
}

// A provider module for the C runtime: exports one named function.
static std::vector<uint8_t> buildCrtProviderDll(const char* exportName) {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".edata", 0x2000, 0x800, 0x600, 0x400, 0x40000040U);
    builder.raw(0x200, {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3});
    addSingleExport(builder, 0x2000U, 0x600U, 0x1000U, exportName);
    return builder.build();
}

static std::vector<uint8_t> buildRejectingDll() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.raw(0x200, {0x31, 0xc0, 0xc3});
    return builder.build();
}

static std::vector<uint8_t> buildTrackingDll(uint64_t counterAddress) {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.raw(0x200, {
            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,
            0xFF, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3});
    put<uint64_t>(builder.file, 0x202U, counterAddress);
    return builder.build();
}

static std::vector<uint8_t> buildDynamicallyLoadedDll() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.raw(0x200, {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3});
    return builder.build();
}

// Build "dep.dll" importing "BaseFunc" from base.dll.
static std::vector<uint8_t> buildDepDll(const char* importedDll = "BaSe.DlL") {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".idata", 0x2000, 0x800, 0x400, 0x800, 0xc0000040U);
    builder.section(".edata", 0x3000, 0x400, 0xc00, 0x400, 0x40000040U);
    // Call BaseFunc through the IAT, then return its result to the caller.
    builder.raw(0x200, {0xff, 0x15, 0xfa, 0x12, 0x00, 0x00, 0xc3});
    // Import descriptor at RVA 0x2000 (file offset 0x400)
    put<uint32_t>(builder.file, 0x400, 0x2100U);   // lookup table RVA
    put<uint32_t>(builder.file, 0x40c, 0x2200U);   // DLL name RVA
    put<uint32_t>(builder.file, 0x410, 0x2300U);   // IAT RVA
    text(builder.file, 0x600, importedDll);         // DLL name at RVA 0x2200
    put<uint64_t>(builder.file, 0x500, 0x2400U);   // by-name thunk at RVA 0x2100
    put<uint64_t>(builder.file, 0x508, 0ULL);      // end of lookup table
    put<uint16_t>(builder.file, 0x800, 0U);        // hint at RVA 0x2400
    text(builder.file, 0x802, "BaseFunc");         // name at RVA 0x2402
    put<uint64_t>(builder.file, 0x700, 0ULL);      // IAT slot at RVA 0x2300
    builder.directory(1, 0x2000, 20);
    addSingleExport(builder, 0x3000U, 0xc00U, 0x1000U, "DepFunc");
    return builder.build();
}

static std::vector<uint8_t> buildCallingExe() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".idata", 0x2000, 0x800, 0x400, 0x800, 0xc0000040U);
    // call qword ptr [rip + 0x12fa] (the DepFunc IAT slot), then stop.
    builder.raw(0x200, {0xff, 0x15, 0xfa, 0x12, 0x00, 0x00, 0xf4});
    put<uint32_t>(builder.file, 0x400, 0x2100U);
    put<uint32_t>(builder.file, 0x40c, 0x2200U);
    put<uint32_t>(builder.file, 0x410, 0x2300U);
    text(builder.file, 0x600, "dep.dll");
    put<uint64_t>(builder.file, 0x500, 0x2400U);
    put<uint64_t>(builder.file, 0x508, 0ULL);
    put<uint16_t>(builder.file, 0x800, 0U);
    text(builder.file, 0x802, "DepFunc");
    put<uint64_t>(builder.file, 0x700, 0ULL);
    builder.directory(1, 0x2000U, 20U);
    return builder.build();
}

// Build "cyc_a.dll" importing "FuncB" from cyc_b.dll.
static std::vector<uint8_t> buildCycADll() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".idata", 0x2000, 0x800, 0x400, 0x800, 0xc0000040U);
    builder.section(".edata", 0x3000, 0x400, 0xc00, 0x400, 0x40000040U);
    put<uint32_t>(builder.file, 0x400, 0x2100U);
    put<uint32_t>(builder.file, 0x40c, 0x2200U);
    put<uint32_t>(builder.file, 0x410, 0x2300U);
    text(builder.file, 0x600, "cyc_b.dll");
    put<uint64_t>(builder.file, 0x500, 0x2400U);
    put<uint64_t>(builder.file, 0x508, 0ULL);
    put<uint16_t>(builder.file, 0x800, 0U);
    text(builder.file, 0x802, "FuncB");
    put<uint64_t>(builder.file, 0x700, 0ULL);
    builder.directory(1, 0x2000, 20);
    addSingleExport(builder, 0x3000U, 0xc00U, 0x1000U, "FuncA");
    return builder.build();
}

// Build "cyc_b.dll" importing "FuncA" from cyc_a.dll.
static std::vector<uint8_t> buildCycBDll() {
    Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x400, 0x200, 0x400, 0x60000020U);
    builder.section(".idata", 0x2000, 0x800, 0x400, 0x800, 0xc0000040U);
    builder.section(".edata", 0x3000, 0x400, 0xc00, 0x400, 0x40000040U);
    put<uint32_t>(builder.file, 0x400, 0x2100U);
    put<uint32_t>(builder.file, 0x40c, 0x2200U);
    put<uint32_t>(builder.file, 0x410, 0x2300U);
    text(builder.file, 0x600, "cyc_a.dll");
    put<uint64_t>(builder.file, 0x500, 0x2400U);
    put<uint64_t>(builder.file, 0x508, 0ULL);
    put<uint16_t>(builder.file, 0x800, 0U);
    text(builder.file, 0x802, "FuncA");
    put<uint64_t>(builder.file, 0x700, 0ULL);
    builder.directory(1, 0x2000, 20);
    addSingleExport(builder, 0x3000U, 0xc00U, 0x1000U, "FuncB");
    return builder.build();
}


// A DLL that imports through an API-set name (api-ms-win-crt-*) depends on the
// module that implements it. ucrtbase.dll must therefore run DllMain first;
// the dependent reads CRT state that only ucrtbase's start-up creates.
static bool testApiSetInitializationOrder() {
    rottr_guest_mem* memory = rottr_guest_reserve(32ULL << 20U);
    if (!expect(memory != nullptr, "api-set order: guest reserve")) return false;
    rottr::PeModuleRegistry registry(memory);
    const std::vector<uint8_t> dependent =
            buildDepDll("api-ms-win-crt-runtime-l1-1-0.dll");
    const std::vector<uint8_t> ucrt = buildBaseDll();
    registry.setFileOpener([&](const std::string& name,
                               std::vector<uint8_t>& bytes) -> bool {
        if (name == "dependent.dll") { bytes = dependent; return true; }
        if (name == "ucrtbase.dll") { bytes = ucrt; return true; }
        return false;
    });
    std::string error;
    rottr::PeImage* dep = registry.loadModule("dependent.dll", &error);
    rottr::PeImage* crt = registry.findModule("ucrtbase.dll");
    if (!expect(dep != nullptr && crt != nullptr,
                "api-set order: dependent and ucrtbase must both load")) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return false;
    }
    size_t depIdx = 99, crtIdx = 99, i = 0;
    for (rottr::PeImage* image : registry.initializationOrder()) {
        if (image == dep) depIdx = i;
        if (image == crt) crtIdx = i;
        ++i;
    }
    return expect(crtIdx < depIdx,
                  "ucrtbase.dll must initialize before a DLL importing api-ms-win-crt-*");
}

int main() {
    if (!testApiSetInitializationOrder()) return 1;
    rottr_guest_mem* memory = rottr_guest_reserve(32ULL << 20U);
    if (!expect(memory != nullptr, "guest reserve")) return 1;

    rottr::PeModuleRegistry registry(memory);

    std::vector<uint8_t> baseDll = buildBaseDll();
    std::vector<uint8_t> rejectingDll = buildRejectingDll();
    std::vector<uint8_t> dynamicallyLoadedDll = buildDynamicallyLoadedDll();
    std::vector<uint8_t> depDll = buildDepDll();
    std::vector<uint8_t> cycADll = buildCycADll();
    std::vector<uint8_t> cycBDll = buildCycBDll();
    std::vector<uint8_t> forwardA = buildForwarderDll("FuncA", "forward_b.FuncB");
    std::vector<uint8_t> forwardB = buildForwarderDll("FuncB", "forward_a.FuncA");
    std::vector<uint8_t> malformedForwarder =
            buildForwarderDll("BadOrdinal", "base.#65536");
    std::vector<uint8_t> ucrtDll = buildCrtProviderDll("printf");
    size_t missingModuleOpenAttempts = 0;
    size_t crtProviderOpenAttempts = 0;
    registry.setFileOpener([&](const std::string& name,
                               std::vector<uint8_t>& bytes) -> bool {
        if (name == "base.dll") { bytes = baseDll; return true; }
        if (name == "reject.dll") { bytes = rejectingDll; return true; }
        if (name == "dynamic.dll") { bytes = dynamicallyLoadedDll; return true; }
        if (name == "dep.dll") { bytes = depDll; return true; }
        if (name == "cyc_a.dll") { bytes = cycADll; return true; }
        if (name == "cyc_b.dll") { bytes = cycBDll; return true; }
        if (name == "forward_a.dll") { bytes = forwardA; return true; }
        if (name == "forward_b.dll") { bytes = forwardB; return true; }
        if (name == "malformed_forwarder.dll") {
            bytes = malformedForwarder;
            return true;
        }
        if (name == "ucrtbase.dll") {
            ++crtProviderOpenAttempts;
            bytes = ucrtDll;
            return true;
        }
        if (name == "not-present.dll") ++missingModuleOpenAttempts;
        return false;
    });

    // ---- Step 14a: Load dep.dll and its mixed-case dependency ----
    std::string error;
    rottr::PeImage* dep = registry.loadModule("dep.dll", &error);
    if (!expect(dep != nullptr, "dep.dll must load")) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return 1;
    }
    rottr::PeImage* base = registry.findModule("base.dll");
    if (!expect(base != nullptr, "mixed-case base.dll dependency must load"))
        return 1;
    if (!expect(registry.refCount("base.dll") == 1,
                "base.dll must be referenced by dep.dll"))
        return 1;
    if (!expect(registry.loadModule("BASE.DLL", &error) == base,
                "case-insensitive explicit load must reuse base.dll"))
        return 1;
    if (!expect(registry.refCount("base.dll") == 2,
                "base.dll reference count must include explicit and dependent loads"))
        return 1;
    const rottr::PeImportRequest missingModuleRequest{
            "not-present.dll", "MissingFunc", 0, false, 0};
    uint64_t missingModuleAddress = 0;
    if (!expect(!registry.resolveImport(missingModuleRequest,
                                        missingModuleAddress),
                "missing dependency import must remain unresolved") ||
        !expect(!registry.resolveImport(missingModuleRequest,
                                        missingModuleAddress),
                "repeated missing dependency import must remain unresolved") ||
        !expect(missingModuleOpenAttempts == 1,
                "missing DLL must be queried from storage only once"))
        return 1;
    if (!expect(registry.findModule("base.dll") != nullptr,
                "base.dll must be findable"))
        return 1;
    if (!expect(dep->missingImports().empty(),
                "dep.dll must resolve BaseFunc instead of installing an import trap"))
        return 1;

    // ---- Step 14c: Dependency cycle does not hang ----
    rottr::PeImage* cycA = registry.loadModule("cyc_a.dll", &error);
    if (!expect(cycA != nullptr, "cyc_a.dll must load despite cycle")) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return 1;
    }
    if (!expect(cycA->missingImports().empty(),
                "cyc_a.dll must resolve FuncB across the cycle"))
        return 1;
    rottr::PeImage* cycB = registry.loadModule("cyc_b.dll", &error);
    if (!expect(cycB != nullptr, "cyc_b.dll must load despite cycle")) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return 1;
    }
    if (!expect(cycB->missingImports().empty(),
                "cyc_b.dll must resolve FuncA across the cycle"))
        return 1;

    // Export-forwarder cycles and malformed forwarded ordinals must fail cleanly.
    uint64_t forwardedAddress = 0;
    rottr::PeImportRequest forwardRequest{
            "forward_a.dll", "FuncA", 0, false, 0};
    if (!expect(!registry.resolveImport(forwardRequest, forwardedAddress),
                "cyclic export forwarders must terminate as unresolved")) {
        return 1;
    }
    rottr::PeImportRequest malformedRequest{
            "malformed_forwarder.dll", "BadOrdinal", 0, false, 0};
    if (!expect(!registry.resolveImport(malformedRequest, forwardedAddress),
                "out-of-range forwarded ordinals must fail without throwing")) {
        return 1;
    }

    // ---- Boot step 2: api-ms-win-crt-* imports resolve through ucrtbase.dll ----
    // ROTTR.exe imports ~280 CRTs through api-set contract names. The app-local
    // provider must be loaded once under its canonical name, not once per
    // contract, and its export address must win over the UD2 trap.
    uint64_t crtAddress = 0;
    rottr::PeImportRequest crtPrintf{
            "api-ms-win-crt-stdio-l1-1-0.dll", "printf", 0, false, 0};
    if (!expect(registry.resolveImport(crtPrintf, crtAddress) && crtAddress != 0,
                "api-ms-win-crt-stdio printf must resolve from ucrtbase.dll"))
        return 1;
    if (!expect(crtProviderOpenAttempts == 1,
                "ucrtbase.dll must be loaded exactly once"))
        return 1;
    rottr::PeImportRequest crtMissing{
            "api-ms-win-crt-heap-l1-1-0.dll", "NotInThisProvider", 0, false, 0};
    uint64_t crtMissingAddress = 0;
    if (!expect(!registry.resolveImport(crtMissing, crtMissingAddress),
                "unknown ucrtbase export must stay unresolved"))
        return 1;
    if (!expect(crtProviderOpenAttempts == 1,
                "a second CRT contract must reuse the loaded ucrtbase.dll"))
        return 1;

    // ---- Step 14d: Execute an EXE call through its DLL import ----
    std::vector<uint8_t> callingExe = buildCallingExe();
    auto exe = std::make_unique<rottr::PeImage>();
    rottr::PeLoadOptions exeOptions;
    exeOptions.importResolver = [&registry](const rottr::PeImportRequest& request,
                                             uint64_t& address) {
        return registry.resolveImport(request, address);
    };
    const rottr::PeLoadError exeStatus = exe->load(
            memory, callingExe.data(), callingExe.size(), exeOptions);
    if (!expect(exeStatus == rottr::PeLoadError::None,
                "calling EXE must load")) {
        std::fprintf(stderr, "  %s\n", rottr::describePeLoadError(exeStatus));
        return 1;
    }
    if (!expect(exe->missingImports().empty(),
                "calling EXE must resolve DepFunc"))
        return 1;
    rottr::PeImage* mainImage = registry.addImage(std::move(exe), "main.exe");
    if (!expect(mainImage != nullptr, "main EXE must register"))
        return 1;
    const std::vector<rottr::PeImage*> dependencyOrder =
            registry.initializationOrder();
    const auto depOrder = std::find(dependencyOrder.begin(),
                                    dependencyOrder.end(), dep);
    const auto mainOrder = std::find(dependencyOrder.begin(),
                                     dependencyOrder.end(), mainImage);
    if (!expect(depOrder != dependencyOrder.end() &&
                        mainOrder != dependencyOrder.end() &&
                        depOrder < mainOrder,
                "main EXE initialization must follow its imported DLLs"))
        return 1;

    const uintptr_t guestBase = reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    constexpr size_t guestSize = 32ULL << 20U;
    rottr_mem_result guestRegion{};
    if (!expect(rottr_guest_translate(memory, guestBase, guestSize, &guestRegion) == 1,
                "guest region must translate"))
        return 1;
    if (!expect(rottr_guest_commit_pages(memory, guestBase + 0xff000U,
                                          ROTTR_GUEST_PAGE_SIZE) == 0,
                "guest stack page must commit"))
        return 1;
    rottr::X64GuestMemory guest{
            guestBase, static_cast<uint8_t*>(guestRegion.host), guestSize, true, true};

    // LoadLibrary/GetProcAddress must resolve guest DLL exports through the
    // active process registry, not only host-implemented Windows modules.
    const uint64_t apiStack = guestBase + 0xff800U;
    const uint64_t narrowName = guestBase + 0xff100U;
    const uint64_t exportName = guestBase + 0xff120U;
    const uint64_t wideName = guestBase + 0xff180U;
    const char moduleName[] = "dep.dll";
    const char functionName[] = "BaseFunc";
    const uint16_t wideModuleName[] = {
            'd', 'y', 'n', 'a', 'm', 'i', 'c', '.', 'd', 'l', 'l', 0};
    if (!expect(rottr_guest_write(memory, narrowName, moduleName,
                                  sizeof(moduleName)) == 0,
                "write dynamic DLL name") ||
        !expect(rottr_guest_write(memory, exportName, functionName,
                                  sizeof(functionName)) == 0,
                "write dynamic export name") ||
        !expect(rottr_guest_write(memory, wideName, wideModuleName,
                                  sizeof(wideModuleName)) == 0,
                "write wide dynamic DLL name"))
        return 1;

    const uint64_t loadLibraryA = rottr::resolveHostExport(
            "kernel32.dll", "LoadLibraryA", 0, false);
    const uint64_t loadLibraryW = rottr::resolveHostExport(
            "kernel32.dll", "LoadLibraryW", 0, false);
    const uint64_t loadLibraryExW = rottr::resolveHostExport(
            "kernel32.dll", "LoadLibraryExW", 0, false);
    const uint64_t getModuleHandleA = rottr::resolveHostExport(
            "kernel32.dll", "GetModuleHandleA", 0, false);
    const uint64_t getModuleHandleW = rottr::resolveHostExport(
            "kernel32.dll", "GetModuleHandleW", 0, false);
    const uint64_t getProcAddress = rottr::resolveHostExport(
            "kernel32.dll", "GetProcAddress", 0, false);
    const uint64_t getLastError = rottr::resolveHostExport(
            "kernel32.dll", "GetLastError", 0, false);
    if (!expect(loadLibraryA != 0 && loadLibraryW != 0 &&
                        loadLibraryExW != 0 &&
                        getModuleHandleA != 0 && getModuleHandleW != 0 &&
                        getProcAddress != 0 && getLastError != 0,
                "dynamic module APIs must be registered"))
        return 1;

    rottr::setGuestModuleRegistry(&registry);
    {
        std::array<uint64_t, 1> partialModuleBases{};
        uint32_t neededBytes = 0;
        if (!expect(rottr::host_K32EnumProcessModules(
                            static_cast<uint64_t>(-1),
                            reinterpret_cast<uint64_t>(
                                    partialModuleBases.data()),
                            sizeof(partialModuleBases),
                            reinterpret_cast<uint64_t>(&neededBytes),
                            0, 0, 0, 0) == 0,
                    "module enumeration rejects an undersized buffer") ||
            !expect(neededBytes >= 3 * sizeof(uint64_t),
                    "undersized enumeration still reports the required size") ||
            !expect(rottr::host_GetLastError(
                            0, 0, 0, 0, 0, 0, 0, 0) == 122,
                    "undersized enumeration reports insufficient buffer"))
            return 1;

        std::array<uint64_t, 16> moduleBases{};
        neededBytes = 0;
        if (!expect(rottr::host_K32EnumProcessModules(
                            static_cast<uint64_t>(-1),
                            reinterpret_cast<uint64_t>(moduleBases.data()),
                            sizeof(moduleBases),
                            reinterpret_cast<uint64_t>(&neededBytes),
                            0, 0, 0, 0) == 1,
                    "enumerate the loaded process modules") ||
            !expect(neededBytes >= 3 * sizeof(uint64_t),
                    "module enumeration reports all loaded modules") ||
            !expect(moduleBases[0] == registry.mainModule()->base(),
                    "module enumeration places the main image first"))
            return 1;

        char moduleName[32]{};
        if (!expect(rottr::host_K32GetModuleBaseNameA(
                            static_cast<uint64_t>(-1), base->base(),
                            reinterpret_cast<uint64_t>(moduleName),
                            sizeof(moduleName), 0, 0, 0, 0) == 8,
                    "get a module base name") ||
            !expect(std::strcmp(moduleName, "base.dll") == 0,
                    "module base name is exact"))
            return 1;

        char modulePath[32]{};
        if (!expect(rottr::host_K32GetModuleFileNameExA(
                            static_cast<uint64_t>(-1), base->base(),
                            reinterpret_cast<uint64_t>(modulePath),
                            sizeof(modulePath), 0, 0, 0, 0) == 8,
                    "get a module path") ||
            !expect(std::strcmp(modulePath, "base.dll") == 0,
                    "module path matches the loaded module name"))
            return 1;

        std::array<uint8_t, 24> moduleInfo{};
        uint64_t reportedBase = 0;
        uint32_t reportedSize = 0;
        if (!expect(rottr::host_K32GetModuleInformation(
                            static_cast<uint64_t>(-1), base->base(),
                            reinterpret_cast<uint64_t>(moduleInfo.data()),
                            moduleInfo.size(), 0, 0, 0, 0) == 1,
                    "query module information"))
            return 1;
        std::memcpy(&reportedBase, moduleInfo.data(), sizeof(reportedBase));
        std::memcpy(&reportedSize, moduleInfo.data() + 8,
                    sizeof(reportedSize));
        if (!expect(reportedBase == base->base() &&
                            reportedSize == base->imageSize(),
                    "module information includes the mapped base and image size"))
            return 1;

        alignas(8) std::array<uint8_t, 80> processMemory{};
        const uint32_t processMemorySize =
                static_cast<uint32_t>(processMemory.size());
        std::memcpy(processMemory.data(), &processMemorySize,
                    sizeof(processMemorySize));
        if (!expect(rottr::host_K32GetProcessMemoryInfo(
                            static_cast<uint64_t>(-1),
                            reinterpret_cast<uint64_t>(processMemory.data()),
                            processMemory.size(), 0, 0, 0, 0, 0) == 1,
                    "query current-process memory counters"))
            return 1;
        uint64_t workingSet = 0;
        uint64_t privateUsage = 0;
        std::memcpy(&workingSet, processMemory.data() + 16,
                    sizeof(workingSet));
        std::memcpy(&privateUsage, processMemory.data() + 72,
                    sizeof(privateUsage));
        if (!expect(workingSet != 0 && privateUsage != 0,
                    "memory counters report resident and private usage"))
            return 1;

        const uint64_t snapshot = rottr::host_CreateToolhelp32Snapshot(
                0x2, 0, 0, 0, 0, 0, 0, 0);
        if (!expect(snapshot != static_cast<uint64_t>(-1),
                    "create a process snapshot"))
            return 1;
        alignas(8) std::array<uint8_t, 568> processEntry{};
        const uint32_t processEntrySize =
                static_cast<uint32_t>(processEntry.size());
        std::memcpy(processEntry.data(), &processEntrySize,
                    sizeof(processEntrySize));
        if (!expect(rottr::host_Process32FirstW(
                            snapshot,
                            reinterpret_cast<uint64_t>(processEntry.data()),
                            0, 0, 0, 0, 0, 0) == 1,
                    "read the first process snapshot entry"))
            return 1;
        uint32_t processId = 0;
        std::memcpy(&processId, processEntry.data() + 8,
                    sizeof(processId));
        const auto* processName = reinterpret_cast<const char16_t*>(
                processEntry.data() + 44);
        if (!expect(processId != 0 &&
                            std::u16string(processName) == u"main.exe",
                    "process entry has the current PID and image name") ||
            !expect(rottr::host_Process32NextW(
                            snapshot,
                            reinterpret_cast<uint64_t>(processEntry.data()),
                            0, 0, 0, 0, 0, 0) == 0,
                    "process enumeration ends after the current process") ||
            !expect(rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 18,
                    "process enumeration reports no more files") ||
            !expect(rottr::host_CloseHandle(
                            snapshot, 0, 0, 0, 0, 0, 0, 0) == 1,
                    "close the process snapshot"))
            return 1;
    }

    rottr_cpu apiCpu{};
    apiCpu.gpr[1] = narrowName;
    apiCpu.gpr[4] = apiStack;
    uint64_t loadedBase = 0;
    if (!expect(rottr::callHostProc(loadLibraryA, apiCpu, guest, loadedBase),
                "call LoadLibraryA host bridge") ||
        !expect(loadedBase == dep->base(),
                "LoadLibraryA must return the mapped guest module base"))
        return 1;

    apiCpu.gpr[1] = base->base();
    apiCpu.gpr[2] = exportName;
    uint64_t loadedExport = 0;
    if (!expect(rottr::callHostProc(getProcAddress, apiCpu, guest, loadedExport),
                "call GetProcAddress host bridge"))
        return 1;
    rottr::PeExport baseFunction;
    if (!expect(base->findExport("BaseFunc", baseFunction) &&
                        loadedExport == baseFunction.address,
                "GetProcAddress must resolve a loaded guest DLL export"))
        return 1;

    uint64_t lastError = 0;
    const char missingExportName[] = "MissingFunc";
    const uint64_t missingExportAddress = guestBase + 0xff140U;
    if (!expect(rottr_guest_write(memory, missingExportAddress,
                                  missingExportName,
                                  sizeof(missingExportName)) == 0,
                "write missing export name"))
        return 1;
    const char* testRoot = std::getenv("ROTTR_TEST_TMP");
    const std::string reportDirectory =
            std::string(testRoot == nullptr ? "/tmp" : testRoot) +
            "/rottr_getprocaddr_report";
    std::error_code reportError;
    std::filesystem::create_directories(reportDirectory, reportError);
    if (!expect(!reportError, "create GetProcAddress report directory"))
        return 1;
    {
        rottr::BootReportSession reportSession(reportDirectory);
        if (!expect(reportSession.ready(), reportSession.error().c_str()))
            return 1;
        apiCpu.gpr[1] = base->base();
        apiCpu.gpr[2] = missingExportAddress;
        uint64_t missingExport = 1;
        if (!expect(rottr::callHostProc(getProcAddress, apiCpu, guest,
                                        missingExport) &&
                            missingExport == 0,
                    "GetProcAddress must fail for a missing named export"))
            return 1;
        if (!expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                            lastError == 127,
                    "missing guest export must report ERROR_PROC_NOT_FOUND"))
            return 1;
        rottr::BootReportData report;
        report.stopReason = "test";
        if (!expect(reportSession.finish(report),
                    "write GetProcAddress missing-export diagnostics"))
            return 1;
        std::ifstream reportFile(reportSession.reportPath());
        const std::string reportText{
                std::istreambuf_iterator<char>(reportFile),
                std::istreambuf_iterator<char>()};
        if (!expect(reportText.find("\"base.dll!MissingFunc\"") !=
                            std::string::npos,
                    "missing GetProcAddress export must log module and function"))
            return 1;
    }
    std::filesystem::remove_all(reportDirectory, reportError);
    if (!expect(!reportError, "remove GetProcAddress report directory"))
        return 1;

    apiCpu.gpr[1] = wideName;
    apiCpu.gpr[2] = 0;
    apiCpu.gpr[8] = 0x2;  // LOAD_LIBRARY_AS_DATAFILE
    uint64_t rejectedDataFile = 1;
    if (!expect(rottr::callHostProc(loadLibraryExW, apiCpu, guest,
                                    rejectedDataFile) &&
                        rejectedDataFile == 0,
                "unsupported datafile loading must fail without mapping code"))
        return 1;
    if (!expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                        lastError == 50,
                "datafile loading must report ERROR_NOT_SUPPORTED"))
        return 1;
    apiCpu.gpr[8] = 0x1;  // DONT_RESOLVE_DLL_REFERENCES
    uint64_t rejectedUnresolved = 1;
    if (!expect(rottr::callHostProc(loadLibraryExW, apiCpu, guest,
                                    rejectedUnresolved) &&
                        rejectedUnresolved == 0,
                "unresolved loading must not initialize a DLL as a normal load"))
        return 1;
    if (!expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                        lastError == 50 &&
                        registry.findModule("dynamic.dll") == nullptr,
                "unsupported load flags must leave the module unloaded"))
        return 1;
    apiCpu.gpr[8] = 0;
    apiCpu.gpr[2] = 1;
    uint64_t rejectedFileHandle = 1;
    if (!expect(rottr::callHostProc(loadLibraryExW, apiCpu, guest,
                                    rejectedFileHandle) &&
                        rejectedFileHandle == 0,
                "LoadLibraryExW must reject its reserved file handle"))
        return 1;
    if (!expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                        lastError == 87,
                "non-null LoadLibraryExW file handle must report invalid parameter"))
        return 1;
    const uint16_t missingModuleName[] = {
            'm', 'i', 's', 's', 'i', 'n', 'g', '.', 'd', 'l', 'l', 0};
    const uint64_t missingName = guestBase + 0xff240U;
    if (!expect(rottr_guest_write(memory, missingName, missingModuleName,
                                  sizeof(missingModuleName)) == 0,
                "write missing dynamic DLL name"))
        return 1;
    apiCpu.gpr[1] = missingName;
    apiCpu.gpr[2] = 0;
    uint64_t missingLoadedBase = 1;
    if (!expect(rottr::callHostProc(loadLibraryExW, apiCpu, guest,
                                    missingLoadedBase) &&
                        missingLoadedBase == 0,
                "LoadLibraryExW must fail when the module is missing") ||
        !expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                        lastError == 126,
                "missing LoadLibraryExW module must report ERROR_MOD_NOT_FOUND"))
        return 1;
    // The C runtime calls LoadLibraryExW(name, 0, LOAD_LIBRARY_SEARCH_SYSTEM32).
    // Search-only flags must not be rejected as unsupported (error 50).
    apiCpu.gpr[1] = missingName;
    apiCpu.gpr[2] = 0;
    apiCpu.gpr[8] = 0x800;
    uint64_t searchFlagResult = 1;
    if (!expect(rottr::callHostProc(loadLibraryExW, apiCpu, guest,
                                    searchFlagResult) &&
                        searchFlagResult == 0,
                "search-flag LoadLibraryExW of a missing module must fail") ||
        !expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                        lastError == 126,
                "LOAD_LIBRARY_SEARCH_SYSTEM32 must reach the normal lookup (126), not ERROR_NOT_SUPPORTED"))
        return 1;
    apiCpu.gpr[8] = 0;

    apiCpu.gpr[1] = wideName;
    uint64_t wideLoadedBase = 0;
    if (!expect(rottr::callHostProc(loadLibraryW, apiCpu, guest,
                                    wideLoadedBase),
                "call LoadLibraryW host bridge"))
        return 1;
    rottr::PeImage* dynamicImage = registry.findModule("dynamic.dll");
    if (!expect(dynamicImage != nullptr &&
                        wideLoadedBase == dynamicImage->base(),
                "LoadLibraryW must map a new guest DLL and run its DllMain"))
        return 1;
    apiCpu.gpr[1] = 0;
    uint64_t mainModuleBase = 0;
    if (!expect(rottr::callHostProc(getModuleHandleA, apiCpu, guest,
                                    mainModuleBase) &&
                        mainModuleBase == mainImage->base(),
                "GetModuleHandleA(NULL) must return the main image base") ||
        !expect(rottr::callHostProc(getModuleHandleW, apiCpu, guest,
                                    mainModuleBase) &&
                        mainModuleBase == mainImage->base(),
                "GetModuleHandleW(NULL) must return the main image base"))
        return 1;
    constexpr char rejectingModuleName[] = "reject.dll";
    const uint64_t rejectingName = guestBase + 0xff200U;
    if (!expect(rottr_guest_write(memory, rejectingName, rejectingModuleName,
                                  sizeof(rejectingModuleName)) == 0,
                "write DLL name for DllMain failure test"))
        return 1;
    apiCpu.gpr[1] = rejectingName;
    uint64_t rejectedModuleBase = 1;
    if (!expect(rottr::callHostProc(loadLibraryA, apiCpu, guest,
                                   rejectedModuleBase) &&
                        rejectedModuleBase == 0,
                "LoadLibraryA must fail when a dynamically loaded DllMain rejects attach"))
        return 1;
    if (!expect(rottr::callHostProc(getLastError, apiCpu, guest, lastError) &&
                        lastError == 1114,
                "failed dynamic DLL initialization must report ERROR_DLL_INIT_FAILED"))
        return 1;
    rottr::setGuestModuleRegistry(nullptr);

    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, mainImage->entryPoint(), guestBase + 0x100000U);
    const rottr::X64RunResult run = rottr::runX64Interpreter(cpu, guest, 32);
    if (!expect(run.reason == rottr::X64StopReason::Halted,
                "calling EXE must return from its DLL call and halt") ||
        !expect(cpu.gpr[0] == 42,
                "calling EXE must receive BaseFunc's result through DepFunc"))
        return 1;

    // ---- Step 14e: Initialization order ----
    std::vector<rottr::PeImage*> order = registry.initializationOrder();
    if (!expect(order.size() >= 3, "initialization order must include all modules"))
        return 1;
    for (const rottr::PeImage* image : order) {
        if (!expect(image->loaded(),
                    "failed dependency placeholders must not enter init order"))
            return 1;
    }
    size_t baseIdx = 0, depIdx = 0;
    for (size_t i = 0; i < order.size(); ++i) {
        if (order[i] == base) baseIdx = i;
        if (order[i] == dep) depIdx = i;
    }
    if (!expect(baseIdx < depIdx, "base.dll must initialize before dep.dll"))
        return 1;

    // ---- PEB loader data: all three circular module lists ----
    const std::vector<rottr::PeImage*> loadedModules = registry.loadedModules();
    if (!expect(!loadedModules.empty() && loadedModules.front() == mainImage,
                "PEB load order must put the main EXE first"))
        return 1;
    const size_t loaderDataSize = registry.pebLoaderDataSize();
    void* pebRegion = rottr_guest_reserve_region(memory, nullptr,
                                                  ROTTR_GUEST_PAGE_SIZE);
    void* loaderRegion = rottr_guest_reserve_region(memory, nullptr,
                                                     loaderDataSize);
    if (!expect(loaderDataSize >= 0x60U && pebRegion != nullptr &&
                        loaderRegion != nullptr,
                "reserve PEB and loader-data guest regions"))
        return 1;
    const auto commitRegion = [&](void* region, size_t size) {
        const size_t committed = (size + ROTTR_GUEST_PAGE_SIZE - 1U) &
                ~(static_cast<size_t>(ROTTR_GUEST_PAGE_SIZE) - 1U);
        return rottr_guest_commit_pages(
                       memory, reinterpret_cast<uintptr_t>(region),
                       committed) == 0;
    };
    if (!expect(commitRegion(pebRegion, ROTTR_GUEST_PAGE_SIZE) &&
                        commitRegion(loaderRegion, loaderDataSize),
                "commit PEB and loader-data guest regions"))
        return 1;
    const uint64_t pebAddress = reinterpret_cast<uintptr_t>(pebRegion);
    const uint64_t loaderAddress = reinterpret_cast<uintptr_t>(loaderRegion);
    if (!expect(registry.initializePebLoaderData(
                        pebAddress, loaderAddress, loaderDataSize),
                "initialize PEB loader data"))
        return 1;
    uint64_t pebLdrAddress = 0;
    uint32_t ldrLength = 0;
    uint8_t ldrInitialized = 0;
    if (!expect(rottr_guest_read(memory, pebAddress + 0x18U,
                                 &pebLdrAddress, sizeof(pebLdrAddress)) == 0 &&
                        pebLdrAddress == loaderAddress &&
                        rottr_guest_read(memory, loaderAddress,
                                         &ldrLength, sizeof(ldrLength)) == 0 &&
                        ldrLength == 0x58U &&
                        rottr_guest_read(memory, loaderAddress + 4U,
                                         &ldrInitialized,
                                         sizeof(ldrInitialized)) == 0 &&
                        ldrInitialized == 1U,
                "PEB.Ldr must reference initialized x64 PEB_LDR_DATA"))
        return 1;
    struct TestListEntry {
        uint64_t flink;
        uint64_t blink;
    };
    const auto readModuleList = [&](uint64_t headAddress, size_t linkOffset,
                                    std::vector<uint64_t>& bases) {
        TestListEntry head{};
        if (rottr_guest_read(memory, headAddress, &head, sizeof(head)) != 0)
            return false;
        uint64_t node = head.flink;
        uint64_t previous = headAddress;
        size_t count = 0;
        while (node != headAddress && count <= loadedModules.size()) {
            TestListEntry links{};
            if (node < linkOffset ||
                rottr_guest_read(memory, node, &links, sizeof(links)) != 0 ||
                links.blink != previous)
                return false;
            const uint64_t entryAddress = node - linkOffset;
            uint64_t imageBase = 0;
            uint32_t imageSize = 0;
            if (rottr_guest_read(memory, entryAddress + 0x30U,
                                 &imageBase, sizeof(imageBase)) != 0 ||
                rottr_guest_read(memory, entryAddress + 0x40U,
                                 &imageSize, sizeof(imageSize)) != 0 ||
                imageBase == 0 || imageSize == 0)
                return false;
            bases.push_back(imageBase);
            previous = node;
            node = links.flink;
            ++count;
        }
        return node == headAddress && count == loadedModules.size() &&
               head.blink == previous;
    };
    std::vector<uint64_t> loadBases;
    std::vector<uint64_t> memoryBases;
    std::vector<uint64_t> initializationBases;
    if (!expect(readModuleList(loaderAddress + 0x10U, 0x00U, loadBases) &&
                        readModuleList(loaderAddress + 0x20U, 0x10U, memoryBases) &&
                        readModuleList(loaderAddress + 0x30U, 0x20U,
                                       initializationBases),
                "PEB loader lists must be circular and contain every loaded module") ||
        !expect(!loadBases.empty() && loadBases.front() == mainImage->base(),
                "InLoadOrderModuleList must begin with the main EXE"))
        return 1;
    if (!expect(std::is_sorted(memoryBases.begin(), memoryBases.end()),
                "InMemoryOrderModuleList must be sorted by image base"))
        return 1;
    const auto baseInit = std::find(initializationBases.begin(),
                                    initializationBases.end(), base->base());
    const auto depInit = std::find(initializationBases.begin(),
                                   initializationBases.end(), dep->base());
    if (!expect(baseInit != initializationBases.end() &&
                        depInit != initializationBases.end() &&
                        baseInit < depInit,
                "InInitializationOrderModuleList must follow dependency order"))
        return 1;
    // S15: a module loaded after startup rebuilds the same block, so the lists
    // guest code walks stay complete.
    if (!expect(registry.refreshPebLoaderData(),
                "PEB loader lists must be rebuildable after startup"))
        return 1;
    std::vector<uint64_t> refreshedBases;
    if (!expect(readModuleList(loaderAddress + 0x10U, 0x00U, refreshedBases) &&
                        refreshedBases == loadBases,
                "a loader-list rebuild must publish the same module set"))
        return 1;
    rottr_guest_release_region(memory, loaderRegion, 0);
    rottr_guest_release_region(memory, pebRegion, 0);

    // ---- Process shutdown: reverse-order DLL_PROCESS_DETACH ----
    const uint64_t detachCounterAddress = guestBase + 0xff300U;
    const uint32_t zeroCounter = 0;
    if (!expect(rottr_guest_write(memory, detachCounterAddress, &zeroCounter,
                                  sizeof(zeroCounter)) == 0,
                "initialize DLL detach counter"))
        return 1;
    const std::vector<uint8_t> trackingDll = buildTrackingDll(detachCounterAddress);
    rottr::PeModuleRegistry lifecycleRegistry(memory);
    lifecycleRegistry.setFileOpener(
            [&](const std::string& name, std::vector<uint8_t>& bytes) {
                if (name != "tracking.dll") return false;
                bytes = trackingDll;
                return true;
            });
    rottr::PeImage* trackingImage =
            lifecycleRegistry.loadModule("tracking.dll", &error);
    if (!expect(trackingImage != nullptr, "load DLL lifecycle fixture"))
        return 1;
    Builder lifecycleExeBuilder(0x140000000ULL, 0x5000, 0x4000);
    lifecycleExeBuilder.entry(0x1000);
    lifecycleExeBuilder.section(".text", 0x1000, 0x400, 0x200, 0x400,
                                0x60000020U);
    lifecycleExeBuilder.raw(0x200, {0xF4});
    const std::vector<uint8_t> lifecycleExeBytes = lifecycleExeBuilder.build();
    auto lifecycleExe = std::make_unique<rottr::PeImage>();
    if (!expect(lifecycleExe->load(memory, lifecycleExeBytes.data(),
                                   lifecycleExeBytes.size()) ==
                        rottr::PeLoadError::None,
                "load lifecycle EXE fixture"))
        return 1;
    if (!expect(lifecycleRegistry.addImage(std::move(lifecycleExe),
                                            "lifecycle.exe") != nullptr,
                "register lifecycle EXE fixture"))
        return 1;
    rottr_cpu lifecycleCpu{};
    rottr_cpu_reset(&lifecycleCpu, 0, guestBase + 0xff800U);
    if (!expect(lifecycleRegistry.callEntryPoints(lifecycleCpu, guest),
                "run DLL_PROCESS_ATTACH before process shutdown"))
        return 1;
    uint32_t detachCount = 0;
    if (!expect(rottr_guest_read(memory, detachCounterAddress, &detachCount,
                                 sizeof(detachCount)) == 0 &&
                        detachCount == 1U,
                "DLL attach callback must update the lifecycle counter") ||
        !expect(lifecycleRegistry.detachEntryPoints(lifecycleCpu, guest),
                "run DLL_PROCESS_DETACH during process shutdown") ||
        !expect(rottr_guest_read(memory, detachCounterAddress, &detachCount,
                                 sizeof(detachCount)) == 0 &&
                        detachCount == 2U,
                "DLL detach callback must run exactly once"))
        return 1;

    // ---- S16: an unavailable ownership module is reported, never faked ----
    {
        std::string gateError;
        if (!expect(registry.loadModule("steam_api64.dll", &gateError) == nullptr,
                    "steam_api64.dll must not load without the real module"))
            return 1;
        const std::string line = rottr::ownershipGateLine();
        if (!expect(line.rfind("HG-1: ", 0) == 0 &&
                            line.find("steam_api64.dll") != std::string::npos,
                    "a missing ownership module must record the HG-1 line")) {
            std::fprintf(stderr, "  gate=\"%s\"\n", line.c_str());
            return 1;
        }
        if (!expect(!rottr::isOwnershipCheckModule("kernel32.dll") &&
                            rottr::isOwnershipCheckModule("EOSSDK-Win64-Shipping.dll"),
                    "only Steam/EOS modules are treated as ownership checks"))
            return 1;
    }

    std::printf("OK (modules=%zu base_refs=%d dep_refs=%d)\n",
                registry.moduleCount(), registry.refCount("base.dll"),
                registry.refCount("dep.dll"));
    rottr_guest_release(memory);
    return 0;
}
