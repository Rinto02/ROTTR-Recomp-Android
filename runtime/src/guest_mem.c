#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "rottr/guest_mem.h"

/* Initial tracked sub-region capacity. The table grows on demand and is kept
 * sorted by base address so lookup is O(log n), not O(n). */
#define ROTTR_INITIAL_REGIONS 64

/* Internal permission bit for one-shot PAGE_GUARD pages. It is deliberately
 * outside the Windows PAGE_* bit space and never stored in a region's
 * public Protect field. */
#define ROTTR_MEM_GUARD_INTERNAL 0x08u

/* S31: direct-mapped cache of recently validated single-page accesses. An
 * entry packs the page index, the permission bits that were valid and the
 * invalidation epoch into one atomically replaced 64-bit word. Any change to
 * page state, protection or a guard page bumps the epoch, so a stale entry
 * can never grant an access that the software page table forbids. */
#define ROTTR_TLB_ENTRIES 64u
#define ROTTR_TLB_PAGE_MASK 0xffffffu  /* 24-bit page index = 64 GB of 4 KB pages */

struct rottr_guest_mem {
    void *base;                 /* mmap'd host address of the reservation */
    size_t size;                /* reservation size in bytes */
    size_t page_count;          /* size / ROTTR_GUEST_PAGE_SIZE */
    uint8_t *state;             /* per 4 KB page: committed or not */
    uint8_t *prot;              /* per 4 KB page: permission bits */
    uint8_t *dirty;             /* per 4 KB page: GetWriteWatch dirty bit */
    rottr_mem_region_info *regions;
    size_t region_count;
    size_t region_capacity;
    atomic_uint tlb_epoch;      /* bumped on every page state/protection change */
    _Atomic uint64_t tlb[ROTTR_TLB_ENTRIES];
};

static uint64_t tlb_key(size_t page, uint32_t prot, uint32_t epoch)
{
    return ((uint64_t)epoch << 32) | ((uint64_t)(prot & 0xffu) << 24) |
           ((uint64_t)page & ROTTR_TLB_PAGE_MASK);
}

static void tlb_invalidate_one(rottr_guest_mem *mem)
{
    atomic_fetch_add_explicit(&mem->tlb_epoch, 1u, memory_order_release);
}

static void tlb_store(rottr_guest_mem *mem, size_t page, uint32_t prot)
{
    const uint32_t epoch =
            atomic_load_explicit(&mem->tlb_epoch, memory_order_relaxed);
    atomic_store_explicit(&mem->tlb[page & (ROTTR_TLB_ENTRIES - 1u)],
                          tlb_key(page, prot, epoch), memory_order_relaxed);
}

static int tlb_lookup(const rottr_guest_mem *mem, size_t page, uint32_t prot)
{
    const uint32_t epoch =
            atomic_load_explicit(&mem->tlb_epoch, memory_order_acquire);
    const uint64_t key = atomic_load_explicit(
            &mem->tlb[page & (ROTTR_TLB_ENTRIES - 1u)], memory_order_relaxed);
    if ((uint32_t)(key >> 32) != epoch) return 0;
    if ((size_t)(key & ROTTR_TLB_PAGE_MASK) != page) return 0;
    return (((uint32_t)(key >> 24) & 0xffu) & prot) == prot;
}

/* Hook implemented in win32_host.cpp; may be absent in some builds. */
extern void rottr_heap_release_guest_memory(void *mem);
static rottr_guest_mem *g_process_mem;

/* Address of the most recently consumed guard page. The guest exception
 * dispatcher reads this to build EXCEPTION_RECORD.ExceptionInformation[1]. */
static uintptr_t g_lastGuardAddress;

/* ---- F4: host window table ----
 * DXVK maps buffer/texture staging memory on the host. Those host pointers are
 * exposed to the guest through a reserved, page-aligned address range so guest
 * loads/stores translate straight to the host mapping. The table is a small
 * fixed array guarded by a spinlock (the guest may call from several threads).
 */
#define ROTTR_MAX_WINDOWS 256
#define ROTTR_WINDOW_BASE 0x700000000000ULL
#define ROTTR_WINDOW_LIMIT 0x7000000000000000ULL

struct host_window {
    uintptr_t guest;
    void *host;
    size_t size;
    int used;
};

static struct host_window g_windows[ROTTR_MAX_WINDOWS];
/* S31: the common case is no registered window, so skip the spinlock. */
static atomic_int g_window_count;
/* One recursive lock for the region table and page state: guest threads
 * allocate and free concurrently, and the public calls nest. */
static pthread_mutex_t g_table_mutex;
static pthread_once_t g_table_once = PTHREAD_ONCE_INIT;

static void table_lock_init(void)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_table_mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}

static void table_lock(void)
{
    pthread_once(&g_table_once, table_lock_init);
    pthread_mutex_lock(&g_table_mutex);
}

static void table_unlock(void)
{
    pthread_mutex_unlock(&g_table_mutex);
}

static atomic_flag g_window_lock = ATOMIC_FLAG_INIT;
static uintptr_t g_window_next = ROTTR_WINDOW_BASE;

static void window_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&g_window_lock,
                                             memory_order_acquire)) {
    }
}

static void window_unlock(void)
{
    atomic_flag_clear_explicit(&g_window_lock, memory_order_release);
}

/* Returns 1 and fills *result when [addr, addr+size) lies inside a registered
 * host window, 0 otherwise. */
static int window_translate(uintptr_t addr, size_t size, rottr_mem_result *result)
{
    int i;
    int handled = 0;
    if (atomic_load_explicit(&g_window_count, memory_order_acquire) == 0) {
        return 0;
    }
    window_lock();
    for (i = 0; i < ROTTR_MAX_WINDOWS; i++) {
        struct host_window *w = &g_windows[i];
        if (!w->used) {
            continue;
        }
        if (addr >= w->guest && size <= w->size - (addr - w->guest)) {
            result->host = (void *)((char *)w->host + (addr - w->guest));
            result->ok = 1;
            handled = 1;
            break;
        }
    }
    window_unlock();
    return handled;
}

