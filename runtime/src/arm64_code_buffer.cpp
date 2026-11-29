#include "rottr/arm64_code_buffer.h"

#include <cerrno>
#include <cstring>
#include <utility>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace rottr {
namespace arm64 {
namespace {

std::size_t pageSize() {
    const long size = sysconf(_SC_PAGESIZE);
    return size > 0 ? static_cast<std::size_t>(size) : 4096;
}

std::size_t roundUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

bool g_executableMemoryAvailable = true;

#if defined(__linux__) && defined(SYS_memfd_create)
int makeMemfd() {
    return static_cast<int>(syscall(SYS_memfd_create, "rottr_code", 0));
}
#else
int makeMemfd() { return -1; }
#endif

}  // namespace

ExecutableMemory::ExecutableMemory(std::size_t bytes) { allocate(bytes); }

ExecutableMemory::~ExecutableMemory() { release(); }

ExecutableMemory::ExecutableMemory(ExecutableMemory&& other) noexcept {
    *this = std::move(other);
}

ExecutableMemory& ExecutableMemory::operator=(ExecutableMemory&& other) noexcept {
    if (this != &other) {
        release();
        memory_ = other.memory_;
        rxView_ = other.rxView_;
        fd_ = other.fd_;
        capacity_ = other.capacity_;
        mapped_ = other.mapped_;
        writable_ = other.writable_;
        sealed_ = other.sealed_;
        other.memory_ = nullptr;
        other.rxView_ = nullptr;
        other.fd_ = -1;
        other.capacity_ = 0;
        other.mapped_ = 0;
        other.writable_ = false;
        other.sealed_ = false;
    }
    return *this;
}

bool ExecutableMemory::allocate(std::size_t bytes) {
    release();
    if (bytes == 0) return false;
    const std::size_t mapped = roundUp(bytes, pageSize());

    // Preferred: memfd_create + two views of the same fd (RW for writing, RX for
    // execution) so the buffer is never simultaneously writable and executable.
    int fd = makeMemfd();
    if (fd >= 0) {
        if (ftruncate(fd, static_cast<off_t>(mapped)) == 0) {
            void* rw = mmap(nullptr, mapped, PROT_READ | PROT_WRITE,
                            MAP_SHARED, fd, 0);
            void* rx = mmap(nullptr, mapped, PROT_READ | PROT_EXEC,
                            MAP_SHARED, fd, 0);
            if (rw != MAP_FAILED && rx != MAP_FAILED) {
                memory_ = rw;
                rxView_ = rx;
                fd_ = fd;
                capacity_ = bytes;
                mapped_ = mapped;
                writable_ = true;
                sealed_ = false;
                g_executableMemoryAvailable = true;
                return true;
            }
            if (rw != MAP_FAILED) munmap(rw, mapped);
            if (rx != MAP_FAILED) munmap(rx, mapped);
        }
        close(fd);
    }

    // Fallback: single RW mapping, sealed to RX via mprotect (needs RWX only
    // transiently). If even this fails (e.g. SELinux), disable translation.
    void* memory = mmap(nullptr, mapped, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        g_executableMemoryAvailable = false;
        return false;
    }
    memory_ = memory;
    rxView_ = memory;
    fd_ = -1;
    capacity_ = bytes;
    mapped_ = mapped;
    writable_ = true;
    sealed_ = false;
    g_executableMemoryAvailable = true;
    return true;
}

void ExecutableMemory::release() {
    if (rxView_ != nullptr && rxView_ != memory_ && mapped_ != 0)
        munmap(rxView_, mapped_);
    if (memory_ != nullptr && mapped_ != 0) munmap(memory_, mapped_);
    if (fd_ >= 0) close(fd_);
    memory_ = nullptr;
    rxView_ = nullptr;
    fd_ = -1;
    capacity_ = 0;
    mapped_ = 0;
    writable_ = false;
    sealed_ = false;
}

bool ExecutableMemory::write(std::size_t offset, const void* source,
                             std::size_t bytes) {
    if (!writable_ || memory_ == nullptr || source == nullptr) return false;
    if (offset > capacity_ || bytes > capacity_ - offset) return false;
    std::memcpy(static_cast<uint8_t*>(memory_) + offset, source, bytes);
    return true;
}

bool ExecutableMemory::writeWords(std::size_t offset, const uint32_t* words,
                                  std::size_t count) {
    if (words == nullptr) return false;
    if (count > static_cast<std::size_t>(-1) / sizeof(uint32_t)) return false;
    return write(offset, words, count * sizeof(uint32_t));
}

bool ExecutableMemory::seal() {
    if (memory_ == nullptr) return false;
    if (sealed_) return true;
    // Dual mapping: the RX view already exists; nothing to mprotect.
    if (!dualMapped()) {
        if (mprotect(memory_, mapped_, PROT_READ | PROT_EXEC) != 0) {
            g_executableMemoryAvailable = false;
            return false;
        }
    }
    writable_ = false;
    sealed_ = true;
    flushInstructionCache();
    return true;
}

bool ExecutableMemory::unseal() {
    if (memory_ == nullptr) return false;
    if (!sealed_) {
        writable_ = true;
        return true;
    }
    if (!dualMapped()) {
        if (mprotect(memory_, mapped_, PROT_READ | PROT_WRITE) != 0) return false;
    }
    writable_ = true;
    sealed_ = false;
    return true;
}

void ExecutableMemory::flushInstructionCache() {
    if (memory_ == nullptr) return;
#if defined(__GNUC__) || defined(__clang__)
    __builtin___clear_cache(static_cast<char*>(memory_),
                            static_cast<char*>(memory_) + mapped_);
#else
#error "no instruction-cache flush primitive for this compiler"
#endif
}

void* ExecutableMemory::entry(std::size_t offset) const {
    void* base = (sealed_ && rxView_ != nullptr) ? rxView_ : memory_;
    if (base == nullptr || offset >= capacity_) return nullptr;
    return static_cast<uint8_t*>(base) + offset;
}

bool arm64ExecutableMemoryAvailable() { return g_executableMemoryAvailable; }

}  // namespace arm64
}  // namespace rottr