// Frame-based guest SEH: a .pdata RUNTIME_FUNCTION whose UNWIND_INFO names
// __C_specific_handler data with one scope record. raiseGuestException must
// run the record's filter and transfer to the __except jump target, the path
// ROTTR's SetThreadName (RaiseException 0x406D1388) depends on.
#include "rottr/exception_dispatch.h"
#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_bridge.h"
#include "rottr/win32_host.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include "pe_fixture.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

// Layout (all inside one raw-backed .text section):
//   0x1000  function begin (4 bytes of code; range of the scope record)
//   0x1020  __except body: mov eax, 0x1234; hlt
//   0x1040  filter: mov eax, 1; ret  (EXCEPTION_EXECUTE_HANDLER)
//   0x1080  UNWIND_INFO + scope table
//   0x10c0   RUNTIME_FUNCTION (exception directory)
std::vector<uint8_t> sehImage() {
    pe_fixture::Builder builder(0x140000000ULL, 0x5000, 0x4000);
    builder.dll(true);
    builder.entry(0x1000);
    builder.section(".text", 0x1000, 0x1000, 0x400, 0x400, 0x60000020U);
    builder.directory(3 /* exception directory */, 0x10c0, 12);

    // __except body.
    builder.raw(0x420, {0xb8, 0x34, 0x12, 0x00, 0x00, 0xf4});
    // Filter returning EXCEPTION_EXECUTE_HANDLER.
    builder.raw(0x440, {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3});

    // UNWIND_INFO: version 1, flag EXCEPTION_HANDLER, no codes.
    builder.raw(0x480, {0x09, 0x00, 0x00, 0x00});
    // ExceptionHandler RVA (opaque to the dispatcher; scope data is used).
    builder.raw(0x484, {0x40, 0x10, 0x00, 0x00});
    // Scope table: count, then begin/end/handler/jump-target RVAs.
    builder.raw(0x488, {0x01, 0x00, 0x00, 0x00});
    builder.raw(0x48c, {0x00, 0x10, 0x00, 0x00});  // begin   0x1000
    builder.raw(0x490, {0x04, 0x10, 0x00, 0x00});  // end     0x1004
    builder.raw(0x494, {0x40, 0x10, 0x00, 0x00});  // filter  0x1040
    builder.raw(0x498, {0x20, 0x10, 0x00, 0x00});  // target  0x1020

    // RUNTIME_FUNCTION.
    builder.raw(0x4c0, {0x00, 0x10, 0x00, 0x00});
    builder.raw(0x4c4, {0x04, 0x10, 0x00, 0x00});
    builder.raw(0x4c8, {0x80, 0x10, 0x00, 0x00});
    return builder.build();
}

}  // namespace

int main() {
    constexpr size_t kGuestSize = 32ULL << 20U;
    rottr_guest_mem* memory = rottr_guest_reserve(kGuestSize);
    if (!expect(memory != nullptr, "reserve guest memory")) return 1;

    const uintptr_t guestBase =
            reinterpret_cast<uintptr_t>(rottr_guest_base(memory));
    rottr_mem_result region{};
    if (!expect(rottr_guest_translate(memory, guestBase, kGuestSize, &region) == 1,
                "translate guest memory") ||
        !expect(rottr_guest_commit_pages(memory, guestBase + 0xff000U,
                                         ROTTR_GUEST_PAGE_SIZE) == 0,
                "commit exception stack"))
        return 1;

    rottr::X64GuestMemory guest{guestBase,
                                static_cast<uint8_t*>(region.host), kGuestSize,
                                true, true};
    rottr_guest_bind_process_mem(memory);
    rottr::PeModuleRegistry registry(memory);
    const std::vector<uint8_t> bytes = sehImage();
    registry.setFileOpener([&](const std::string& name,
                               std::vector<uint8_t>& output) {
        if (name != "seh_test.dll") return false;
        output = bytes;
        return true;
    });
    std::string error;
    rottr::PeImage* image = registry.loadModule("seh_test.dll", &error);
    if (!expect(image != nullptr, "load synthetic image with .pdata")) {
        std::fprintf(stderr, "load error: %s\n", error.c_str());
        return 1;
    }
    rottr::setGuestModuleRegistry(&registry);
    rottr_cpu cpu{};
    const uint64_t exceptionAddress = image->base() + 0x1003;
    rottr_cpu_reset(&cpu, exceptionAddress, guestBase + 0xff800U);
    const bool handled = rottr::raiseGuestException(
            cpu, guest, 0x406d1388U, 0, exceptionAddress);
    if (!expect(handled, "scope-table handler must claim the exception") ||
        !expect(cpu.rip == image->base() + 0x1020,
                "handler must jump to the __except target") ||
        !expect(cpu.gpr[4] == guestBase + 0xff800U,
                "handler must keep the raising frame's stack pointer"))
        return 1;

    const auto result = rottr::runX64Exec(cpu, guest, 8);
    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "__except body must run") ||
        !expect(cpu.gpr[0] == 0x1234, "__except body result must be 0x1234"))
        return 1;

    rottr::setGuestModuleRegistry(nullptr);
    rottr_guest_bind_process_mem(nullptr);
    rottr_guest_release(memory);
    std::printf("SEH dispatch OK\n");
    return 0;
}