int rottr_register_host_window(void *host, size_t size, void **outGuest)
{
    uintptr_t addr;
    size_t span;
    int i;

    if (host == NULL || size == 0) {
        return -1;
    }
    span = (size + ROTTR_GUEST_PAGE_SIZE - 1) & ~(size_t)(ROTTR_GUEST_PAGE_SIZE - 1);

    window_lock();
    if (g_window_next + span > ROTTR_WINDOW_LIMIT) {
        window_unlock();
        return -1;
    }
    for (i = 0; i < ROTTR_MAX_WINDOWS; i++) {
        if (!g_windows[i].used) {
            break;
        }
    }
    if (i == ROTTR_MAX_WINDOWS) {
        window_unlock();
        return -1;
    }
    addr = g_window_next;
    g_window_next += span;
    g_windows[i].used = 1;
    g_windows[i].guest = addr;
    g_windows[i].host = host;
    g_windows[i].size = size;
    atomic_fetch_add_explicit(&g_window_count, 1, memory_order_release);
    window_unlock();

    if (outGuest != NULL) {
        *outGuest = (void *)addr;
    }
    return 0;
}

void rottr_unregister_host_window(void *guest)
{
    int i;
    window_lock();
    for (i = 0; i < ROTTR_MAX_WINDOWS; i++) {
        if (g_windows[i].used && g_windows[i].guest == (uintptr_t)guest) {
            g_windows[i].used = 0;
            atomic_fetch_sub_explicit(&g_window_count, 1, memory_order_release);
            break;
        }
    }
    window_unlock();
}

static size_t host_page_size(void)
{
    long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? (size_t)ps : ROTTR_GUEST_PAGE_SIZE;
}

/* Best effort enforcement at host page granularity. The software page table
 * is the authoritative check, so this running on a 16 KB host page system is
 * just as correct as on a 4 KB host system. */
static void apply_mprotect(rottr_guest_mem *mem, size_t first_page,
                           size_t last_page, uint32_t prot)
{
    size_t hps = host_page_size();
    uintptr_t start = (uintptr_t)mem->base + first_page * ROTTR_GUEST_PAGE_SIZE;
    uintptr_t end = (uintptr_t)mem->base + (last_page + 1) * ROTTR_GUEST_PAGE_SIZE;
    uintptr_t mstart = start & ~(uintptr_t)(hps - 1);
    uintptr_t mend = (end + hps - 1) & ~(uintptr_t)(hps - 1);
    int mprot = PROT_NONE;
    if (prot & ROTTR_MEM_READ)  mprot |= PROT_READ;
    if (prot & ROTTR_MEM_WRITE) mprot |= PROT_WRITE;
    if (prot & ROTTR_MEM_EXEC)  mprot |= PROT_EXEC;
    if (mend > mstart) {
        (void)mprotect((void *)mstart, mend - mstart, mprot);
    }
}

/* Check that [addr, addr+size) lies inside the reservation, returning the
 * first and last 4 KB page indices. Overflow-safe. */
static int check_range(const rottr_guest_mem *mem, uintptr_t addr, size_t size,
                       size_t *first, size_t *last)
{
    uintptr_t base = (uintptr_t)mem->base;
    if (size == 0 || addr < base) {
        return -1;
    }
    if (addr - base > mem->size - size) {
        return -1;
    }
    *first = (addr - base) / ROTTR_GUEST_PAGE_SIZE;
    *last = (addr - base + size - 1) / ROTTR_GUEST_PAGE_SIZE;
    return 0;
}

