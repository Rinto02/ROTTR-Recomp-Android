// The game runs inside the process memory that startup reserves. Pointers that
// Windows APIs hand to the guest must come from that same memory, or the CPU
// backend cannot read them (device boot: GetEnvironmentStringsW inside
// bink2w64.dll DllMain).
#include "rottr/guest_mem.h"

#include <cstdint>
#include <cstdio>

#define API(name) extern "C" uint64_t name(uint64_t, uint64_t, uint64_t, \
    uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)
API(host_GetEnvironmentStringsW);
API(host_VirtualAlloc);

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}
bool inside(rottr_guest_mem* mem, uint64_t address) {
    const uint64_t base = reinterpret_cast<uint64_t>(rottr_guest_base(mem));
    return address >= base && address - base < rottr_guest_size(mem);
}
}  // namespace

int main() {
    // Create the fallback memory first, as happens when anything touches it
    // before the game starts.
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    rottr_guest_mem* process = rottr_guest_reserve(256ull << 20);
    check(fallback != nullptr && process != nullptr, "reservations");
    if (failures) return 1;

    rottr_guest_bind_process_mem(process);
    check(rottr_guest_default_mem() == process, "bound memory is the default");

    const uint64_t env = host_GetEnvironmentStringsW(0, 0, 0, 0, 0, 0, 0, 0);
    check(env != 0 && inside(process, env),
          "GetEnvironmentStringsW returns a process-memory pointer");
    uint16_t first = 0;
    check(rottr_guest_read(process, env, &first, sizeof(first)) == 0 && first != 0,
          "environment block is readable through process memory");

    const uint64_t page = host_VirtualAlloc(
            0, 4096, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, ROTTR_PAGE_READWRITE,
            0, 0, 0, 0);
    check(page != 0 && inside(process, page),
          "VirtualAlloc returns a process-memory pointer");

    // Releasing the process memory must not leave a dangling default.
    rottr_guest_release(process);
    check(rottr_guest_default_mem() == fallback, "release unbinds");

    if (failures == 0) std::printf("process memory: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
