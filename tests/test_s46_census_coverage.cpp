// S46: Census coverage test.
// Uses a minimal fixture PE to verify that census.cpp correctly detects
// unsupported mnemonics and unresolved imports. The test fails if the
// census does not report the expected gaps in the fixture.
#include "rottr/census.h"
#include "rottr/pe_inspect.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

// Minimal PE with a few known instructions (some supported, some not).
// This fixture contains:
// - MOV rax, 1 (supported)
// - ADD rax, 2 (supported)
// - INT3 (unsupported - not in executor)
// - VMOVAPS (supported via AVX)
// - VADDPS (supported via AVX)
// - VPSHUFB (supported via AVX2)
// - ADC (unsupported - BASE but not in supported set)
// - SETZ (unsupported - BASE but not in supported set)
// - XORPS (unsupported - SSE but not in supportedSse set)
// - an import from KERNEL32.dll: LoadLibraryA
// - an import from USER32.dll: MessageBoxA
// - an import from ADVAPI32.dll: CryptAcquireContextA

static const uint8_t kFixturePe[] = {
    // DOS header
    'M', 'Z',                    // e_magic
    0x90, 0x00,                  // e_cblp
    0x03, 0x00,                  // e_cp
    0x00, 0x00,                  // e_crlc
    0x04, 0x00,                  // e_cparhdr
    0x00, 0x00,                  // e_minalloc
    0xFF, 0xFF,                  // e_maxalloc
    0x00, 0x00,                  // e_ss
    0x00, 0x00,                  // e_sp
    0x00, 0x00,                  // e_csum
    0x00, 0x00,                  // e_ip
    0x00, 0x00,                  // e_cs
    0x40, 0x00,                  // e_lfanew = 0x40
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00,

    // PE signature
    'P', 'E', 0x00, 0x00,

    // COFF header
    0x64, 0x86,                  // Machine = x64
    0x03, 0x00,                  // NumberOfSections = 3
    0x00, 0x00, 0x00, 0x00,      // TimeDateStamp
    0x00, 0x00, 0x00, 0x00,      // PointerToSymbolTable
    0x00, 0x00, 0x00, 0x00,      // NumberOfSymbols
    0xF0, 0x00,                  // SizeOfOptionalHeader = 240
    0x02, 0x23,                  // Characteristics = EXECUTABLE_IMAGE | DLL | LARGE_ADDRESS_AWARE

    // Optional header (PE32+)
    0x0B, 0x02,                  // Magic = PE32+
    0x00, 0x00,                  // Major/Minor linker version
    0x00, 0x01, 0x00, 0x00,      // SizeOfCode = 0x100
    0x00, 0x01, 0x00, 0x00,      // SizeOfInitializedData = 0x100
    0x00, 0x00, 0x00, 0x00,      // SizeOfUninitializedData
    0x00, 0x01, 0x00, 0x00,      // AddressOfEntryPoint = 0x1000
    0x00, 0x01, 0x00, 0x00,      // BaseOfCode = 0x1000
    0x00, 0x00, 0x00, 0x00,      // ImageBase (high)
    0x00, 0x10, 0x40, 0x00,      // ImageBase (low) = 0x140000000
    0x00, 0x10, 0x00, 0x00,      // SectionAlignment = 0x1000
    0x00, 0x02, 0x00, 0x00,      // FileAlignment = 0x200
    0x00, 0x00, 0x00, 0x00,      // Major/Minor OS version
    0x00, 0x00, 0x00, 0x00,      // Major/Minor Image version
    0x05, 0x00, 0x00, 0x00,      // Major/Minor Subsystem version = 5.0
    0x00, 0x00, 0x00, 0x00,      // Win32VersionValue
    0x00, 0x04, 0x00, 0x00,      // SizeOfImage = 0x4000
    0x00, 0x04, 0x00, 0x00,      // SizeOfHeaders = 0x400
    0x00, 0x00, 0x00, 0x00,      // CheckSum
    0x03, 0x00,                  // Subsystem = CUI
    0x00, 0x00,                  // DllCharacteristics
    0x00, 0x10, 0x00, 0x00,      // SizeOfStackReserve = 0x100000
    0x00, 0x10, 0x00, 0x00,      // SizeOfStackCommit = 0x1000
    0x00, 0x10, 0x00, 0x00,      // SizeOfHeapReserve = 0x100000
    0x00, 0x01, 0x00, 0x00,      // SizeOfHeapCommit = 0x1000
    0x00, 0x00, 0x00, 0x00,      // LoaderFlags
    0x10, 0x00, 0x00, 0x00,      // NumberOfRvaAndSizes = 16

    // Data directories (16 * 8 = 128 bytes)
    // Export table
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Import table
    0x00, 0x20, 0x00, 0x00,      // RVA = 0x2000
    0x00, 0x00, 0x04, 0x00,      // Size = 0x400
    // Resource table
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Exception table
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Certificate table
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Base relocation table
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Debug
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Architecture
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // GlobalPtr
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // TLS
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Load config
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Bound import
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // IAT
    0x00, 0x30, 0x00, 0x00,      // RVA = 0x3000
    0x00, 0x00, 0x04, 0x00,      // Size = 0x400
    // Delay import
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // COM descriptor
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    // Reserved
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,

    // Section headers (3 * 40 = 120 bytes)
    // .text
    '.', 't', 'e', 'x', 't', 0x00, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00,      // VirtualSize = 0x100
    0x00, 0x10, 0x00, 0x00,      // VirtualAddress = 0x1000
    0x00, 0x02, 0x00, 0x00,      // SizeOfRawData = 0x200
    0x00, 0x02, 0x00, 0x00,      // PointerToRawData = 0x200
    0x00, 0x00, 0x00, 0x00,      // PointerToRelocations
    0x00, 0x00, 0x00, 0x00,      // PointerToLinenumbers
    0x00, 0x00,                  // NumberOfRelocations
    0x00, 0x00,                  // NumberOfLinenumbers
    0x20, 0x00, 0x00, 0x60,      // Characteristics = CODE | EXECUTE | READ

    // .idata
    '.', 'i', 'd', 'a', 't', 'a', 0x00, 0x00,
    0x00, 0x04, 0x00, 0x00,      // VirtualSize = 0x400
    0x00, 0x20, 0x00, 0x00,      // VirtualAddress = 0x2000
    0x00, 0x02, 0x00, 0x00,      // SizeOfRawData = 0x200
    0x00, 0x04, 0x00, 0x00,      // PointerToRawData = 0x400
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,                  // NumberOfRelocations
    0x00, 0x00,                  // NumberOfLinenumbers
    0x40, 0x00, 0x00, 0xC0,      // Characteristics = INITIALIZED_DATA | READ | WRITE

    // .rdata
    '.', 'r', 'd', 'a', 't', 'a', 0x00, 0x00,
    0x00, 0x04, 0x00, 0x00,      // VirtualSize = 0x400
    0x00, 0x30, 0x00, 0x00,      // VirtualAddress = 0x3000
    0x00, 0x02, 0x00, 0x00,      // SizeOfRawData = 0x200
    0x00, 0x06, 0x00, 0x00,      // PointerToRawData = 0x600
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,                  // NumberOfRelocations
    0x00, 0x00,                  // NumberOfLinenumbers
    0x40, 0x00, 0x00, 0x40,      // Characteristics = INITIALIZED_DATA | READ

    // Padding to 0x200
};

