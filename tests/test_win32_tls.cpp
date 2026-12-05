// Roadmap step 16: Set up static TLS and TLS callbacks.
// Pass: callback runs before entry; TLS variable has its initial value.
#include "rottr/pe_loader.h"
#include "rottr/x64_bridge.h"

#include "pe_fixture.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

using namespace pe_fixture;

// Build a DLL with a TLS directory and one TLS callback.
// Layout (file offset == RVA, single .text section):
//   RVA 0x1000: entry point = ret (c3)
//   RVA 0x2000: TLS callback:
//     mov dword ptr [rip + 0xff6], 0x42   ; write marker at RVA 0x3000
//     ret                                 ; c3
//   RVA 0x3000: TLS data (4 bytes, initial value 0x2a)
//   RVA 0x4000: TLS directory (48 bytes)
//   RVA 0x4030: TLS index DWORD (0)
//   RVA 0x4800: TLS callback array (16 bytes: callback RVA, 0)
static std::vector<uint8_t> buildTlsDll() {
    Builder builder(0x140000000ULL, 0x6000, 0x6000);
    builder.dll(true);
    builder.entry(0x1000);
    // rawOffset == rva so file offset == RVA, writable so TLS callback can store marker
    builder.section(".text", 0x1000, 0x5000, 0x1000, 0x5000, 0xC0000020U);

    // DllMain returns TRUE only after the TLS callback writes the marker.
    builder.raw(0x1000, {0x8b, 0x05, 0xfa, 0x1f, 0x00, 0x00,
                         0x83, 0xf8, 0x42, 0x75, 0x06,
                         0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3,
                         0x31, 0xc0, 0xc3});

    // TLS callback at RVA 0x2000 (file off 0x2000):
    //   C7 05 F6 0F 00 00 42 00 00 00   mov [rip+0xff6], 0x42  (target = RVA 0x3000)
    //   C3                              ret
    // RIP after mov = 0x200A; target = 0x200A + 0xff6 = 0x3000
    builder.raw(0x2000, {0xc7, 0x05, 0xf6, 0x0f, 0x00, 0x00,
                         0x42, 0x00, 0x00, 0x00, 0xc3});

    // TLS data at RVA 0x3000 (file off 0x3000): initial value 0x2a
    put<uint32_t>(builder.file, 0x3000, 0x2au);

    // TLS directory at RVA 0x4000 (file off 0x4000), 48 bytes:
    // Store preferred-base VAs and relocate them to the selected guest base.
    constexpr uint64_t kPreferredBase = 0x140000000ULL;
    put<uint64_t>(builder.file, 0x4000 + 0,  kPreferredBase + 0x3000); // Start
    put<uint64_t>(builder.file, 0x4000 + 8,  kPreferredBase + 0x3004); // End
    put<uint64_t>(builder.file, 0x4000 + 16, kPreferredBase + 0x4030); // Index
    put<uint64_t>(builder.file, 0x4000 + 24, kPreferredBase + 0x4800); // Callbacks
    put<uint32_t>(builder.file, 0x4000 + 32, 4u);          // SizeOfZeroFill
    put<uint32_t>(builder.file, 0x4000 + 36, 0u);          // Characteristics

    // TLS index DWORD at RVA 0x4030 (file off 0x4030)
    put<uint32_t>(builder.file, 0x4030, 0u);

    // TLS callback array at RVA 0x4800 (file off 0x4800), within .text section:
    put<uint64_t>(builder.file, 0x4800, kPreferredBase + 0x2000); // callback VA
    put<uint64_t>(builder.file, 0x4808, 0ULL);             // terminator

    // Relocate the four TLS-directory VAs and callback-array entry.
    put<uint32_t>(builder.file, 0x5000, 0x4000);  // block page RVA
    put<uint32_t>(builder.file, 0x5004, 18);      // 8-byte header + 5 entries
    const uint16_t relocations[] = {
        0xa000, 0xa008, 0xa010, 0xa018, 0xa800,
    };
    for (size_t i = 0; i < std::size(relocations); ++i)
        put<uint16_t>(builder.file, 0x5008 + i * sizeof(uint16_t),
                      relocations[i]);
    builder.directory(5, 0x5000, 18);

    // Data directory index 9 (TLS): RVA 0x4000, IMAGE_TLS_DIRECTORY64 size 40.
    builder.tlsDirectory(0x4000, 40);
    return builder.build();
}

