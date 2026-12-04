#include "pe_fixture.h"

#include "rottr/census.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

bool censusMarksSupported(const std::string& json, const char* mnemonic) {
    const std::string marker =
            std::string("\"mnemonic\": \"") + mnemonic + "\"";
    const size_t markerPosition = json.find(marker);
    if (markerPosition == std::string::npos) return false;
    const size_t rowStart = json.rfind('{', markerPosition);
    const size_t rowEnd = json.find('}', markerPosition);
    if (rowStart == std::string::npos || rowEnd == std::string::npos) return false;
    return json.substr(rowStart, rowEnd - rowStart)
                   .find("\"executor_supported\": true") != std::string::npos;
}

}  // namespace

int main() {
    pe_fixture::Builder image(0x140000000ULL, 0x3000, 0x1000);
    image.entry(0x1000);
    image.section(".text", 0x1000, 0x200, 0x400, 0x200, 0x60000020U);
    std::fill(image.file.begin() + 0x400, image.file.begin() + 0x600, 0x90);
    constexpr uint8_t code[] = {
        0xb8, 0x01, 0, 0, 0,  // mov eax, 1
        0xf9,                  // stc
        0x11, 0xd8,            // adc eax, ebx
        0x0f, 0x28, 0xc1,      // movaps xmm0, xmm1
        0xf3, 0x0f, 0x10, 0xc1, // movss xmm0, xmm1
        0xf2, 0x0f, 0x10, 0xc1, // movsd xmm0, xmm1
        0x0f, 0x57, 0xc1,       // xorps xmm0, xmm1
        0x66, 0x0f, 0x6e, 0xc0, // movd xmm0, eax
        0x66, 0x0f, 0xef, 0xc1, // pxor xmm0, xmm1
        0x99,                   // cdq
        0x48, 0x98,             // cdqe
        0x98,                   // cwde
        0x0f, 0xbd, 0xc3,       // bsr eax, ebx
        0x66, 0x0f, 0xeb, 0xc1, // por xmm0, xmm1
        0x66, 0x0f, 0xdb, 0xc1, // pand xmm0, xmm1
        0x0f, 0x54, 0xc1,       // andps xmm0, xmm1
        0x66, 0x0f, 0xd9, 0xc1, // psubusw xmm0, xmm1
        0xc5, 0xf8, 0x77,       // vzeroupper
        0xcc,                   // int3
        0xf4                    // hlt
    };
    std::memcpy(image.file.data() + 0x400, code, sizeof(code));

    const rottr::CensusResult result = rottr::analyzeCensus(
            {{"census-support.exe", image.build()}});
    if (!expect(result.imagesAnalyzed == 1 && result.instructionsDecoded > 4,
                "synthetic PE code must be analyzed"))
        return 1;
    if (!expect(censusMarksSupported(result.json, "adc"),
                "census must use executor coverage for ADC"))
        return 1;
    if (!expect(censusMarksSupported(result.json, "movaps"),
                "census must use executor coverage for MOVAPS"))
        return 1;
    constexpr const char* executorMnemonics[] = {
        "movss", "movsd", "xorps", "movd", "pxor", "cdq", "cdqe",
        "cwde", "bsr", "por", "pand", "andps", "psubusw", "vzeroupper",
        "int3"
    };
    for (const char* mnemonic : executorMnemonics) {
        if (!expect(censusMarksSupported(result.json, mnemonic),
                    "census must not report an executor-handled mnemonic as unsupported")) {
            std::fprintf(stderr, "  mnemonic=%s\n", mnemonic);
            return 1;
        }
    }

    std::puts("OK");
    return 0;
}
