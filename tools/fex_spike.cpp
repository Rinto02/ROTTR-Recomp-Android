// S32: FEXCore throughput spike.
//
// Answers one question with a number: how fast is FEXCore's ARM64 JIT on this
// device? It runs a counted loop in an identity-mapped guest page (the only
// mapping model FEXCore supports) and reports millions of guest instructions
// per second.
//
// This is deliberately not the Win32 path yet: rottr's guest memory is not
// identity-mapped, so runX64OnFexCore still refuses to execute (see
// runtime/src/fex_backend.cpp). The spike measures the core itself so the
// >=300 MIPS decision has data behind it.
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/fextl/memory.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

// FEX::Common provides the CPU feature detection FEXCore needs; it is not part
// of the core's public headers, so the one entry point is declared here.
FEXCore::HostFeatures FetchHostFeatures(bool Is64BitMode);

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint64_t kGuestBase = 0x40000000ULL;
constexpr uint32_t kIterations = 2000000;  // 2,000,000 loop trips
constexpr double kInstructionsPerIteration = 3.0;  // inc + cmp + jne

// xor eax, eax; inc rax; cmp rax, imm32; jne -8; hlt
void emitLoop(uint8_t* code) {
    size_t at = 0;
    code[at++] = 0x48; code[at++] = 0x31; code[at++] = 0xC0;  // xor rax, rax
    code[at++] = 0x48; code[at++] = 0x83; code[at++] = 0xC0;  // inc rax
    code[at++] = 0x01;
    code[at++] = 0x48; code[at++] = 0x3D;                     // cmp rax, imm32
    std::memcpy(&code[at], &kIterations, sizeof(kIterations));
    at += sizeof(kIterations);
    code[at++] = 0x75; code[at++] = 0xF8;                     // jne -8
    code[at++] = 0xF4;                                        // hlt
}

}  // namespace

int main() {
    const long pageSize = ::sysconf(_SC_PAGESIZE);
    void* code = ::mmap(reinterpret_cast<void*>(kGuestBase),
                        static_cast<size_t>(pageSize) * 2,
                        PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1,
                        0);
    if (code == MAP_FAILED || reinterpret_cast<uint64_t>(code) != kGuestBase) {
        std::puts("SKIP: could not reserve an identity-mapped guest page; "
                  "the spike needs MAP_FIXED_NOREPLACE at 0x40000000");
        return 77;
    }
    std::memset(code, 0, static_cast<size_t>(pageSize) * 2);
    emitLoop(static_cast<uint8_t*>(code));

    FEXCore::HostFeatures features = FetchHostFeatures(true);
    auto context = FEXCore::Context::Context::CreateNewContext(features);
    if (!context) {
        std::puts("FAIL: FEXCore CreateNewContext returned null");
        return 1;
    }
    if (!context->InitCore()) {
        std::puts("FAIL: FEXCore InitCore failed");
        return 1;
    }

    FEXCore::Core::CPUState state{};
    state.rip = kGuestBase;
    FEXCore::Core::InternalThreadState* thread = context->CreateThread(&state);
    if (thread == nullptr) {
        std::puts("FAIL: FEXCore CreateThread failed");
        return 1;
    }

    const auto start = Clock::now();
    context->ExecuteThread(thread);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             Clock::now() - start)
                                 .count();

    context->DestroyThread(thread);
    ::munmap(code, static_cast<size_t>(pageSize) * 2);

    if (elapsed <= 0) {
        std::puts("FAIL: FEXCore returned without measurable time");
        return 1;
    }
    const double seconds = static_cast<double>(elapsed) / 1e9;
    const double instructions = kIterations * kInstructionsPerIteration;
    const double mips = instructions / seconds / 1e6;
    std::printf("FEXCore: %.0f instructions in %lldms = %.2f MIPS\n",
                instructions, static_cast<long long>(elapsed / 1000000), mips);
    std::printf("FEXCore: %s the 300 MIPS target\n",
                mips >= 300.0 ? "meets" : "below");
    return mips >= 300.0 ? 0 : 2;
}