int main() {
    rottr_guest_mem* memory = rottr_guest_reserve(32ULL << 20U);
    if (!expect(memory != nullptr, "guest reserve")) return 1;
    uintptr_t base = (uintptr_t)rottr_guest_base(memory);

    std::vector<uint8_t> dll = buildTlsDll();
    rottr::PeModuleRegistry registry(memory);
    registry.setFileOpener([&](const std::string& name,
                               std::vector<uint8_t>& bytes) -> bool {
        if (name == "tls.dll") { bytes = dll; return true; }
        return false;
    });

    // ---- Step 16a: Load tls.dll ----
    std::string error;
    rottr::PeImage* image = registry.loadModule("tls.dll", &error);
    if (!expect(image != nullptr, "tls.dll must load")) {
        std::fprintf(stderr, "  %s\n", error.c_str());
        return 1;
    }
    if (!expect(image->isDll(), "tls.dll must be a DLL")) return 1;
    if (!expect(image->hasTls(), "tls.dll must have a TLS directory")) return 1;

    // Verify the callback array was parsed
    std::vector<uint64_t> cbs = image->tlsCallbackAddresses();
    if (!expect(cbs.size() == 1, "exactly one TLS callback expected")) return 1;

    // ---- Step 16b: Verify the template and per-thread static TLS blocks ----
    uint32_t tlsData = 0;
    if (!image->read(image->base() + 0x3000, &tlsData, sizeof(tlsData))) {
        std::fprintf(stderr, "FAIL: cannot read TLS data\n");
        return 1;
    }
    if (!expect(tlsData == 0x2a, "TLS template must retain its initial value"))
        return 1;

    void* slotsA = rottr_guest_reserve_region(memory, nullptr, 4096);
    void* slotsB = rottr_guest_reserve_region(memory, nullptr, 4096);
    if (!expect(slotsA != nullptr && slotsB != nullptr,
                "reserve per-thread TLS vectors")) return 1;
    if (rottr_guest_commit_pages(memory, reinterpret_cast<uintptr_t>(slotsA),
                                 4096) != 0 ||
        rottr_guest_commit_pages(memory, reinterpret_cast<uintptr_t>(slotsB),
                                 4096) != 0) {
        std::fprintf(stderr, "FAIL: commit per-thread TLS vectors\n");
        return 1;
    }
    std::vector<uint64_t> allocationsA;
    std::vector<uint64_t> allocationsB;
    if (!expect(registry.initializeThreadTLS(
                        reinterpret_cast<uintptr_t>(slotsA), 1, allocationsA) &&
                registry.initializeThreadTLS(
                        reinterpret_cast<uintptr_t>(slotsB), 1, allocationsB),
                "initialize static TLS for two guest threads") ||
        !expect(allocationsA.size() == 1 && allocationsB.size() == 1 &&
                allocationsA[0] != allocationsB[0],
                "each thread must receive a distinct static TLS block")) {
        return 1;
    }
    uint64_t slotA = 0;
    uint64_t slotB = 0;
    uint32_t tlsIndex = 0xffffffffU;
    if (rottr_guest_read(memory, reinterpret_cast<uintptr_t>(slotsA),
                         &slotA, sizeof(slotA)) != 0 ||
        rottr_guest_read(memory, reinterpret_cast<uintptr_t>(slotsB),
                         &slotB, sizeof(slotB)) != 0 ||
        !image->read(image->tlsIndex(), &tlsIndex, sizeof(tlsIndex)) ||
        !expect(slotA == allocationsA[0] && slotB == allocationsB[0] &&
                tlsIndex == 0,
                "TLS index must address each thread's block")) {
        std::fprintf(stderr, "FAIL: TLS slot/index mismatch\n");
        return 1;
    }
    uint32_t threadAData = 0;
    uint32_t threadBData = 0;
    uint32_t threadATail = 0xffffffffU;
    if (rottr_guest_read(memory, static_cast<uintptr_t>(slotA), &threadAData,
                         sizeof(threadAData)) != 0 ||
        rottr_guest_read(memory, static_cast<uintptr_t>(slotB), &threadBData,
                         sizeof(threadBData)) != 0 ||
        rottr_guest_read(memory, static_cast<uintptr_t>(slotA + 4),
                         &threadATail, sizeof(threadATail)) != 0 ||
        !expect(threadAData == 0x2a && threadBData == 0x2a &&
                threadATail == 0,
                "static TLS copies initial data and zero-fills its tail"))
        return 1;
    threadAData = 0x77;
    if (rottr_guest_write(memory, static_cast<uintptr_t>(slotA), &threadAData,
                          sizeof(threadAData)) != 0 ||
        rottr_guest_read(memory, static_cast<uintptr_t>(slotB), &threadBData,
                         sizeof(threadBData)) != 0 ||
        !expect(threadBData == 0x2a,
                "writes to one thread's static TLS do not affect another"))
        return 1;
    // Exercise the MSVC x64 GS:[0x58] -> TLS vector -> slot access pattern.
    const uint64_t tebA = base + 0x7000;
    const uint64_t tlsReadCode = base + 0x8000;
    const uint64_t tlsVectorA = reinterpret_cast<uintptr_t>(slotsA);
    const uint8_t readTlsProgram[] = {
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0, 0, 0,  // mov rax, gs:[0x58]
        0x48, 0x8b, 0x00,                              // mov rax, [rax]
        0x8b, 0x00,                                    // mov eax, [rax]
        0xf4,                                          // hlt
    };
    if (rottr_guest_commit_pages(memory, tebA, 4096) != 0 ||
        rottr_guest_commit_pages(memory, tlsReadCode, 4096) != 0 ||
        rottr_guest_write(memory, tebA + 0x58, &tlsVectorA,
                          sizeof(tlsVectorA)) != 0 ||
        rottr_guest_write(memory, tlsReadCode, readTlsProgram,
                          sizeof(readTlsProgram)) != 0) {
        std::fprintf(stderr, "FAIL: prepare guest static TLS read\n");
        return 1;
    }
    rottr::X64GuestMemory guest{
        base, reinterpret_cast<uint8_t*>(rottr_guest_base(memory)),
        32ULL << 20U, true, true};
    rottr_mem_result translated{};
    if (rottr_guest_translate(memory, base, 32ULL << 20U, &translated) != 1) {
        std::fprintf(stderr, "FAIL: translate guest memory\n");
        return 1;
    }
    guest.data = static_cast<uint8_t*>(translated.host);

    // R1.1: exercise dynamic TLS against the exact 8 KiB guest TEB. The base
    // slots and TlsExpansionSlots pointer are beyond the first 4 KiB page.
    void* dynamicTeb = rottr_guest_reserve_region(
            memory, nullptr, ROTTR_GUEST_TEB_SIZE);
    if (!expect(dynamicTeb != nullptr, "reserve exact-size guest TEB") ||
        !expect(rottr_guest_commit_pages(
                        memory, reinterpret_cast<uintptr_t>(dynamicTeb),
                        ROTTR_GUEST_TEB_SIZE) == 0,
                "commit exactly ROTTR_GUEST_TEB_SIZE")) {
        return 1;
    }
    if (!expect(rottr_guest_commit_pages(memory, base + 0x100000 - 4096,
                                         4096) == 0,
                "commit dynamic TLS host-call stack"))
        return 1;
    rottr_guest_bind_process_mem(memory);
    rottr::ensureHostModulesRegistered();
    const uint64_t tlsAllocProc = rottr::resolveHostExport(
            "kernel32.dll", "TlsAlloc", 0, false);
    const uint64_t tlsSetValueProc = rottr::resolveHostExport(
            "kernel32.dll", "TlsSetValue", 0, false);
    const uint64_t tlsGetValueProc = rottr::resolveHostExport(
            "kernel32.dll", "TlsGetValue", 0, false);
    const uint64_t tlsFreeProc = rottr::resolveHostExport(
            "kernel32.dll", "TlsFree", 0, false);
    if (!expect(tlsAllocProc != 0 && tlsSetValueProc != 0 &&
                        tlsGetValueProc != 0 && tlsFreeProc != 0,
                "dynamic TLS exports must be registered"))
        return 1;
    rottr_cpu dynamicTlsCpu{};
    // callHostProc reads Win64 stack arguments at RSP+0x28; keep that range
    // inside the committed page rather than at the PROT_NONE page boundary.
    rottr_cpu_reset(&dynamicTlsCpu, 0, base + 0x100000 - 0x100);
    dynamicTlsCpu.gsBase = reinterpret_cast<uintptr_t>(dynamicTeb);
    std::vector<uint64_t> dynamicTlsIndices;
    dynamicTlsIndices.reserve(65);
    for (uint64_t i = 0; i < 65; ++i) {
        uint64_t index = UINT64_MAX;
        if (!expect(rottr::callHostProc(tlsAllocProc, dynamicTlsCpu, guest,
                                        index) && index == i,
                    "TlsAlloc must return all 64 inline slots and expansion index 64"))
            return 1;
        dynamicTlsIndices.push_back(index);
    }
    for (uint64_t i = 0; i < dynamicTlsIndices.size(); ++i) {
        const uint64_t value = 0x7000000000000000ULL + i;
        dynamicTlsCpu.gpr[1] = dynamicTlsIndices[i];
        dynamicTlsCpu.gpr[2] = value;
        uint64_t setResult = 0;
        if (!expect(rottr::callHostProc(tlsSetValueProc, dynamicTlsCpu, guest,
                                        setResult) && setResult == 1,
                    "TlsSetValue must write every inline and expansion slot"))
            return 1;
        dynamicTlsCpu.gpr[1] = dynamicTlsIndices[i];
        uint64_t getResult = 0;
        if (!expect(rottr::callHostProc(tlsGetValueProc, dynamicTlsCpu, guest,
                                        getResult) && getResult == value,
                    "TlsGetValue must read every inline and expansion slot"))
            return 1;
    }
    for (uint64_t index : dynamicTlsIndices) {
        dynamicTlsCpu.gpr[1] = index;
        uint64_t freeResult = 0;
        if (!expect(rottr::callHostProc(tlsFreeProc, dynamicTlsCpu, guest,
                                        freeResult) && freeResult == 1,
                    "TlsFree must release each dynamic TLS index"))
            return 1;
    }

    rottr_cpu tlsCpu{};
    rottr_cpu_reset(&tlsCpu, tlsReadCode, base + 0x100000);
    tlsCpu.gsBase = tebA;
    const auto tlsReadResult = rottr::runX64Interpreter(tlsCpu, guest, 16);
    if (!expect(tlsReadResult.reason == rottr::X64StopReason::Halted &&
                tlsCpu.gpr[0] == 0x77,
                "guest GS TLS lookup must read the calling thread's block")) {
        std::fprintf(stderr,
                     "  reason=%u rax=0x%llx expected=0x77 rip=0x%llx "
                     "fault=0x%llx executed=%llu detail=%s\n",
                     static_cast<unsigned>(tlsReadResult.reason),
                     static_cast<unsigned long long>(tlsCpu.gpr[0]),
                     static_cast<unsigned long long>(tlsCpu.rip),
                     static_cast<unsigned long long>(tlsReadResult.faultAddress),
                     static_cast<unsigned long long>(
                             tlsReadResult.instructionsExecuted),
                     tlsReadResult.detail.c_str());
        return 1;
    }
    const uint64_t tebB = base + 0x9000;
    const uint64_t tlsVectorB = reinterpret_cast<uintptr_t>(slotsB);
    if (rottr_guest_commit_pages(memory, tebB, 4096) != 0 ||
        rottr_guest_write(memory, tebB + 0x58, &tlsVectorB,
                          sizeof(tlsVectorB)) != 0) {
        std::fprintf(stderr, "FAIL: prepare second guest TLS vector\n");
        return 1;
    }
    rottr_cpu tlsCpuB{};
    rottr_cpu_reset(&tlsCpuB, tlsReadCode, base + 0x100000);
    tlsCpuB.gsBase = tebB;
    const auto tlsReadResultB = rottr::runX64Interpreter(tlsCpuB, guest, 16);
    if (!expect(tlsReadResultB.reason == rottr::X64StopReason::Halted &&
                tlsCpuB.gpr[0] == 0x2a,
                "second guest thread must read its own static TLS block"))
        return 1;

    // ---- Step 16c: TLS callback runs before DllMain ----
    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, image->entryPoint(), base + 0x100000);
    rottr_guest_commit_pages(memory, base + 0x100000 - 4096, 4096);
    // Commit the page containing TLS data (RVA 0x3000).
    rottr_guest_commit_pages(memory, image->base() + 0x3000, 4096);
    if (!registry.callEntryPoints(cpu, guest)) {
        std::fprintf(stderr, "FAIL: TLS callback must precede successful DllMain\n");
        return 1;
    }

    // ---- Step 16d: Verify callback marker and entry-point ordering ----
    if (!image->read(image->base() + 0x3000, &tlsData, sizeof(tlsData))) {
        std::fprintf(stderr, "FAIL: cannot read TLS data after callback\n");
        return 1;
    }
    if (!expect(tlsData == 0x42, "TLS callback must have written 0x42")) return 1;

    // B3: a kernel32 failure must write the guest-visible TEB LastErrorValue
    // (gs:0x68), not only a host-side fallback. GetModuleHandleW for a missing
    // module used to leave the TEB value stale.
    {
        const uint64_t setLastErrorProc = rottr::resolveHostExport(
                "kernel32.dll", "SetLastError", 0, false);
        const uint64_t getLastErrorProc = rottr::resolveHostExport(
                "kernel32.dll", "GetLastError", 0, false);
        const uint64_t getModuleHandleProc = rottr::resolveHostExport(
                "kernel32.dll", "GetModuleHandleW", 0, false);
        if (!expect(setLastErrorProc != 0 && getLastErrorProc != 0 &&
                            getModuleHandleProc != 0,
                    "last-error exports must be registered"))
            return 1;
        const uint64_t nameAddress = base + 0x100000 - 0x400;
        std::vector<uint16_t> wideName;
        for (const char* p = "definitely_missing_for_error_test.dll"; *p; ++p)
            wideName.push_back(static_cast<uint8_t>(*p));
        wideName.push_back(0);
        if (!expect(rottr_guest_write(memory, nameAddress, wideName.data(),
                                      wideName.size() * sizeof(uint16_t)) == 0,
                    "write the missing module name into guest memory"))
            return 1;
        uint64_t ignored = 0;
        dynamicTlsCpu.gpr[1] = 0;
        if (!expect(rottr::callHostProc(setLastErrorProc, dynamicTlsCpu,
                                        guest, ignored),
                    "SetLastError must run"))
            return 1;
        dynamicTlsCpu.gpr[1] = nameAddress;
        uint64_t moduleHandle = 1;
        if (!expect(rottr::callHostProc(getModuleHandleProc, dynamicTlsCpu,
                                        guest, moduleHandle) &&
                            moduleHandle == 0,
                    "GetModuleHandleW must fail for a missing module"))
            return 1;
        uint64_t lastError = 0;
        if (!expect(rottr::callHostProc(getLastErrorProc, dynamicTlsCpu, guest,
                                        lastError),
                    "GetLastError must run"))
            return 1;
        if (!expect(lastError == 126,
                    "a failed kernel32 call must set ERROR_MOD_NOT_FOUND in "
                    "the guest TEB")) {
            std::fprintf(stderr, "  last error=%llu\n",
                         static_cast<unsigned long long>(lastError));
            return 1;
        }
    }

    if (!expect(registry.releaseThreadTLS(allocationsA) &&
                registry.releaseThreadTLS(allocationsB),
                "release per-thread static TLS blocks") ||
        !expect(rottr_guest_release_region(memory, slotsA, 0) == 0 &&
                rottr_guest_release_region(memory, slotsB, 0) == 0,
                "release per-thread TLS vectors"))
        return 1;

    std::printf("OK (tls_callbacks=%zu)\n", cbs.size());
    rottr_guest_release(memory);
    return 0;
}
