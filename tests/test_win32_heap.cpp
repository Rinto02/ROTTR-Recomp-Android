// Roadmap step 33: Implement heaps.
// Pass: a million random allocate and free operations show no corruption.
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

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

    const int kMaxAllocs = 4096;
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