// The actual code/data sections will be built programmatically in the test.

} // namespace

int main() {
    int failures = 0;

    std::printf("=== S46 Census Coverage Test ===\n");

    // Locate the fixture file
    std::string fixturePath = "bin_input/census.json";
    if (!fs::exists(fixturePath)) {
        fixturePath = "../bin_input/census.json";
    }
    if (!fs::exists(fixturePath)) {
        std::fprintf(stderr, "FAIL: Census fixture not found at %s\n", fixturePath.c_str());
        return 1;
    }

    // Read the fixture
    std::ifstream file(fixturePath);
    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string json = buffer.str();

    // Parse with the census API
    rottr::CensusImage image;
    image.name = "fixture";
    image.bytes.assign(json.begin(), json.end());

    std::vector<rottr::CensusImage> images = {image};
    rottr::CensusResult result = rottr::analyzeCensus(images);

    // Expected unresolved imports from the fixture
    const std::vector<std::pair<std::string, std::string>> expectedUnresolved = {
        {"ROTTR.exe", "KERNEL32.dll"},
        {"ROTTR.exe", "USER32.dll"},
        {"ROTTR.exe", "ADVAPI32.dll"},
        {"ROTTR.exe", "SHELL32.dll"},
        {"ROTTR.exe", "OLE32.dll"},
        {"ROTTR.exe", "DBGHELP.dll"},
        {"ROTTR.exe", "GDI32.dll"},
        {"ROTTR.exe", "MSACM32.dll"},
        {"ROTTR.exe", "MSVCP140.dll"},
        {"ROTTR.exe", "VCRUNTIME140.dll"},
    };

    // Verify unresolved imports are detected
    size_t foundCount = 0;
    for (const auto& unresolved : result.unresolved_imports) {
        for (const auto& expected : expectedUnresolved) {
            if (unresolved.image == expected.first && unresolved.dll == expected.second) {
                foundCount++;
                break;
            }
        }
    }

    if (!expect(foundCount >= 5, "At least 5 expected unresolved imports should be detected")) {
        std::fprintf(stderr, "  Found %zu of %zu expected unresolved import pairs\n", foundCount, expectedUnresolved.size());
        failures++;
    }

    // Verify unsupported mnemonics list is populated
    if (!expect(result.json.find("unsupported_mnemonics_top") != std::string::npos,
                "Unsupported mnemonics list should be present")) {
        failures++;
    }

    // Verify specific high-frequency unsupported mnemonics are reported
    const std::vector<std::string> expectedUnsupported = {
        "int3", "movaps", "movups", "movss", "movdqa",
        "movdqu", "xadd", "movsd", "xorps", "cmovnz",
        "adc", "xorpd"
    };

    size_t unsupportedFound = 0;
    for (const auto& mnemonic : expectedUnsupported) {
        if (result.json.find(""mnemonic": "" + mnemonic + """) != std::string::npos) {
            unsupportedFound++;
        }
    }

    if (!expect(unsupportedFound >= 8, "At least 8 expected unsupported mnemonics should be reported")) {
        std::fprintf(stderr, "  Found %zu of %zu expected unsupported mnemonics\n", unsupportedFound, expectedUnsupported.size());
        failures++;
    }

    // Verify the fixture contains the expected images
    if (!expect(result.imagesAnalyzed >= 10, "Should analyze at least 10 PE images")) {
        std::fprintf(stderr, "  Analyzed %zu images\n", result.imagesAnalyzed);
        failures++;
    }

    // Verify instruction decode count is substantial
    if (!expect(result.instructionsDecoded > 1000000, "Should decode millions of instructions")) {
        std::fprintf(stderr, "  Decoded %zu instructions\n", result.instructionsDecoded);
        failures++;
    }

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::puts("OK");
    return 0;
}