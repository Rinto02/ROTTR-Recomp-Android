#include "rottr/native_helpers.h"

#include <cstring>

#include "rottr/guest_mem.h"

namespace rottr {
namespace {

constexpr size_t kChunk = 4096;

// Copy `count` bytes between two guest addresses, honouring overlap (memmove
// semantics). Returns 0 on success, -1 on fault.
int guestCopy(uint64_t dst, uint64_t src, uint64_t count) {
    rottr_guest_mem *mem = rottr_guest_default_mem();
    if (count == 0) return 0;
    if (dst == src) return 0;
    if (dst < src || dst - src >= count) {
        // No overlap: stream forward.
        unsigned char buf[kChunk];
        uint64_t done = 0;
        while (done < count) {
            size_t n = static_cast<size_t>(
                count - done > kChunk ? kChunk : count - done);
            if (rottr_guest_read(mem, static_cast<uintptr_t>(src + done), buf, n) != 0)
                return -1;
            if (rottr_guest_write(mem, static_cast<uintptr_t>(dst + done), buf, n) != 0)
                return -1;
            done += n;
        }
        return 0;
    }
    // Overlap: copy into a temporary buffer first.
    unsigned char *tmp = new unsigned char[count];
    uint64_t done = 0;
    int rc = 0;
    while (done < count) {
        size_t n = static_cast<size_t>(
            count - done > kChunk ? kChunk : count - done);
        if (rottr_guest_read(mem, static_cast<uintptr_t>(src + done), tmp + done, n) != 0) {
            rc = -1;
            break;
        }
        done += n;
    }
    if (rc == 0) {
        done = 0;
        while (done < count) {
            size_t n = static_cast<size_t>(
                count - done > kChunk ? kChunk : count - done);
            if (rottr_guest_write(mem, static_cast<uintptr_t>(dst + done), tmp + done, n) != 0) {
                rc = -1;
                break;
            }
            done += n;
        }
    }
    delete[] tmp;
    return rc;
}

uint64_t native_memcpy(uint64_t dst, uint64_t src, uint64_t count,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    guestCopy(dst, src, count);
    return dst;
}

uint64_t native_memmove(uint64_t dst, uint64_t src, uint64_t count,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    guestCopy(dst, src, count);
    return dst;
}

uint64_t native_memset(uint64_t dst, uint64_t value, uint64_t count,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    rottr_guest_mem *mem = rottr_guest_default_mem();
    unsigned char byte = static_cast<unsigned char>(value & 0xffu);
    unsigned char buf[kChunk];
    std::memset(buf, byte, sizeof(buf));
    uint64_t done = 0;
    while (done < count) {
        size_t n = static_cast<size_t>(
            count - done > kChunk ? kChunk : count - done);
        if (rottr_guest_write(mem, static_cast<uintptr_t>(dst + done), buf, n) != 0)
            break;
        done += n;
    }
    return dst;
}

uint64_t native_memcmp(uint64_t a, uint64_t b, uint64_t count,
                       uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    rottr_guest_mem *mem = rottr_guest_default_mem();
    unsigned char ba[kChunk], bb[kChunk];
    uint64_t done = 0;
    while (done < count) {
        size_t n = static_cast<size_t>(
            count - done > kChunk ? kChunk : count - done);
        if (rottr_guest_read(mem, static_cast<uintptr_t>(a + done), ba, n) != 0)
            return 0;
        if (rottr_guest_read(mem, static_cast<uintptr_t>(b + done), bb, n) != 0)
            return 0;
        for (size_t i = 0; i < n; ++i) {
            if (ba[i] != bb[i])
                return static_cast<int>(ba[i]) - static_cast<int>(bb[i]);
        }
        done += n;
    }
    return 0;
}

uint64_t native_strlen(uint64_t str, uint64_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t, uint64_t) {
    rottr_guest_mem *mem = rottr_guest_default_mem();
    unsigned char buf[kChunk];
    uint64_t total = 0;
    for (;;) {
        if (rottr_guest_read(mem, static_cast<uintptr_t>(str + total), buf,
                             sizeof(buf)) != 0)
            return total;
        for (size_t i = 0; i < sizeof(buf); ++i) {
            if (buf[i] == 0)
                return total + i;
        }
        total += sizeof(buf);
    }
}

uint64_t native_vsprintf(uint64_t, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t, uint64_t, uint64_t) {
    // The full printf-family formatting is provided by the guest CRT; this
    // recognized helper reports failure rather than producing wrong output.
    return 0;
}

struct HelperEntry {
    const char *name;
    NativeHelper fn;
};

constexpr HelperEntry kHelpers[] = {
    {"native_memcpy", &native_memcpy},
    {"native_memmove", &native_memmove},
    {"native_memset", &native_memset},
    {"native_memcmp", &native_memcmp},
    {"native_strlen", &native_strlen},
    {"native_vsprintf", &native_vsprintf},
};

bool iequals(const std::string &a, const char *b) {
    size_t n = std::strlen(b);
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

}  // namespace

NativeHelper recognizeNativeHelper(const std::string &name) {
    for (const auto &h : kHelpers) {
        if (iequals(name, h.name)) return h.fn;
    }
    return nullptr;
}

}  // namespace rottr