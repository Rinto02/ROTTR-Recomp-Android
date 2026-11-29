#include "rottr/census.h"

#include "rottr/pe_inspect.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_decode.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rottr {
namespace {

constexpr uint32_t kMaxDirectoryEntries = 65536;
constexpr size_t kMaxPeNameLength = 4096;

struct ImportSymbol {
    std::string dll;
    std::string function;
    uint16_t ordinal = 0;
    bool byOrdinal = false;
};

struct ImageData {
    const CensusImage* input = nullptr;
    PeReport report;
    std::set<std::string> exports;
    std::vector<ImportSymbol> imports;
};

struct InstructionCount {
    std::string mnemonic;
    std::string extension;
    uint64_t count = 0;
    bool supported = false;
};

struct ImageSummary {
    std::string name;
    std::string error;
    bool isX64 = false;
    uint64_t bytes = 0;
    uint64_t instructions = 0;
    uint64_t decodeErrors = 0;
    size_t imports = 0;
};

struct UnresolvedImport {
    std::string image;
    std::string dll;
    std::string function;
};

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string basename(const std::string& value) {
    const size_t slash = value.find_last_of("/\\");
    return lower(value.substr(slash == std::string::npos ? 0 : slash + 1));
}

std::string jsonEscape(const std::string& value) {
    std::ostringstream out;
    for (unsigned char c : value) {
        switch (c) {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (c < 0x20) {
                    constexpr char hex[] = "0123456789abcdef";
                    out << "\\u00" << hex[c >> 4] << hex[c & 0x0f];
                } else {
                    out << static_cast<char>(c);
                }
        }
    }
    return out.str();
}

template <typename T>
bool readValue(const std::vector<uint8_t>& bytes, uint64_t offset, T& value) {
    if (offset > bytes.size() || bytes.size() - static_cast<size_t>(offset) < sizeof(T))
        return false;
    std::memcpy(&value, bytes.data() + static_cast<size_t>(offset), sizeof(T));
    return true;
}

uint64_t rvaToOffset(const ImageData& image, uint32_t rva) {
    for (const PeSection& section : image.report.sections) {
        if (rva >= section.rva && rva - section.rva < section.fileSize) {
            return static_cast<uint64_t>(section.fileOffset) + (rva - section.rva);
        }
    }
    return rva < image.input->bytes.size() ? rva : UINT64_MAX;
}

bool readPeString(const std::vector<uint8_t>& bytes, uint64_t offset, std::string& value) {
    value.clear();
    for (size_t i = 0; i < kMaxPeNameLength; ++i) {
        uint8_t c = 0;
        if (!readValue(bytes, offset + i, c)) return false;
        if (c == 0) return true;
        value.push_back(c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?');
    }
    return false;
}

uint64_t dataDirectoryOffset(const ImageData& image, uint32_t directoryIndex,
                             uint32_t& directoryCount) {
    const auto& bytes = image.input->bytes;
    uint32_t peOffset = 0;
    uint16_t optionalSize = 0;
    if (!readValue(bytes, 0x3c, peOffset) ||
        !readValue(bytes, static_cast<uint64_t>(peOffset) + 20, optionalSize))
        return UINT64_MAX;
    const uint64_t optional = static_cast<uint64_t>(peOffset) + 24;
    const uint64_t countOffset = optional + (image.report.pe32Plus ? 108 : 92);
    if (!readValue(bytes, countOffset, directoryCount) || directoryCount <= directoryIndex)
        return UINT64_MAX;
    const uint64_t entries = optional + (image.report.pe32Plus ? 112 : 96);
    if (entries + static_cast<uint64_t>(directoryIndex + 1) * 8 >
        optional + optionalSize)
        return UINT64_MAX;
    return entries + static_cast<uint64_t>(directoryIndex) * 8;
}

void readExports(ImageData& image) {
    const auto& bytes = image.input->bytes;
    uint32_t directoryCount = 0;
    const uint64_t directory = dataDirectoryOffset(image, 0, directoryCount);
    if (directory == UINT64_MAX) return;
    uint32_t exportRva = 0, exportSize = 0;
    if (!readValue(bytes, directory, exportRva) ||
        !readValue(bytes, directory + 4, exportSize) || exportRva == 0 || exportSize == 0)
        return;
    const uint64_t table = rvaToOffset(image, exportRva);
    if (table == UINT64_MAX) return;

    uint32_t ordinalBase = 0, functionCount = 0, nameCount = 0;
    uint32_t functionsRva = 0, namesRva = 0, ordinalsRva = 0;
    if (!readValue(bytes, table + 16, ordinalBase) ||
        !readValue(bytes, table + 20, functionCount) ||
        !readValue(bytes, table + 24, nameCount) ||
        !readValue(bytes, table + 28, functionsRva) ||
        !readValue(bytes, table + 32, namesRva) ||
        !readValue(bytes, table + 36, ordinalsRva))
        return;
    functionCount = std::min(functionCount, kMaxDirectoryEntries);
    nameCount = std::min(nameCount, kMaxDirectoryEntries);
    const uint64_t names = rvaToOffset(image, namesRva);
    const uint64_t ordinals = rvaToOffset(image, ordinalsRva);
    if (names == UINT64_MAX || ordinals == UINT64_MAX) return;
    for (uint32_t i = 0; i < nameCount; ++i) {
        uint32_t nameRva = 0;
        uint16_t functionIndex = 0;
        if (!readValue(bytes, names + static_cast<uint64_t>(i) * 4, nameRva) ||
            !readValue(bytes, ordinals + static_cast<uint64_t>(i) * 2, functionIndex))
            break;
        if (functionIndex >= functionCount) continue;
        const uint64_t nameOffset = rvaToOffset(image, nameRva);
        if (nameOffset == UINT64_MAX) continue;
        std::string name;
        if (readPeString(bytes, nameOffset, name) && !name.empty())
            image.exports.insert(lower(name));
        image.exports.insert("#" + std::to_string(ordinalBase + functionIndex));
    }
    const uint64_t functions = rvaToOffset(image, functionsRva);
    if (functions == UINT64_MAX) return;
    for (uint32_t i = 0; i < functionCount; ++i) {
        uint32_t functionRva = 0;
        if (!readValue(bytes, functions + static_cast<uint64_t>(i) * 4, functionRva)) break;
        if (functionRva != 0)
            image.exports.insert("#" + std::to_string(ordinalBase + i));
    }
}

void readImports(ImageData& image) {
    const auto& bytes = image.input->bytes;
    uint32_t directoryCount = 0;
    const uint64_t directory = dataDirectoryOffset(image, 1, directoryCount);
    if (directory == UINT64_MAX) return;
    uint32_t importRva = 0, importSize = 0;
    if (!readValue(bytes, directory, importRva) ||
        !readValue(bytes, directory + 4, importSize) || importRva == 0 || importSize == 0)
        return;
    const uint64_t table = rvaToOffset(image, importRva);
    if (table == UINT64_MAX) return;
    const uint32_t maxDescriptors = std::min<uint32_t>(importSize / 20 + 1, 1024);
    for (uint32_t i = 0; i < maxDescriptors; ++i) {
        const uint64_t descriptor = table + static_cast<uint64_t>(i) * 20;
        uint32_t lookupRva = 0, nameRva = 0, addressRva = 0;
        if (!readValue(bytes, descriptor, lookupRva) ||
            !readValue(bytes, descriptor + 12, nameRva) ||
            !readValue(bytes, descriptor + 16, addressRva))
            break;
        if (nameRva == 0) break;
        const uint32_t thunkRva = lookupRva != 0 ? lookupRva : addressRva;
        if (thunkRva == 0) continue;
        const uint64_t nameOffset = rvaToOffset(image, nameRva);
        if (nameOffset == UINT64_MAX) continue;
        std::string dll;
        if (!readPeString(bytes, nameOffset, dll) || dll.empty()) continue;
        const uint64_t thunks = rvaToOffset(image, thunkRva);
        if (thunks == UINT64_MAX) continue;
        const uint64_t width = image.report.pe32Plus ? 8 : 4;
        for (uint32_t thunkIndex = 0; thunkIndex < kMaxDirectoryEntries; ++thunkIndex) {
            const uint64_t thunkOffset = thunks + static_cast<uint64_t>(thunkIndex) * width;
            uint64_t value = 0;
            if (image.report.pe32Plus) {
                if (!readValue(bytes, thunkOffset, value)) break;
            } else {
                uint32_t narrow = 0;
                if (!readValue(bytes, thunkOffset, narrow)) break;
                value = narrow;
            }
            if (value == 0) break;
            ImportSymbol symbol;
            symbol.dll = dll;
            const uint64_t ordinalMask = image.report.pe32Plus ? (1ULL << 63) : (1ULL << 31);
            if ((value & ordinalMask) != 0) {
                symbol.byOrdinal = true;
                symbol.ordinal = static_cast<uint16_t>(value & 0xffff);
                symbol.function = "#" + std::to_string(symbol.ordinal);
            } else {
                const uint64_t importByName = rvaToOffset(image, static_cast<uint32_t>(value));
                if (importByName == UINT64_MAX) continue;
                if (!readPeString(bytes, importByName + 2, symbol.function) ||
                    symbol.function.empty())
                    continue;
            }
            image.imports.push_back(std::move(symbol));
        }
    }
}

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
    // B4.1 scalar float SSE/SSE2 arithmetic; B4.2 packed arithmetic + compares.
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
    // B6.2 x87 loads/stores/arithmetic.
    static const std::unordered_set<std::string> supportedX87 = {
        "fld", "fild", "fst", "fstp", "fist", "fistp",
        "fadd", "faddp", "fsub", "fsubp", "fmul", "fmulp", "fdiv", "fdivp",
        "fchs", "fabs", "fsqrt", "fxch",
        "fucomp", "fucompp", "fcomi", "fucomi",
        "fnstcw", "fnstsw", "fldcw", "fwait", "fxsave", "fxrstor",
        "f2xm1", "fyl2x", "fptan", "fpatan", "fxtract", "fprem", "fprem1", "fscale"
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
    // B7.2 VEX-encoded forms (AVX/AVX2 ISA extension).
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

void scanCode(ImageData& image, std::map<std::pair<std::string, std::string>, InstructionCount>& counts,
              ImageSummary& summary) {
    for (const PeSection& section : image.report.sections) {
        if (!section.executable || section.fileOffset >= image.input->bytes.size()) continue;
        const size_t available = image.input->bytes.size() - section.fileOffset;
        const size_t length = std::min<size_t>(section.fileSize, available);
        const uint8_t* data = image.input->bytes.data() + section.fileOffset;
        size_t offset = 0;
        while (offset < length) {
            X64Instruction decoded{};
            const X64DecodeStatus status =
                x64DecodeBytes(data + offset, length - offset, decoded);
            if (status != X64DecodeStatus::Ok) {
                ++summary.decodeErrors;
                ++offset;
                continue;
            }
            const ZydisDecodedInstruction& instruction = decoded.info;
            const char* mnemonicValue = ZydisMnemonicGetString(instruction.mnemonic);
            const char* extensionValue = ZydisISAExtGetString(instruction.meta.isa_ext);
            const std::string mnemonic = mnemonicValue == nullptr ? "unknown" : mnemonicValue;
            const std::string extension = extensionValue == nullptr ? "unknown" : extensionValue;
            const auto key = std::make_pair(mnemonic, extension);
            auto& count = counts[key];
            count.mnemonic = mnemonic;
            count.extension = extension;
            count.supported = supportedMnemonic(mnemonic, extension);
            ++count.count;
            ++summary.instructions;
            offset += instruction.length;
        }
    }
}

void scanDllStrings(const ImageData& image, std::set<std::string>& values) {
    const auto& bytes = image.input->bytes;
    for (const PeSection& section : image.report.sections) {
        if (section.name != ".rdata" && section.name != ".data") continue;
        if (section.fileOffset >= bytes.size()) continue;
        const size_t length = std::min<size_t>(
            section.fileSize, bytes.size() - section.fileOffset);
        const size_t end = static_cast<size_t>(section.fileOffset) + length;
        std::string ascii;
        for (size_t i = section.fileOffset; i < end; ++i) {
            const uint8_t c = bytes[i];
            if (c >= 0x20 && c < 0x7f) {
                ascii.push_back(static_cast<char>(c));
            } else {
                const std::string lowered = lower(ascii);
                if (lowered.find(".dll") != std::string::npos) values.insert(ascii);
                ascii.clear();
            }
        }
        const std::string lowered = lower(ascii);
        if (lowered.find(".dll") != std::string::npos) values.insert(ascii);

        for (size_t i = section.fileOffset; i + 1 < end; ++i) {
            std::string wide;
            size_t cursor = i;
            while (cursor + 1 < end && bytes[cursor] >= 0x20 && bytes[cursor] < 0x7f &&
                   bytes[cursor + 1] == 0) {
                wide.push_back(static_cast<char>(bytes[cursor]));
                cursor += 2;
            }
            if (lower(wide).find(".dll") != std::string::npos) values.insert(wide);
            if (cursor > i) i = cursor - 1;
        }
    }
}

}  // namespace

CensusResult analyzeCensus(const std::vector<CensusImage>& inputs) {
    CensusResult result;
    std::vector<ImageData> images;
    images.reserve(inputs.size());
    for (const CensusImage& input : inputs) {
        ImageData image;
        image.input = &input;
        image.report = inspectPe(input.bytes.data(), input.bytes.size());
        if (image.report.error.empty()) {
            readExports(image);
            readImports(image);
        }
        images.push_back(std::move(image));
    }

    std::map<std::pair<std::string, std::string>, InstructionCount> counts;
    std::vector<ImageSummary> summaries;
    std::set<std::string> dllStrings;
    std::vector<UnresolvedImport> unresolved;
    std::unordered_map<std::string, std::set<std::string>> exportsByDll;
    for (const ImageData& image : images) {
        if (image.report.error.empty())
            exportsByDll[basename(image.input->name)] = image.exports;
    }

    ensureHostModulesRegistered();
    for (ImageData& image : images) {
        ImageSummary summary;
        summary.name = image.input->name;
        summary.bytes = image.input->bytes.size();
        summary.imports = image.imports.size();
        summary.isX64 = image.report.isX64();
        if (!image.report.error.empty()) {
            summary.error = image.report.error;
            summaries.push_back(std::move(summary));
            continue;
        }

        if (summary.isX64) scanCode(image, counts, summary);
        scanDllStrings(image, dllStrings);
        for (const ImportSymbol& symbol : image.imports) {
            const std::string dll = basename(symbol.dll);
            bool resolved = false;
            const auto localExports = exportsByDll.find(dll);
            if (localExports != exportsByDll.end()) {
                resolved = localExports->second.find(lower(symbol.function)) !=
                           localExports->second.end();
            }
            if (!resolved) {
                resolved = resolveHostExport(symbol.dll, symbol.function, symbol.ordinal,
                                             symbol.byOrdinal) != 0;
            }
            if (!resolved)
                unresolved.push_back({image.input->name, symbol.dll, symbol.function});
        }
        ++result.imagesAnalyzed;
        result.instructionsDecoded += summary.instructions;
        summaries.push_back(std::move(summary));
    }

    std::map<std::string, uint64_t> unsupported;
    std::map<std::string, uint64_t> extensions;
    for (const auto& entry : counts) {
        extensions[entry.second.extension] += entry.second.count;
        if (!entry.second.supported)
            unsupported[entry.second.mnemonic] += entry.second.count;
    }
    std::vector<std::pair<std::string, uint64_t>> topUnsupported(
        unsupported.begin(), unsupported.end());
    std::sort(topUnsupported.begin(), topUnsupported.end(),
              [](const auto& left, const auto& right) {
                  if (left.second != right.second) return left.second > right.second;
                  return left.first < right.first;
              });

    std::ostringstream json;
    json << "{\n  \"schema_version\": 1,\n"
         << "  \"images_analyzed\": " << result.imagesAnalyzed << ",\n"
         << "  \"instructions_decoded\": " << result.instructionsDecoded << ",\n"
         << "  \"decode_failures\": ";
    uint64_t decodeFailures = 0;
    for (const ImageSummary& summary : summaries) decodeFailures += summary.decodeErrors;
    json << decodeFailures << ",\n  \"images\": [";
    for (size_t i = 0; i < summaries.size(); ++i) {
        const ImageSummary& summary = summaries[i];
        json << (i == 0 ? "\n" : ",\n")
             << "    {\"name\": \"" << jsonEscape(summary.name) << "\", "
             << "\"bytes\": " << summary.bytes << ", "
             << "\"is_x64\": " << (summary.isX64 ? "true" : "false") << ", "
             << "\"instructions_decoded\": " << summary.instructions << ", "
             << "\"decode_failures\": " << summary.decodeErrors << ", "
             << "\"imports\": " << summary.imports;
        if (!summary.error.empty())
            json << ", \"error\": \"" << jsonEscape(summary.error) << '"';
        json << '}';
    }
    if (!summaries.empty()) json << '\n';
    json << "  ],\n  \"isa_extensions\": [";
    size_t index = 0;
    for (const auto& extension : extensions) {
        json << (index++ == 0 ? "\n" : ",\n")
             << "    {\"name\": \"" << jsonEscape(extension.first)
             << "\", \"count\": " << extension.second << '}';
    }
    if (!extensions.empty()) json << '\n';
    json << "  ],\n  \"instruction_counts\": [";
    index = 0;
    for (const auto& entry : counts) {
        json << (index++ == 0 ? "\n" : ",\n")
             << "    {\"mnemonic\": \"" << jsonEscape(entry.second.mnemonic)
             << "\", \"isa_extension\": \"" << jsonEscape(entry.second.extension)
             << "\", \"count\": " << entry.second.count
             << ", \"executor_supported\": "
             << (entry.second.supported ? "true" : "false") << '}';
    }
    if (!counts.empty()) json << '\n';
    json << "  ],\n  \"unsupported_mnemonics_top\": [";
    const size_t topLimit = std::min<size_t>(40, topUnsupported.size());
    for (size_t i = 0; i < topLimit; ++i) {
        json << (i == 0 ? "\n" : ",\n")
             << "    {\"mnemonic\": \"" << jsonEscape(topUnsupported[i].first)
             << "\", \"count\": " << topUnsupported[i].second << '}';
    }
    if (topLimit != 0) json << '\n';
    json << "  ],\n  \"unresolved_imports\": [";
    for (size_t i = 0; i < unresolved.size(); ++i) {
        json << (i == 0 ? "\n" : ",\n")
             << "    {\"image\": \"" << jsonEscape(unresolved[i].image)
             << "\", \"dll\": \"" << jsonEscape(unresolved[i].dll)
             << "\", \"function\": \"" << jsonEscape(unresolved[i].function) << "\"}";
    }
    if (!unresolved.empty()) json << '\n';
    json << "  ],\n  \"dll_strings\": [";
    index = 0;
    for (const std::string& dll : dllStrings)
        json << (index++ == 0 ? "\n" : ",\n")
             << "    \"" << jsonEscape(dll) << '"';
    if (!dllStrings.empty()) json << '\n';
    json << "  ]\n}\n";
    result.json = json.str();

    std::ostringstream summary;
    summary << "Census complete: " << result.imagesAnalyzed << " PE image(s), "
            << result.instructionsDecoded << " instruction(s), "
            << unresolved.size() << " unresolved import(s).\n\n"
            << "Top unsupported mnemonics (up to 40):\n";
    if (topLimit == 0) {
        summary << "  None detected.\n";
    } else {
        for (size_t i = 0; i < topLimit; ++i)
            summary << "  " << topUnsupported[i].first << " - "
                    << topUnsupported[i].second << '\n';
    }
    result.summary = summary.str();
    return result;
}

}  // namespace rottr
