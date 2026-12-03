// S31: interpreter speed-up. Covers the fused compare-and-branch step, the
// self-modifying-code safety of the decode cache, budget exactness, and prints
// the measured instructions-per-second with and without fusion so the speed-up
// is a real number rather than a claim.
#include "rottr/x64_bridge.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

struct Program {
    std::array<uint8_t, 512> code{};
    size_t at = 0;

    void bytes(std::initializer_list<uint8_t> values) {
        for (const uint8_t value : values) code[at++] = value;
    }
    void u32(uint32_t value) {
        for (int i = 0; i < 4; ++i) code[at++] = static_cast<uint8_t>(value >> (8 * i));
    }
    void u64(uint64_t value) {
        for (int i = 0; i < 8; ++i) code[at++] = static_cast<uint8_t>(value >> (8 * i));
    }
    void patch8(size_t offset, int32_t value) {
        code[offset] = static_cast<uint8_t>(value);
    }
    void patch32(size_t offset, int32_t value) {
        for (int i = 0; i < 4; ++i)
            code[offset + i] = static_cast<uint8_t>(static_cast<uint32_t>(value) >> (8 * i));
    }
};

// Loop program: rax counts 1..5 while `jl` and `jne` are taken and not taken.
Program comparisonLoop() {
    Program p;
    p.bytes({0x48, 0xc7, 0xc0}); p.u32(0);           // mov rax, 0
    p.bytes({0x48, 0xc7, 0xc1}); p.u32(5);           // mov rcx, 5
    const size_t loop = p.at;
    p.bytes({0x48, 0x83, 0xc0, 0x01});               // add rax, 1
    p.bytes({0x48, 0x83, 0xf8, 0x03});               // cmp rax, 3
    p.bytes({0x7c, 0x00});                           // jl loop
    p.patch8(p.at - 1, static_cast<int32_t>(loop) -
                            static_cast<int32_t>(p.at));
    p.bytes({0x48, 0x83, 0xf8, 0x05});               // cmp rax, 5
    p.bytes({0x75, 0x00});                           // jne loop
    p.patch8(p.at - 1, static_cast<int32_t>(loop) -
                            static_cast<int32_t>(p.at));
    p.bytes({0xf4});                                 // hlt
    return p;
}

// Writes 2 over the immediate byte of `mov eax, 1` and jumps back to it, so the
// second pass only reaches HLT if the decode cache noticed the write.
Program selfModifying() {
    Program p;
    p.bytes({0xb8, 0x01, 0x00, 0x00, 0x00});         // mov eax, 1
    p.bytes({0x48, 0xbb}); p.u64(0x1001);            // mov rbx, 0x1001
    p.bytes({0x83, 0xf8, 0x01});                     // cmp eax, 1
    p.bytes({0x75, 0x00});                           // jne done
    const size_t jne = p.at - 1;
    p.bytes({0xc6, 0x03, 0x02});                     // mov byte [rbx], 2
    p.bytes({0xe9, 0x00, 0x00, 0x00, 0x00});         // jmp 0
    p.patch32(p.at - 4, static_cast<int32_t>(0) -
                            static_cast<int32_t>(p.at));
    const size_t done = p.at;
    p.bytes({0xf4});                                 // hlt
    p.patch8(jne, static_cast<int32_t>(done) -
                      static_cast<int32_t>(jne + 1));
    return p;
}

struct Outcome {
    uint64_t executed = 0;
    rottr::X64StopReason reason = rottr::X64StopReason::InvalidCpuState;
    rottr_cpu cpu{};
};

Outcome run(const Program& program, uint64_t budget) {
    std::array<uint8_t, 512> memory{};
    std::memcpy(memory.data(), program.code.data(), program.at);
    rottr::X64GuestMemory guest{0x1000, memory.data(), memory.size(), true, true};
    Outcome out;
    rottr_cpu_reset(&out.cpu, 0x1000,
                    static_cast<uint64_t>(0x1000 + memory.size() - 16));
    const auto result = rottr::runX64Exec(out.cpu, guest, budget);
    out.executed = result.instructionsExecuted;
    out.reason = result.reason;
    return out;
}

Outcome runFresh(const Program& program, uint64_t budget) {
    rottr::resetX64ExecutionStop();
    rottr::resetExitRequest();
    return run(program, budget);
}

// Same loop as the S31 benchmark: a compare immediately followed by a branch.
Program throughputLoop(uint64_t iterations) {
    Program p;
    p.bytes({0x48, 0xb9}); p.u64(iterations);        // mov rcx, iterations
    const size_t loop = p.at;
    p.bytes({0x48, 0x83, 0xc0, 0x01});               // add rax, 1
    p.bytes({0x48, 0x39, 0xc8});                     // cmp rax, rcx
    p.bytes({0x75, 0x00});                           // jne loop
    p.patch8(p.at - 1, static_cast<int32_t>(loop) -
                            static_cast<int32_t>(p.at));
    p.bytes({0xf4});                                 // hlt
    return p;
}

