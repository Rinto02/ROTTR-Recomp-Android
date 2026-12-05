#include "pe_fixture.h"

#include "rottr/census.h"
#include "rottr/x64_exec.h"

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

    // A3: the coverage query is the decoder-facing API, so it must not depend
    // on the case of the mnemonic string. An upper-case mnemonic from a
    // different Zydis revision used to report every handled instruction as
    // unsupported in census.json.
    if (!expect(rottr::x64ExecutorSupportsMnemonic("MOVSS") &&
                        rottr::x64ExecutorSupportsMnemonic("XORPS") &&
                        rottr::x64ExecutorSupportsMnemonic("MOVAPS") &&
                        rottr::x64ExecutorSupportsMnemonic("ADC"),
                "executor coverage must not depend on mnemonic case"))
        return 1;
    if (!expect(!rottr::x64ExecutorSupportsMnemonic("MOVSSY") &&
                        !rottr::x64ExecutorSupportsMnemonic(""),
                "unknown mnemonics must stay unsupported"))
        return 1;

    // R1.4: API-set contracts must resolve through the same provider mapping
    // as PeModuleRegistry, while app-local CRT DLL exports remain discoverable.
    pe_fixture::Builder importer(0x140000000ULL, 0x5000, 0x4000);
    importer.entry(0x1000);
    importer.section(".text", 0x1000, 0x200, 0x400, 0x200, 0x60000020U);
    importer.section(".rdata", 0x2000, 0x1000, 0x1000, 0x1000, 0x40000040U);
    importer.directory(1, 0x2000, 80);
    // IMAGE_IMPORT_DESCRIPTOR[0]: api-ms-win-core-file -> kernel32.
    pe_fixture::put<uint32_t>(importer.file, 0x1000, 0x2140);
    pe_fixture::put<uint32_t>(importer.file, 0x100c, 0x2080);
    pe_fixture::put<uint32_t>(importer.file, 0x1010, 0x21a0);
    // IMAGE_IMPORT_DESCRIPTOR[1]: api-ms-win-crt-heap -> ucrtbase.
    pe_fixture::put<uint32_t>(importer.file, 0x1014, 0x2160);
    pe_fixture::put<uint32_t>(importer.file, 0x1020, 0x20c0);
    pe_fixture::put<uint32_t>(importer.file, 0x1024, 0x21c0);
    // IMAGE_IMPORT_DESCRIPTOR[2]: app-local msvcrt.dll.
    pe_fixture::put<uint32_t>(importer.file, 0x1028, 0x2180);
    pe_fixture::put<uint32_t>(importer.file, 0x1034, 0x2100);
    pe_fixture::put<uint32_t>(importer.file, 0x1038, 0x21e0);
    pe_fixture::text(importer.file, 0x1080, "api-ms-win-core-file-l1-1-0.dll");
    pe_fixture::text(importer.file, 0x10c0, "api-ms-win-crt-heap-l1-1-0.dll");
    pe_fixture::text(importer.file, 0x1100, "msvcrt.dll");
    pe_fixture::put<uint64_t>(importer.file, 0x1140, 0x2200);
    pe_fixture::put<uint64_t>(importer.file, 0x1160, 0x2220);
    pe_fixture::put<uint64_t>(importer.file, 0x1180, 0x2240);
    pe_fixture::put<uint16_t>(importer.file, 0x1200, 0);
    pe_fixture::text(importer.file, 0x1202, "CreateFileW");
    pe_fixture::put<uint16_t>(importer.file, 0x1220, 0);
    pe_fixture::text(importer.file, 0x1222, "malloc");
    pe_fixture::put<uint16_t>(importer.file, 0x1240, 0);
    pe_fixture::text(importer.file, 0x1242, "malloc");

    const auto makeCrtProvider = []() {
        pe_fixture::Builder provider(0x180000000ULL, 0x3000, 0x2000);
        provider.dll(true);
        provider.entry(0x1000);
        provider.section(".text", 0x1000, 0x200, 0x400, 0x200, 0x60000020U);
        provider.section(".rdata", 0x2000, 0x200, 0x1000, 0x200, 0x40000040U);
        provider.directory(0, 0x2000, 0x100);
        pe_fixture::put<uint32_t>(provider.file, 0x1010, 1); // ordinal base
        pe_fixture::put<uint32_t>(provider.file, 0x1014, 1); // function count
        pe_fixture::put<uint32_t>(provider.file, 0x1018, 1); // name count
        pe_fixture::put<uint32_t>(provider.file, 0x101c, 0x2040);
        pe_fixture::put<uint32_t>(provider.file, 0x1020, 0x2050);
        pe_fixture::put<uint32_t>(provider.file, 0x1024, 0x2060);
        pe_fixture::put<uint32_t>(provider.file, 0x1040, 0x1000);
        pe_fixture::put<uint32_t>(provider.file, 0x1050, 0x2070);
        pe_fixture::put<uint16_t>(provider.file, 0x1060, 0);
        pe_fixture::text(provider.file, 0x1070, "malloc");
        return provider.build();
    };
    const rottr::CensusResult importResult = rottr::analyzeCensus({
            {"api-set-import.exe", importer.build()},
            {"ucrtbase.dll", makeCrtProvider()},
            {"msvcrt.dll", makeCrtProvider()}
    });
    if (!expect(importResult.imagesAnalyzed == 3,
                "census must inspect the importing image and both CRT providers") ||
        !expect(importResult.summary.find("0 unresolved import(s)") != std::string::npos,
                "census must resolve API-set host imports and local CRT imports like the loader")) {
        std::fprintf(stderr, "%s\n", importResult.summary.c_str());
        return 1;
    }

    std::puts("OK");
    return 0;
}
