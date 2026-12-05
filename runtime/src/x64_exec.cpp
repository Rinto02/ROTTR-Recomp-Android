#include "rottr/x64_exec.h"

#include "rottr/x64_runtime.h"
#include "rottr/exception_dispatch.h"
#include "rottr/x64_capabilities.h"
#include "rottr/x64_bridge.h"
#include "rottr/boot_report.h"
#include "rottr/exception_dispatch.h"
#include "rottr/win32_host.h"
#include "rottr/x64_decode.h"
#include "rottr/x64_vex_support.h"

#include <cctype>

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" {
// SoftFloat's headers pick the extFloat80_t field order from LITTLEENDIAN, and
// only platform.h defines it. The library is built with it set, so including
// softfloat.h alone would give this translation unit the opposite layout and
// every extF80_* call would receive a mis-ordered struct (S28 FSQRT bug).
#include <platform.h>
#include <softfloat.h>
}

#include <array>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>

#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
#include <android/log.h>
#endif

namespace rottr {
namespace {
// Last guest RIPs executed on this thread, oldest overwritten first. A guest
// jump into garbage leaves its caller here, which the fault registers alone
// cannot show.
constexpr size_t kRipRing = 32;
thread_local uint64_t t_ripRing[kRipRing];
thread_local uint64_t t_ripCount = 0;
inline void recordGuestRip(uint64_t rip) { t_ripRing[t_ripCount++ % kRipRing] = rip; }
}  // namespace

std::vector<uint64_t> recentGuestRips() {
    std::vector<uint64_t> out;
    const uint64_t n = t_ripCount < kRipRing ? t_ripCount : kRipRing;
    for (uint64_t i = t_ripCount - n; i < t_ripCount; ++i)
        out.push_back(t_ripRing[i % kRipRing]);
    return out;
}

namespace {

constexpr uint64_t kFlagCarry = 1ULL << 0;
constexpr uint64_t kFlagParity = 1ULL << 2;
constexpr uint64_t kFlagAuxiliary = 1ULL << 4;
constexpr uint64_t kFlagZero = 1ULL << 6;
constexpr uint64_t kFlagSign = 1ULL << 7;
constexpr uint64_t kFlagDirection = 1ULL << 10;
constexpr uint64_t kFlagOverflow = 1ULL << 11;
constexpr uint64_t kArithmeticFlags = kFlagCarry | kFlagParity | kFlagAuxiliary |
                                      kFlagZero | kFlagSign | kFlagOverflow;

std::mutex g_unalignedAtomicMutex;

// S31: how many guest instructions may run between two safe points.
constexpr uint64_t kSafePointInterval = 64;

// S31: number of Jcc instructions dispatched by the fused compare-and-branch
// path instead of a full loop iteration. Diagnostic only, so it stays a plain
// thread-local increment on the hot path.
thread_local uint64_t g_fusedBranches = 0;

// True when `address` starts with the short (0x70-0x7F) or near
// (0x0F 0x80-0x8F) encoding of a conditional branch. Reading the two opcode
// bytes avoids a second decode for the instructions that are not followed by
// a branch, which is the common case.
bool looksLikeJcc(const X64GuestMemory& memory, uint64_t address) {
    if (memory.data == nullptr || address < memory.base) return false;
    const uint64_t offset = address - memory.base;
    if (offset + 2 > memory.size) return false;
    const uint8_t* p = memory.data + offset;
    return (p[0] >= 0x70 && p[0] <= 0x7f) ||
           (p[0] == 0x0f && p[1] >= 0x80 && p[1] <= 0x8f);
}

enum class AtomicOp { Add, Sub, Or, And, Xor, Exchange };
enum class StringKind { Movs, Cmps, Scas, Lods, Stos };

uint64_t maskFor(size_t bytes) {
    return bytes >= 8 ? ~0ULL : ((1ULL << (bytes * 8U)) - 1ULL);
}

uint64_t signBitFor(size_t bytes) { return 1ULL << (bytes * 8U - 1U); }

uint64_t signExtend(uint64_t value, size_t bytes) {
    switch (bytes) {
        case 1: return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(value)));
        case 2: return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(value)));
        case 4: return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(value)));
        default: return value;
    }
}

bool parityEven(uint64_t value) {
    return (__builtin_popcountll(value & 0xffULL) & 1) == 0;
}


uint64_t roundRight(uint64_t value, unsigned shift, bool negative, unsigned mode) {
    if (shift == 0) return value;
    const uint64_t quotient = shift >= 64 ? 0 : value >> shift;
    const uint64_t remainder = shift >= 64
        ? value
        : value & ((1ULL << shift) - 1ULL);
    bool increment = false;
    if (remainder != 0) {
        if (mode == 1) increment = negative;
        else if (mode == 2) increment = !negative;
        else if (mode == 0 && shift <= 64) {
            const uint64_t halfway = 1ULL << (shift - 1U);
            increment = remainder > halfway ||
                        (remainder == halfway && (quotient & 1ULL) != 0);
        }
    }
    return quotient + (increment ? 1ULL : 0ULL);
}

uint16_t floatToHalf(float value, unsigned roundingMode) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint16_t sign = static_cast<uint16_t>((bits >> 16U) & 0x8000U);
    const uint32_t exponent = (bits >> 23U) & 0xffU;
    const uint32_t mantissa = bits & 0x7fffffU;
    if (exponent == 0xffU) {
        if (mantissa == 0) return static_cast<uint16_t>(sign | 0x7c00U);
        uint16_t payload = static_cast<uint16_t>(mantissa >> 13U);
        payload = static_cast<uint16_t>(payload | 0x0200U);
        return static_cast<uint16_t>(sign | 0x7c00U | payload);
    }
    const bool negative = (sign != 0);
    const int unbiased = exponent == 0 ? -126 : static_cast<int>(exponent) - 127;
    const uint64_t significand = exponent == 0 ? mantissa : (0x800000U | mantissa);
    auto overflow = [&]() -> uint16_t {
        const bool toInfinity = roundingMode == 0 ||
                                (roundingMode == 1 && negative) ||
                                (roundingMode == 2 && !negative);
        return static_cast<uint16_t>(sign | (toInfinity ? 0x7c00U : 0x7bffU));
    };
    if (exponent == 0 && mantissa == 0) return sign;
    if (unbiased > 15) return overflow();
    if (unbiased >= -14) {
        uint64_t rounded = roundRight(significand, 13, negative, roundingMode);
        int halfExponent = unbiased + 15;
        if (rounded >= 0x800U) {
            rounded >>= 1U;
            ++halfExponent;
        }
        if (halfExponent >= 31) return overflow();
        return static_cast<uint16_t>(sign |
            (static_cast<uint16_t>(halfExponent) << 10U) |
            static_cast<uint16_t>(rounded & 0x03ffU));
    }
    const unsigned shift = static_cast<unsigned>(-14 - unbiased + 13);
    const uint64_t rounded = roundRight(significand, shift, negative, roundingMode);
    if (rounded >= 0x400U) return static_cast<uint16_t>(sign | 0x0400U);
    return static_cast<uint16_t>(sign | static_cast<uint16_t>(rounded));
}


uint16_t doubleToHalf(double value, unsigned roundingMode) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint16_t sign = static_cast<uint16_t>((bits >> 48U) & 0x8000U);
    const uint32_t exponent = static_cast<uint32_t>((bits >> 52U) & 0x7ffU);
    const uint64_t mantissa = bits & 0x000fffffffffffffULL;
    if (exponent == 0x7ffU) {
        if (mantissa == 0) return static_cast<uint16_t>(sign | 0x7c00U);
        uint16_t payload = static_cast<uint16_t>(mantissa >> 42U);
        payload = static_cast<uint16_t>(payload | 0x0200U);
        return static_cast<uint16_t>(sign | 0x7c00U | payload);
    }
    const bool negative = (sign != 0);
    const int unbiased = exponent == 0 ? -1022 : static_cast<int>(exponent) - 1023;
    const uint64_t significand = exponent == 0 ? mantissa : (0x0010000000000000ULL | mantissa);
    auto overflow = [&]() -> uint16_t {
        const bool toInfinity = roundingMode == 0 ||
                                (roundingMode == 1 && negative) ||
                                (roundingMode == 2 && !negative);
        return static_cast<uint16_t>(sign | (toInfinity ? 0x7c00U : 0x7bffU));
    };
    if (exponent == 0 && mantissa == 0) return sign;
    if (unbiased > 15) return overflow();
    if (unbiased >= -14) {
        uint64_t rounded = roundRight(significand, 42, negative, roundingMode);
        int halfExponent = unbiased + 15;
        if (rounded >= 0x800U) { rounded >>= 1U; ++halfExponent; }
        if (halfExponent >= 31) return overflow();
        return static_cast<uint16_t>(sign | (static_cast<uint16_t>(halfExponent) << 10U) |
                                     static_cast<uint16_t>(rounded & 0x03ffU));
    }
    const unsigned shift = static_cast<unsigned>(-14 - unbiased + 42);
    const uint64_t rounded = roundRight(significand, shift, negative, roundingMode);
    if (rounded >= 0x400U) return static_cast<uint16_t>(sign | 0x0400U);
    return static_cast<uint16_t>(sign | static_cast<uint16_t>(rounded));
}

float halfToFloat(uint16_t value) {
    const uint32_t sign = static_cast<uint32_t>(value & 0x8000U) << 16U;
    uint32_t exponent = (value >> 10U) & 0x1fU;
    uint32_t mantissa = value & 0x03ffU;
    uint32_t bits = sign;
    if (exponent == 0) {
        if (mantissa != 0) {
            int unbiased = -14;
            while ((mantissa & 0x0400U) == 0) {
                mantissa <<= 1U;
                --unbiased;
            }
            mantissa &= 0x03ffU;
            bits |= static_cast<uint32_t>(unbiased + 127) << 23U;
            bits |= mantissa << 13U;
        }
    } else if (exponent == 0x1fU) {
        bits |= 0x7f800000U | (mantissa << 13U);
    } else {
        exponent += 112U;
        bits |= (exponent << 23U) | (mantissa << 13U);
    }
    float result = 0.0f;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
}


uint8_t aesGfMultiply(uint8_t a, uint8_t b) {
    uint8_t result = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        if ((b & 1U) != 0) result ^= a;
        const bool high = (a & 0x80U) != 0;
        a = static_cast<uint8_t>(a << 1U);
        if (high) a ^= 0x1bU;
        b = static_cast<uint8_t>(b >> 1U);
    }
    return result;
}
uint8_t aesGfPower(uint8_t value, unsigned exponent) {
    uint8_t result = 1;
    while (exponent != 0) {
        if ((exponent & 1U) != 0) result = aesGfMultiply(result, value);
        value = aesGfMultiply(value, value);
        exponent >>= 1U;
    }
    return result;
}
uint8_t aesRotateByte(uint8_t value, unsigned amount) {
    return static_cast<uint8_t>((value << amount) | (value >> (8U - amount)));
}
uint8_t aesSubByte(uint8_t value) {
    const uint8_t inverse = value == 0 ? 0 : aesGfPower(value, 254);
    return static_cast<uint8_t>(inverse ^ aesRotateByte(inverse, 1) ^
                                aesRotateByte(inverse, 2) ^
                                aesRotateByte(inverse, 3) ^
                                aesRotateByte(inverse, 4) ^ 0x63U);
}
uint8_t aesInverseSubByte(uint8_t value) {
    static const std::array<uint8_t, 256> inverse = [] {
        std::array<uint8_t, 256> table{};
        for (unsigned i = 0; i < 256; ++i)
            table[aesSubByte(static_cast<uint8_t>(i))] = static_cast<uint8_t>(i);
        return table;
    }();
    return inverse[value];
}
void aesAddRoundKey(uint8_t state[16], const uint8_t key[16]) {
    for (unsigned i = 0; i < 16; ++i) state[i] ^= key[i];
}
void aesSubBytes(uint8_t state[16], bool inverse) {
    for (unsigned i = 0; i < 16; ++i)
        state[i] = inverse ? aesInverseSubByte(state[i]) : aesSubByte(state[i]);
}
void aesShiftRows(uint8_t state[16], bool inverse) {
    uint8_t shifted[16];
    for (unsigned column = 0; column < 4; ++column) {
        for (unsigned row = 0; row < 4; ++row) {
            const unsigned sourceColumn = inverse
                ? (column + 4U - row) & 3U
                : (column + row) & 3U;
            shifted[column * 4U + row] = state[sourceColumn * 4U + row];
        }
    }
    std::memcpy(state, shifted, sizeof(shifted));
}
void aesMixColumns(uint8_t state[16], bool inverse) {
    for (unsigned column = 0; column < 4; ++column) {
        uint8_t* p = state + column * 4U;
        const uint8_t a = p[0], b = p[1], c = p[2], d = p[3];
        if (!inverse) {
            p[0] = static_cast<uint8_t>(aesGfMultiply(a, 2) ^ aesGfMultiply(b, 3) ^ c ^ d);
            p[1] = static_cast<uint8_t>(a ^ aesGfMultiply(b, 2) ^ aesGfMultiply(c, 3) ^ d);
            p[2] = static_cast<uint8_t>(a ^ b ^ aesGfMultiply(c, 2) ^ aesGfMultiply(d, 3));
            p[3] = static_cast<uint8_t>(aesGfMultiply(a, 3) ^ b ^ c ^ aesGfMultiply(d, 2));
        } else {
            p[0] = static_cast<uint8_t>(aesGfMultiply(a, 14) ^ aesGfMultiply(b, 11) ^ aesGfMultiply(c, 13) ^ aesGfMultiply(d, 9));
            p[1] = static_cast<uint8_t>(aesGfMultiply(a, 9) ^ aesGfMultiply(b, 14) ^ aesGfMultiply(c, 11) ^ aesGfMultiply(d, 13));
            p[2] = static_cast<uint8_t>(aesGfMultiply(a, 13) ^ aesGfMultiply(b, 9) ^ aesGfMultiply(c, 14) ^ aesGfMultiply(d, 11));
            p[3] = static_cast<uint8_t>(aesGfMultiply(a, 11) ^ aesGfMultiply(b, 13) ^ aesGfMultiply(c, 9) ^ aesGfMultiply(d, 14));
        }
    }
}
void aesEncryptRound(uint8_t state[16], const uint8_t key[16], bool last) {
    aesSubBytes(state, false);
    aesShiftRows(state, false);
    if (!last) aesMixColumns(state, false);
    aesAddRoundKey(state, key);
}
void aesDecryptRound(uint8_t state[16], const uint8_t key[16], bool last) {
    aesShiftRows(state, true);
    aesSubBytes(state, true);
    if (!last) aesMixColumns(state, true);
    aesAddRoundKey(state, key);
}
uint64_t pclmulCarrylessProduct(uint64_t a, uint64_t b, uint64_t& high) {
    uint64_t low = 0;
    high = 0;
    for (unsigned bit = 0; bit < 64; ++bit) {
        if (((a >> bit) & 1ULL) == 0) continue;
        if (bit == 0) {
            low ^= b;
        } else {
            low ^= b << bit;
            high ^= b >> (64U - bit);
        }
    }
    return low;
}

void aesKeygenAssist(uint8_t output[16], const uint8_t input[16], uint8_t rcon) {
    for (unsigned word = 0; word < 2; ++word) {
        uint8_t substituted[4];
        const unsigned source = word == 0 ? 4U : 12U;
        for (unsigned i = 0; i < 4; ++i)
            substituted[i] = aesSubByte(input[source + i]);
        std::memcpy(output + word * 8U, substituted, sizeof(substituted));
        output[word * 8U + 4U] = static_cast<uint8_t>(substituted[1] ^ rcon);
        output[word * 8U + 5U] = substituted[2];
        output[word * 8U + 6U] = substituted[3];
        output[word * 8U + 7U] = substituted[0];
    }
}
uint64_t applyOp(AtomicOp op, uint64_t a, uint64_t b) {
    switch (op) {
        case AtomicOp::Add: return a + b;
        case AtomicOp::Sub: return a - b;
        case AtomicOp::Or: return a | b;
        case AtomicOp::And: return a & b;
        case AtomicOp::Xor: return a ^ b;
        case AtomicOp::Exchange: return b;
    }
    return b;
}

template <typename T>
uint64_t atomicApply(void* p, AtomicOp op, uint64_t value) {
    T* typed = static_cast<T*>(p);
    const T v = static_cast<T>(value);
    switch (op) {
        case AtomicOp::Add: return __atomic_fetch_add(typed, v, __ATOMIC_SEQ_CST);
        case AtomicOp::Sub: return __atomic_fetch_sub(typed, v, __ATOMIC_SEQ_CST);
        case AtomicOp::Or: return __atomic_fetch_or(typed, v, __ATOMIC_SEQ_CST);
        case AtomicOp::And: return __atomic_fetch_and(typed, v, __ATOMIC_SEQ_CST);
        case AtomicOp::Xor: return __atomic_fetch_xor(typed, v, __ATOMIC_SEQ_CST);
        case AtomicOp::Exchange: return __atomic_exchange_n(typed, v, __ATOMIC_SEQ_CST);
    }
    return 0;
}

template <typename T>
bool atomicCompareExchange(void* p, uint64_t expected, uint64_t desired,
                           uint64_t& old) {
    T exp = static_cast<T>(expected);
    const bool ok = __atomic_compare_exchange_n(static_cast<T*>(p), &exp,
                                                static_cast<T>(desired), false,
                                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    old = static_cast<uint64_t>(exp);
    return ok;
}

// Maps a general-purpose Zydis register to its cpu.gpr slot, bit shift and width.
//
// The GPR8 class has 20 ids, not 16: AL..BL (0-3), AH..BH (4-7), SPL, BPL, SIL,
// DIL (8-11) and R8B..R15B (12-19). The low-byte registers SP/BP/SI/DI and the
// REX registers R8..R15 all share the same slot as their 64-bit counterpart, so
// the id always loses 4 before indexing gpr[]; AL..BL keep their own id.
bool gprInfo(ZydisRegister reg, unsigned& index, unsigned& shift, size_t& bytes) {
    const ZyanI8 id = ZydisRegisterGetId(reg);
    if (id < 0) return false;
    shift = 0;
    switch (ZydisRegisterGetClass(reg)) {
        case ZYDIS_REGCLASS_GPR64:
            if (id > 15) return false;
            bytes = 8;
            index = static_cast<unsigned>(id);
            return true;
        case ZYDIS_REGCLASS_GPR32:
            if (id > 15) return false;
            bytes = 4;
            index = static_cast<unsigned>(id);
            return true;
        case ZYDIS_REGCLASS_GPR16:
            if (id > 15) return false;
            bytes = 2;
            index = static_cast<unsigned>(id);
            return true;
        case ZYDIS_REGCLASS_GPR8:
            if (id > 19) return false;
            bytes = 1;
            if (id < 4) {
                index = static_cast<unsigned>(id);          // AL, CL, DL, BL
            } else if (id < 8) {
                index = static_cast<unsigned>(id) - 4U;     // AH..BH: bits 8-15
                shift = 8;
            } else {
                index = static_cast<unsigned>(id) - 4U;     // SP/BP/SI/DI, R8..R15
            }
            return true;
        default:
            return false;
    }
}

// Monotonic timestamp counter for RDTSC: wall-clock based but strictly increasing.
uint64_t nextTsc() {
    static std::atomic<uint64_t> counter{0};
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    uint64_t prev = counter.load(std::memory_order_relaxed);
    uint64_t next = 0;
    do {
        next = (now > prev) ? now : prev + 1;
    } while (!counter.compare_exchange_weak(prev, next, std::memory_order_relaxed));
    return next;
}

class Executor {
public:
    Executor(rottr_cpu& cpu, const X64GuestMemory& memory) : cpu_(cpu), mem_(memory) {}

    X64RunResult run(uint64_t budget);

private:
    enum class Flow { Next, Jumped, Halt, Fail };
    enum class LazyKind : uint8_t { None, Add, Sub, Logic };

    struct Loc {
        enum class Kind { Reg, Mem, Imm, Xmm };
        Kind kind = Kind::Imm;
        ZydisRegister reg = ZYDIS_REGISTER_NONE;
        unsigned xmmIndex = 0;
        uint64_t addr = 0;
        uint64_t imm = 0;
        size_t size = 8;
    };

    // ---- failure bookkeeping ----
    bool memFault(uint64_t address) {
        const bool accessViolation = lastMemoryFaultCode_ == 0xC0000005U;
        const uint64_t accessType = accessViolation
            ? (lastMemoryAccessWrite_ ? 1U : 0U) : 0U;
        const uint64_t infoAddress = accessViolation ? address : 0U;
        if (raiseGuestException(cpu_, mem_, lastMemoryFaultCode_, 0, start_,
                               accessType, infoAddress,
                               lastMemoryFaultParameterCount_)) {
            exceptionHandled_ = true;
            return false;
        }
        stop_ = X64StopReason::InvalidMemory;
        faultAddress_ = address;
        return false;
    }
    bool alignmentCheckFault(uint64_t address, size_t size) {
        // The guest executes at user privilege with CR0.AM enabled in this model.
        if ((cpu_.rflags & (1ULL << 18U)) != 0 &&
            (size == 2U || size == 4U || size == 8U) &&
            (address & (size - 1U)) != 0) {
            lastMemoryFaultCode_ = 0x80000002U;  // STATUS_DATATYPE_MISALIGNMENT
            lastMemoryFaultParameterCount_ = 0;
            return true;
        }
        return false;
    }
    bool unsupported() {
        if (raiseGuestException(cpu_, mem_, 0xC000001DU, 0, start_, 0, 0, 0)) {
            exceptionHandled_ = true;
            return false;
        }
        stop_ = X64StopReason::UnsupportedInstruction;
        faultAddress_ = start_;
        return false;
    }

    // ---- guest memory ----
    bool inRange(uint64_t addr, size_t len) const {
        if (mem_.data == nullptr || addr < mem_.base) return false;
        const uint64_t offset = addr - mem_.base;
        return offset <= mem_.size && len <= mem_.size - static_cast<size_t>(offset);
    }
    size_t readableBytesAt(uint64_t addr) const {
        if (!mem_.executable || mem_.data == nullptr || addr < mem_.base) return 0;
        const uint64_t offset = addr - mem_.base;
        if (offset >= mem_.size) return 0;
        const size_t remaining = mem_.size - static_cast<size_t>(offset);
        return remaining < kX64MaxInstructionBytes ? remaining : kX64MaxInstructionBytes;
    }
    bool readMem(uint64_t addr, void* out, size_t len);
    bool writeMem(uint64_t addr, const void* in, size_t len);
    bool atomicRmw(uint64_t addr, size_t size, AtomicOp op, uint64_t value, uint64_t& old);
    bool atomicCmpxchg(uint64_t addr, size_t size, uint64_t expected, uint64_t desired,
                       uint64_t& old, bool& matched);

    // ---- registers and operands ----
    bool readReg(ZydisRegister reg, uint64_t& value);
    bool writeReg(ZydisRegister reg, uint64_t value);
    void writeGpr(unsigned index, size_t bytes, uint64_t value, unsigned shift = 0);
    bool effectiveAddress(const ZydisDecodedOperand& op, uint64_t& address);
    bool locate(const ZydisDecodedOperand& op, Loc& loc);
    bool load(const Loc& loc, uint64_t& value);
    bool store(const Loc& loc, uint64_t value);
    bool branchTarget(const ZydisDecodedOperand& op, uint64_t& target);

    // ---- flags (lazy for ADD/SUB/logic, eager for the rest) ----
    void materialize();
    uint64_t flags() {
        materialize();
        return cpu_.rflags;
    }
    void setLazy(LazyKind kind, uint64_t a, uint64_t b, uint64_t result, size_t size,
                 bool keepCarry = false);
    void setFlagsEager(uint64_t result, size_t size, bool carry, bool overflow);
    bool conditionTrue(ZydisMnemonic mnemonic, bool& known);

    // ---- instruction groups ----
    Flow execute();
    Flow execAlu(ZydisMnemonic mnemonic);
    Flow execIncDec(bool increment);
    Flow execMov();
    Flow execLea();
    Flow execPush();
    Flow execPop();
    Flow execCall();
    Flow execJmp();
    Flow execRet();
    Flow execJcc(ZydisMnemonic mnemonic);
    Flow execShift(ZydisMnemonic mnemonic);
    Flow execXchg();
    Flow execXadd();
    Flow execCmpxchg();
    Flow execMovExtend(bool sign);
    Flow execBitScan(bool forward);
    Flow execString(StringKind kind, size_t size);
    Flow execCpuid();
    Flow execAdcSbb(bool subtract);
    Flow execNeg();
    Flow execNot();
    Flow execMul(bool signedMul, int operands);
    Flow execDiv(bool signedDiv);
    Flow execCbw();
    Flow execBswap();
    Flow execMovbe();
    Flow execSetcc(ZydisMnemonic m);
    Flow execCmovcc(ZydisMnemonic m);
    Flow execLoop(bool condition);
    Flow execJrcxz();
    Flow execBt(ZydisMnemonic m);
    Flow execPopcnt();
    Flow execLzcnt();
    Flow execTzcnt();
    Flow execRolRor(bool rotateLeft, bool throughCarry);
    Flow execShldShrd(bool shiftLeft);
    Flow execUd2();
    Flow execRdtscp();
    Flow execLahfSahf(bool lahf);
    Flow execFlagOps(ZydisMnemonic m);
    Flow execEnter();
    Flow execLeave();
    Flow execPrefetch();
    Flow execSse(ZydisMnemonic m);
    Flow execX87();
    Flow execVex();
    Flow execBmi(ZydisMnemonic m);
    Flow execCmpxchg16b();
    Flow callHost(uint64_t target, uint64_t returnAddress);

    std::string formatUnsupported(const uint8_t* bytes, size_t length,
                                  const char* mnemonic) const;

    rottr_cpu& cpu_;
    const X64GuestMemory& mem_;
    X64Instruction cur_{};
    uint64_t start_ = 0;
    uint64_t next_ = 0;
    X64StopReason stop_ = X64StopReason::InvalidMemory;
    uint64_t faultAddress_ = 0;
    bool lastMemoryAccessWrite_ = false;
    bool exceptionHandled_ = false;
    uint32_t lastMemoryFaultCode_ = 0xC0000005U;
    uint32_t lastMemoryFaultParameterCount_ = 2;

    LazyKind lazyKind_ = LazyKind::None;
    size_t lazySize_ = 8;
    bool lazyKeepCarry_ = false;
    bool lazyPreviousCarry_ = false;
    uint64_t lazyA_ = 0;
    uint64_t lazyB_ = 0;
    uint64_t lazyResult_ = 0;
};

// ---------------------------------------------------------------------------
// Guest memory
// ---------------------------------------------------------------------------

bool Executor::readMem(uint64_t addr, void* out, size_t len) {
    lastMemoryAccessWrite_ = false;
    lastMemoryFaultCode_ = 0xC0000005U;
    lastMemoryFaultParameterCount_ = 2;
    if (len == 0 || !inRange(addr, len)) return false;
    if (alignmentCheckFault(addr, len)) return false;
    uint8_t* p = mem_.data + static_cast<size_t>(addr - mem_.base);
    if ((len == 1 || len == 2 || len == 4 || len == 8) &&
        (reinterpret_cast<uintptr_t>(p) % len) == 0) {
        switch (len) {
            case 1: {
                const uint8_t v = __atomic_load_n(p, __ATOMIC_RELAXED);
                std::memcpy(out, &v, 1);
                return true;
            }
            case 2: {
                const uint16_t v = __atomic_load_n(reinterpret_cast<uint16_t*>(p), __ATOMIC_RELAXED);
                std::memcpy(out, &v, 2);
                return true;
            }
            case 4: {
                const uint32_t v = __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_RELAXED);
                std::memcpy(out, &v, 4);
                return true;
            }
            default: {
                const uint64_t v = __atomic_load_n(reinterpret_cast<uint64_t*>(p), __ATOMIC_RELAXED);
                std::memcpy(out, &v, 8);
                return true;
            }
        }
    }
    std::memcpy(out, p, len);
    return true;
}

bool Executor::writeMem(uint64_t addr, const void* in, size_t len) {
    lastMemoryAccessWrite_ = true;
    lastMemoryFaultCode_ = 0xC0000005U;
    lastMemoryFaultParameterCount_ = 2;
    if (!mem_.writable || len == 0 || !inRange(addr, len)) return false;
    if (alignmentCheckFault(addr, len)) return false;
    uint8_t* p = mem_.data + static_cast<size_t>(addr - mem_.base);
    if ((len == 1 || len == 2 || len == 4 || len == 8) &&
        (reinterpret_cast<uintptr_t>(p) % len) == 0) {
        switch (len) {
            case 1: {
                uint8_t v = 0;
                std::memcpy(&v, in, 1);
                __atomic_store_n(p, v, __ATOMIC_RELAXED);
                return true;
            }
            case 2: {
                uint16_t v = 0;
                std::memcpy(&v, in, 2);
                __atomic_store_n(reinterpret_cast<uint16_t*>(p), v, __ATOMIC_RELAXED);
                return true;
            }
            case 4: {
                uint32_t v = 0;
                std::memcpy(&v, in, 4);
                __atomic_store_n(reinterpret_cast<uint32_t*>(p), v, __ATOMIC_RELAXED);
                return true;
            }
            default: {
                uint64_t v = 0;
                std::memcpy(&v, in, 8);
                __atomic_store_n(reinterpret_cast<uint64_t*>(p), v, __ATOMIC_RELAXED);
                return true;
            }
        }
    }
    std::memcpy(p, in, len);
    return true;
}

bool Executor::atomicRmw(uint64_t addr, size_t size, AtomicOp op, uint64_t value,
                         uint64_t& old) {
    lastMemoryAccessWrite_ = true;
    lastMemoryFaultCode_ = 0xC0000005U;
    lastMemoryFaultParameterCount_ = 2;
    if (!(size == 1 || size == 2 || size == 4 || size == 8)) return unsupported();
    if (!mem_.writable || !inRange(addr, size)) return memFault(addr);
    if (alignmentCheckFault(addr, size)) return memFault(addr);
    uint8_t* p = mem_.data + static_cast<size_t>(addr - mem_.base);
    if ((reinterpret_cast<uintptr_t>(p) % size) != 0) {
        std::lock_guard<std::mutex> lock(g_unalignedAtomicMutex);
        old = 0;
        std::memcpy(&old, p, size);
        const uint64_t updated = applyOp(op, old, value) & maskFor(size);
        std::memcpy(p, &updated, size);
        return true;
    }
    switch (size) {
        case 1: old = atomicApply<uint8_t>(p, op, value); break;
        case 2: old = atomicApply<uint16_t>(p, op, value); break;
        case 4: old = atomicApply<uint32_t>(p, op, value); break;
        default: old = atomicApply<uint64_t>(p, op, value); break;
    }
    return true;
}

bool Executor::atomicCmpxchg(uint64_t addr, size_t size, uint64_t expected,
                             uint64_t desired, uint64_t& old, bool& matched) {
    lastMemoryAccessWrite_ = true;
    lastMemoryFaultCode_ = 0xC0000005U;
    lastMemoryFaultParameterCount_ = 2;
    if (!(size == 1 || size == 2 || size == 4 || size == 8)) return unsupported();
    if (!mem_.writable || !inRange(addr, size)) return memFault(addr);
    if (alignmentCheckFault(addr, size)) return memFault(addr);
    uint8_t* p = mem_.data + static_cast<size_t>(addr - mem_.base);
    if ((reinterpret_cast<uintptr_t>(p) % size) != 0) {
        std::lock_guard<std::mutex> lock(g_unalignedAtomicMutex);
        old = 0;
        std::memcpy(&old, p, size);
        matched = old == expected;
        if (matched) std::memcpy(p, &desired, size);
        return true;
    }
    switch (size) {
        case 1: matched = atomicCompareExchange<uint8_t>(p, expected, desired, old); break;
        case 2: matched = atomicCompareExchange<uint16_t>(p, expected, desired, old); break;
        case 4: matched = atomicCompareExchange<uint32_t>(p, expected, desired, old); break;
        default: matched = atomicCompareExchange<uint64_t>(p, expected, desired, old); break;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Registers and operands
// ---------------------------------------------------------------------------

void Executor::writeGpr(unsigned index, size_t bytes, uint64_t value, unsigned shift) {
    uint64_t& dst = cpu_.gpr[index & 15U];
    switch (bytes) {
        case 8: dst = value; break;
        case 4: dst = value & 0xffffffffULL; break;  // 32-bit writes zero-extend
        case 2: dst = (dst & ~0xffffULL) | (value & 0xffffULL); break;
        default:
            if (shift == 8) dst = (dst & ~0xff00ULL) | ((value & 0xffULL) << 8U);
            else dst = (dst & ~0xffULL) | (value & 0xffULL);
            break;
    }
}

bool Executor::readReg(ZydisRegister reg, uint64_t& value) {
    unsigned index = 0, shift = 0;
    size_t bytes = 0;
    if (!gprInfo(reg, index, shift, bytes)) return unsupported();
    value = (cpu_.gpr[index] >> shift) & maskFor(bytes);
    return true;
}

bool Executor::writeReg(ZydisRegister reg, uint64_t value) {
    unsigned index = 0, shift = 0;
    size_t bytes = 0;
    if (!gprInfo(reg, index, shift, bytes)) return unsupported();
    writeGpr(index, bytes, value, shift);
    return true;
}

bool Executor::effectiveAddress(const ZydisDecodedOperand& op, uint64_t& address) {
    const auto& m = op.mem;
    uint64_t a = 0;
    if (m.base == ZYDIS_REGISTER_RIP || m.base == ZYDIS_REGISTER_EIP) {
        a = next_;
    } else if (m.base != ZYDIS_REGISTER_NONE) {
        uint64_t base = 0;
        if (!readReg(m.base, base)) return false;
        a = base;
    }
    if (m.index != ZYDIS_REGISTER_NONE) {
        uint64_t index = 0;
        if (!readReg(m.index, index)) return false;
        a += index * static_cast<uint64_t>(m.scale);
    }
    if (m.disp.has_displacement) a += static_cast<uint64_t>(m.disp.value);
    if (cur_.info.address_width == 32) a &= 0xffffffffULL;
    else if (cur_.info.address_width == 16) a &= 0xffffULL;
    if (m.type == ZYDIS_MEMOP_TYPE_MEM) {
        if (m.segment == ZYDIS_REGISTER_FS) a += cpu_.fsBase;
        else if (m.segment == ZYDIS_REGISTER_GS) a += cpu_.gsBase;
    }
    address = a;
    return true;
}

bool Executor::locate(const ZydisDecodedOperand& op, Loc& loc) {
    switch (op.type) {
        case ZYDIS_OPERAND_TYPE_REGISTER: {
            if (op.reg.value >= ZYDIS_REGISTER_XMM0 && op.reg.value <= ZYDIS_REGISTER_XMM15) {
                loc.kind = Loc::Kind::Xmm;
                loc.xmmIndex = static_cast<unsigned>(op.reg.value - ZYDIS_REGISTER_XMM0);
                loc.size = static_cast<size_t>(op.size) / 8U;
                if (loc.size == 0) loc.size = 2;
                return true;
            }
            unsigned index = 0, shift = 0;
            size_t bytes = 0;
            if (!gprInfo(op.reg.value, index, shift, bytes)) return unsupported();
            loc.kind = Loc::Kind::Reg;
            loc.reg = op.reg.value;
            loc.size = bytes;
            return true;
        }
        case ZYDIS_OPERAND_TYPE_MEMORY:
            loc.kind = Loc::Kind::Mem;
            loc.size = static_cast<size_t>(op.size) / 8U;
            return effectiveAddress(op, loc.addr);
        case ZYDIS_OPERAND_TYPE_IMMEDIATE:
            loc.kind = Loc::Kind::Imm;
            loc.size = static_cast<size_t>(op.size) / 8U;
            loc.imm = op.imm.is_signed ? static_cast<uint64_t>(op.imm.value.s)
                                       : static_cast<uint64_t>(op.imm.value.u);
            return true;
        default:
            return unsupported();
    }
}
}

bool Executor::load(const Loc& loc, uint64_t& value) {
    switch (loc.kind) {
        case Loc::Kind::Reg:
            return readReg(loc.reg, value);
        case Loc::Kind::Imm:
            value = loc.imm;
            return true;
        case Loc::Kind::Mem:
            value = 0;
            if (loc.size == 0 || loc.size > 8) return unsupported();
            if (!readMem(loc.addr, &value, loc.size)) return memFault(loc.addr);
            return true;
        case Loc::Kind::Xmm:
            value = 0;
            if (loc.size == 0 || loc.size > 8) return unsupported();
            std::memcpy(&value, cpu_.xmm[loc.xmmIndex], loc.size);
            return true;
    }
    return false;
}

bool Executor::store(const Loc& loc, uint64_t value) {
    switch (loc.kind) {
        case Loc::Kind::Reg:
            return writeReg(loc.reg, value);
        case Loc::Kind::Mem:
            if (loc.size == 0 || loc.size > 8) return unsupported();
            if (!writeMem(loc.addr, &value, loc.size)) return memFault(loc.addr);
            return true;
        case Loc::Kind::Xmm:
            if (loc.size == 0 || loc.size > 8) return unsupported();
            std::memcpy(cpu_.xmm[loc.xmmIndex], &value, loc.size);
            return true;
        case Loc::Kind::Imm:
            return unsupported();
    }
    return false;
}

bool Executor::branchTarget(const ZydisDecodedOperand& op, uint64_t& target) {
    if (op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
        target = op.imm.is_relative ? next_ + static_cast<uint64_t>(op.imm.value.s)
                                    : static_cast<uint64_t>(op.imm.value.u);
        return true;
    }
    Loc loc;
    if (!locate(op, loc)) return false;
    return load(loc, target);
}

// ---------------------------------------------------------------------------
// Flags
// ---------------------------------------------------------------------------

void Executor::materialize() {
    if (lazyKind_ == LazyKind::None) return;
    const uint64_t sign = signBitFor(lazySize_);
    const uint64_t result = lazyResult_;
    uint64_t f = 0;
    if (result == 0) f |= kFlagZero;
    if ((result & sign) != 0) f |= kFlagSign;
    if (parityEven(result)) f |= kFlagParity;
    if (lazyKind_ == LazyKind::Add) {
        if (result < lazyA_) f |= kFlagCarry;
        if (((lazyA_ ^ lazyB_ ^ result) & 0x10ULL) != 0) f |= kFlagAuxiliary;
        if (((lazyA_ ^ result) & (lazyB_ ^ result) & sign) != 0) f |= kFlagOverflow;
    } else if (lazyKind_ == LazyKind::Sub) {
        if (lazyA_ < lazyB_) f |= kFlagCarry;
        if (((lazyA_ ^ lazyB_ ^ result) & 0x10ULL) != 0) f |= kFlagAuxiliary;
        if (((lazyA_ ^ lazyB_) & (lazyA_ ^ result) & sign) != 0) f |= kFlagOverflow;
    }
    if (lazyKeepCarry_) {
        f &= ~kFlagCarry;
        if (lazyPreviousCarry_) f |= kFlagCarry;
    }
    cpu_.rflags = (cpu_.rflags & ~kArithmeticFlags) | f;
    lazyKind_ = LazyKind::None;
    lazyKeepCarry_ = false;
}

void Executor::setLazy(LazyKind kind, uint64_t a, uint64_t b, uint64_t result,
                       size_t size, bool keepCarry) {
    bool previousCarry = false;
    if (keepCarry) previousCarry = (flags() & kFlagCarry) != 0;
    const uint64_t mask = maskFor(size);
    lazyKind_ = kind;
    lazySize_ = size;
    lazyA_ = a & mask;
    lazyB_ = b & mask;
    lazyResult_ = result & mask;
    lazyKeepCarry_ = keepCarry;
    lazyPreviousCarry_ = previousCarry;
}

void Executor::setFlagsEager(uint64_t result, size_t size, bool carry, bool overflow) {
    materialize();
    const uint64_t r = result & maskFor(size);
    uint64_t f = 0;
    if (r == 0) f |= kFlagZero;
    if ((r & signBitFor(size)) != 0) f |= kFlagSign;
    if (parityEven(r)) f |= kFlagParity;
    if (carry) f |= kFlagCarry;
    if (overflow) f |= kFlagOverflow;
    cpu_.rflags = (cpu_.rflags & ~kArithmeticFlags) | f;
}

bool Executor::conditionTrue(ZydisMnemonic mnemonic, bool& known) {
    known = true;
    const uint64_t f = flags();
    const bool cf = (f & kFlagCarry) != 0;
    const bool pf = (f & kFlagParity) != 0;
    const bool zf = (f & kFlagZero) != 0;
    const bool sf = (f & kFlagSign) != 0;
    const bool of = (f & kFlagOverflow) != 0;
    switch (mnemonic) {
        case ZYDIS_MNEMONIC_JO: return of;
        case ZYDIS_MNEMONIC_JNO: return !of;
        case ZYDIS_MNEMONIC_JB: return cf;
        case ZYDIS_MNEMONIC_JNB: return !cf;
        case ZYDIS_MNEMONIC_JZ: return zf;
        case ZYDIS_MNEMONIC_JNZ: return !zf;
        case ZYDIS_MNEMONIC_JBE: return cf || zf;
        case ZYDIS_MNEMONIC_JNBE: return !cf && !zf;
        case ZYDIS_MNEMONIC_JS: return sf;
        case ZYDIS_MNEMONIC_JNS: return !sf;
        case ZYDIS_MNEMONIC_JP: return pf;
        case ZYDIS_MNEMONIC_JNP: return !pf;
        case ZYDIS_MNEMONIC_JL: return sf != of;
        case ZYDIS_MNEMONIC_JNL: return sf == of;
        case ZYDIS_MNEMONIC_JLE: return zf || (sf != of);
        case ZYDIS_MNEMONIC_JNLE: return !zf && (sf == of);
        default:
            known = false;
            return false;
    }
}

// ---------------------------------------------------------------------------
// Instruction groups
// ---------------------------------------------------------------------------

Executor::Flow Executor::execAlu(ZydisMnemonic m) {
    const ZydisDecodedOperand* ops = cur_.operands;
    Loc dst, src;
    if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    uint64_t b = 0;
    if (!load(src, b)) return Flow::Fail;
    b &= mask;
    const bool writes = (m != ZYDIS_MNEMONIC_CMP && m != ZYDIS_MNEMONIC_TEST);
    const bool locked = (cur_.info.attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0 &&
                        dst.kind == Loc::Kind::Mem && writes;
    uint64_t a = 0;
    if (locked) {
        AtomicOp op = AtomicOp::Add;
        switch (m) {
            case ZYDIS_MNEMONIC_ADD: op = AtomicOp::Add; break;
            case ZYDIS_MNEMONIC_SUB: op = AtomicOp::Sub; break;
            case ZYDIS_MNEMONIC_AND: op = AtomicOp::And; break;
            case ZYDIS_MNEMONIC_OR: op = AtomicOp::Or; break;
            case ZYDIS_MNEMONIC_XOR: op = AtomicOp::Xor; break;
            default: unsupported(); return Flow::Fail;
        }
        if (!atomicRmw(dst.addr, size, op, b, a)) return Flow::Fail;
    } else {
        if (!load(dst, a)) return Flow::Fail;
    }
    a &= mask;
    uint64_t result = 0;
    switch (m) {
        case ZYDIS_MNEMONIC_ADD: result = a + b; break;
        case ZYDIS_MNEMONIC_SUB:
        case ZYDIS_MNEMONIC_CMP: result = a - b; break;
        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_TEST: result = a & b; break;
        case ZYDIS_MNEMONIC_OR: result = a | b; break;
        default: result = a ^ b; break;
    }
    result &= mask;
    if (writes && !locked && !store(dst, result)) return Flow::Fail;
    if (m == ZYDIS_MNEMONIC_ADD) setLazy(LazyKind::Add, a, b, result, size);
    else if (m == ZYDIS_MNEMONIC_SUB || m == ZYDIS_MNEMONIC_CMP)
        setLazy(LazyKind::Sub, a, b, result, size);
    else setLazy(LazyKind::Logic, a, b, result, size);
    return Flow::Next;
}

Executor::Flow Executor::execIncDec(bool increment) {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    const bool locked = (cur_.info.attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0 &&
                        dst.kind == Loc::Kind::Mem;
    uint64_t a = 0;
    if (locked) {
        if (!atomicRmw(dst.addr, size, increment ? AtomicOp::Add : AtomicOp::Sub, 1, a))
            return Flow::Fail;
    } else if (!load(dst, a)) {
        return Flow::Fail;
    }
    a &= mask;
    const uint64_t result = (increment ? a + 1U : a - 1U) & mask;
    if (!locked && !store(dst, result)) return Flow::Fail;
    // INC/DEC update every arithmetic flag except CF.
    setLazy(increment ? LazyKind::Add : LazyKind::Sub, a, 1, result, size, true);
    return Flow::Next;
}

Executor::Flow Executor::execMov() {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    uint64_t value = 0;
    if (!load(src, value)) return Flow::Fail;
    return store(dst, value) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execLea() {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    uint64_t address = 0;
    if (!effectiveAddress(cur_.operands[1], address)) return Flow::Fail;
    return store(dst, address) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execPush() {
    Loc src;
    if (!locate(cur_.operands[0], src)) return Flow::Fail;
    const size_t size = static_cast<size_t>(cur_.operands[0].size) / 8U;
    if (size != 2 && size != 8) {
        unsupported();
        return Flow::Fail;
    }
    uint64_t value = 0;
    if (!load(src, value)) return Flow::Fail;
    const uint64_t sp = cpu_.gpr[4] - size;
    if (!writeMem(sp, &value, size)) {
        memFault(sp);
        return Flow::Fail;
    }
    cpu_.gpr[4] = sp;
    return Flow::Next;
}

Executor::Flow Executor::execPop() {
    const size_t size = static_cast<size_t>(cur_.operands[0].size) / 8U;
    if (size != 2 && size != 8) {
        unsupported();
        return Flow::Fail;
    }
    uint64_t value = 0;
    if (!readMem(cpu_.gpr[4], &value, size)) {
        memFault(cpu_.gpr[4]);
        return Flow::Fail;
    }
    cpu_.gpr[4] += size;
    // A memory destination addressed through RSP uses the incremented RSP.
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    return store(dst, value) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::callHost(uint64_t target, uint64_t returnAddress) {
    materialize();
    uint64_t result = 0;
    if (!callHostProc(target, cpu_, mem_, result)) {
        stop_ = X64StopReason::InvalidMemory;
        faultAddress_ = start_;
        return Flow::Fail;
    }
    // A fiber switch redirected execution: the host function already placed the
    // target's RSP and registers, so the return address is not consumed here.
    if (const uint64_t redirect = takeHostCallRedirect()) {
        cpu_.rip = redirect;
        return Flow::Jumped;
    }
    cpu_.gpr[0] = result;
    cpu_.gpr[4] += 8;
    cpu_.rip = returnAddress;
    return Flow::Jumped;
}

Executor::Flow Executor::execCall() {
    uint64_t target = 0;
    if (!branchTarget(cur_.operands[0], target)) return Flow::Fail;
    const uint64_t returnAddress = next_;
    const uint64_t sp = cpu_.gpr[4] - 8U;
    if (!writeMem(sp, &returnAddress, 8)) {
        memFault(sp);
        return Flow::Fail;
    }
    cpu_.gpr[4] = sp;
    if (resolveHostCallProc(target) != nullptr) return callHost(target, returnAddress);
    cpu_.rip = target;
    return Flow::Jumped;
}

Executor::Flow Executor::execJmp() {
    uint64_t target = 0;
    if (!branchTarget(cur_.operands[0], target)) return Flow::Fail;
    if (resolveHostCallProc(target) != nullptr) {
        // Import thunk (jmp [IAT]): the caller's return address is already on
        // the stack, so run the host function and then return through it.
        materialize();
        uint64_t result = 0;
        if (!callHostProc(target, cpu_, mem_, result)) {
            stop_ = X64StopReason::InvalidMemory;
            faultAddress_ = start_;
            return Flow::Fail;
        }
        if (const uint64_t redirect = takeHostCallRedirect()) {
            cpu_.rip = redirect;
            return Flow::Jumped;
        }
        cpu_.gpr[0] = result;
        uint64_t returnAddress = 0;
        if (!readMem(cpu_.gpr[4], &returnAddress, 8)) {
            memFault(cpu_.gpr[4]);
            return Flow::Fail;
        }
        cpu_.gpr[4] += 8;
        cpu_.rip = returnAddress;
        return Flow::Jumped;
    }
    cpu_.rip = target;
    return Flow::Jumped;
}

Executor::Flow Executor::execRet() {
    uint64_t returnAddress = 0;
    if (!readMem(cpu_.gpr[4], &returnAddress, 8)) {
        memFault(cpu_.gpr[4]);
        return Flow::Fail;
    }
    uint64_t extra = 0;
    if (cur_.info.operand_count_visible >= 1 &&
        cur_.operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        extra = static_cast<uint64_t>(cur_.operands[0].imm.value.u) & 0xffffULL;
    cpu_.gpr[4] += 8U + extra;
    cpu_.rip = returnAddress;
    return Flow::Jumped;
}

Executor::Flow Executor::execJcc(ZydisMnemonic m) {
    bool known = false;
    const bool taken = conditionTrue(m, known);
    if (!known) {
        unsupported();
        return Flow::Fail;
    }
    if (!taken) return Flow::Next;
    uint64_t target = 0;
    if (!branchTarget(cur_.operands[0], target)) return Flow::Fail;
    cpu_.rip = target;
    return Flow::Jumped;
}

Executor::Flow Executor::execShift(ZydisMnemonic m) {
    const ZydisDecodedOperand* ops = cur_.operands;
    Loc dst;
    if (!locate(ops[0], dst)) return Flow::Fail;
    const size_t size = dst.size;
    const unsigned bits = static_cast<unsigned>(size * 8U);
    const uint64_t mask = maskFor(size);
    uint64_t rawCount = 1;
    if (cur_.info.operand_count_visible >= 2) {
        Loc countLoc;
        if (!locate(ops[1], countLoc) || !load(countLoc, rawCount)) return Flow::Fail;
    }
    const unsigned count = static_cast<unsigned>(rawCount & (size == 8 ? 63U : 31U));
    uint64_t a = 0;
    if (!load(dst, a)) return Flow::Fail;
    a &= mask;
    if (count == 0) return Flow::Next;  // no operand or flag change

    uint64_t result = 0;
    bool carry = false;
    bool overflow = false;
    if (m == ZYDIS_MNEMONIC_SHL) {
        result = (a << count) & mask;
        carry = count <= bits && ((a >> (bits - count)) & 1U) != 0;
        overflow = ((result & signBitFor(size)) != 0) != carry;
    } else if (m == ZYDIS_MNEMONIC_SHR) {
        result = a >> count;
        carry = ((a >> (count - 1U)) & 1U) != 0;
        overflow = (a & signBitFor(size)) != 0;
    } else {  // SAR
        const int64_t signedValue = static_cast<int64_t>(signExtend(a, size));
        const unsigned wide = count > 63U ? 63U : count;
        result = static_cast<uint64_t>(signedValue >> wide) & mask;
        carry = ((static_cast<uint64_t>(signedValue) >> (wide - 1U)) & 1U) != 0;
        overflow = false;
    }
    if (!store(dst, result)) return Flow::Fail;
    setFlagsEager(result, size, carry, overflow);
    return Flow::Next;
}

Executor::Flow Executor::execXchg() {
    Loc a, b;
    if (!locate(cur_.operands[0], a) || !locate(cur_.operands[1], b)) return Flow::Fail;
    if (a.kind == Loc::Kind::Mem || b.kind == Loc::Kind::Mem) {
        // XCHG with a memory operand is implicitly locked.
        const Loc& memLoc = (a.kind == Loc::Kind::Mem) ? a : b;
        const Loc& regLoc = (a.kind == Loc::Kind::Mem) ? b : a;
        uint64_t value = 0;
        if (!load(regLoc, value)) return Flow::Fail;
        uint64_t old = 0;
        if (!atomicRmw(memLoc.addr, memLoc.size, AtomicOp::Exchange, value, old))
            return Flow::Fail;
        return store(regLoc, old) ? Flow::Next : Flow::Fail;
    }
    uint64_t va = 0, vb = 0;
    if (!load(a, va) || !load(b, vb)) return Flow::Fail;
    if (!store(a, vb) || !store(b, va)) return Flow::Fail;
    return Flow::Next;
}

Executor::Flow Executor::execXadd() {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    uint64_t addend = 0;
    if (!load(src, addend)) return Flow::Fail;
    addend &= mask;
    uint64_t old = 0;
    if (dst.kind == Loc::Kind::Mem) {
        if (!atomicRmw(dst.addr, size, AtomicOp::Add, addend, old)) return Flow::Fail;
    } else {
        if (!load(dst, old)) return Flow::Fail;
        if (!store(dst, (old + addend) & mask)) return Flow::Fail;
    }
    old &= mask;
    if (!store(src, old)) return Flow::Fail;
    setLazy(LazyKind::Add, old, addend, (old + addend) & mask, size);
    return Flow::Next;
}

Executor::Flow Executor::execCmpxchg() {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    uint64_t desired = 0;
    if (!load(src, desired)) return Flow::Fail;
    desired &= mask;
    const uint64_t accumulator = cpu_.gpr[0] & mask;
    uint64_t old = 0;
    bool matched = false;
    if (dst.kind == Loc::Kind::Mem) {
        if (!atomicCmpxchg(dst.addr, size, accumulator, desired, old, matched))
            return Flow::Fail;
    } else {
        if (!load(dst, old)) return Flow::Fail;
        old &= mask;
        matched = old == accumulator;
        if (matched && !store(dst, desired)) return Flow::Fail;
    }
    old &= mask;
    setLazy(LazyKind::Sub, accumulator, old, accumulator - old, size);
    if (!matched) writeGpr(0, size, old);
    return Flow::Next;
}

Executor::Flow Executor::execMovExtend(bool sign) {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    uint64_t value = 0;
    if (!load(src, value)) return Flow::Fail;
    value &= maskFor(src.size);
    if (sign) value = signExtend(value, src.size);
    return store(dst, value) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execBitScan(bool forward) {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    uint64_t value = 0;
    if (!load(src, value)) return Flow::Fail;
    value &= maskFor(src.size);
    materialize();
    if (value == 0) {
        cpu_.rflags |= kFlagZero;  // destination is left unchanged
        return Flow::Next;
    }
    cpu_.rflags &= ~kFlagZero;
    const uint64_t index = forward ? static_cast<uint64_t>(__builtin_ctzll(value))
                                   : static_cast<uint64_t>(63 - __builtin_clzll(value));
    return store(dst, index) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execString(StringKind kind, size_t size) {
    const uint64_t attributes = cur_.info.attributes;
    const bool rep = (attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE)) != 0;
    const bool repne = (attributes & ZYDIS_ATTRIB_HAS_REPNE) != 0;
    const bool repeated = rep || repne;
    if (repeated && cpu_.gpr[1] == 0) return Flow::Next;
    const uint64_t mask = maskFor(size);
    const bool backwards = (flags() & kFlagDirection) != 0;
    const uint64_t step = backwards ? static_cast<uint64_t>(0) - size : static_cast<uint64_t>(size);
    for (;;) {
        switch (kind) {
            case StringKind::Movs: {
                uint64_t value = 0;
                if (!readMem(cpu_.gpr[6], &value, size)) {
                    memFault(cpu_.gpr[6]);
                    return Flow::Fail;
                }
                if (!writeMem(cpu_.gpr[7], &value, size)) {
                    memFault(cpu_.gpr[7]);
                    return Flow::Fail;
                }
                cpu_.gpr[6] += step;
                cpu_.gpr[7] += step;
                break;
            }
            case StringKind::Cmps: {
                uint64_t left = 0, right = 0;
                if (!readMem(cpu_.gpr[6], &left, size)) {
                    memFault(cpu_.gpr[6]);
                    return Flow::Fail;
                }
                if (!readMem(cpu_.gpr[7], &right, size)) {
                    memFault(cpu_.gpr[7]);
                    return Flow::Fail;
                }
                setLazy(LazyKind::Sub, left, right, (left - right) & mask, size);
                cpu_.gpr[6] += step;
                cpu_.gpr[7] += step;
                break;
            }
            case StringKind::Scas: {
                uint64_t memValue = 0;
                if (!readMem(cpu_.gpr[7], &memValue, size)) {
                    memFault(cpu_.gpr[7]);
                    return Flow::Fail;
                }
                const uint64_t accumulator = cpu_.gpr[0] & mask;
                setLazy(LazyKind::Sub, accumulator, memValue,
                        (accumulator - memValue) & mask, size);
                cpu_.gpr[7] += step;
                break;
            }
            case StringKind::Lods: {
                uint64_t value = 0;
                if (!readMem(cpu_.gpr[6], &value, size)) {
                    memFault(cpu_.gpr[6]);
                    return Flow::Fail;
                }
                writeGpr(0, size, value);
                cpu_.gpr[6] += step;
                break;
            }
            case StringKind::Stos: {
                const uint64_t value = cpu_.gpr[0] & mask;
                if (!writeMem(cpu_.gpr[7], &value, size)) {
                    memFault(cpu_.gpr[7]);
                    return Flow::Fail;
                }
                cpu_.gpr[7] += step;
                break;
            }
        }
        if (!repeated) break;
        cpu_.gpr[1] -= 1;
        if (cpu_.gpr[1] == 0) break;
        if (kind == StringKind::Cmps || kind == StringKind::Scas) {
            const bool zero = (flags() & kFlagZero) != 0;
            if (rep && !zero) break;
            if (repne && zero) break;
        }
    }
    return Flow::Next;
}

Executor::Flow Executor::execCpuid() {
    const uint32_t leaf = static_cast<uint32_t>(cpu_.gpr[0]);
    const uint32_t subleaf = static_cast<uint32_t>(cpu_.gpr[1]);
    uint32_t a = 0, b = 0, c = 0, d = 0;
    if (leaf == 0) {
        a = kX64BasicMaxLeaf;
        std::memcpy(&b, "ROTT", 4);
        std::memcpy(&d, "R-RE", 4);
        std::memcpy(&c, "COMP", 4);
    } else if (leaf == 1) {
        a = 0x00000663;
        b = (1U << 16) | (8U << 8);
        c = x64CpuidFeatureMask(leaf, 0, X64CpuidRegister::Ecx);
        d = x64CpuidFeatureMask(leaf, 0, X64CpuidRegister::Edx);
    } else if (leaf == 7 && subleaf == 0) {
        b = x64CpuidFeatureMask(leaf, subleaf, X64CpuidRegister::Ebx);
        c = x64CpuidFeatureMask(leaf, subleaf, X64CpuidRegister::Ecx);
        d = x64CpuidFeatureMask(leaf, subleaf, X64CpuidRegister::Edx);
    } else if (leaf == 0xDU) {
        if (subleaf == 0) {
            a = x64CpuidFeatureMask(leaf, subleaf, X64CpuidRegister::Eax);
            b = kX64XsaveAreaBaseSize +
                ((cpu_.xcr0 & (1ULL << 2U)) != 0 ? kX64XsaveAvxSize : 0U);
            c = kX64XsaveAreaMaxSize;
        } else if (subleaf == 1) {
            a = x64CpuidFeatureMask(leaf, subleaf, X64CpuidRegister::Eax);
        } else if (subleaf == 2) {
            a = kX64XsaveAvxSize;
            b = kX64XsaveAvxOffset;
        }
    } else if (leaf == 4 && subleaf < 3) {
        const uint32_t waysMinusOne = 7U;
        b = (waysMinusOne << 22U) | 63U;
        if (subleaf == 0) {
            a = 1U | (1U << 5U) | (1U << 8U);  // L1 data, 32 KiB
            c = 63U;
        } else if (subleaf == 1) {
            a = 2U | (1U << 5U) | (1U << 8U);  // L1 instruction, 32 KiB
            c = 63U;
        } else {
            a = 3U | (2U << 5U) | (1U << 8U);  // L2 unified, 512 KiB
            c = 1023U;
        }
    } else if (leaf == 0x1FU && subleaf < 2) {
        a = 0;  // one logical processor at each topology level
        b = 1;
        c = (subleaf & 0xFFU) | ((subleaf == 0 ? 1U : 2U) << 8U);
        d = 0;  // x2APIC ID 0
    } else if (leaf >= 0x80000002U && leaf <= 0x80000004U) {
        static constexpr char brand[48] = "ROTTR Recomp x86-64 Virtual CPU";
        const size_t offset = static_cast<size_t>(leaf - 0x80000002U) * 16U;
        std::memcpy(&a, brand + offset, 4);
        std::memcpy(&b, brand + offset + 4U, 4);
        std::memcpy(&c, brand + offset + 8U, 4);
        std::memcpy(&d, brand + offset + 12U, 4);
    } else if (leaf == 0x80000000U) {
        a = kX64ExtendedMaxLeaf;
    } else if (leaf == 0x80000001U) {
        c = x64CpuidFeatureMask(leaf, 0, X64CpuidRegister::Ecx);
        d = x64CpuidFeatureMask(leaf, 0, X64CpuidRegister::Edx);
    } else if (leaf == 0x80000005U) {
        c = 0x20080140U;  // 32 KiB, 8-way, 64-byte L1 data cache
        d = 0x20080140U;  // 32 KiB, 8-way, 64-byte L1 instruction cache
    } else if (leaf == 0x80000006U) {
        c = 0x02006140U;  // 512 KiB, 8-way, 64-byte L2 cache
    }
    cpu_.gpr[0] = a;
    cpu_.gpr[3] = b;
    cpu_.gpr[1] = c;
    cpu_.gpr[2] = d;
    return Flow::Next;
}

// ---------------------------------------------------------------------------
// B3 integer instruction families
// ---------------------------------------------------------------------------

Executor::Flow Executor::execAdcSbb(bool subtract) {
    const ZydisDecodedOperand* ops = cur_.operands;
    Loc dst, src;
    if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    const uint64_t sign = signBitFor(size);
    uint64_t a = 0, b = 0;
    if (!load(dst, a) || !load(src, b)) return Flow::Fail;
    a &= mask; b &= mask;
    materialize();
    const uint64_t cin = (cpu_.rflags & kFlagCarry) ? 1ULL : 0ULL;
    unsigned __int128 wide = 0;
    bool carry = false;
    bool overflow = false;
    uint64_t result = 0;
    if (!subtract) {
        wide = (unsigned __int128)a + b + cin;
        result = static_cast<uint64_t>(wide) & mask;
        carry = wide > mask;
        overflow = (((a ^ result) & (b ^ result) & sign) != 0);
    } else {
        wide = (unsigned __int128)a - b - cin;
        result = static_cast<uint64_t>(wide) & mask;
        carry = (unsigned __int128)a < (unsigned __int128)b + cin;
        overflow = (((a ^ b) & (a ^ result) & sign) != 0);
    }
    if (!store(dst, result)) return Flow::Fail;
    uint64_t f = 0;
    if (result == 0) f |= kFlagZero;
    if ((result & sign) != 0) f |= kFlagSign;
    if (parityEven(result)) f |= kFlagParity;
    if (carry) f |= kFlagCarry;
    if (overflow) f |= kFlagOverflow;
    if (((a ^ b ^ result) & 0x10ULL) != 0) f |= kFlagAuxiliary;
    cpu_.rflags = (cpu_.rflags & ~kArithmeticFlags) | f;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execNeg() {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    const uint64_t sign = signBitFor(size);
    uint64_t a = 0;
    if (!load(dst, a)) return Flow::Fail;
    a &= mask;
    const uint64_t result = (0ULL - a) & mask;
    if (!store(dst, result)) return Flow::Fail;
    const bool carry = (a != 0);
    const bool overflow = (a == sign);
    uint64_t f = 0;
    if (result == 0) f |= kFlagZero;
    if ((result & sign) != 0) f |= kFlagSign;
    if (parityEven(result)) f |= kFlagParity;
    if (carry) f |= kFlagCarry;
    if (overflow) f |= kFlagOverflow;
    if ((a & 0x0fULL) != 0) f |= kFlagAuxiliary;
    cpu_.rflags = (cpu_.rflags & ~kArithmeticFlags) | f;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execNot() {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    uint64_t a = 0;
    if (!load(dst, a)) return Flow::Fail;
    return store(dst, ~a & maskFor(dst.size)) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execMul(bool signedMul, int operands) {
    const ZydisDecodedOperand* ops = cur_.operands;
    // Simplified: handle common 1-operand MUL/IMUL using RAX accumulator.
    Loc rmLoc;
    if (!locate(ops[0], rmLoc)) return Flow::Fail;
    uint64_t rm = 0;
    if (!load(rmLoc, rm)) return Flow::Fail;
    rm &= maskFor(rmLoc.size);
    const size_t accSize = rmLoc.size;
    const uint64_t accMask = maskFor(accSize);

    if (operands == 1) {
        uint64_t acc = cpu_.gpr[0] & accMask;
        unsigned __int128 prod = 0;
        if (signedMul) {
            __int128 sa = signExtend(acc, accSize);
            __int128 sb = signExtend(rm, accSize);
            prod = (unsigned __int128)((__int128)sa * sb);
        } else {
            prod = (unsigned __int128)acc * rm;
        }
        const uint64_t low = static_cast<uint64_t>(prod) & accMask;
        const uint64_t high = static_cast<uint64_t>(prod >> (accSize * 8U)) & accMask;
        // store low to RAX (or AL/AX/EAX)
        writeGpr(0, accSize, low);
        if (accSize == 1) {
            cpu_.gpr[0] = (cpu_.gpr[0] & ~0xff00ULL) | ((high & 0xffULL) << 8); // AH
        } else if (accSize == 2) {
            cpu_.gpr[2] = (cpu_.gpr[2] & ~0xffffULL) | (high & 0xffffULL); // DX
        } else if (accSize == 4) {
            cpu_.gpr[2] = (cpu_.gpr[2] & ~0xffffffffULL) | (high & 0xffffffffULL); // EDX
        } else {
            cpu_.gpr[2] = high; // RDX
        }
        // flags
        const bool cf = (high != (signedMul ? (low & signBitFor(accSize) ? accMask : 0) : 0));
        materialize();
        uint64_t f = cpu_.rflags & ~kArithmeticFlags;
        if (cf) f |= kFlagCarry | kFlagOverflow;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }

    if (operands == 2) {
        Loc dstLoc;
        if (!locate(ops[0], dstLoc)) return Flow::Fail;
        uint64_t dst = 0;
        if (!load(dstLoc, dst)) return Flow::Fail;
        dst &= maskFor(dstLoc.size);
        // Two-operand IMUL is dst = dst * ops[1]; ops[0] was loaded above as
        // the one-operand form's multiplicand and must not be reused here.
        Loc srcLoc2;
        uint64_t src = 0;
        if (!locate(ops[1], srcLoc2) || !load(srcLoc2, src)) return Flow::Fail;
        src &= maskFor(dstLoc.size);
        __int128 prod = signedMul ? (__int128)signExtend(dst, dstLoc.size) * (__int128)signExtend(src, dstLoc.size)
                                 : (__int128)((unsigned __int128)dst * src);
        const uint64_t result = static_cast<uint64_t>(prod) & maskFor(dstLoc.size);
        const uint64_t high = static_cast<uint64_t>(prod >> (dstLoc.size * 8U)) & maskFor(dstLoc.size);
        const bool overflow = (high != (signedMul && (result & signBitFor(dstLoc.size)) ? maskFor(dstLoc.size) : 0));
        if (!store(dstLoc, result)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~kArithmeticFlags;
        if (overflow) f |= kFlagCarry | kFlagOverflow;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }

    if (operands == 3) {
        Loc dstLoc;
        if (!locate(ops[0], dstLoc)) return Flow::Fail;
        uint64_t src1 = 0;
        Loc srcLoc;
        if (!locate(ops[1], srcLoc) || !load(srcLoc, src1)) return Flow::Fail;
        src1 &= maskFor(dstLoc.size);
        uint64_t imm = 0;
        // third operand immediate
        // Zydis exposes signed and unsigned immediate views separately.
        imm = cur_.operands[2].imm.is_signed
                ? static_cast<uint64_t>(cur_.operands[2].imm.value.s)
                : cur_.operands[2].imm.value.u;
        imm &= maskFor(dstLoc.size);
        __int128 prod = (__int128)signExtend(src1, dstLoc.size) * (__int128)signExtend(imm, dstLoc.size);
        const uint64_t result = static_cast<uint64_t>(prod) & maskFor(dstLoc.size);
        const uint64_t high = static_cast<uint64_t>(prod >> (dstLoc.size * 8U)) & maskFor(dstLoc.size);
        const bool overflow = (high != (signedMul && (result & signBitFor(dstLoc.size)) ? maskFor(dstLoc.size) : 0));
        if (!store(dstLoc, result)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~kArithmeticFlags;
        if (overflow) f |= kFlagCarry | kFlagOverflow;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    return Flow::Fail;
}

Executor::Flow Executor::execDiv(bool signedDiv) {
    const ZydisDecodedOperand* ops = cur_.operands;
    Loc rmLoc;
    if (!locate(ops[0], rmLoc)) return Flow::Fail;
    uint64_t rm = 0;
    if (!load(rmLoc, rm)) return Flow::Fail;
    const size_t size = rmLoc.size;
    rm &= maskFor(size);

    const auto divideFault = [&](uint32_t code) {
        if (raiseGuestException(cpu_, mem_, code, 0, start_, 0, 0, 0)) {
            exceptionHandled_ = true;
        } else {
            stop_ = X64StopReason::InvalidCpuState;
            faultAddress_ = start_;
        }
        return Flow::Fail;
    };
    if (rm == 0) return divideFault(0xC0000094U);  // STATUS_INTEGER_DIVIDE_BY_ZERO

    if (size == 1) {
        const uint16_t dividendBits = static_cast<uint16_t>(cpu_.gpr[0]);
        if (signedDiv) {
            int16_t dividend = 0;
            int8_t divisor = 0;
            const uint8_t divisorBits = static_cast<uint8_t>(rm);
            std::memcpy(&dividend, &dividendBits, sizeof(dividend));
            std::memcpy(&divisor, &divisorBits, sizeof(divisor));
            const int32_t quotient = static_cast<int32_t>(dividend) / divisor;
            const int32_t remainder = static_cast<int32_t>(dividend) % divisor;
            if (quotient < -128 || quotient > 127)
                return divideFault(0xC0000095U);  // STATUS_INTEGER_OVERFLOW
            const uint16_t result =
                (static_cast<uint16_t>(static_cast<uint8_t>(remainder)) << 8U) |
                static_cast<uint8_t>(quotient);
            cpu_.gpr[0] = (cpu_.gpr[0] & ~0xFFFFULL) | result;
        } else {
            const uint32_t quotient = dividendBits / static_cast<uint8_t>(rm);
            const uint32_t remainder = dividendBits % static_cast<uint8_t>(rm);
            if (quotient > 0xFFU) return divideFault(0xC0000095U);
            const uint16_t result = static_cast<uint16_t>(
                (remainder << 8U) | quotient);
            cpu_.gpr[0] = (cpu_.gpr[0] & ~0xFFFFULL) | result;
        }
        return Flow::Next;
    }

    if (size == 2) {
        const uint32_t dividendBits =
            (static_cast<uint32_t>(cpu_.gpr[2] & 0xFFFFU) << 16U) |
            static_cast<uint32_t>(cpu_.gpr[0] & 0xFFFFU);
        if (signedDiv) {
            int32_t dividend = 0;
            int16_t divisor = 0;
            const uint16_t divisorBits = static_cast<uint16_t>(rm);
            std::memcpy(&dividend, &dividendBits, sizeof(dividend));
            std::memcpy(&divisor, &divisorBits, sizeof(divisor));
            const int64_t quotient = static_cast<int64_t>(dividend) / divisor;
            const int64_t remainder = static_cast<int64_t>(dividend) % divisor;
            if (quotient < -32768 || quotient > 32767)
                return divideFault(0xC0000095U);
            cpu_.gpr[0] = (cpu_.gpr[0] & ~0xFFFFULL) |
                          static_cast<uint16_t>(quotient);
            cpu_.gpr[2] = (cpu_.gpr[2] & ~0xFFFFULL) |
                          static_cast<uint16_t>(remainder);
        } else {
            const uint64_t quotient = dividendBits / static_cast<uint16_t>(rm);
            const uint64_t remainder = dividendBits % static_cast<uint16_t>(rm);
            if (quotient > 0xFFFFU) return divideFault(0xC0000095U);
            cpu_.gpr[0] = (cpu_.gpr[0] & ~0xFFFFULL) |
                          static_cast<uint16_t>(quotient);
            cpu_.gpr[2] = (cpu_.gpr[2] & ~0xFFFFULL) |
                          static_cast<uint16_t>(remainder);
        }
        return Flow::Next;
    }

    if (size == 4) {
        const uint64_t dividendBits =
            ((cpu_.gpr[2] & 0xFFFFFFFFULL) << 32U) |
            (cpu_.gpr[0] & 0xFFFFFFFFULL);
        if (signedDiv) {
            int64_t dividend = 0;
            int32_t divisor = 0;
            const uint32_t divisorBits = static_cast<uint32_t>(rm);
            std::memcpy(&dividend, &dividendBits, sizeof(dividend));
            std::memcpy(&divisor, &divisorBits, sizeof(divisor));
            const __int128 quotient = static_cast<__int128>(dividend) / divisor;
            const __int128 remainder = static_cast<__int128>(dividend) % divisor;
            if (quotient < -2147483648LL || quotient > 2147483647LL)
                return divideFault(0xC0000095U);
            cpu_.gpr[0] = static_cast<uint32_t>(quotient);
            cpu_.gpr[2] = static_cast<uint32_t>(remainder);
        } else {
            const unsigned __int128 quotient =
                static_cast<unsigned __int128>(dividendBits) /
                static_cast<uint32_t>(rm);
            const uint32_t remainder = static_cast<uint32_t>(
                dividendBits % static_cast<uint32_t>(rm));
            if (quotient > 0xFFFFFFFFULL) return divideFault(0xC0000095U);
            cpu_.gpr[0] = static_cast<uint32_t>(quotient);
            cpu_.gpr[2] = remainder;
        }
        return Flow::Next;
    }

    if (size == 8) {
        const unsigned __int128 dividendBits =
            (static_cast<unsigned __int128>(cpu_.gpr[2]) << 64U) | cpu_.gpr[0];
        if (signedDiv) {
            __int128 dividend = 0;
            int64_t divisor = 0;
            const uint64_t divisorBits = rm;
            std::memcpy(&dividend, &dividendBits, sizeof(dividend));
            std::memcpy(&divisor, &divisorBits, sizeof(divisor));
            const __int128 minDividend = (-((static_cast<__int128>(1) << 126U))) * 2;
            if (dividend == minDividend && divisor == -1)
                return divideFault(0xC0000095U);
            const __int128 quotient = dividend / divisor;
            const __int128 remainder = dividend % divisor;
            const __int128 minQuotient = -(static_cast<__int128>(1) << 63U);
            const __int128 maxQuotient = (static_cast<__int128>(1) << 63U) - 1;
            if (quotient < minQuotient || quotient > maxQuotient)
                return divideFault(0xC0000095U);
            cpu_.gpr[0] = static_cast<uint64_t>(quotient);
            cpu_.gpr[2] = static_cast<uint64_t>(remainder);
        } else {
            const unsigned __int128 quotient = dividendBits / rm;
            const uint64_t remainder = static_cast<uint64_t>(dividendBits % rm);
            if (quotient > 0xFFFFFFFFFFFFFFFFULL)
                return divideFault(0xC0000095U);
            cpu_.gpr[0] = static_cast<uint64_t>(quotient);
            cpu_.gpr[2] = remainder;
        }
        return Flow::Next;
    }

    return unsupported(), Flow::Fail;
}
Executor::Flow Executor::execCbw() {
    const ZydisMnemonic m = cur_.info.mnemonic;
    if (m == ZYDIS_MNEMONIC_CBW) {
        cpu_.gpr[0] = (cpu_.gpr[0] & ~0xffffULL) | signExtend(cpu_.gpr[0] & 0xffULL, 1);
    } else if (m == ZYDIS_MNEMONIC_CWDE) {
        cpu_.gpr[0] = signExtend(cpu_.gpr[0] & 0xffffULL, 2);
    } else if (m == ZYDIS_MNEMONIC_CDQE) {
        cpu_.gpr[0] = signExtend(cpu_.gpr[0] & 0xffffffffULL, 4);
    } else if (m == ZYDIS_MNEMONIC_CWD) {
        const uint64_t r = signExtend(cpu_.gpr[0] & 0xffffULL, 2);
        cpu_.gpr[2] = (cpu_.gpr[2] & ~0xffffULL) | ((r >> 16) & 0xffffULL);
    } else if (m == ZYDIS_MNEMONIC_CDQ) {
        const uint64_t r = signExtend(cpu_.gpr[0] & 0xffffffffULL, 4);
        cpu_.gpr[2] = (r >> 32) & 0xffffffffULL;
        // keep upper bits? set full rdx
        cpu_.gpr[2] = (cpu_.gpr[0] & (1ULL<<31)) ? 0xffffffff00000000ULL | (cpu_.gpr[2] & 0xffffffffULL) : (cpu_.gpr[2] & 0xffffffffULL);
    } else if (m == ZYDIS_MNEMONIC_CQO) {
        cpu_.gpr[2] = (cpu_.gpr[0] & (1ULL<<63)) ? ~0ULL : 0ULL;
    }
    return Flow::Next;
}

Executor::Flow Executor::execBswap() {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    uint64_t v = 0;
    if (!load(dst, v)) return Flow::Fail;
    const size_t size = dst.size;
    uint64_t r = 0;
    if (size == 2) {
        r = ((v & 0xffULL) << 8) | ((v >> 8) & 0xffULL);
    } else if (size == 4) {
        r = __builtin_bswap32(static_cast<uint32_t>(v));
    } else if (size == 8) {
        r = __builtin_bswap64(v);
    } else {
        return unsupported(), Flow::Fail;
    }
    return store(dst, r) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execMovbe() {
    // MOVBE: load/store with byte swap
    if (cur_.operands[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
        // store src to memory swapped
        Loc src, dst;
        if (!locate(cur_.operands[1], src) || !locate(cur_.operands[0], dst)) return Flow::Fail;
        uint64_t v = 0;
        if (!load(src, v)) return Flow::Fail;
        // swap
        uint64_t r = v;
        if (dst.size == 2) r = ((v&0xff)<<8)|((v>>8)&0xff);
        else if (dst.size == 4) r = __builtin_bswap32((uint32_t)v);
        else if (dst.size == 8) r = __builtin_bswap64(v);
        return store(dst, r) ? Flow::Next : Flow::Fail;
    } else {
        Loc dst, src;
        if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
        uint64_t v = 0;
        if (!load(src, v)) return Flow::Fail;
        uint64_t r = v;
        if (src.size == 2) r = ((v&0xff)<<8)|((v>>8)&0xff);
        else if (src.size == 4) r = __builtin_bswap32((uint32_t)v);
        else if (src.size == 8) r = __builtin_bswap64(v);
        return store(dst, r) ? Flow::Next : Flow::Fail;
    }
}

Executor::Flow Executor::execSetcc(ZydisMnemonic m) {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    bool known = true;
    // map setcc mnemonic to jcc condition by string? Use conditionTrue with corresponding Jcc?
    // conditionTrue takes ZYDIS_MNEMONIC_J*; map.
    ZydisMnemonic jcc = ZYDIS_MNEMONIC_JZ;
    switch (m) {
        case ZYDIS_MNEMONIC_SETO: jcc = ZYDIS_MNEMONIC_JO; break;
        case ZYDIS_MNEMONIC_SETNO: jcc = ZYDIS_MNEMONIC_JNO; break;
        case ZYDIS_MNEMONIC_SETB: jcc = ZYDIS_MNEMONIC_JB; break;
        case ZYDIS_MNEMONIC_SETNB: jcc = ZYDIS_MNEMONIC_JNB; break;
        case ZYDIS_MNEMONIC_SETZ: jcc = ZYDIS_MNEMONIC_JZ; break;
        case ZYDIS_MNEMONIC_SETNZ: jcc = ZYDIS_MNEMONIC_JNZ; break;
        case ZYDIS_MNEMONIC_SETBE: jcc = ZYDIS_MNEMONIC_JBE; break;
        case ZYDIS_MNEMONIC_SETNBE: jcc = ZYDIS_MNEMONIC_JNBE; break;
        case ZYDIS_MNEMONIC_SETS: jcc = ZYDIS_MNEMONIC_JS; break;
        case ZYDIS_MNEMONIC_SETNS: jcc = ZYDIS_MNEMONIC_JNS; break;
        case ZYDIS_MNEMONIC_SETP: jcc = ZYDIS_MNEMONIC_JP; break;
        case ZYDIS_MNEMONIC_SETNP: jcc = ZYDIS_MNEMONIC_JNP; break;
        case ZYDIS_MNEMONIC_SETL: jcc = ZYDIS_MNEMONIC_JL; break;
        case ZYDIS_MNEMONIC_SETNL: jcc = ZYDIS_MNEMONIC_JNL; break;
        case ZYDIS_MNEMONIC_SETLE: jcc = ZYDIS_MNEMONIC_JLE; break;
        case ZYDIS_MNEMONIC_SETNLE: jcc = ZYDIS_MNEMONIC_JNLE; break;
        default: break;
    }
    const bool cond = conditionTrue(jcc, known);
    return store(dst, cond ? 1ULL : 0ULL) ? Flow::Next : Flow::Fail;
}

Executor::Flow Executor::execCmovcc(ZydisMnemonic m) {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    ZydisMnemonic jcc = ZYDIS_MNEMONIC_JZ;
    switch (m) {
        case ZYDIS_MNEMONIC_CMOVO: jcc = ZYDIS_MNEMONIC_JO; break;
        case ZYDIS_MNEMONIC_CMOVNO: jcc = ZYDIS_MNEMONIC_JNO; break;
        case ZYDIS_MNEMONIC_CMOVB: jcc = ZYDIS_MNEMONIC_JB; break;
        case ZYDIS_MNEMONIC_CMOVNB: jcc = ZYDIS_MNEMONIC_JNB; break;
        case ZYDIS_MNEMONIC_CMOVZ: jcc = ZYDIS_MNEMONIC_JZ; break;
        case ZYDIS_MNEMONIC_CMOVNZ: jcc = ZYDIS_MNEMONIC_JNZ; break;
        case ZYDIS_MNEMONIC_CMOVBE: jcc = ZYDIS_MNEMONIC_JBE; break;
        case ZYDIS_MNEMONIC_CMOVNBE: jcc = ZYDIS_MNEMONIC_JNBE; break;
        case ZYDIS_MNEMONIC_CMOVS: jcc = ZYDIS_MNEMONIC_JS; break;
        case ZYDIS_MNEMONIC_CMOVNS: jcc = ZYDIS_MNEMONIC_JNS; break;
        case ZYDIS_MNEMONIC_CMOVP: jcc = ZYDIS_MNEMONIC_JP; break;
        case ZYDIS_MNEMONIC_CMOVNP: jcc = ZYDIS_MNEMONIC_JNP; break;
        case ZYDIS_MNEMONIC_CMOVL: jcc = ZYDIS_MNEMONIC_JL; break;
        case ZYDIS_MNEMONIC_CMOVNL: jcc = ZYDIS_MNEMONIC_JNL; break;
        case ZYDIS_MNEMONIC_CMOVLE: jcc = ZYDIS_MNEMONIC_JLE; break;
        case ZYDIS_MNEMONIC_CMOVNLE: jcc = ZYDIS_MNEMONIC_JNLE; break;
        default: break;
    }
    bool known = true;
    if (conditionTrue(jcc, known)) {
        uint64_t v = 0;
        if (!load(src, v)) return Flow::Fail;
        if (!store(dst, v)) return Flow::Fail;
    }
    return Flow::Next;
}

Executor::Flow Executor::execLoop(bool /*condition*/) {
    // condition param unused; determine from mnemonic
    const ZydisMnemonic m = cur_.info.mnemonic;
    const bool checkZero = (m == ZYDIS_MNEMONIC_LOOPE || m == ZYDIS_MNEMONIC_LOOPNE);
    uint64_t rcx = cpu_.gpr[1] & maskFor(8);
    rcx = (rcx - 1) & maskFor(8);
    cpu_.gpr[1] = (cpu_.gpr[1] & ~maskFor(8)) | (rcx & maskFor(8));
    bool take = (rcx != 0);
    if (checkZero) {
        const bool zf = (flags() & kFlagZero) != 0;
        if (m == ZYDIS_MNEMONIC_LOOPE) take = take && zf;
        else take = take && !zf;
    }
    if (take) {
        uint64_t target = 0;
        if (!branchTarget(cur_.operands[0], target)) return Flow::Fail;
        cpu_.rip = target;
        return Flow::Jumped;
    }
    return Flow::Next;
}

Executor::Flow Executor::execJrcxz() {
    if ((cpu_.gpr[1] & maskFor(8)) == 0) {
        uint64_t target = 0;
        if (!branchTarget(cur_.operands[0], target)) return Flow::Fail;
        cpu_.rip = target;
        return Flow::Jumped;
    }
    return Flow::Next;
}

Executor::Flow Executor::execBt(ZydisMnemonic m) {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    uint64_t bitBase = 0;
    if (!load(dst, bitBase)) return Flow::Fail;
    uint64_t bitIndex = 0;
    if (cur_.info.operand_count_visible >= 2) {
        if (!locate(cur_.operands[1], src) || !load(src, bitIndex)) return Flow::Fail;
    }
    const size_t size = dst.size;
    const uint64_t mask = maskFor(size);
    int64_t idx = static_cast<int64_t>(bitIndex);
    // bit address calculation for memory operands
    uint64_t memAddr = dst.addr;
    if (dst.kind == Loc::Kind::Mem) {
        const int64_t bitOffset = idx >> 3; // divide by 8
        idx &= 7;
        memAddr = dst.addr + bitOffset;
        if (!inRange(memAddr, 1)) { memFault(memAddr); return Flow::Fail; }
        uint8_t byte = 0;
        if (!readMem(memAddr, &byte, 1)) { memFault(memAddr); return Flow::Fail; }
        bitBase = byte;
    } else {
        idx &= (size * 8 - 1);
    }
    const bool cf = ((bitBase >> (idx & (size*8-1))) & 1ULL) != 0;
    materialize();
    if (cf) cpu_.rflags |= kFlagCarry; else cpu_.rflags &= ~kFlagCarry;
    if (m == ZYDIS_MNEMONIC_BTS || m == ZYDIS_MNEMONIC_BTR || m == ZYDIS_MNEMONIC_BTC) {
        uint64_t bit = 1ULL << (idx & (size*8-1));
        uint64_t newVal = bitBase;
        if (m == ZYDIS_MNEMONIC_BTS) newVal |= bit;
        else if (m == ZYDIS_MNEMONIC_BTR) newVal &= ~bit;
        else newVal ^= bit;
        if (dst.kind == Loc::Kind::Mem) {
            uint8_t b = static_cast<uint8_t>(newVal & 0xffULL);
            if (!writeMem(memAddr, &b, 1)) { memFault(memAddr); return Flow::Fail; }
        } else {
            if (!store(dst, newVal & mask)) return Flow::Fail;
        }
    }
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execPopcnt() {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    uint64_t v = 0;
    if (!load(src, v)) return Flow::Fail;
    v &= maskFor(src.size);
    const uint64_t c = static_cast<uint64_t>(__builtin_popcountll(v));
    if (!store(dst, c)) return Flow::Fail;
    materialize();
    uint64_t f = cpu_.rflags & ~kArithmeticFlags;
    if (c == 0) f |= kFlagZero; else f &= ~kFlagZero;
    f &= ~kFlagCarry; f &= ~kFlagOverflow;
    cpu_.rflags = f;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execLzcnt() {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    uint64_t v = 0;
    if (!load(src, v)) return Flow::Fail;
    v &= maskFor(src.size);
    uint64_t c = 0;
    if (v == 0) c = src.size * 8;
    else c = (src.size == 8) ? __builtin_clzll(v) : __builtin_clz((uint32_t)v) - (32 - (int)(src.size*8));
    // simpler for 4 bytes:
    if (src.size == 4) c = __builtin_clz((uint32_t)v);
    if (src.size == 2) c = __builtin_clz((uint32_t)v) - 16;
    if (src.size == 1) c = __builtin_clz((uint32_t)v) - 24;
    if (!store(dst, c)) return Flow::Fail;
    materialize();
    uint64_t f = cpu_.rflags & ~kArithmeticFlags;
    if (v == 0) f |= kFlagZero; else f &= ~kFlagZero;
    f &= ~kFlagCarry; f &= ~kFlagOverflow;
    cpu_.rflags = f;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execTzcnt() {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    uint64_t v = 0;
    if (!load(src, v)) return Flow::Fail;
    v &= maskFor(src.size);
    uint64_t c = 0;
    if (v == 0) c = src.size * 8;
    else c = __builtin_ctzll(v);
    if (!store(dst, c)) return Flow::Fail;
    materialize();
    uint64_t f = cpu_.rflags & ~kArithmeticFlags;
    if (v == 0) f |= kFlagZero; else f &= ~kFlagZero;
    f &= ~kFlagCarry; f &= ~kFlagOverflow;
    cpu_.rflags = f;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execRolRor(bool rotateLeft, bool throughCarry) {
    Loc dst;
    if (!locate(cur_.operands[0], dst)) return Flow::Fail;
    const size_t size = dst.size;
    const unsigned bits = static_cast<unsigned>(size * 8U);
    const uint64_t mask = maskFor(size);
    uint64_t count = 1;
    if (cur_.info.operand_count_visible >= 2) {
        Loc cloc;
        if (!locate(cur_.operands[1], cloc) || !load(cloc, count)) return Flow::Fail;
    }
    count &= (size == 8 ? 63U : 31U);
    uint64_t a = 0;
    if (!load(dst, a)) return Flow::Fail;
    a &= mask;
    if (count == 0) {
        // flags unchanged for zero count (except OF maybe)
        return Flow::Next;
    }
    uint64_t result = 0;
    materialize();
    const bool cfOld = (cpu_.rflags & kFlagCarry) != 0;
    if (throughCarry) {
        const unsigned total = bits + 1;
        uint64_t c = count % total;
        // Rotate through carry one bit at a time to preserve the outgoing CF.
        result = a;
        bool carry = cfOld;
        for (unsigned i = 0; i < c; ++i) {
            if (rotateLeft) {
                bool newCarry = (result & (1ULL << (bits-1))) != 0;
                result = ((result << 1) | (carry ? 1ULL : 0ULL)) & mask;
                carry = newCarry;
            } else {
                bool newCarry = (result & 1ULL) != 0;
                result = (result >> 1) | ((carry ? 1ULL : 0ULL) << (bits-1));
                carry = newCarry;
            }
        }
        materialize();
        if (carry) cpu_.rflags |= kFlagCarry; else cpu_.rflags &= ~kFlagCarry;
        // OF for single rotate
        if (count == 1) {
            bool of = ((result >> (bits-1)) & 1ULL) != ((result >> (bits-2)) & 1ULL);
            if (of) cpu_.rflags |= kFlagOverflow; else cpu_.rflags &= ~kFlagOverflow;
        }
    } else {
        count %= bits;
        if (count == 0) return Flow::Next;
        if (rotateLeft) {
            result = ((a << count) | (a >> (bits - count))) & mask;
        } else {
            result = ((a >> count) | (a << (bits - count))) & mask;
        }
        materialize();
        // CF should be last bit rotated out; for ROL CF=LSB after rotate? set last rotated bit
        if (rotateLeft) {
            if ((a >> (bits - count)) & 1ULL) cpu_.rflags |= kFlagCarry; else cpu_.rflags &= ~kFlagCarry;
        } else {
            if ((a >> (count - 1)) & 1ULL) cpu_.rflags |= kFlagCarry; else cpu_.rflags &= ~kFlagCarry;
        }
        if (count == 1) {
            bool of = ((result >> (bits-1)) & 1ULL) != ((result >> (bits-2)) & 1ULL);
            // for rotate, OF = MSB xor CF (after)
            of = ((result >> (bits-1)) & 1ULL) != ((cpu_.rflags & kFlagCarry) ? 1 : 0);
            if (of) cpu_.rflags |= kFlagOverflow; else cpu_.rflags &= ~kFlagOverflow;
        }
    }
    if (!store(dst, result)) return Flow::Fail;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execShldShrd(bool shiftLeft) {
    Loc dst, src;
    if (!locate(cur_.operands[0], dst) || !locate(cur_.operands[1], src)) return Flow::Fail;
    const size_t size = dst.size;
    const unsigned bits = static_cast<unsigned>(size * 8U);
    const uint64_t mask = maskFor(size);
    uint64_t count = 0;
    if (cur_.info.operand_count_visible >= 3) {
        // third operand may be immediate or register
        if (cur_.operands[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) count = cur_.operands[2].imm.value.u;
        else {
            Loc cloc;
            if (!locate(cur_.operands[2], cloc) || !load(cloc, count)) return Flow::Fail;
        }
    }
    count &= (size == 8 ? 63U : 31U);
    if (count == 0) return Flow::Next;
    uint64_t d = 0, s = 0;
    if (!load(dst, d) || !load(src, s)) return Flow::Fail;
    d &= mask; s &= mask;
    uint64_t result = 0;
    bool cf = false;
    if (shiftLeft) {
        result = (d << count) | (s >> (bits - count));
        result &= mask;
        cf = (d >> (bits - count)) & 1ULL;
    } else {
        result = (d >> count) | (s << (bits - count));
        result &= mask;
        cf = (d >> (count - 1)) & 1ULL;
    }
    if (!store(dst, result)) return Flow::Fail;
    materialize();
    if (cf) cpu_.rflags |= kFlagCarry; else cpu_.rflags &= ~kFlagCarry;
    // OF if count==1
    if (count == 1) {
        bool of = ((result >> (bits-1)) & 1ULL) != ((result >> (bits-2)) & 1ULL);
        if (of) cpu_.rflags |= kFlagOverflow; else cpu_.rflags &= ~kFlagOverflow;
    }
    // SF,ZF,PF
    uint64_t f = cpu_.rflags;
    if (result == 0) f |= kFlagZero; else f &= ~kFlagZero;
    if (result & signBitFor(size)) f |= kFlagSign; else f &= ~kFlagSign;
    if (parityEven(result)) f |= kFlagParity; else f &= ~kFlagParity;
    cpu_.rflags = f;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execUd2() {
    unsupported();
    return Flow::Fail;
}

Executor::Flow Executor::execRdtscp() {
    const uint64_t tsc = nextTsc();
    cpu_.gpr[0] = static_cast<uint32_t>(tsc);
    cpu_.gpr[2] = static_cast<uint32_t>(tsc >> 32U);
    cpu_.gpr[1] = 0; // TSC_AUX = 0
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return Flow::Next;
}

Executor::Flow Executor::execLahfSahf(bool lahf) {
    if (lahf) {
        materialize();
        // LAHF: AH = SF:ZF:0:AF:0:PF:1:CF (bit0 CF, bit2 PF, bit4 AF, bit6 ZF, bit7 SF)
        uint64_t f = cpu_.rflags;
        uint8_t v = 0;
        if (f & kFlagCarry) v |= 0x01;
        if (f & kFlagParity) v |= 0x04;
        if (f & kFlagAuxiliary) v |= 0x10;
        if (f & kFlagZero) v |= 0x40;
        if (f & kFlagSign) v |= 0x80;
        cpu_.gpr[0] = (cpu_.gpr[0] & ~0xff00ULL) | (static_cast<uint64_t>(v) << 8);
    } else {
        const uint8_t ah = static_cast<uint8_t>((cpu_.gpr[0] >> 8) & 0xffU);
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagParity | kFlagAuxiliary | kFlagZero | kFlagSign);
        if (ah & 0x01) f |= kFlagCarry;
        if (ah & 0x04) f |= kFlagParity;
        if (ah & 0x10) f |= kFlagAuxiliary;
        if (ah & 0x40) f |= kFlagZero;
        if (ah & 0x80) f |= kFlagSign;
        cpu_.rflags = f;
    }
    return Flow::Next;
}

Executor::Flow Executor::execFlagOps(ZydisMnemonic m) {
    materialize();
    if (m == ZYDIS_MNEMONIC_CLC) cpu_.rflags &= ~kFlagCarry;
    else if (m == ZYDIS_MNEMONIC_STC) cpu_.rflags |= kFlagCarry;
    else if (m == ZYDIS_MNEMONIC_CMC) cpu_.rflags ^= kFlagCarry;
    else if (m == ZYDIS_MNEMONIC_CLD) cpu_.rflags &= ~kFlagDirection;
    else if (m == ZYDIS_MNEMONIC_STD) cpu_.rflags |= kFlagDirection;
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

Executor::Flow Executor::execEnter() {
    uint64_t imm = 0;
    if (cur_.info.operand_count_visible >= 1) imm = cur_.operands[0].imm.value.u;
    const uint64_t rbp = cpu_.gpr[5];
    const uint64_t rsp = cpu_.gpr[4] - 8;
    if (!writeMem(rsp, &rbp, 8)) { memFault(rsp); return Flow::Fail; }
    cpu_.gpr[5] = rsp;
    cpu_.gpr[4] = rsp - (imm & 0xffffULL);
    return Flow::Next;
}

Executor::Flow Executor::execLeave() {
    cpu_.gpr[4] = cpu_.gpr[5];
    uint64_t val = 0;
    if (!readMem(cpu_.gpr[4], &val, 8)) { memFault(cpu_.gpr[4]); return Flow::Fail; }
    cpu_.gpr[5] = val;
    cpu_.gpr[4] += 8;
    return Flow::Next;
}

Executor::Flow Executor::execPrefetch() {
    return Flow::Next;
}

Executor::Flow Executor::execute() {
    const ZydisDecodedInstruction& in = cur_.info;
    const bool defaultMap = in.opcode_map == ZYDIS_OPCODE_MAP_DEFAULT;
    switch (in.mnemonic) {
        case ZYDIS_MNEMONIC_NOP:
        case ZYDIS_MNEMONIC_PAUSE:
            return Flow::Next;
        case ZYDIS_MNEMONIC_HLT:
            cpu_.rip = next_;
            return Flow::Halt;
        case ZYDIS_MNEMONIC_INT:
            // int 29h is the Windows fast-fail: ECX holds the FAST_FAIL_* code.
            // It raises a non-continuable STATUS_STACK_BUFFER_OVERRUN.
            if (in.operand_count > 0 &&
                cur_.operands[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                cur_.operands[0].imm.value.u == 0x29) {
                const uint32_t failFastCode =
                        static_cast<uint32_t>(cpu_.gpr[1]);
                recordGuestFastFailCode(failFastCode);
                if (raiseGuestException(cpu_, mem_, 0xC0000409U, 1, start_,
                                        failFastCode, 0, 1))
                    return Flow::Jumped;
                stop_ = X64StopReason::InvalidCpuState;
                faultAddress_ = start_;
                return Flow::Fail;
            }
            stop_ = X64StopReason::UnsupportedInstruction;
            faultAddress_ = start_;
            return Flow::Fail;
        case ZYDIS_MNEMONIC_INT3:
            if (raiseGuestException(cpu_, mem_, 0x80000003U, 0, start_,
                                    0, 0, 0))
                return Flow::Jumped;
            stop_ = X64StopReason::InvalidCpuState;
            faultAddress_ = start_;
            return Flow::Fail;

        case ZYDIS_MNEMONIC_MOV: return execMov();
        case ZYDIS_MNEMONIC_LEA: return execLea();
        case ZYDIS_MNEMONIC_PUSH: return execPush();
        case ZYDIS_MNEMONIC_POP: return execPop();
        case ZYDIS_MNEMONIC_XCHG: return execXchg();
        case ZYDIS_MNEMONIC_XADD: return execXadd();
        case ZYDIS_MNEMONIC_CMPXCHG: return execCmpxchg();
        case ZYDIS_MNEMONIC_MOVZX: return execMovExtend(false);
        case ZYDIS_MNEMONIC_MOVSX:
        case ZYDIS_MNEMONIC_MOVSXD: return execMovExtend(true);

        case ZYDIS_MNEMONIC_ADD:
        case ZYDIS_MNEMONIC_SUB:
        case ZYDIS_MNEMONIC_CMP:
        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_OR:
        case ZYDIS_MNEMONIC_XOR:
        case ZYDIS_MNEMONIC_TEST:
            return execAlu(in.mnemonic);
        case ZYDIS_MNEMONIC_INC: return execIncDec(true);
        case ZYDIS_MNEMONIC_DEC: return execIncDec(false);
        case ZYDIS_MNEMONIC_SHL:
        case ZYDIS_MNEMONIC_SHR:
        case ZYDIS_MNEMONIC_SAR:
            return execShift(in.mnemonic);
        case ZYDIS_MNEMONIC_BSF: return execBitScan(true);
        case ZYDIS_MNEMONIC_BSR: return execBitScan(false);

        case ZYDIS_MNEMONIC_CALL: return execCall();
        case ZYDIS_MNEMONIC_JMP: return execJmp();
        case ZYDIS_MNEMONIC_RET: return execRet();
        case ZYDIS_MNEMONIC_JO:
        case ZYDIS_MNEMONIC_JNO:
        case ZYDIS_MNEMONIC_JB:
        case ZYDIS_MNEMONIC_JNB:
        case ZYDIS_MNEMONIC_JZ:
        case ZYDIS_MNEMONIC_JNZ:
        case ZYDIS_MNEMONIC_JBE:
        case ZYDIS_MNEMONIC_JNBE:
        case ZYDIS_MNEMONIC_JS:
        case ZYDIS_MNEMONIC_JNS:
        case ZYDIS_MNEMONIC_JP:
        case ZYDIS_MNEMONIC_JNP:
        case ZYDIS_MNEMONIC_JL:
        case ZYDIS_MNEMONIC_JNL:
        case ZYDIS_MNEMONIC_JLE:
        case ZYDIS_MNEMONIC_JNLE:
            return execJcc(in.mnemonic);

        case ZYDIS_MNEMONIC_MOVSB: return execString(StringKind::Movs, 1);
        case ZYDIS_MNEMONIC_MOVSW: return execString(StringKind::Movs, 2);
        case ZYDIS_MNEMONIC_MOVSQ: return execString(StringKind::Movs, 8);
        case ZYDIS_MNEMONIC_MOVSD:
            if (defaultMap) return execString(StringKind::Movs, 4);
            break;
        case ZYDIS_MNEMONIC_CMPSB: return execString(StringKind::Cmps, 1);
        case ZYDIS_MNEMONIC_CMPSW: return execString(StringKind::Cmps, 2);
        case ZYDIS_MNEMONIC_CMPSQ: return execString(StringKind::Cmps, 8);
        case ZYDIS_MNEMONIC_CMPSD:
            if (defaultMap) return execString(StringKind::Cmps, 4);
            break;
        case ZYDIS_MNEMONIC_SCASB: return execString(StringKind::Scas, 1);
        case ZYDIS_MNEMONIC_SCASW: return execString(StringKind::Scas, 2);
        case ZYDIS_MNEMONIC_SCASD: return execString(StringKind::Scas, 4);
        case ZYDIS_MNEMONIC_SCASQ: return execString(StringKind::Scas, 8);
        case ZYDIS_MNEMONIC_LODSB: return execString(StringKind::Lods, 1);
        case ZYDIS_MNEMONIC_LODSW: return execString(StringKind::Lods, 2);
        case ZYDIS_MNEMONIC_LODSD: return execString(StringKind::Lods, 4);
        case ZYDIS_MNEMONIC_LODSQ: return execString(StringKind::Lods, 8);
        case ZYDIS_MNEMONIC_STOSB: return execString(StringKind::Stos, 1);
        case ZYDIS_MNEMONIC_STOSW: return execString(StringKind::Stos, 2);
        case ZYDIS_MNEMONIC_STOSD: return execString(StringKind::Stos, 4);
        case ZYDIS_MNEMONIC_STOSQ: return execString(StringKind::Stos, 8);

        case ZYDIS_MNEMONIC_CPUID: return execCpuid();
        case ZYDIS_MNEMONIC_RDTSC: {
            const uint64_t tsc = nextTsc();
            cpu_.gpr[0] = static_cast<uint32_t>(tsc);
            cpu_.gpr[2] = static_cast<uint32_t>(tsc >> 32U);
            return Flow::Next;
        }
        case ZYDIS_MNEMONIC_XGETBV: {
            if (static_cast<uint32_t>(cpu_.gpr[1]) != 0) {
                if (raiseGuestException(cpu_, mem_, 0xC0000096ULL, 0, start_, 0, 0, 0))
                    return Flow::Jumped;
                stop_ = X64StopReason::InvalidCpuState;
                faultAddress_ = start_;
                return Flow::Fail;
            }
            cpu_.gpr[0] = static_cast<uint32_t>(cpu_.xcr0);
            cpu_.gpr[2] = static_cast<uint32_t>(cpu_.xcr0 >> 32U);
            return Flow::Next;
        }
        case ZYDIS_MNEMONIC_XSETBV: {
            const uint32_t index = static_cast<uint32_t>(cpu_.gpr[1]);
            const uint64_t value = (static_cast<uint64_t>(static_cast<uint32_t>(cpu_.gpr[2])) << 32U) |
                                   static_cast<uint32_t>(cpu_.gpr[0]);
            const bool invalid = index != 0 || (value & ~kX64Xcr0SupportedMask) != 0 ||
                                 (value & 0x1ULL) == 0 ||
                                 ((value & 0x4ULL) != 0 && (value & 0x2ULL) == 0);
            if (invalid) {
                if (raiseGuestException(cpu_, mem_, 0xC0000096ULL, 0, start_, 0, 0, 0))
                    return Flow::Jumped;
                stop_ = X64StopReason::InvalidCpuState;
                faultAddress_ = start_;
                return Flow::Fail;
            }
            cpu_.xcr0 = value;
            return Flow::Next;
        }
        case ZYDIS_MNEMONIC_XSAVE:
        case ZYDIS_MNEMONIC_XSAVEOPT:
        case ZYDIS_MNEMONIC_XRSTOR: {
            Loc area;
            if (in.operand_count_visible < 1 ||
                !locate(cur_.operands[0], area) || area.kind != Loc::Kind::Mem)
                return Flow::Fail;
            if ((area.addr & 63U) != 0) {
                if (raiseGuestException(cpu_, mem_, 0xC0000096ULL, 0, start_, 0, 0, 0))
                    return Flow::Jumped;
                stop_ = X64StopReason::InvalidCpuState;
                faultAddress_ = start_;
                return Flow::Fail;
            }
            constexpr uint64_t kXstateX87 = 1U;
            constexpr uint64_t kXstateSse = 2U;
            constexpr uint64_t kXstateAvx = 4U;
            constexpr size_t kXstateHeaderOffset = kX64XsaveHeaderOffset;
            constexpr size_t kXstateAvxOffset = kX64XsaveAvxOffset;
            const uint64_t requested =
                ((static_cast<uint64_t>(static_cast<uint32_t>(cpu_.gpr[2])) << 32U) |
                 static_cast<uint32_t>(cpu_.gpr[0])) & cpu_.xcr0 & kX64Xcr0SupportedMask;
            uint8_t header[64];
            if (!readMem(area.addr + kXstateHeaderOffset, header, sizeof(header))) {
                memFault(area.addr + kXstateHeaderOffset);
                return Flow::Fail;
            }
            uint64_t stateBv = 0;
            uint64_t compactBv = 0;
            std::memcpy(&stateBv, header, sizeof(stateBv));
            std::memcpy(&compactBv, header + 8, sizeof(compactBv));
            if (in.mnemonic == ZYDIS_MNEMONIC_XSAVE ||
                in.mnemonic == ZYDIS_MNEMONIC_XSAVEOPT) {
                const bool optimizedSave = in.mnemonic == ZYDIS_MNEMONIC_XSAVEOPT;
                auto bytesAreZero = [](const uint8_t* bytes, size_t length) {
                    for (size_t i = 0; i < length; ++i)
                        if (bytes[i] != 0) return false;
                    return true;
                };
                const bool x87Init = cpu_.fcw == 0x037FU && cpu_.fsw == 0 &&
                    cpu_.ftw == 0xFFFFU && cpu_.fop == 0 &&
                    cpu_.fip == 0 && cpu_.fdp == 0 &&
                    bytesAreZero(&cpu_.st[0][0], sizeof(cpu_.st));
                const bool sseInit = cpu_.mxcsr == 0x1F80U &&
                    bytesAreZero(&cpu_.xmm[0][0], sizeof(cpu_.xmm));
                const bool avxInit =
                    bytesAreZero(&cpu_.ymmHi[0][0], sizeof(cpu_.ymmHi));
                uint64_t savedStateBv = 0;
                if ((requested & kXstateX87) != 0) {
                    if (!optimizedSave || !x87Init) {
                    uint8_t legacy[160]{};
                    std::memcpy(legacy, &cpu_.fcw, sizeof(cpu_.fcw));
                    std::memcpy(legacy + 2, &cpu_.fsw, sizeof(cpu_.fsw));
                    uint8_t abridgedTag = 0;
                    for (unsigned physical = 0; physical < 8; ++physical) {
                        const uint16_t tag = static_cast<uint16_t>(
                            (cpu_.ftw >> (physical * 2U)) & 3U);
                        if (tag != 3U) abridgedTag |= static_cast<uint8_t>(1U << physical);
                    }
                    legacy[4] = abridgedTag;
                    std::memcpy(legacy + 6, &cpu_.fop, sizeof(cpu_.fop));
                    std::memcpy(legacy + 8, &cpu_.fip, sizeof(cpu_.fip));
                    std::memcpy(legacy + 16, &cpu_.fdp, sizeof(cpu_.fdp));
                    const unsigned top = (cpu_.fsw >> 11U) & 7U;
                    for (unsigned logical = 0; logical < 8; ++logical) {
                        const unsigned physical = (top + logical) & 7U;
                        std::memcpy(legacy + 32U + logical * 16U,
                                    cpu_.st[physical], 10);
                    }
                    if (!writeMem(area.addr, legacy, 24) ||
                        !writeMem(area.addr + 32, legacy + 32, 128)) {
                        memFault(area.addr);
                        return Flow::Fail;
                    }
                    }
                    if (!x87Init) savedStateBv |= kXstateX87;
                }
                if ((requested & kXstateSse) != 0) {
                    if (!optimizedSave || !sseInit) {
                    const uint32_t mxcsrMask = 0x0000FFBFU;
                    if (!writeMem(area.addr + 24, &cpu_.mxcsr, sizeof(cpu_.mxcsr)) ||
                        !writeMem(area.addr + 28, &mxcsrMask, sizeof(mxcsrMask)) ||
                        !writeMem(area.addr + 160, cpu_.xmm, sizeof(cpu_.xmm))) {
                        memFault(area.addr + 24);
                        return Flow::Fail;
                    }
                    }
                    if (!sseInit) savedStateBv |= kXstateSse;
                }
                if ((requested & kXstateAvx) != 0) {
                    if (!optimizedSave || !avxInit) {
                        if (!writeMem(area.addr + kXstateAvxOffset,
                                      cpu_.ymmHi, sizeof(cpu_.ymmHi))) {
                            memFault(area.addr + kXstateAvxOffset);
                            return Flow::Fail;
                        }
                    }
                    if (!avxInit) savedStateBv |= kXstateAvx;
                }
                stateBv = (stateBv & ~requested) | savedStateBv;
                std::memset(header, 0, sizeof(header));
                std::memcpy(header, &stateBv, sizeof(stateBv));
                if (!writeMem(area.addr + kXstateHeaderOffset, header, sizeof(header))) {
                    memFault(area.addr + kXstateHeaderOffset);
                    return Flow::Fail;
                }
                return Flow::Next;
            }
            if (compactBv != 0 || (stateBv & ~cpu_.xcr0) != 0) {
                if (raiseGuestException(cpu_, mem_, 0xC0000096ULL, 0, start_, 0, 0, 0))
                    return Flow::Jumped;
                stop_ = X64StopReason::InvalidCpuState;
                faultAddress_ = start_;
                return Flow::Fail;
            }
            if ((requested & kXstateX87) != 0) {
                if ((stateBv & kXstateX87) != 0) {
                    uint8_t legacy[160];
                    if (!readMem(area.addr, legacy, sizeof(legacy))) {
                        memFault(area.addr);
                        return Flow::Fail;
                    }
                    std::memcpy(&cpu_.fcw, legacy, sizeof(cpu_.fcw));
                    std::memcpy(&cpu_.fsw, legacy + 2, sizeof(cpu_.fsw));
                    std::memcpy(&cpu_.fop, legacy + 6, sizeof(cpu_.fop));
                    std::memcpy(&cpu_.fip, legacy + 8, sizeof(cpu_.fip));
                    std::memcpy(&cpu_.fdp, legacy + 16, sizeof(cpu_.fdp));
                    const unsigned top = (cpu_.fsw >> 11U) & 7U;
                    const uint8_t abridgedTag = legacy[4];
                    cpu_.ftw = 0xFFFFU;
                    for (unsigned logical = 0; logical < 8; ++logical) {
                        const unsigned physical = (top + logical) & 7U;
                        std::memcpy(cpu_.st[physical], legacy + 32U + logical * 16U, 10);
                        if ((abridgedTag & (1U << physical)) != 0) {
                            const uint16_t signExp = static_cast<uint16_t>(
                                cpu_.st[physical][8] |
                                (static_cast<uint16_t>(cpu_.st[physical][9]) << 8U));
                            uint64_t significand = 0;
                            for (int byte = 7; byte >= 0; --byte)
                                significand = (significand << 8U) | cpu_.st[physical][byte];
                            const uint16_t exponent = static_cast<uint16_t>(signExp & 0x7FFFU);
                            const uint16_t tag = (exponent == 0 && significand == 0) ? 1U :
                                ((exponent == 0 || exponent == 0x7FFFU ||
                                  (significand & 0x8000000000000000ULL) == 0) ? 2U : 0U);
                            const unsigned shift = physical * 2U;
                            cpu_.ftw = static_cast<uint16_t>((cpu_.ftw & ~(3U << shift)) |
                                                             (tag << shift));
                        }
                    }
                } else {
                    cpu_.fcw = 0x037F;
                    cpu_.fsw = 0;
                    cpu_.ftw = 0xFFFF;
                    cpu_.fop = 0;
                    cpu_.fip = 0;
                    cpu_.fdp = 0;
                    std::memset(cpu_.st, 0, sizeof(cpu_.st));
                }
            }
            if ((requested & kXstateSse) != 0) {
                if ((stateBv & kXstateSse) != 0) {
                    if (!readMem(area.addr + 24, &cpu_.mxcsr, sizeof(cpu_.mxcsr)) ||
                        !readMem(area.addr + 160, cpu_.xmm, sizeof(cpu_.xmm))) {
                        memFault(area.addr + 24);
                        return Flow::Fail;
                    }
                } else {
                    cpu_.mxcsr = 0x1F80;
                    std::memset(cpu_.xmm, 0, sizeof(cpu_.xmm));
                }
            }
            if ((requested & kXstateAvx) != 0) {
                if ((stateBv & kXstateAvx) != 0) {
                    if (!readMem(area.addr + kXstateAvxOffset,
                                 cpu_.ymmHi, sizeof(cpu_.ymmHi))) {
                        memFault(area.addr + kXstateAvxOffset);
                        return Flow::Fail;
                    }
                } else {
                    std::memset(cpu_.ymmHi, 0, sizeof(cpu_.ymmHi));
                }
            }
            return Flow::Next;
        }
        case ZYDIS_MNEMONIC_MFENCE:
            std::atomic_thread_fence(std::memory_order_seq_cst);
            return Flow::Next;
        case ZYDIS_MNEMONIC_LFENCE:
            std::atomic_thread_fence(std::memory_order_acquire);
            return Flow::Next;
        case ZYDIS_MNEMONIC_SFENCE:
            std::atomic_thread_fence(std::memory_order_release);
            return Flow::Next;

        case ZYDIS_MNEMONIC_ADC: return execAdcSbb(false);
        case ZYDIS_MNEMONIC_SBB: return execAdcSbb(true);
        case ZYDIS_MNEMONIC_NEG: return execNeg();
        case ZYDIS_MNEMONIC_NOT: return execNot();
        case ZYDIS_MNEMONIC_MUL: return execMul(false, 1);
        case ZYDIS_MNEMONIC_IMUL: {
            if (cur_.info.operand_count_visible >= 3) return execMul(true, 3);
            if (cur_.info.operand_count_visible == 2) return execMul(true, 2);
            return execMul(true, 1);
        }
        case ZYDIS_MNEMONIC_DIV: return execDiv(false);
        case ZYDIS_MNEMONIC_IDIV: return execDiv(true);
        case ZYDIS_MNEMONIC_CBW:
        case ZYDIS_MNEMONIC_CWD:
        case ZYDIS_MNEMONIC_CDQ:
        case ZYDIS_MNEMONIC_CQO:
        case ZYDIS_MNEMONIC_CWDE:
        case ZYDIS_MNEMONIC_CDQE:
            return execCbw();
        case ZYDIS_MNEMONIC_BSWAP: return execBswap();
        case ZYDIS_MNEMONIC_MOVBE: return execMovbe();
        case ZYDIS_MNEMONIC_SETO:
        case ZYDIS_MNEMONIC_SETNO:
        case ZYDIS_MNEMONIC_SETB:
        case ZYDIS_MNEMONIC_SETNB:
        case ZYDIS_MNEMONIC_SETZ:
        case ZYDIS_MNEMONIC_SETNZ:
        case ZYDIS_MNEMONIC_SETBE:
        case ZYDIS_MNEMONIC_SETNBE:
        case ZYDIS_MNEMONIC_SETS:
        case ZYDIS_MNEMONIC_SETNS:
        case ZYDIS_MNEMONIC_SETP:
        case ZYDIS_MNEMONIC_SETNP:
        case ZYDIS_MNEMONIC_SETL:
        case ZYDIS_MNEMONIC_SETNL:
        case ZYDIS_MNEMONIC_SETLE:
        case ZYDIS_MNEMONIC_SETNLE:
            return execSetcc(in.mnemonic);
        case ZYDIS_MNEMONIC_CMOVO:
        case ZYDIS_MNEMONIC_CMOVNO:
        case ZYDIS_MNEMONIC_CMOVB:
        case ZYDIS_MNEMONIC_CMOVNB:
        case ZYDIS_MNEMONIC_CMOVZ:
        case ZYDIS_MNEMONIC_CMOVNZ:
        case ZYDIS_MNEMONIC_CMOVBE:
        case ZYDIS_MNEMONIC_CMOVNBE:
        case ZYDIS_MNEMONIC_CMOVS:
        case ZYDIS_MNEMONIC_CMOVNS:
        case ZYDIS_MNEMONIC_CMOVP:
        case ZYDIS_MNEMONIC_CMOVNP:
        case ZYDIS_MNEMONIC_CMOVL:
        case ZYDIS_MNEMONIC_CMOVNL:
        case ZYDIS_MNEMONIC_CMOVLE:
        case ZYDIS_MNEMONIC_CMOVNLE:
            return execCmovcc(in.mnemonic);
        case ZYDIS_MNEMONIC_LOOP:
        case ZYDIS_MNEMONIC_LOOPE:
        case ZYDIS_MNEMONIC_LOOPNE:
            return execLoop(in.mnemonic == ZYDIS_MNEMONIC_LOOPE ||
                            in.mnemonic == ZYDIS_MNEMONIC_LOOPNE);
        case ZYDIS_MNEMONIC_JRCXZ: return execJrcxz();
        case ZYDIS_MNEMONIC_BT:
        case ZYDIS_MNEMONIC_BTS:
        case ZYDIS_MNEMONIC_BTR:
        case ZYDIS_MNEMONIC_BTC:
            return execBt(in.mnemonic);
        case ZYDIS_MNEMONIC_POPCNT: return execPopcnt();
        case ZYDIS_MNEMONIC_LZCNT: return execLzcnt();
        case ZYDIS_MNEMONIC_TZCNT: return execTzcnt();
        case ZYDIS_MNEMONIC_ROL:
        case ZYDIS_MNEMONIC_ROR:
        case ZYDIS_MNEMONIC_RCL:
        case ZYDIS_MNEMONIC_RCR:
            return execRolRor(in.mnemonic == ZYDIS_MNEMONIC_ROL ||
                              in.mnemonic == ZYDIS_MNEMONIC_RCL,
                              in.mnemonic == ZYDIS_MNEMONIC_RCL ||
                              in.mnemonic == ZYDIS_MNEMONIC_RCR);
        case ZYDIS_MNEMONIC_SHLD:
        case ZYDIS_MNEMONIC_SHRD:
            return execShldShrd(in.mnemonic == ZYDIS_MNEMONIC_SHLD);
        case ZYDIS_MNEMONIC_UD2: return execUd2();
        case ZYDIS_MNEMONIC_RDTSCP: return execRdtscp();
        case ZYDIS_MNEMONIC_LAHF: return execLahfSahf(true);
        case ZYDIS_MNEMONIC_SAHF: return execLahfSahf(false);
        case ZYDIS_MNEMONIC_CLC:
        case ZYDIS_MNEMONIC_STC:
        case ZYDIS_MNEMONIC_CMC:
        case ZYDIS_MNEMONIC_CLD:
        case ZYDIS_MNEMONIC_STD:
            return execFlagOps(in.mnemonic);
        case ZYDIS_MNEMONIC_ENTER: return execEnter();
        case ZYDIS_MNEMONIC_LEAVE: return execLeave();
        case ZYDIS_MNEMONIC_PREFETCHT0:
        case ZYDIS_MNEMONIC_PREFETCHT1:
        case ZYDIS_MNEMONIC_PREFETCHT2:
        case ZYDIS_MNEMONIC_PREFETCHNTA:
            return execPrefetch();
        case ZYDIS_MNEMONIC_ANDN:
        case ZYDIS_MNEMONIC_BEXTR:
        case ZYDIS_MNEMONIC_BLSI:
        case ZYDIS_MNEMONIC_BLSMSK:
        case ZYDIS_MNEMONIC_BLSR:
        case ZYDIS_MNEMONIC_BZHI:
        case ZYDIS_MNEMONIC_PDEP:
        case ZYDIS_MNEMONIC_PEXT:
        case ZYDIS_MNEMONIC_RORX:
        case ZYDIS_MNEMONIC_SARX:
        case ZYDIS_MNEMONIC_SHLX:
        case ZYDIS_MNEMONIC_SHRX:
        case ZYDIS_MNEMONIC_MULX:
        case ZYDIS_MNEMONIC_ADCX:
        case ZYDIS_MNEMONIC_ADOX:
            return execBmi(in.mnemonic);
        case ZYDIS_MNEMONIC_CMPXCHG16B:
            return execCmpxchg16b();
        default:
            break;
    }
    // Try VEX (B7) first, then x87 (B6), then SSE/SSE2 (B4/B5).
    {
        Flow vexResult = execVex();
        if (vexResult != Flow::Fail) return vexResult;
    }
    {
        Flow x87Result = execX87();
        if (x87Result != Flow::Fail) return x87Result;
    }
    // Try SSE/SSE2 family before declaring an unsupported instruction.
    {
        Flow sseResult = execSse(in.mnemonic);
        if (sseResult != Flow::Fail) return sseResult;
    }
    // Anything not implemented raises #UD with full diagnostics; it is never
    // treated as a NOP.
    unsupported();
    return Flow::Fail;
}

std::string Executor::formatUnsupported(const uint8_t* bytes, size_t length,
                                        const char* mnemonic) const {
    char buffer[64];
    std::string message = "unsupported x86-64 instruction rip=0x";
    std::snprintf(buffer, sizeof(buffer), "%llx", static_cast<unsigned long long>(start_));
    message += buffer;
    message += " bytes=";
    if (bytes == nullptr || length == 0) {
        message += "<unavailable>";
    } else {
        for (size_t i = 0; i < length; ++i) {
            if (i != 0) message += ' ';
            std::snprintf(buffer, sizeof(buffer), "%02x", static_cast<unsigned>(bytes[i]));
            message += buffer;
        }
    }
    if (mnemonic != nullptr) {
        message += " mnemonic=";
        message += mnemonic;
    }
    return message;
}

X64RunResult Executor::run(uint64_t budget) {
    X64RunResult result;
    result.reason = X64StopReason::InstructionBudgetExceeded;
    X64DecodeCache& cache = x64ThreadDecodeCache();
    uint64_t executed = 0;

    const auto reportUnsupported = [&](const uint8_t* bytes, size_t length,
                                       const char* mnemonic) {
        result.detail = formatUnsupported(bytes, length, mnemonic);
        const std::string unimplemented =
                describeUnimplementedImportTrap(start_, cpu_, mem_);
        if (!unimplemented.empty()) result.detail += "\n" + unimplemented;
#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
        __android_log_print(ANDROID_LOG_ERROR, "ROTTR-X64", "%s", result.detail.c_str());
#else
        std::fprintf(stderr, "%s\n", result.detail.c_str());
#endif
    };

    // S31: the branch-fusion A/B switch used by the performance test (and
    // available on the phone for diagnosis). Read once per guest call.
    const bool fusionDisabled = std::getenv("ROTTR_X64_NO_FUSION") != nullptr;

    while (executed < budget) {
        // S31: stop requests and safe points are polled every 64 instructions
        // instead of before every instruction. The status polls were a large
        // share of the loop cost; one safe point per 64 instructions keeps
        // stop-the-world and pause latency in the tens of microseconds.
        if ((executed & (kSafePointInterval - 1U)) == 0 &&
            pollX64ExecutionControl(cpu_, executed)) {
            result.reason = X64StopReason::StopRequested;
            break;
        }
        start_ = cpu_.rip;
        recordGuestRip(start_);
        if (start_ == kGuestReturnSentinel) {
            result.reason = X64StopReason::Returned;
            break;
        }
        const X64Instruction* decoded = nullptr;
        X64DecodeStatus status = X64DecodeStatus::FetchFault;
        if (mem_.executable) status = cache.decode(mem_, start_, decoded);
        if (status == X64DecodeStatus::FetchFault) {
            // Execute access violation: ExceptionAddress is RIP and the
            // second parameter is the first byte that could not be fetched.
            const uint64_t faultAddress = start_ + readableBytesAt(start_);
            if (raiseGuestException(cpu_, mem_, 0xC0000005U, 0, start_,
                                    8U, faultAddress)) {
                ++executed;
                updateBootReportInstructionCount(executed);
                continue;
            }
            result.reason = X64StopReason::InvalidMemory;
            result.faultAddress = faultAddress;
            break;
        }
        if (status == X64DecodeStatus::Invalid) {
            uint8_t raw[kX64MaxInstructionBytes] = {};
            const size_t length = readableBytesAt(start_);
            if (length != 0)
                std::memcpy(raw, mem_.data + static_cast<size_t>(start_ - mem_.base), length);
            if (raiseGuestException(cpu_, mem_, 0xC000001DU, 0, start_, 0, 0, 0)) {
                ++executed;
                updateBootReportInstructionCount(executed);
                continue;
            }
            result.reason = X64StopReason::UnsupportedInstruction;
            result.faultAddress = start_;
            reportUnsupported(raw, length, nullptr);
            break;
        }

        // Copy the instruction: nested guest calls through the host bridge
        // reuse this thread's decode cache and may overwrite the entry.
        cur_ = *decoded;
        next_ = start_ + cur_.info.length;
        stop_ = X64StopReason::InvalidMemory;
        faultAddress_ = start_;
        lastMemoryAccessWrite_ = false;
        exceptionHandled_ = false;
        lastMemoryFaultCode_ = 0xC0000005U;
        lastMemoryFaultParameterCount_ = 2;


        const Flow flow = execute();
        if (flow == Flow::Fail) {
            if (exceptionHandled_) {
                exceptionHandled_ = false;
                ++executed;
                updateBootReportInstructionCount(executed);
                continue;
            }
            result.reason = stop_;
            result.faultAddress = faultAddress_;
            if (stop_ == X64StopReason::UnsupportedInstruction) {
                reportUnsupported(cur_.bytes, cur_.info.length,
                                  ZydisMnemonicGetString(cur_.info.mnemonic));
            }
            break;
        }
        if (flow == Flow::Next) cpu_.rip = next_;
        ++executed;
        updateBootReportInstructionCount(executed);
        if (flow == Flow::Halt) {
            result.reason = X64StopReason::Halted;
            break;
        }

        // S31: a conditional branch almost always directly follows the compare
        // that sets its flags. Dispatch it here, as one step, instead of
        // repeating the poll, decode and copy for it on the next iteration.
        // The branch only reads flags, so running it before the next safe
        // point changes no architectural state.
        if (!fusionDisabled && flow == Flow::Next && executed < budget &&
            looksLikeJcc(mem_, cpu_.rip)) {
            const uint64_t branchRip = cpu_.rip;
            const X64Instruction* branch = nullptr;
            if (cache.decode(mem_, branchRip, branch) == X64DecodeStatus::Ok) {
                start_ = branchRip;
                next_ = branchRip + branch->info.length;
                cur_ = *branch;
                const Flow branchFlow = execJcc(cur_.info.mnemonic);
                if (branchFlow == Flow::Fail) {
                    if (!exceptionHandled_) {
                        result.reason = stop_;
                        result.faultAddress = faultAddress_;
                        if (stop_ == X64StopReason::UnsupportedInstruction) {
                            reportUnsupported(cur_.bytes, cur_.info.length,
                                              ZydisMnemonicGetString(
                                                      cur_.info.mnemonic));
                        }
                        break;
                    }
                    exceptionHandled_ = false;
                } else {
                    if (branchFlow == Flow::Next) cpu_.rip = next_;
                    ++executed;
                    updateBootReportInstructionCount(executed);
                    ++g_fusedBranches;
                }
            }
        }
    }
    // K5.3: report the per-thread guest instruction execution rate.
    static thread_local auto ips_start = std::chrono::steady_clock::now();
    static thread_local uint64_t ips_count = 0;
    ips_count += executed;
    const auto ips_now = std::chrono::steady_clock::now();
    const auto ips_elapsed_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(ips_now - ips_start).count();
    if (ips_elapsed_ns >= 1000000000LL) {
        const uint64_t instructions_per_second = static_cast<uint64_t>(
            (static_cast<long double>(ips_count) * 1000000000.0L) /
            static_cast<long double>(ips_elapsed_ns));
#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
        __android_log_print(ANDROID_LOG_INFO, "ROTTR-X64",
                            "Guest execution rate: %llu instructions/s",
                            static_cast<unsigned long long>(instructions_per_second));
#else
        std::fprintf(stderr, "ROTTR-X64: guest execution rate: %llu instructions/s\n",
                     static_cast<unsigned long long>(instructions_per_second));
#endif
        ips_start = ips_now;
        ips_count = 0;
    }

    materialize();
    result.instructionsExecuted = executed;
    return result;
}

Executor::Flow Executor::execBmi(ZydisMnemonic m) {
    const ZydisDecodedOperand* ops = cur_.operands;
    if (m == ZYDIS_MNEMONIC_ANDN) {
        Loc dst, s1, s2;
        if (!locate(ops[0], dst) || !locate(ops[1], s1) || !locate(ops[2], s2)) return Flow::Fail;
        uint64_t a = 0, b = 0;
        if (!load(s1, a) || !load(s2, b)) return Flow::Fail;
        const uint64_t r = (~a) & b & maskFor(dst.size);
        if (!store(dst, r)) return Flow::Fail;
        // flags: ZF/SF/PF based on result; CF=OF=0
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagOverflow | kFlagZero | kFlagSign | kFlagParity);
        if (r == 0) f |= kFlagZero;
        if (r & signBitFor(dst.size)) f |= kFlagSign;
        if (parityEven(r)) f |= kFlagParity;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_BEXTR) {
        Loc dst, src, ctrl;
        if (!locate(ops[0], dst) || !locate(ops[1], src) || !locate(ops[2], ctrl)) return Flow::Fail;
        uint64_t s = 0, c = 0;
        if (!load(src, s) || !load(ctrl, c)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t mask = maskFor(size);
        s &= mask;
        unsigned start = c & 0xffU;
        unsigned len = (c >> 8) & 0xffU;
        uint64_t r = 0;
        if (start < size * 8U) {
            if (len == 0) r = 0;
            else {
                if (start + len > size * 8U) len = size * 8U - start;
                r = (s >> start) & ((len >= 64) ? ~0ULL : ((1ULL << len) - 1ULL));
            }
        }
        r &= mask;
        if (!store(dst, r)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagOverflow | kFlagZero | kFlagSign | kFlagParity);
        if (r == 0) f |= kFlagZero;
        if (r & signBitFor(size)) f |= kFlagSign;
        if (parityEven(r)) f |= kFlagParity;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_BLSI) {
        Loc dst, src;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        uint64_t s = 0;
        if (!load(src, s)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t mask = maskFor(size);
        s &= mask;
        const uint64_t r = s & (~s + 1);
        if (!store(dst, r & mask)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagOverflow | kFlagZero | kFlagSign | kFlagParity);
        if (r == 0) { f |= kFlagZero; f |= kFlagCarry; } // CF set if src==0
        else f &= ~kFlagCarry;
        if (r != 0 && (r & (r - 1)) == 0) {} 
        if (r & signBitFor(size)) f |= kFlagSign;
        if (parityEven(r)) f |= kFlagParity;
        // CF = (src==0)
        if (s == 0) f |= kFlagCarry; else f &= ~kFlagCarry;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_BLSMSK) {
        Loc dst, src;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        uint64_t s = 0;
        if (!load(src, s)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t mask = maskFor(size);
        s &= mask;
        const uint64_t r = s ^ (s - 1);
        if (!store(dst, r & mask)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagOverflow | kFlagZero | kFlagSign | kFlagParity);
        if (s == 0) f |= kFlagCarry; else f &= ~kFlagCarry;
        if (r == 0) f |= kFlagZero;
        if (r & signBitFor(size)) f |= kFlagSign;
        if (parityEven(r)) f |= kFlagParity;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_BLSR) {
        Loc dst, src;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        uint64_t s = 0;
        if (!load(src, s)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t mask = maskFor(size);
        s &= mask;
        const uint64_t r = s & (s - 1);
        if (!store(dst, r & mask)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagOverflow | kFlagZero | kFlagSign | kFlagParity);
        if (s == 0) f |= kFlagCarry; else f &= ~kFlagCarry;
        if (r == 0) f |= kFlagZero;
        if (r & signBitFor(size)) f |= kFlagSign;
        if (parityEven(r)) f |= kFlagParity;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_BZHI) {
        Loc dst, src, idxLoc;
        if (!locate(ops[0], dst) || !locate(ops[1], src) || !locate(ops[2], idxLoc)) return Flow::Fail;
        uint64_t s = 0, idxv = 0;
        if (!load(src, s) || !load(idxLoc, idxv)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t mask = maskFor(size);
        s &= mask;
        unsigned idx = idxv & 0xffU;
        uint64_t r = 0;
        if (idx >= size * 8U) r = s;
        else r = s & ((idx == 0) ? 0ULL : ((1ULL << idx) - 1ULL));
        r &= mask;
        if (!store(dst, r)) return Flow::Fail;
        materialize();
        uint64_t f = cpu_.rflags & ~(kFlagCarry | kFlagOverflow | kFlagZero | kFlagSign | kFlagParity);
        if (idxv & 0x100U) f |= kFlagCarry; else f &= ~kFlagCarry; // CF if index >= width? Intel: CF=1 if index >= width
        // Actually CF set if index >= operand width
        if (idx >= size * 8U) f |= kFlagCarry; else f &= ~kFlagCarry;
        if (r == 0) f |= kFlagZero;
        if (r & signBitFor(size)) f |= kFlagSign;
        if (parityEven(r)) f |= kFlagParity;
        cpu_.rflags = f;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_RORX) {
        Loc dst, src;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        // immediate count in ops[2]
        uint64_t count = (cur_.info.operand_count_visible >= 3) ? cur_.operands[2].imm.value.u : 1;
        uint64_t s = 0;
        if (!load(src, s)) return Flow::Fail;
        const size_t size = src.size;
        const unsigned bits = static_cast<unsigned>(size * 8U);
        const uint64_t mask = maskFor(size);
        s &= mask;
        count &= (size == 8 ? 63U : 31U);
        uint64_t r = s;
        if (count != 0) {
            r = ((s >> count) | (s << (bits - count))) & mask;
        }
        if (!store(dst, r)) return Flow::Fail;
        // flags unchanged
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_SARX || m == ZYDIS_MNEMONIC_SHLX || m == ZYDIS_MNEMONIC_SHRX) {
        Loc dst, src, cntLoc;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        uint64_t count = 0;
        if (cur_.info.operand_count_visible >= 3) {
            if (cur_.operands[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) count = cur_.operands[2].imm.value.u;
            else {
                if (!locate(cur_.operands[2], cntLoc) || !load(cntLoc, count)) return Flow::Fail;
            }
        }
        uint64_t s = 0;
        if (!load(src, s)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t mask = maskFor(size);
        s &= mask;
        count &= (size == 8 ? 63U : 31U);
        uint64_t r = s;
        if (m == ZYDIS_MNEMONIC_SHLX) {
            r = (s << count) & mask;
        } else if (m == ZYDIS_MNEMONIC_SHRX) {
            r = (s >> count) & mask;
        } else {
            __int128 sv = signExtend(s, size);
            r = static_cast<uint64_t>(sv >> count) & mask;
        }
        if (!store(dst, r)) return Flow::Fail;
        // flags unchanged
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_MULX) {
        // MULX r32a/r64a, r32b/r64b, r/m
        Loc dstHi, dstLo, src;
        if (!locate(ops[0], dstHi) || !locate(ops[1], dstLo) || !locate(ops[2], src)) return Flow::Fail;
        uint64_t s = 0, a = 0;
        if (!load(src, s)) return Flow::Fail;
        // implicit first source is RDX
        a = cpu_.gpr[2] & maskFor(src.size);
        const size_t size = src.size;
        unsigned __int128 prod = (unsigned __int128)(a & maskFor(size)) * (s & maskFor(size));
        const uint64_t low = static_cast<uint64_t>(prod) & maskFor(size);
        const uint64_t high = static_cast<uint64_t>(prod >> (size * 8U)) & maskFor(size);
        if (!store(dstHi, high)) return Flow::Fail;
        if (!store(dstLo, low)) return Flow::Fail;
        // flags unchanged
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_ADCX) {
        Loc dst, src;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        const size_t size = dst.size;
        const uint64_t mask = maskFor(size);
        uint64_t a = 0, b = 0;
        if (!load(dst, a) || !load(src, b)) return Flow::Fail;
        a &= mask; b &= mask;
        materialize();
        const uint64_t cin = (cpu_.rflags & kFlagCarry) ? 1ULL : 0ULL;
        unsigned __int128 sum = (unsigned __int128)a + b + cin;
        const uint64_t r = static_cast<uint64_t>(sum) & mask;
        const bool cf = sum > mask;
        if (!store(dst, r)) return Flow::Fail;
        // preserve OF; update CF only
        if (cf) cpu_.rflags |= kFlagCarry; else cpu_.rflags &= ~kFlagCarry;
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_ADOX) {
        Loc dst, src;
        if (!locate(ops[0], dst) || !locate(ops[1], src)) return Flow::Fail;
        const size_t size = dst.size;
        const uint64_t mask = maskFor(size);
        const uint64_t sign = signBitFor(size);
        uint64_t a = 0, b = 0;
        if (!load(dst, a) || !load(src, b)) return Flow::Fail;
        a &= mask; b &= mask;
        materialize();
        const bool ofIn = (cpu_.rflags & kFlagOverflow) != 0;
        unsigned __int128 sum = (unsigned __int128)a + b + (ofIn ? 1ULL : 0ULL);
        const uint64_t r = static_cast<uint64_t>(sum) & mask;
        // Actually OF for ADOX = carry out of bit (size*8-1)
        const bool overflow = ((a ^ r) & (b ^ r) & sign) != 0; // addition overflow
        if (!store(dst, r)) return Flow::Fail;
        if (overflow) cpu_.rflags |= kFlagOverflow; else cpu_.rflags &= ~kFlagOverflow;
        // preserve CF
        lazyKind_ = LazyKind::None;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_PDEP) {
        Loc dst, src, maskLoc;
        if (!locate(ops[0], dst) || !locate(ops[1], src) || !locate(ops[2], maskLoc)) return Flow::Fail;
        uint64_t s = 0, mk = 0;
        if (!load(src, s) || !load(maskLoc, mk)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t width = size * 8U;
        uint64_t res = 0;
        unsigned si = 0;
        for (unsigned i = 0; i < width; ++i) {
            if ((mk >> i) & 1ULL) {
                if ((s >> si) & 1ULL) res |= (1ULL << i);
                ++si;
            }
        }
        res &= maskFor(size);
        if (!store(dst, res)) return Flow::Fail;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_PEXT) {
        Loc dst, src, maskLoc;
        if (!locate(ops[0], dst) || !locate(ops[1], src) || !locate(ops[2], maskLoc)) return Flow::Fail;
        uint64_t s = 0, mk = 0;
        if (!load(src, s) || !load(maskLoc, mk)) return Flow::Fail;
        const size_t size = src.size;
        const uint64_t width = size * 8U;
        uint64_t res = 0;
        unsigned di = 0;
        for (unsigned i = 0; i < width; ++i) {
            if ((mk >> i) & 1ULL) {
                if ((s >> i) & 1ULL) res |= (1ULL << di);
                ++di;
            }
        }
        res &= maskFor(size);
        if (!store(dst, res)) return Flow::Fail;
        return Flow::Next;
    }
    return unsupported(), Flow::Fail;
}

Executor::Flow Executor::execCmpxchg16b() {
    // CMPXCHG16B m128: compares RDX:RAX with m128; if equal, stores RCX:RBX to m128 and ZF=1; else loads m128 to RDX:RAX and ZF=0.
    Loc memLoc;
    if (!locate(cur_.operands[0], memLoc)) return Flow::Fail;
    if (memLoc.kind != Loc::Kind::Mem) return unsupported(), Flow::Fail;
    unsigned __int128 expected = ((unsigned __int128)cpu_.gpr[2] << 64) | cpu_.gpr[0];
    unsigned __int128 desired = ((unsigned __int128)cpu_.gpr[1] << 64) | cpu_.gpr[3]; // RCX:RBX? Actually RBX is gpr[3], RCX gpr[1]
    // RBX = gpr[3], RCX = gpr[1], RDX = gpr[2], RAX = gpr[0]
    desired = ((unsigned __int128)cpu_.gpr[1] << 64) | cpu_.gpr[3];
    unsigned __int128 memval = 0;
    if (!readMem(memLoc.addr, &memval, 16)) { memFault(memLoc.addr); return Flow::Fail; }
    materialize();
    if (memval == expected) {
        if (!writeMem(memLoc.addr, &desired, 16)) { memFault(memLoc.addr); return Flow::Fail; }
        cpu_.rflags |= kFlagZero;
    } else {
        cpu_.gpr[0] = static_cast<uint64_t>(memval);
        cpu_.gpr[2] = static_cast<uint64_t>(memval >> 64);
        cpu_.rflags &= ~kFlagZero;
    }
    lazyKind_ = LazyKind::None;
    return Flow::Next;
}

// ---------------------------------------------------------------------------
// SSE/SSE2 (B4) - core subset
// ---------------------------------------------------------------------------

static void xmmRead(const rottr_cpu& cpu, unsigned idx, uint8_t* out) {
    memcpy(out, cpu.xmm[idx], 16);
}
static void xmmWrite(rottr_cpu& cpu, unsigned idx, const uint8_t* in) {
    memcpy(cpu.xmm[idx], in, 16);
}

Executor::Flow Executor::execVex() {
    if ((cur_.info.attributes & ZYDIS_ATTRIB_HAS_VEX) == 0) return Flow::Fail;
    const ZydisMnemonic m = cur_.info.mnemonic;
    if (m == ZYDIS_MNEMONIC_VZEROUPPER) {
        // The guest ABI may emit this even while CPUID hides AVX. The runtime
        // tracks the upper YMM halves, so clear them exactly as the instruction
        // requires without advertising general AVX support.
        std::memset(cpu_.ymmHi, 0, sizeof(cpu_.ymmHi));
        return Flow::Next;
    }
    const ZydisDecodedOperand* ops = cur_.operands;
    auto regIdx = [&](int i) -> int {
        if (i >= (int)cur_.info.operand_count_visible) return -1;
        if (ops[i].type != ZYDIS_OPERAND_TYPE_REGISTER) return -1;
        if (ops[i].reg.value >= ZYDIS_REGISTER_XMM0 && ops[i].reg.value <= ZYDIS_REGISTER_XMM15)
            return (int)(ops[i].reg.value - ZYDIS_REGISTER_XMM0);
        if (ops[i].reg.value >= ZYDIS_REGISTER_YMM0 && ops[i].reg.value <= ZYDIS_REGISTER_YMM15)
            return (int)(ops[i].reg.value - ZYDIS_REGISTER_YMM0);
        return -1;
    };
    auto isYmm = [&](int i) -> bool {
        return i < (int)cur_.info.operand_count_visible &&
               ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER &&
               ops[i].reg.value >= ZYDIS_REGISTER_YMM0 &&
               ops[i].reg.value <= ZYDIS_REGISTER_YMM15;
    };
    auto loadV = [&](int i, uint8_t* b32) -> bool {
        const int xi = regIdx(i);
        if (xi >= 0) {
            memcpy(b32, cpu_.xmm[xi], 16);
            memcpy(b32 + 16, cpu_.ymmHi[xi], 16);
            return true;
        }
        Loc l;
        if (!locate(ops[i], l)) return false;
        if (l.kind != Loc::Kind::Mem) return false;
        if (!readMem(l.addr, b32, 32)) { memFault(l.addr); return false; }
        return true;
    };
    auto storeV = [&](int i, const uint8_t* b32, bool zeroHi) -> bool {
        const int xi = regIdx(i);
        if (xi >= 0) {
            memcpy(cpu_.xmm[xi], b32, 16);
            if (zeroHi) memset(cpu_.ymmHi[xi], 0, 16);
            else memcpy(cpu_.ymmHi[xi], b32 + 16, 16);
            return true;
        }
        Loc l;
        if (!locate(ops[i], l)) return false;
        if (l.kind != Loc::Kind::Mem) return false;
        if (!writeMem(l.addr, b32, 32)) { memFault(l.addr); return false; }
        return true;
    };

    // VMOVAPS/VMOVUPS/VMOVAPD/VMOVUPD/VMOVDQA/VMOVDQU (dest = src).
    // Two visible operands: dst, src. The VEX.vvvv field is reserved here.
    if (m == ZYDIS_MNEMONIC_VMOVAPS || m == ZYDIS_MNEMONIC_VMOVUPS ||
        m == ZYDIS_MNEMONIC_VMOVAPD || m == ZYDIS_MNEMONIC_VMOVUPD ||
        m == ZYDIS_MNEMONIC_VMOVDQA || m == ZYDIS_MNEMONIC_VMOVDQU) {
        uint8_t b[32];
        if (!loadV(1, b)) return Flow::Fail;
        const bool y = isYmm(0);
        if (!storeV(0, b, !y)) return Flow::Fail;
        return Flow::Next;
    }
    // Unary VSQRTPS/VSQRTPD (dest = sqrt(src)). Two visible operands.
    if (m == ZYDIS_MNEMONIC_VSQRTPS || m == ZYDIS_MNEMONIC_VSQRTPD) {
        uint8_t b[32];
        if (!loadV(1, b)) return Flow::Fail;
        const bool pd = (m == ZYDIS_MNEMONIC_VSQRTPD);
        const bool y = isYmm(0);
        const int lanes = y ? (pd ? 4 : 8) : (pd ? 2 : 4);
        uint8_t out[32];
        memcpy(out, b, 32);
        for (int j = 0; j < lanes; ++j) {
            if (pd) { double v = 0.0; memcpy(&v, b + j * 8, 8); v = std::sqrt(v); memcpy(out + j * 8, &v, 8); }
            else { float v = 0.0f; memcpy(&v, b + j * 4, 4); v = std::sqrt(v); memcpy(out + j * 4, &v, 4); }
        }
        if (!storeV(0, out, !y)) return Flow::Fail;
        return Flow::Next;
    }
    // Binary packed float/logic: dest = src1(vvvv) op src2.
    {
        enum class Op { Add, Sub, Mul, Div, Min, Max, And, Andn, Or, Xor };
        Op op = Op::Add;
        bool pd = false;
        bool logic = false;
        bool isBinary = true;
        switch (m) {
            case ZYDIS_MNEMONIC_VADDPS: op = Op::Add; break;
            case ZYDIS_MNEMONIC_VADDPD: op = Op::Add; pd = true; break;
            case ZYDIS_MNEMONIC_VSUBPS: op = Op::Sub; break;
            case ZYDIS_MNEMONIC_VSUBPD: op = Op::Sub; pd = true; break;
            case ZYDIS_MNEMONIC_VMULPS: op = Op::Mul; break;
            case ZYDIS_MNEMONIC_VMULPD: op = Op::Mul; pd = true; break;
            case ZYDIS_MNEMONIC_VDIVPS: op = Op::Div; break;
            case ZYDIS_MNEMONIC_VDIVPD: op = Op::Div; pd = true; break;
            case ZYDIS_MNEMONIC_VMINPS: op = Op::Min; break;
            case ZYDIS_MNEMONIC_VMINPD: op = Op::Min; pd = true; break;
            case ZYDIS_MNEMONIC_VMAXPS: op = Op::Max; break;
            case ZYDIS_MNEMONIC_VMAXPD: op = Op::Max; pd = true; break;
            case ZYDIS_MNEMONIC_VANDPS: op = Op::And; logic = true; break;
            case ZYDIS_MNEMONIC_VANDNPS: op = Op::Andn; logic = true; break;
            case ZYDIS_MNEMONIC_VANDPD: op = Op::And; pd = true; logic = true; break;
            case ZYDIS_MNEMONIC_VANDNPD: op = Op::Andn; pd = true; logic = true; break;
            case ZYDIS_MNEMONIC_VORPS: op = Op::Or; logic = true; break;
            case ZYDIS_MNEMONIC_VORPD: op = Op::Or; pd = true; logic = true; break;
            case ZYDIS_MNEMONIC_VXORPS: op = Op::Xor; logic = true; break;
            case ZYDIS_MNEMONIC_VXORPD: op = Op::Xor; pd = true; logic = true; break;
            default: isBinary = false; break;
        }
        // A non-matching mnemonic must fall through to the handlers below;
        // returning Fail inside this switch made every later VEX form
        // unreachable (S29 audit: VPERMD/VPSHUFB/FMA were dead code).
        if (isBinary) {
        uint8_t a[32];
        uint8_t b[32];
        if (!loadV(1, a)) return Flow::Fail;
        if (!loadV(2, b)) return Flow::Fail;
        const bool y = isYmm(0);
        uint8_t out[32];
        if (logic) {
            for (int j = 0; j < 32; ++j) {
                if (op == Op::And) out[j] = a[j] & b[j];
                else if (op == Op::Andn) out[j] = (~a[j]) & b[j];
                else if (op == Op::Or) out[j] = a[j] | b[j];
                else out[j] = a[j] ^ b[j];
            }
        } else {
            const int lanes = y ? (pd ? 4 : 8) : (pd ? 2 : 4);
            memcpy(out, a, 32);
            for (int j = 0; j < lanes; ++j) {
                double av = 0.0;
                double bv = 0.0;
                if (pd) {
                    double x = 0.0;
                    double z = 0.0;
                    memcpy(&x, a + j * 8, 8);
                    memcpy(&z, b + j * 8, 8);
                    av = x;
                    bv = z;
                } else {
                    float x = 0.0f;
                    float z = 0.0f;
                    memcpy(&x, a + j * 4, 4);
                    memcpy(&z, b + j * 4, 4);
                    av = x;
                    bv = z;
                }
                double r = 0.0;
                switch (op) {
                    case Op::Add: r = av + bv; break;
                    case Op::Sub: r = av - bv; break;
                    case Op::Mul: r = av * bv; break;
                    case Op::Div: r = av / bv; break;
                    case Op::Min: r = (std::isnan(av) || std::isnan(bv)) ? bv : (av < bv ? av : bv); break;
                    default: r = (std::isnan(av) || std::isnan(bv)) ? bv : (av > bv ? av : bv); break;
                }
                if (pd) { const double rr = r; memcpy(out + j * 8, &rr, 8); }
                else { const float rr = static_cast<float>(r); memcpy(out + j * 4, &rr, 4); }
            }
        }
        if (!storeV(0, out, !y)) return Flow::Fail;
        return Flow::Next;
        }
    }
    // B7.2b VEX integer forms (logic, add/sub, mul, compare, shift, movmsk).
    {
        enum class VOp { And, Andn, Or, Xor, Add, Sub, Mul, CmpEq, CmpGt, Sll, Srl, Sra, Sldq, Srldq };
        VOp op = VOp::And;
        int esz = 4;
        bool have = true;
        switch (m) {
            case ZYDIS_MNEMONIC_VPXOR: op = VOp::Xor; break;
            case ZYDIS_MNEMONIC_VPAND: op = VOp::And; break;
            case ZYDIS_MNEMONIC_VPANDN: op = VOp::Andn; break;
            case ZYDIS_MNEMONIC_VPOR: op = VOp::Or; break;
            case ZYDIS_MNEMONIC_VPADDB: op = VOp::Add; esz = 1; break;
            case ZYDIS_MNEMONIC_VPADDW: op = VOp::Add; esz = 2; break;
            case ZYDIS_MNEMONIC_VPADDD: op = VOp::Add; esz = 4; break;
            case ZYDIS_MNEMONIC_VPADDQ: op = VOp::Add; esz = 8; break;
            case ZYDIS_MNEMONIC_VPSUBB: op = VOp::Sub; esz = 1; break;
            case ZYDIS_MNEMONIC_VPSUBW: op = VOp::Sub; esz = 2; break;
            case ZYDIS_MNEMONIC_VPSUBD: op = VOp::Sub; esz = 4; break;
            case ZYDIS_MNEMONIC_VPSUBQ: op = VOp::Sub; esz = 8; break;
            case ZYDIS_MNEMONIC_VPMULLW: op = VOp::Mul; esz = 2; break;
            case ZYDIS_MNEMONIC_VPMULLD: op = VOp::Mul; esz = 4; break;
            case ZYDIS_MNEMONIC_VPCMPEQB: op = VOp::CmpEq; esz = 1; break;
            case ZYDIS_MNEMONIC_VPCMPEQW: op = VOp::CmpEq; esz = 2; break;
            case ZYDIS_MNEMONIC_VPCMPEQD: op = VOp::CmpEq; esz = 4; break;
            case ZYDIS_MNEMONIC_VPCMPEQQ: op = VOp::CmpEq; esz = 8; break;
            case ZYDIS_MNEMONIC_VPCMPGTB: op = VOp::CmpGt; esz = 1; break;
            case ZYDIS_MNEMONIC_VPCMPGTW: op = VOp::CmpGt; esz = 2; break;
            case ZYDIS_MNEMONIC_VPCMPGTD: op = VOp::CmpGt; esz = 4; break;
            case ZYDIS_MNEMONIC_VPCMPGTQ: op = VOp::CmpGt; esz = 8; break;
            case ZYDIS_MNEMONIC_VPSLLW: op = VOp::Sll; esz = 2; break;
            case ZYDIS_MNEMONIC_VPSLLD: op = VOp::Sll; esz = 4; break;
            case ZYDIS_MNEMONIC_VPSLLQ: op = VOp::Sll; esz = 8; break;
            case ZYDIS_MNEMONIC_VPSRLW: op = VOp::Srl; esz = 2; break;
            case ZYDIS_MNEMONIC_VPSRLD: op = VOp::Srl; esz = 4; break;
            case ZYDIS_MNEMONIC_VPSRLQ: op = VOp::Srl; esz = 8; break;
            case ZYDIS_MNEMONIC_VPSRAW: op = VOp::Sra; esz = 2; break;
            case ZYDIS_MNEMONIC_VPSRAD: op = VOp::Sra; esz = 4; break;
            case ZYDIS_MNEMONIC_VPSLLDQ: op = VOp::Sldq; esz = 1; break;
            case ZYDIS_MNEMONIC_VPSRLDQ: op = VOp::Srldq; esz = 1; break;
            default: have = false; break;
        }
        // Fall through to the later VEX handlers when this is not an integer op.
        if (have) {
        uint8_t a[32];
        uint8_t b[32];
        if (!loadV(1, a)) return Flow::Fail;
        if (!loadV(2, b)) return Flow::Fail;
        const bool y = isYmm(0);
        const int total = y ? 32 : 16;
        uint8_t out[32];
        memcpy(out, a, 32);
        if (op == VOp::And || op == VOp::Andn || op == VOp::Or || op == VOp::Xor) {
            for (int j = 0; j < total; ++j) {
                if (op == VOp::And) out[j] = a[j] & b[j];
                else if (op == VOp::Andn) out[j] = (~a[j]) & b[j];
                else if (op == VOp::Or) out[j] = a[j] | b[j];
                else out[j] = a[j] ^ b[j];
            }
        } else if (op == VOp::Sldq || op == VOp::Srldq) {
            uint64_t count = 0;
            memcpy(&count, b, 8);
            if (op == VOp::Sldq) {
                if (count >= (uint64_t)total) memset(out, 0, total);
                else if (count > 0) { memmove(out + count, out, total - count); memset(out, 0, count); }
            } else {
                if (count >= (uint64_t)total) memset(out, 0, total);
                else if (count > 0) { memmove(out, out + count, total - count); memset(out + total - count, 0, count); }
            }
        } else {
            const int lanes = total / esz;
            uint64_t count = 0;
            if (op == VOp::Sll || op == VOp::Srl || op == VOp::Sra) {
                Loc pl;
                if (!locate(ops[2], pl)) return Flow::Fail;
                if (pl.kind == Loc::Kind::Imm) count = pl.imm;
                else memcpy(&count, b, 8);
            }
            for (int j = 0; j < lanes; ++j) {
                const int off = j * esz;
                if (esz == 1) {
                    const uint8_t av = a[off];
                    const uint8_t bv = b[off];
                    if (op == VOp::Add) out[off] = static_cast<uint8_t>(av + bv);
                    else if (op == VOp::Sub) out[off] = static_cast<uint8_t>(av - bv);
                    else if (op == VOp::CmpEq) out[off] = (av == bv) ? 0xFFu : 0u;
                    else if (op == VOp::CmpGt) out[off] = (static_cast<int8_t>(av) > static_cast<int8_t>(bv)) ? 0xFFu : 0u;
                    else if (op == VOp::Sll) out[off] = static_cast<uint8_t>(count >= 8 ? 0 : (av << count));
                    else if (op == VOp::Srl) out[off] = static_cast<uint8_t>(count >= 8 ? 0 : (av >> count));
                    else out[off] = static_cast<uint8_t>(count >= 8 ? (static_cast<int8_t>(av) < 0 ? 0xFF : 0) : (static_cast<int8_t>(av) >> count));
                } else if (esz == 2) {
                    uint16_t av = 0;
                    uint16_t bv = 0;
                    memcpy(&av, a + off, 2);
                    memcpy(&bv, b + off, 2);
                    uint16_t r = 0;
                    if (op == VOp::Add) r = static_cast<uint16_t>(av + bv);
                    else if (op == VOp::Sub) r = static_cast<uint16_t>(av - bv);
                    else if (op == VOp::Mul) r = static_cast<uint16_t>(static_cast<uint32_t>(av) * bv);
                    else if (op == VOp::CmpEq) r = (av == bv) ? 0xFFFFu : 0u;
                    else if (op == VOp::CmpGt) r = (static_cast<int16_t>(av) > static_cast<int16_t>(bv)) ? 0xFFFFu : 0u;
                    else if (op == VOp::Sll) r = static_cast<uint16_t>(count >= 16 ? 0 : (av << count));
                    else if (op == VOp::Srl) r = static_cast<uint16_t>(count >= 16 ? 0 : (av >> count));
                    else r = static_cast<uint16_t>(count >= 16 ? (static_cast<int16_t>(av) < 0 ? -1 : 0)
                                                               : (static_cast<int16_t>(av) >> count));
                    memcpy(out + off, &r, 2);
                } else if (esz == 4) {
                    uint32_t av = 0;
                    uint32_t bv = 0;
                    memcpy(&av, a + off, 4);
                    memcpy(&bv, b + off, 4);
                    uint32_t r = 0;
                    if (op == VOp::Add) r = av + bv;
                    else if (op == VOp::Sub) r = av - bv;
                    else if (op == VOp::Mul) r = av * bv;
                    else if (op == VOp::CmpEq) r = (av == bv) ? 0xFFFFFFFFu : 0u;
                    else if (op == VOp::CmpGt) r = (static_cast<int32_t>(av) > static_cast<int32_t>(bv)) ? 0xFFFFFFFFu : 0u;
                    else if (op == VOp::Sll) r = count >= 32 ? 0 : (av << count);
                    else if (op == VOp::Srl) r = count >= 32 ? 0 : (av >> count);
                    else r = count >= 32 ? (static_cast<int32_t>(av) < 0 ? -1 : 0)
                                         : (static_cast<int32_t>(av) >> count);
                    memcpy(out + off, &r, 4);
                } else {
                    uint64_t av = 0;
                    uint64_t bv = 0;
                    memcpy(&av, a + off, 8);
                    memcpy(&bv, b + off, 8);
                    uint64_t r = 0;
                    if (op == VOp::Add) r = av + bv;
                    else if (op == VOp::Sub) r = av - bv;
                    else if (op == VOp::CmpEq) r = (av == bv) ? ~0ull : 0ull;
                    else if (op == VOp::CmpGt) r = (static_cast<int64_t>(av) > static_cast<int64_t>(bv)) ? ~0ull : 0ull;
                    else if (op == VOp::Sll) r = count >= 64 ? 0 : (av << count);
                    else if (op == VOp::Srl) r = count >= 64 ? 0 : (av >> count);
                    else r = count >= 64 ? (static_cast<int64_t>(av) < 0 ? -1 : 0)
                                         : (static_cast<int64_t>(av) >> count);
                    memcpy(out + off, &r, 8);
                }
            }
        }
        if (!storeV(0, out, !y)) return Flow::Fail;
        return Flow::Next;
        }
    }

    // B7.2c VEX integer min/max/avg/sad/madd + movmsk.
    {
        // VPMOVMSKB / VMOVMSKPS / VMOVMSKPD write a GPR from src (ops[1]).
        if (m == ZYDIS_MNEMONIC_VPMOVMSKB || m == ZYDIS_MNEMONIC_VMOVMSKPS ||
            m == ZYDIS_MNEMONIC_VMOVMSKPD) {
            uint8_t b[32];
            if (!loadV(1, b)) return Flow::Fail;
            const bool y = isYmm(1);
            uint64_t r = 0;
            if (m == ZYDIS_MNEMONIC_VPMOVMSKB) {
                const int n = y ? 32 : 16;
                for (int j = 0; j < n; ++j)
                    if (b[j] & 0x80u) r |= (1ull << j);
            } else {
                const int esz = (m == ZYDIS_MNEMONIC_VMOVMSKPS) ? 4 : 8;
                const int n = (y ? 32 : 16) / esz;
                for (int j = 0; j < n; ++j)
                    if (b[j * esz + esz - 1] & 0x80u) r |= (1ull << j);
            }
            Loc dl;
            if (!locate(ops[0], dl)) return Flow::Fail;
            if (!store(dl, r)) return Flow::Fail;
            return Flow::Next;
        }
        enum class MOp { MinU, MaxU, MinS, MaxS, Avg, Sad, Madd };
        MOp op = MOp::MinU;
        int esz = 1;
        bool have = true;
        switch (m) {
            case ZYDIS_MNEMONIC_VPMINUB: op = MOp::MinU; esz = 1; break;
            case ZYDIS_MNEMONIC_VPMINUW: op = MOp::MinU; esz = 2; break;
            case ZYDIS_MNEMONIC_VPMINUD: op = MOp::MinU; esz = 4; break;
            case ZYDIS_MNEMONIC_VPMAXUB: op = MOp::MaxU; esz = 1; break;
            case ZYDIS_MNEMONIC_VPMAXUW: op = MOp::MaxU; esz = 2; break;
            case ZYDIS_MNEMONIC_VPMAXUD: op = MOp::MaxU; esz = 4; break;
            case ZYDIS_MNEMONIC_VPMINSB: op = MOp::MinS; esz = 1; break;
            case ZYDIS_MNEMONIC_VPMINSD: op = MOp::MinS; esz = 4; break;
            case ZYDIS_MNEMONIC_VPMAXSB: op = MOp::MaxS; esz = 1; break;
            case ZYDIS_MNEMONIC_VPMAXSD: op = MOp::MaxS; esz = 4; break;
            case ZYDIS_MNEMONIC_VPAVGB: op = MOp::Avg; esz = 1; break;
            case ZYDIS_MNEMONIC_VPAVGW: op = MOp::Avg; esz = 2; break;
            case ZYDIS_MNEMONIC_VPSADBW: op = MOp::Sad; esz = 1; break;
            case ZYDIS_MNEMONIC_VPMADDWD: op = MOp::Madd; esz = 2; break;
            default: have = false; break;
        }
        if (have) {
        uint8_t a[32];
        uint8_t b[32];
        if (!loadV(1, a)) return Flow::Fail;
        if (!loadV(2, b)) return Flow::Fail;
        const bool y = isYmm(0);
        const int total = y ? 32 : 16;
        uint8_t out[32];
        memcpy(out, a, 32);
        if (op == MOp::Sad) {
            const int groups = total / 8;  // Each 8-byte group produces one 64-bit result.
            for (int g = 0; g < groups; ++g) {
                uint16_t sum = 0;
                for (int j = 0; j < 8; ++j) {
                    const int d = static_cast<int>(a[g * 8 + j]) - static_cast<int>(b[g * 8 + j]);
                    sum += static_cast<uint16_t>(d < 0 ? -d : d);
                }
                memset(out + g * 8, 0, 8);
                memcpy(out + g * 8, &sum, sizeof(sum));
            }
        } else if (op == MOp::Madd) {
            const int groups = total / 4;  // 4 for 128, 8 for 256
            for (int g = 0; g < groups; ++g) {
                int16_t a0 = 0;
                int16_t a1 = 0;
                int16_t b0 = 0;
                int16_t b1 = 0;
                memcpy(&a0, a + g * 4, 2);
                memcpy(&a1, a + g * 4 + 2, 2);
                memcpy(&b0, b + g * 4, 2);
                memcpy(&b1, b + g * 4 + 2, 2);
                const int32_t r = static_cast<int32_t>(a0) * b0 + static_cast<int32_t>(a1) * b1;
                memcpy(out + g * 4, &r, 4);
            }
        } else {
            const int lanes = total / esz;
            for (int j = 0; j < lanes; ++j) {
                const int off = j * esz;
                if (esz == 1) {
                    const uint8_t av = a[off];
                    const uint8_t bv = b[off];
                    if (op == MOp::Avg) out[off] = static_cast<uint8_t>((av + bv + 1) >> 1);
                    else if (op == MOp::MinU) out[off] = av < bv ? av : bv;
                    else if (op == MOp::MaxU) out[off] = av > bv ? av : bv;
                    else if (op == MOp::MinS) { const int8_t x = static_cast<int8_t>(av); const int8_t z = static_cast<int8_t>(bv); out[off] = static_cast<uint8_t>(x < z ? x : z); }
                    else { const int8_t x = static_cast<int8_t>(av); const int8_t z = static_cast<int8_t>(bv); out[off] = static_cast<uint8_t>(x > z ? x : z); }
                } else if (esz == 2) {
                    uint16_t av = 0;
                    uint16_t bv = 0;
                    memcpy(&av, a + off, 2);
                    memcpy(&bv, b + off, 2);
                    uint16_t r = 0;
                    if (op == MOp::Avg) r = static_cast<uint16_t>(((uint32_t)av + bv + 1) >> 1);
                    else if (op == MOp::MinU) r = av < bv ? av : bv;
                    else if (op == MOp::MaxU) r = av > bv ? av : bv;
                    else if (op == MOp::MinS) { const int16_t x = static_cast<int16_t>(av); const int16_t z = static_cast<int16_t>(bv); r = static_cast<uint16_t>(x < z ? x : z); }
                    else { const int16_t x = static_cast<int16_t>(av); const int16_t z = static_cast<int16_t>(bv); r = static_cast<uint16_t>(x > z ? x : z); }
                    memcpy(out + off, &r, 2);
                } else {
                    uint32_t av = 0;
                    uint32_t bv = 0;
                    memcpy(&av, a + off, 4);
                    memcpy(&bv, b + off, 4);
                    uint32_t r = 0;
                    if (op == MOp::MinU) r = av < bv ? av : bv;
                    else if (op == MOp::MaxU) r = av > bv ? av : bv;
                    else if (op == MOp::MinS) { const int32_t x = static_cast<int32_t>(av); const int32_t z = static_cast<int32_t>(bv); r = static_cast<uint32_t>(x < z ? x : z); }
                    else { const int32_t x = static_cast<int32_t>(av); const int32_t z = static_cast<int32_t>(bv); r = static_cast<uint32_t>(x > z ? x : z); }
                    memcpy(out + off, &r, 4);
                }
            }
        }
        if (!storeV(0, out, !y)) return Flow::Fail;
        return Flow::Next;
        }
    }

    // B7.3 AVX2: VPSIGN*/VPSHUFB, VPSLLV/VPSRLV/VPSRAV, VPERMD/VPERMPS/VPERM2I128,
    // VBROADCASTSS/SD/I128, VGATHER*/VMASKMOVPS/PD.
    {
        // VPSIGNB/W/D: sign from src2 (ops[2]) applied to src1 (ops[1]).
        if (m == ZYDIS_MNEMONIC_VPSIGNB || m == ZYDIS_MNEMONIC_VPSIGNW ||
            m == ZYDIS_MNEMONIC_VPSIGND) {
            int esz = (m == ZYDIS_MNEMONIC_VPSIGNB) ? 1 :
                      (m == ZYDIS_MNEMONIC_VPSIGNW) ? 2 : 4;
            uint8_t a[32];
            uint8_t b[32];
            if (!loadV(1, a)) return Flow::Fail;
            if (!loadV(2, b)) return Flow::Fail;
            const bool y = isYmm(0);
            const int total = y ? 32 : 16;
            uint8_t out[32];
            for (int j = 0; j < total; j += esz) {
                if (esz == 1) {
                    const uint8_t av = a[j];
                    const int8_t sign = static_cast<int8_t>(b[j]);
                    out[j] = sign == 0 ? 0 : (sign < 0 ? static_cast<uint8_t>(0U - av) : av);
                } else if (esz == 2) {
                    uint16_t av = 0;
                    uint16_t signBits = 0;
                    memcpy(&av, a + j, 2);
                    memcpy(&signBits, b + j, 2);
                    const int16_t sign = static_cast<int16_t>(signBits);
                    const uint16_t result = sign == 0 ? 0 :
                        (sign < 0 ? static_cast<uint16_t>(0U - av) : av);
                    memcpy(out + j, &result, 2);
                } else {
                    uint32_t av = 0;
                    uint32_t signBits = 0;
                    memcpy(&av, a + j, 4);
                    memcpy(&signBits, b + j, 4);
                    const int32_t sign = static_cast<int32_t>(signBits);
                    const uint32_t result = sign == 0 ? 0 :
                        (sign < 0 ? 0U - av : av);
                    memcpy(out + j, &result, 4);
                }
            }
            if (!storeV(0, out, !y)) return Flow::Fail;
            return Flow::Next;
        }
        // B7.4a FMA3 packed single/double precision forms.
        {
            enum class FmaKind { Add, Sub, NegAdd, NegSub };
            FmaKind kind = FmaKind::Add;
            bool packedDouble = false;
            bool scalar = false;
            bool scalarDouble = false;
            bool isFma = true;
            switch (m) {
                case ZYDIS_MNEMONIC_VFMADD132PS:
                case ZYDIS_MNEMONIC_VFMADD213PS:
                case ZYDIS_MNEMONIC_VFMADD231PS:
                    kind = FmaKind::Add;
                    break;
                case ZYDIS_MNEMONIC_VFMADD132PD:
                case ZYDIS_MNEMONIC_VFMADD213PD:
                case ZYDIS_MNEMONIC_VFMADD231PD:
                    kind = FmaKind::Add;
                    packedDouble = true;
                    break;
                case ZYDIS_MNEMONIC_VFMADD132SS:
                case ZYDIS_MNEMONIC_VFMADD213SS:
                case ZYDIS_MNEMONIC_VFMADD231SS:
                    kind = FmaKind::Add;
                    scalar = true;
                    break;
                case ZYDIS_MNEMONIC_VFMADD132SD:
                case ZYDIS_MNEMONIC_VFMADD213SD:
                case ZYDIS_MNEMONIC_VFMADD231SD:
                    kind = FmaKind::Add;
                    scalar = true;
                    scalarDouble = true;
                    break;

                case ZYDIS_MNEMONIC_VFMSUB132PS:
                case ZYDIS_MNEMONIC_VFMSUB213PS:
                case ZYDIS_MNEMONIC_VFMSUB231PS:
                    kind = FmaKind::Sub;
                    break;
                case ZYDIS_MNEMONIC_VFMSUB132PD:
                case ZYDIS_MNEMONIC_VFMSUB213PD:
                case ZYDIS_MNEMONIC_VFMSUB231PD:
                    kind = FmaKind::Sub;
                    packedDouble = true;
                    break;
                case ZYDIS_MNEMONIC_VFMSUB132SS:
                case ZYDIS_MNEMONIC_VFMSUB213SS:
                case ZYDIS_MNEMONIC_VFMSUB231SS:
                    kind = FmaKind::Sub;
                    scalar = true;
                    break;
                case ZYDIS_MNEMONIC_VFMSUB132SD:
                case ZYDIS_MNEMONIC_VFMSUB213SD:
                case ZYDIS_MNEMONIC_VFMSUB231SD:
                    kind = FmaKind::Sub;
                    scalar = true;
                    scalarDouble = true;
                    break;
                case ZYDIS_MNEMONIC_VFNMADD132PS:
                case ZYDIS_MNEMONIC_VFNMADD213PS:
                case ZYDIS_MNEMONIC_VFNMADD231PS:
                    kind = FmaKind::NegAdd;
                    break;
                case ZYDIS_MNEMONIC_VFNMADD132PD:
                case ZYDIS_MNEMONIC_VFNMADD213PD:
                case ZYDIS_MNEMONIC_VFNMADD231PD:
                    kind = FmaKind::NegAdd;
                    packedDouble = true;
                    break;
                case ZYDIS_MNEMONIC_VFNMADD132SS:
                case ZYDIS_MNEMONIC_VFNMADD213SS:
                case ZYDIS_MNEMONIC_VFNMADD231SS:
                    kind = FmaKind::NegAdd;
                    scalar = true;
                    break;
                case ZYDIS_MNEMONIC_VFNMADD132SD:
                case ZYDIS_MNEMONIC_VFNMADD213SD:
                case ZYDIS_MNEMONIC_VFNMADD231SD:
                    kind = FmaKind::NegAdd;
                    scalar = true;
                    scalarDouble = true;
                    break;
                case ZYDIS_MNEMONIC_VFNMSUB132PS:
                case ZYDIS_MNEMONIC_VFNMSUB213PS:
                case ZYDIS_MNEMONIC_VFNMSUB231PS:
                    kind = FmaKind::NegSub;
                    break;
                case ZYDIS_MNEMONIC_VFNMSUB132PD:
                case ZYDIS_MNEMONIC_VFNMSUB213PD:
                case ZYDIS_MNEMONIC_VFNMSUB231PD:
                    kind = FmaKind::NegSub;
                    packedDouble = true;
                    break;
                case ZYDIS_MNEMONIC_VFNMSUB132SS:
                case ZYDIS_MNEMONIC_VFNMSUB213SS:
                case ZYDIS_MNEMONIC_VFNMSUB231SS:
                    kind = FmaKind::NegSub;
                    scalar = true;
                    break;
                case ZYDIS_MNEMONIC_VFNMSUB132SD:
                case ZYDIS_MNEMONIC_VFNMSUB213SD:
                case ZYDIS_MNEMONIC_VFNMSUB231SD:
                    kind = FmaKind::NegSub;
                    scalar = true;
                    scalarDouble = true;
                    break;
                default:
                    isFma = false;
                    break;
            }
            if (isFma) {
                const bool y = isYmm(0);
                const size_t vectorBytes = scalar ? 16U : (y ? 32U : 16U);
                const size_t elementBytes = (packedDouble || scalarDouble) ? 8U : 4U;
                const size_t lanes = scalar ? 1U : vectorBytes / elementBytes;
                uint8_t dest[32] = {};
                uint8_t src1[32] = {};
                uint8_t src2[32] = {};
                uint8_t out[32] = {};
                auto loadFmaOperand = [&](int index, uint8_t* value, size_t readBytes) -> bool {
                    memset(value, 0, 32);
                    const int xi = regIdx(index);
                    if (xi >= 0) {
                        memcpy(value, cpu_.xmm[xi], 16);
                        if (vectorBytes == 32U) memcpy(value + 16, cpu_.ymmHi[xi], 16);
                        return true;
                    }
                    Loc location;
                    if (!locate(ops[index], location) || location.kind != Loc::Kind::Mem)
                        return false;
                    if (!readMem(location.addr, value, readBytes)) {
                        memFault(location.addr);
                        return false;
                    }
                    return true;
                };
                if (!loadFmaOperand(0, dest, vectorBytes) ||
                    !loadFmaOperand(1, src1, vectorBytes) ||
                    !loadFmaOperand(2, src2, scalar ? elementBytes : vectorBytes))
                    return Flow::Fail;
                if (scalar) memcpy(out, src1, 16);

                const bool form132 =
                    m == ZYDIS_MNEMONIC_VFMADD132PS || m == ZYDIS_MNEMONIC_VFMADD132PD ||
                    m == ZYDIS_MNEMONIC_VFMSUB132PS || m == ZYDIS_MNEMONIC_VFMSUB132PD ||
                    m == ZYDIS_MNEMONIC_VFNMADD132PS || m == ZYDIS_MNEMONIC_VFNMADD132PD ||
                    m == ZYDIS_MNEMONIC_VFNMSUB132PS || m == ZYDIS_MNEMONIC_VFNMSUB132PD ||
                    m == ZYDIS_MNEMONIC_VFMADD132SS || m == ZYDIS_MNEMONIC_VFMADD132SD ||
                    m == ZYDIS_MNEMONIC_VFMSUB132SS || m == ZYDIS_MNEMONIC_VFMSUB132SD ||
                    m == ZYDIS_MNEMONIC_VFNMADD132SS || m == ZYDIS_MNEMONIC_VFNMADD132SD ||
                    m == ZYDIS_MNEMONIC_VFNMSUB132SS || m == ZYDIS_MNEMONIC_VFNMSUB132SD;
                const bool form213 =
                    m == ZYDIS_MNEMONIC_VFMADD213PS || m == ZYDIS_MNEMONIC_VFMADD213PD ||
                    m == ZYDIS_MNEMONIC_VFMSUB213PS || m == ZYDIS_MNEMONIC_VFMSUB213PD ||
                    m == ZYDIS_MNEMONIC_VFNMADD213PS || m == ZYDIS_MNEMONIC_VFNMADD213PD ||
                    m == ZYDIS_MNEMONIC_VFNMSUB213PS || m == ZYDIS_MNEMONIC_VFNMSUB213PD ||
                    m == ZYDIS_MNEMONIC_VFMADD213SS || m == ZYDIS_MNEMONIC_VFMADD213SD ||
                    m == ZYDIS_MNEMONIC_VFMSUB213SS || m == ZYDIS_MNEMONIC_VFMSUB213SD ||
                    m == ZYDIS_MNEMONIC_VFNMADD213SS || m == ZYDIS_MNEMONIC_VFNMADD213SD ||
                    m == ZYDIS_MNEMONIC_VFNMSUB213SS || m == ZYDIS_MNEMONIC_VFNMSUB213SD;

                for (size_t lane = 0; lane < lanes; ++lane) {
                    const size_t offset = lane * elementBytes;
                    if (packedDouble || scalarDouble) {
                        double d = 0.0, s1 = 0.0, s2 = 0.0;
                        memcpy(&d, dest + offset, sizeof(d));
                        memcpy(&s1, src1 + offset, sizeof(s1));
                        memcpy(&s2, src2 + offset, sizeof(s2));
                        double a = 0.0, b = 0.0, c = 0.0;
                        if (form132) { a = d; b = s2; c = s1; }
                        else if (form213) { a = s1; b = d; c = s2; }
                        else { a = s1; b = s2; c = d; }
                        if (kind == FmaKind::NegAdd || kind == FmaKind::NegSub) a = -a;
                        if (kind == FmaKind::Sub || kind == FmaKind::NegSub) c = -c;
                        const double result = std::fma(a, b, c);
                        memcpy(out + offset, &result, sizeof(result));
                    } else {
                        float d = 0.0f, s1 = 0.0f, s2 = 0.0f;
                        memcpy(&d, dest + offset, sizeof(d));
                        memcpy(&s1, src1 + offset, sizeof(s1));
                        memcpy(&s2, src2 + offset, sizeof(s2));
                        float a = 0.0f, b = 0.0f, c = 0.0f;
                        if (form132) { a = d; b = s2; c = s1; }
                        else if (form213) { a = s1; b = d; c = s2; }
                        else { a = s1; b = s2; c = d; }
                        if (kind == FmaKind::NegAdd || kind == FmaKind::NegSub) a = -a;
                        if (kind == FmaKind::Sub || kind == FmaKind::NegSub) c = -c;
                        const float result = std::fma(a, b, c);
                        memcpy(out + offset, &result, sizeof(result));
                    }
                }
                if (!storeV(0, out, !y)) return Flow::Fail;
                return Flow::Next;
            }
        }

        // B7.4b1 F16C packed-half <-> single-precision conversions.
        if (m == ZYDIS_MNEMONIC_VCVTPH2PS || m == ZYDIS_MNEMONIC_VCVTPS2PH ||
            m == ZYDIS_MNEMONIC_VCVTPH2PD || m == ZYDIS_MNEMONIC_VCVTPD2PH) {
            auto loadVectorBytes = [&](int index, uint8_t* value, size_t bytes) -> bool {
                memset(value, 0, 32);
                const int xi = regIdx(index);
                if (xi >= 0) {
                    const size_t lowBytes = bytes < 16U ? bytes : 16U;
                    memcpy(value, cpu_.xmm[xi], lowBytes);
                    if (bytes > 16U) memcpy(value + 16, cpu_.ymmHi[xi], bytes - 16U);
                    return true;
                }
                Loc location;
                if (!locate(ops[index], location) || location.kind != Loc::Kind::Mem)
                    return false;
                if (!readMem(location.addr, value, bytes)) {
                    memFault(location.addr);
                    return false;
                }
                return true;
            };
            auto storeVectorBytes = [&](int index, const uint8_t* value, size_t bytes) -> bool {
                const int xi = regIdx(index);
                if (xi >= 0) {
                    memset(cpu_.xmm[xi], 0, 16);
                    memset(cpu_.ymmHi[xi], 0, 16);
                    const size_t lowBytes = bytes < 16U ? bytes : 16U;
                    memcpy(cpu_.xmm[xi], value, lowBytes);
                    if (bytes > 16U) memcpy(cpu_.ymmHi[xi], value + 16, bytes - 16U);
                    return true;
                }
                Loc location;
                if (!locate(ops[index], location) || location.kind != Loc::Kind::Mem)
                    return false;
                if (!writeMem(location.addr, value, bytes)) {
                    memFault(location.addr);
                    return false;
                }
                return true;
            };
            uint8_t input[32] = {};
            uint8_t output[32] = {};
            if (m == ZYDIS_MNEMONIC_VCVTPH2PS) {
                const size_t outputBytes = isYmm(0) ? 32U : 16U;
                const size_t lanes = outputBytes / sizeof(float);
                const size_t inputBytes = lanes * sizeof(uint16_t);
                if (!loadVectorBytes(1, input, inputBytes)) return Flow::Fail;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    uint16_t half = 0;
                    memcpy(&half, input + lane * sizeof(half), sizeof(half));
                    const float value = halfToFloat(half);
                    memcpy(output + lane * sizeof(value), &value, sizeof(value));
                }
                if (!storeVectorBytes(0, output, outputBytes)) return Flow::Fail;
            } else if (m == ZYDIS_MNEMONIC_VCVTPH2PD) {
                const size_t outputBytes = isYmm(0) ? 32U : 16U;
                const size_t lanes = outputBytes / sizeof(double);
                const size_t inputBytes = lanes * sizeof(uint16_t);
                if (!loadVectorBytes(1, input, inputBytes)) return Flow::Fail;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    uint16_t half = 0;
                    memcpy(&half, input + lane * sizeof(half), sizeof(half));
                    const double value = static_cast<double>(halfToFloat(half));
                    memcpy(output + lane * sizeof(value), &value, sizeof(value));
                }
                if (!storeVectorBytes(0, output, outputBytes)) return Flow::Fail;
            } else {
                const bool fromDouble = (m == ZYDIS_MNEMONIC_VCVTPD2PH);
                const size_t inputBytes = ops[1].size / 8U;
                const size_t elementBytes = fromDouble ? sizeof(double) : sizeof(float);
                if (inputBytes != 16U && inputBytes != 32U) return Flow::Fail;
                const size_t lanes = inputBytes / elementBytes;
                const size_t outputBytes = lanes * sizeof(uint16_t);
                if (ops[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return Flow::Fail;
                const uint8_t immediate = static_cast<uint8_t>(ops[2].imm.value.u);
                const unsigned roundingMode = (immediate & 4U) != 0
                    ? ((cpu_.mxcsr >> 13U) & 3U)
                    : (immediate & 3U);
                if (!loadVectorBytes(1, input, inputBytes)) return Flow::Fail;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    uint16_t half = 0;
                    if (fromDouble) {
                        double value = 0.0;
                        memcpy(&value, input + lane * sizeof(value), sizeof(value));
                        half = doubleToHalf(value, roundingMode);
                    } else {
                        float value = 0.0f;
                        memcpy(&value, input + lane * sizeof(value), sizeof(value));
                        half = floatToHalf(value, roundingMode);
                    }
                    memcpy(output + lane * sizeof(half), &half, sizeof(half));
                }
                if (!storeVectorBytes(0, output, outputBytes)) return Flow::Fail;
            }
            return Flow::Next;
        }

        // VPSHUFB: shuffle bytes from src1 using indices in src2.
        if (m == ZYDIS_MNEMONIC_VPSHUFB) {
            uint8_t a[32];
            uint8_t b[32];
            if (!loadV(1, a)) return Flow::Fail;
            if (!loadV(2, b)) return Flow::Fail;
            const bool y = isYmm(0);
            const int total = y ? 32 : 16;
            uint8_t out[32];
            for (int j = 0; j < total; ++j) {
                const uint8_t idx = b[j] & 0x0Fu;
                const int laneBase = j & ~15;
                if (b[j] & 0x80u) out[j] = 0;
                else out[j] = a[laneBase + idx];
            }
            if (!storeV(0, out, !y)) return Flow::Fail;
            return Flow::Next;
        }
        // Variable shifts: VPSLLVW/D/Q, VPSRLVW/D/Q, VPSRAVW/D.
        if (m == ZYDIS_MNEMONIC_VPSLLVW || m == ZYDIS_MNEMONIC_VPSLLVD ||
            m == ZYDIS_MNEMONIC_VPSLLVQ || m == ZYDIS_MNEMONIC_VPSRLVW ||
            m == ZYDIS_MNEMONIC_VPSRLVD || m == ZYDIS_MNEMONIC_VPSRLVQ ||
            m == ZYDIS_MNEMONIC_VPSRAVW || m == ZYDIS_MNEMONIC_VPSRAVD) {
            int esz = 2;
            if (m == ZYDIS_MNEMONIC_VPSLLVD || m == ZYDIS_MNEMONIC_VPSRLVD ||
                m == ZYDIS_MNEMONIC_VPSRAVD) esz = 4;
            else if (m == ZYDIS_MNEMONIC_VPSLLVQ || m == ZYDIS_MNEMONIC_VPSRLVQ) esz = 8;
            bool isSll = m == ZYDIS_MNEMONIC_VPSLLVW || m == ZYDIS_MNEMONIC_VPSLLVD || m == ZYDIS_MNEMONIC_VPSLLVQ;
            bool isSrl = m == ZYDIS_MNEMONIC_VPSRLVW || m == ZYDIS_MNEMONIC_VPSRLVD || m == ZYDIS_MNEMONIC_VPSRLVQ;
            uint8_t a[32];
            uint8_t b[32];
            if (!loadV(1, a)) return Flow::Fail;
            if (!loadV(2, b)) return Flow::Fail;
            const bool y = isYmm(0);
            const int total = y ? 32 : 16;
            uint8_t out[32];
            memcpy(out, a, total);
            const int lanes = total / esz;
            for (int j = 0; j < lanes; ++j) {
                const int off = j * esz;
                if (esz == 2) {
                    uint16_t av = 0;
                    uint16_t bv = 0;
                    memcpy(&av, a + off, 2);
                    memcpy(&bv, b + off, 2);
                    uint16_t r = 0;
                    if (isSll) r = static_cast<uint16_t>(bv >= 16 ? 0 : (av << bv));
                    else if (isSrl) r = static_cast<uint16_t>(bv >= 16 ? 0 : (av >> bv));
                    else r = static_cast<uint16_t>(bv >= 16 ? (static_cast<int16_t>(av) < 0 ? -1 : 0)
                                                               : (static_cast<int16_t>(av) >> bv));
                    memcpy(out + off, &r, 2);
                } else if (esz == 4) {
                    uint32_t av = 0;
                    uint32_t bv = 0;
                    memcpy(&av, a + off, 4);
                    memcpy(&bv, b + off, 4);
                    uint32_t r = 0;
                    if (isSll) r = bv >= 32 ? 0 : (av << bv);
                    else if (isSrl) r = bv >= 32 ? 0 : (av >> bv);
                    else r = bv >= 32 ? (static_cast<int32_t>(av) < 0 ? -1 : 0)
                                      : (static_cast<int32_t>(av) >> bv);
                    memcpy(out + off, &r, 4);
                } else {
                    uint64_t av = 0;
                    uint64_t bv = 0;
                    memcpy(&av, a + off, 8);
                    memcpy(&bv, b + off, 8);
                    uint64_t r = 0;
                    if (isSll) r = bv >= 64 ? 0 : (av << bv);
                    else if (isSrl) r = bv >= 64 ? 0 : (av >> bv);
                    else r = bv >= 64 ? (static_cast<int64_t>(av) < 0 ? -1 : 0)
                                      : (static_cast<int64_t>(av) >> bv);
                    memcpy(out + off, &r, 8);
                }
            }
            if (!storeV(0, out, !y)) return Flow::Fail;
            return Flow::Next;
        }
        // VPERMD is VPERMD dst, idx(vvvv), data(rm): the indices are in the
        // second operand, not the third.
        if (m == ZYDIS_MNEMONIC_VPERMD) {
            uint8_t a[32];
            uint8_t b[32];
            if (!loadV(2, a)) return Flow::Fail;
            if (!loadV(1, b)) return Flow::Fail;
            const bool y = isYmm(0);
            const int total = y ? 32 : 16;
            const int esz = 4;
            uint8_t out[32];
            for (int j = 0; j < total; j += esz) {
                uint32_t idx = 0;
                memcpy(&idx, b + j, 4);
                idx &= static_cast<uint32_t>((total / esz) - 1);
                memcpy(out + j, a + idx * esz, esz);
            }
            if (!storeV(0, out, !y)) return Flow::Fail;
            return Flow::Next;
        }
        // VPERMPS is VPERMPS dst, idx(vvvv), data(rm), like VPERMD.
        if (m == ZYDIS_MNEMONIC_VPERMPS) {
            uint8_t a[32];
            uint8_t b[32];
            if (!loadV(2, a)) return Flow::Fail;
            if (!loadV(1, b)) return Flow::Fail;
            const bool y = isYmm(0);
            const int total = y ? 32 : 16;
            const int esz = 4;
            uint8_t out[32];
            for (int j = 0; j < total; j += esz) {
                uint32_t idx = 0;
                memcpy(&idx, b + j, 4);
                idx &= static_cast<uint32_t>((total / esz) - 1);
                memcpy(out + j, a + idx * esz, esz);
            }
            if (!storeV(0, out, !y)) return Flow::Fail;
            return Flow::Next;
        }
        // VPERM2I128: permute 128-bit lanes from src1 and src2.
        if (m == ZYDIS_MNEMONIC_VPERM2I128) {
            uint8_t a[32];
            uint8_t b[32];
            if (!loadV(1, a)) return Flow::Fail;
            if (!loadV(2, b)) return Flow::Fail;
            const bool y = isYmm(0);
            if (!y) {  // 128-bit: only one lane, just copy
                if (!storeV(0, a, true)) return Flow::Fail;
                return Flow::Next;
            }
            // For 256-bit, we need the immediate byte (ops[3]?).
            // Zydis encodes VPERM2I128 as imm8 in operand 3.
            uint8_t imm = 0;
            if (cur_.info.operand_count_visible > 3 && ops[3].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                imm = static_cast<uint8_t>(ops[3].imm.value.u);
            }
            uint8_t out[32];
            auto selectLane = [&](uint8_t selector, uint8_t zeroBit, int dstOff) {
                if ((imm & zeroBit) != 0) {
                    memset(out + dstOff, 0, 16);
                    return;
                }
                switch (selector & 0x3U) {
                    case 0: memcpy(out + dstOff, a, 16); break;
                    case 1: memcpy(out + dstOff, a + 16, 16); break;
                    case 2: memcpy(out + dstOff, b, 16); break;
                    default: memcpy(out + dstOff, b + 16, 16); break;
                }
            };
            selectLane(imm & 0x3U, 0x08U, 0);
            selectLane((imm >> 4U) & 0x3U, 0x80U, 16);
            if (!storeV(0, out, false)) return Flow::Fail;
            return Flow::Next;
        }
        // VBROADCASTSS/SD accept an XMM or scalar-memory source; I128 is memory-only.
        if (m == ZYDIS_MNEMONIC_VBROADCASTSS || m == ZYDIS_MNEMONIC_VBROADCASTSD ||
            m == ZYDIS_MNEMONIC_VBROADCASTI128) {
            const bool y = isYmm(0);
            const int total = y ? 32 : 16;
            uint8_t scalar[16] = {};
            const size_t scalarBytes = m == ZYDIS_MNEMONIC_VBROADCASTSS ? 4U :
                                       m == ZYDIS_MNEMONIC_VBROADCASTSD ? 8U : 16U;
            const int sourceRegister = regIdx(1);
            if (sourceRegister >= 0 && scalarBytes < 16U) {
                memcpy(scalar, cpu_.xmm[sourceRegister], scalarBytes);
            } else {
                Loc location;
                if (!locate(ops[1], location) || location.kind != Loc::Kind::Mem)
                    return Flow::Fail;
                if (!readMem(location.addr, scalar, scalarBytes)) {
                    memFault(location.addr);
                    return Flow::Fail;
                }
            }
            uint8_t out[32] = {};
            for (int offset = 0; offset < total; offset += static_cast<int>(scalarBytes))
                memcpy(out + offset, scalar, scalarBytes);
            if (!storeV(0, out, !y)) return Flow::Fail;
            return Flow::Next;
        }
        // VGATHERDPS/QPS/DPD/QPD: VSIB gather with signed vector indices.
        if (m == ZYDIS_MNEMONIC_VGATHERDPS || m == ZYDIS_MNEMONIC_VGATHERQPS ||
            m == ZYDIS_MNEMONIC_VGATHERDPD || m == ZYDIS_MNEMONIC_VGATHERQPD) {
            if (ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
                ops[1].type != ZYDIS_OPERAND_TYPE_MEMORY ||
                ops[2].type != ZYDIS_OPERAND_TYPE_REGISTER)
                return Flow::Fail;
            const int destinationRegister = regIdx(0);
            const int maskRegister = regIdx(2);
            const ZydisRegister indexRegister = ops[1].mem.index;
            int indexRegisterIndex = -1;
            bool indexIsYmm = false;
            if (indexRegister >= ZYDIS_REGISTER_XMM0 &&
                indexRegister <= ZYDIS_REGISTER_XMM15) {
                indexRegisterIndex = static_cast<int>(indexRegister - ZYDIS_REGISTER_XMM0);
            } else if (indexRegister >= ZYDIS_REGISTER_YMM0 &&
                       indexRegister <= ZYDIS_REGISTER_YMM15) {
                indexRegisterIndex = static_cast<int>(indexRegister - ZYDIS_REGISTER_YMM0);
                indexIsYmm = true;
            }
            if (destinationRegister < 0 || maskRegister < 0 ||
                indexRegisterIndex < 0 ||
                destinationRegister == maskRegister ||
                destinationRegister == indexRegisterIndex ||
                maskRegister == indexRegisterIndex)
                return Flow::Fail;

            const bool destinationIsYmm = isYmm(0);
            const bool maskIsYmm = isYmm(2);
            const bool dataIsDouble = m == ZYDIS_MNEMONIC_VGATHERDPD ||
                                      m == ZYDIS_MNEMONIC_VGATHERQPD;
            const bool indexIsQword = m == ZYDIS_MNEMONIC_VGATHERQPS ||
                                      m == ZYDIS_MNEMONIC_VGATHERQPD;
            const size_t dataBytes = dataIsDouble ? 8U : 4U;
            const size_t indexBytes = indexIsQword ? 8U : 4U;
            const size_t vectorBytes = destinationIsYmm ? 32U : 16U;
            const size_t indexVectorBytes = indexIsYmm ? 32U : 16U;
            const size_t lanes = vectorBytes / dataBytes;
            if (lanes * indexBytes > indexVectorBytes) return Flow::Fail;

            uint8_t destination[32] = {};
            uint8_t mask[32] = {};
            uint8_t indices[32] = {};
            if (!loadV(0, destination) || !loadV(2, mask)) return Flow::Fail;
            memcpy(indices, cpu_.xmm[indexRegisterIndex], 16);
            if (indexIsYmm)
                memcpy(indices + 16, cpu_.ymmHi[indexRegisterIndex], 16);

            const auto& memoryOperand = ops[1].mem;
            uint64_t baseAddress = 0;
            if (memoryOperand.base == ZYDIS_REGISTER_RIP ||
                memoryOperand.base == ZYDIS_REGISTER_EIP) {
                baseAddress = next_;
            } else if (memoryOperand.base != ZYDIS_REGISTER_NONE) {
                if (!readReg(memoryOperand.base, baseAddress)) return Flow::Fail;
            }
            if (memoryOperand.disp.has_displacement)
                baseAddress += static_cast<uint64_t>(memoryOperand.disp.value);

            for (size_t lane = 0; lane < lanes; ++lane) {
                const size_t dataOffset = lane * dataBytes;
                if ((mask[dataOffset + dataBytes - 1U] & 0x80U) == 0)
                    continue;

                int64_t signedIndex = 0;
                const size_t indexOffset = lane * indexBytes;
                if (indexIsQword) {
                    memcpy(&signedIndex, indices + indexOffset, sizeof(signedIndex));
                } else {
                    int32_t index32 = 0;
                    memcpy(&index32, indices + indexOffset, sizeof(index32));
                    signedIndex = index32;
                }
                const uint64_t scaledIndex =
                    static_cast<uint64_t>(signedIndex) *
                    static_cast<uint64_t>(memoryOperand.scale);
                uint64_t address = baseAddress + scaledIndex;
                if (cur_.info.address_width == 32) address &= 0xFFFFFFFFULL;
                else if (cur_.info.address_width == 16) address &= 0xFFFFULL;
                if (memoryOperand.segment == ZYDIS_REGISTER_FS)
                    address += cpu_.fsBase;
                else if (memoryOperand.segment == ZYDIS_REGISTER_GS)
                    address += cpu_.gsBase;

                uint8_t element[8] = {};
                if (!readMem(address, element, dataBytes)) {
                    memFault(address);
                    return Flow::Fail;
                }
                memcpy(destination + dataOffset, element, dataBytes);
                memset(mask + dataOffset, 0, dataBytes);
                if (!storeV(0, destination, !destinationIsYmm) ||
                    !storeV(2, mask, !maskIsYmm))
                    return Flow::Fail;
            }
            if (!storeV(0, destination, !destinationIsYmm) ||
                !storeV(2, mask, !maskIsYmm))
                return Flow::Fail;
            return Flow::Next;
        }

        // VMASKMOVPS/PD: inactive load lanes become zero; inactive store lanes
        // do not touch memory. Only active elements are individually accessed.
        if (m == ZYDIS_MNEMONIC_VMASKMOVPS || m == ZYDIS_MNEMONIC_VMASKMOVPD) {
            const bool isDouble = m == ZYDIS_MNEMONIC_VMASKMOVPD;
            const size_t elementBytes = isDouble ? 8U : 4U;
            const bool loadForm = ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER;
            const int vectorOperand = loadForm ? 0 : 1;
            const int maskOperand = loadForm ? 1 : 2;
            const int memoryOperand = loadForm ? 2 : 0;
            const bool y = isYmm(vectorOperand);
            const size_t vectorBytes = y ? 32U : 16U;
            const size_t lanes = vectorBytes / elementBytes;
            uint8_t mask[32] = {};
            uint8_t data[32] = {};
            uint8_t output[32] = {};
            if (!loadV(maskOperand, mask)) return Flow::Fail;

            Loc memory;
            if (!locate(ops[memoryOperand], memory) ||
                memory.kind != Loc::Kind::Mem)
                return Flow::Fail;

            if (loadForm) {
                for (size_t lane = 0; lane < lanes; ++lane) {
                    const size_t offset = lane * elementBytes;
                    const bool active = (mask[offset + elementBytes - 1U] & 0x80U) != 0;
                    if (!active) continue;
                    const uint64_t address = memory.addr + offset;
                    if (!readMem(address, output + offset, elementBytes)) {
                        memFault(address);
                        return Flow::Fail;
                    }
                }
                if (!storeV(0, output, !y)) return Flow::Fail;
            } else {
                if (!loadV(1, data)) return Flow::Fail;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    const size_t offset = lane * elementBytes;
                    const bool active = (mask[offset + elementBytes - 1U] & 0x80U) != 0;
                    if (!active) continue;
                    const uint64_t address = memory.addr + offset;
                    if (!writeMem(address, data + offset, elementBytes)) {
                        memFault(address);
                        return Flow::Fail;
                    }
                }
            }
            return Flow::Next;
        }
    }
    // S29: kX64VexMnemonicTable must only list mnemonics with a handler above.
    // If one reaches here, the table and the executor have drifted apart.
    if (const char* vexName = ZydisMnemonicGetString(m);
        vexName != nullptr && rottr::x64VexMnemonicSupported(vexName)) {
        char line[128];
        std::snprintf(line, sizeof(line),
                      "S29: VEX table claims %s but execVex has no handler", vexName);
        logBootReport(line);
    }
    return Flow::Fail;
}

Executor::Flow Executor::execX87() {
    const ZydisMnemonic m = cur_.info.mnemonic;
    const ZydisDecodedOperand* ops = cur_.operands;
    auto top = [&]() -> unsigned { return (cpu_.fsw >> 11) & 7u; };
    auto setTop = [&](unsigned t) {
        cpu_.fsw = static_cast<uint16_t>((cpu_.fsw & ~0x3800u) | ((t & 7u) << 11));
    };
    auto stIdx = [&](unsigned i) -> unsigned { return (top() + i) & 7u; };
    auto loadExt = [&](unsigned idx, extFloat80_t& v) {
        const uint8_t* p = cpu_.st[idx];
        v.signExp = static_cast<uint16_t>(p[8] | (p[9] << 8));
        uint64_t sig = 0;
        for (int i = 7; i >= 0; --i) sig = (sig << 8) | p[i];
        v.signif = sig;
    };
    auto tagForExt = [&](const extFloat80_t& v) -> uint16_t {
        const uint16_t exponent = static_cast<uint16_t>(v.signExp & 0x7FFFU);
        if (exponent == 0 && v.signif == 0) return 1;
        if (exponent == 0 || exponent == 0x7FFFU ||
            (v.signif & 0x8000000000000000ULL) == 0) return 2;
        return 0;
    };
    auto setTag = [&](unsigned idx, uint16_t tag) {
        const unsigned shift = (idx & 7U) * 2U;
        cpu_.ftw = static_cast<uint16_t>((cpu_.ftw & ~(3U << shift)) |
                                         ((tag & 3U) << shift));
    };
    auto storeExt = [&](unsigned idx, const extFloat80_t& v) {
        uint8_t* p = cpu_.st[idx];
        uint64_t sig = v.signif;
        for (int i = 0; i < 8; ++i) { p[i] = static_cast<uint8_t>(sig & 0xFFu); sig >>= 8; }
        p[8] = static_cast<uint8_t>(v.signExp & 0xFFu);
        p[9] = static_cast<uint8_t>((v.signExp >> 8) & 0xFFu);
        setTag(idx, tagForExt(v));
    };
    auto push = [&](const extFloat80_t& v) {
        const unsigned t = (top() - 1u) & 7u;
        storeExt(t, v);
        setTop(t);
    };
    auto pop = [&]() {
        setTag(top(), 3);
        setTop((top() + 1u) & 7u);
    };
    auto roundMode = [&]() -> int {
        switch ((cpu_.fcw >> 10) & 3u) {
            case 1: return softfloat_round_min;
            case 2: return softfloat_round_max;
            case 3: return softfloat_round_minMag;
            default: return softfloat_round_near_even;
        }
    };
    auto ext80Exponent = [&](const extFloat80_t& value) -> int {
        const uint16_t exponent = static_cast<uint16_t>(value.signExp & 0x7FFFU);
        if (exponent == 0x7FFFU) return 16384;
        if (exponent != 0) return static_cast<int>(exponent) - 16383;
        if (value.signif == 0) return -20000;
        uint64_t significand = value.signif;
        int shift = 0;
        while ((significand & 0x8000000000000000ULL) == 0) {
            significand <<= 1U;
            ++shift;
        }
        return -16382 - shift;
    };
    auto ext80ScalePowerOfTwo = [&](const extFloat80_t& value, int amount) -> extFloat80_t {
        extFloat80_t result = value;
        const uint16_t sign = static_cast<uint16_t>(value.signExp & 0x8000U);
        const uint16_t exponent = static_cast<uint16_t>(value.signExp & 0x7FFFU);
        if (exponent == 0x7FFFU || (exponent == 0 && value.signif == 0)) return result;
        uint64_t significand = value.signif;
        int unbiased = 0;
        if (exponent == 0) {
            int shift = 0;
            while ((significand & 0x8000000000000000ULL) == 0) {
                significand <<= 1U;
                ++shift;
            }
            unbiased = -16382 - shift;
        } else {
            unbiased = static_cast<int>(exponent) - 16383;
        }
        const int scaledExponent = unbiased + amount;
        result.signif = significand;
        if (scaledExponent > 16383) {
            result.signExp = static_cast<uint16_t>(sign | 0x7FFFU);
            result.signif = 0x8000000000000000ULL;
        } else if (scaledExponent >= -16382) {
            result.signExp = static_cast<uint16_t>(sign | (scaledExponent + 16383));
        } else {
            const unsigned shift = static_cast<unsigned>(-16382 - scaledExponent);
            result.signExp = sign;
            result.signif = shift >= 64U ? 0 : (significand >> shift);
        }
        return result;
    };
    auto ext80IntegerLow3 = [&](const extFloat80_t& value) -> uint8_t {
        const int exponent = ext80Exponent(value);
        if ((value.signExp & 0x7FFFU) == 0x7FFFU ||
            exponent < 0 || exponent == -20000 || value.signif == 0) return 0;
        uint8_t bits = 0;
        if (exponent < 63)
            bits = static_cast<uint8_t>((value.signif >> (63 - exponent)) & 7U);
        else if (exponent == 63)
            bits = static_cast<uint8_t>(value.signif & 7U);
        else
            bits = static_cast<uint8_t>((value.signif << (exponent - 63)) & 7U);
        if ((value.signExp & 0x8000U) != 0) bits = static_cast<uint8_t>((0U - bits) & 7U);
        return bits;
    };
    auto ext80TruncateScale = [&](const extFloat80_t& value) -> int {
        const int exponent = ext80Exponent(value);
        if (exponent < 0 || exponent == -20000) return 0;
        if (exponent > 15) return (value.signExp & 0x8000U) != 0 ? -20000 : 20000;
        const uint64_t magnitude = value.signif >> (63 - exponent);
        const int bounded = magnitude > 20000U ? 20000 : static_cast<int>(magnitude);
        return (value.signExp & 0x8000U) != 0 ? -bounded : bounded;
    };
    auto ext80RemainderTowardZero = [&](const extFloat80_t& dividend,
                                         const extFloat80_t& divisor,
                                         const extFloat80_t& quotientTowardZero) -> extFloat80_t {
        const extFloat80_t quotientNearest = extF80_roundToInt(
            extF80_div(dividend, divisor), softfloat_round_near_even, false);
        extFloat80_t remainder = extF80_rem(dividend, divisor);
        if (extF80_lt(quotientTowardZero, quotientNearest))
            remainder = extF80_add(remainder, divisor);
        else if (extF80_lt(quotientNearest, quotientTowardZero))
            remainder = extF80_sub(remainder, divisor);
        return remainder;
    };

    auto isX87 = [&]() -> bool {
        switch (m) {
            case ZYDIS_MNEMONIC_FLD: case ZYDIS_MNEMONIC_FILD:
            case ZYDIS_MNEMONIC_FST: case ZYDIS_MNEMONIC_FSTP:
            case ZYDIS_MNEMONIC_FIST: case ZYDIS_MNEMONIC_FISTP:
            case ZYDIS_MNEMONIC_FADD: case ZYDIS_MNEMONIC_FADDP:
            case ZYDIS_MNEMONIC_FSUB: case ZYDIS_MNEMONIC_FSUBP:
            case ZYDIS_MNEMONIC_FMUL: case ZYDIS_MNEMONIC_FMULP:
            case ZYDIS_MNEMONIC_FDIV: case ZYDIS_MNEMONIC_FDIVP:
            case ZYDIS_MNEMONIC_FCHS: case ZYDIS_MNEMONIC_FABS:
            case ZYDIS_MNEMONIC_FSQRT: case ZYDIS_MNEMONIC_FXCH:
            case ZYDIS_MNEMONIC_FUCOMP: case ZYDIS_MNEMONIC_FUCOMPP:
            case ZYDIS_MNEMONIC_FCOMI: case ZYDIS_MNEMONIC_FUCOMI:
            case ZYDIS_MNEMONIC_FNSTCW: case ZYDIS_MNEMONIC_FNSTSW:
            case ZYDIS_MNEMONIC_FLDCW: case ZYDIS_MNEMONIC_FWAIT:
            case ZYDIS_MNEMONIC_FNINIT: case ZYDIS_MNEMONIC_FNCLEX:
            case ZYDIS_MNEMONIC_FXSAVE: case ZYDIS_MNEMONIC_FXRSTOR:
            case ZYDIS_MNEMONIC_F2XM1: case ZYDIS_MNEMONIC_FYL2X:
            case ZYDIS_MNEMONIC_FPTAN: case ZYDIS_MNEMONIC_FPATAN:
            case ZYDIS_MNEMONIC_FXTRACT: case ZYDIS_MNEMONIC_FPREM:
            case ZYDIS_MNEMONIC_FPREM1: case ZYDIS_MNEMONIC_FSCALE:
                return true;
            default:
                return false;
        }
    };
    if (!isX87()) return Flow::Fail;
    if (m != ZYDIS_MNEMONIC_FXSAVE && m != ZYDIS_MNEMONIC_FXRSTOR) {
        cpu_.fip = start_;
        cpu_.fop = static_cast<uint16_t>(cur_.info.opcode);
        if (cur_.info.raw.modrm.offset != 0) {
            cpu_.fop = static_cast<uint16_t>((static_cast<uint16_t>(cur_.info.opcode) << 3U) |
                                             cur_.info.raw.modrm.reg);
        }
        for (int i = 0; i < cur_.info.operand_count_visible; ++i) {
            if (ops[i].type != ZYDIS_OPERAND_TYPE_MEMORY) continue;
            Loc dataOperand;
            if (locate(ops[i], dataOperand) && dataOperand.kind == Loc::Kind::Mem)
                cpu_.fdp = dataOperand.addr;
            break;
        }
    }

    // Loads: FLD m80, FILD m16/32/64.
    if (m == ZYDIS_MNEMONIC_FLD) {
        Loc l;
        if (!locate(ops[0], l)) return Flow::Fail;
        if (l.kind != Loc::Kind::Mem) return Flow::Fail;
        uint8_t buf[10];
        if (!readMem(l.addr, buf, 10)) { memFault(l.addr); return Flow::Fail; }
        extFloat80_t v;
        v.signExp = static_cast<uint16_t>(buf[8] | (buf[9] << 8));
        uint64_t sig = 0;
        for (int i = 7; i >= 0; --i) sig = (sig << 8) | buf[i];
        v.signif = sig;
        push(v);
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_FILD) {
        Loc l;
        if (!locate(ops[0], l)) return Flow::Fail;
        uint64_t raw = 0;
        if (!load(l, raw)) return Flow::Fail;
        extFloat80_t v;
        if (l.size >= 8) v = i64_to_extF80(static_cast<int64_t>(raw));
        else if (l.size >= 4) v = i32_to_extF80(static_cast<int32_t>(static_cast<uint32_t>(raw)));
        else v = i32_to_extF80(static_cast<int16_t>(static_cast<uint16_t>(raw)));
        push(v);
        return Flow::Next;
    }
    // Stores: FST/FSTP m80, FIST/FISTP m16/32.
    if (m == ZYDIS_MNEMONIC_FST || m == ZYDIS_MNEMONIC_FSTP) {
        Loc l;
        if (!locate(ops[0], l)) return Flow::Fail;
        if (l.kind != Loc::Kind::Mem) return Flow::Fail;
        extFloat80_t v;
        loadExt(stIdx(0), v);
        uint8_t buf[10];
        uint64_t sig = v.signif;
        for (int i = 0; i < 8; ++i) { buf[i] = static_cast<uint8_t>(sig & 0xFFu); sig >>= 8; }
        buf[8] = static_cast<uint8_t>(v.signExp & 0xFFu);
        buf[9] = static_cast<uint8_t>((v.signExp >> 8) & 0xFFu);
        if (!writeMem(l.addr, buf, 10)) { memFault(l.addr); return Flow::Fail; }
        if (m == ZYDIS_MNEMONIC_FSTP) pop();
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_FIST || m == ZYDIS_MNEMONIC_FISTP) {
        Loc l;
        if (!locate(ops[0], l)) return Flow::Fail;
        extFloat80_t v;
        loadExt(stIdx(0), v);
        const int rm = roundMode();
        uint64_t out = 0;
        if (l.size >= 8) out = static_cast<uint64_t>(extF80_to_i64(v, rm, false));
        else out = static_cast<uint32_t>(extF80_to_i32(v, rm, false));
        if (!store(l, out)) return Flow::Fail;
        if (m == ZYDIS_MNEMONIC_FISTP) pop();
        return Flow::Next;
    }
    // FXCH ST(i).
    if (m == ZYDIS_MNEMONIC_FXCH) {
        unsigned i = 0;
        if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER)
            i = static_cast<unsigned>(ops[0].reg.value - ZYDIS_REGISTER_ST0);
        extFloat80_t a;
        extFloat80_t b;
        loadExt(stIdx(0), a);
        loadExt(stIdx(i), b);
        storeExt(stIdx(0), b);
        storeExt(stIdx(i), a);
        return Flow::Next;
    }
    // Unary: FCHS/FABS/FSQRT.
    if (m == ZYDIS_MNEMONIC_FCHS || m == ZYDIS_MNEMONIC_FABS ||
        m == ZYDIS_MNEMONIC_FSQRT) {
        extFloat80_t v;
        loadExt(stIdx(0), v);
        if (m == ZYDIS_MNEMONIC_FCHS) v.signExp ^= 0x8000u;
        else if (m == ZYDIS_MNEMONIC_FABS) v.signExp &= 0x7FFFu;
        else v = extF80_sqrt(v);
        storeExt(stIdx(0), v);
        return Flow::Next;
    }
    // Binary arithmetic: FADD/FSUB/FMUL/FDIV (ST(0) op ST(i) or mem).
    {
        extFloat80_t (*fn)(extFloat80_t, extFloat80_t) = nullptr;
        bool sub = false;
        bool mul = false;
        bool div = false;
        if (m == ZYDIS_MNEMONIC_FADD || m == ZYDIS_MNEMONIC_FADDP) fn = extF80_add;
        else if (m == ZYDIS_MNEMONIC_FSUB || m == ZYDIS_MNEMONIC_FSUBP) { fn = extF80_sub; sub = true; }
        else if (m == ZYDIS_MNEMONIC_FMUL || m == ZYDIS_MNEMONIC_FMULP) { fn = extF80_mul; mul = true; }
        else if (m == ZYDIS_MNEMONIC_FDIV || m == ZYDIS_MNEMONIC_FDIVP) { fn = extF80_div; div = true; }
        (void)sub; (void)mul; (void)div;
        if (fn != nullptr) {
            extFloat80_t a;
            loadExt(stIdx(0), a);
            extFloat80_t b;
            if (ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const unsigned i = static_cast<unsigned>(ops[1].reg.value - ZYDIS_REGISTER_ST0);
                loadExt(stIdx(i), b);
                // FADDP/FSUBP/... ST(i),ST(0): ST(i)=ST(i) op ST(0); pop.
                const bool popForm = (m == ZYDIS_MNEMONIC_FADDP || m == ZYDIS_MNEMONIC_FSUBP ||
                                      m == ZYDIS_MNEMONIC_FMULP || m == ZYDIS_MNEMONIC_FDIVP);
                if (popForm) {
                    extFloat80_t r = fn(b, a);
                    storeExt(stIdx(i), r);
                    pop();
                } else {
                    extFloat80_t r = fn(a, b);
                    storeExt(stIdx(0), r);
                }
            } else {
                Loc l;
                if (!locate(ops[1], l)) return Flow::Fail;
                if (l.kind != Loc::Kind::Mem) return Flow::Fail;
                uint8_t buf[10];
                if (!readMem(l.addr, buf, 10)) { memFault(l.addr); return Flow::Fail; }
                b.signExp = static_cast<uint16_t>(buf[8] | (buf[9] << 8));
                uint64_t sig = 0;
                for (int i = 7; i >= 0; --i) sig = (sig << 8) | buf[i];
                b.signif = sig;
                extFloat80_t r = fn(a, b);
                storeExt(stIdx(0), r);
            }
            return Flow::Next;
        }
    }
    // B6.3 compares (FUCOMP/FUCOMPP/FCOMI/FUCOMI).
    if (m == ZYDIS_MNEMONIC_FUCOMP || m == ZYDIS_MNEMONIC_FUCOMPP ||
        m == ZYDIS_MNEMONIC_FCOMI || m == ZYDIS_MNEMONIC_FUCOMI) {
        extFloat80_t a;
        extFloat80_t b;
        loadExt(stIdx(0), a);
        if (m == ZYDIS_MNEMONIC_FCOMI || m == ZYDIS_MNEMONIC_FUCOMI) {
            const unsigned i = static_cast<unsigned>(ops[0].reg.value - ZYDIS_REGISTER_ST0);
            loadExt(stIdx(i), b);
        } else {
            const unsigned i = (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER)
                                   ? static_cast<unsigned>(ops[0].reg.value - ZYDIS_REGISTER_ST0)
                                   : 0u;
            loadExt(stIdx(i ? i : 1), b);
        }
        const bool unordered = ((a.signExp & 0x7FFFu) == 0x7FFFu && a.signif != 0) ||
                               ((b.signExp & 0x7FFFu) == 0x7FFFu && b.signif != 0);
        // Condition codes C0..C3 in FSW bits 8..11.
        uint16_t cc = 0;
        if (unordered) {
            cc = (1u << 8) | (1u << 9) | (1u << 10);
        } else {
            const float64_t daBits = extF80_to_f64(a);
            const float64_t dbBits = extF80_to_f64(b);
            double da = 0.0;
            double db = 0.0;
            std::memcpy(&da, &daBits.v, sizeof(da));
            std::memcpy(&db, &dbBits.v, sizeof(db));
            if (da > db) cc = 0;
            else if (da < db) cc = (1u << 8);
            else cc = (1u << 11);
        }
        cpu_.fsw = static_cast<uint16_t>((cpu_.fsw & ~0x0F00u) | cc);
        if (m == ZYDIS_MNEMONIC_FUCOMPP) { pop(); pop(); }
        else if (m == ZYDIS_MNEMONIC_FUCOMP) { pop(); }
        return Flow::Next;
    }
    // B6.3 environment (FNINIT/FNCLEX/FNSTCW/FNSTSW/FLDCW/FWAIT).
    if (m == ZYDIS_MNEMONIC_FNINIT) {
        // FINIT/FNINIT: reset the x87 state to its power-on defaults.
        cpu_.fcw = 0x037FU;   // round-to-nearest, all exceptions masked
        cpu_.fsw = 0x0000U;   // TOP = 0, no condition codes, no exceptions
        cpu_.ftw = 0xFFFFU;   // every physical register tagged empty
        cpu_.fop = 0U;
        cpu_.fip = 0U;
        cpu_.fdp = 0U;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_FNCLEX) {
        // FNCLEX clears the exception flags and the busy/PE bits of FSW but
        // leaves TOP, the condition codes and the stack contents untouched.
        cpu_.fsw = static_cast<uint16_t>(cpu_.fsw & ~0x00FFU);
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_FNSTCW || m == ZYDIS_MNEMONIC_FNSTSW) {
        Loc l;
        if (!locate(ops[0], l)) return Flow::Fail;
        const uint16_t v = (m == ZYDIS_MNEMONIC_FNSTCW) ? cpu_.fcw : cpu_.fsw;
        if (!store(l, v)) return Flow::Fail;
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_FLDCW) {
        Loc l;
        if (!locate(ops[0], l)) return Flow::Fail;
        uint64_t v = 0;
        if (!load(l, v)) return Flow::Fail;
        cpu_.fcw = static_cast<uint16_t>(v & 0xFFFFu);
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_FWAIT) {
        return Flow::Next;
    }
    // B6.3.1 FXSAVE64/FXRSTOR64 512-byte legacy region.
    if (m == ZYDIS_MNEMONIC_FXSAVE || m == ZYDIS_MNEMONIC_FXRSTOR) {
        Loc l;
        if (!locate(ops[0], l) || l.kind != Loc::Kind::Mem) return Flow::Fail;
        uint8_t buf[512];
        if (m == ZYDIS_MNEMONIC_FXSAVE) {
            memset(buf, 0, sizeof(buf));
            memcpy(buf + 0, &cpu_.fcw, sizeof(cpu_.fcw));
            memcpy(buf + 2, &cpu_.fsw, sizeof(cpu_.fsw));
            uint8_t abridgedTag = 0;
            for (unsigned physical = 0; physical < 8; ++physical) {
                const uint16_t tag = static_cast<uint16_t>((cpu_.ftw >> (physical * 2U)) & 3U);
                if (tag != 3) abridgedTag |= static_cast<uint8_t>(1U << physical);
            }
            buf[4] = abridgedTag;
            memcpy(buf + 6, &cpu_.fop, sizeof(cpu_.fop));
            memcpy(buf + 8, &cpu_.fip, sizeof(cpu_.fip));
            memcpy(buf + 16, &cpu_.fdp, sizeof(cpu_.fdp));
            memcpy(buf + 24, &cpu_.mxcsr, sizeof(cpu_.mxcsr));
            const uint32_t mxcsrMask = 0x0000FFBFU;
            memcpy(buf + 28, &mxcsrMask, sizeof(mxcsrMask));
            const unsigned currentTop = (cpu_.fsw >> 11U) & 7U;
            for (unsigned logical = 0; logical < 8; ++logical) {
                const unsigned physical = (currentTop + logical) & 7U;
                memcpy(buf + 32U + logical * 16U, cpu_.st[physical], 10);
            }
            for (unsigned i = 0; i < 16; ++i)
                memcpy(buf + 160U + i * 16U, cpu_.xmm[i], 16);
            if (!writeMem(l.addr, buf, sizeof(buf))) { memFault(l.addr); return Flow::Fail; }
        } else {
            if (!readMem(l.addr, buf, sizeof(buf))) { memFault(l.addr); return Flow::Fail; }
            memcpy(&cpu_.fcw, buf + 0, sizeof(cpu_.fcw));
            memcpy(&cpu_.fsw, buf + 2, sizeof(cpu_.fsw));
            memcpy(&cpu_.fop, buf + 6, sizeof(cpu_.fop));
            memcpy(&cpu_.fip, buf + 8, sizeof(cpu_.fip));
            memcpy(&cpu_.fdp, buf + 16, sizeof(cpu_.fdp));
            memcpy(&cpu_.mxcsr, buf + 24, sizeof(cpu_.mxcsr));
            const uint8_t abridgedTag = buf[4];
            const unsigned currentTop = (cpu_.fsw >> 11U) & 7U;
            cpu_.ftw = 0xFFFFU;
            for (unsigned logical = 0; logical < 8; ++logical) {
                const unsigned physical = (currentTop + logical) & 7U;
                memcpy(cpu_.st[physical], buf + 32U + logical * 16U, 10);
                if ((abridgedTag & (1U << physical)) != 0) {
                    extFloat80_t value;
                    loadExt(physical, value);
                    setTag(physical, tagForExt(value));
                } else {
                    setTag(physical, 3);
                }
            }
            for (unsigned i = 0; i < 16; ++i)
                memcpy(cpu_.xmm[i], buf + 160U + i * 16U, 16);
        }
        return Flow::Next;
    }
    // B6.3 transcendentals via host libm on the double value.
    if (m == ZYDIS_MNEMONIC_FXTRACT) {
        extFloat80_t source;
        loadExt(stIdx(0), source);
        extFloat80_t significand = source;
        extFloat80_t exponentValue{};
        const uint16_t exponentField = static_cast<uint16_t>(source.signExp & 0x7FFFU);
        if (exponentField == 0 && source.signif == 0) {
            exponentValue.signExp = 0xFFFFU;
            exponentValue.signif = 0x8000000000000000ULL;
        } else if (exponentField == 0x7FFFU) {
            if (source.signif == 0x8000000000000000ULL) {
                exponentValue.signExp = 0x7FFFU;
                exponentValue.signif = 0x8000000000000000ULL;
                significand.signExp = static_cast<uint16_t>((source.signExp & 0x8000U) | 0x3FFFU);
                significand.signif = 0x8000000000000000ULL;
            } else {
                exponentValue = source;
            }
        } else {
            const int exponent = ext80Exponent(source);
            exponentValue = i64_to_extF80(exponent);
            significand = ext80ScalePowerOfTwo(source, -exponent);
        }
        storeExt(stIdx(0), exponentValue);
        push(significand);
        cpu_.fsw = static_cast<uint16_t>(cpu_.fsw & ~(1U << 9U));
        return Flow::Next;
    }

    if (m == ZYDIS_MNEMONIC_FPREM || m == ZYDIS_MNEMONIC_FPREM1) {
        extFloat80_t dividend, divisor;
        loadExt(stIdx(0), dividend);
        loadExt(stIdx(1), divisor);
        const int exponentDifference = ext80Exponent(dividend) - ext80Exponent(divisor);
        const bool special = (dividend.signExp & 0x7FFFU) == 0x7FFFU ||
                             (divisor.signExp & 0x7FFFU) == 0x7FFFU ||
                             divisor.signif == 0;
        extFloat80_t quotient{};
        extFloat80_t remainder{};
        const bool partial = !special && exponentDifference >= 64;
        if (partial) {
            // N=32 is a permitted implementation choice; the scaled quotient fits 34 bits.
            const extFloat80_t scaledDivisor = ext80ScalePowerOfTwo(divisor, exponentDifference - 32);
            quotient = extF80_roundToInt(extF80_div(dividend, scaledDivisor),
                                         softfloat_round_minMag, false);
            remainder = ext80RemainderTowardZero(dividend, scaledDivisor, quotient);
            cpu_.fsw = static_cast<uint16_t>((cpu_.fsw & ~(1U << 10U)) | (1U << 10U));
        } else {
            const bool ieeeRemainder = (m == ZYDIS_MNEMONIC_FPREM1);
            quotient = extF80_roundToInt(extF80_div(dividend, divisor),
                ieeeRemainder ? softfloat_round_near_even : softfloat_round_minMag, false);
            remainder = ieeeRemainder
                ? extF80_rem(dividend, divisor)
                : ext80RemainderTowardZero(dividend, divisor, quotient);
            const uint8_t quotientBits = ext80IntegerLow3(quotient);
            cpu_.fsw = static_cast<uint16_t>(cpu_.fsw & ~((1U << 8U) | (1U << 9U) | (1U << 10U) | (1U << 14U)));
            if ((quotientBits & 4U) != 0) cpu_.fsw |= (1U << 8U);
            if ((quotientBits & 1U) != 0) cpu_.fsw |= (1U << 9U);
            if ((quotientBits & 2U) != 0) cpu_.fsw |= (1U << 14U);
        }
        if (remainder.signif == 0)
            remainder.signExp = static_cast<uint16_t>(remainder.signExp | (dividend.signExp & 0x8000U));
        storeExt(stIdx(0), remainder);
        return Flow::Next;
    }

    if (m == ZYDIS_MNEMONIC_FSCALE) {
        extFloat80_t value, scale;
        loadExt(stIdx(0), value);
        loadExt(stIdx(1), scale);
        const uint16_t scaleExponent = static_cast<uint16_t>(scale.signExp & 0x7FFFU);
        const uint16_t valueExponent = static_cast<uint16_t>(value.signExp & 0x7FFFU);
        if (scaleExponent == 0x7FFFU && scale.signif != 0x8000000000000000ULL) {
            value = scale;
            value.signif |= 0xC000000000000000ULL;
        } else if (scaleExponent == 0x7FFFU) {
            const bool scaleNegative = (scale.signExp & 0x8000U) != 0;
            const bool valueZero = valueExponent == 0 && value.signif == 0;
            const bool valueInfinity = valueExponent == 0x7FFFU &&
                                       value.signif == 0x8000000000000000ULL;
            const bool valueNaN = valueExponent == 0x7FFFU && !valueInfinity;
            if (valueNaN || (scaleNegative && valueInfinity) || (!scaleNegative && valueZero)) {
                value.signExp = static_cast<uint16_t>((value.signExp & 0x8000U) | 0x7FFFU);
                value.signif = 0xC000000000000000ULL;
            } else if (scaleNegative) {
                value.signExp = static_cast<uint16_t>(value.signExp & 0x8000U);
                value.signif = 0;
            } else {
                value.signExp = static_cast<uint16_t>((value.signExp & 0x8000U) | 0x7FFFU);
                value.signif = 0x8000000000000000ULL;
            }
        } else {
            value = ext80ScalePowerOfTwo(value, ext80TruncateScale(scale));
        }
        storeExt(stIdx(0), value);
        return Flow::Next;
    }

    if (m == ZYDIS_MNEMONIC_F2XM1) {
        extFloat80_t x;
        loadExt(stIdx(0), x);
        const extFloat80_t one = i64_to_extF80(1);
        const extFloat80_t minusOne = i64_to_extF80(-1);
        if (extF80_lt(x, minusOne) || extF80_lt(one, x)) {
            cpu_.fsw |= (1U << 10U);
            return Flow::Next;
        }
        cpu_.fsw = static_cast<uint16_t>(cpu_.fsw & ~(1U << 10U));
        extFloat80_t ln2{};
        ln2.signExp = 0x3FFEU;
        ln2.signif = 0xB17217F7D1CF79ACULL;
        const extFloat80_t y = extF80_mul(x, ln2);
        extFloat80_t term = y;
        extFloat80_t sum = y;
        for (int n = 2; n <= 48; ++n) {
            term = extF80_div(extF80_mul(term, y), i64_to_extF80(n));
            sum = extF80_add(sum, term);
        }
        storeExt(stIdx(0), sum);
        return Flow::Next;
    }

    if (m == ZYDIS_MNEMONIC_FYL2X) {
        extFloat80_t x, y;
        loadExt(stIdx(0), x);
        loadExt(stIdx(1), y);
        const uint16_t exponentField = static_cast<uint16_t>(x.signExp & 0x7FFFU);
        const bool negative = (x.signExp & 0x8000U) != 0;
        extFloat80_t log2x{};
        if (exponentField == 0x7FFFU) {
            if (x.signif == 0x8000000000000000ULL && !negative) {
                log2x.signExp = 0x7FFFU;
                log2x.signif = 0x8000000000000000ULL;
            } else {
                log2x = x;
                log2x.signif |= 0xC000000000000000ULL;
            }
        } else if (exponentField == 0 && x.signif == 0) {
            log2x.signExp = 0xFFFFU;
            log2x.signif = 0x8000000000000000ULL;
            cpu_.fsw |= (1U << 2U);
        } else if (negative) {
            log2x.signExp = 0x7FFFU;
            log2x.signif = 0xC000000000000000ULL;
            cpu_.fsw |= 1U;
        } else {
            const int exponent = ext80Exponent(x);
            const extFloat80_t mantissa = ext80ScalePowerOfTwo(x, -exponent);
            const extFloat80_t one = i64_to_extF80(1);
            const extFloat80_t z = extF80_div(extF80_sub(mantissa, one),
                                             extF80_add(mantissa, one));
            const extFloat80_t zSquared = extF80_mul(z, z);
            extFloat80_t term = z;
            extFloat80_t sum = z;
            for (int n = 1; n < 48; ++n) {
                term = extF80_mul(term, zSquared);
                sum = extF80_add(sum, extF80_div(term, i64_to_extF80(2 * n + 1)));
            }
            extFloat80_t ln2{};
            ln2.signExp = 0x3FFEU;
            ln2.signif = 0xB17217F7D1CF79ACULL;
            const extFloat80_t lnMantissa = extF80_mul(i64_to_extF80(2), sum);
            const extFloat80_t logMantissa = extF80_div(lnMantissa, ln2);
            log2x = extF80_add(i64_to_extF80(exponent), logMantissa);
        }
        storeExt(stIdx(1), extF80_mul(y, log2x));
        pop();
        return Flow::Next;
    }

    if (m == ZYDIS_MNEMONIC_FPTAN) {
        extFloat80_t input;
        loadExt(stIdx(0), input);
        const extFloat80_t one = i64_to_extF80(1);
        const uint16_t exponentField = static_cast<uint16_t>(input.signExp & 0x7FFFU);
        if (exponentField == 0x7FFFU) {
            extFloat80_t result = input;
            if (input.signif == 0x8000000000000000ULL ||
                (input.signif & 0x4000000000000000ULL) == 0)
                cpu_.fsw |= 1U;
            result.signif |= 0xC000000000000000ULL;
            cpu_.fsw = static_cast<uint16_t>(cpu_.fsw & ~(1U << 10U));
            storeExt(stIdx(0), result);
            push(one);
            return Flow::Next;
        }

        const int inputExponent = ext80Exponent(input);
        if (inputExponent >= 63) {
            cpu_.fsw |= (1U << 10U);
            return Flow::Next;
        }
        cpu_.fsw = static_cast<uint16_t>(cpu_.fsw & ~(1U << 10U));

        extFloat80_t halfPi{};
        halfPi.signExp = 0x3FFFU;
        halfPi.signif = 0xC90FDAA22168C235ULL;
        extFloat80_t remainder = extF80_rem(input, halfPi);

        // Recover the parity of the nearest reduction quotient without converting
        // it to a host integer (the quotient may contain up to 63 significant bits).
        bool quotientOdd = false;
        if (inputExponent >= -1) {
            extFloat80_t magnitude = input;
            magnitude.signExp = static_cast<uint16_t>(magnitude.signExp & 0x7FFFU);
            const extFloat80_t normalized = ext80ScalePowerOfTwo(magnitude, -inputExponent);
            const uint64_t numerator = normalized.signif;
            const uint64_t denominator = halfPi.signif;
            if (inputExponent == -1) {
                const unsigned __int128 divisor =
                    static_cast<unsigned __int128>(denominator) << 1U;
                const unsigned __int128 quotient = numerator / divisor;
                const unsigned __int128 fraction = numerator % divisor;
                quotientOdd = (quotient & 1U) != 0;
                const unsigned __int128 twiceFraction = fraction << 1U;
                if (twiceFraction > divisor ||
                    (twiceFraction == divisor && quotientOdd))
                    quotientOdd = !quotientOdd;
            } else {
                const unsigned __int128 modulus =
                    static_cast<unsigned __int128>(denominator) << 1U;
                unsigned __int128 residue =
                    static_cast<unsigned __int128>(numerator) % modulus;
                for (int bit = 0; bit < inputExponent; ++bit)
                    residue = (residue << 1U) % modulus;
                quotientOdd = residue >= denominator;
                const unsigned __int128 fraction = residue % denominator;
                const unsigned __int128 twiceFraction = fraction << 1U;
                if (twiceFraction > denominator)
                    quotientOdd = !quotientOdd;
                else if (twiceFraction == denominator)
                    quotientOdd = false;
            }
        }

        // Taylor series are evaluated only after reduction to [-pi/4, pi/4].
        const extFloat80_t square = extF80_mul(remainder, remainder);
        extFloat80_t sineTerm = remainder;
        extFloat80_t sine = remainder;
        extFloat80_t cosineTerm = one;
        extFloat80_t cosine = one;
        for (int n = 1; n <= 18; ++n) {
            const int sineDenominator = (2 * n) * (2 * n + 1);
            sineTerm = extF80_div(
                extF80_mul(sineTerm, square), i64_to_extF80(sineDenominator));
            sineTerm.signExp ^= 0x8000U;
            sine = extF80_add(sine, sineTerm);

            const int cosineDenominator = (2 * n - 1) * (2 * n);
            cosineTerm = extF80_div(
                extF80_mul(cosineTerm, square), i64_to_extF80(cosineDenominator));
            cosineTerm.signExp ^= 0x8000U;
            cosine = extF80_add(cosine, cosineTerm);
        }
        extFloat80_t tangent = extF80_div(sine, cosine);
        if (quotientOdd) tangent.signExp ^= 0x8000U;
        storeExt(stIdx(0), tangent);
        push(one);
        return Flow::Next;
    }

    if (m == ZYDIS_MNEMONIC_FPATAN) {
        extFloat80_t x;
        extFloat80_t y;
        loadExt(stIdx(0), x);
        loadExt(stIdx(1), y);
        const bool xNegative = (x.signExp & 0x8000U) != 0;
        const bool yNegative = (y.signExp & 0x8000U) != 0;
        const uint16_t xExponent = static_cast<uint16_t>(x.signExp & 0x7FFFU);
        const uint16_t yExponent = static_cast<uint16_t>(y.signExp & 0x7FFFU);
        const bool xZero = xExponent == 0 && x.signif == 0;
        const bool yZero = yExponent == 0 && y.signif == 0;
        const bool xInfinity = xExponent == 0x7FFFU &&
                               x.signif == 0x8000000000000000ULL;
        const bool yInfinity = yExponent == 0x7FFFU &&
                               y.signif == 0x8000000000000000ULL;
        const bool xNaN = xExponent == 0x7FFFU && !xInfinity;
        const bool yNaN = yExponent == 0x7FFFU && !yInfinity;

        extFloat80_t pi{};
        pi.signExp = 0x4000U;
        pi.signif = 0xC90FDAA22168C235ULL;
        extFloat80_t halfPi{};
        halfPi.signExp = 0x3FFFU;
        halfPi.signif = 0xC90FDAA22168C235ULL;
        extFloat80_t quarterPi{};
        quarterPi.signExp = 0x3FFEU;
        quarterPi.signif = 0xC90FDAA22168C235ULL;
        const extFloat80_t one = i64_to_extF80(1);
        extFloat80_t result{};

        if (xNaN || yNaN) {
            result = yNaN ? y : x;
            if ((result.signif & 0x4000000000000000ULL) == 0) cpu_.fsw |= 1U;
            result.signif |= 0xC000000000000000ULL;
        } else if (xInfinity && yInfinity) {
            result = xNegative ? extF80_add(halfPi, quarterPi) : quarterPi;
            if (yNegative) result.signExp ^= 0x8000U;
        } else if (yInfinity) {
            result = halfPi;
            if (yNegative) result.signExp ^= 0x8000U;
        } else if (xInfinity) {
            result = xNegative ? pi : i64_to_extF80(0);
            if (yNegative) result.signExp ^= 0x8000U;
        } else if (xZero && yZero) {
            result = xNegative ? pi : i64_to_extF80(0);
            if (yNegative) result.signExp ^= 0x8000U;
        } else if (xZero) {
            result = halfPi;
            if (yNegative) result.signExp ^= 0x8000U;
        } else if (yZero) {
            result = xNegative ? pi : i64_to_extF80(0);
            if (yNegative) result.signExp ^= 0x8000U;
        } else {
            extFloat80_t absX = x;
            extFloat80_t absY = y;
            absX.signExp = static_cast<uint16_t>(absX.signExp & 0x7FFFU);
            absY.signExp = static_cast<uint16_t>(absY.signExp & 0x7FFFU);
            extFloat80_t ratio = extF80_div(absY, absX);

            // Reduce atan(z) to |z| <= 1/2, then use its alternating
            // extF80 power series. Reciprocal and pi/4 transforms keep the
            // series well-conditioned for every finite nonzero ratio.
            bool complement = false;
            bool quarterShift = false;
            if ((ratio.signExp & 0x7FFFU) == 0x7FFFU) {
                complement = true;
                ratio = i64_to_extF80(0);
            } else if (extF80_lt(one, ratio)) {
                ratio = extF80_div(one, ratio);
                complement = true;
            }
            const extFloat80_t half = extF80_div(one, i64_to_extF80(2));
            if (extF80_lt(half, ratio)) {
                ratio = extF80_div(extF80_sub(ratio, one),
                                   extF80_add(ratio, one));
                quarterShift = true;
            }

            const extFloat80_t square = extF80_mul(ratio, ratio);
            extFloat80_t term = ratio;
            extFloat80_t angle = ratio;
            for (int n = 1; n <= 64; ++n) {
                term = extF80_mul(term, square);
                term = extF80_div(term, i64_to_extF80(2 * n + 1));
                term.signExp ^= 0x8000U;
                angle = extF80_add(angle, term);
            }
            if (quarterShift) angle = extF80_add(quarterPi, angle);
            if (complement) angle = extF80_sub(halfPi, angle);
            if (xNegative) angle = extF80_sub(pi, angle);
            if (yNegative) angle.signExp ^= 0x8000U;
            result = angle;
        }

        // FPATAN writes ST(1), then pops the old ST(0).
        storeExt(stIdx(1), result);
        pop();
        return Flow::Next;
    }

    return Flow::Fail;
}

Executor::Flow Executor::execSse(ZydisMnemonic m) {
    const ZydisDecodedOperand* ops = cur_.operands;
    // Helper to get XMM index from operand
    auto xmmIdx = [&](int i) -> int {
        if (i >= (int)cur_.info.operand_count_visible) return -1;
        if (ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER) {
            if (ops[i].reg.value >= ZYDIS_REGISTER_XMM0 && ops[i].reg.value <= ZYDIS_REGISTER_XMM15)
                return (int)(ops[i].reg.value - ZYDIS_REGISTER_XMM0);
            if (ops[i].reg.value >= ZYDIS_REGISTER_YMM0 && ops[i].reg.value <= ZYDIS_REGISTER_YMM15)
                return (int)(ops[i].reg.value - ZYDIS_REGISTER_YMM0);
        }
        return -1;
    };
    const bool hasVex = (cur_.info.attributes & ZYDIS_ATTRIB_HAS_VEX) != 0;
    auto loadXmm = [&](int i, uint8_t* buf) -> bool {
        int xi = xmmIdx(i);
        if (xi >= 0) { xmmRead(cpu_, (unsigned)xi, buf); return true; }
        // memory
        Loc loc;
        if (!locate(ops[i], loc)) return false;
        if (loc.kind != Loc::Kind::Mem) return false;
        if (!readMem(loc.addr, buf, 16)) { memFault(loc.addr); return false; }
        return true;
    };
    auto storeXmm = [&](int i, const uint8_t* buf) -> bool {
        int xi = xmmIdx(i);
        if (xi >= 0) {
            xmmWrite(cpu_, (unsigned)xi, buf);
            // B7.1: VEX.128 (L=0) zeroes the upper 128 bits of the YMM.
            if (hasVex && i < (int)cur_.info.operand_count_visible &&
                ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                ops[i].reg.value >= ZYDIS_REGISTER_XMM0 &&
                ops[i].reg.value <= ZYDIS_REGISTER_XMM15) {
                memset(cpu_.ymmHi[xi], 0, 16);
            }
            return true;
        }
        Loc loc;
        if (!locate(ops[i], loc)) return false;
        if (loc.kind != Loc::Kind::Mem) return false;
        if (!writeMem(loc.addr, buf, 16)) { memFault(loc.addr); return false; }
        return true;
    };

    uint8_t a[16], b[16];
    memset(a,0,16); memset(b,0,16);

    // MXCSR load/store
    if (m == ZYDIS_MNEMONIC_LDMXCSR) {
        Loc loc;
        if (!locate(ops[0], loc)) return Flow::Fail;
        uint32_t v = 0;
        if (loc.kind == Loc::Kind::Mem) {
            if (!readMem(loc.addr, &v, 4)) { memFault(loc.addr); return Flow::Fail; }
        } else return unsupported(), Flow::Fail;
        cpu_.mxcsr = v;
        // B4.6: apply the MXCSR rounding control to the host FP environment.
        {
            const unsigned rc = (cpu_.mxcsr >> 13) & 3u;
            int host = FE_TONEAREST;
            if (rc == 1) host = FE_DOWNWARD;
            else if (rc == 2) host = FE_UPWARD;
            else if (rc == 3) host = FE_TOWARDZERO;
            std::fesetround(host);
        }
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_STMXCSR) {
        Loc loc;
        if (!locate(ops[0], loc)) return Flow::Fail;
        if (loc.kind == Loc::Kind::Mem) {
            if (!writeMem(loc.addr, &cpu_.mxcsr, 4)) { memFault(loc.addr); return Flow::Fail; }
        } else return unsupported(), Flow::Fail;
        return Flow::Next;
    }


    // B7.5.2 PCLMULQDQ selects one 64-bit half from each XMM operand.
    if (m == ZYDIS_MNEMONIC_PCLMULQDQ) {
        if (ops[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return Flow::Fail;
        if (!loadXmm(0, a) || !loadXmm(1, b)) return Flow::Fail;
        const uint8_t selector = static_cast<uint8_t>(ops[2].imm.value.u);
        uint64_t lhs = 0, rhs = 0, high = 0;
        std::memcpy(&lhs, a + ((selector & 1U) != 0 ? 8U : 0U), sizeof(lhs));
        std::memcpy(&rhs, b + ((selector & 0x10U) != 0 ? 8U : 0U), sizeof(rhs));
        const uint64_t low = pclmulCarrylessProduct(lhs, rhs, high);
        std::memcpy(a, &low, sizeof(low));
        std::memcpy(a + 8, &high, sizeof(high));
        if (!storeXmm(0, a)) return Flow::Fail;
        return Flow::Next;
    }

    // B7.5.1 AES-NI instructions operate on one 128-bit XMM state.
    if (m == ZYDIS_MNEMONIC_AESENC || m == ZYDIS_MNEMONIC_AESENCLAST ||
        m == ZYDIS_MNEMONIC_AESDEC || m == ZYDIS_MNEMONIC_AESDECLAST ||
        m == ZYDIS_MNEMONIC_AESIMC || m == ZYDIS_MNEMONIC_AESKEYGENASSIST) {
        if (!loadXmm(1, b)) return Flow::Fail;
        if (m == ZYDIS_MNEMONIC_AESKEYGENASSIST) {
            if (ops[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return Flow::Fail;
            aesKeygenAssist(a, b, static_cast<uint8_t>(ops[2].imm.value.u));
        } else if (m == ZYDIS_MNEMONIC_AESIMC) {
            std::memcpy(a, b, sizeof(a));
            aesMixColumns(a, true);
        } else {
            if (!loadXmm(0, a)) return Flow::Fail;
            if (m == ZYDIS_MNEMONIC_AESENC || m == ZYDIS_MNEMONIC_AESENCLAST)
                aesEncryptRound(a, b, m == ZYDIS_MNEMONIC_AESENCLAST);
            else
                aesDecryptRound(a, b, m == ZYDIS_MNEMONIC_AESDECLAST);
        }
        if (!storeXmm(0, a)) return Flow::Fail;
        return Flow::Next;
    }

    // MOVD / MOVQ between XMM and GPR/mem
    if (m == ZYDIS_MNEMONIC_MOVD) {
        // Determine direction by operand types
        if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[0].reg.value >= ZYDIS_REGISTER_XMM0) {
            // xmm = r32/m32
            uint32_t v = 0;
            if (ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                Loc l; if (!locate(ops[1], l)) return Flow::Fail;
                uint64_t g = 0; if (!load(l, g)) return Flow::Fail; v = (uint32_t)g;
            } else {
                Loc l; if (!locate(ops[1], l)) return Flow::Fail;
                if (!readMem(l.addr, &v, 4)) { memFault(l.addr); return Flow::Fail; }
            }
            uint8_t buf[16]; memset(buf,0,16); memcpy(buf,&v,4);
            if (!storeXmm(0, buf)) return Flow::Fail;
            return Flow::Next;
        } else {
            // r32/m32 = xmm
            uint8_t buf[16]; if (!loadXmm(1, buf)) return Flow::Fail;  // source XMM is operand 1
            uint32_t v; memcpy(&v, buf, 4);
            if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                Loc l; if (!locate(ops[0], l)) return Flow::Fail;
                if (!store(l, v)) return Flow::Fail;
            } else {
                Loc l; if (!locate(ops[0], l)) return Flow::Fail;
                if (!writeMem(l.addr, &v, 4)) { memFault(l.addr); return Flow::Fail; }
            }
            return Flow::Next;
        }
    }
    if (m == ZYDIS_MNEMONIC_MOVQ) {
        if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[0].reg.value >= ZYDIS_REGISTER_XMM0) {
            uint64_t v = 0;
            if (ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].reg.value < ZYDIS_REGISTER_XMM0) {
                Loc l; if (!locate(ops[1], l)) return Flow::Fail;
                if (!load(l, v)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                Loc l; if (!locate(ops[1], l)) return Flow::Fail;
                if (!readMem(l.addr, &v, 8)) { memFault(l.addr); return Flow::Fail; }
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].reg.value >= ZYDIS_REGISTER_XMM0) {
                uint8_t buf[16]; if (!loadXmm(1, buf)) return Flow::Fail; memcpy(&v, buf, 8);
            }
            uint8_t buf[16]; memset(buf,0,16); memcpy(buf,&v,8);
            if (!storeXmm(0, buf)) return Flow::Fail;
            return Flow::Next;
        } else {
            uint8_t buf[16]; if (!loadXmm(1, buf)) return Flow::Fail;  // source XMM is operand 1
            // MOVQ r64/m64, xmm
            uint64_t v; memcpy(&v, buf, 8);
            if (ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                Loc l; if (!locate(ops[0], l)) return Flow::Fail;
                if (!store(l, v)) return Flow::Fail;
            } else {
                Loc l; if (!locate(ops[0], l)) return Flow::Fail;
                if (!writeMem(l.addr, &v, 8)) { memFault(l.addr); return Flow::Fail; }
            }
            return Flow::Next;
        }
    }

    // Generic 128-bit move for MOVAPS/MOVUPS/MOVAPD/MOVUPD/MOVDQA/MOVDQU
    if (m == ZYDIS_MNEMONIC_MOVAPS || m == ZYDIS_MNEMONIC_MOVUPS ||
        m == ZYDIS_MNEMONIC_MOVAPD || m == ZYDIS_MNEMONIC_MOVUPD ||
        m == ZYDIS_MNEMONIC_MOVDQA || m == ZYDIS_MNEMONIC_MOVDQU) {
        if (!loadXmm(1, a)) {
            // src may be memory
            uint8_t tmp[16];
            Loc loc;
            if (!locate(ops[1], loc)) return Flow::Fail;
            if (loc.kind == Loc::Kind::Mem) {
                if (!readMem(loc.addr, tmp, 16)) { memFault(loc.addr); return Flow::Fail; }
                memcpy(a, tmp, 16);
            } else return Flow::Fail;
        }
        if (!storeXmm(0, a)) return Flow::Fail;
        return Flow::Next;
    }

    // MOVSS/MOVSD scalar move (zero upper for dest xmm)
    if (m == ZYDIS_MNEMONIC_MOVSS || m == ZYDIS_MNEMONIC_MOVSD) {
        int ss = (m == ZYDIS_MNEMONIC_MOVSS) ? 4 : 8;
        // load src scalar
        uint8_t src[16]; memset(src,0,16);
        if (ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].reg.value >= ZYDIS_REGISTER_XMM0) {
            if (!loadXmm(1, src)) return Flow::Fail;
        } else {
            Loc loc; if (!locate(ops[1], loc)) return Flow::Fail;
            if (loc.kind == Loc::Kind::Mem) {
                if (!readMem(loc.addr, src, ss)) { memFault(loc.addr); return Flow::Fail; }
            } else return Flow::Fail;
        }
        // store to dest: if dest xmm, zero upper
        int di = xmmIdx(0);
        if (di >= 0) {
            uint8_t dst[16]; memset(dst,0,16);
            memcpy(dst, src, ss);
            xmmWrite(cpu_, (unsigned)di, dst);
        } else {
            Loc loc; if (!locate(ops[0], loc)) return Flow::Fail;
            if (loc.kind == Loc::Kind::Mem) {
                if (!writeMem(loc.addr, src, ss)) { memFault(loc.addr); return Flow::Fail; }
            } else return Flow::Fail;
        }
        return Flow::Next;
    }

    // PSUBUSW: unsigned 16-bit saturating subtraction.
    if (m == ZYDIS_MNEMONIC_PSUBUSW) {
        if (!loadXmm(0, a) || !loadXmm(1, b)) return Flow::Fail;
        uint8_t out[16];
        for (int i = 0; i < 8; ++i) {
            uint16_t lhs = 0;
            uint16_t rhs = 0;
            std::memcpy(&lhs, a + i * 2, sizeof(lhs));
            std::memcpy(&rhs, b + i * 2, sizeof(rhs));
            const uint16_t value = lhs > rhs
                    ? static_cast<uint16_t>(lhs - rhs) : 0;
            std::memcpy(out + i * 2, &value, sizeof(value));
        }
        if (!storeXmm(0, out)) return Flow::Fail;
        return Flow::Next;
    }

    // Logical ops on 128-bit: packed integer and packed floating forms share
    // the same bitwise operation.
    if (m == ZYDIS_MNEMONIC_ANDPS || m == ZYDIS_MNEMONIC_ANDPD ||
        m == ZYDIS_MNEMONIC_ORPS || m == ZYDIS_MNEMONIC_ORPD ||
        m == ZYDIS_MNEMONIC_XORPS || m == ZYDIS_MNEMONIC_XORPD ||
        m == ZYDIS_MNEMONIC_ANDNPS || m == ZYDIS_MNEMONIC_ANDNPD ||
        m == ZYDIS_MNEMONIC_PAND || m == ZYDIS_MNEMONIC_POR ||
        m == ZYDIS_MNEMONIC_PXOR) {
        if (!loadXmm(0, a) || !loadXmm(1, b)) {
            // src may be mem
            if (!loadXmm(0,a)) return Flow::Fail;
            uint8_t tmp[16];
            Loc loc;
            if (!locate(ops[1], loc)) return Flow::Fail;
            if (loc.kind == Loc::Kind::Mem) {
                if (!readMem(loc.addr, tmp, 16)) { memFault(loc.addr); return Flow::Fail; }
                memcpy(b, tmp, 16);
            } else return Flow::Fail;
        }
        uint8_t r[16];
        for (int i = 0; i < 16; ++i) {
            if (m == ZYDIS_MNEMONIC_ANDPS || m == ZYDIS_MNEMONIC_ANDPD ||
                m == ZYDIS_MNEMONIC_PAND) r[i] = a[i] & b[i];
            else if (m == ZYDIS_MNEMONIC_ORPS || m == ZYDIS_MNEMONIC_ORPD ||
                     m == ZYDIS_MNEMONIC_POR) r[i] = a[i] | b[i];
            else if (m == ZYDIS_MNEMONIC_XORPS || m == ZYDIS_MNEMONIC_XORPD ||
                     m == ZYDIS_MNEMONIC_PXOR) r[i] = a[i] ^ b[i];
            else r[i] = (~a[i]) & b[i];
        }
        if (!storeXmm(0, r)) return Flow::Fail;
        return Flow::Next;
    }

    // LDMXCSR/STMXCSR already handled.

    // B4.1 scalar float SSE/SSE2 arithmetic (ADDSS/ADDSD/SUBSS/SUBSD/MULSS/MULSD/
    // DIVSS/DIVSD/SQRTSS/SQRTSD/MINSS/MINSD/MAXSS/MAXSD/RCPSS/RSQRTSS).
    {
        auto scalarKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_ADDSD: return 0;
                case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_SUBSD: return 1;
                case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_MULSD: return 2;
                case ZYDIS_MNEMONIC_DIVSS: case ZYDIS_MNEMONIC_DIVSD: return 3;
                case ZYDIS_MNEMONIC_SQRTSS: case ZYDIS_MNEMONIC_SQRTSD: return 4;
                case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_MINSD: return 5;
                case ZYDIS_MNEMONIC_MAXSS: case ZYDIS_MNEMONIC_MAXSD: return 6;
                case ZYDIS_MNEMONIC_RCPSS: return 7;
                case ZYDIS_MNEMONIC_RSQRTSS: return 8;
                default: return -1;
            }
        };
        const int skind = scalarKind(m);
        if (skind >= 0) {
            const bool sd = (m == ZYDIS_MNEMONIC_ADDSD || m == ZYDIS_MNEMONIC_SUBSD ||
                             m == ZYDIS_MNEMONIC_MULSD || m == ZYDIS_MNEMONIC_DIVSD ||
                             m == ZYDIS_MNEMONIC_SQRTSD || m == ZYDIS_MNEMONIC_MINSD ||
                             m == ZYDIS_MNEMONIC_MAXSD);
            const int n = sd ? 8 : 4;
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, static_cast<size_t>(n))) {
                        memFault(loc.addr);
                        return Flow::Fail;
                    }
                } else {
                    return Flow::Fail;
                }
            }
            double av = 0.0;
            double bv = 0.0;
            if (sd) {
                double aa = 0.0;
                double bb = 0.0;
                memcpy(&aa, dst, 8);
                memcpy(&bb, srcb, 8);
                av = aa;
                bv = bb;
            } else {
                float aa = 0.0f;
                float bb = 0.0f;
                memcpy(&aa, dst, 4);
                memcpy(&bb, srcb, 4);
                av = aa;
                bv = bb;
            }
            double r = 0.0;
            bool invalid = false;
            bool zeroDiv = false;
            switch (skind) {
                case 0: r = av + bv; break;
                case 1: r = av - bv; break;
                case 2: r = av * bv; break;
                case 3:
                    r = av / bv;
                    if (bv == 0.0) zeroDiv = true;
                    break;
                case 4:
                    r = std::sqrt(av);
                    if (av < 0.0) invalid = true;
                    break;
                case 5:
                    r = (std::isnan(av) || std::isnan(bv)) ? bv : (av < bv ? av : bv);
                    break;
                case 6:
                    r = (std::isnan(av) || std::isnan(bv)) ? bv : (av > bv ? av : bv);
                    break;
                case 7:
                    r = 1.0 / av;
                    if (av == 0.0) zeroDiv = true;
                    if (std::isinf(av)) invalid = true;
                    break;
                default:
                    r = 1.0 / std::sqrt(av);
                    if (av < 0.0) invalid = true;
                    break;
            }
            // MXCSR exception flags: IE bit0, ZE bit2.
            if (invalid) cpu_.mxcsr |= 0x1u;
            if (zeroDiv) cpu_.mxcsr |= 0x4u;
            uint8_t out[16];
            memcpy(out, dst, 16);
            if (sd) {
                const double rr = r;
                memcpy(out, &rr, 8);
            } else {
                const float rr = static_cast<float>(r);
                memcpy(out, &rr, 4);
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B4.2 packed float arithmetic (ADDPS/ADDPD/SUBPS/SUBPD/MULPS/MULPD/DIVPS/
    // DIVPD/SQRTPS/SQRTPD/MINPS/MINPD/MAXPS/MAXPD).
    {
        auto packedKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_ADDPD: return 0;
                case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_SUBPD: return 1;
                case ZYDIS_MNEMONIC_MULPS: case ZYDIS_MNEMONIC_MULPD: return 2;
                case ZYDIS_MNEMONIC_DIVPS: case ZYDIS_MNEMONIC_DIVPD: return 3;
                case ZYDIS_MNEMONIC_SQRTPS: case ZYDIS_MNEMONIC_SQRTPD: return 4;
                case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_MINPD: return 5;
                case ZYDIS_MNEMONIC_MAXPS: case ZYDIS_MNEMONIC_MAXPD: return 6;
                default: return -1;
            }
        };
        const int pk = packedKind(m);
        if (pk >= 0) {
            const bool pd = (m == ZYDIS_MNEMONIC_ADDPD || m == ZYDIS_MNEMONIC_SUBPD ||
                             m == ZYDIS_MNEMONIC_MULPD || m == ZYDIS_MNEMONIC_DIVPD ||
                             m == ZYDIS_MNEMONIC_SQRTPD || m == ZYDIS_MNEMONIC_MINPD ||
                             m == ZYDIS_MNEMONIC_MAXPD);
            const int lanes = pd ? 2 : 4;
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            uint8_t out[16];
            memcpy(out, dst, 16);
            for (int lane = 0; lane < lanes; ++lane) {
                double av = 0.0;
                double bv = 0.0;
                if (pd) {
                    double aa = 0.0;
                    double bb = 0.0;
                    memcpy(&aa, dst + lane * 8, 8);
                    memcpy(&bb, srcb + lane * 8, 8);
                    av = aa;
                    bv = bb;
                } else {
                    float aa = 0.0f;
                    float bb = 0.0f;
                    memcpy(&aa, dst + lane * 4, 4);
                    memcpy(&bb, srcb + lane * 4, 4);
                    av = aa;
                    bv = bb;
                }
                double r = 0.0;
                bool invalid = false;
                bool zeroDiv = false;
                switch (pk) {
                    case 0: r = av + bv; break;
                    case 1: r = av - bv; break;
                    case 2: r = av * bv; break;
                    case 3: r = av / bv; if (bv == 0.0) zeroDiv = true; break;
                    case 4: r = std::sqrt(av); if (av < 0.0) invalid = true; break;
                    case 5: r = (std::isnan(av) || std::isnan(bv)) ? bv : (av < bv ? av : bv); break;
                    default: r = (std::isnan(av) || std::isnan(bv)) ? bv : (av > bv ? av : bv); break;
                }
                if (invalid) cpu_.mxcsr |= 0x1u;
                if (zeroDiv) cpu_.mxcsr |= 0x4u;
                if (pd) {
                    const double rr = r;
                    memcpy(out + lane * 8, &rr, 8);
                } else {
                    const float rr = static_cast<float>(r);
                    memcpy(out + lane * 4, &rr, 4);
                }
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B4.2 compares (CMPPS/CMPPD/CMPSS/CMPSD).
    {
        auto cmpKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_CMPPS: return 0;
                case ZYDIS_MNEMONIC_CMPPD: return 1;
                case ZYDIS_MNEMONIC_CMPSS: return 2;
                case ZYDIS_MNEMONIC_CMPSD: return 3;
                default: return -1;
            }
        };
        const int ck = cmpKind(m);
        if (ck >= 0) {
            const bool pd = (ck == 1);
            const bool scalar = (ck >= 2);
            const int lanes = scalar ? 1 : (pd ? 2 : 4);
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            Loc ploc;
            if (!locate(ops[2], ploc)) return Flow::Fail;
            const uint64_t pred = ploc.imm;
            uint8_t out[16];
            memcpy(out, dst, 16);
            for (int lane = 0; lane < lanes; ++lane) {
                double av = 0.0;
                double bv = 0.0;
                if (pd) {
                    double aa = 0.0;
                    double bb = 0.0;
                    memcpy(&aa, dst + lane * 8, 8);
                    memcpy(&bb, srcb + lane * 8, 8);
                    av = aa;
                    bv = bb;
                } else {
                    float aa = 0.0f;
                    float bb = 0.0f;
                    memcpy(&aa, dst + lane * 4, 4);
                    memcpy(&bb, srcb + lane * 4, 4);
                    av = aa;
                    bv = bb;
                }
                const bool unordered = std::isnan(av) || std::isnan(bv);
                bool res = false;
                switch (pred & 7u) {
                    case 0: res = av == bv; break;
                    case 1: res = av < bv; break;
                    case 2: res = av <= bv; break;
                    case 3: res = unordered; break;
                    case 4: res = unordered || (av != bv); break;
                    case 5: res = unordered || !(av < bv); break;
                    case 6: res = unordered || !(av <= bv); break;
                    default: res = !unordered; break;
                }
                memset(out + lane * (pd ? 8 : 4), res ? 0xFF : 0x00, pd ? 8 : 4);
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B4.2 COMISS/UCOMISS/COMISD/UCOMISD (set EFLAGS ZF/PF/CF).
    {
        auto comiKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_COMISS: return 0;
                case ZYDIS_MNEMONIC_UCOMISS: return 1;
                case ZYDIS_MNEMONIC_COMISD: return 2;
                case ZYDIS_MNEMONIC_UCOMISD: return 3;
                default: return -1;
            }
        };
        const int cmk = comiKind(m);
        if (cmk >= 0) {
            const bool pd = (cmk >= 2);
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, pd ? 8u : 4u)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            double av = 0.0;
            double bv = 0.0;
            if (pd) {
                double aa = 0.0;
                double bb = 0.0;
                memcpy(&aa, dst, 8);
                memcpy(&bb, srcb, 8);
                av = aa;
                bv = bb;
            } else {
                float aa = 0.0f;
                float bb = 0.0f;
                memcpy(&aa, dst, 4);
                memcpy(&bb, srcb, 4);
                av = aa;
                bv = bb;
            }
            flags();
            uint64_t& fl = cpu_.rflags;
            fl &= ~((1ull << 6) | (1ull << 2) | (1ull << 0));
            const bool unordered = std::isnan(av) || std::isnan(bv);
            if (unordered) {
                fl |= (1ull << 6) | (1ull << 2) | (1ull << 0);
            } else if (av < bv) {
                fl |= (1ull << 0);
            } else if (av > bv) {
                // all clear
            } else {
                fl |= (1ull << 6);
            }
            return Flow::Next;
        }
    }

    // B4.3 conversions (CVTSI2SS/SD, CVT*2SI, CVTPS2DQ, CVTDQ2PS, CVTSS2SD,
    // CVTSD2SS, CVTPD2PS, CVTPS2PD, CVTDQ2PD, CVTPD2DQ, CVTTPD2DQ).
    {
        auto convKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_CVTSI2SS: return 0;
                case ZYDIS_MNEMONIC_CVTSI2SD: return 1;
                case ZYDIS_MNEMONIC_CVTSS2SI: return 2;
                case ZYDIS_MNEMONIC_CVTTSS2SI: return 3;
                case ZYDIS_MNEMONIC_CVTSD2SI: return 4;
                case ZYDIS_MNEMONIC_CVTTSD2SI: return 5;
                case ZYDIS_MNEMONIC_CVTPS2DQ: return 6;
                case ZYDIS_MNEMONIC_CVTTPS2DQ: return 7;
                case ZYDIS_MNEMONIC_CVTDQ2PS: return 8;
                case ZYDIS_MNEMONIC_CVTSS2SD: return 9;
                case ZYDIS_MNEMONIC_CVTSD2SS: return 10;
                case ZYDIS_MNEMONIC_CVTPD2PS: return 11;
                case ZYDIS_MNEMONIC_CVTPS2PD: return 12;
                case ZYDIS_MNEMONIC_CVTDQ2PD: return 13;
                case ZYDIS_MNEMONIC_CVTPD2DQ: return 14;
                case ZYDIS_MNEMONIC_CVTTPD2DQ: return 15;
                default: return -1;
            }
        };
        const int ck = convKind(m);
        if (ck >= 0) {
            // int -> float (dest xmm, src GPR/mem)
            if (ck == 0 || ck == 1) {
                const bool toDouble = (ck == 1);
                Loc sloc;
                if (!locate(ops[1], sloc)) return Flow::Fail;
                uint64_t g = 0;
                if (!load(sloc, g)) return Flow::Fail;
                int64_t sv;
                if (sloc.size >= 8) {
                    sv = static_cast<int64_t>(g);
                } else {
                    sv = static_cast<int32_t>(static_cast<uint32_t>(g));
                }
                uint8_t dst[16];
                if (!loadXmm(0, dst)) return Flow::Fail;
                if (toDouble) {
                    const double r = static_cast<double>(sv);
                    memcpy(dst, &r, 8);
                } else {
                    const float r = static_cast<float>(sv);
                    memcpy(dst, &r, 4);
                }
                if (!storeXmm(0, dst)) return Flow::Fail;
                return Flow::Next;
            }
            // float -> int (dest GPR, src xmm/m)
            if (ck >= 2 && ck <= 5) {
                const bool toDouble = (ck == 4 || ck == 5);
                const bool truncate = (ck == 3 || ck == 5);
                uint8_t srcb[16];
                memset(srcb, 0, 16);
                const int si = xmmIdx(1);
                if (si >= 0) {
                    if (!loadXmm(1, srcb)) return Flow::Fail;
                } else {
                    Loc loc;
                    if (!locate(ops[1], loc)) return Flow::Fail;
                    if (loc.kind == Loc::Kind::Mem) {
                        if (!readMem(loc.addr, srcb, toDouble ? 8u : 4u)) { memFault(loc.addr); return Flow::Fail; }
                    } else {
                        return Flow::Fail;
                    }
                }
                uint64_t result = 0;
                Loc dloc;
                if (!locate(ops[0], dloc)) return Flow::Fail;
                if (toDouble) {
                    double v = 0.0;
                    memcpy(&v, srcb, 8);
                    if (dloc.size >= 8)
                        result = static_cast<uint64_t>(truncate ? static_cast<int64_t>(v)
                                                                  : static_cast<int64_t>(std::llrint(v)));
                    else
                        result = static_cast<uint32_t>(truncate ? static_cast<int32_t>(v)
                                                                  : static_cast<int32_t>(std::lrint(v)));
                } else {
                    float v = 0.0f;
                    memcpy(&v, srcb, 4);
                    if (dloc.size >= 8)
                        result = static_cast<uint64_t>(truncate ? static_cast<int64_t>(v)
                                                                  : static_cast<int64_t>(std::llrintf(v)));
                    else
                        result = static_cast<uint32_t>(truncate ? static_cast<int32_t>(v)
                                                                  : static_cast<int32_t>(std::lrintf(v)));
                }
                if (!store(dloc, result)) return Flow::Fail;
                return Flow::Next;
            }
            // packed float <-> int (dest xmm, src xmm/m128)
            if (ck >= 6 && ck <= 8) {
                uint8_t srcb[16];
                memset(srcb, 0, 16);
                const int si = xmmIdx(1);
                if (si >= 0) {
                    if (!loadXmm(1, srcb)) return Flow::Fail;
                } else {
                    Loc loc;
                    if (!locate(ops[1], loc)) return Flow::Fail;
                    if (loc.kind == Loc::Kind::Mem) {
                        if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                    } else {
                        return Flow::Fail;
                    }
                }
                uint8_t dst[16];
                if (!loadXmm(0, dst)) return Flow::Fail;
                const bool truncate = (ck == 7);
                for (int lane = 0; lane < 4; ++lane) {
                    if (ck == 8) {
                        int32_t iv = 0;
                        memcpy(&iv, srcb + lane * 4, 4);
                        const float f = static_cast<float>(iv);
                        memcpy(dst + lane * 4, &f, 4);
                    } else {
                        float fv = 0.0f;
                        memcpy(&fv, srcb + lane * 4, 4);
                        int32_t iv = truncate ? static_cast<int32_t>(fv)
                                              : static_cast<int32_t>(std::lrintf(fv));
                        memcpy(dst + lane * 4, &iv, 4);
                    }
                }
                if (!storeXmm(0, dst)) return Flow::Fail;
                return Flow::Next;
            }
            // scalar float<->double (dest xmm)
            if (ck == 9 || ck == 10) {
                uint8_t srcb[16];
                memset(srcb, 0, 16);
                const int si = xmmIdx(1);
                if (si >= 0) {
                    if (!loadXmm(1, srcb)) return Flow::Fail;
                } else {
                    Loc loc;
                    if (!locate(ops[1], loc)) return Flow::Fail;
                    if (loc.kind == Loc::Kind::Mem) {
                        if (!readMem(loc.addr, srcb, ck == 9 ? 4u : 8u)) { memFault(loc.addr); return Flow::Fail; }
                    } else {
                        return Flow::Fail;
                    }
                }
                uint8_t dst[16];
                if (!loadXmm(0, dst)) return Flow::Fail;
                if (ck == 9) {
                    float f = 0.0f;
                    memcpy(&f, srcb, 4);
                    const double d = static_cast<double>(f);
                    memcpy(dst, &d, 8);
                } else {
                    double d = 0.0;
                    memcpy(&d, srcb, 8);
                    const float f = static_cast<float>(d);
                    memcpy(dst, &f, 4);
                }
                if (!storeXmm(0, dst)) return Flow::Fail;
                return Flow::Next;
            }
            // packed double<->float / int<->double
            if (ck >= 11 && ck <= 15) {
                uint8_t srcb[16];
                memset(srcb, 0, 16);
                const int si = xmmIdx(1);
                if (si >= 0) {
                    if (!loadXmm(1, srcb)) return Flow::Fail;
                } else {
                    Loc loc;
                    if (!locate(ops[1], loc)) return Flow::Fail;
                    if (loc.kind == Loc::Kind::Mem) {
                        if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                    } else {
                        return Flow::Fail;
                    }
                }
                uint8_t dst[16];
                memset(dst, 0, 16);
                if (ck == 11) {  // CVTPD2PS: 2 double -> 2 float (low 8)
                    for (int lane = 0; lane < 2; ++lane) {
                        double d = 0.0;
                        memcpy(&d, srcb + lane * 8, 8);
                        const float f = static_cast<float>(d);
                        memcpy(dst + lane * 4, &f, 4);
                    }
                } else if (ck == 12) {  // CVTPS2PD: 2 float -> 2 double
                    for (int lane = 0; lane < 2; ++lane) {
                        float f = 0.0f;
                        memcpy(&f, srcb + lane * 4, 4);
                        const double d = static_cast<double>(f);
                        memcpy(dst + lane * 8, &d, 8);
                    }
                } else if (ck == 13) {  // CVTDQ2PD: 2 int32 -> 2 double
                    for (int lane = 0; lane < 2; ++lane) {
                        int32_t iv = 0;
                        memcpy(&iv, srcb + lane * 4, 4);
                        const double d = static_cast<double>(iv);
                        memcpy(dst + lane * 8, &d, 8);
                    }
                } else {  // CVTPD2DQ / CVTTPD2DQ: 2 double -> 2 int32 (low 8)
                    const bool truncate = (ck == 15);
                    for (int lane = 0; lane < 2; ++lane) {
                        double d = 0.0;
                        memcpy(&d, srcb + lane * 8, 8);
                        const int32_t iv = truncate
                                ? static_cast<int32_t>(d)
                                : static_cast<int32_t>(std::lrint(d));
                        memcpy(dst + lane * 4, &iv, 4);
                    }
                }
                if (!storeXmm(0, dst)) return Flow::Fail;
                return Flow::Next;
            }
        }
    }

    // B4.4 shuffles, unpacks, packs (SHUFPS/SHUFPD/PSHUFD/PSHUFHW/PSHUFLW/
    // UNPCKLPS/UNPCKHPS/UNPCKLPD/UNPCKHPD/PUNPCKLBW/PUNPCKHBW/PUNPCKLWD/
    // PUNPCKHWD/PUNPCKLDQ/PUNPCKHDQ/PUNPCKLQDQ/PUNPCKHQDQ/PACKSSWB/PACKSSDW/
    // PACKUSWB).
    {
        auto shufKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_SHUFPS: return 0;
                case ZYDIS_MNEMONIC_SHUFPD: return 1;
                case ZYDIS_MNEMONIC_PSHUFD: return 2;
                case ZYDIS_MNEMONIC_PSHUFHW: return 3;
                case ZYDIS_MNEMONIC_PSHUFLW: return 4;
                case ZYDIS_MNEMONIC_UNPCKLPS: return 5;
                case ZYDIS_MNEMONIC_UNPCKHPS: return 6;
                case ZYDIS_MNEMONIC_UNPCKLPD: return 7;
                case ZYDIS_MNEMONIC_UNPCKHPD: return 8;
                case ZYDIS_MNEMONIC_PUNPCKLBW: return 9;
                case ZYDIS_MNEMONIC_PUNPCKHBW: return 10;
                case ZYDIS_MNEMONIC_PUNPCKLWD: return 11;
                case ZYDIS_MNEMONIC_PUNPCKHWD: return 12;
                case ZYDIS_MNEMONIC_PUNPCKLDQ: return 13;
                case ZYDIS_MNEMONIC_PUNPCKHDQ: return 14;
                case ZYDIS_MNEMONIC_PUNPCKLQDQ: return 15;
                case ZYDIS_MNEMONIC_PUNPCKHQDQ: return 16;
                case ZYDIS_MNEMONIC_PACKSSWB: return 17;
                case ZYDIS_MNEMONIC_PACKSSDW: return 18;
                case ZYDIS_MNEMONIC_PACKUSWB: return 19;
                default: return -1;
            }
        };
        const int k = shufKind(m);
        if (k >= 0) {
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            uint8_t out[16];
            memset(out, 0, 16);
            if (k <= 4) {
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                if (k == 0 || k == 1) {  // SHUFPS/SHUFPD
                    const int e = (k == 0) ? 4 : 2;
                    for (int j = 0; j < e; ++j) {
                        const uint64_t f = (imm >> (2 * j)) & 3u;
                        const uint8_t* base = (j < e / 2) ? dst : srcb;
                        memcpy(out + j * 4, base + f * 4, 4);
                    }
                } else if (k == 2) {  // PSHUFD
                    for (int j = 0; j < 4; ++j) {
                        const uint64_t f = (imm >> (2 * j)) & 3u;
                        memcpy(out + j * 4, srcb + f * 4, 4);
                    }
                } else if (k == 3) {  // PSHUFHW
                    for (int j = 0; j < 4; ++j) {
                        const uint64_t f = (imm >> (2 * j)) & 3u;
                        memcpy(out + (j + 4) * 2, srcb + (f + 4) * 2, 2);
                    }
                    memcpy(out, dst, 8);
                } else {  // PSHUFLW
                    for (int j = 0; j < 4; ++j) {
                        const uint64_t f = (imm >> (2 * j)) & 3u;
                        memcpy(out + j * 2, srcb + f * 2, 2);
                    }
                    memcpy(out + 8, dst + 8, 8);
                }
            } else if (k >= 5 && k <= 8) {  // UNPCKLPS/HPS/LPD/HPD
                uint8_t* lo = (k == 5 || k == 7) ? dst : (dst + 8);
                uint8_t* sl = (k == 5 || k == 7) ? srcb : (srcb + 8);
                if (k <= 6) {
                    for (int j = 0; j < 2; ++j) {
                        memcpy(out + j * 8, lo + j * 4, 4);
                        memcpy(out + j * 8 + 4, sl + j * 4, 4);
                    }
                } else {
                    for (int j = 0; j < 2; ++j) {
                        memcpy(out + j * 8, lo + j * 8, 8);
                        memcpy(out + j * 8 + 8, sl + j * 8, 8);
                    }
                }
            } else if (k >= 9 && k <= 16) {  // PUNPCKL/H* and PUNPCKL/HQDQ
                uint8_t* lo = (k % 2 == 1) ? dst : (dst + 8);
                uint8_t* sl = (k % 2 == 1) ? srcb : (srcb + 8);
                int esz;
                int e;
                switch (k) {
                    case 9: case 10: esz = 1; e = 8; break;
                    case 11: case 12: esz = 2; e = 4; break;
                    case 13: case 14: esz = 4; e = 2; break;
                    default: esz = 8; e = 1; break;
                }
                for (int j = 0; j < e; ++j) {
                    memcpy(out + j * 2 * esz, lo + j * esz, esz);
                    memcpy(out + j * 2 * esz + esz, sl + j * esz, esz);
                }
            } else {  // PACKSSWB/PACKSSDW/PACKUSWB
                const int esz = (k == 18) ? 2 : 1;
                const int n = 16 / esz;
                for (int j = 0; j < n; ++j) {
                    const uint8_t* sp = (j < n / 2) ? dst : srcb;
                    const int off = (j < n / 2) ? j * esz : (j - n / 2) * esz;
                    if (esz == 1) {
                        int v = static_cast<int8_t>(sp[off]);
                        if (k == 19) {
                            if (v < 0) v = 0;
                            if (v > 255) v = 255;
                            out[j] = static_cast<uint8_t>(v);
                        } else {
                            if (v < -128) v = -128;
                            if (v > 127) v = 127;
                            out[j] = static_cast<uint8_t>(static_cast<int8_t>(v));
                        }
                    } else {
                        int v = 0;
                        memcpy(&v, sp + off, 2);
                        v = static_cast<int16_t>(v);
                        if (v < -32768) v = -32768;
                        if (v > 32767) v = 32767;
                        memcpy(out + j * 2, &v, 2);
                    }
                }
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B4.5 packed integer arithmetic, compare, shift (PADDB/W/D/Q, PSUBB/W/D/Q,
    // PMULLW/PMULLD, PMINUB/PMINUW/PMINUD/PMAXUB/PMAXUW/PMAXUD, PAVGB/PAVGW,
    // PCMPEQB/W/D/Q, PCMPGTB/W/D/Q, PSLLW/D/Q, PSRLW/D/Q, PSRAW/D, PSLLDQ/PSRLDQ,
    // PMADDWD, PSADBW, PMOVMSKB, MOVMSKPS/MOVMSKPD).
    {
        auto intKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_PADDB: return 0;
                case ZYDIS_MNEMONIC_PADDW: return 1;
                case ZYDIS_MNEMONIC_PADDD: return 2;
                case ZYDIS_MNEMONIC_PADDQ: return 3;
                case ZYDIS_MNEMONIC_PSUBB: return 4;
                case ZYDIS_MNEMONIC_PSUBW: return 5;
                case ZYDIS_MNEMONIC_PSUBD: return 6;
                case ZYDIS_MNEMONIC_PSUBQ: return 7;
                case ZYDIS_MNEMONIC_PMULLW: return 8;
                case ZYDIS_MNEMONIC_PMULLD: return 9;
                case ZYDIS_MNEMONIC_PMINUB: return 10;
                case ZYDIS_MNEMONIC_PMINUW: return 11;
                case ZYDIS_MNEMONIC_PMINUD: return 12;
                case ZYDIS_MNEMONIC_PMAXUB: return 13;
                case ZYDIS_MNEMONIC_PMAXUW: return 14;
                case ZYDIS_MNEMONIC_PMAXUD: return 15;
                case ZYDIS_MNEMONIC_PAVGB: return 16;
                case ZYDIS_MNEMONIC_PAVGW: return 17;
                case ZYDIS_MNEMONIC_PCMPEQB: return 18;
                case ZYDIS_MNEMONIC_PCMPEQW: return 19;
                case ZYDIS_MNEMONIC_PCMPEQD: return 20;
                case ZYDIS_MNEMONIC_PCMPEQQ: return 21;
                case ZYDIS_MNEMONIC_PCMPGTB: return 22;
                case ZYDIS_MNEMONIC_PCMPGTW: return 23;
                case ZYDIS_MNEMONIC_PCMPGTD: return 24;
                case ZYDIS_MNEMONIC_PCMPGTQ: return 25;
                case ZYDIS_MNEMONIC_PSLLW: return 26;
                case ZYDIS_MNEMONIC_PSLLD: return 27;
                case ZYDIS_MNEMONIC_PSLLQ: return 28;
                case ZYDIS_MNEMONIC_PSRLW: return 29;
                case ZYDIS_MNEMONIC_PSRLD: return 30;
                case ZYDIS_MNEMONIC_PSRLQ: return 31;
                case ZYDIS_MNEMONIC_PSRAW: return 32;
                case ZYDIS_MNEMONIC_PSRAD: return 33;
                case ZYDIS_MNEMONIC_PSLLDQ: return 34;
                case ZYDIS_MNEMONIC_PSRLDQ: return 35;
                case ZYDIS_MNEMONIC_PMADDWD: return 36;
                case ZYDIS_MNEMONIC_PSADBW: return 37;
                case ZYDIS_MNEMONIC_PMOVMSKB: return 38;
                case ZYDIS_MNEMONIC_MOVMSKPS: return 39;
                case ZYDIS_MNEMONIC_MOVMSKPD: return 40;
                case ZYDIS_MNEMONIC_PADDSB: return 41;
                case ZYDIS_MNEMONIC_PADDSW: return 42;
                case ZYDIS_MNEMONIC_PADDUSB: return 43;
                case ZYDIS_MNEMONIC_PADDUSW: return 44;
                case ZYDIS_MNEMONIC_PSUBSB: return 45;
                case ZYDIS_MNEMONIC_PSUBSW: return 46;
                case ZYDIS_MNEMONIC_PSUBUSB: return 47;
                case ZYDIS_MNEMONIC_PMULHW: return 48;
                case ZYDIS_MNEMONIC_PMULHUW: return 49;
                case ZYDIS_MNEMONIC_PMULUDQ: return 50;
                case ZYDIS_MNEMONIC_PMINSW: return 51;
                case ZYDIS_MNEMONIC_PMAXSW: return 52;
                default: return -1;
            }
        };
        const int k = intKind(m);
        if (k >= 0) {
            // MOVMSKPS/MOVMSKPD/PMOVMSKB write a GPR. The later packed
            // arithmetic kinds (41+) must fall through to their own branch.
            if (k >= 38 && k <= 40) {
                // Operand 0 is the destination GPR; the XMM source is operand 1.
                uint8_t srcb[16];
                if (!loadXmm(1, srcb)) return Flow::Fail;
                uint64_t r = 0;
                if (k == 38) {
                    for (int j = 0; j < 16; ++j)
                        if (srcb[j] & 0x80u) r |= (1ull << j);
                } else {
                    const int n = (k == 39) ? 4 : 2;
                    const int esz = (k == 39) ? 4 : 8;
                    for (int j = 0; j < n; ++j) {
                        uint8_t tmp[8];
                        memcpy(tmp, srcb + j * esz, esz);
                        if (tmp[esz - 1] & 0x80u) r |= (1ull << j);
                    }
                }
                Loc dloc;
                if (!locate(ops[0], dloc)) return Flow::Fail;
                if (!store(dloc, r)) return Flow::Fail;
                return Flow::Next;
            }
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            // Shift-by-xmm count is in the low 64 bits of srcb.
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            uint8_t out[16];
            memcpy(out, dst, 16);
            auto laneOp = [&](int esz, int lanes, auto fn) {
                for (int j = 0; j < lanes; ++j) {
                    const int off = j * esz;
                    if (esz == 1) {
                        const uint8_t av = dst[off];
                        const uint8_t bv = srcb[off];
                        out[off] = fn(av, bv);
                    } else if (esz == 2) {
                        uint16_t av = 0;
                        uint16_t bv = 0;
                        memcpy(&av, dst + off, 2);
                        memcpy(&bv, srcb + off, 2);
                        const uint16_t r = fn(av, bv);
                        memcpy(out + off, &r, 2);
                    } else if (esz == 4) {
                        uint32_t av = 0;
                        uint32_t bv = 0;
                        memcpy(&av, dst + off, 4);
                        memcpy(&bv, srcb + off, 4);
                        const uint32_t r = fn(av, bv);
                        memcpy(out + off, &r, 4);
                    } else {
                        uint64_t av = 0;
                        uint64_t bv = 0;
                        memcpy(&av, dst + off, 8);
                        memcpy(&bv, srcb + off, 8);
                        const uint64_t r = fn(av, bv);
                        memcpy(out + off, &r, 8);
                    }
                }
            };
            if (k >= 0 && k <= 3) {
                laneOp(1 << (k & 3), 16 >> (k & 3),
                       [](uint64_t av, uint64_t bv) { return static_cast<uint8_t>(av + bv); });
            } else if (k >= 4 && k <= 7) {
                const int e = k - 4;
                laneOp(1 << e, 16 >> e,
                       [](uint64_t av, uint64_t bv) { return static_cast<uint8_t>(av - bv); });
            } else if (k == 8) {
                laneOp(2, 8, [](uint64_t av, uint64_t bv) {
                    return static_cast<uint16_t>(static_cast<uint32_t>(av) * static_cast<uint32_t>(bv));
                });
            } else if (k == 9) {
                laneOp(4, 4, [](uint64_t av, uint64_t bv) {
                    return static_cast<uint32_t>(av * bv);
                });
            } else if (k >= 10 && k <= 15) {
                const bool isMax = (k >= 13);
                int esz;
                if (k == 10 || k == 13)
                    esz = 1;
                else if (k == 11 || k == 14)
                    esz = 2;
                else
                    esz = 4;
                const int lanes = 16 / esz;
                if (esz == 4) {
                    laneOp(4, lanes, [isMax](uint64_t av, uint64_t bv) {
                        return isMax ? static_cast<uint32_t>(av > bv ? av : bv)
                                     : static_cast<uint32_t>(av < bv ? av : bv);
                    });
                } else if (esz == 2) {
                    laneOp(2, lanes, [isMax](uint64_t av, uint64_t bv) {
                        return isMax ? static_cast<uint16_t>(av > bv ? av : bv)
                                     : static_cast<uint16_t>(av < bv ? av : bv);
                    });
                } else {
                    laneOp(1, lanes, [isMax](uint64_t av, uint64_t bv) {
                        return isMax ? static_cast<uint8_t>(av > bv ? av : bv)
                                     : static_cast<uint8_t>(av < bv ? av : bv);
                    });
                }
            } else if (k == 16 || k == 17) {
                const bool word = (k == 17);
                laneOp(word ? 2 : 1, word ? 8 : 16, [](uint64_t av, uint64_t bv) {
                    return static_cast<uint8_t>((av + bv + 1) >> 1);
                });
            } else if (k >= 18 && k <= 25) {
                const int e = (k - 18) & 3;  // for EQ: 18..21; GT: 22..25
                const bool gt = (k >= 22);
                const int esz = 1 << (e & 3);
                const int lanes = 16 / esz;
                const bool dword = (esz == 4);
                const bool qword = (esz == 8);
                if (qword) {
                    laneOp(8, lanes, [gt](uint64_t av, uint64_t bv) {
                        const bool eq = av == bv;
                        const bool res = gt ? (static_cast<int64_t>(av) > static_cast<int64_t>(bv)) : eq;
                        return res ? ~0ull : 0ull;
                    });
                } else if (dword) {
                    laneOp(4, lanes, [gt](uint64_t av, uint64_t bv) {
                        const bool res = gt ? (static_cast<int32_t>(av) > static_cast<int32_t>(bv))
                                            : (av == bv);
                        return res ? ~0u : 0u;
                    });
                } else if (esz == 2) {
                    laneOp(2, lanes, [gt](uint64_t av, uint64_t bv) {
                        const bool res = gt ? (static_cast<int16_t>(av) > static_cast<int16_t>(bv))
                                            : (av == bv);
                        return res ? static_cast<uint16_t>(~0u) : 0u;
                    });
                } else {
                    laneOp(1, lanes, [gt](uint64_t av, uint64_t bv) {
                        const bool res = gt ? (static_cast<int8_t>(av) > static_cast<int8_t>(bv))
                                            : (av == bv);
                        return res ? static_cast<uint8_t>(~0u) : 0u;
                    });
                }
            } else if (k >= 26 && k <= 33) {
                uint64_t count = 0;
                memcpy(&count, srcb, 8);
                if (k <= 28) {  // PSLLW/D/Q
                    const int e = k - 26;
                    const int esz = 2 << e;  // W=2, D=4, Q=8 bytes
                    const int lanes = 16 / esz;
                    for (int j = 0; j < lanes; ++j) {
                        const int off = j * esz;
                        if (esz == 1) {
                            out[off] = static_cast<uint8_t>(count >= 8 ? 0 : (dst[off] << count));
                        } else if (esz == 2) {
                            uint16_t v = 0; memcpy(&v, dst + off, 2);
                            v = static_cast<uint16_t>(count >= 16 ? 0 : (v << count));
                            memcpy(out + off, &v, 2);
                        } else if (esz == 4) {
                            uint32_t v = 0; memcpy(&v, dst + off, 4);
                            v = count >= 32 ? 0 : (v << count);
                            memcpy(out + off, &v, 4);
                        } else {
                            uint64_t v = 0; memcpy(&v, dst + off, 8);
                            v = count >= 64 ? 0 : (v << count);
                            memcpy(out + off, &v, 8);
                        }
                    }
                } else if (k <= 31) {  // PSRLW/D/Q
                    const int e = k - 29;
                    const int esz = 2 << e;  // W=2, D=4, Q=8 bytes
                    const int lanes = 16 / esz;
                    for (int j = 0; j < lanes; ++j) {
                        const int off = j * esz;
                        if (esz == 1) {
                            out[off] = static_cast<uint8_t>(count >= 8 ? 0 : (dst[off] >> count));
                        } else if (esz == 2) {
                            uint16_t v = 0; memcpy(&v, dst + off, 2);
                            v = static_cast<uint16_t>(count >= 16 ? 0 : (v >> count));
                            memcpy(out + off, &v, 2);
                        } else if (esz == 4) {
                            uint32_t v = 0; memcpy(&v, dst + off, 4);
                            v = count >= 32 ? 0 : (v >> count);
                            memcpy(out + off, &v, 4);
                        } else {
                            uint64_t v = 0; memcpy(&v, dst + off, 8);
                            v = count >= 64 ? 0 : (v >> count);
                            memcpy(out + off, &v, 8);
                        }
                    }
                } else {  // PSRAW/PSRAD
                    const int esz = (k == 32) ? 2 : 4;
                    const int lanes = 16 / esz;
                    for (int j = 0; j < lanes; ++j) {
                        const int off = j * esz;
                        if (esz == 2) {
                            int16_t v = 0; memcpy(&v, dst + off, 2);
                            v = static_cast<int16_t>(count >= 16 ? (v < 0 ? -1 : 0) : (v >> count));
                            memcpy(out + off, &v, 2);
                        } else {
                            int32_t v = 0; memcpy(&v, dst + off, 4);
                            v = count >= 32 ? (v < 0 ? -1 : 0) : (v >> count);
                            memcpy(out + off, &v, 4);
                        }
                    }
                }
            } else if (k == 34 || k == 35) {  // PSLLDQ/PSRLDQ
                uint64_t count = 0;
                memcpy(&count, srcb, 8);
                if (k == 34) {
                    if (count >= 16) {
                        memset(out, 0, 16);
                    } else if (count > 0) {
                        memmove(out + count, out, 16 - count);
                        memset(out, 0, count);
                    }
                } else {
                    if (count >= 16) {
                        memset(out, 0, 16);
                    } else if (count > 0) {
                        memmove(out, out + count, 16 - count);
                        memset(out + 16 - count, 0, count);
                    }
                }
            } else if (k == 36) {  // PMADDWD
                for (int j = 0; j < 4; ++j) {
                    int16_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
                    memcpy(&a0, dst + j * 4, 2);
                    memcpy(&a1, dst + j * 4 + 2, 2);
                    memcpy(&b0, srcb + j * 4, 2);
                    memcpy(&b1, srcb + j * 4 + 2, 2);
                    const int32_t r = static_cast<int32_t>(a0) * b0 + static_cast<int32_t>(a1) * b1;
                    memcpy(out + j * 4, &r, 4);
                }
            } else if (k == 37) {  // PSADBW
                uint64_t sum = 0;
                for (int j = 0; j < 8; ++j) {
                    const int d = static_cast<int>(dst[j]) - static_cast<int>(srcb[j]);
                    sum += static_cast<uint64_t>(d < 0 ? -d : d);
                }
                memset(out, 0, 8);
                memcpy(out + 8, &sum, 8);
            } else if (k >= 41 && k <= 47) {  // saturating byte/word add/sub
                const bool words = (k == 42 || k == 44 || k == 46);
                const bool subtract = (k >= 45);
                const bool isSigned = (k == 41 || k == 42 || k == 45 || k == 46);
                const int esz = words ? 2 : 1;
                const int lanes = 16 / esz;
                for (int j = 0; j < lanes; ++j) {
                    const int off = j * esz;
                    long long av = 0;
                    long long bv = 0;
                    if (esz == 1) {
                        av = isSigned ? static_cast<int8_t>(dst[off]) : dst[off];
                        bv = isSigned ? static_cast<int8_t>(srcb[off]) : srcb[off];
                    } else {
                        int16_t rawA = 0, rawB = 0;
                        memcpy(&rawA, dst + off, 2);
                        memcpy(&rawB, srcb + off, 2);
                        av = isSigned ? rawA : static_cast<uint16_t>(rawA);
                        bv = isSigned ? rawB : static_cast<uint16_t>(rawB);
                    }
                    long long r = subtract ? av - bv : av + bv;
                    if (isSigned) {
                        const long long lo = esz == 1 ? -128 : -32768;
                        const long long hi = esz == 1 ? 127 : 32767;
                        if (r < lo) r = lo;
                        if (r > hi) r = hi;
                    } else {
                        const long long hi = esz == 1 ? 255 : 65535;
                        if (r < 0) r = 0;
                        if (r > hi) r = hi;
                    }
                    if (esz == 1) {
                        out[off] = static_cast<uint8_t>(r);
                    } else {
                        const uint16_t v = static_cast<uint16_t>(r);
                        memcpy(out + off, &v, 2);
                    }
                }
            } else if (k == 48 || k == 49) {  // PMULHW/PMULHUW: high 16 of product
                const bool isSigned = (k == 48);
                for (int j = 0; j < 8; ++j) {
                    const int off = j * 2;
                    int16_t rawA = 0, rawB = 0;
                    memcpy(&rawA, dst + off, 2);
                    memcpy(&rawB, srcb + off, 2);
                    int32_t r = 0;
                    if (isSigned) {
                        r = (static_cast<int32_t>(rawA) * static_cast<int32_t>(rawB)) >> 16;
                    } else {
                        r = static_cast<int32_t>((static_cast<uint32_t>(static_cast<uint16_t>(rawA)) *
                                                  static_cast<uint32_t>(static_cast<uint16_t>(rawB))) >> 16);
                    }
                    const uint16_t v = static_cast<uint16_t>(r);
                    memcpy(out + off, &v, 2);
                }
            } else if (k == 50) {  // PMULUDQ: two 32x32 -> 64 products
                for (int j = 0; j < 2; ++j) {
                    uint32_t av = 0, bv = 0;
                    memcpy(&av, dst + j * 8, 4);
                    memcpy(&bv, srcb + j * 8, 4);
                    const uint64_t r = static_cast<uint64_t>(av) * bv;
                    memcpy(out + j * 8, &r, 8);
                }
            } else if (k == 51 || k == 52) {  // PMINSW/PMAXSW (signed words)
                const bool isMax = (k == 52);
                for (int j = 0; j < 8; ++j) {
                    const int off = j * 2;
                    int16_t av = 0, bv = 0;
                    memcpy(&av, dst + off, 2);
                    memcpy(&bv, srcb + off, 2);
                    const int16_t r = isMax ? (av > bv ? av : bv) : (av < bv ? av : bv);
                    memcpy(out + off, &r, 2);
                }
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B4.6 remaining moves (MOVLPS/MOVHPS/MOVLHPS/MOVHLPS/MOVNTPS/MOVNTPD/
    // MOVNTDQ/MASKMOVDQU).
    {
        auto mvKind = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_MOVLPS: return 0;
                case ZYDIS_MNEMONIC_MOVHPS: return 1;
                case ZYDIS_MNEMONIC_MOVLHPS: return 2;
                case ZYDIS_MNEMONIC_MOVHLPS: return 3;
                case ZYDIS_MNEMONIC_MOVNTPS: return 4;
                case ZYDIS_MNEMONIC_MOVNTPD: return 5;
                case ZYDIS_MNEMONIC_MOVNTDQ: return 6;
                case ZYDIS_MNEMONIC_MASKMOVDQU: return 7;
                default: return -1;
            }
        };
        const int k = mvKind(m);
        if (k >= 0) {
            if (k == 7) {  // MASKMOVDQU xmm1, xmm2: mask-store xmm1 to [rdi]
                uint8_t data[16];
                uint8_t mask[16];
                if (!loadXmm(0, data)) return Flow::Fail;
                if (!loadXmm(1, mask)) return Flow::Fail;
                uint64_t rdi = 0;
                if (!readReg(ZYDIS_REGISTER_RDI, rdi)) return Flow::Fail;
                for (int j = 0; j < 16; ++j) {
                    if (mask[j] & 0x80u) {
                        if (!writeMem(rdi + j, &data[j], 1)) { memFault(rdi + j); return Flow::Fail; }
                    }
                }
                return Flow::Next;
            }
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            if (k <= 3) {
                uint8_t out[16];
                memcpy(out, dst, 16);
                if (k == 0) {  // MOVLPS: low 64 = src low
                    memcpy(out, srcb, 8);
                } else if (k == 1) {  // MOVHPS: high 64 = src low
                    memcpy(out + 8, srcb, 8);
                } else if (k == 2) {  // MOVLHPS: high 64 = src low 64
                    memcpy(out + 8, srcb, 8);
                } else {  // MOVHLPS: low 64 = src high 64
                    memcpy(out, srcb + 8, 8);
                }
                if (!storeXmm(0, out)) return Flow::Fail;
                return Flow::Next;
            }
            // MOVNTPS/MOVNTPD/MOVNTDQ: store 16 bytes to memory (hint ignored).
            Loc dloc;
            if (!locate(ops[0], dloc)) return Flow::Fail;
            if (dloc.kind != Loc::Kind::Mem) return Flow::Fail;
            if (!writeMem(dloc.addr, dst, 16)) { memFault(dloc.addr); return Flow::Fail; }
            return Flow::Next;
        }
    }

    // B5.1 SSE3 + SSSE3 (HADDPS/HADDPD/HSUBPS/HSUBPD/ADDSUBPS/ADDSUBPD/MOVDDUP/
    // PSHUFB/PHADDW/PHADDD/PHSUBW/PHSUBD/PMADDUBSW/PHSUBSW/PSIGNB/PSIGNW/PSIGND/
    // PALIGNR).
    {
        auto b51 = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_HADDPS: return 0;
                case ZYDIS_MNEMONIC_HADDPD: return 1;
                case ZYDIS_MNEMONIC_HSUBPS: return 2;
                case ZYDIS_MNEMONIC_HSUBPD: return 3;
                case ZYDIS_MNEMONIC_ADDSUBPS: return 4;
                case ZYDIS_MNEMONIC_ADDSUBPD: return 5;
                case ZYDIS_MNEMONIC_MOVDDUP: return 6;
                case ZYDIS_MNEMONIC_PSHUFB: return 7;
                case ZYDIS_MNEMONIC_PHADDW: return 8;
                case ZYDIS_MNEMONIC_PHADDD: return 9;
                case ZYDIS_MNEMONIC_PHSUBW: return 10;
                case ZYDIS_MNEMONIC_PHSUBD: return 11;
                case ZYDIS_MNEMONIC_PMADDUBSW: return 12;
                case ZYDIS_MNEMONIC_PHSUBSW: return 13;
                case ZYDIS_MNEMONIC_PSIGNB: return 14;
                case ZYDIS_MNEMONIC_PSIGNW: return 15;
                case ZYDIS_MNEMONIC_PSIGND: return 16;
                case ZYDIS_MNEMONIC_PALIGNR: return 17;
                default: return -1;
            }
        };
        const int k = b51(m);
        if (k >= 0) {
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            uint8_t out[16];
            memcpy(out, dst, 16);
            if (k <= 5) {  // horizontal add/sub
                const bool pd = (k == 1 || k == 3 || k == 5);
                const bool sub = (k == 2 || k == 3);
                const bool addsub = (k == 4 || k == 5);
                if (pd) {
                    double a0, a1, b0, b1;
                    memcpy(&a0, dst, 8);
                    memcpy(&a1, dst + 8, 8);
                    memcpy(&b0, srcb, 8);
                    memcpy(&b1, srcb + 8, 8);
                    double r0, r1;
                    if (addsub) {
                        r0 = a0 - a1;
                        r1 = b0 + b1;
                    } else {
                        r0 = sub ? (a0 - a1) : (a0 + a1);
                        r1 = sub ? (b0 - b1) : (b0 + b1);
                    }
                    memcpy(out, &r0, 8);
                    memcpy(out + 8, &r1, 8);
                } else {
                    float a[4];
                    float b[4];
                    memcpy(a, dst, 16);
                    memcpy(b, srcb, 16);
                    float r[4];
                    if (addsub) {
                        r[0] = a[0] - a[1];
                        r[1] = a[2] + a[3];
                        r[2] = b[0] - b[1];
                        r[3] = b[2] + b[3];
                    } else {
                        r[0] = sub ? (a[0] - a[1]) : (a[0] + a[1]);
                        r[1] = sub ? (a[2] - a[3]) : (a[2] + a[3]);
                        r[2] = sub ? (b[0] - b[1]) : (b[0] + b[1]);
                        r[3] = sub ? (b[2] - b[3]) : (b[2] + b[3]);
                    }
                    memcpy(out, r, 16);
                }
            } else if (k == 6) {  // MOVDDUP
                memcpy(out + 8, srcb, 8);
            } else if (k == 7) {  // PSHUFB
                for (int j = 0; j < 16; ++j) {
                    out[j] = (srcb[j] & 0x80u) ? 0 : dst[srcb[j] & 0x0Fu];
                }
            } else if (k == 8 || k == 9) {  // PHADDW/PHADDD
                if (k == 8) {
                    for (int j = 0; j < 8; ++j) {
                        const uint8_t* p = (j < 4) ? dst : srcb;
                        int16_t v0 = 0;
                        int16_t v1 = 0;
                        memcpy(&v0, p + (j % 4) * 4, 2);
                        memcpy(&v1, p + (j % 4) * 4 + 2, 2);
                        const int16_t r = static_cast<int16_t>(v0 + v1);
                        memcpy(out + j * 2, &r, 2);
                    }
                } else {
                    for (int j = 0; j < 4; ++j) {
                        const uint8_t* p = (j < 2) ? dst : srcb;
                        const int idx = j % 2;
                        int32_t v0 = 0;
                        int32_t v1 = 0;
                        memcpy(&v0, p + idx * 8, 4);
                        memcpy(&v1, p + idx * 8 + 4, 4);
                        const int32_t r = v0 + v1;
                        memcpy(out + j * 4, &r, 4);
                    }
                }
            } else if (k == 10 || k == 11) {  // PHSUBW/PHSUBD
                if (k == 10) {
                    for (int j = 0; j < 8; ++j) {
                        const uint8_t* p = (j < 4) ? dst : srcb;
                        const int idx = (j % 4) * 4;
                        int16_t v0 = 0;
                        int16_t v1 = 0;
                        memcpy(&v0, p + idx, 2);
                        memcpy(&v1, p + idx + 2, 2);
                        const int16_t r = static_cast<int16_t>(v0 - v1);
                        memcpy(out + j * 2, &r, 2);
                    }
                } else {
                    for (int j = 0; j < 4; ++j) {
                        const uint8_t* p = (j < 2) ? dst : srcb;
                        const int idx = (j % 2) * 8;
                        int32_t v0 = 0;
                        int32_t v1 = 0;
                        memcpy(&v0, p + idx, 4);
                        memcpy(&v1, p + idx + 4, 4);
                        const int32_t r = v0 - v1;
                        memcpy(out + j * 4, &r, 4);
                    }
                }
            } else if (k == 12) {  // PMADDUBSW
                for (int j = 0; j < 8; ++j) {
                    const uint8_t ua0 = dst[j * 2];
                    const uint8_t ua1 = dst[j * 2 + 1];
                    const int8_t sb0 = static_cast<int8_t>(srcb[j * 2]);
                    const int8_t sb1 = static_cast<int8_t>(srcb[j * 2 + 1]);
                    int r = static_cast<int>(ua0) * sb0 + static_cast<int>(ua1) * sb1;
                    if (r > 32767) r = 32767;
                    if (r < -32768) r = -32768;
                    const int16_t rr = static_cast<int16_t>(r);
                    memcpy(out + j * 2, &rr, 2);
                }
            } else if (k == 13) {  // PHSUBSW
                for (int j = 0; j < 8; ++j) {
                    const uint8_t* p = (j < 4) ? dst : srcb;
                    const int idx = (j % 4) * 4;
                    int16_t v0 = 0;
                    int16_t v1 = 0;
                    memcpy(&v0, p + idx, 2);
                    memcpy(&v1, p + idx + 2, 2);
                    int r = static_cast<int>(v0) - static_cast<int>(v1);
                    if (r > 32767) r = 32767;
                    if (r < -32768) r = -32768;
                    const int16_t rr = static_cast<int16_t>(r);
                    memcpy(out + j * 2, &rr, 2);
                }
            } else if (k >= 14 && k <= 16) {  // PSIGNB/W/D
                const int esz = 1 << (k - 14);
                const int lanes = 16 / esz;
                for (int j = 0; j < lanes; ++j) {
                    const int off = j * esz;
                    int sign = 0;
                    if (esz == 1) {
                        sign = static_cast<int8_t>(srcb[off]) < 0 ? -1
                              : (static_cast<int8_t>(srcb[off]) > 0 ? 1 : 0);
                    } else if (esz == 2) {
                        int16_t v = 0;
                        memcpy(&v, srcb + off, 2);
                        sign = v < 0 ? -1 : (v > 0 ? 1 : 0);
                    } else {
                        int32_t v = 0;
                        memcpy(&v, srcb + off, 4);
                        sign = v < 0 ? -1 : (v > 0 ? 1 : 0);
                    }
                    if (esz == 1) {
                        out[off] = static_cast<uint8_t>(sign * static_cast<int8_t>(dst[off]));
                    } else if (esz == 2) {
                        int16_t v = 0;
                        memcpy(&v, dst + off, 2);
                        v = static_cast<int16_t>(sign * v);
                        memcpy(out + off, &v, 2);
                    } else {
                        int32_t v = 0;
                        memcpy(&v, dst + off, 4);
                        v = sign * v;
                        memcpy(out + off, &v, 4);
                    }
                }
            } else if (k == 17) {  // PALIGNR
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm & 0xFFu;
                uint8_t tmp[32];
                memcpy(tmp, dst, 16);
                memcpy(tmp + 16, srcb, 16);
                if (imm >= 32) {
                    memset(out, 0, 16);
                } else {
                    memmove(out, tmp + imm, 16);
                }
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B5.2a SSE4.1 blend/round/dp/ptest (PBLENDW/PBLENDVB/BLENDPS/BLENDPD/
    // BLENDVPS/BLENDVPD/DPPS/DPPD/PTEST/ROUNDPS/ROUNDPD/ROUNDSS/ROUNDSD).
    {
        auto b52a = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_PBLENDW: return 0;
                case ZYDIS_MNEMONIC_PBLENDVB: return 1;
                case ZYDIS_MNEMONIC_BLENDPS: return 2;
                case ZYDIS_MNEMONIC_BLENDPD: return 3;
                case ZYDIS_MNEMONIC_BLENDVPS: return 4;
                case ZYDIS_MNEMONIC_BLENDVPD: return 5;
                case ZYDIS_MNEMONIC_DPPS: return 6;
                case ZYDIS_MNEMONIC_DPPD: return 7;
                case ZYDIS_MNEMONIC_PTEST: return 8;
                case ZYDIS_MNEMONIC_ROUNDPS: return 9;
                case ZYDIS_MNEMONIC_ROUNDPD: return 10;
                case ZYDIS_MNEMONIC_ROUNDSS: return 11;
                case ZYDIS_MNEMONIC_ROUNDSD: return 12;
                default: return -1;
            }
        };
        const int k = b52a(m);
        if (k >= 0) {
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            if (k == 8) {  // PTEST
                uint8_t andv = 0;
                uint8_t andnv = 0;
                for (int j = 0; j < 16; ++j) {
                    andv |= static_cast<uint8_t>(dst[j] & srcb[j]);
                    andnv |= static_cast<uint8_t>(~dst[j] & srcb[j]);
                }
                flags();
                uint64_t& fl = cpu_.rflags;
                fl &= ~((1ull << 6) | (1ull << 0));
                if (andv == 0) fl |= (1ull << 6);
                if (andnv == 0) fl |= (1ull << 0);
                return Flow::Next;
            }
            uint8_t out[16];
            memcpy(out, dst, 16);
            if (k <= 5) {  // blends
                if (k == 0) {  // PBLENDW
                    Loc ploc;
                    if (!locate(ops[2], ploc)) return Flow::Fail;
                    const uint64_t imm = ploc.imm;
                    for (int j = 0; j < 8; ++j) {
                        if ((imm >> j) & 1u) memcpy(out + j * 2, srcb + j * 2, 2);
                    }
                } else if (k == 1) {  // PBLENDVB (mask xmm0)
                    uint8_t mask[16];
                    xmmRead(cpu_, 0, mask);
                    for (int j = 0; j < 16; ++j)
                        if (mask[j] & 0x80u) out[j] = srcb[j];
                } else if (k == 2) {  // BLENDPS
                    Loc ploc;
                    if (!locate(ops[2], ploc)) return Flow::Fail;
                    const uint64_t imm = ploc.imm;
                    for (int j = 0; j < 4; ++j)
                        if ((imm >> j) & 1u) memcpy(out + j * 4, srcb + j * 4, 4);
                } else if (k == 3) {  // BLENDPD
                    Loc ploc;
                    if (!locate(ops[2], ploc)) return Flow::Fail;
                    const uint64_t imm = ploc.imm;
                    for (int j = 0; j < 2; ++j)
                        if ((imm >> j) & 1u) memcpy(out + j * 8, srcb + j * 8, 8);
                } else if (k == 4) {  // BLENDVPS
                    uint8_t mask[16];
                    xmmRead(cpu_, 0, mask);
                    for (int j = 0; j < 4; ++j) {
                        uint8_t top = mask[j * 4 + 3];
                        if (top & 0x80u) memcpy(out + j * 4, srcb + j * 4, 4);
                    }
                } else {  // BLENDVPD
                    uint8_t mask[16];
                    xmmRead(cpu_, 0, mask);
                    for (int j = 0; j < 2; ++j) {
                        uint8_t top = mask[j * 8 + 7];
                        if (top & 0x80u) memcpy(out + j * 8, srcb + j * 8, 8);
                    }
                }
            } else if (k == 6 || k == 7) {  // DPPS/DPPD
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                if (k == 6) {
                    float a[4];
                    float b[4];
                    memcpy(a, dst, 16);
                    memcpy(b, srcb, 16);
                    float sum = 0.0f;
                    for (int j = 0; j < 4; ++j)
                        if ((imm >> j) & 1u) sum += a[j] * b[j];
                    for (int j = 0; j < 4; ++j) memcpy(out + j * 4, &sum, 4);
                } else {
                    double a[2];
                    double b[2];
                    memcpy(a, dst, 16);
                    memcpy(b, srcb, 16);
                    double sum = 0.0;
                    for (int j = 0; j < 2; ++j)
                        if ((imm >> j) & 1u) sum += a[j] * b[j];
                    for (int j = 0; j < 2; ++j) memcpy(out + j * 8, &sum, 8);
                }
            } else {  // ROUNDPS/PD/SS/SD
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                const bool pd = (k == 10);
                const bool scalar = (k >= 11);
                const int lanes = scalar ? 1 : (pd ? 2 : 4);
                int mode = FE_TONEAREST;
                switch (imm & 3u) {
                    case 0: mode = FE_TONEAREST; break;
                    case 1: mode = FE_DOWNWARD; break;
                    case 2: mode = FE_UPWARD; break;
                    default: mode = FE_TOWARDZERO; break;
                }
                const int saved = std::fegetround();
                std::fesetround(mode);
                for (int j = 0; j < lanes; ++j) {
                    if (pd) {
                        double v = 0.0;
                        memcpy(&v, srcb + j * 8, 8);
                        double r = std::nearbyint(v);
                        memcpy(out + j * 8, &r, 8);
                    } else {
                        float v = 0.0f;
                        memcpy(&v, srcb + j * 4, 4);
                        float r = std::nearbyintf(v);
                        memcpy(out + j * 4, &r, 4);
                    }
                }
                std::fesetround(saved);
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B5.2b SSE4.1 extract/insert + integer (EXTRACTPS/INSERTPS/PEXTRB/W/D/Q/
    // PINSRB/W/D/Q/PMULDQ/PMINSB/PMINSD/PMAXSB/PMAXSD/PMPSADBW/PHMINPOSUW/
    // PROTB/W/D/Q).
    {
        auto b52b = [](ZydisMnemonic mm) -> int {
            switch (mm) {
                case ZYDIS_MNEMONIC_EXTRACTPS: return 0;
                case ZYDIS_MNEMONIC_INSERTPS: return 1;
                case ZYDIS_MNEMONIC_PEXTRB: return 2;
                case ZYDIS_MNEMONIC_PEXTRW: return 3;
                case ZYDIS_MNEMONIC_PEXTRD: return 4;
                case ZYDIS_MNEMONIC_PEXTRQ: return 5;
                case ZYDIS_MNEMONIC_PINSRB: return 6;
                case ZYDIS_MNEMONIC_PINSRW: return 7;
                case ZYDIS_MNEMONIC_PINSRD: return 8;
                case ZYDIS_MNEMONIC_PINSRQ: return 9;
                case ZYDIS_MNEMONIC_PMULDQ: return 10;
                case ZYDIS_MNEMONIC_PMINSB: return 11;
                case ZYDIS_MNEMONIC_PMINSD: return 12;
                case ZYDIS_MNEMONIC_PMAXSB: return 13;
                case ZYDIS_MNEMONIC_PMAXSD: return 14;
                case ZYDIS_MNEMONIC_MPSADBW: return 15;
                case ZYDIS_MNEMONIC_PHMINPOSUW: return 16;
                case ZYDIS_MNEMONIC_VPROTB: return 17;
                case ZYDIS_MNEMONIC_VPROTW: return 18;
                case ZYDIS_MNEMONIC_VPROTD: return 19;
                case ZYDIS_MNEMONIC_VPROTQ: return 20;
                default: return -1;
            }
        };
        const int k = b52b(m);
        if (k >= 0) {
            // PEXTR* / EXTRACTPS write a GPR or memory (dest is ops[0]).
            if (k >= 0 && k <= 5) {
                uint8_t srcb[16];
                if (!loadXmm(1, srcb)) return Flow::Fail;
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                uint64_t value = 0;
                int esz = 4;
                if (k == 0) {  // EXTRACTPS
                    const int idx = imm & 3u;
                    uint32_t v = 0;
                    memcpy(&v, srcb + idx * 4, 4);
                    value = v;
                } else if (k == 2) {  // PEXTRB
                    esz = 1;
                    value = srcb[imm & 0xFFu];
                } else if (k == 3) {  // PEXTRW
                    esz = 2;
                    uint16_t v = 0;
                    memcpy(&v, srcb + (imm & 7u) * 2, 2);
                    value = v;
                } else if (k == 4) {  // PEXTRD
                    uint32_t v = 0;
                    memcpy(&v, srcb + (imm & 3u) * 4, 4);
                    value = v;
                } else if (k == 5) {  // PEXTRQ
                    esz = 8;
                    memcpy(&value, srcb + (imm & 1u) * 8, 8);
                } else {  // INSERTPS handled below
                    return Flow::Fail;
                }
                Loc dloc;
                if (!locate(ops[0], dloc)) return Flow::Fail;
                if (dloc.kind == Loc::Kind::Mem) {
                    if (!writeMem(dloc.addr, &value, esz)) { memFault(dloc.addr); return Flow::Fail; }
                } else {
                    if (!store(dloc, value)) return Flow::Fail;
                }
                return Flow::Next;
            }
            if (k == 1) {  // INSERTPS
                uint8_t dst[16];
                if (!loadXmm(0, dst)) return Flow::Fail;
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                const int sel = (imm >> 4) & 3u;
                const int didx = (imm >> 6) & 3u;
                const bool srcIsReg = (xmmIdx(1) >= 0);
                uint8_t srcb[16];
                if (!loadXmm(1, srcb)) return Flow::Fail;
                uint8_t out[16];
                memcpy(out, dst, 16);
                uint32_t ins = 0;
                memcpy(&ins, srcb + sel * 4, 4);
                if (!srcIsReg) {
                    memset(out, 0, 16);
                }
                memcpy(out + didx * 4, &ins, 4);
                if (!storeXmm(0, out)) return Flow::Fail;
                return Flow::Next;
            }
            // PINSR* write back into dst xmm.
            if (k >= 6 && k <= 9) {
                uint8_t dst[16];
                if (!loadXmm(0, dst)) return Flow::Fail;
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                uint64_t v = 0;
                int esz = 4;
                Loc sloc;
                if (!locate(ops[1], sloc)) return Flow::Fail;
                if (sloc.kind == Loc::Kind::Mem) {
                    if (!readMem(sloc.addr, &v, sloc.size)) { memFault(sloc.addr); return Flow::Fail; }
                } else {
                    if (!load(sloc, v)) return Flow::Fail;
                }
                int idx;
                if (k == 6) { esz = 1; idx = imm & 0xFFu; }
                else if (k == 7) { esz = 2; idx = (imm & 7u); }
                else if (k == 8) { esz = 4; idx = imm & 3u; }
                else { esz = 8; idx = imm & 1u; }
                memcpy(dst + idx * esz, &v, esz);
                if (!storeXmm(0, dst)) return Flow::Fail;
                return Flow::Next;
            }
            uint8_t dst[16];
            if (!loadXmm(0, dst)) return Flow::Fail;
            uint8_t srcb[16];
            memset(srcb, 0, 16);
            const int si = xmmIdx(1);
            if (si >= 0) {
                if (!loadXmm(1, srcb)) return Flow::Fail;
            } else if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                // PSLLW/D/Q, PSRLW/D/Q, PSRAW/D xmm, imm8 (0F 71/72/73 groups).
                const uint64_t count = ops[1].imm.value.u & 0xffU;
                memcpy(srcb, &count, sizeof(count));
            } else {
                Loc loc;
                if (!locate(ops[1], loc)) return Flow::Fail;
                if (loc.kind == Loc::Kind::Mem) {
                    if (!readMem(loc.addr, srcb, 16)) { memFault(loc.addr); return Flow::Fail; }
                } else {
                    return Flow::Fail;
                }
            }
            uint8_t out[16];
            memcpy(out, dst, 16);
            if (k == 10) {  // PMULDQ
                for (int j = 0; j < 2; ++j) {
                    int32_t a = 0;
                    int32_t b = 0;
                    memcpy(&a, dst + j * 8, 4);
                    memcpy(&b, srcb + j * 8, 4);
                    const int64_t r = static_cast<int64_t>(a) * static_cast<int64_t>(b);
                    memcpy(out + j * 8, &r, 8);
                }
            } else if (k == 11 || k == 13) {  // PMINSB/PMAXSB
                const bool isMax = (k == 13);
                for (int j = 0; j < 16; ++j) {
                    const int8_t a = static_cast<int8_t>(dst[j]);
                    const int8_t b = static_cast<int8_t>(srcb[j]);
                    out[j] = static_cast<uint8_t>(isMax ? (a > b ? a : b) : (a < b ? a : b));
                }
            } else if (k == 12 || k == 14) {  // PMINSD/PMAXSD
                const bool isMax = (k == 14);
                for (int j = 0; j < 4; ++j) {
                    int32_t a = 0;
                    int32_t b = 0;
                    memcpy(&a, dst + j * 4, 4);
                    memcpy(&b, srcb + j * 4, 4);
                    const int32_t r = isMax ? (a > b ? a : b) : (a < b ? a : b);
                    memcpy(out + j * 4, &r, 4);
                }
            } else if (k == 15) {  // PMPSADBW
                Loc ploc;
                if (!locate(ops[2], ploc)) return Flow::Fail;
                const uint64_t imm = ploc.imm;
                const int off1 = (imm & 3u);
                const int off2 = ((imm >> 2) & 1u) * 4;
                for (int j = 0; j < 8; ++j) {
                    uint16_t sum = 0;
                    for (int b = 0; b < 4; ++b) {
                        const int ia = off1 + b;
                        const int ib = off2 + (j * 4) + b;
                        const int d = static_cast<int>(dst[ia]) - static_cast<int>(srcb[ib]);
                        sum += static_cast<uint16_t>(d < 0 ? -d : d);
                    }
                    memcpy(out + j * 2, &sum, 2);
                }
            } else if (k == 16) {  // PHMINPOSUW
                uint16_t best = 0xFFFFu;
                int bestIdx = 0;
                for (int j = 0; j < 8; ++j) {
                    uint16_t v = 0;
                    memcpy(&v, srcb + j * 2, 2);
                    if (v < best) { best = v; bestIdx = j; }
                }
                memset(out, 0, 16);
                memcpy(out, &best, 2);
                out[2] = static_cast<uint8_t>(bestIdx);
            } else {  // PROTB/W/D/Q
                uint64_t count = 0;
                const int esz = 1 << (k - 17);
                const int lanes = 16 / esz;
                Loc ploc;
                if (!locate(ops[1], ploc)) return Flow::Fail;
                if (ploc.kind == Loc::Kind::Imm) {
                    count = ploc.imm;
                } else {
                    memcpy(&count, srcb, 8);
                }
                const int bits = esz * 8;
                count &= (bits - 1);
                if (count != 0) {
                    for (int j = 0; j < lanes; ++j) {
                    const int off = j * esz;
                    if (esz == 1) {
                        out[off] = static_cast<uint8_t>((dst[off] << count) | (dst[off] >> (bits - count)));
                    } else if (esz == 2) {
                        uint16_t v = 0;
                        memcpy(&v, dst + off, 2);
                        v = static_cast<uint16_t>((v << count) | (v >> (bits - count)));
                        memcpy(out + off, &v, 2);
                    } else if (esz == 4) {
                        uint32_t v = 0;
                        memcpy(&v, dst + off, 4);
                        v = (v << count) | (v >> (bits - count));
                        memcpy(out + off, &v, 4);
                    } else {
                        uint64_t v = 0;
                        memcpy(&v, dst + off, 8);
                        v = (v << count) | (v >> (bits - count));
                        memcpy(out + off, &v, 8);
                    }
                }
                }
            }
            if (!storeXmm(0, out)) return Flow::Fail;
            return Flow::Next;
        }
    }

    // B5.3 SSE4.2 (CRC32, PCMPESTRI/PCMPESTRM/PCMPISTRI/PCMPISTRM).
    if (m == ZYDIS_MNEMONIC_CRC32) {
        Loc dl;
        if (!locate(ops[0], dl)) return Flow::Fail;
        Loc sl;
        if (!locate(ops[1], sl)) return Flow::Fail;
        uint64_t src = 0;
        if (!load(sl, src)) return Flow::Fail;
        const int esz = static_cast<int>(sl.size);
        auto crc8 = [](uint32_t crc, uint8_t b) -> uint32_t {
            crc ^= b;
            for (int i = 0; i < 8; ++i)
                crc = (crc >> 1) ^ (0x82F63B78u & static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u)));
            return crc;
        };
        if (dl.size >= 8) {
            uint64_t c = 0;
            if (!load(dl, c)) return Flow::Fail;
            for (int i = 0; i < esz; ++i) {
                c ^= static_cast<uint64_t>(static_cast<uint8_t>(src >> (i * 8)));
                for (int b = 0; b < 8; ++b)
                    c = (c >> 1) ^ (0x82F63B78ull & static_cast<uint64_t>(-static_cast<int64_t>(c & 1u)));
            }
            if (!store(dl, c)) return Flow::Fail;
        } else {
            uint64_t crcValue = 0;
            if (!load(dl, crcValue)) return Flow::Fail;
            uint32_t crc = static_cast<uint32_t>(crcValue);
            for (int i = 0; i < esz; ++i)
                crc = crc8(crc, static_cast<uint8_t>(src >> (i * 8)));
            if (!store(dl, static_cast<uint64_t>(crc))) return Flow::Fail;
        }
        return Flow::Next;
    }
    if (m == ZYDIS_MNEMONIC_PCMPISTRI || m == ZYDIS_MNEMONIC_PCMPISTRM) {
        materialize();
        uint8_t a[16];
        uint8_t b[16];
        if (!loadXmm(0, a)) return Flow::Fail;
        if (!loadXmm(1, b)) return Flow::Fail;
        Loc ploc;
        if (!locate(ops[2], ploc)) return Flow::Fail;
        const uint64_t imm = ploc.imm;
        const bool words = (imm & 1u) != 0;
        const bool signedMode = (imm & 2u) != 0;
        const int esz = words ? 2 : 1;
        const int n = 16 / esz;
        const int mode = (imm >> 2) & 3u;       // 0 equal any, 1 ranges, 2 equal each, 3 equal ordered
        const int polarity = (imm >> 4) & 3u;    // 0 pos, 1 neg, 2 masked pos, 3 masked neg
        const bool bit6 = (imm & 0x40u) != 0;   // I: first/last index; M: bit/byte mask
        const bool indexForm = (m == ZYDIS_MNEMONIC_PCMPISTRI);

        auto readElem = [&](const uint8_t* p, int i) -> uint32_t {
            if (words) {
                uint16_t v = 0;
                std::memcpy(&v, p + i * 2, 2);
                return v;
            }
            return p[i];
        };
        auto toSigned = [&](uint32_t v) -> int32_t {
            if (!signedMode) return (int32_t)v;
            if (words) return (int32_t)(int16_t)v;
            return (int32_t)(int8_t)v;
        };

        // implicit lengths: index of first null element (null is invalid)
        int lenA = n;
        int lenB = n;
        for (int i = 0; i < n; ++i) {
            if (readElem(a, i) == 0) { lenA = i; break; }
        }
        for (int i = 0; i < n; ++i) {
            if (readElem(b, i) == 0) { lenB = i; break; }
        }

        auto aValid = [&](int i) -> bool { return i >= 0 && i < n && i < lenA; };
        auto bValid = [&](int i) -> bool { return i >= 0 && i < n && i < lenB; };
        auto cmpElem = [&](int bIdx, int aIdx) -> bool {
            // BoolRes for the given aggregation is computed by caller; this handles
            // the raw arithmetic comparison for equality/ranges.
            uint32_t av = (aIdx >= 0 && aIdx < n) ? readElem(a, aIdx) : 0u;
            uint32_t bv = (bIdx >= 0 && bIdx < n) ? readElem(b, bIdx) : 0u;
            if (mode == 1) { // ranges: a provides bounds [2k,2k+1]
                if (aIdx % 2 == 0) {
                    return toSigned(bv) >= toSigned(av);
                } else {
                    return toSigned(bv) <= toSigned(av);
                }
            }
            return av == bv;
        };
        auto overrideCmp = [&](bool rawCmp, bool aV, bool bV) -> bool {
            if (!aV && !bV) {
                // invalid/invalid
                if (mode == 2 || mode == 3) return true; // equal each / equal ordered force true
                return false;
            }
            if (!aV && bV) {
                if (mode == 3) return true; // equal ordered
                return false;
            }
            if (aV && !bV) {
                return false;
            }
            return rawCmp;
        };

        // Aggregate into IntRes1 (per b index, for modes 0/1/3; per index for mode 2)
        std::vector<uint8_t> intRes1(n, 0);
        if (mode == 0) { // equal any: b[j] equals any a[i]
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    bool raw = cmpElem(j, i);
                    if (overrideCmp(raw, aValid(i), bValid(j))) {
                        intRes1[j] = 1;
                        break;
                    }
                }
            }
        } else if (mode == 1) { // ranges: b[j] in any [a[2k], a[2k+1]]
            for (int j = 0; j < n; ++j) {
                for (int k = 0; k + 1 < n; k += 2) {
                    bool rawLo = cmpElem(j, k);   // b >= a[k]
                    bool rawHi = cmpElem(j, k + 1); // b <= a[k+1]
                    bool aV = aValid(k) && aValid(k + 1);
                    bool bV = bValid(j);
                    bool raw = rawLo && rawHi;
                    if (overrideCmp(raw, aV, bV)) {
                        intRes1[j] = 1;
                        break;
                    }
                }
            }
        } else if (mode == 2) { // equal each
            for (int i = 0; i < n; ++i) {
                bool raw = cmpElem(i, i);
                intRes1[i] = overrideCmp(raw, aValid(i), bValid(i)) ? 1 : 0;
            }
        } else { // mode 3 equal ordered: substring search a in b
            for (int j = 0; j < n; ++j) {
                int res = 1;
                for (int i = 0; i <= n - 1 - j; ++i) {
                    int k = j + i;
                    bool raw = cmpElem(k, i);
                    if (!overrideCmp(raw, aValid(i), bValid(k))) {
                        res = 0;
                        break;
                    }
                }
                intRes1[j] = (uint8_t)res;
            }
        }

        // Polarity -> IntRes2
        uint16_t intRes2 = 0;
        for (int i = 0; i < n; ++i) {
            uint8_t bit = intRes1[i];
            if (polarity == 1) {
                bit ^= 1;
            } else if (polarity == 3) {
                if (bValid(i)) bit ^= 1;
            }
            if (bit) intRes2 |= (uint16_t)(1u << i);
        }

        // flags
        uint64_t f = cpu_.rflags & ~kArithmeticFlags;
        if (intRes2 != 0) f |= kFlagCarry;
        if (lenB < n) f |= kFlagZero;
        if (lenA < n) f |= kFlagSign;
        if (intRes2 & 1u) f |= kFlagOverflow;
        // AF/PF cleared (not set)

        if (indexForm) {
            uint64_t idx = 0;
            if (intRes2 == 0) {
                idx = (uint64_t)n;
            } else if (bit6) { // most significant set bit
                int t = n - 1;
                while (t >= 0 && ((intRes2 >> t) & 1u) == 0) --t;
                idx = (t < 0) ? (uint64_t)n : (uint64_t)t;
            } else { // least significant set bit
                int t = 0;
                while (t < n && ((intRes2 >> t) & 1u) == 0) ++t;
                idx = (t >= n) ? (uint64_t)n : (uint64_t)t;
            }
            if (!writeReg(ZYDIS_REGISTER_ECX, idx)) {
                cpu_.rflags = f;
                return Flow::Fail;
            }
            cpu_.rflags = f;
            return Flow::Next;
        } else {
            uint8_t out[16];
            std::memset(out, 0, 16);
            if (!bit6) {
                std::memcpy(out, &intRes2, 2);
            } else {
                for (int i = 0; i < n; ++i) {
                    if (intRes2 & (1u << i)) {
                        if (words) {
                            uint16_t v = 0xFFFFu;
                            std::memcpy(out + i * 2, &v, 2);
                        } else {
                            out[i] = 0xFFu;
                        }
                    }
                }
            }
            if (!storeXmm(0, out)) {
                cpu_.rflags = f;
                return Flow::Fail;
            }
            cpu_.rflags = f;
            return Flow::Next;
        }
    }

    // For anything else SSE, return unsupported
    return unsupported(), Flow::Fail;
}

X64RunResult runX64Exec(rottr_cpu& cpu, const X64GuestMemory& memory,
                        uint64_t instructionBudget) {
    Executor executor(cpu, memory);
    return executor.run(instructionBudget);
}

uint64_t x64ExecFusedBranchCount() {
    return g_fusedBranches;
}

bool x64ExecIsDefaultBackend() {
#ifdef ROTTR_X64_EXEC
    return true;
#else
    return false;
#endif
}

bool x64ExecutorSupportsMnemonic(const char* mnemonic) {
    if (mnemonic == nullptr) return false;
    // A3: the census passes Zydis' mnemonic strings, which are lower-case in
    // the pinned decoder; accept either case so a decoder change cannot turn
    // every supported instruction into "executor_supported": false.
    std::string lowered(mnemonic);
    for (char& c : lowered)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    mnemonic = lowered.c_str();
    if (x64VexMnemonicSupported(mnemonic)) return true;

    static const std::unordered_set<std::string> supported = {
        "adc", "add", "and", "andps", "bsr", "call", "cdq", "cdqe", "clc",
        "cld", "cli", "cmc", "cmp", "cwde",
        "cmpxchg", "cmpxchg16b", "cqo", "dec", "div", "idiv", "imul", "inc",
        "ja", "jae", "jb", "jbe", "jc", "je", "jg", "jge", "jl", "jle",
        "jmp", "jna", "jnae", "jnb", "jnbe", "jnc", "jne", "jng", "jnge",
        "jnl", "jnle", "jno", "jnp", "jns", "jnz", "jo", "jp", "jpe", "jpo",
        "js", "jz", "lea", "leave", "loop", "loope", "loopne", "mov", "movsx",
        "movsxd", "movzx", "mul", "neg", "nop", "not", "or", "pop", "popfq",
        "push", "pushfq", "ret", "sal", "sar", "sbb", "shl", "shr", "sub",
        "test", "xchg", "xadd", "xor", "xorps", "int3", "movd", "movsd",
        "movss", "pand", "por", "psubusw", "pxor", "popcnt", "lzcnt", "tzcnt",
        "addss", "addsd", "subss", "subsd", "mulss", "mulsd", "divss", "divsd",
        "sqrtss", "sqrtsd", "minss", "minsd", "maxss", "maxsd", "rcpss",
        "rsqrtss", "addps", "addpd", "subps", "subpd", "mulps", "mulpd",
        "divps", "divpd", "sqrtps", "sqrtpd", "minps", "minpd", "maxps",
        "maxpd", "movaps", "movups", "movapd", "movupd", "movdqa", "movdqu",
        "cmpps", "cmppd", "cmpss", "cmpsd", "comiss", "ucomiss", "comisd",
        "ucomisd", "cvtsi2ss", "cvtsi2sd", "cvtss2si", "cvttss2si",
        "cvtsd2si", "cvttsd2si", "cvtps2dq", "cvttps2dq", "cvtdq2ps",
        "cvtss2sd", "cvtsd2ss", "cvtpd2ps", "cvtps2pd", "cvtdq2pd",
        "cvtpd2dq", "cvttpd2dq", "shufps", "shufpd", "pshufd", "pshufhw", "pshuflw",
        "unpcklps", "unpckhps", "unpcklpd", "unpckhpd", "punpcklbw",
        "punpckhbw", "punpcklwd", "punpckhwd", "punpckldq", "punpckhdq",
        "punpcklqdq", "punpckhqdq", "packsswb", "packssdw", "packuswb",
        "paddb", "paddw", "paddd", "paddq", "psubb", "psubw", "psubd", "psubq",
        "pmullw", "pmulld", "pminub", "pminuw", "pminud", "pmaxub", "pmaxuw",
        "pmaxud", "pavgb", "pavgw", "pcmpeqb", "pcmpeqw", "pcmpeqd",
        "pcmpeqq", "pcmpgtb", "pcmpgtw", "pcmpgtd", "pcmpgtq", "psllw",
        "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad",
        "pslldq", "psrldq", "pmaddwd", "psadbw", "pmovmskb", "movmskps",
        "movmskpd", "movlps", "movhps", "movlhps", "movhlps", "movntps",
        "movntpd", "movntdq", "maskmovdqu", "haddps", "haddpd", "hsubps",
        "hsubpd", "addsubps", "addsubpd", "movddup", "pshufb", "phaddw",
        "phaddd", "phsubw", "phsubd", "pmaddubsw", "phsubsw", "psignb",
        "psignw", "psignd", "palignr", "pblendw", "pblendvb", "blendps",
        "blendpd", "blendvps", "blendvpd", "dpps", "dppd", "ptest", "roundps",
        "roundpd", "roundss", "roundsd", "extractps", "insertps", "pextrb",
        "pextrw", "pextrd", "pextrq", "pinsrb", "pinsrw", "pinsrd", "pinsrq",
        "pmuldq", "pminsb", "pminsd", "pmaxsb", "pmaxsd", "pmpsadbw",
        "phminposuw", "protb", "protw", "protd", "protq", "crc32", "pcmpistri",
        "pcmpistrm",
        // B1: handlers that existed but were missing from the decoder-facing
        // set, so the census reported them unsupported.
        "andps", "andpd", "andnps", "andnpd", "orps", "orpd", "bsf", "movq",
        "mpsadbw", "ldmxcsr", "stmxcsr", "mfence", "lfence", "sfence", "pause",
        "hlt", "cbw", "cwd", "cmpsb", "cmpsw", "cmpsd", "cmpsq", "lodsb",
        "lodsw", "lodsd", "lodsq", "movsb", "movsw", "movsq", "scasb",
        "scasw", "scasd", "scasq", "stosb", "stosw", "stosd", "stosq",
        "fninit", "fnclex",
        // SSE2 saturating / high-half multiply / signed word min-max.
        "paddsb", "paddsw", "paddusb", "paddusw", "psubsb", "psubsw",
        "psubusb", "pmulhw", "pmulhuw", "pmuludq", "pminsw", "pmaxsw",
        "fld", "fild", "fst", "fstp", "fist", "fistp", "fadd", "faddp",
        "fsub", "fsubp", "fmul", "fmulp", "fdiv", "fdivp", "fchs", "fabs",
        "fsqrt", "fxch", "fucomp", "fucompp", "fcomi", "fucomi", "fnstcw",
        "fnstsw", "fldcw", "fwait", "fxsave", "fxrstor", "f2xm1", "fyl2x",
        "fptan", "fpatan", "fxtract", "fprem", "fprem1", "fscale",
        "andn", "bextr", "blsi", "blsmsk", "blsr", "bzhi", "mulx", "pdep",
        "pext", "rorx", "sarx", "shlx", "shrx", "aesenc", "aesenclast",
        "aesdec", "aesdeclast", "aesimc", "aeskeygenassist", "pclmulqdq",
        "cpuid", "rdtsc", "rdtscp", "xgetbv", "xsetbv", "xsave", "xsaveopt",
        "xrstor", "bswap", "movbe", "seto", "setno", "setb", "setnb", "setz",
        "setnz", "setbe", "setnbe", "sets", "setns", "setp", "setnp", "setl",
        "setnl", "setle", "setnle", "cmovo", "cmovno", "cmovb", "cmovnb",
        "cmovz", "cmovnz", "cmovbe", "cmovnbe", "cmovs", "cmovns", "cmovp",
        "cmovnp", "cmovl", "cmovnl", "cmovle", "cmovnle", "loop", "jrcxz",
        "bt", "bts", "btr", "btc", "rol", "ror", "rcl", "rcr", "shld", "shrd",
        "ud2", "lahf", "sahf", "stc", "std", "enter", "prefetcht0", "prefetcht1",
        "prefetcht2", "prefetchnta", "adcx", "adox"
    };
    return supported.find(mnemonic) != supported.end();
}

}  // namespace rottr
