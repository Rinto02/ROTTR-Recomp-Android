// Roadmap step 33: Implement heaps.
// Pass: a million random allocate and free operations show no corruption.
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <cstring>
#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"

extern "C" {
uint64_t host_HeapCreate(uint64_t options, uint64_t initialSize, uint64_t maximumSize,
                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapDestroy(uint64_t heap, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapAlloc(uint64_t heap, uint64_t flags, uint64_t bytes,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapFree(uint64_t heap, uint64_t flags, uint64_t mem,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapReAlloc(uint64_t heap, uint64_t flags, uint64_t mem, uint64_t bytes,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapSize(uint64_t heap, uint64_t flags, uint64_t mem, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_HeapSetInformation(uint64_t heap, uint64_t informationClass,
                                 uint64_t information, uint64_t informationLength,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetProcessHeap(uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);
}

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

int main() {
    uint64_t heap = host_GetProcessHeap(0, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(heap != 0, "GetProcessHeap must return a valid heap"))
        return 1;

    uint64_t customHeap = host_HeapCreate(0, 0x10000, 0x20000,
                                          0, 0, 0, 0, 0);
    if (!expect(customHeap != 0, "HeapCreate must return an opaque heap handle"))
        return 1;
    uint64_t zeroBlock = host_HeapAlloc(customHeap, 0x8, 32, 0, 0, 0, 0, 0);
    if (!expect(zeroBlock != 0, "HEAP_ZERO_MEMORY allocation must succeed"))
        return 1;
    for (size_t i = 0; i < 32; ++i) {
        if (!expect(reinterpret_cast<uint8_t*>(zeroBlock)[i] == 0,
                    "HEAP_ZERO_MEMORY must clear allocated bytes"))
            return 1;
    }
    if (!expect(host_HeapFree(customHeap, 0, zeroBlock, 0, 0, 0, 0, 0) != 0,
                "zeroed allocation must be freeable"))
        return 1;
    if (!expect(host_HeapSetInformation(
                    customHeap, 0, 4, 0, 0, 0, 0, 0) != 0,
                "HeapSetInformation must accept the observed zero-length compatibility query"))
        return 1;
    uint64_t customBlock = host_HeapAlloc(customHeap, 0, 128, 0, 0, 0, 0, 0);
    if (!expect(customBlock != 0, "custom HeapAlloc must succeed") ||
        !expect(host_HeapSize(customHeap, 0, customBlock, 0, 0, 0, 0, 0) == 128,
                "HeapSize must report the allocation size"))
        return 1;
    std::memset(reinterpret_cast<void*>(customBlock), 0x5a, 128);
    uint64_t resized = host_HeapReAlloc(customHeap, 0, customBlock, 256,
                                        0, 0, 0, 0);
    if (!expect(resized != 0, "HeapReAlloc must grow an allocation"))
        return 1;
    for (size_t i = 0; i < 128; ++i) {
        if (!expect(reinterpret_cast<uint8_t*>(resized)[i] == 0x5a,
                    "HeapReAlloc must preserve existing bytes"))
            return 1;
    }
    uint64_t pendingBlock = host_HeapAlloc(customHeap, 0, 64,
                                           0, 0, 0, 0, 0);
    if (!expect(pendingBlock != 0, "HeapDestroy test allocation must succeed"))
        return 1;
    if (!expect(host_HeapFree(customHeap, 0, resized, 0, 0, 0, 0, 0) != 0,
                "HeapFree must release custom heap allocations") ||
        !expect(host_HeapDestroy(customHeap, 0, 0, 0, 0, 0, 0, 0) != 0,
                "HeapDestroy must release a custom heap") ||
        !expect(host_HeapAlloc(customHeap, 0, 16, 0, 0, 0, 0, 0) == 0,
                "destroyed heap handles must be rejected"))
        return 1;

    // Exercise HeapAlloc through the real guest-to-host bridge so the
    // allocation must come from the guest address space, not host malloc.
    rottr_guest_mem* guestMemory = rottr_guest_reserve(0x40000);
    if (!expect(guestMemory != nullptr, "guest heap address space must reserve"))
        return 1;
    const uint64_t guestBase =
            reinterpret_cast<uintptr_t>(rottr_guest_base(guestMemory));
    void* guestStack = rottr_guest_reserve_region(guestMemory, nullptr, 0x4000);
    if (!expect(guestStack != nullptr, "guest heap test stack must reserve") ||
        !expect(rottr_guest_commit_pages(
                    guestMemory, reinterpret_cast<uintptr_t>(guestStack),
                    0x4000) == 0, "guest heap test stack must commit"))
        return 1;
    rottr::X64GuestMemory guest{
            guestBase, static_cast<uint8_t*>(rottr_guest_base(guestMemory)),
            0x40000, true, true, guestMemory};
    rottr::ensureHostModulesRegistered();
    const uint64_t heapAllocProc = rottr::resolveHostExport(
            "kernel32.dll", "HeapAlloc", 0, false);
    const uint64_t heapFreeProc = rottr::resolveHostExport(
            "kernel32.dll", "HeapFree", 0, false);
    const uint64_t heapDestroyProc = rottr::resolveHostExport(
            "kernel32.dll", "HeapDestroy", 0, false);
    const uint64_t heapSetInformationProc = rottr::resolveHostExport(
            "kernel32.dll", "HeapSetInformation", 0, false);
    uint64_t guestHeap = host_HeapCreate(0, 0, 0, 0, 0, 0, 0, 0);
    rottr_cpu guestCpu{};
    rottr_cpu_reset(&guestCpu, guestBase, guestBase + 0x4000);
    guestCpu.gpr[4] = reinterpret_cast<uintptr_t>(guestStack) + 0x3000;
    guestCpu.gpr[1] = guestHeap;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[9] = 96;
    uint64_t guestBlock = 0;
    if (!expect(heapAllocProc != 0 && heapFreeProc != 0 &&
                heapDestroyProc != 0 && guestHeap != 0 &&
                rottr::callHostProc(heapAllocProc, guestCpu, guest, guestBlock),
                "guest HeapAlloc must be callable through the host bridge") ||
        !expect(guestBlock >= guestBase && guestBlock < guestBase + 0x40000,
                "guest HeapAlloc must return an address in guest memory"))
        return 1;
    rottr_mem_result guestRange{};
    if (!expect(rottr_guest_check(
                    guestMemory, guestBlock, 96,
                    ROTTR_MEM_READ | ROTTR_MEM_WRITE, &guestRange) != 0,
                "guest heap allocation must be committed and writable"))
        return 1;
    std::memset(guestRange.host, 0x6b, 96);
    const uint32_t compatibilityMode = 2;
    const uint64_t compatibilityAddress =
            reinterpret_cast<uintptr_t>(guestStack) + 0x200;
    if (!expect(rottr_guest_write(guestMemory, compatibilityAddress,
                                  &compatibilityMode,
                                  sizeof(compatibilityMode)) == 0,
                "HeapSetInformation compatibility buffer must be writable"))
        return 1;
    guestCpu.gpr[1] = guestHeap;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[9] = compatibilityAddress;
    guestCpu.gpr[10] = sizeof(compatibilityMode);
    uint64_t heapInfoResult = 0;
    if (!expect(heapSetInformationProc != 0 &&
                rottr::callHostProc(heapSetInformationProc, guestCpu, guest,
                                   heapInfoResult) && heapInfoResult != 0,
                "HeapSetInformation must validate and accept LFH compatibility mode"))
        return 1;

    bool openedWindowsModule = false;
    std::string openedModule;
    rottr::PeModuleRegistry importRegistry(guestMemory);
    importRegistry.setFileOpener([&](const std::string& name,
                                     std::vector<uint8_t>&) {
        openedWindowsModule = true;
        openedModule = name;
        return false;
    });
    rottr::PeImportRequest absentKernelExport;
    absentKernelExport.module = "KERNEL32.DLL";
    absentKernelExport.function = "ROTTR_MissingExportForTest";
    uint64_t unresolvedAddress = 0;
    if (!expect(!importRegistry.resolveImport(
                    absentKernelExport, unresolvedAddress) &&
                !openedWindowsModule,
                "a missing host export must not trigger game-folder DLL lookup"))
        return 1;

    rottr::PeImportRequest apiSetImport;
    apiSetImport.module = "API-MS-WIN-CORE-FILE-L1-1-0.DLL";
    apiSetImport.function = "ROTTR_MissingExportForTest";
    if (!expect(!importRegistry.resolveImport(apiSetImport, unresolvedAddress) &&
                !openedWindowsModule,
                "API-set contracts for host modules must not trigger game-folder lookup"))
        return 1;

    rottr::PeImportRequest crtApiSetImport;
    crtApiSetImport.module = "API-MS-WIN-CRT-HEAP-L1-1-0.DLL";
    crtApiSetImport.function = "ROTTR_MissingCrtExportForTest";
    (void)importRegistry.resolveImport(crtApiSetImport, unresolvedAddress);
    if (!expect(openedWindowsModule && openedModule == "ucrtbase.dll",
                "CRT API-set imports must probe their provider, not the contract DLL"))
        return 1;
    guestCpu.gpr[1] = guestHeap;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[9] = guestBlock;
    uint64_t freeResult = 0;
    if (!expect(rottr::callHostProc(
                    heapFreeProc, guestCpu, guest, freeResult) && freeResult != 0,
                "guest HeapFree must release a guest allocation"))
        return 1;
    rottr_mem_region_info guestRegion{};
    if (!expect(rottr_guest_query_region(
                    guestMemory, guestBlock, &guestRegion) == 0,
                "guest HeapFree must release the guest address region"))
        return 1;

    // HeapDestroy must also release allocations that the guest did not free.
    guestCpu.gpr[1] = guestHeap;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[9] = 128;
    uint64_t pendingGuestBlock = 0;
    if (!expect(rottr::callHostProc(
                    heapAllocProc, guestCpu, guest, pendingGuestBlock) &&
                pendingGuestBlock != 0,
                "guest heap second allocation must succeed"))
        return 1;
    guestCpu.gpr[1] = guestHeap;
    uint64_t destroyResult = 0;
    if (!expect(rottr::callHostProc(
                    heapDestroyProc, guestCpu, guest, destroyResult) &&
                destroyResult != 0,
                "guest HeapDestroy must be callable through the bridge") ||
        !expect(rottr_guest_query_region(
                    guestMemory, pendingGuestBlock, &guestRegion) == 0,
                "HeapDestroy must release outstanding guest allocations"))
        return 1;
    rottr_guest_release(guestMemory);

    const int kMaxAllocs = 100000;
    const int kOps = 1000000;
    std::vector<uint64_t> allocs(kMaxAllocs, 0);
    std::vector<uint64_t> sizes(kMaxAllocs, 0);
    std::vector<uint8_t> patterns(kMaxAllocs, 0);

    uint32_t seed = 0x12345678;
    auto rng = [&]() -> uint32_t {
        seed = seed * 1103515245u + 12345u;
        return seed >> 16;
    };

    int live = 0;
    for (int op = 0; op < kOps; ++op) {
        uint32_t choice = rng() % 3;
        int idx = rng() % kMaxAllocs;

        if (choice == 0 && live < kMaxAllocs && allocs[idx] == 0) {
            uint64_t size = 1 + (rng() % 256);
            uint64_t ptr = host_HeapAlloc(heap, 0, size, 0, 0, 0, 0, 0);
            if (!expect(ptr != 0, "HeapAlloc must return non-null"))
                return 1;
            uint8_t* p = reinterpret_cast<uint8_t*>(ptr);
            uint8_t pat = static_cast<uint8_t>(rng() & 0xff);
            for (uint64_t i = 0; i < size; ++i) p[i] = pat;
            allocs[idx] = ptr;
            sizes[idx] = size;
            patterns[idx] = pat;
            ++live;
        } else if (choice == 1 && allocs[idx] != 0) {
            host_HeapFree(heap, 0, allocs[idx], 0, 0, 0, 0, 0);
            allocs[idx] = 0;
            sizes[idx] = 0;
            patterns[idx] = 0;
            --live;
        } else if (choice == 2 && allocs[idx] != 0) {
            uint8_t* p = reinterpret_cast<uint8_t*>(allocs[idx]);
            bool ok = true;
            for (uint64_t i = 0; i < sizes[idx]; ++i) {
                if (p[i] != patterns[idx]) { ok = false; break; }
            }
            if (!expect(ok, "Heap allocation must preserve written data"))
                return 1;
        }
    }

    for (int i = 0; i < kMaxAllocs; ++i) {
        if (allocs[i] != 0) {
            host_HeapFree(heap, 0, allocs[i], 0, 0, 0, 0, 0);
        }
    }

    std::printf("OK (%d operations, %d live at end)\n", kOps, live);
    return 0;
}
