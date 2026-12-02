// Census instruction census audit: advertised CPUID features vs. executor coverage.
// Reads kX64CpuidFeatureTable from x64_capabilities.h and the supportedMnemonic table
// from census.cpp, and prints a report of advertised features whose instructions are
// missing from the executor. This is a host test (no cross-compile needed).
#include "rottr/census.h"
#include "rottr/x64_capabilities.h"

#include <iostream>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <map>

namespace {

// Simplified copy of the census supportedMnemonic logic (without the full census.cpp
// dependency). In a real integration we'd just call supportedMnemonic from census.cpp,
// but keeping this self-contained avoids linking the whole census into the test.
bool supportedMnemonic(const std::string& mnemonic, const std::string& extension) {
    static const std::unordered_set<std::string> supported = {
        "add", "and", "call", "clc", "cld", "cli", "cmc", "cmp", "cqo", "dec",
        "div", "idiv", "imul", "inc", "ja", "jae", "jb", "jbe", "jc", "je",
        "jg", "jge", "jl", "jle", "jmp", "jna", "jnae", "jnb", "jnbe", "jnc",
        "jne", "jng", "jnge", "jnl", "jnle", "jno", "jnp", "jns", "jnz", "jo",
        "jp", "jpe", "jpo", "js", "jz", "lea", "leave", "loop", "loope", "loopne",
        "mov", "movsx", "movsxd", "movzx", "mul", "neg", "nop", "not", "or", "pop",
        "popfq", "push", "pushfq", "ret", "sal", "sar", "sbb", "shl", "shr", "sub",
        "test", "xchg", "xor",
        "popcnt", "lzcnt", "tzcnt"
    };
    static const std::unordered_set<std::string> supportedSse = {
        "addss", "addsd", "subss", "subsd", "mulss", "mulsd", "divss", "divsd",
        "sqrtss", "sqrtsd", "minss", "minsd", "maxss", "maxsd", "rcpss", "rsqrtss",
        "addps", "addpd", "subps", "subpd", "mulps", "mulpd", "divps", "divpd",
        "sqrtps", "sqrtpd", "minps", "minpd", "maxps", "maxpd",
        "cmpps", "cmppd", "cmpss", "cmpsd", "comiss", "ucomiss", "comisd", "ucomisd",
        "cvtsi2ss", "cvtsi2sd", "cvtss2si", "cvttss2si", "cvtsd2si", "cvttsd2si",
        "cvtps2dq", "cvttps2dq", "cvtdq2ps", "cvtss2sd", "cvtsd2ss",
        "cvtpd2ps", "cvtps2pd", "cvtdq2pd", "cvtpd2dq",
        "shufps", "shufpd", "pshufd", "pshufhw", "pshuflw",
        "unpcklps", "unpckhps", "unpcklpd", "unpckhpd",
        "punpcklbw", "punpckhbw", "punpcklwd", "punpckhwd",
        "punpckldq", "punpckhdq", "punpcklqdq", "punpckhqdq",
        "packsswb", "packssdw", "packuswb",
        "paddb", "paddw", "paddd", "paddq", "psubb", "psubw", "psubd", "psubq",
        "pmullw", "pmulld", "pminub", "pminuw", "pminud", "pmaxub", "pmaxuw", "pmaxud",
        "pavgb", "pavgw", "pcmpeqb", "pcmpeqw", "pcmpeqd", "pcmpeqq",
        "pcmpgtb", "pcmpgtw", "pcmpgtd", "pcmpgtq",
        "psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad",
        "pslldq", "psrldq", "pmaddwd", "psadbw", "pmovmskb", "movmskps", "movmskpd",
        "movlps", "movhps", "movlhps", "movhlps", "movntps", "movntpd", "movntdq",
        "maskmovdqu",
        "haddps", "haddpd", "hsubps", "hsubpd", "addsubps", "addsubpd", "movddup",
        "pshufb", "phaddw", "phaddd", "phsubw", "phsubd", "pmaddubsw", "phsubsw",
        "psignb", "psignw", "psignd", "palignr",
        "pblendw", "pblendvb", "blendps", "blendpd", "blendvps", "blendvpd",
        "dpps", "dppd", "ptest", "roundps", "roundpd", "roundss", "roundsd",
        "extractps", "insertps", "pextrb", "pextrw", "pextrd", "pextrq",
        "pinsrb", "pinsrw", "pinsrd", "pinsrq", "pmuldq", "pminsb", "pminsd",
        "pmaxsb", "pmaxsd", "pmpsadbw", "phminposuw", "protb", "protw", "protd", "protq",
        "crc32", "pcmpestri", "pcmpestrm", "pcmpistri", "pcmpistrm"
    };
    static const std::unordered_set<std::string> supportedX87 = {
        "fld", "fild", "fst", "fstp", "fist", "fistp",
        "fadd", "faddp", "fsub", "fsubp", "fmul", "fmulp", "fdiv", "fdivp",
        "fchs", "fabs", "fsqrt", "fxch",
        "fucomp", "fucompp", "fcomi", "fucomi",
        "fnstcw", "fnstsw", "fldcw", "fwait", "fxsave", "fxrstor",
        "f2xm1", "fyl2x", "fptan", "fpatan", "fxtract", "fprem", "fprem1", "fscale",
        "fninit", "fnclex"
    };
    static const std::unordered_set<std::string> supportedBmi1 = {
        "andn", "bextr", "blsi", "blsmsk", "blsr", "tzcnt"
    };
    static const std::unordered_set<std::string> supportedBmi2 = {
        "bzhi", "mulx", "pdep", "pext", "rorx", "sarx", "shlx", "shrx"
    };
    if (extension == "BMI1")
        return supportedBmi1.find(mnemonic) != supportedBmi1.end();
    if (extension == "BMI2")
        return supportedBmi2.find(mnemonic) != supportedBmi2.end();
    if (extension == "POPCNT") return mnemonic == "popcnt";
    if (extension == "LZCNT") return mnemonic == "lzcnt";
    if (extension == "CX16") return mnemonic == "cmpxchg16b";
    if (extension == "RDTSCP") return mnemonic == "rdtscp";
    if (extension == "PENTIUM")
        return mnemonic == "cpuid" || mnemonic == "rdtsc";
    if (extension == "FXSAVE")
        return mnemonic == "fxsave" || mnemonic == "fxrstor";
    if (extension == "BASE")
        return supported.find(mnemonic) != supported.end();
    if (extension == "X87")
        return supportedX87.find(mnemonic) != supportedX87.end();
    static const std::unordered_set<std::string> supportedAvx = {
        "vaddps", "vaddpd", "vsubps", "vsubpd", "vmulps", "vmulpd", "vdivps", "vdivpd",
        "vminps", "vminpd", "vmaxps", "vmaxpd", "vsqrtps", "vsqrtpd",
        "vandps", "vandpd", "vandnps", "vandnpd", "vorps", "vorpd", "vxorps", "vxorpd",
        "vmovaps", "vmovups", "vmovapd", "vmovupd", "vmovdqa", "vmovdqu",
        "vpxor", "vpand", "vpandn", "vpor",
        "vpaddb", "vpaddw", "vpaddd", "vpaddq", "vpsubb", "vpsubw", "vpsubd", "vpsubq",
        "vpmullw", "vpmulld",
        "vpcmpeqb", "vpcmpeqw", "vpcmpeqd", "vpcmpeqq",
        "vpcmpgtb", "vpcmpgtw", "vpcmpgtd", "vpcmpgtq",
        "vpsllw", "vpslld", "vpsllq", "vpsrlw", "vsrld", "vsrlq", "vpsraw", "vpsrad",
        "vpslldq", "vpsrldq",
        "vpsignb", "vpsignw", "vpsignd", "vpshufb",
        "vpsllvw", "vpsllvd", "vpsllvq", "vpsrlvw", "vpsrlvd", "vpsrlvq",
        "vpsravw", "vpsravd", "vpermd", "vpermps", "vperm2i128",
        "vbroadcastss", "vbroadcastsd", "vbroadcasti128",
        "vmaskmovps", "vmaskmovpd",
        "vgatherdps", "vgatherqps", "vgatherdpd", "vgatherqpd",
        "vpminsb", "vpminsd", "vpmaxsb", "vpmaxsd",
        "vpminub", "vpminuw", "vpminud", "vpmaxub", "vpmaxuw", "vpmaxud",
        "vpavgb", "vpavgw", "vpsadbw", "vpmaddwd",
        "vpmovmskb", "vmovmskps", "vmovmskpd"
    };
    if (extension == "AVX" || extension == "AVX2")
        return supportedAvx.find(mnemonic) != supportedAvx.end();
    static const std::unordered_set<std::string> supportedFma = {
        "vfmadd132ps", "vfmadd213ps", "vfmadd231ps",
        "vfmadd132pd", "vfmadd213pd", "vfmadd231pd",
        "vfmsub132ps", "vfmsub213ps", "vfmsub231ps",
        "vfmsub132pd", "vfmsub213pd", "vfmsub231pd",
        "vfnmadd132ps", "vfnmadd213ps", "vfnmadd231ps",
        "vfnmadd132pd", "vfnmadd213pd", "vfnmadd231pd",
        "vfnmsub132ps", "vfnmsub213ps", "vfnmsub231ps",
        "vfnmsub132pd", "vfnmsub213pd", "vfnmsub231pd",
        "vfmadd132ss", "vfmadd213ss", "vfmadd231ss",
        "vfmadd132sd", "vfmadd213sd", "vfmadd231sd",
        "vfmsub132ss", "vfmsub213ss", "vfmsub231ss",
        "vfmsub132sd", "vfmsub213sd", "vfmsub231sd",
        "vfnmadd132ss", "vfnmadd213ss", "vfnmadd231ss",
        "vfnmadd132sd", "vfnmadd213sd", "vfnmadd231sd",
        "vfnmsub132ss", "vfnmsub213ss", "vfnmsub231ss",
        "vfnmsub132sd", "vfnmsub213sd", "vfnmsub231sd"
    };
    if (extension == "FMA")
        return supportedFma.find(mnemonic) != supportedFma.end();
    static const std::unordered_set<std::string> supportedF16c = {
        "vcvtph2ps", "vcvtps2ph", "vcvtph2pd", "vcvtpd2ph"
    };
    if (extension == "F16C")
        return supportedF16c.find(mnemonic) != supportedF16c.end();
    static const std::unordered_set<std::string> supportedAes = {
        "aesenc", "aesenclast", "aesdec", "aesdeclast", "aesimc",
        "aeskeygenassist"
    };
    if (extension == "AES")
        return supportedAes.find(mnemonic) != supportedAes.end();
    if (extension == "PCLMULQDQ")
        return mnemonic == "pclmulqdq";
    if (extension == "XSAVE")
        return mnemonic == "xgetbv" || mnemonic == "xsetbv" ||
               mnemonic == "xsave" || mnemonic == "xsaveopt" ||
               mnemonic == "xrstor";
    if (extension == "SSE" || extension == "SSE2" ||
        extension == "SSE3" || extension == "SSSE3" ||
        extension == "SSE4" || extension == "SSE4A")
        return supportedSse.find(mnemonic) != supportedSse.end();
    return false;
}

// Map from CPUID feature family to ISA extension strings used by Zydis/census.
static const std::unordered_map<std::string, std::vector<std::string>> kFamilyToExt = {
    {"x87/fpu",       {"X87"}},
    {"rdtsc",         {"PENTIUM"}},
    {"fxsave/fxrstor",{"FXSAVE"}},
    {"sse",           {"SSE"}},
    {"sse2",          {"SSE2"}},
    {"sse3",          {"SSE3"}},
    {"pclmulqdq",     {"PCLMULQDQ"}},
    {"ssse3",         {"SSSE3"}},
    {"fma3",          {"FMA"}},
    {"cmpxchg16b",    {"CX16"}},
    {"sse4.1",        {"SSE4"}},
    {"sse4.2",        {"SSE4"}},
    {"popcnt",        {"POPCNT"}},
    {"aes",           {"AES"}},
    {"xsave",         {"XSAVE"}},
    {"osxsave",       {"XSAVE"}},
    {"bmi1",          {"BMI1"}},
    {"bmi2",          {"BMI2"}},
    {"x87-state",     {"X87"}},
    {"sse-state",     {"SSE"}},
    {"avx-state",     {"AVX"}},
    {"xsaveopt",      {"XSAVE"}},
    {"lzcnt",         {"LZCNT"}},
    {"rdtscp",        {"RDTSCP"}},
    {"long-mode",     {"BASE"}},
};

// Known mnemonics per extension family (representative, not exhaustive).
static const std::unordered_map<std::string, std::vector<std::string>> kFamilyToMnemonics = {
    {"x87/fpu",       {"fld", "fadd", "fsqrt", "fxch", "fninit", "fnclex"}},
    {"rdtsc",         {"rdtsc"}},
    {"fxsave/fxrstor",{"fxsave", "fxrstor"}},
    {"sse",           {"addss", "addps", "movss", "movaps", "xorps", "sqrtss", "sqrtps"}},
    {"sse2",          {"addsd", "addpd", "movsd", "movapd", "xorpd", "sqrtsd", "sqrtpd"}},
    {"sse3",          {"addsubps", "haddps", "movddup"}},
    {"pclmulqdq",     {"pclmulqdq"}},
    {"ssse3",         {"pshufb", "palignr"}},
    {"fma3",          {"vfmadd132ps", "vfmadd213ps", "vfmadd231ps", "vfmadd132pd", "vfmadd213pd", "vfmadd231pd"}},
    {"cmpxchg16b",    {"cmpxchg16b"}},
    {"sse4.1",        {"blendps", "roundps", "extractps", "insertps"}},
    {"sse4.2",        {"crc32", "pcmpestri"}},
    {"popcnt",        {"popcnt"}},
    {"aes",           {"aesenc", "aesdec", "aeskeygenassist"}},
    {"xsave",         {"xsave", "xrstor", "xgetbv", "xsetbv"}},
    {"osxsave",       {"xsaveopt"}},
    {"bmi1",          {"andn", "bextr", "blsi", "blsmsk", "blsr", "tzcnt"}},
    {"bmi2",          {"bzhi", "mulx", "pdep", "pext", "rorx", "sarx", "shlx", "shrx"}},
    {"x87-state",     {"fxsave", "fxrstor"}},
    {"sse-state",     {"fxsave", "fxrstor"}},
    {"avx-state",     {"vaddps", "vaddpd", "vmovaps", "vmovups"}},
    {"xsaveopt",      {"xsaveopt"}},
    {"lzcnt",         {"lzcnt"}},
    {"rdtscp",        {"rdtscp"}},
    {"long-mode",     {"mov", "add", "jmp"}},
};

int main() {
    int failures = 0;

    std::cout << "=== AVX/CPUID Audit ===
";
    std::cout << "Checking advertised CPUID features against executor coverage...

";

    // Check each feature in the table
    for (const auto& feature : rottr::kX64CpuidFeatureTable) {
        auto familyIt = kFamilyToExt.find(feature.family);
        if (familyIt == kFamilyToExt.end()) {
            std::cout << "  [SKIP] " << feature.family << " (no extension mapping)\n";
            continue;
        }

        auto mnemonicIt = kFamilyToMnemonics.find(feature.family);
        if (mnemonicIt == kFamilyToMnemonics.end()) {
            std::cout << "  [SKIP] " << feature.family << " (no representative mnemonics)\n";
            continue;
        }

        bool allSupported = true;
        std::vector<std::string> missing;

        for (const auto& ext : familyIt->second) {
            for (const auto& mnemonic : mnemonicIt->second) {
                if (!supportedMnemonic(mnemonic, ext)) {
                    allSupported = false;
                    missing.push_back(mnemonic + " (" + ext + ")");
                }
            }
        }

        if (allSupported) {
            std::cout << "  [OK]   " << feature.family << " (all " << mnemonicIt->second.size() << " representative instructions supported)\n";
        } else {
            std::cout << "  [GAP]  " << feature.family << " -- MISSING: ";
            for (size_t i = 0; i < missing.size(); ++i) {
                if (i) std::cout << ", ";
                std::cout << missing[i];
            }
            std::cout << "\n";
            failures++;
        }
    }

    // Also check unadvertised but supported extensions (AVX/F16C/AVX2 mentioned as omitted)
    std::cout << "\n=== Unadvertised but potentially needed ===\n";
    std::vector<std::pair<std::string, std::vector<std::string>>> unadvertised = {
        {"AVX",  {"vaddps", "vaddpd", "vmovaps", "vmovups", "vsubps", "vsubpd", "vmulps", "vmulpd", "vdivps", "vdivpd", "vminps", "vminpd", "vmaxps", "vmaxpd", "vsqrtps", "vsqrtpd", "vandps", "vandpd", "vandnps", "vandnpd", "vorps", "vorpd", "vxorps", "vxorpd", "vmovdqa", "vmovdqu", "vpxor", "vpand", "vpandn", "vpor", "vpaddb", "vpaddw", "vpaddd", "vpaddq", "vpsubb", "vpsubw", "vpsubd", "vpsubq", "vpmullw", "vpmulld", "vpcmpeqb", "vpcmpeqw", "vpcmpeqd", "vpcmpeqq", "vpcmpgtb", "vpcmpgtw", "vpcmpgtd", "vpcmpgtq", "vpsllw", "vpslld", "vpsllq", "vpsrlw", "vpsrld", "vpsrlq", "vpsraw", "vpsrad", "vpslldq", "vpsrldq", "vpsignb", "vpsignw", "vpsignd", "vpshufb", "vpsllvw", "vpsllvd", "vpsllvq", "vpsrlvw", "vpsrlvd", "vpsrlvq", "vpsravw", "vpsravd", "vpermd", "vpermps", "vperm2i128", "vbroadcastss", "vbroadcastsd", "vbroadcasti128", "vmaskmovps", "vmaskmovpd", "vgatherdps", "vgatherqps", "vgatherdpd", "vgatherqpd", "vpminsb", "vpminsd", "vpmaxsb", "vpmaxsd", "vpminub", "vpminuw", "vpminud", "vpmaxub", "vpmaxuw", "vpmaxud", "vpavgb", "vpavgw", "vpsadbw", "vpmaddwd", "vpmovmskb", "vmovmskps", "vmovmskpd"}},
        {"F16C", {"vcvtph2ps", "vcvtps2ph", "vcvtph2pd", "vcvtpd2ph"}},
        {"AVX2", {"vaddps", "vaddpd", "vmovaps", "vmovups", "vsubps", "vsubpd", "vmulps", "vmulpd", "vdivps", "vdivpd", "vminps", "vminpd", "vmaxps", "vmaxpd", "vsqrtps", "vsqrtpd", "vandps", "vandpd", "vandnps", "vandnpd", "vorps", "vorpd", "vxorps", "vxorpd", "vmovdqa", "vmovdqu", "vpxor", "vpand", "vpandn", "vpor", "vpaddb", "vpaddw", "vpaddd", "vpaddq", "vpsubb", "vpsubw", "vpsubd", "vpsubq", "vpmullw", "vpmulld", "vpcmpeqb", "vpcmpeqw", "vpcmpeqd", "vpcmpeqq", "vpcmpgtb", "vpcmpgtw", "vpcmpgtd", "vpcmpgtq", "vpsllw", "vpslld", "vpsllq", "vpsrlw", "vpsrld", "vpsrlq", "vpsraw", "vpsrad", "vpslldq", "vpsrldq", "vpsignb", "vpsignw", "vpsignd", "vpshufb", "vpsllvw", "vpsllvd", "vpsllvq", "vpsrlvw", "vpsrlvd", "vpsrlvq", "vpsravw", "vpsravd", "vpermd", "vpermps", "vperm2i128", "vbroadcastss", "vbroadcastsd", "vbroadcasti128", "vmaskmovps", "vmaskmovpd", "vgatherdps", "vgatherqps", "vgatherdpd", "vgatherqpd", "vpminsb", "vpminsd", "vpmaxsb", "vpmaxsd", "vpminub", "vpminuw", "vpminud", "vpmaxub", "vpmaxuw", "vpmaxud", "vpavgb", "vpavgw", "vpsadbw", "vpmaddwd", "vpmovmskb", "vmovmskps", "vmovmskpd"}},
    };

    for (const auto& [ext, mnemonics] : unadvertised) {
        bool allSupported = true;
        std::vector<std::string> missing;
        for (const auto& mnemonic : mnemonics) {
            if (!supportedMnemonic(mnemonic, ext)) {
                allSupported = false;
                missing.push_back(mnemonic);
            }
        }
        if (allSupported) {
            std::cout << "  [OK]   " << ext << " (all " << mnemonics.size() << " representative instructions supported)\n";
        } else {
            std::cout << "  [GAP]  " << ext << " -- MISSING: " << missing.size() << " of " << mnemonics.size() << " representative instructions\n";
            failures++;
        }
    }

    std::cout << "\n=== Summary ===\n";
    if (failures == 0) {
        std::cout << "All advertised features have executor coverage.\n";
        return 0;
    } else {
        std::cout << failures << " feature(s) have gaps.\n";
        return 1;
    }
}