// One timed run of the throughput loop. Returns instructions per second, or 0
// when the loop did not produce its expected result.
double measureOnce(const Program& program, uint64_t iterations,
                   bool disableFusion, uint64_t& executed, uint64_t& fused) {
    if (disableFusion) setenv("ROTTR_X64_NO_FUSION", "1", 1);
    else unsetenv("ROTTR_X64_NO_FUSION");
    rottr::resetX64ExecutionStop();
    rottr::resetExitRequest();
    const uint64_t before = rottr::x64ExecFusedBranchCount();
    const auto start = std::chrono::steady_clock::now();
    const Outcome out = run(program, iterations * 3 + 16);
    const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    unsetenv("ROTTR_X64_NO_FUSION");
    if (out.reason != rottr::X64StopReason::Halted) {
        std::fprintf(stderr, "throughput loop did not halt: %s\n",
                     rottr::describeX64StopReason(out.reason));
        return 0;
    }
    if (out.cpu.gpr[0] != iterations) {
        std::fprintf(stderr, "throughput loop result mismatch: %llu\n",
                     static_cast<unsigned long long>(out.cpu.gpr[0]));
        return 0;
    }
    fused = rottr::x64ExecFusedBranchCount() - before;
    executed = out.executed;
    return seconds > 0 ? static_cast<double>(out.executed) / seconds : 0;
}

}  // namespace

int main() {
    if (!expect(rottr::x64ExecIsDefaultBackend(),
                "executor must be the default backend in this build"))
        return 1;

    // ---- Fused compare-and-branch: same results as the unfused path ----
    const Program loop = comparisonLoop();
    const uint64_t fusedBefore = rottr::x64ExecFusedBranchCount();
    const Outcome fused = runFresh(loop, 64);
    const uint64_t fusedCount = rottr::x64ExecFusedBranchCount() - fusedBefore;
    setenv("ROTTR_X64_NO_FUSION", "1", 1);
    const Outcome unfused = runFresh(loop, 64);
    unsetenv("ROTTR_X64_NO_FUSION");
    if (!expect(fused.reason == rottr::X64StopReason::Halted,
                "fused loop must halt") ||
        !expect(fused.cpu.gpr[0] == 5, "fused loop must leave rax == 5") ||
        !expect(fused.executed == 24, "fused loop must execute 24 instructions") ||
        !expect(fusedCount == 8, "eight conditional branches must be fused") ||
        !expect(unfused.cpu.gpr[0] == fused.cpu.gpr[0] &&
                        unfused.cpu.rip == fused.cpu.rip &&
                        unfused.executed == fused.executed,
                "fusion must not change the loop result")) {
        std::fprintf(stderr, "  fused: rax=%llu executed=%llu fused=%llu\n",
                     static_cast<unsigned long long>(fused.cpu.gpr[0]),
                     static_cast<unsigned long long>(fused.executed),
                     static_cast<unsigned long long>(fusedCount));
        return 1;
    }

    // ---- Budget is still exact when the branch fusion would add a step ----
    {
        const Outcome out = runFresh(loop, 22);
        if (!expect(out.reason == rottr::X64StopReason::InstructionBudgetExceeded,
                    "budget stop must be reported") ||
            !expect(out.executed == 22, "fusion must not overshoot the budget"))
            return 1;
    }

    // ---- Self-modifying code must never run a stale decode ----
    {
        const Program smc = selfModifying();
        const Outcome out = runFresh(smc, 32);
        if (!expect(out.reason == rottr::X64StopReason::Halted,
                    "self-modifying program must halt (stale code would loop)") ||
            !expect(out.cpu.gpr[0] == 2,
                    "self-modifying write must change the next decode") ||
            !expect(out.executed == 11,
                    "self-modifying program must execute exactly 11 instructions")) {
            std::fprintf(stderr, "  smc: reason=%s rax=%llu executed=%llu\n",
                         rottr::describeX64StopReason(out.reason),
                         static_cast<unsigned long long>(out.cpu.gpr[0]),
                         static_cast<unsigned long long>(out.executed));
            return 1;
        }
    }

    // ---- Measured throughput with and without fusion ----
    {
        constexpr uint64_t kIterations = 1000000;
        const Program program = throughputLoop(kIterations);
        uint64_t fusedExecuted = 0, fusedBranches = 0;
        uint64_t plainExecuted = 0, plainBranches = 0;
        double fusedRate = 0;
        double plainRate = 0;
        // Alternate the modes so CPU frequency drift does not favour one side.
        for (int repetition = 0; repetition < 3; ++repetition) {
            double rate = measureOnce(program, kIterations, false,
                                      fusedExecuted, fusedBranches);
            if (rate > fusedRate) fusedRate = rate;
            rate = measureOnce(program, kIterations, true,
                               plainExecuted, plainBranches);
            if (rate > plainRate) plainRate = rate;
        }
        std::printf("S31 throughput: fused %.0f instructions/s, "
                    "unfused %.0f instructions/s (%.1f%% faster)\n",
                    fusedRate, plainRate,
                    plainRate > 0 ? (fusedRate / plainRate - 1.0) * 100.0 : 0.0);
        if (!expect(fusedRate > 0 && plainRate > 0,
                    "both throughput runs must complete") ||
            !expect(fusedExecuted == plainExecuted,
                    "fusion must execute the same number of instructions") ||
            !expect(fusedBranches > 0 && plainBranches == 0,
                    "fusion counter must follow the A/B switch"))
            return 1;
    }

    std::puts("OK");
    return 0;
}
