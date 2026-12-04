// Roadmap step 33: Implement heaps.
// Pass: a million random allocate and free operations show no corruption.
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <thread>
#include <algorithm>
#include <unordered_set>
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
uint64_t host_GlobalAlloc(uint64_t flags, uint64_t bytes, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GlobalFree(uint64_t block, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GlobalLock(uint64_t block, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GlobalUnlock(uint64_t block, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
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

    uint64_t movableBlock = host_GlobalAlloc(0x42, 64, 0, 0, 0, 0, 0, 0);
    uint64_t firstLock = host_GlobalLock(movableBlock, 0, 0, 0, 0, 0, 0, 0);
    uint64_t secondLock = host_GlobalLock(movableBlock, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(movableBlock != 0 && firstLock == movableBlock &&
                        secondLock == movableBlock,
                "GlobalAlloc must return a movable heap block and GlobalLock must lock it"))
        return 1;
    for (size_t i = 0; i < 64; ++i) {
        if (!expect(reinterpret_cast<uint8_t*>(firstLock)[i] == 0,
                    "GMEM_ZEROINIT must clear the GlobalAlloc block"))
            return 1;
    }
    if (!expect(host_GlobalFree(movableBlock, 0, 0, 0, 0, 0, 0, 0) ==
                        movableBlock,
                "GlobalFree must refuse to free a locked movable block") ||
        !expect(host_GlobalUnlock(movableBlock, 0, 0, 0, 0, 0, 0, 0) != 0,
                "GlobalUnlock must report another outstanding lock") ||
        !expect(host_GlobalUnlock(movableBlock, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "the last GlobalUnlock must return false with no error") ||
        !expect(host_GlobalUnlock(movableBlock, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 158,
                "GlobalUnlock without a lock must report ERROR_NOT_LOCKED") ||
        !expect(host_GlobalFree(movableBlock, 0, 0, 0, 0, 0, 0, 0) == 0,
                "GlobalFree must release an unlocked movable block"))
        return 1;

    uint64_t fixedBlock = host_GlobalAlloc(0, 32, 0, 0, 0, 0, 0, 0);
    if (!expect(fixedBlock != 0 &&
                        host_GlobalLock(fixedBlock, 0, 0, 0, 0, 0, 0, 0) ==
                                fixedBlock &&
                        host_GlobalUnlock(fixedBlock, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        host_GlobalFree(fixedBlock, 0, 0, 0, 0, 0, 0, 0) == 0,
                "fixed GlobalAlloc blocks must lock without a lock count and free"))
        return 1;
    if (!expect(host_GlobalLock(0x1234, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 6,
                "GlobalLock must reject an invalid handle"))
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
    const uint64_t globalAllocProc = rottr::resolveHostExport(
            "kernel32.dll", "GlobalAlloc", 0, false);
    const uint64_t globalLockProc = rottr::resolveHostExport(
            "kernel32.dll", "GlobalLock", 0, false);
    const uint64_t globalFreeProc = rottr::resolveHostExport(
            "kernel32.dll", "GlobalFree", 0, false);
    uint64_t guestHeap = host_HeapCreate(0, 0, 0, 0, 0, 0, 0, 0);
    rottr_cpu guestCpu{};
    rottr_cpu_reset(&guestCpu, guestBase, guestBase + 0x4000);
    guestCpu.gpr[4] = reinterpret_cast<uintptr_t>(guestStack) + 0x3000;
    guestCpu.gpr[1] = guestHeap;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[8] = 96;
    uint64_t guestBlock = 0;
    if (!expect(heapAllocProc != 0 && heapFreeProc != 0 &&
                heapDestroyProc != 0 && globalAllocProc != 0 &&
                globalLockProc != 0 && globalFreeProc != 0 && guestHeap != 0 &&
                rottr::callHostProc(heapAllocProc, guestCpu, guest, guestBlock),
                "guest HeapAlloc must be callable through the host bridge") ||
        !expect(guestBlock >= guestBase && guestBlock < guestBase + 0x40000,
                "guest HeapAlloc must return an address in guest memory"))
        return 1;

    guestCpu.gpr[1] = 0x42;
    guestCpu.gpr[2] = 80;
    uint64_t guestGlobalBlock = 0;
    if (!expect(rottr::callHostProc(globalAllocProc, guestCpu, guest,
                                    guestGlobalBlock) &&
                        guestGlobalBlock >= guestBase &&
                        guestGlobalBlock < guestBase + 0x40000,
                "GlobalAlloc through the guest bridge must use the guest heap"))
        return 1;
    guestCpu.gpr[1] = guestGlobalBlock;
    uint64_t guestGlobalPointer = 0;
    if (!expect(rottr::callHostProc(globalLockProc, guestCpu, guest,
                                    guestGlobalPointer) &&
                        guestGlobalPointer == guestGlobalBlock,
                "GlobalLock through the guest bridge must return the block"))
        return 1;
    std::memset(reinterpret_cast<void*>(guestGlobalPointer), 0x39, 80);
    guestCpu.gpr[1] = guestGlobalBlock;
    uint64_t globalFreeResult = 1;
    if (!expect(rottr::callHostProc(globalFreeProc, guestCpu, guest,
                                    globalFreeResult) &&
                        globalFreeResult == guestGlobalBlock,
                "GlobalFree must reject the bridge-locked block"))
        return 1;
    guestCpu.gpr[1] = guestGlobalBlock;
    uint64_t globalUnlockResult = 1;
    if (!expect(rottr::callHostProc(
                    rottr::resolveHostExport("kernel32.dll", "GlobalUnlock",
                                             0, false),
                    guestCpu, guest, globalUnlockResult) &&
                        globalUnlockResult == 0,
                "GlobalUnlock through the guest bridge must release its lock"))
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
    guestCpu.gpr[8] = compatibilityAddress;
    guestCpu.gpr[9] = sizeof(compatibilityMode);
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
    guestCpu.gpr[8] = guestBlock;
    uint64_t freeResult = 0;
    if (!expect(rottr::callHostProc(
                    heapFreeProc, guestCpu, guest, freeResult) && freeResult != 0,
                "guest HeapFree must release a guest allocation"))
        return 1;
    rottr_mem_region_info guestRegion{};
    // Arena-backed small allocations are not released to the region table on
    // free, so the region stays reserved for reuse.
    (void)guestRegion;

    // HeapDestroy must also release allocations that the guest did not free.
    guestCpu.gpr[1] = guestHeap;
    guestCpu.gpr[2] = 0;
    guestCpu.gpr[8] = 128;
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
    if (!expect(host_GlobalLock(guestGlobalBlock, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 6,
                "GlobalAlloc handles backed by destroyed guest memory must be invalid"))
        return 1;

    // S49: 100,000 live small allocations from four threads through the real
    // host bridge; the heap must carve them from arenas instead of spending a
    // region (and a region-table slot) on every HeapAlloc.
    {
        constexpr int kStressThreads = 4;
        constexpr int kStressPerThread = 25000;
        constexpr size_t kStressBytes = 64ULL << 20U;
        rottr_guest_mem* stressMemory = rottr_guest_reserve(kStressBytes);
        if (!expect(stressMemory != nullptr,
                    "S49 stress guest memory must reserve"))
            return 1;
        const uint64_t stressBase =
                reinterpret_cast<uintptr_t>(rottr_guest_base(stressMemory));
        rottr::X64GuestMemory stressGuest{
                stressBase, static_cast<uint8_t*>(rottr_guest_base(stressMemory)),
                kStressBytes, true, true, stressMemory};
        const uint64_t stressHeap = host_HeapCreate(0, 0, 0, 0, 0, 0, 0, 0);
        if (!expect(stressHeap != 0, "S49 stress heap must be created"))
            return 1;
        std::vector<void*> stacks(kStressThreads, nullptr);
        for (int t = 0; t < kStressThreads; ++t) {
            stacks[t] = rottr_guest_reserve_region(stressMemory, nullptr, 0x10000);
            if (!expect(stacks[t] != nullptr,
                        "S49 stress thread stack must reserve") ||
                !expect(rottr_guest_commit_pages(
                            stressMemory,
                            reinterpret_cast<uintptr_t>(stacks[t]), 0x10000) == 0,
                        "S49 stress thread stack must commit"))
                return 1;
        }
        std::vector<std::vector<uint64_t>> blocks(kStressThreads);
        std::vector<int> failed(kStressThreads, 0);
        std::vector<std::thread> workers;
        workers.reserve(kStressThreads);
        for (int t = 0; t < kStressThreads; ++t) {
            workers.emplace_back([&, t]() {
                rottr_cpu cpu{};
                rottr_cpu_reset(&cpu, stressBase,
                                reinterpret_cast<uintptr_t>(stacks[t]) + 0x8000);
                blocks[t].reserve(kStressPerThread);
                for (int i = 0; i < kStressPerThread; ++i) {
                    cpu.gpr[1] = stressHeap;
                    cpu.gpr[2] = 0;
                    cpu.gpr[8] = 64;
                    uint64_t block = 0;
                    if (!rottr::callHostProc(heapAllocProc, cpu, stressGuest,
                                             block) ||
                        block < stressBase ||
                        block >= stressBase + kStressBytes) {
                        failed[t] = 1;
                        return;
                    }
                    std::memset(reinterpret_cast<void*>(block),
                                static_cast<uint8_t>(t + 1), 64);
                    blocks[t].push_back(block);
                }
            });
        }
        for (auto& worker : workers) worker.join();
        size_t live = 0;
        std::vector<uint64_t> allBlocks;
        allBlocks.reserve(kStressThreads * kStressPerThread);
        for (int t = 0; t < kStressThreads; ++t) {
            if (!expect(failed[t] == 0,
                        "S49 multi-thread HeapAlloc must keep returning blocks"))
                return 1;
            live += blocks[t].size();
            allBlocks.insert(allBlocks.end(), blocks[t].begin(), blocks[t].end());
            for (uint64_t block : blocks[t]) {
                const uint8_t* bytes = reinterpret_cast<const uint8_t*>(block);
                for (int i = 0; i < 64; ++i) {
                    if (!expect(bytes[i] == static_cast<uint8_t>(t + 1),
                                "S49 live small allocations must not overlap"))
                        return 1;
                }
            }
        }
        if (!expect(live >= 100000,
                    "S49 must hold at least 100,000 live small allocations"))
            return 1;
        std::sort(allBlocks.begin(), allBlocks.end());
        if (!expect(std::adjacent_find(allBlocks.begin(), allBlocks.end()) ==
                            allBlocks.end(),
                    "S49 live allocations must have distinct addresses"))
            return 1;
        const std::unordered_set<uint64_t> oldBlocks(allBlocks.begin(),
                                                     allBlocks.end());
        for (int t = 0; t < kStressThreads; ++t) {
            for (uint64_t block : blocks[t]) {
                if (!expect(host_HeapFree(stressHeap, 0, block, 0, 0, 0, 0, 0) != 0,
                            "S49 stress block must free"))
                    return 1;
            }
        }
        rottr_cpu reuseCpu{};
        rottr_cpu_reset(&reuseCpu, stressBase,
                        reinterpret_cast<uintptr_t>(stacks[0]) + 0x8000);
        reuseCpu.gpr[1] = stressHeap;
        reuseCpu.gpr[2] = 0;
        reuseCpu.gpr[8] = 64;
        uint64_t reused = 0;
        if (!expect(rottr::callHostProc(heapAllocProc, reuseCpu, stressGuest,
                                        reused) &&
                            oldBlocks.count(reused) != 0,
                    "S49 freed arena space must be reused by later HeapAlloc"))
            return 1;
        if (!expect(host_HeapFree(stressHeap, 0, reused, 0, 0, 0, 0, 0) != 0,
                    "S49 reused block must free"))
            return 1;
        if (!expect(host_HeapDestroy(stressHeap, 0, 0, 0, 0, 0, 0, 0) != 0,
                    "S49 stress heap must destroy"))
            return 1;

        // 4.2: a process-heap arena must not survive the guest address space
        // that backed it. Keep a second guest mapping alive so its address
        // cannot alias the first mapping after the first one is released.
        const uint64_t processHeap = host_GetProcessHeap(0, 0, 0, 0, 0, 0, 0, 0);
        rottr_cpu processCpu{};
        rottr_cpu_reset(&processCpu, stressBase,
                        reinterpret_cast<uintptr_t>(stacks[0]) + 0x8000);
        processCpu.gpr[1] = processHeap;
        processCpu.gpr[2] = 0;
        processCpu.gpr[8] = 64;
        uint64_t oldProcessBlock = 0;
        if (!expect(rottr::callHostProc(heapAllocProc, processCpu, stressGuest,
                                        oldProcessBlock) &&
                            oldProcessBlock >= stressBase &&
                            oldProcessBlock < stressBase + kStressBytes,
                    "process heap must allocate from the current guest arena"))
            return 1;
        processCpu.gpr[1] = processHeap;
        processCpu.gpr[2] = 0;
        processCpu.gpr[8] = oldProcessBlock;
        uint64_t oldFreeResult = 0;
        if (!expect(rottr::callHostProc(heapFreeProc, processCpu, stressGuest,
                                        oldFreeResult) && oldFreeResult != 0,
                    "process-heap arena block must become reusable before guest release"))
            return 1;

        rottr_guest_mem* replacementMemory = rottr_guest_reserve(kStressBytes);
        if (!expect(replacementMemory != nullptr,
                    "replacement guest memory must reserve while the old arena is mapped"))
            return 1;
        const uint64_t replacementBase =
                reinterpret_cast<uintptr_t>(rottr_guest_base(replacementMemory));
        void* replacementStack = rottr_guest_reserve_region(
                replacementMemory, nullptr, 0x10000);
        if (!expect(replacementStack != nullptr,
                    "replacement guest stack must reserve") ||
            !expect(rottr_guest_commit_pages(
                        replacementMemory,
                        reinterpret_cast<uintptr_t>(replacementStack),
                        0x10000) == 0,
                    "replacement guest stack must commit"))
            return 1;
        rottr::X64GuestMemory replacementGuest{
                replacementBase,
                static_cast<uint8_t*>(rottr_guest_base(replacementMemory)),
                kStressBytes, true, true, replacementMemory};
        rottr_guest_release(stressMemory);

        rottr_cpu replacementCpu{};
        rottr_cpu_reset(&replacementCpu, replacementBase,
                        reinterpret_cast<uintptr_t>(replacementStack) + 0x8000);
        replacementCpu.gpr[1] = processHeap;
        replacementCpu.gpr[2] = 0;
        replacementCpu.gpr[8] = 64;
        uint64_t replacementBlock = 0;
        if (!expect(rottr::callHostProc(heapAllocProc, replacementCpu,
                                        replacementGuest, replacementBlock) &&
                            replacementBlock >= replacementBase &&
                            replacementBlock < replacementBase + kStressBytes,
                    "process heap must discard freed arenas from destroyed guest memory"))
            return 1;
        replacementCpu.gpr[1] = processHeap;
        replacementCpu.gpr[2] = 0;
        replacementCpu.gpr[8] = replacementBlock;
        uint64_t replacementFreeResult = 0;
        if (!expect(rottr::callHostProc(heapFreeProc, replacementCpu,
                                        replacementGuest,
                                        replacementFreeResult) &&
                            replacementFreeResult != 0,
                    "replacement process-heap allocation must free"))
            return 1;
        rottr_guest_release(replacementMemory);
    }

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
