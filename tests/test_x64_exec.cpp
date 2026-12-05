// Covers the executor that runX64Backend uses for the game (ROTTR_X64_EXEC).
// The other x64 tests reach the same backend through runX64ForTest; these
// direct cases keep the device instruction, partial registers, ALU and
// unsupported-instruction report independently pinned to runX64Exec.
#include "rottr/boot_report.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}

int main() {
    if (!expect(rottr::x64ExecIsDefaultBackend(),
                "runX64Backend must dispatch to the executor in this build"))
        return 1;

    std::array<uint8_t, 256> memory{};
    rottr::X64GuestMemory guest{0x1000, memory.data(), memory.size(), true, true};
    rottr_cpu cpu{};

    // mov rax, 7; mov rcx, 5; add rax, rcx; hlt
    {
        constexpr uint8_t code[] = {
            0x48,0xb8,7,0,0,0,0,0,0,0,
            0x48,0xb9,5,0,0,0,0,0,0,0,
            0x48,0x01,0xc8,
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "executor must run MOV/ADD and stop at HLT") ||
            !expect(cpu.gpr[0] == 12, "executor ADD must produce 12"))
            return 1;
    }

    // Two-operand IMUL multiplies the destination by the SOURCE operand
    // (ops[1]); the CRT's calloc relies on it: imul rbx, r8.
    {
        constexpr uint8_t code[] = {
            0x49,0x0f,0xaf,0xd8,       // imul rbx, r8
            0x6b,0xc9,0xfd,            // imul ecx, ecx, -3
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        cpu.gpr[3] = 1;      // rbx
        cpu.gpr[8] = 0x3c8;  // r8
        cpu.gpr[1] = 7;      // rcx
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "imul test must reach HLT") ||
            !expect(cpu.gpr[3] == 0x3c8,
                    "imul rbx, r8 must multiply by the source operand") ||
            !expect((cpu.gpr[1] & 0xffffffffULL) == 0xffffffebULL,
                    "imul ecx, ecx, -3 must give -21"))
            return 1;
    }

    // PMOVMSKB / MOVMSKPS read their XMM source (operand 1) into a GPR; the
    // string scanners in stream_engine.dll depend on PMOVMSKB.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0xd7,0xc1,       // pmovmskb eax, xmm1
            0x0f,0x50,0xd1,            // movmskps edx, xmm1
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[1], 0, 16);
        cpu.xmm[1][0] = 0x80; cpu.xmm[1][3] = 0xff;   // bytes 0 and 3 negative
        cpu.xmm[1][7] = 0x81; cpu.xmm[1][15] = 0x80;  // dword 1 and dword 3 sign
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "pmovmskb/movmskps must execute") ||
            !expect(cpu.gpr[0] == 0x8089ULL, "pmovmskb mask must be 0x8089") ||
            !expect(cpu.gpr[2] == 0xbULL, "movmskps mask must be 0xb"))
            return 1;
    }

    // CVTTPD2DQ stopped the phone boot in a game DLL after the heap fix.
    // Both packed double->int32 conversions write two dwords and zero the
    // upper half; only CVTTPD2DQ truncates while CVTPD2DQ rounds to nearest.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0xe6,0xc2,       // cvttpd2dq xmm0, xmm2
            0xf2,0x0f,0xe6,0xca,       // cvtpd2dq  xmm1, xmm2
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const double values[2] = {-1.9, 2.9};
        std::memcpy(cpu.xmm[2], values, sizeof(values));
        std::memset(cpu.xmm[0], 0xff, 16);
        std::memset(cpu.xmm[1], 0xff, 16);
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        int32_t truncated[4] = {};
        int32_t rounded[4] = {};
        std::memcpy(truncated, cpu.xmm[0], sizeof(truncated));
        std::memcpy(rounded, cpu.xmm[1], sizeof(rounded));
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "cvttpd2dq/cvtpd2dq must execute") ||
            !expect(truncated[0] == -1 && truncated[1] == 2,
                    "cvttpd2dq must truncate toward zero") ||
            !expect(rounded[0] == -2 && rounded[1] == 3,
                    "cvtpd2dq must round to nearest") ||
            !expect(truncated[2] == 0 && truncated[3] == 0 &&
                    rounded[2] == 0 && rounded[3] == 0,
                    "packed double->int32 must zero the upper 64 bits"))
            return 1;
    }

    // MOVD/MOVQ from an XMM register to a GPR or memory read operand 1.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0x7e,0xc8,                   // movd eax, xmm1
            0x66,0x48,0x0f,0x7e,0xca,              // movq rdx, xmm1
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        for (int i = 0; i < 16; ++i) cpu.xmm[1][i] = static_cast<uint8_t>(0x11 * (i + 1) & 0xff);
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "movd/movq xmm->gpr must execute") ||
            !expect((cpu.gpr[0] & 0xffffffffULL) == 0x44332211ULL,
                    "movd eax, xmm1 must copy the low dword") ||
            !expect(cpu.gpr[2] == 0x8877665544332211ULL,
                    "movq rdx, xmm1 must copy the low qword"))
            return 1;
    }

    // Shifts by an immediate: psrlq xmm3, 0x34 (66 0F 73 D3 34) stopped the
    // phone boot inside ucrtbase; psllq/psrld/pslld/psrlw use the same form.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0x73,0xd3,0x34,   // psrlq xmm3, 0x34
            0x66,0x0f,0x73,0xf4,0x04,   // psllq xmm4, 4
            0x66,0x0f,0x72,0xd5,0x08,   // psrld xmm5, 8
            0x66,0x0f,0x71,0xf6,0x04,   // psllw xmm6, 4
            0x66,0x0f,0x71,0xd7,0x04,   // psrlw xmm7, 4
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const uint64_t q = 0x8040201008040201ULL;
        std::memcpy(cpu.xmm[3], &q, 8); std::memcpy(cpu.xmm[3] + 8, &q, 8);
        std::memcpy(cpu.xmm[4], &q, 8); std::memcpy(cpu.xmm[4] + 8, &q, 8);
        const uint32_t d = 0xff000001U;
        for (int i = 0; i < 4; ++i) std::memcpy(cpu.xmm[5] + 4 * i, &d, 4);
        const uint16_t w = 0x0f01U;
        for (int i = 0; i < 8; ++i) { std::memcpy(cpu.xmm[6] + 2 * i, &w, 2); std::memcpy(cpu.xmm[7] + 2 * i, &w, 2); }
        const auto result = rottr::runX64Exec(cpu, guest, 10);
        uint16_t r6[8], r7[8]; std::memcpy(r6, cpu.xmm[6], 16); std::memcpy(r7, cpu.xmm[7], 16);
        uint64_t r3[2], r4[2]; uint32_t r5[4];
        std::memcpy(r3, cpu.xmm[3], 16); std::memcpy(r4, cpu.xmm[4], 16); std::memcpy(r5, cpu.xmm[5], 16);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "shift-by-immediate must execute") ||
            !expect(r3[0] == (q >> 0x34) && r3[1] == (q >> 0x34), "psrlq xmm, 0x34") ||
            !expect(r4[0] == (q << 4) && r4[1] == (q << 4), "psllq xmm, 4") ||
            !expect(r5[0] == 0x00ff0000U && r5[3] == 0x00ff0000U, "psrld xmm, 8") ||
            !expect(r6[0] == 0xf010U && r6[7] == 0xf010U, "psllw xmm, 4 shifts 16-bit lanes") ||
            !expect(r7[0] == 0x00f0U && r7[7] == 0x00f0U, "psrlw xmm, 4 shifts 16-bit lanes"))
            return 1;
    }

    // ADC and MOVAPS have real executor handlers and are also reported as
    // supported by the instruction census.
    {
        constexpr uint8_t code[] = {
            0xb8,0x01,0,0,0,   // mov eax, 1
            0xf9,               // stc
            0x11,0xd8,           // adc eax, ebx
            0x0f,0x28,0xc1,     // movaps xmm0, xmm1
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        cpu.gpr[3] = 0;
        for (size_t i = 0; i < sizeof(cpu.xmm[1]); ++i)
            cpu.xmm[1][i] = static_cast<uint8_t>(i * 13U + 7U);
        const auto result = rottr::runX64Exec(cpu, guest, 16);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "executor must run ADC and MOVAPS") ||
            !expect(cpu.gpr[0] == 2, "ADC must include the carry flag") ||
            !expect(std::memcmp(cpu.xmm[0], cpu.xmm[1], sizeof(cpu.xmm[0])) == 0,
                    "MOVAPS must copy its XMM source"))
            return 1;
    }

    // R1.3: the census support table must agree with the handlers actually
    // executed for packed integer logic, saturating subtraction and VZEROUPPER.
    const auto runPackedLogical = [&](const uint8_t* code, size_t length,
                                      uint8_t expected, const char* label) {
        memory.fill(0);
        std::memcpy(memory.data(), code, length);
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[0], 0xf0, sizeof(cpu.xmm[0]));
        std::memset(cpu.xmm[1], 0x0f, sizeof(cpu.xmm[1]));
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted, label))
            return false;
        for (uint8_t value : cpu.xmm[0]) {
            if (value != expected) return expect(false, label);
        }
        return true;
    };
    {
        constexpr uint8_t pxor[] = {0x66,0x0f,0xef,0xc1,0xf4};
        constexpr uint8_t pand[] = {0x66,0x0f,0xdb,0xc1,0xf4};
        constexpr uint8_t por[]  = {0x66,0x0f,0xeb,0xc1,0xf4};
        if (!runPackedLogical(pxor, sizeof(pxor), 0xff,
                              "PXOR must execute as packed bitwise XOR") ||
            !runPackedLogical(pand, sizeof(pand), 0x00,
                              "PAND must execute as packed bitwise AND") ||
            !runPackedLogical(por, sizeof(por), 0xff,
                              "POR must execute as packed bitwise OR"))
            return 1;
    }
    {
        constexpr uint8_t code[] = {0x66,0x0f,0xd9,0xc1,0xf4}; // psubusw xmm0,xmm1
        constexpr uint16_t lhs[8] = {100, 200, 0, 65535, 5, 0, 65535, 42};
        constexpr uint16_t rhs[8] = {50, 300, 1, 1, 5, 1, 65535, 100};
        constexpr uint16_t expected[8] = {50, 0, 0, 65534, 0, 0, 0, 0};
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memcpy(cpu.xmm[0], lhs, sizeof(lhs));
        std::memcpy(cpu.xmm[1], rhs, sizeof(rhs));
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        uint16_t actual[8]{};
        std::memcpy(actual, cpu.xmm[0], sizeof(actual));
        if (!expect(result.reason == rottr::X64StopReason::Halted &&
                            std::memcmp(actual, expected, sizeof(expected)) == 0,
                    "PSUBUSW must saturate unsigned 16-bit subtraction at zero"))
            return 1;
    }
    {
        constexpr uint8_t code[] = {0xc5,0xf8,0x77,0xf4}; // vzeroupper; hlt
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[0], 0x5a, sizeof(cpu.xmm[0]));
        std::memset(cpu.ymmHi, 0xa5, sizeof(cpu.ymmHi));
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        bool upperCleared = true;
        for (const auto& reg : cpu.ymmHi)
            for (uint8_t value : reg) upperCleared = upperCleared && value == 0;
        bool lowerPreserved = true;
        for (uint8_t value : cpu.xmm[0])
            lowerPreserved = lowerPreserved && value == 0x5a;
        if (!expect(result.reason == rottr::X64StopReason::Halted &&
                            upperCleared && lowerPreserved,
                    "VZEROUPPER must clear YMM upper halves and preserve XMM state"))
            return 1;
    }

    // The instruction from the device log, where bink2w64.dll's TLS callback
    // stopped: 45 88 7b 08 = `mov byte ptr [r11+8], r15b`, followed by the
    // low-byte register moves that share the same GPR8 mapping.
    {
        constexpr uint8_t code[] = {
            0x49,0xbb,0xe0,0x10,0,0,0,0,0,0,                  // mov r11, 0x10e0
            0x49,0xbf,0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11,// mov r15, 0x1122334455667788
            0x45,0x88,0x7b,0x08,                              // mov [r11+8], r15b
            0x48,0xbb,0xd0,0x10,0,0,0,0,0,0,                  // mov rbx, 0x10d0
            0x40,0xb6,0x7f,                                   // mov sil, 0x7f
            0x40,0x88,0xf7,                                   // mov dil, sil
            0x40,0x88,0x3b,                                   // mov [rbx], dil
            0x49,0xbc,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa,// mov r12, 0xaaaa...
            0x40,0xb4,0x11,                                   // mov spl, 0x11
            0x41,0x88,0xe4,                                   // mov r12b, spl
            0x45,0x8a,0x73,0x08,                              // mov r14b, [r11+8]
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const auto result = rottr::runX64Exec(cpu, guest, 32);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "8-bit register moves must execute in the executor"))
            return 1;
        if (!expect(memory[0xe8] == 0x88,
                    "mov [r11+8], r15b must store R15's low byte"))
            return 1;
        if (!expect(memory[0xd0] == 0x7f,
                    "SIL/DIL moves must map to RSI/RDI"))
            return 1;
        if (!expect(cpu.gpr[6] == 0x7f && cpu.gpr[7] == 0x7f,
                    "byte moves into SIL and DIL must not write R8/R9"))
            return 1;
        if (!expect(cpu.gpr[12] == 0xaaaaaaaaaaaaaa11ULL,
                    "mov r12b, spl must read RSP's low byte and preserve R12"))
            return 1;
        if (!expect(cpu.gpr[4] == 0x1011,
                    "mov spl, imm8 must write only RSP's low byte"))
            return 1;
        if (!expect(cpu.gpr[14] == 0x88,
                    "mov r14b, [r11+8] must load a byte into R14B"))
            return 1;
    }

    // 64-bit immediate shifts: SHL, SHR and arithmetic SAR.
    {
        constexpr uint8_t code[] = {
            0x48,0xb8,3,0,0,0,0,0,0,0,
            0x48,0xc1,0xe0,2,
            0x48,0xb9,0x10,0,0,0,0,0,0,0,
            0x48,0xc1,0xe9,2,
            0x48,0xba,0xf8,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
            0x48,0xc1,0xfa,1,
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const auto result = rottr::runX64Exec(cpu, guest, 32);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "executor must run 64-bit SHL/SHR/SAR") ||
            !expect(cpu.gpr[0] == 12, "executor SHL must shift left") ||
            !expect(cpu.gpr[1] == 4, "executor SHR must shift in zero bits") ||
            !expect(cpu.gpr[2] == ~uint64_t{3},
                    "executor SAR must preserve the sign bit")) {
            std::fprintf(stderr, "  reason=%s rip=0x%llx fault=0x%llx\n",
                         rottr::describeX64StopReason(result.reason),
                         static_cast<unsigned long long>(cpu.rip),
                         static_cast<unsigned long long>(result.faultAddress));
            return 1;
        }
    }

    // mov ah, 0x12 must write bits 8-15 of RAX, not SPL.
    {
        constexpr uint8_t code[] = {
            0x48,0xb8,0x11,0x11,0x11,0x11,0x11,0x11,0x11,0x11, // mov rax, 0x1111...
            0xb4,0x12,                                          // mov ah, 0x12
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "high-byte register moves must execute") ||
            !expect(cpu.gpr[0] == 0x1111111111111211ULL,
                    "mov ah, imm8 must write bits 8-15 of RAX") ||
            !expect(cpu.gpr[4] == 0x1080,
                    "mov ah must not touch RSP"))
            return 1;
    }

    // A malformed byte still reports the exact fault address instead of
    // silently continuing.
    {
        memory.fill(0);
        memory[0] = 0x0f;
        memory[1] = 0x0b;  // ud2
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const auto result = rottr::runX64Exec(cpu, guest, 4);
        if (!expect(result.reason == rottr::X64StopReason::UnsupportedInstruction &&
                    result.faultAddress == 0x1000,
                    "executor must report UD2 as an unsupported instruction"))
            return 1;
    }

    // A failed DLL entry point only says "could not complete"; the backend now
    // keeps the reason, RIP and fault address so the boot report can name it.
    // The UD2 above left a stop request behind (an unhandled guest exception
    // asks every guest thread to stop), so this run starts from a clear state.
    {
        memory.fill(0);
        memory[0x40] = 0xf4;  // hlt
        rottr_cpu_reset(&cpu, 0x1040, 0x1080);
        rottr::resetExitRequest();
        rottr::resetX64ExecutionStop();
        const auto result = rottr::runX64Backend(cpu, guest, 4);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "backend must stop at HLT"))
            return 1;
        rottr::X64StopReason reason = rottr::X64StopReason::InvalidCpuState;
        uint64_t rip = 0;
        uint64_t fault = 0;
        if (!expect(rottr::lastX64StopReason(reason, rip, fault),
                    "backend must record its last stop"))
            return 1;
        if (!expect(reason == rottr::X64StopReason::Halted,
                    "recorded stop reason must match the run"))
            return 1;
        // HLT advances RIP past itself before the stop is reported.
        if (!expect(rip == 0x1041, "recorded RIP must match the run cursor"))
            return 1;
        if (!expect(std::string(rottr::describeX64StopReason(reason)) ==
                            "halted",
                    "stop reason must have a readable name"))
            return 1;
        if (!expect(std::string(rottr::describeX64StopReason(
                            rottr::X64StopReason::UnsupportedInstruction)) ==
                            "unsupported instruction",
                    "unsupported instructions must be named"))
            return 1;
    }

    // A1: the boot report names the last executed RIPs of the stopped thread,
    // resolved to module!rva (or unmapped_guest!<rip>), so a jump into garbage
    // shows the call path that made it.
    {
        constexpr uint8_t code[] = {
            0x48,0xb8,0x11,0,0,0,0,0,0,0,  // mov rax, 0x11
            0x48,0x83,0xc0,0x02,           // add rax, 2
            0xf4                           // hlt
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        rottr::resetGuestInstructionCount();
        const auto result = rottr::runX64Backend(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "the RIP-ring program must halt"))
            return 1;
        rottr::PeModuleRegistry registry(nullptr);  // no images in this test
        rottr::BootReportData report;
        rottr::captureBootReportGuestState(report, cpu, guest, registry);
        if (!expect(!report.recentGuestRips.empty(),
                    "the boot report must carry the thread's recent guest RIPs"))
            return 1;
        // The last recorded RIP is the HLT at 0x100e (unmapped: no modules here).
        if (!expect(report.recentGuestRips.back() ==
                            "unmapped_guest!0x000000000000100e",
                    "the newest recent RIP must be the stopped instruction")) {
            std::fprintf(stderr, "  last=%s\n",
                         report.recentGuestRips.back().c_str());
            return 1;
        }
        bool sawMove = false;
        for (const std::string& entry : report.recentGuestRips) {
            if (entry == "unmapped_guest!0x0000000000001000") sawMove = true;
        }
        if (!expect(sawMove, "the ring must keep earlier RIPs, not only the last"))
            return 1;
        if (!expect(report.instructionsExecuted >= 3,
                    "the boot report must count the guest instructions really run")) {
            std::fprintf(stderr, "  count=%llu\n",
                         static_cast<unsigned long long>(
                                 report.instructionsExecuted));
            return 1;
        }
    }

    // B1: SSE2 packed-integer instructions that game code emits and the
    // census reported as unsupported. Each case builds the instruction with
    // distinct destination and source registers, so a handler that reads
    // operand 0 as its source cannot pass.
    {
        auto runPacked = [&](uint8_t opcode, const uint8_t* a,
                             const uint8_t* b, uint8_t* out) {
            uint8_t program[64];
            size_t n = 0;
            const uint64_t dataAddr = 0x1080;
            program[n++] = 0x48;
            program[n++] = 0xb8;
            std::memcpy(program + n, &dataAddr, 8);
            n += 8;                                        // mov rax, data
            program[n++] = 0x66; program[n++] = 0x0f;
            program[n++] = 0x6f; program[n++] = 0x00;      // movdqa xmm0, [rax]
            program[n++] = 0x66; program[n++] = 0x0f;
            program[n++] = 0x6f; program[n++] = 0x48;
            program[n++] = 0x10;                           // movdqa xmm1, [rax+16]
            program[n++] = 0x66; program[n++] = 0x0f;
            program[n++] = opcode; program[n++] = 0xc1;    // op xmm0, xmm1
            program[n++] = 0x66; program[n++] = 0x0f;
            program[n++] = 0x7f; program[n++] = 0x40;
            program[n++] = 0x20;                           // [rax+32], xmm0
            program[n++] = 0xf4;
            memory.fill(0);
            std::memcpy(memory.data(), program, n);
            std::memcpy(memory.data() + 0x80, a, 16);
            std::memcpy(memory.data() + 0x90, b, 16);
            rottr_cpu_reset(&cpu, 0x1000, 0x10f0);
            const auto result = rottr::runX64Backend(cpu, guest, 16);
            if (result.reason != rottr::X64StopReason::Halted) return false;
            std::memcpy(out, memory.data() + 0xa0, 16);
            return true;
        };
        auto expectOut = [&](const char* what, const uint8_t* got,
                             const uint8_t* want) {
            if (std::memcmp(got, want, 16) == 0) return true;
            std::fprintf(stderr, "FAIL: %s\n  got  ", what);
            for (int i = 0; i < 16; ++i) std::fprintf(stderr, "%02x", got[i]);
            std::fprintf(stderr, "\n  want ");
            for (int i = 0; i < 16; ++i) std::fprintf(stderr, "%02x", want[i]);
            std::fprintf(stderr, "\n");
            return false;
        };

        const uint8_t a[16] = {0x7f, 0x80, 0x01, 0xff, 0x10, 0xf0, 0x00, 0x7f,
                               0x40, 0xc0, 0x05, 0xfb, 0x20, 0xe0, 0x03, 0xfd};
        const uint8_t b[16] = {0x01, 0xff, 0x7f, 0x02, 0xf0, 0x10, 0x80, 0x80,
                               0x40, 0x40, 0xfb, 0x05, 0x20, 0x20, 0xfd, 0x03};
        uint8_t got[16];
        uint8_t want[16];

        auto satByte = [](int v, bool isSigned) {
            int lo = isSigned ? -128 : 0;
            int hi = isSigned ? 127 : 255;
            if (v < lo) v = lo;
            if (v > hi) v = hi;
            return static_cast<uint8_t>(v);
        };
        // kind: 0 signed add, 1 signed sub, 2 unsigned add, 3 unsigned sub.
        auto byteTest = [&](uint8_t opcode, const char* what, int kind) {
            const bool isSigned = (kind < 2);
            const bool subtract = (kind == 1 || kind == 3);
            for (int i = 0; i < 16; ++i) {
                const int av = isSigned ? static_cast<int8_t>(a[i])
                                        : static_cast<int>(a[i]);
                const int bv = isSigned ? static_cast<int8_t>(b[i])
                                        : static_cast<int>(b[i]);
                want[i] = satByte(subtract ? av - bv : av + bv, isSigned);
            }
            if (!expect(runPacked(opcode, a, b, got), "packed byte op must execute"))
                return false;
            return expectOut(what, got, want);
        };
        if (!byteTest(0xec, "PADDSB saturates signed byte add", 0)) return 1;
        if (!byteTest(0xe8, "PSUBSB saturates signed byte sub", 1)) return 1;
        if (!byteTest(0xdc, "PADDUSB saturates unsigned byte add", 2)) return 1;
        if (!byteTest(0xd8, "PSUBUSB saturates unsigned byte sub", 3)) return 1;

        auto wordBytes = [](uint16_t value, uint8_t* out, int lane) {
            out[lane * 2] = static_cast<uint8_t>(value);
            out[lane * 2 + 1] = static_cast<uint8_t>(value >> 8);
        };
        auto wordTest = [&](uint8_t opcode, const char* what,
                            int signedOp) {
            for (int lane = 0; lane < 8; ++lane) {
                uint16_t rawA = 0, rawB = 0;
                std::memcpy(&rawA, a + lane * 2, 2);
                std::memcpy(&rawB, b + lane * 2, 2);
                const bool isSigned = (signedOp >= 1);
                long long av = isSigned ? static_cast<int16_t>(rawA) : rawA;
                long long bv = isSigned ? static_cast<int16_t>(rawB) : rawB;
                long long r = signedOp >= 2 ? av - bv : av + bv;
                const long long lo = isSigned ? -32768 : 0;
                const long long hi = isSigned ? 32767 : 65535;
                if (r < lo) r = lo;
                if (r > hi) r = hi;
                wordBytes(static_cast<uint16_t>(r), want, lane);
            }
            if (!expect(runPacked(opcode, a, b, got), "packed word op must execute"))
                return false;
            return expectOut(what, got, want);
        };
        if (!wordTest(0xed, "PADDSW saturates signed word add", 1)) return 1;
        if (!wordTest(0xe9, "PSUBSW saturates signed word sub", 2)) return 1;
        if (!wordTest(0xdd, "PADDUSW saturates unsigned word add", 0)) return 1;

        // PMULHW/PMULHUW keep the high 16 bits of each 16x16 product.
        for (int lane = 0; lane < 8; ++lane) {
            int16_t rawA = 0, rawB = 0;
            std::memcpy(&rawA, a + lane * 2, 2);
            std::memcpy(&rawB, b + lane * 2, 2);
            wordBytes(static_cast<uint16_t>((static_cast<int32_t>(rawA) * rawB) >> 16),
                      want, lane);
        }
        if (!expect(runPacked(0xe5, a, b, got), "PMULHW must execute") ||
            !expectOut("PMULHW keeps the signed high half", got, want))
            return 1;
        for (int lane = 0; lane < 8; ++lane) {
            uint16_t rawA = 0, rawB = 0;
            std::memcpy(&rawA, a + lane * 2, 2);
            std::memcpy(&rawB, b + lane * 2, 2);
            wordBytes(static_cast<uint16_t>(
                              (static_cast<uint32_t>(rawA) * rawB) >> 16),
                      want, lane);
        }
        if (!expect(runPacked(0xe4, a, b, got), "PMULHUW must execute") ||
            !expectOut("PMULHUW keeps the unsigned high half", got, want))
            return 1;

        // PMULUDQ multiplies dword lanes 0 and 2 into two qwords.
        for (int lane = 0; lane < 2; ++lane) {
            uint32_t rawA = 0, rawB = 0;
            std::memcpy(&rawA, a + lane * 8, 4);
            std::memcpy(&rawB, b + lane * 8, 4);
            const uint64_t r = static_cast<uint64_t>(rawA) * rawB;
            std::memcpy(want + lane * 8, &r, 8);
        }
        if (!expect(runPacked(0xf4, a, b, got), "PMULUDQ must execute") ||
            !expectOut("PMULUDQ multiplies lanes 0 and 2", got, want))
            return 1;

        // PMINSW/PMAXSW compare signed words.
        for (int lane = 0; lane < 8; ++lane) {
            int16_t rawA = 0, rawB = 0;
            std::memcpy(&rawA, a + lane * 2, 2);
            std::memcpy(&rawB, b + lane * 2, 2);
            wordBytes(static_cast<uint16_t>(rawA < rawB ? rawA : rawB), want, lane);
        }
        if (!expect(runPacked(0xea, a, b, got), "PMINSW must execute") ||
            !expectOut("PMINSW picks the signed minimum", got, want))
            return 1;
        for (int lane = 0; lane < 8; ++lane) {
            int16_t rawA = 0, rawB = 0;
            std::memcpy(&rawA, a + lane * 2, 2);
            std::memcpy(&rawB, b + lane * 2, 2);
            wordBytes(static_cast<uint16_t>(rawA > rawB ? rawA : rawB), want, lane);
        }
        if (!expect(runPacked(0xee, a, b, got), "PMAXSW must execute") ||
            !expectOut("PMAXSW picks the signed maximum", got, want))
            return 1;

        constexpr const char* advertised[] = {
            "paddsb", "paddsw", "paddusb", "paddusw", "psubsb", "psubsw",
            "psubusb", "pmulhw", "pmulhuw", "pmuludq", "pminsw", "pmaxsw",
            "andpd", "andnps", "orps", "orpd", "bsf", "movq", "mpsadbw",
            "ldmxcsr", "stmxcsr", "mfence", "lfence", "sfence", "pause",
            "hlt", "cbw", "cwd", "cmpsb", "cmpsw", "cmpsd", "cmpsq",
            "lodsb", "lodsw", "lodsd", "lodsq", "movsb", "movsw", "movsq",
            "scasb", "scasw", "scasd", "scasq", "stosb", "stosw", "stosd",
            "stosq", "fninit", "fnclex"
        };
        for (const char* mnemonic : advertised) {
            if (!expect(rottr::x64ExecutorSupportsMnemonic(mnemonic),
                        "executor mnemonics must be advertised to the census")) {
                std::fprintf(stderr, "  missing=%s\n", mnemonic);
                return 1;
            }
        }
    }

    std::puts("OK");
    // int 29h is the Windows fast-fail (ECX = FAST_FAIL_* code). With no guest
    // handler it must stop the executor and record the code, so a failed DLL
    // entry can say why the C runtime gave up.
    {
        constexpr uint8_t code[] = {
            0xb9, 0x07, 0, 0, 0,  // mov ecx, 7 (FAST_FAIL_FATAL_APP_EXIT)
            0xcd, 0x29,           // int 29h
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        rottr::recordGuestFastFailCode(0xffffffffU);
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason != rottr::X64StopReason::Halted,
                    "int 29h must not fall through to HLT") ||
            !expect(rottr::lastGuestFastFailCode() == 7,
                    "int 29h must record ECX as the fast-fail code"))
            return 1;
        rottr::recordGuestFastFailCode(0xffffffffU);
        rottr::resetX64ExecutionStop();  // an unhandled fast-fail requests a stop
        rottr::resetExitRequest();
    }

    // Any other software interrupt stays an unsupported instruction.
    {
        constexpr uint8_t code[] = {0xcd, 0x2e, 0xf4};
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason ==
                            rottr::X64StopReason::UnsupportedInstruction,
                    "int 2eh must be reported as an unsupported instruction")) {
            std::fprintf(stderr, "  got reason=%s\n", rottr::describeX64StopReason(result.reason));
            return 1;
        }
    }

    // PCMPISTRI (SSE4.2) must execute the forms used by stream_engine.dll.
    // Equal-any (0x40): find a byte from the set in xmm0 within the string in xmm1.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0x3a,0x63,0xc1,0x40, // pcmpistri xmm0, xmm1, 0x40
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[0], 0, 16);
        cpu.xmm[0][0] = 'c';
        std::memset(cpu.xmm[1], 0, 16);
        const char* s = "abxcd";
        std::memcpy(cpu.xmm[1], s, 5);
        cpu.xmm[1][5] = 0;
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "pcmpistri 0x40 must execute") ||
            !expect(cpu.gpr[1] == 3, "pcmpistri 0x40 must report index 3"))
            return 1;
    }

    // PCMPISTRI 0x40 with no match reports ECX = 16 and clears CF.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0x3a,0x63,0xc1,0x40,
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[0], 0, 16);
        cpu.xmm[0][0] = 'z';
        std::memset(cpu.xmm[1], 0, 16);
        const char* s = "abcde";
        std::memcpy(cpu.xmm[1], s, 5);
        cpu.xmm[1][5] = 0;
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "pcmpistri 0x40 no-match must execute") ||
            !expect(cpu.gpr[1] == 16, "pcmpistri 0x40 no-match must report 16"))
            return 1;
    }

    // PCMPISTRI 0x0c: equal-ordered (substring) search, least-significant index.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0x3a,0x63,0xc1,0x0c, // pcmpistri xmm0, xmm1, 0x0c
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[0], 0, 16);
        cpu.xmm[0][0] = 'b'; cpu.xmm[0][1] = 'c'; cpu.xmm[0][2] = 0;
        std::memset(cpu.xmm[1], 0, 16);
        const char* s = "aabc";
        std::memcpy(cpu.xmm[1], s, 4);
        cpu.xmm[1][4] = 0;
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "pcmpistri 0x0c must execute") ||
            !expect(cpu.gpr[1] == 2, "pcmpistri 0x0c must report index 2"))
            return 1;
    }

    // PCMPISTRI 0x15: word ranges, negative polarity (0x15), least-significant index.
    {
        constexpr uint8_t code[] = {
            0x66,0x0f,0x3a,0x63,0xc1,0x15, // pcmpistri xmm0, xmm1, 0x15
            0xf4
        };
        memory.fill(0);
        std::memcpy(memory.data(), code, sizeof(code));
        rottr_cpu_reset(&cpu, 0x1000, 0x1080);
        std::memset(cpu.xmm[0], 0, 16);
        // range A-Z in the first word slot pair
        cpu.xmm[0][0] = 0x41; cpu.xmm[0][2] = 0x5a;
        cpu.xmm[0][4] = 0; // null terminator word
        std::memset(cpu.xmm[1], 0, 16);
        // b[0] = '0' (outside range) as a word
        cpu.xmm[1][0] = 0x30;
        cpu.xmm[1][2] = 0; // null terminator word
        const auto result = rottr::runX64Exec(cpu, guest, 8);
        if (!expect(result.reason == rottr::X64StopReason::Halted,
                    "pcmpistri 0x15 must execute") ||
            !expect(cpu.gpr[1] == 0, "pcmpistri 0x15 negative polarity must report 0"))
            return 1;
    }

    return 0;
}