rottr_guest_mem *rottr_guest_reserve(size_t size)
{
    rottr_guest_mem *mem;
    size_t page_count;
    size_t i;

    if (size == 0) {
        return NULL;
    }
    page_count = (size + ROTTR_GUEST_PAGE_SIZE - 1) / ROTTR_GUEST_PAGE_SIZE;

    mem = calloc(1, sizeof(*mem));
    if (mem == NULL) {
        return NULL;
    }
    /* Windows addresses are 64 KB aligned. mmap only guarantees host page
     * alignment (4 KB here, 16 KB on some Android devices), so reserve an
     * extra granularity and keep the aligned middle of the mapping. */
    {
        const size_t raw_size = size + ROTTR_ALLOC_GRANULARITY;
        void *raw = mmap((void*)0x10000000ULL, raw_size, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (raw == MAP_FAILED) {
            raw = mmap((void*)0x10000000ULL, raw_size, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        }
        if (raw == MAP_FAILED || (uintptr_t)raw > 0x7FFE0000ULL) {
            raw = mmap(NULL, raw_size, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        }
        uintptr_t aligned;
        if (raw == MAP_FAILED) {
            free(mem);
            return NULL;
        }
        aligned = ((uintptr_t)raw + ROTTR_ALLOC_GRANULARITY - 1) &
                  ~(uintptr_t)(ROTTR_ALLOC_GRANULARITY - 1);
        if (aligned > (uintptr_t)raw)
            munmap(raw, (size_t)(aligned - (uintptr_t)raw));
        {
            const uintptr_t tail = aligned + size;
            const uintptr_t raw_end = (uintptr_t)raw + raw_size;
            if (raw_end > tail)
                munmap((void *)tail, (size_t)(raw_end - tail));
        }
        mem->base = (void *)aligned;
    }
    mem->state = calloc(page_count, sizeof(*mem->state));
    mem->prot = calloc(page_count, sizeof(*mem->prot));
    mem->dirty = calloc(page_count, sizeof(*mem->dirty));
    if (mem->state == NULL || mem->prot == NULL || mem->dirty == NULL) {
        munmap(mem->base, size);
        free(mem->state);
        free(mem->prot);
        free(mem->dirty);
        free(mem);
        return NULL;
    }
    mem->size = size;
    mem->page_count = page_count;
    /* Epoch 0 would match a zero-filled cache entry: start at 1. */
    atomic_init(&mem->tlb_epoch, 1u);
    for (i = 0; i < ROTTR_TLB_ENTRIES; i++) {
        atomic_init(&mem->tlb[i], 0);
    }
    return mem;
}

void rottr_guest_release(rottr_guest_mem *mem)
{
    if (mem == NULL) {
        return;
    }
    table_lock();
    if (g_process_mem == mem) {
        g_process_mem = NULL;
    }
    table_unlock();
    /* Release any heap arenas backed by this guest memory. */
    rottr_heap_release_guest_memory(mem);
    if (mem->base != NULL) {
        munmap(mem->base, mem->size);
    }
    free(mem->state);
    free(mem->prot);
    free(mem->dirty);
    free(mem->regions);
    free(mem);
}

void *rottr_guest_base(rottr_guest_mem *mem)
{
    return mem == NULL ? NULL : mem->base;
}

/* First index whose base is not below `base`. */
static size_t lower_bound_region(const rottr_guest_mem *mem, uintptr_t base)
{
    size_t lo = 0;
    size_t hi = mem->region_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if ((uintptr_t)mem->regions[mid].BaseAddress < base)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Grow the sorted region table without imposing a fixed allocation cap. */
static int ensure_region_capacity(rottr_guest_mem *mem, size_t needed)
{
    size_t capacity;
    rottr_mem_region_info *grown;

    if (needed <= mem->region_capacity) {
        return 1;
    }
    capacity = mem->region_capacity != 0 ? mem->region_capacity
                                         : ROTTR_INITIAL_REGIONS;
    while (capacity < needed) {
        if (capacity > (size_t)-1 / 2) {
            return 0;
        }
        capacity *= 2;
    }
    if (capacity > (size_t)-1 / sizeof(*mem->regions)) {
        return 0;
    }
    grown = realloc(mem->regions, capacity * sizeof(*mem->regions));
    if (grown == NULL) {
        return 0;
    }
    mem->regions = grown;
    mem->region_capacity = capacity;
    return 1;
}

static size_t insert_region(rottr_guest_mem *mem,
                            const rottr_mem_region_info *region)
{
    const uintptr_t base = (uintptr_t)region->BaseAddress;
    const size_t at = lower_bound_region(mem, base);
    if (!ensure_region_capacity(mem, mem->region_count + 1)) {
        return (size_t)-1;
    }
    if (at < mem->region_count) {
        memmove(&mem->regions[at + 1], &mem->regions[at],
                (mem->region_count - at) * sizeof(*mem->regions));
    }
    mem->regions[at] = *region;
    mem->region_count++;
    return at;
}

static void remove_region_at(rottr_guest_mem *mem, size_t at)
{
    if (at + 1 < mem->region_count) {
        memmove(&mem->regions[at], &mem->regions[at + 1],
                (mem->region_count - at - 1) * sizeof(*mem->regions));
    }
    mem->region_count--;
}

/* Find the sorted region whose range contains `addr`. Returns -1 when none. */
static int find_region(const rottr_guest_mem *mem, uintptr_t addr)
{
    size_t idx;
    const size_t at = lower_bound_region(mem, addr);
    if (at < mem->region_count &&
        (uintptr_t)mem->regions[at].BaseAddress == addr) {
        idx = at;
    } else if (at == 0) {
        return -1;
    } else {
        idx = at - 1;
    }
    {
        const uintptr_t base = (uintptr_t)mem->regions[idx].BaseAddress;
        if (addr - base < mem->regions[idx].RegionSize) {
            return (int)idx;
        }
    }
    return -1;
}

/* True when [a, a+asz) and [b, b+bsz) overlap. */
static int regions_overlap(uintptr_t a, size_t asz, uintptr_t b, size_t bsz)
{
    return a < b + bsz && b < a + asz;
}

static size_t align_up64k(size_t size)
{
    return (size + ROTTR_ALLOC_GRANULARITY - 1) &
           ~(ROTTR_ALLOC_GRANULARITY - 1);
}

static uintptr_t align_down64k(uintptr_t value)
{
    return value & ~(uintptr_t)(ROTTR_ALLOC_GRANULARITY - 1);
}

static void * rottr_guest_reserve_region_unlocked(rottr_guest_mem *mem, void *addr, size_t size)
{
    size_t alloc_size;
    uintptr_t region_base;
    rottr_mem_region_info region;

    if (size == 0) {
        return NULL;
    }
    alloc_size = align_up64k(size);
    if (alloc_size == 0 || alloc_size < size) {
        return NULL; /* size overflowed 64 KB alignment */
    }

    if (addr != NULL) {
        if (((uintptr_t)addr & (ROTTR_ALLOC_GRANULARITY - 1)) != 0 ||
            (uintptr_t)addr < (uintptr_t)mem->base) {
            return NULL; /* unaligned base or before the reservation */
        }
        region_base = (uintptr_t)addr - (uintptr_t)mem->base;
        if (region_base > mem->size || alloc_size > mem->size - region_base) {
            return NULL; /* integer overflow / out of range */
        }
    } else {
        /* First fit over the sorted table, so released holes are reusable. */
        uintptr_t candidate = 0;
        size_t i;
        for (i = 0; i < mem->region_count; i++) {
            const uintptr_t rb =
                    (uintptr_t)mem->regions[i].BaseAddress -
                    (uintptr_t)mem->base;
            if (candidate + alloc_size <= rb) {
                break;
            }
            if (rb + mem->regions[i].RegionSize > candidate) {
                candidate = rb + mem->regions[i].RegionSize;
                candidate = align_up64k(candidate);
            }
        }
        region_base = candidate;
        if (region_base > mem->size || alloc_size > mem->size - region_base) {
            return NULL;
        }
    }
    {
        const uintptr_t host_base = (uintptr_t)mem->base + region_base;
        const size_t at = lower_bound_region(mem, host_base);
        if ((at > 0 &&
             host_base < (uintptr_t)mem->regions[at - 1].BaseAddress +
                                mem->regions[at - 1].RegionSize) ||
            (at < mem->region_count &&
             (uintptr_t)mem->regions[at].BaseAddress < host_base + alloc_size)) {
            return NULL; /* overlap */
        }
        region.BaseAddress = (void *)host_base;
        region.AllocationBase = (void *)host_base;
        region.AllocationProt = ROTTR_MEM_NONE;
        region.RegionSize = alloc_size;
        region.State = ROTTR_REGION_RESERVED;
        region.Protect = ROTTR_MEM_NONE;
        if (insert_region(mem, &region) == (size_t)-1) {
            return NULL;
        }
    }
    tlb_invalidate_one(mem);
    return (void *)((uintptr_t)mem->base + region_base);
}

void *rottr_guest_reserve_region(rottr_guest_mem *mem, void *addr, size_t size)
{
    void *result;
    table_lock();
    result = rottr_guest_reserve_region_unlocked(mem, addr, size);
    table_unlock();
    return result;
}

static int rottr_guest_release_region_unlocked(rottr_guest_mem *mem, void *addr, size_t size)
{
    int idx;
    size_t i;

    if (size != 0 || addr == NULL) {
        return -1;
    }
    idx = find_region(mem, (uintptr_t)addr);
    if (idx < 0 ||
        (uintptr_t)addr !=
            (uintptr_t)mem->regions[idx].BaseAddress) {
        return -1; /* not a known region base, or double free */
    }

    /* Decommit the pages the region touched. */
    {
        uintptr_t off = (uintptr_t)mem->regions[idx].BaseAddress -
                        (uintptr_t)mem->base;
        size_t first = off / ROTTR_GUEST_PAGE_SIZE;
        size_t last = (off + mem->regions[idx].RegionSize - 1) /
                      ROTTR_GUEST_PAGE_SIZE;
        for (i = first; i <= last; i++) {
            mem->state[i] = ROTTR_REGION_FREE;
            mem->prot[i] = ROTTR_MEM_NONE;
        }
        apply_mprotect(mem, first, last, ROTTR_MEM_NONE);
    }

    remove_region_at(mem, (size_t)idx);
    tlb_invalidate_one(mem);
    return 0;
}

int rottr_guest_release_region(rottr_guest_mem *mem, void *addr, size_t size)
{
    int result;
    table_lock();
    result = rottr_guest_release_region_unlocked(mem, addr, size);
    table_unlock();
    return result;
}

static int rottr_guest_query_region_unlocked(rottr_guest_mem *mem, uintptr_t addr,
                             rottr_mem_region_info *info)
{
    int idx = find_region(mem, addr);
    if (idx < 0) {
        return 0;
    }
    *info = mem->regions[idx];
    info->RegionSize -= addr - (uintptr_t)mem->regions[idx].BaseAddress;
    return 1;
}

int rottr_guest_query_region(rottr_guest_mem *mem, uintptr_t addr,
                             rottr_mem_region_info *info)
{
    int result;
    table_lock();
    result = rottr_guest_query_region_unlocked(mem, addr, info);
    table_unlock();
    return result;
}

static int rottr_guest_commit_pages_unlocked(rottr_guest_mem *mem, uintptr_t addr, size_t size)
{
    size_t first, last, i;

    if (check_range(mem, addr, size, &first, &last) != 0) {
        return -1;
    }
    if (((addr & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) ||
        (size & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    for (i = first; i <= last; i++) {
        mem->state[i] = ROTTR_REGION_COMMITTED;
        if (mem->prot[i] == ROTTR_MEM_NONE) {
            mem->prot[i] = ROTTR_MEM_READ | ROTTR_MEM_WRITE;
        }
    }
    /* Zero pages under read+write, then apply the final protection. */
    apply_mprotect(mem, first, last, ROTTR_MEM_READ | ROTTR_MEM_WRITE);
    {
        uintptr_t host = (uintptr_t)mem->base + (addr - (uintptr_t)mem->base);
        memset((void *)host, 0, size);
    }
    apply_mprotect(mem, first, last,
                   mem->prot[first]); /* best effort; software check is authoritative */
    tlb_invalidate_one(mem);
    return 0;
}

int rottr_guest_commit_pages(rottr_guest_mem *mem, uintptr_t addr, size_t size)
{
    int result;
    table_lock();
    result = rottr_guest_commit_pages_unlocked(mem, addr, size);
    table_unlock();
    return result;
}

static int rottr_guest_decommit_pages_unlocked(rottr_guest_mem *mem, uintptr_t addr,
                               size_t size)
{
    size_t first, last, i;

    if (check_range(mem, addr, size, &first, &last) != 0) {
        return -1;
    }
    if (((addr & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) ||
        (size & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    for (i = first; i <= last; i++) {
        mem->state[i] = ROTTR_REGION_FREE;
        mem->prot[i] = ROTTR_MEM_NONE;
    }
    apply_mprotect(mem, first, last, ROTTR_MEM_NONE);
    tlb_invalidate_one(mem);
    return 0;
}

int rottr_guest_decommit_pages(rottr_guest_mem *mem, uintptr_t addr,
                               size_t size)
{
    int result;
    table_lock();
    result = rottr_guest_decommit_pages_unlocked(mem, addr, size);
    table_unlock();
    return result;
}

static int rottr_guest_protect_pages_unlocked(rottr_guest_mem *mem, uintptr_t addr,
                              size_t size, uint32_t prot)
{
    size_t first, last, i;

    if (prot & ~(ROTTR_MEM_READ | ROTTR_MEM_WRITE | ROTTR_MEM_EXEC |
                 ROTTR_MEM_GUARD_INTERNAL)) {
        return -1;
    }
    if (check_range(mem, addr, size, &first, &last) != 0) {
        return -1;
    }
    if (((addr & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) ||
        (size & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) {
        return -1;
    }
    for (i = first; i <= last; i++) {
        mem->prot[i] = (uint8_t)prot;
    }
    apply_mprotect(mem, first, last, prot);
    tlb_invalidate_one(mem);
    return 0;
}

int rottr_guest_protect_pages(rottr_guest_mem *mem, uintptr_t addr,
                              size_t size, uint32_t prot)
{
    int result;
    table_lock();
    result = rottr_guest_protect_pages_unlocked(mem, addr, size, prot);
    table_unlock();
    return result;
}

int rottr_guest_translate(rottr_guest_mem *mem, uintptr_t addr, size_t size,
                          rottr_mem_result *result)
{
    size_t first, last;
    uintptr_t base = (uintptr_t)mem->base;

    if (check_range(mem, addr, size, &first, &last) != 0) {
        return 0;
    }
    result->host = (void *)(base + (addr - base));
    result->ok = 1;
    return 1;
}

int rottr_guest_check(rottr_guest_mem *mem, uintptr_t addr, size_t size,
                      uint32_t prot, rottr_mem_result *result)
{
    size_t first, last, i;

    /* F4: host-mapped GPU memory resolves through the window table first. */
    if (window_translate(addr, size, result)) {
        return 1;
    }
    if (check_range(mem, addr, size, &first, &last) != 0) {
        return 0;
    }
    /* S31: a single-page access served from the validated-page cache avoids a
     * second pass over the page table. Protection, commit and guard changes
     * bump tlb_epoch, so a stale entry is never used. */
    if (first == last && mem->page_count <= ROTTR_TLB_PAGE_MASK &&
        tlb_lookup(mem, first, prot)) {
        result->host = (void *)((uintptr_t)mem->base +
                                (addr - (uintptr_t)mem->base));
        result->ok = 1;
        return 1;
    }
    for (i = first; i <= last; i++) {
        if (mem->prot[i] & ROTTR_MEM_GUARD_INTERNAL) {
            /* One-shot guard page: record the fault address, clear the guard
             * bit and make the page accessible again. The guest exception
             * dispatcher consumes g_lastGuardAddress; stack-growth code calls
             * rottr_guest_commit_pages for the pages below the fault. */
            g_lastGuardAddress = (uintptr_t)mem->base +
                                 (uintptr_t)i * ROTTR_GUEST_PAGE_SIZE;
            mem->prot[i] &= (uint8_t)~ROTTR_MEM_GUARD_INTERNAL;
            apply_mprotect(mem, i, i, mem->prot[i]);
            tlb_invalidate_one(mem);
        }
        if (mem->state[i] != ROTTR_REGION_COMMITTED ||
            (mem->prot[i] & prot) != prot) {
            return 0;
        }
    }
    if (first == last && mem->page_count <= ROTTR_TLB_PAGE_MASK) {
        tlb_store(mem, first, mem->prot[first]);
    }
    result->host = (void *)((uintptr_t)mem->base + (addr - (uintptr_t)mem->base));
    result->ok = 1;
    return 1;
}

int rottr_guest_mark_written(rottr_guest_mem *mem, uintptr_t addr, size_t size)
{
    size_t first, last, i;

    if (check_range(mem, addr, size, &first, &last) != 0) {
        return -1;
    }
    for (i = first; i <= last; i++) {
        if (mem->state[i] == ROTTR_REGION_COMMITTED) {
            mem->dirty[i] = 1;
        }
    }
    return 0;
}

int rottr_guest_get_write_bitmap(rottr_guest_mem *mem, uint8_t *hostBuffer,
                                 size_t bufferSize)
{
    size_t bytes;

    if (mem == NULL || hostBuffer == NULL) {
        return -1;
    }
    bytes = mem->page_count;
    if (bufferSize < bytes) {
        bytes = bufferSize;
    }
    memcpy(hostBuffer, mem->dirty, bytes);
    return (int)bytes;
}

void rottr_guest_clear_write_bitmap(rottr_guest_mem *mem)
{
    if (mem != NULL && mem->dirty != NULL) {
        memset(mem->dirty, 0, mem->page_count);
    }
}

int rottr_guest_clear_write_range(rottr_guest_mem *mem, uintptr_t addr,
                                  size_t size)
{
    size_t first, last, i;

    if (check_range(mem, addr, size, &first, &last) != 0) {
        return -1;
    }
    for (i = first; i <= last; i++) {
        mem->dirty[i] = 0;
    }
    return 0;
}

int rottr_guest_take_guard(rottr_guest_mem *mem, uintptr_t addr, size_t size)
{
    size_t first, last, i;
    int hit = 0;

    if (check_range(mem, addr, size, &first, &last) != 0) {
        return 0;
    }
    for (i = first; i <= last; i++) {
        if (mem->prot[i] & ROTTR_MEM_GUARD_INTERNAL) {
            g_lastGuardAddress = (uintptr_t)mem->base +
                                 (uintptr_t)i * ROTTR_GUEST_PAGE_SIZE;
            mem->prot[i] &= (uint8_t)~ROTTR_MEM_GUARD_INTERNAL;
            apply_mprotect(mem, i, i, mem->prot[i]);
            tlb_invalidate_one(mem);
            hit = 1;
        }
    }
    return hit;
}

uintptr_t rottr_guest_last_guard_address(void)
{
    return g_lastGuardAddress;
}

void rottr_guest_clear_last_guard(void)
{
    g_lastGuardAddress = 0;
}

rottr_guest_mem *rottr_guest_reserve_sparse(size_t size)
{
    return rottr_guest_reserve(size);
}

size_t rottr_guest_size(const rottr_guest_mem *mem)
{
    return mem == NULL ? 0 : mem->size;
}

size_t rottr_guest_committed_bytes(const rottr_guest_mem *mem)
{
    if (mem == NULL || mem->state == NULL) return 0;
    size_t committed = 0;
    for (size_t i = 0; i < mem->page_count; ++i) {
        if (mem->state[i] == ROTTR_REGION_COMMITTED)
            committed += ROTTR_GUEST_PAGE_SIZE;
    }
    return committed;
}

int rottr_guest_read(rottr_guest_mem *mem, uintptr_t addr, void *dst,
                     size_t size)
{
    rottr_mem_result r;
    if (rottr_guest_check(mem, addr, size, ROTTR_MEM_READ, &r) != 1) {
        return -1;
    }
    memcpy(dst, r.host, size);
    return 0;
}

int rottr_guest_write(rottr_guest_mem *mem, uintptr_t addr, const void *src,
                      size_t size)
{
    rottr_mem_result r;
    if (rottr_guest_check(mem, addr, size, ROTTR_MEM_WRITE, &r) != 1) {
        return -1;
    }
    memcpy(r.host, src, size);
    (void)rottr_guest_mark_written(mem, addr, size);
    return 0;
}

/* ---- Windows API equivalents ---- */

static rottr_guest_mem *g_default_mem;
static uint32_t g_last_error;

static rottr_guest_mem * rottr_guest_default_mem_unlocked(void)
{
    if (g_process_mem != NULL) {
        return g_process_mem;
    }
    if (g_default_mem == NULL) {
        g_default_mem = rottr_guest_reserve(ROTTR_GUEST_DEFAULT_RANGE_SIZE);
        if (g_default_mem == NULL) {
            g_default_mem = rottr_guest_reserve(ROTTR_GUEST_FALLBACK_RANGE_SIZE);
        }
    }
    return g_default_mem;
}

void rottr_guest_bind_process_mem(rottr_guest_mem *mem)
{
    table_lock();
    g_process_mem = mem;
    table_unlock();
}

rottr_guest_mem *rottr_guest_default_mem(void)
{
    rottr_guest_mem *result;
    table_lock();
    result = rottr_guest_default_mem_unlocked();
    table_unlock();
    return result;
}

uint32_t rottr_GetLastError(void)
{
    return g_last_error;
}

void rottr_SetLastError(uint32_t error)
{
    g_last_error = error;
}

static uint32_t map_prot_in(uint32_t prot)
{
    uint32_t base;
    uint32_t result;

    if (prot & ~(0xFFu | ROTTR_PAGE_GUARD)) {
        /* Reject bits outside the valid Windows page-protection set. */
        return 0x80000000u;
    }
    base = prot & (uint32_t)~ROTTR_PAGE_GUARD;
    switch (base) {
    case ROTTR_PAGE_NOACCESS:          result = ROTTR_MEM_NONE; break;
    case ROTTR_PAGE_READONLY:          result = ROTTR_MEM_READ; break;
    case ROTTR_PAGE_READWRITE:         result = ROTTR_MEM_READ | ROTTR_MEM_WRITE; break;
    case ROTTR_PAGE_WRITECOPY:         result = ROTTR_MEM_READ | ROTTR_MEM_WRITE; break;
    case ROTTR_PAGE_EXECUTE:           result = ROTTR_MEM_EXEC; break;
    case ROTTR_PAGE_EXECUTE_READ:      result = ROTTR_MEM_EXEC | ROTTR_MEM_READ; break;
    case ROTTR_PAGE_EXECUTE_READWRITE: result = ROTTR_MEM_EXEC | ROTTR_MEM_READ | ROTTR_MEM_WRITE; break;
    case ROTTR_PAGE_EXECUTE_WRITECOPY: result = ROTTR_MEM_EXEC | ROTTR_MEM_READ | ROTTR_MEM_WRITE; break;
    default:                           return 0x80000000u; /* invalid marker */
    }
    if (prot & ROTTR_PAGE_GUARD) {
        result |= ROTTR_MEM_GUARD_INTERNAL;
    }
    return result;
}

static uint32_t map_prot_out(uint32_t prot)
{
    uint32_t guard = (prot & ROTTR_MEM_GUARD_INTERNAL) ? ROTTR_PAGE_GUARD : 0u;
    uint32_t base = prot & (uint32_t)~ROTTR_MEM_GUARD_INTERNAL;

    if (base == ROTTR_MEM_NONE) return ROTTR_PAGE_NOACCESS | guard;
    if (base == ROTTR_MEM_READ) return ROTTR_PAGE_READONLY | guard;
    if (base == (ROTTR_MEM_READ | ROTTR_MEM_WRITE)) return ROTTR_PAGE_READWRITE | guard;
    if (base == ROTTR_MEM_EXEC) return ROTTR_PAGE_EXECUTE | guard;
    if (base == (ROTTR_MEM_EXEC | ROTTR_MEM_READ)) return ROTTR_PAGE_EXECUTE_READ | guard;
    if (base == (ROTTR_MEM_EXEC | ROTTR_MEM_READ | ROTTR_MEM_WRITE))
        return ROTTR_PAGE_EXECUTE_READWRITE | guard;
    return ROTTR_PAGE_READWRITE | guard;
}

static void * rottr_VirtualAlloc_unlocked(void *addr, size_t size, uint32_t flAllocationType,
                         uint32_t flProt)
{
    rottr_guest_mem *mem = rottr_guest_default_mem();
    int commit, reserve;
    uint32_t prot;
    size_t alloc_size;
    uintptr_t region_base;
    size_t region_index;
    void *p;

    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    if (mem == NULL) {
        rottr_SetLastError(ROTTR_ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (size == 0) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return NULL;
    }
    prot = map_prot_in(flProt);
    if (prot == 0x80000000u) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return NULL;
    }
    /* MEM_RESET does not allocate anything: it promises that the contents of
     * committed pages are no longer important. The pages stay committed. */
    if (flAllocationType & ROTTR_MEM_RESET) {
        size_t first, last;
        if ((flAllocationType & (ROTTR_MEM_RESERVE | ROTTR_MEM_COMMIT)) != 0 ||
            addr == NULL ||
            check_range(mem, (uintptr_t)addr, size, &first, &last) != 0) {
            rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
            return NULL;
        }
        for (; first <= last; first++) {
            if (mem->state[first] != ROTTR_REGION_COMMITTED) {
                rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
                return NULL;
            }
        }
        rottr_SetLastError(ROTTR_ERROR_SUCCESS);
        return addr;
    }
    reserve = (flAllocationType & ROTTR_MEM_RESERVE) != 0;
    commit = (flAllocationType & ROTTR_MEM_COMMIT) != 0;
    if (!reserve && !commit) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return NULL;
    }
    /* Windows requires 64 KB granularity only for MEM_RESERVE addresses.
     * MEM_COMMIT inside an existing reservation is page-aligned; the game's
     * default heap commits at reservation + 0x1000, which a 64 KB check
     * rejected and turned into a fatal out-of-memory. */
    if (addr != NULL) {
        const uintptr_t alignment =
                reserve ? ROTTR_ALLOC_GRANULARITY : ROTTR_GUEST_PAGE_SIZE;
        if (((uintptr_t)addr & (alignment - 1)) != 0) {
            rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
            return NULL;
        }
    }
    /* A commit without a reservation and without an address names no memory. */
    if (commit && !reserve && addr == NULL) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return NULL;
    }
    alloc_size = reserve ? align_up64k(size)
                         : ((size + ROTTR_GUEST_PAGE_SIZE - 1) &
                            ~(size_t)(ROTTR_GUEST_PAGE_SIZE - 1));
    if (alloc_size == 0 || alloc_size < size) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (alloc_size > mem->size) {
        rottr_SetLastError(ROTTR_ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (addr != NULL) {
        region_base = (uintptr_t)addr;
    } else if (flAllocationType & ROTTR_MEM_TOP_DOWN) {
        /* Top-down: start at the highest 64 KB boundary that fits and step
         * below any region that overlaps the candidate. */
        uintptr_t candidate = align_down64k((uintptr_t)mem->size - alloc_size);
        int searching = 1;
        while (searching) {
            size_t i;
            searching = 0;
            for (i = 0; i < mem->region_count; i++) {
                uintptr_t rb = (uintptr_t)mem->regions[i].BaseAddress -
                               (uintptr_t)mem->base;
                uintptr_t re = rb + mem->regions[i].RegionSize;
                if (candidate < re && rb < candidate + alloc_size) {
                    if (rb < alloc_size) {
                        rottr_SetLastError(ROTTR_ERROR_NOT_ENOUGH_MEMORY);
                        return NULL;
                    }
                    candidate = align_down64k(rb - alloc_size);
                    searching = 1;
                    break;
                }
            }
        }
        region_base = candidate + (uintptr_t)mem->base;
    } else {
        /* Bottom-up first fit, scanning every gap so releases and top-down
         * allocations do not leave permanent holes. */
        uintptr_t candidate = 0;
        int searching = 1;
        while (searching) {
            size_t i;
            searching = 0;
            for (i = 0; i < mem->region_count; i++) {
                uintptr_t rb = (uintptr_t)mem->regions[i].BaseAddress -
                               (uintptr_t)mem->base;
                uintptr_t re = rb + mem->regions[i].RegionSize;
                if (candidate < re && rb < candidate + alloc_size) {
                    candidate = align_up64k((size_t)re);
                    searching = 1;
                    break;
                }
            }
        }
        region_base = candidate + (uintptr_t)mem->base;
    }
    {
        uintptr_t offset = region_base - (uintptr_t)mem->base;
        if (offset > mem->size || alloc_size > mem->size - offset) {
            rottr_SetLastError(ROTTR_ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
    }
    {
        /* Partial commit inside an existing reservation: Windows permits
         * MEM_COMMIT of any page-aligned sub-range of a reserved region. */
        int inside = find_region(mem, region_base);
        if (!reserve && commit && inside >= 0) {
            uintptr_t rb = (uintptr_t)mem->regions[inside].BaseAddress;
            uintptr_t re = rb + mem->regions[inside].RegionSize;
            if (region_base >= rb && alloc_size <= re - region_base &&
                (region_base & (ROTTR_GUEST_PAGE_SIZE - 1)) == 0) {
                uintptr_t off = region_base - (uintptr_t)mem->base;
                size_t first = off / ROTTR_GUEST_PAGE_SIZE;
                size_t last = first + alloc_size / ROTTR_GUEST_PAGE_SIZE - 1;
                size_t i;
                for (i = first; i <= last; i++) {
                    mem->state[i] = ROTTR_REGION_COMMITTED;
                    if (mem->prot[i] == ROTTR_MEM_NONE) {
                        mem->prot[i] = (uint8_t)prot;
                    }
                }
                apply_mprotect(mem, first, last, ROTTR_MEM_READ | ROTTR_MEM_WRITE);
                memset((void *)((uintptr_t)mem->base + off), 0, alloc_size);
                apply_mprotect(mem, first, last, prot);
                rottr_SetLastError(ROTTR_ERROR_SUCCESS);
                return (void *)region_base;
            }
        }
        /* A bare MEM_COMMIT must target memory reserved earlier. */
        if (!reserve && commit) {
            rottr_SetLastError(487); /* ERROR_INVALID_ADDRESS */
            return NULL;
        }
    }
    {
        /* Commit-in-place: the requested range lies inside an existing
         * reserved region. Reserving there again is an overlap; committing
         * extends the reservation in place with no new region. */
        int inside = find_region(mem, region_base);
        if (inside >= 0 &&
            region_base == (uintptr_t)mem->regions[inside].BaseAddress &&
            alloc_size <= mem->regions[inside].RegionSize) {
            if (reserve) {
                rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
                return NULL; /* overlap */
            }
            if (commit) {
                uintptr_t off = region_base - (uintptr_t)mem->base;
                size_t first = off / ROTTR_GUEST_PAGE_SIZE;
                size_t last = (off + alloc_size - 1) / ROTTR_GUEST_PAGE_SIZE;
                size_t i;
                for (i = first; i <= last; i++) {
                    mem->state[i] = ROTTR_REGION_COMMITTED;
                    if (mem->prot[i] == ROTTR_MEM_NONE) {
                        mem->prot[i] = (uint8_t)prot;
                    }
                }
                apply_mprotect(mem, first, last, ROTTR_MEM_READ | ROTTR_MEM_WRITE);
                {
                    uintptr_t host = (uintptr_t)mem->base + off;
                    memset((void *)host, 0, alloc_size);
                }
                apply_mprotect(mem, first, last, prot);
                mem->regions[inside].State = ROTTR_REGION_COMMITTED;
                mem->regions[inside].Protect = (uint8_t)prot;
            }
            rottr_SetLastError(ROTTR_ERROR_SUCCESS);
            return (void *)region_base;
        }
    }
    {
        size_t i;
        for (i = 0; i < mem->region_count; i++) {
            uintptr_t rb = (uintptr_t)mem->regions[i].BaseAddress;
            if (regions_overlap(region_base, alloc_size, rb,
                                mem->regions[i].RegionSize)) {
                rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
                return NULL; /* overlap */
            }
        }
    }
    {
        rottr_mem_region_info region;
        region.BaseAddress = (void *)region_base;
        region.AllocationBase = (void *)region_base;
        region.AllocationProt = prot;
        region.RegionSize = alloc_size;
        region.State = ROTTR_REGION_RESERVED;
        region.Protect = ROTTR_MEM_NONE;
        region_index = insert_region(mem, &region);
        if (region_index == (size_t)-1) {
            rottr_SetLastError(ROTTR_ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
    }

    if (commit) {
        uintptr_t off = region_base - (uintptr_t)mem->base;
        size_t first = off / ROTTR_GUEST_PAGE_SIZE;
        size_t last = (off + alloc_size - 1) / ROTTR_GUEST_PAGE_SIZE;
        size_t i;
        for (i = first; i <= last; i++) {
            mem->state[i] = ROTTR_REGION_COMMITTED;
            if (mem->prot[i] == ROTTR_MEM_NONE) {
                mem->prot[i] = (uint8_t)prot;
            }
        }
        apply_mprotect(mem, first, last, ROTTR_MEM_READ | ROTTR_MEM_WRITE);
        {
            uintptr_t host = (uintptr_t)mem->base + off;
            memset((void *)host, 0, alloc_size);
        }
        apply_mprotect(mem, first, last, prot);
        mem->regions[region_index].State = ROTTR_REGION_COMMITTED;
        mem->regions[region_index].Protect = (uint8_t)prot;
    }

    p = (void *)region_base;
    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    return p;
}

void *rottr_VirtualAlloc(void *addr, size_t size, uint32_t flAllocationType,
                         uint32_t flProt)
{
    void *result;
    table_lock();
    result = rottr_VirtualAlloc_unlocked(addr, size, flAllocationType, flProt);
    table_unlock();
    return result;
}

static int rottr_VirtualFree_unlocked(void *addr, size_t size, uint32_t flFreeType)
{
    rottr_guest_mem *mem = rottr_guest_default_mem();
    int idx;

    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    if (mem == NULL || addr == NULL) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return 0;
    }
    idx = find_region(mem, (uintptr_t)addr);
    if (idx < 0 ||
        (uintptr_t)addr != (uintptr_t)mem->regions[idx].BaseAddress) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return 0; /* unknown address or double free */
    }

    if (flFreeType == ROTTR_MEM_DECOMMIT) {
        uintptr_t off = (uintptr_t)addr - (uintptr_t)mem->base;
        size_t first = off / ROTTR_GUEST_PAGE_SIZE;
        size_t last = (off + mem->regions[idx].RegionSize - 1) /
                      ROTTR_GUEST_PAGE_SIZE;
        size_t i;
        for (i = first; i <= last; i++) {
            mem->state[i] = ROTTR_REGION_FREE;
            mem->prot[i] = ROTTR_MEM_NONE;
        }
        apply_mprotect(mem, first, last, ROTTR_MEM_NONE);
        mem->regions[idx].State = ROTTR_REGION_RESERVED;
        mem->regions[idx].Protect = ROTTR_MEM_NONE;
        rottr_SetLastError(ROTTR_ERROR_SUCCESS);
        return 1;
    }
    if (flFreeType == ROTTR_MEM_RELEASE) {
        if (size != 0) {
            rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
            return 0;
        }
        {
            uintptr_t off = (uintptr_t)addr - (uintptr_t)mem->base;
            size_t first = off / ROTTR_GUEST_PAGE_SIZE;
            size_t last = (off + mem->regions[idx].RegionSize - 1) /
                          ROTTR_GUEST_PAGE_SIZE;
            size_t i;
            for (i = first; i <= last; i++) {
                mem->state[i] = ROTTR_REGION_FREE;
                mem->prot[i] = ROTTR_MEM_NONE;
            }
            apply_mprotect(mem, first, last, ROTTR_MEM_NONE);
        }
        remove_region_at(mem, (size_t)idx);
        rottr_SetLastError(ROTTR_ERROR_SUCCESS);
        return 1;
    }
    rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
    return 0;
}

int rottr_VirtualFree(void *addr, size_t size, uint32_t flFreeType)
{
    int result;
    table_lock();
    result = rottr_VirtualFree_unlocked(addr, size, flFreeType);
    table_unlock();
    return result;
}

static int rottr_VirtualProtect_unlocked(void *addr, size_t size, uint32_t flNewProt,
                         uint32_t *lpflOldProt)
{
    rottr_guest_mem *mem = rottr_guest_default_mem();
    size_t first, last;
    uint32_t prot = map_prot_in(flNewProt);
    uint32_t old = ROTTR_MEM_NONE;

    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    if (mem == NULL || prot == 0x80000000u) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (check_range(mem, (uintptr_t)addr, size, &first, &last) != 0) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (((uintptr_t)addr & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0 ||
        (size & (ROTTR_GUEST_PAGE_SIZE - 1)) != 0) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return 0;
    }
    {
        size_t i;
        for (i = first; i <= last; i++) {
            if (mem->state[i] == ROTTR_REGION_COMMITTED) {
                old = mem->prot[i];
                break;
            }
        }
    }
    if (rottr_guest_protect_pages(mem, (uintptr_t)addr, size, prot) != 0) {
        rottr_SetLastError(ROTTR_ERROR_ACCESS_DENIED);
        return 0;
    }
    if (lpflOldProt != NULL) {
        *lpflOldProt = map_prot_out(old);
    }
    {
        const int idx = find_region(mem, (uintptr_t)addr);
        if (idx >= 0) {
            mem->regions[idx].Protect = (uint8_t)prot;
        }
    }
    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    return 1;
}

int rottr_VirtualProtect(void *addr, size_t size, uint32_t flNewProt,
                         uint32_t *lpflOldProt)
{
    int result;
    table_lock();
    result = rottr_VirtualProtect_unlocked(addr, size, flNewProt, lpflOldProt);
    table_unlock();
    return result;
}

static int rottr_VirtualQuery_unlocked(const void *addr, rottr_mem_region_info *buffer,
                       size_t length)
{
    rottr_guest_mem *mem = rottr_guest_default_mem();
    int idx;

    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    if (mem == NULL || buffer == NULL || length < sizeof(*buffer)) {
        rottr_SetLastError(ROTTR_ERROR_INVALID_PARAMETER);
        return 0;
    }
    idx = find_region(mem, (uintptr_t)addr);
    if (idx < 0) {
        buffer->BaseAddress = (void *)(uintptr_t)addr;
        buffer->AllocationBase = NULL;
        buffer->AllocationProt = ROTTR_PAGE_NOACCESS;
        buffer->RegionSize = 0;
        buffer->State = ROTTR_REGION_FREE;
        buffer->Protect = ROTTR_MEM_NONE;
        rottr_SetLastError(ROTTR_ERROR_SUCCESS);
        return (int)sizeof(*buffer);
    }
    *buffer = mem->regions[idx];
    buffer->RegionSize -= (uintptr_t)addr -
                          (uintptr_t)mem->regions[idx].BaseAddress;
    /* Report Windows-style protection constants. */
    buffer->Protect = map_prot_out(mem->regions[idx].Protect);
    buffer->AllocationProt = map_prot_out(mem->regions[idx].AllocationProt);
    rottr_SetLastError(ROTTR_ERROR_SUCCESS);
    return (int)sizeof(*buffer);
}

int rottr_VirtualQuery(const void *addr, rottr_mem_region_info *buffer,
                       size_t length)
{
    int result;
    table_lock();
    result = rottr_VirtualQuery_unlocked(addr, buffer, length);
    table_unlock();
    return result;
}
