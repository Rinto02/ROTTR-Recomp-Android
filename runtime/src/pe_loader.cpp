#include "rottr/pe_loader.h"
#include "rottr/boot_report.h"
#include "rottr/x64_bridge.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <new>
#include <sstream>

namespace rottr {
namespace {

constexpr uint32_t kMaxSections = 96;
constexpr uint32_t kMaxThunksPerModule = 65536;
constexpr uint32_t kMaxImportModules = 1024;
constexpr uint32_t kMaxNameLength = 512;
constexpr uint32_t kDirectoryCount = 16;
constexpr uint32_t kRelocDirectory = 5;
constexpr uint32_t kImportDirectory = 1;
constexpr uint32_t kExportDirectory = 0;
constexpr uint32_t kTlsDirectory = 9;
constexpr uint16_t kRelocDir64 = 10;
constexpr size_t kTrapRegionSize = 1U << 20;
constexpr uint32_t kScnMemExecute = 0x20000000U;
constexpr uint32_t kScnMemWrite = 0x80000000U;

std::string failedApiDescription(const std::vector<ApiCallRecord>& calls,
                                 uint64_t afterSequence) {
    for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
        if (it->sequence <= afterSequence) continue;
        const uint32_t status = static_cast<uint32_t>(it->result);
        const bool failedHresult = (status & 0x80000000U) != 0;
        const bool changedLastError =
                it->lastErrorAfter != 0 &&
                it->lastErrorAfter != it->lastErrorBefore;
        const bool failedWin32Call =
                it->result == 0 && changedLastError &&
                it->function != "SetLastError";
        const bool invalidHandle =
                it->result == UINT64_MAX && changedLastError;
        if (!failedHresult && !failedWin32Call && !invalidHandle) continue;

        std::ostringstream description;
        description << it->module << '!' << it->function
                    << " returned 0x" << std::hex << it->result;
        if (changedLastError)
            description << " (GetLastError=0x" << std::hex
                        << it->lastErrorAfter << ')';
        return description.str();
    }
    return {};
}

struct View {
    const uint8_t* data = nullptr;
    size_t size = 0;

    bool range(uint64_t offset, uint64_t length) const {
        return offset <= size && length <= static_cast<uint64_t>(size) - offset;
    }

    template <typename T>
    bool read(uint64_t offset, T& out) const {
        if (!range(offset, sizeof(T))) return false;
        std::memcpy(&out, data + offset, sizeof(T));
        return true;
    }
};

uint32_t alignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

uint32_t protectionFor(uint32_t characteristics) {
    uint32_t protection = ROTTR_MEM_READ;
    if ((characteristics & kScnMemExecute) != 0) protection |= ROTTR_MEM_EXEC;
    if ((characteristics & kScnMemWrite) != 0) protection |= ROTTR_MEM_WRITE;
    return protection;
}

std::string sanitize(const char* bytes, size_t length) {
    std::string result;
    result.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c == 0) break;
        result.push_back(c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?');
    }
    return result;
}

bool readAscii(const PeImage& image, uint64_t address, size_t limit, std::string& out) {
    out.clear();
    for (size_t i = 0; i < limit; ++i) {
        uint8_t c = 0;
        if (!image.read(address + i, &c, sizeof(c))) return false;
        if (c == 0) return true;
        out.push_back(static_cast<char>(c));
    }
    return false;
}

}  // namespace

const char* describePeLoadError(PeLoadError error) {
    switch (error) {
        case PeLoadError::None: return "ok";
        case PeLoadError::InvalidDosHeader: return "no MZ signature";
        case PeLoadError::InvalidPeSignature: return "no PE signature";
        case PeLoadError::TruncatedHeaders: return "truncated PE headers";
        case PeLoadError::UnsupportedOptionalHeader: return "not a PE32+ image";
        case PeLoadError::TooManySections: return "too many sections";
        case PeLoadError::InvalidSectionTable: return "invalid section table";
        case PeLoadError::SectionOutOfRange: return "section outside SizeOfImage";
        case PeLoadError::TruncatedSectionData: return "truncated section data";
        case PeLoadError::ImageOutOfRange: return "image outside guest reservation";
        case PeLoadError::AllocationFailed: return "guest allocation failed";
        case PeLoadError::InvalidRelocationTable: return "invalid relocation table";
        case PeLoadError::UnsupportedRelocation: return "unsupported relocation type";
        case PeLoadError::InvalidImportTable: return "invalid import table";
        case PeLoadError::InvalidExportTable: return "invalid export table";
        case PeLoadError::InvalidTlsDirectory: return "invalid TLS directory";
        case PeLoadError::NotLoaded: return "image not loaded";
    }
    return "unknown loader error";
}

PeImage::~PeImage() { reset(); }

PeImage::PeImage(PeImage&& other) noexcept { *this = std::move(other); }

PeImage& PeImage::operator=(PeImage&& other) noexcept {
    if (this == &other) return *this;
    reset();
    memory_ = other.memory_;
    base_ = other.base_;
    preferredBase_ = other.preferredBase_;
    trapBase_ = other.trapBase_;
    trapBytes_ = other.trapBytes_;
    imageSize_ = other.imageSize_;
    headersSize_ = other.headersSize_;
    entryRva_ = other.entryRva_;
    isDll_ = other.isDll_;
    loaded_ = other.loaded_;
    exportDirRva_ = other.exportDirRva_;
    exportDirSize_ = other.exportDirSize_;
    tlsStart_ = other.tlsStart_;
    tlsEnd_ = other.tlsEnd_;
    tlsIndex_ = other.tlsIndex_;
    tlsCallbacks_ = other.tlsCallbacks_;
    tlsDirectorySize_ = other.tlsDirectorySize_;
    tlsZeroFill_ = other.tlsZeroFill_;
    staticTlsSlotIndex_ = other.staticTlsSlotIndex_;
    sections_ = std::move(other.sections_);
    imports_ = std::move(other.imports_);
    missingImports_ = std::move(other.missingImports_);
    exports_ = std::move(other.exports_);
    fileBytes_ = std::move(other.fileBytes_);
    unwindTable_ = std::move(other.unwindTable_);
    other.loaded_ = false;
    other.memory_ = nullptr;
    return *this;
}

void PeImage::reset() {
    // Guest memory belongs to the reservation owner, not to the image: pages
    // are released when the whole reservation is released.
    memory_ = nullptr;
    base_ = 0;
    preferredBase_ = 0;
    trapBase_ = 0;
    trapBytes_ = 0;
    imageSize_ = 0;
    headersSize_ = 0;
    entryRva_ = 0;
    isDll_ = false;
    loaded_ = false;
    exportDirRva_ = 0;
    exportDirSize_ = 0;
    tlsStart_ = 0;
    tlsEnd_ = 0;
    tlsIndex_ = 0;
    tlsCallbacks_ = 0;
    tlsDirectorySize_ = 0;
    tlsZeroFill_ = 0;
    staticTlsSlotIndex_ = 0xffffffffU;
    sections_.clear();
    imports_.clear();
    missingImports_.clear();
    exports_.clear();
    fileBytes_.clear();
    unwindTable_.reset();
}

bool PeImage::read(uint64_t address, void* dst, size_t size) const {
    if (!loaded_ || memory_ == nullptr) return false;
    return rottr_guest_read(memory_, static_cast<uintptr_t>(address), dst, size) == 0;
}

bool PeImage::write(uint64_t address, const void* src, size_t size) const {
    if (!loaded_ || memory_ == nullptr) return false;
    return rottr_guest_write(memory_, static_cast<uintptr_t>(address), src, size) == 0;
}

bool PeImage::vaToRva(uint64_t va, uint32_t& rva) const {
    if (!loaded_ || va < preferredBase_) return false;
    const uint64_t offset = va - preferredBase_;
    if (offset >= imageSize_) return false;
    rva = static_cast<uint32_t>(offset);
    return true;
}

bool PeImage::findExport(const std::string& name, PeExport& result) const {
    for (const PeExport& candidate : exports_) {
        if (candidate.name == name) {
            result = candidate;
            return true;
        }
    }
    return false;
}

bool PeImage::findExportByOrdinal(uint16_t ordinal, PeExport& result) const {
    for (const PeExport& candidate : exports_) {
        if (candidate.ordinal == ordinal) {
            result = candidate;
            return true;
        }
    }
    return false;
}

std::string PeImage::missingImportAt(uint64_t address) const {
    for (const PeMissingImport& missing : missingImports_) {
        if (missing.trapAddress != 0 && missing.trapAddress == address)
            return missing.description;
    }
    return std::string();
}

std::string PeImage::describe() const {
    if (!loaded_) return "PE image: not loaded";
    char line[256];
    std::snprintf(line, sizeof(line),
                  "PE image at 0x%llx (preferred 0x%llx), size 0x%x, entry 0x%x, %s\n",
                  static_cast<unsigned long long>(base_),
                  static_cast<unsigned long long>(preferredBase_), imageSize_, entryRva_,
                  isDll_ ? "DLL" : "EXE");
    std::string text = line;
    for (const PeSectionInfo& section : sections_) {
        std::snprintf(line, sizeof(line), "  %-8s rva 0x%x size 0x%x prot 0x%x\n",
                      section.name.c_str(), section.rva, section.virtualSize,
                      section.protection);
        text += line;
    }
    std::snprintf(line, sizeof(line), "  imports %zu, missing %zu, exports %zu\n",
                  imports_.size(), missingImports_.size(), exports_.size());
    text += line;
    return text;
}

PeLoadError PeImage::load(rottr_guest_mem* memory, const uint8_t* file, size_t fileSize,
                          const PeLoadOptions& options) {
    reset();
    if (memory == nullptr) return PeLoadError::AllocationFailed;
    if (file != nullptr && fileSize > 0)
        fileBytes_.assign(file, file + fileSize);

    const View view{file, fileSize};
    uint16_t dosSignature = 0;
    if (!view.read(0, dosSignature) || dosSignature != 0x5A4D)
        return PeLoadError::InvalidDosHeader;
    uint32_t peOffset = 0;
    uint32_t peSignature = 0;
    if (!view.read(0x3C, peOffset) || !view.read(peOffset, peSignature) ||
        peSignature != 0x00004550U)
        return PeLoadError::InvalidPeSignature;

    uint16_t machine = 0, sectionCount = 0, optionalSize = 0, magic = 0;
    if (!view.read(static_cast<uint64_t>(peOffset) + 4U, machine) ||
        !view.read(static_cast<uint64_t>(peOffset) + 6U, sectionCount) ||
        !view.read(static_cast<uint64_t>(peOffset) + 20U, optionalSize) ||
        !view.read(static_cast<uint64_t>(peOffset) + 24U, magic))
        return PeLoadError::TruncatedHeaders;
    if (magic != 0x20BU || machine != 0x8664U) return PeLoadError::UnsupportedOptionalHeader;
    if (sectionCount == 0 || sectionCount > kMaxSections || optionalSize < 112)
        return PeLoadError::TooManySections;

    const uint64_t optional = static_cast<uint64_t>(peOffset) + 24U;
    const uint64_t sectionTable = optional + optionalSize;
    uint32_t directoryCount = 0;
    if (!view.read(optional + 16U, entryRva_) ||
        !view.read(optional + 24U, preferredBase_) ||
        !view.read(optional + 56U, imageSize_) ||
        !view.read(optional + 108U, directoryCount) ||
        !view.read(optional + 60U, headersSize_))
        return PeLoadError::TruncatedHeaders;
    isDll_ = false;
    uint16_t characteristics = 0;
    if (!view.read(static_cast<uint64_t>(peOffset) + 22U, characteristics))
        return PeLoadError::TruncatedHeaders;
    isDll_ = (characteristics & 0x2000U) != 0;
    directoryCount = std::min(directoryCount, kDirectoryCount);
    if (!view.range(sectionTable, static_cast<uint64_t>(sectionCount) * 40U))
        return PeLoadError::TruncatedHeaders;
    if (imageSize_ == 0 || headersSize_ == 0 || headersSize_ > imageSize_)
        return PeLoadError::InvalidSectionTable;
    if (headersSize_ > fileSize) return PeLoadError::TruncatedHeaders;

    const uint64_t fileAlignment = [&view, optional]() -> uint64_t {
        uint32_t value = 0;
        return view.read(optional + 36U, value) && value != 0 ? value : 512U;
    }();

    // Validate the whole section table before touching guest memory.
    struct RawSection {
        PeSectionInfo info;
        uint32_t copySize = 0;
    };
    std::vector<RawSection> parsed;
    parsed.reserve(sectionCount);
    for (uint32_t i = 0; i < sectionCount; ++i) {
        const uint64_t header = sectionTable + static_cast<uint64_t>(i) * 40U;
        char name[8] = {};
        RawSection section;
        if (!view.read(header, name) ||
            !view.read(header + 8U, section.info.virtualSize) ||
            !view.read(header + 12U, section.info.rva) ||
            !view.read(header + 16U, section.info.rawSize) ||
            !view.read(header + 20U, section.info.rawOffset) ||
            !view.read(header + 36U, section.info.characteristics))
            return PeLoadError::TruncatedHeaders;
        section.info.name = sanitize(name, sizeof(name));
        const uint32_t mappedSize = section.info.virtualSize != 0
                                        ? section.info.virtualSize
                                        : section.info.rawSize;
        if (section.info.rva < headersSize_ ||
            static_cast<uint64_t>(section.info.rva) + mappedSize > imageSize_)
            return PeLoadError::SectionOutOfRange;
        if (section.info.rawSize != 0) {
            if (!view.range(section.info.rawOffset, section.info.rawSize))
                return PeLoadError::TruncatedSectionData;
            section.copySize = std::min(section.info.rawSize, mappedSize);
            if (section.copySize % fileAlignment != 0 &&
                section.copySize < fileAlignment) {
                // A short final section is legal; only the file bounds matter.
            }
        }
        section.info.protection = protectionFor(section.info.characteristics);
        parsed.push_back(section);
    }

    const uint32_t commitSize = alignUp(imageSize_, ROTTR_GUEST_PAGE_SIZE);
    void* region = nullptr;
    if (options.loadBase == 0) {
        region = rottr_guest_reserve_region(memory, nullptr, commitSize);
    } else {
        if ((options.loadBase & (ROTTR_ALLOC_GRANULARITY - 1U)) != 0)
            return PeLoadError::ImageOutOfRange;
        rottr_mem_result bounds{};
        if (rottr_guest_translate(memory, static_cast<uintptr_t>(options.loadBase),
                                  commitSize, &bounds) != 1)
            return PeLoadError::ImageOutOfRange;
        region = rottr_guest_reserve_region(memory,
                                            reinterpret_cast<void*>(options.loadBase),
                                            commitSize);
    }
    if (region == nullptr) return PeLoadError::AllocationFailed;
    base_ = reinterpret_cast<uintptr_t>(region);
    memory_ = memory;

    if (rottr_guest_commit_pages(memory, static_cast<uintptr_t>(base_), commitSize) != 0)
        return PeLoadError::AllocationFailed;

    // Headers and section payloads. Pages beyond a section's raw data remain
    // zero because rottr_guest_commit_pages zero-fills the whole image.
    if (rottr_guest_write(memory, static_cast<uintptr_t>(base_), file, headersSize_) != 0)
        return PeLoadError::AllocationFailed;
    for (const RawSection& section : parsed) {
        if (section.copySize == 0) continue;
        if (rottr_guest_write(memory, static_cast<uintptr_t>(base_ + section.info.rva),
                              file + section.info.rawOffset, section.copySize) != 0)
            return PeLoadError::AllocationFailed;
    }
    sections_.reserve(parsed.size());
    for (const RawSection& section : parsed) sections_.push_back(section.info);
    loaded_ = true;

    // Data directories are read from the file header (the same bytes that are
    // now mapped at the image base).
    uint32_t directories[16] = {};
    uint32_t directoryRvas[16] = {};
    for (uint32_t i = 0; i < directoryCount; ++i) {
        uint32_t rva = 0, size = 0;
        if (view.read(optional + 112U + static_cast<uint64_t>(i) * 8U, rva) &&
            view.read(optional + 116U + static_cast<uint64_t>(i) * 8U, size)) {
            directoryRvas[i] = rva;
            directories[i] = size;
        }
    }
    exportDirRva_ = directoryRvas[kExportDirectory];
    exportDirSize_ = directories[kExportDirectory];

    // Step 10: DIR64 relocations. Delta is computed from the actual load base;
    // a zero delta is a no-op, but the table is still validated.
    if (options.applyRelocations) {
        const uint32_t relocRva = directoryRvas[kRelocDirectory];
        const uint32_t relocSize = directories[kRelocDirectory];
        if (relocRva != 0 && relocSize != 0) {
            if (static_cast<uint64_t>(relocRva) + relocSize > imageSize_)
                return PeLoadError::InvalidRelocationTable;
            std::vector<uint8_t> table(relocSize);
            if (!read(base_ + relocRva, table.data(), table.size()))
                return PeLoadError::InvalidRelocationTable;
            const int64_t delta = static_cast<int64_t>(base_) -
                                  static_cast<int64_t>(preferredBase_);
            size_t cursor = 0;
            while (cursor < table.size()) {
                if (table.size() - cursor < 8) return PeLoadError::InvalidRelocationTable;
                uint32_t pageRva = 0, blockSize = 0;
                std::memcpy(&pageRva, table.data() + cursor, sizeof(pageRva));
                std::memcpy(&blockSize, table.data() + cursor + 4U, sizeof(blockSize));
                if (blockSize < 8 || (blockSize & 1U) != 0 ||
                    blockSize > table.size() - cursor)
                    return PeLoadError::InvalidRelocationTable;
                for (size_t entry = cursor + 8; entry < cursor + blockSize; entry += 2) {
                    uint16_t value = 0;
                    std::memcpy(&value, table.data() + entry, sizeof(value));
                    const uint32_t type = value >> 12U;
                    const uint32_t offset = value & 0xfffU;
                    if (type == 0) continue;  // IMAGE_REL_BASED_ABSOLUTE padding
                    if (type != kRelocDir64) return PeLoadError::UnsupportedRelocation;
                    const uint64_t targetRva = static_cast<uint64_t>(pageRva) + offset;
                    if (targetRva + 8U > imageSize_)
                        return PeLoadError::InvalidRelocationTable;
                    uint64_t pointer = 0;
                    if (!read(base_ + targetRva, &pointer, sizeof(pointer)))
                        return PeLoadError::InvalidRelocationTable;
                    pointer = static_cast<uint64_t>(static_cast<int64_t>(pointer) + delta);
                    if (!write(base_ + targetRva, &pointer, sizeof(pointer)))
                        return PeLoadError::InvalidRelocationTable;
                }
                cursor += blockSize;
            }
        }
    }

    if (directoryRvas[kTlsDirectory] != 0 ||
        directories[kTlsDirectory] != 0) {
        const uint32_t tlsRva = directoryRvas[kTlsDirectory];
        const uint32_t tlsSize = directories[kTlsDirectory];
        if (tlsRva == 0 || tlsSize < 40 ||
            static_cast<uint64_t>(tlsRva) + tlsSize > imageSize_)
            return PeLoadError::InvalidTlsDirectory;
        const uint64_t tlsAddress = base_ + tlsRva;
        uint64_t rawStart = 0;
        uint64_t rawEnd = 0;
        uint64_t indexAddress = 0;
        uint64_t callbacksAddress = 0;
        if (!read(tlsAddress, &rawStart, sizeof(rawStart)) ||
            !read(tlsAddress + 8U, &rawEnd, sizeof(rawEnd)) ||
            !read(tlsAddress + 16U, &indexAddress, sizeof(indexAddress)) ||
            !read(tlsAddress + 24U, &callbacksAddress,
                  sizeof(callbacksAddress)) ||
            !read(tlsAddress + 32U, &tlsZeroFill_, sizeof(tlsZeroFill_)))
            return PeLoadError::InvalidTlsDirectory;
        if ((rawStart == 0) != (rawEnd == 0) ||
            !normalizeTlsAddress(rawStart, true, tlsStart_) ||
            !normalizeTlsAddress(rawEnd, true, tlsEnd_) ||
            !normalizeTlsAddress(indexAddress, false, tlsIndex_) ||
            !normalizeTlsAddress(callbacksAddress, false, tlsCallbacks_) ||
            (tlsStart_ != 0 && tlsEnd_ < tlsStart_))
            return PeLoadError::InvalidTlsDirectory;
        tlsDirectorySize_ = tlsSize;
        std::vector<uint64_t> callbacks;
        if (!readTlsCallbackAddresses(callbacks))
            return PeLoadError::InvalidTlsDirectory;
    }

    // Step 13: exports are parsed before imports so a DLL can satisfy another
    // DLL's imports while that DLL is still initializing (dependency cycles).
    if (exportDirRva_ != 0 && exportDirSize_ >= 40) {
        if (static_cast<uint64_t>(exportDirRva_) + exportDirSize_ > imageSize_)
            return PeLoadError::InvalidExportTable;
        uint32_t ordinalBase = 0, functionCount = 0, nameCount = 0;
        uint32_t functionsRva = 0, namesRva = 0, ordinalsRva = 0;
        const uint64_t dir = base_ + exportDirRva_;
        if (!read(dir + 16U, &ordinalBase, sizeof(ordinalBase)) ||
            !read(dir + 20U, &functionCount, sizeof(functionCount)) ||
            !read(dir + 24U, &nameCount, sizeof(nameCount)) ||
            !read(dir + 28U, &functionsRva, sizeof(functionsRva)) ||
            !read(dir + 32U, &namesRva, sizeof(namesRva)) ||
            !read(dir + 36U, &ordinalsRva, sizeof(ordinalsRva)))
            return PeLoadError::InvalidExportTable;
        if (functionCount > kMaxThunksPerModule || nameCount > kMaxThunksPerModule)
            return PeLoadError::InvalidExportTable;
        std::vector<uint16_t> nameOrdinals(nameCount);
        std::vector<std::string> names(nameCount);
        for (uint32_t i = 0; i < nameCount; ++i) {
            uint32_t nameRva = 0;
            uint16_t ordinalIndex = 0;
            if (!read(base_ + static_cast<uint64_t>(namesRva) + i * 4ULL, &nameRva,
                      sizeof(nameRva)) ||
                !read(base_ + static_cast<uint64_t>(ordinalsRva) + i * 2ULL,
                      &ordinalIndex, sizeof(ordinalIndex)) ||
                !readAscii(*this, base_ + nameRva, kMaxNameLength, names[i]))
                return PeLoadError::InvalidExportTable;
            nameOrdinals[i] = ordinalIndex;
        }
        for (uint32_t i = 0; i < functionCount; ++i) {
            uint32_t functionRva = 0;
            if (!read(base_ + static_cast<uint64_t>(functionsRva) + i * 4ULL,
                      &functionRva, sizeof(functionRva)))
                return PeLoadError::InvalidExportTable;
            if (functionRva == 0) continue;
            PeExport exported;
            exported.ordinal = static_cast<uint16_t>(ordinalBase + i);
            if (functionRva >= exportDirRva_ &&
                functionRva - exportDirRva_ < exportDirSize_) {
                if (!readAscii(*this, base_ + functionRva, kMaxNameLength,
                               exported.forwarder))
                    return PeLoadError::InvalidExportTable;
            } else {
                exported.address = base_ + functionRva;
            }
            for (uint32_t n = 0; n < nameCount; ++n) {
                if (nameOrdinals[n] == i) {
                    exported.name = names[n];
                    break;
                }
            }
            exports_.push_back(exported);
        }
    }

    // Step 12: import descriptors, by name and by ordinal. Unresolved imports
    // get an executable UD2 trap thunk instead of a fake success address.
    if (options.resolveImports && directoryRvas[kImportDirectory] != 0) {
        const uint64_t importBase = base_ + directoryRvas[kImportDirectory];
        for (uint32_t index = 0; index < kMaxImportModules; ++index) {
            uint32_t lookupRva = 0, nameRva = 0, firstThunkRva = 0;
            uint32_t descriptor[5] = {};
            if (!read(importBase + static_cast<uint64_t>(index) * 20U, descriptor,
                      sizeof(descriptor)))
                return PeLoadError::InvalidImportTable;
            if (descriptor[0] == 0 && descriptor[1] == 0 && descriptor[2] == 0 &&
                descriptor[3] == 0 && descriptor[4] == 0)
                break;
            lookupRva = descriptor[0];
            nameRva = descriptor[3];
            firstThunkRva = descriptor[4];
            (void)lookupRva;
            if (nameRva == 0 || firstThunkRva == 0 ||
                nameRva >= imageSize_ || firstThunkRva + 8U > imageSize_)
                return PeLoadError::InvalidImportTable;
            std::string module;
            if (!readAscii(*this, base_ + nameRva, kMaxNameLength, module) ||
                module.empty())
                return PeLoadError::InvalidImportTable;
            const uint32_t thunkRva = lookupRva != 0 ? lookupRva : firstThunkRva;
            for (uint32_t ordinalIndex = 0; ordinalIndex < kMaxThunksPerModule;
                 ++ordinalIndex) {
                const uint64_t thunkOffset =
                        static_cast<uint64_t>(thunkRva) + ordinalIndex * 8ULL;
                if (thunkOffset + 8U > imageSize_) return PeLoadError::InvalidImportTable;
                uint64_t thunk = 0;
                if (!read(base_ + thunkOffset, &thunk, sizeof(thunk)))
                    return PeLoadError::InvalidImportTable;
                if (thunk == 0) break;
                PeImportRequest request;
                request.module = module;
                request.iatRva = static_cast<uint64_t>(firstThunkRva) + ordinalIndex * 8ULL;
                if ((thunk & (1ULL << 63U)) != 0) {
                    request.byOrdinal = true;
                    request.ordinal = static_cast<uint16_t>(thunk & 0xffffU);
                } else {
                    if (thunk >= imageSize_) return PeLoadError::InvalidImportTable;
                    uint16_t hint = 0;
                    if (!read(base_ + thunk, &hint, sizeof(hint)) ||
                        !readAscii(*this, base_ + thunk + 2U, kMaxNameLength,
                                   request.function) ||
                        request.function.empty())
                        return PeLoadError::InvalidImportTable;
                    (void)hint;
                }
                imports_.push_back(request);
                uint64_t resolved = 0;
                const bool ok = options.importResolver &&
                                options.importResolver(request, resolved);
                if (ok && resolved != 0) {
                    if (!write(base_ + request.iatRva, &resolved, sizeof(resolved)))
                        return PeLoadError::AllocationFailed;
                    continue;
                }

                if (trapBase_ == 0) {
                    void* trap = rottr_guest_reserve_region(memory, nullptr,
                                                            kTrapRegionSize);
                    if (trap == nullptr) return PeLoadError::AllocationFailed;
                    trapBase_ = reinterpret_cast<uintptr_t>(trap);
                    if (rottr_guest_commit_pages(memory, static_cast<uintptr_t>(trapBase_),
                                                 ROTTR_GUEST_PAGE_SIZE) != 0)
                        return PeLoadError::AllocationFailed;
                }
                if (trapBytes_ + 16U > kTrapRegionSize)
                    return PeLoadError::AllocationFailed;
                if (trapBytes_ != 0 && (trapBytes_ % ROTTR_GUEST_PAGE_SIZE) == 0 &&
                    rottr_guest_commit_pages(
                            memory,
                            static_cast<uintptr_t>(trapBase_ + trapBytes_),
                            ROTTR_GUEST_PAGE_SIZE) != 0)
                    return PeLoadError::AllocationFailed;
                const uint64_t trapAddress = trapBase_ + trapBytes_;
                const uint8_t ud2[16] = {0x0f, 0x0b};
                if (!write(trapAddress, ud2, sizeof(ud2)))
                    return PeLoadError::AllocationFailed;
                trapBytes_ += sizeof(ud2);
                PeMissingImport missing;
                missing.trapAddress = trapAddress;
                missing.iatRva = request.iatRva;
                missing.description = request.module + "!" +
                        (request.byOrdinal ? "#" + std::to_string(request.ordinal)
                                           : request.function);
                missingImports_.push_back(missing);
                if (!write(base_ + request.iatRva, &trapAddress, sizeof(trapAddress)))
                    return PeLoadError::AllocationFailed;
            }
        }
    }

    // Step 11: final section protections, merged per 4 KB page. Applying them
    // after relocations and IAT writes keeps code writable during loading only.
    if (options.applyProtections) {
        const size_t pageCount = commitSize / ROTTR_GUEST_PAGE_SIZE;
        std::vector<uint32_t> pageProtection(pageCount, ROTTR_MEM_READ);
        for (const PeSectionInfo& section : sections_) {
            const uint32_t mappedSize = std::max(section.virtualSize, section.rawSize);
            if (mappedSize == 0) continue;
            const size_t first = section.rva / ROTTR_GUEST_PAGE_SIZE;
            const size_t last = (section.rva + mappedSize - 1U) / ROTTR_GUEST_PAGE_SIZE;
            for (size_t page = first; page <= last && page < pageCount; ++page)
                pageProtection[page] |= section.protection;
        }
        size_t page = 0;
        while (page < pageCount) {
            const uint32_t protection = pageProtection[page];
            size_t end = page + 1;
            while (end < pageCount && pageProtection[end] == protection) ++end;
            const uint64_t address = base_ + static_cast<uint64_t>(page) * ROTTR_GUEST_PAGE_SIZE;
            if (rottr_guest_protect_pages(
                        memory, static_cast<uintptr_t>(address),
                        (end - page) * ROTTR_GUEST_PAGE_SIZE, protection) != 0)
                return PeLoadError::AllocationFailed;
            page = end;
        }
        if (trapBase_ != 0) {
            const size_t trapPages =
                    (trapBytes_ + ROTTR_GUEST_PAGE_SIZE - 1U) / ROTTR_GUEST_PAGE_SIZE;
            for (size_t page = 0; page < trapPages; ++page) {
                rottr_guest_protect_pages(
                        memory,
                        static_cast<uintptr_t>(trapBase_ +
                                               page * ROTTR_GUEST_PAGE_SIZE),
                        ROTTR_GUEST_PAGE_SIZE, ROTTR_MEM_READ | ROTTR_MEM_EXEC);
            }
        }
    }

    return PeLoadError::None;
}

std::string PeModuleRegistry::normalize(const std::string& name) {
    std::string result;
    for (char c : name) {
        if (c == '\\' || c == '/') {
            result.clear();
            continue;
        }
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return result;
}

bool PeModuleRegistry::isOptionalHardwareModule(const std::string& name) {
    const std::string key = normalize(name);
    return key == "openvr_api.dll" || key == "vrclient.dll" ||
           key == "stream_engine.dll" || key == "tobiigst.dll" ||
           key == "tobii_gameintegration.dll" ||
           key == "tobii_research.dll" || key == "leapd.dll" ||
           key == "leap.dll";
}

PeModuleRegistry::Module* PeModuleRegistry::findModuleEntry(const std::string& name) {
    const std::string key = normalize(name);
    for (Module& module : modules_) {
        if (module.name == key) return &module;
    }
    return nullptr;
}

const PeModuleRegistry::Module* PeModuleRegistry::findModuleEntry(
        const std::string& name) const {
    const std::string key = normalize(name);
    for (const Module& module : modules_) {
        if (module.name == key) return &module;
    }
    return nullptr;
}

PeImage* PeModuleRegistry::findModule(const std::string& name) const {
    const Module* module = findModuleEntry(name);
    return module == nullptr ? nullptr : module->image.get();
}

PeImage* PeModuleRegistry::mainModule() const {
    for (const Module& module : modules_) {
        if (module.image != nullptr && module.image->loaded() &&
            !module.image->isDll())
            return module.image.get();
    }
    for (const Module& module : modules_) {
        if (module.image != nullptr && module.image->loaded())
            return module.image.get();
    }
    return nullptr;
}

PeImage* PeModuleRegistry::findModuleByBase(uint64_t base) const {
    if (base == 0) return nullptr;
    for (const Module& module : modules_) {
        if (module.image != nullptr && module.image->loaded() &&
            module.image->base() == base)
            return module.image.get();
    }
    return nullptr;
}

std::string PeModuleRegistry::moduleName(const PeImage* image) const {
    if (image == nullptr) return {};
    for (const Module& module : modules_) {
        if (module.image.get() == image) return module.name;
    }
    return {};
}

std::vector<PeImage*> PeModuleRegistry::loadedModules() const {
    std::vector<PeImage*> result;
    result.reserve(modules_.size());
    PeImage* main = mainModule();
    if (main != nullptr) result.push_back(main);
    for (const Module& module : modules_) {
        PeImage* image = module.image.get();
        if (image == nullptr || !image->loaded() || module.failed ||
            image == main)
            continue;
        result.push_back(image);
    }
    return result;
}

size_t PeModuleRegistry::pebLoaderDataSize() const {
    constexpr size_t kEntriesOffset = 0x60U;
    constexpr size_t kEntrySize = 0x80U;
    constexpr size_t kAlignment = 8U;
    const std::vector<PeImage*> images = loadedModules();
    if (images.empty() ||
        images.size() > (std::numeric_limits<size_t>::max() -
                         kEntriesOffset) / kEntrySize)
        return 0;
    size_t size = kEntriesOffset + images.size() * kEntrySize;
    for (const PeImage* image : images) {
        const std::string name = moduleName(image);
        if (name.empty() || name.size() > 32766U ||
            size > std::numeric_limits<size_t>::max() - (kAlignment - 1U))
            return 0;
        size = (size + kAlignment - 1U) & ~(kAlignment - 1U);
        const size_t nameBytes = (name.size() + 1U) * sizeof(uint16_t);
        if (nameBytes > std::numeric_limits<size_t>::max() - size)
            return 0;
        size += nameBytes;
    }
    return size;
}

size_t PeModuleRegistry::pebLoaderDataCapacity() const {
    constexpr size_t kGranularity = 0x10000U;
    const size_t size = pebLoaderDataSize();
    if (size == 0) return 0;
    // Round up so a few more modules fit without reallocating the block.
    const size_t rounded = (size + kGranularity - 1U) & ~(kGranularity - 1U);
    return rounded == 0 ? size : rounded;
}

bool PeModuleRegistry::refreshPebLoaderData() const {
    if (pebLoaderStorage_ == 0 || pebLoaderStorageSize_ == 0) return false;
    return initializePebLoaderData(pebLoaderPeb_, pebLoaderStorage_,
                                   pebLoaderStorageSize_);
}

bool PeModuleRegistry::initializePebLoaderData(uint64_t pebAddress,
                                                uint64_t storageAddress,
                                                size_t storageSize) const {
    constexpr uint64_t kPebLdrOffset = 0x18U;
    constexpr size_t kLdrHeaderSize = 0x58U;
    constexpr size_t kEntriesOffset = 0x60U;
    constexpr size_t kEntrySize = 0x80U;
    constexpr size_t kListHeadOffsets[] = {0x10U, 0x20U, 0x30U};
    constexpr size_t kEntryLinkOffsets[] = {0x00U, 0x10U, 0x20U};
    struct ListEntry {
        uint64_t flink;
        uint64_t blink;
    };
    struct UnicodeString {
        uint16_t length;
        uint16_t maximumLength;
        uint32_t padding;
        uint64_t buffer;
    };
    static_assert(sizeof(ListEntry) == 16U, "x64 LIST_ENTRY layout");
    static_assert(sizeof(UnicodeString) == 16U, "x64 UNICODE_STRING layout");

    const size_t requiredSize = pebLoaderDataSize();
    const std::vector<PeImage*> images = loadedModules();
    if (requiredSize == 0 || storageSize < requiredSize ||
        storageAddress > UINT64_MAX - requiredSize ||
        pebAddress > UINT64_MAX - kPebLdrOffset || memory_ == nullptr)
        return false;

    std::vector<uint8_t> block;
    std::vector<size_t> entryOffsets;
    try {
        block.assign(requiredSize, 0);
        entryOffsets.reserve(images.size());
    } catch (const std::bad_alloc&) {
        return false;
    }

    const uint32_t headerLength = static_cast<uint32_t>(kLdrHeaderSize);
    const uint8_t initialized = 1U;
    std::memcpy(block.data(), &headerLength, sizeof(headerLength));
    std::memcpy(block.data() + 4U, &initialized, sizeof(initialized));

    size_t nextEntry = kEntriesOffset;
    for (const PeImage* image : images) {
        const std::string name = moduleName(image);
        const size_t nameBytes = (name.size() + 1U) * sizeof(uint16_t);
        nextEntry = (nextEntry + 7U) & ~size_t{7U};
        const size_t entryOffset = nextEntry;
        nextEntry += kEntrySize;
        nextEntry = (nextEntry + 7U) & ~size_t{7U};
        const size_t nameOffset = nextEntry;
        nextEntry += nameBytes;
        entryOffsets.push_back(entryOffset);

        const uint64_t imageBase = image->base();
        const uint64_t entryPoint = image->entryPoint();
        const uint32_t imageSize = image->imageSize();
        const uint32_t flags = image->isDll() ? 0x00000004U : 0U;
        const uint16_t loadCount = 1U;
        const UnicodeString moduleNameString{
                static_cast<uint16_t>(name.size() * sizeof(uint16_t)),
                static_cast<uint16_t>((name.size() + 1U) * sizeof(uint16_t)),
                0U, storageAddress + nameOffset};
        std::memcpy(block.data() + entryOffset + 0x30U,
                    &imageBase, sizeof(imageBase));
        std::memcpy(block.data() + entryOffset + 0x38U,
                    &entryPoint, sizeof(entryPoint));
        std::memcpy(block.data() + entryOffset + 0x40U,
                    &imageSize, sizeof(imageSize));
        std::memcpy(block.data() + entryOffset + 0x48U,
                    &moduleNameString, sizeof(moduleNameString));
        std::memcpy(block.data() + entryOffset + 0x58U,
                    &moduleNameString, sizeof(moduleNameString));
        std::memcpy(block.data() + entryOffset + 0x68U,
                    &flags, sizeof(flags));
        std::memcpy(block.data() + entryOffset + 0x6CU,
                    &loadCount, sizeof(loadCount));
        for (size_t character = 0; character < name.size(); ++character) {
            const uint16_t codeUnit =
                    static_cast<uint8_t>(name[character]);
            std::memcpy(block.data() + nameOffset +
                                character * sizeof(codeUnit),
                        &codeUnit, sizeof(codeUnit));
        }
    }

    const auto entryAddress = [&](const PeImage* image) -> uint64_t {
        for (size_t index = 0; index < images.size(); ++index) {
            if (images[index] == image)
                return storageAddress + entryOffsets[index];
        }
        return 0;
    };
    const auto writeList = [&](const std::vector<PeImage*>& order,
                               size_t headOffset, size_t linkOffset) {
        const uint64_t headAddress = storageAddress + headOffset;
        ListEntry head{headAddress, headAddress};
        if (!order.empty()) {
            head.flink = entryAddress(order.front()) + linkOffset;
            head.blink = entryAddress(order.back()) + linkOffset;
        }
        std::memcpy(block.data() + headOffset, &head, sizeof(head));
        for (size_t index = 0; index < order.size(); ++index) {
            const uint64_t next = index + 1U < order.size()
                    ? entryAddress(order[index + 1U]) + linkOffset
                    : headAddress;
            const uint64_t previous = index != 0
                    ? entryAddress(order[index - 1U]) + linkOffset
                    : headAddress;
            const ListEntry links{next, previous};
            const size_t entryIndex = static_cast<size_t>(
                    std::find(images.begin(), images.end(), order[index]) -
                    images.begin());
            std::memcpy(block.data() + entryOffsets[entryIndex] + linkOffset,
                        &links, sizeof(links));
        }
    };

    std::vector<PeImage*> memoryOrder = images;
    std::sort(memoryOrder.begin(), memoryOrder.end(),
              [](const PeImage* left, const PeImage* right) {
                  return left->base() < right->base();
              });
    std::vector<PeImage*> initialization = initializationOrder();
    initialization.erase(
            std::remove_if(initialization.begin(), initialization.end(),
                           [&](const PeImage* image) {
                               return image == nullptr ||
                                      std::find(images.begin(), images.end(),
                                                image) == images.end();
                           }),
            initialization.end());

    writeList(images, kListHeadOffsets[0], kEntryLinkOffsets[0]);
    writeList(memoryOrder, kListHeadOffsets[1], kEntryLinkOffsets[1]);
    writeList(initialization, kListHeadOffsets[2], kEntryLinkOffsets[2]);

    if (rottr_guest_write(memory_, static_cast<uintptr_t>(storageAddress),
                          block.data(), block.size()) != 0)
        return false;
    if (rottr_guest_write(
                memory_, static_cast<uintptr_t>(pebAddress + kPebLdrOffset),
                &storageAddress, sizeof(storageAddress)) != 0)
        return false;
    // Remember the block so refreshPebLoaderData() can rebuild it in place
    // after a module is loaded during guest execution.
    pebLoaderPeb_ = pebAddress;
    pebLoaderStorage_ = storageAddress;
    pebLoaderStorageSize_ = storageSize;
    return true;
}

bool PeModuleRegistry::resolveModuleExport(uint64_t base,
                                          const std::string& name,
                                          uint16_t ordinal, bool byOrdinal,
                                          uint64_t& address) {
    PeImage* image = findModuleByBase(base);
    if (image == nullptr) return false;
    return resolveExport(image, name, ordinal, byOrdinal, address, 0);
}

PeImage* PeModuleRegistry::addImage(std::unique_ptr<PeImage> image,
                                    const std::string& name) {
    if (!image || !image->loaded()) return nullptr;
    Module module;
    module.name = normalize(name);
    module.image = std::move(image);
    module.refs = 1;
    for (const PeImportRequest& import : module.image->imports()) {
        const std::string dependency = normalize(import.module);
        if (std::find(module.dependencies.begin(), module.dependencies.end(),
                      dependency) == module.dependencies.end())
            module.dependencies.push_back(dependency);
    }
    PeImage* result = module.image.get();
    modules_.push_back(std::move(module));
    return result;
}

bool PeModuleRegistry::resolveExport(PeImage* image, const std::string& name,
                                     uint16_t ordinal, bool byOrdinal,
                                     uint64_t& address, int depth) {
    if (image == nullptr || depth >= 8) return false;
    PeExport exported;
    const bool found = byOrdinal ? image->findExportByOrdinal(ordinal, exported)
                                 : image->findExport(name, exported);
    if (!found) return false;
    if (exported.forwarder.empty()) {
        address = exported.address;
        return address != 0;
    }
    const size_t separator = exported.forwarder.find('.');
    if (separator == std::string::npos || separator == 0) return false;
    PeImportRequest forwarded;
    forwarded.module = exported.forwarder.substr(0, separator);
    const std::string normalizedModule = normalize(forwarded.module);
    if (normalizedModule.size() < 4U ||
        normalizedModule.compare(normalizedModule.size() - 4U, 4U, ".dll") != 0)
        forwarded.module += ".dll";
    const std::string symbol = exported.forwarder.substr(separator + 1U);
    if (!symbol.empty() && symbol[0] == '#') {
        forwarded.byOrdinal = true;
        const std::string ordinalText = symbol.substr(1U);
        unsigned ordinalValue = 0;
        const char* begin = ordinalText.data();
        const char* end = begin + ordinalText.size();
        const auto parsed = std::from_chars(begin, end, ordinalValue);
        if (ordinalText.empty() || parsed.ec != std::errc{} || parsed.ptr != end ||
            ordinalValue > 0xffffU)
            return false;
        forwarded.ordinal = static_cast<uint16_t>(ordinalValue);
    } else {
        forwarded.function = symbol;
    }
    return resolveImportAtDepth(forwarded, address,
                                static_cast<unsigned>(depth + 1));
}

bool PeModuleRegistry::resolveImport(const PeImportRequest& request,
                                     uint64_t& address) {
    return resolveImportAtDepth(request, address, 0);
}

namespace {

// API-set resolver: maps api-ms-win-* and ext-ms-win-* stub DLL names to the
// real host module that implements them, per Windows API-set schema.
std::string resolveApiSetModule(const std::string& name) {
    std::string lower;
    lower.reserve(name.size());
    for (char c : name)
        lower.push_back(static_cast<char>(
                std::tolower(static_cast<unsigned char>(c))));
    const auto startsWith = [&](const char* prefix) {
        const size_t length = std::strlen(prefix);
        return lower.compare(0, length, prefix) == 0;
    };

    if (startsWith("api-ms-win-crt-")) return "ucrtbase.dll";
    if (startsWith("api-ms-win-core-")) return "kernel32.dll";
    if (startsWith("ext-ms-win-")) return "kernelbase.dll";
    if (startsWith("api-ms-win-eventing-")) return "advapi32.dll";
    if (startsWith("api-ms-win-security-")) return "advapi32.dll";
    if (startsWith("api-ms-win-synch-")) return "kernel32.dll";
    if (startsWith("api-ms-win-service-")) return "advapi32.dll";
    if (startsWith("api-ms-win-stats-")) return "kernel32.dll";
    if (startsWith("api-ms-win-time-")) return "kernel32.dll";
    if (startsWith("api-ms-win-console-")) return "kernel32.dll";
    if (startsWith("api-ms-win-process-")) return "kernel32.dll";
    if (startsWith("api-ms-win-threadpool-")) return "kernel32.dll";
    if (startsWith("api-ms-win-ntuser-")) return "user32.dll";
    if (startsWith("api-ms-win-gdi-")) return "gdi32.dll";
    if (startsWith("api-ms-win-shlwapi-")) return "shlwapi.dll";
    if (startsWith("api-ms-win-shell-")) return "shell32.dll";
    if (startsWith("api-ms-win-version-")) return "version.dll";
    if (startsWith("api-ms-win-winsock-") ||
        startsWith("api-ms-win-net-"))
        return "ws2_32.dll";
    return {};
}

std::string normalizedSystemModule(const std::string& name) {
    const size_t separator = name.find_last_of("/\\\\");
    const size_t start = separator == std::string::npos ? 0 : separator + 1U;
    std::string result;
    result.reserve(name.size() - start + 4U);
    for (size_t i = start; i < name.size(); ++i)
        result.push_back(static_cast<char>(
                std::tolower(static_cast<unsigned char>(name[i]))));
    if (result.size() < 4U ||
        result.compare(result.size() - 4U, 4U, ".dll") != 0)
        result += ".dll";
    return result;
}

bool isUnimplementedWindowsSystemModule(const std::string& name) {
    const std::string module = normalizedSystemModule(name);
    // Windows system components are not game-directory redistributables.
    // Keep unavailable APIs trapped/reported rather than probing SAF for them.
    return module == "iphlpapi.dll" || module == "hid.dll" ||
           module == "msacm32.dll";
}

}  // namespace

std::string resolveApiSetModuleName(const std::string& name) {
    return resolveApiSetModule(name);
}

bool PeModuleRegistry::resolveImportAtDepth(const PeImportRequest& request,
                                            uint64_t& address,
                                            unsigned depth) {
    ensureHostModulesRegistered();

    const std::string requestedModule = normalize(request.module);
    if (uint64_t hostAddr = resolveHostExport(
                requestedModule, request.function, request.ordinal,
                request.byOrdinal)) {
        address = hostAddr;
        return true;
    }

    std::string moduleToLoad = requestedModule;
    const bool isApiSet = requestedModule.rfind("api-ms-win-", 0) == 0 ||
                          requestedModule.rfind("ext-ms-win-", 0) == 0;
    if (isApiSet) {
        const std::string realModule = resolveApiSetModule(requestedModule);
        if (realModule.empty()) return false;
        if (uint64_t hostAddr = resolveHostExport(
                    realModule, request.function, request.ordinal,
                    request.byOrdinal)) {
            address = hostAddr;
            return true;
        }
        if (isHostModuleRegistered(realModule) ||
            isUnimplementedWindowsSystemModule(realModule))
            return false;
        // Probe app-local providers (for example ucrtbase.dll) once under the
        // canonical provider name, not once per api-ms-win-crt-* contract.
        moduleToLoad = realModule;
    }

    // A missing export in an implemented Windows module is an unimplemented
    // API, not a missing DLL that belongs beside the game executable.
    if (isHostModuleRegistered(moduleToLoad) ||
        isUnimplementedWindowsSystemModule(moduleToLoad))
        return false;

    Module* module = findModuleEntry(moduleToLoad);
    if (module == nullptr) {
        std::string error;
        loadModule(moduleToLoad, &error);
        module = findModuleEntry(moduleToLoad);
    }
    if (module == nullptr || module->image == nullptr || module->failed)
        return false;
    if (!resolveExport(module->image.get(), request.function, request.ordinal,
                       request.byOrdinal, address, static_cast<int>(depth)))
        return false;
    return true;
}

PeImage* PeModuleRegistry::loadModule(const std::string& name, std::string* error,
                                      const PeLoadOptions& extraOptions) {
    const std::string key = normalize(name);
    if (Module* existing = findModuleEntry(key)) {
        if (existing->failed) {
            if (error) *error = "module failed to load: " + name;
            return nullptr;
        }
        ++existing->refs;
        return existing->image.get();
    }
    if (!opener_) {
        if (error) *error = "no file opener for " + name;
        return nullptr;
    }
    std::vector<uint8_t> bytes;
    if (!opener_(key, bytes) || bytes.empty()) {
        Module failedModule;
        failedModule.name = key;
        failedModule.failed = true;
        modules_.push_back(std::move(failedModule));
        if (error) {
            *error = isOptionalHardwareModule(key)
                         ? "optional hardware module unavailable: " + name
                         : "module not found: " + name;
        }
        // S16: a missing ownership module is reported, never substituted.
        if (isOwnershipCheckModule(key))
            noteOwnershipGateUnavailable(key, "module unavailable");
        return nullptr;
    }

    // Insert the placeholder before mapping: exports become available as soon
    // as sections are copied, so a dependency cycle can resolve the module
    // that is still loading instead of recursing forever.
    Module module;
    module.name = key;
    module.image.reset(new PeImage());
    module.refs = 1;
    module.loading = true;
    modules_.push_back(std::move(module));
    const size_t myIndex = modules_.size() - 1;
    PeImage* result = modules_[myIndex].image.get();

    PeLoadOptions options = extraOptions;
    options.importResolver = [this](const PeImportRequest& request, uint64_t& address) {
        return resolveImport(request, address);
    };
    const PeLoadError status = result->load(memory_, bytes.data(), bytes.size(), options);
    modules_[myIndex].loading = false;
    if (status != PeLoadError::None) {
        modules_[myIndex].failed = true;
        if (error) {
            *error = (isOptionalHardwareModule(key)
                          ? std::string("optional hardware module failed to load: ")
                          : std::string(describePeLoadError(status)) + ": ") +
                     name;
        }
        if (isOwnershipCheckModule(key))
            noteOwnershipGateUnavailable(key, "module failed to load");
        return nullptr;
    }
    // S43: Bink is loaded by the game and renders into a D3D11 texture that
    // DXVK presents; its audio goes through the WINMM/XAudio2 host modules.
    // Record the mapped image and TLS state so a phone log shows whether the
    // intro can reach those paths instead of only "module loaded".
    if (key == "bink2w64.dll") {
        char line[256];
        std::snprintf(line, sizeof(line),
                      "S43 BINK: bink2w64.dll mapped base=0x%llx entry=0x%llx "
                      "tls=%s callbacks=%llu",
                      static_cast<unsigned long long>(result->base()),
                      static_cast<unsigned long long>(result->entryPoint()),
                      result->hasTls() ? "yes" : "no",
                      static_cast<unsigned long long>(
                              result->tlsCallbackAddresses().size()));
        logBootReport(line);
    }
    // S15: a DLL loaded after startup must appear in PEB->Ldr too.
    if (pebLoaderStorage_ != 0 && !refreshPebLoaderData()) {
        fprintf(stderr,
                "ROTTR: could not publish %s in the PEB loader lists (block full)\n",
                key.c_str());
    }
    // Record dependencies from this module's imports (for initialization
    // order: dependencies must initialize before dependents). Use myIndex
    // (not modules_.back()) because recursive loadModule calls may have
    // appended new modules after this one.
    for (const auto& imp : result->imports()) {
        const std::string& depName = imp.module;
        if (std::find(modules_[myIndex].dependencies.begin(),
                      modules_[myIndex].dependencies.end(),
                      normalize(depName)) == modules_[myIndex].dependencies.end()) {
            modules_[myIndex].dependencies.push_back(normalize(depName));
        }
    }
    return result;
}

std::vector<PeImage*> PeModuleRegistry::initializationOrder() const {
    std::vector<PeImage*> order;
    std::vector<uint8_t> visited(modules_.size(), 0);
    std::vector<uint8_t> active(modules_.size(), 0);
    std::function<void(size_t)> visit = [&](size_t index) {
        if (visited[index] != 0 || active[index] != 0) return;
        active[index] = 1;
        for (const std::string& dependency : modules_[index].dependencies) {
            // api-ms-win-crt-*.dll and friends are virtual names. The real
            // module (ucrtbase.dll, kernel32.dll, ...) must initialize before
            // its dependents, so look for the resolved name as well.
            const std::string mapped = resolveApiSetModule(dependency);
            size_t found = modules_.size();
            for (size_t i = 0; i < modules_.size(); ++i) {
                if (modules_[i].name == dependency) {
                    found = i;
                    break;
                }
            }
            if (found == modules_.size() && !mapped.empty()) {
                for (size_t i = 0; i < modules_.size(); ++i) {
                    if (modules_[i].name == mapped) {
                        found = i;
                        break;
                    }
                }
            }
            if (found != modules_.size()) visit(found);
        }
        active[index] = 0;
        visited[index] = 1;
        if (modules_[index].image != nullptr &&
            modules_[index].image->loaded())
            order.push_back(modules_[index].image.get());
    };
    for (size_t i = 0; i < modules_.size(); ++i) visit(i);
    return order;
}

bool PeModuleRegistry::callEntryPoints(rottr_cpu& cpu,
                                      const X64GuestMemory& memory) {
    failedModuleName_.clear();
    for (PeImage* image : initializationOrder()) {
        if (image == nullptr || !image->isDll()) continue;
        if (!initializeModule(image, cpu, memory, true)) return false;
    }
    return true;
}

bool PeModuleRegistry::detachEntryPoints(rottr_cpu& cpu,
                                         const X64GuestMemory& memory) {
    const std::vector<PeImage*> order = initializationOrder();
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        PeImage* image = *it;
        if (image == nullptr || !image->isDll()) continue;
        bool initialized = false;
        for (const Module& module : modules_) {
            if (module.image.get() == image) {
                initialized = module.initialized;
                break;
            }
        }
        if (!initialized) continue;
        if (image->hasTls() &&
            !image->runTlsCallbacksWithReason(cpu, memory, 0U))
            return false;
        uint64_t result = 0;
        if (!image->callDllMain(cpu, memory, 0U, result)) return false;
        for (Module& module : modules_) {
            if (module.image.get() == image) {
                module.initialized = false;
                break;
            }
        }
    }
    return true;
}

bool PeModuleRegistry::initializeModule(PeImage* image, rottr_cpu& cpu,
                                       const X64GuestMemory& memory,
                                       bool staticTlsReady) {
    if (image == nullptr || !image->loaded()) return false;
    Module* entry = nullptr;
    for (Module& module : modules_) {
        if (module.image.get() == image) {
            entry = &module;
            break;
        }
    }
    if (entry == nullptr) return false;
    if (entry->failed) {
        entry->initializing = false;
        noteFailedModule(entry->name);
        return false;
    }
    if (!image->isDll()) {
        entry->initialized = true;
        return true;
    }
    if (entry->initialized || entry->initializing ||
        entry->ownershipGateRejected)
        return true;
    entry->initializing = true;
    const std::vector<std::string> dependencies = entry->dependencies;
    for (const std::string& dependency : dependencies) {
        Module* dependencyEntry = findModuleEntry(dependency);
        if (dependencyEntry == nullptr || dependencyEntry->image == nullptr ||
            !dependencyEntry->image->isDll())
            continue;
        if (!initializeModule(dependencyEntry->image.get(), cpu, memory,
                              staticTlsReady)) {
            for (Module& module : modules_) {
                if (module.image.get() == image) {
                    module.initializing = false;
                    module.failed = true;
                    break;
                }
            }
            return false;
        }
    }

    entry = nullptr;
    for (Module& module : modules_) {
        if (module.image.get() == image) {
            entry = &module;
            break;
        }
    }
    if (entry == nullptr || entry->failed) return false;
    const std::string entryName = entry->name;
    // E1: the shipped C/C++ runtime (ucrtbase/vcruntime140/msvcp140) always
    // has its static TLS template ready; it is loaded as a real module and its
    // exports (malloc/free, memcpy, operator new, _initterm, _CxxThrowException,
    // ...) are used directly rather than shadowed by host stubs.
    std::string loweredName = entryName;
    for (char& c : loweredName)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool crtModule = loweredName == "ucrtbase.dll" ||
                           loweredName == "vcruntime140.dll" ||
                           loweredName == "msvcp140.dll";
    const bool tlsReady = staticTlsReady || crtModule ||
                          image->staticTlsSlotIndex_ != 0xffffffffU;
    const bool isOwnershipModule = isOwnershipCheckModule(entryName);
    if (!isOwnershipModule && image->hasTls() && !tlsReady) {
        entry->initializing = false;
        entry->failed = true;
        noteFailedModule(entryName);
        return false;
    }

    const std::vector<ApiCallRecord> previousApiCall = recentApiCalls(1);
    const uint64_t apiSequenceBefore =
            previousApiCall.empty() ? 0 : previousApiCall.back().sequence;
    uint64_t result = 0;
    const bool tlsOk = !image->hasTls() || image->runTlsCallbacks(cpu, memory);
    const bool dllMainOk =
            tlsOk && image->callDllMain(cpu, memory, 1U, result);
    const std::vector<ApiCallRecord> entryApiCalls = recentApiCalls(256);
    if (!tlsOk || !dllMainOk) {
        // Ownership modules (Steam/EOS) sometimes abort their DllMain/TLS
        // with an inline int3 instead of returning FALSE. Treat that as an
        // unavailable ownership gate (HG-1) so boot can continue, while real
        // unsupported instructions (test_s16_ownership_fault) still fail.
        if (isOwnershipModule) {
            rottr::X64StopReason stopReason = rottr::X64StopReason::Halted;
            uint64_t stopRip = 0;
            uint64_t stopFault = 0;
            if (rottr::lastX64StopReason(stopReason, stopRip, stopFault) &&
                stopReason == rottr::X64StopReason::InvalidCpuState) {
                for (Module& module : modules_) {
                    if (module.image.get() != image) continue;
                    module.initializing = false;
                    module.failed = false;
                    module.ownershipGateRejected = true;
                    break;
                }
                // The guest may have asked to stop (abort() -> ExitProcess(3)
                // inside this DllMain). That request ended only this module's
                // entry point; it must not stop the next DLL's DllMain.
                std::string reason =
                        "DllMain or TLS callback hit int3 (invalid CPU state)";
                if (isExitRequested()) {
                    reason = "DllMain called ExitProcess(" +
                             std::to_string(getExitCode()) + ")";
                }
                if (lastGuestFastFailCode() != 0xffffffffU) {
                    reason = "DllMain raised fast-fail code " +
                             std::to_string(lastGuestFastFailCode()) +
                             " (int 29h)";
                }
                resetExitRequest();
                resetX64ExecutionStop();
                recordGuestFastFailCode(0xffffffffU);
                const std::string failedApi =
                        failedApiDescription(entryApiCalls, apiSequenceBefore);
                if (!failedApi.empty())
                    reason += " after " + failedApi;
                noteOwnershipGateUnavailable(entryName, reason);
                return true;
            }
        }
        for (Module& module : modules_) {
            if (module.image.get() != image) continue;
            module.initializing = false;
            module.failed = true;
            break;
        }
        noteFailedModule(entry->name);
        return false;
    }

    const bool initialized = result != 0;
    const bool ownershipGateRejected = !initialized && isOwnershipModule;

    if (ownershipGateRejected) {
        std::string reason =
                "DllMain returned FALSE for DLL_PROCESS_ATTACH";
        const std::string failedApi =
                failedApiDescription(entryApiCalls, apiSequenceBefore);
        if (!failedApi.empty())
            reason += " after " + failedApi;
        noteOwnershipGateUnavailable(
                entryName, reason);
    }

    for (Module& module : modules_) {
        if (module.image.get() != image) continue;
        module.initializing = false;
        module.initialized = initialized;
        module.failed = !initialized && !ownershipGateRejected;
        module.ownershipGateRejected = ownershipGateRejected;
        break;
    }
    if (!initialized && !ownershipGateRejected)
        noteFailedModule(entryName);
    return initialized || ownershipGateRejected;
}

bool PeModuleRegistry::runTlsCallbacks(PeImage* image, rottr_cpu& cpu,
                                       const X64GuestMemory& memory) {
    return image != nullptr && image->runTlsCallbacks(cpu, memory);
}

bool PeModuleRegistry::runThreadCallbacks(rottr_cpu& cpu,
                                          const X64GuestMemory& memory,
                                          uint32_t reason) {
    for (PeImage* image : initializationOrder()) {
        if (image == nullptr || !image->isDll() || !image->hasTls()) continue;
        if (!image->runTlsCallbacksWithReason(cpu, memory, reason))
            return false;
    }
    return true;
}

bool PeModuleRegistry::initializeThreadTLS(
        uint64_t tlsVectorAddress, size_t slotCount,
        std::vector<uint64_t>& allocations) {
    allocations.clear();
    constexpr size_t kMaxTlsSlots = 65536;
    if (memory_ == nullptr || slotCount == 0 || slotCount > kMaxTlsSlots ||
        slotCount > std::numeric_limits<size_t>::max() / sizeof(uint64_t))
        return false;
    const size_t vectorSize = slotCount * sizeof(uint64_t);
    rottr_mem_result checked{};
    if (rottr_guest_check(memory_, static_cast<uintptr_t>(tlsVectorAddress),
                          vectorSize, ROTTR_MEM_WRITE, &checked) != 1)
        return false;
    std::vector<uint64_t> zeroedVector(slotCount, 0);
    if (rottr_guest_write(memory_, static_cast<uintptr_t>(tlsVectorAddress),
                          zeroedVector.data(), vectorSize) != 0)
        return false;

    uint32_t nextSlotIndex = 0;
    for (Module& module : modules_) {
        PeImage* image = module.image.get();
        if (image == nullptr || !image->hasTls()) continue;
        if (image->staticTlsSlotIndex_ == 0xffffffffU) {
            if (nextSlotIndex == 0xffffffffU) {
                releaseThreadTLS(allocations);
                allocations.clear();
                return false;
            }
            image->staticTlsSlotIndex_ = nextSlotIndex;
        }
        const uint32_t slotIndex = image->staticTlsSlotIndex_;
        if (slotIndex >= slotCount) {
            releaseThreadTLS(allocations);
            allocations.clear();
            return false;
        }
        nextSlotIndex = std::max(nextSlotIndex, slotIndex + 1U);
        uint64_t allocation = 0;
        if (!image->initializeStaticTls(slotIndex, tlsVectorAddress,
                                        slotCount, allocation)) {
            releaseThreadTLS(allocations);
            allocations.clear();
            return false;
        }
        allocations.push_back(allocation);
    }
    return true;
}

bool PeModuleRegistry::releaseThreadTLS(
        const std::vector<uint64_t>& allocations) const {
    if (memory_ == nullptr && !allocations.empty()) return false;
    bool released = true;
    for (uint64_t allocation : allocations) {
        if (allocation != 0 &&
            rottr_guest_release_region(
                    memory_, reinterpret_cast<void*>(
                                     static_cast<uintptr_t>(allocation)),
                    0) != 0)
            released = false;
    }
    return released;
}

bool PeImage::normalizeTlsAddress(uint64_t value, bool allowImageEnd,
                                 uint64_t& address) const {
    address = 0;
    if (value == 0) return true;
    const uint64_t maximumOffset = allowImageEnd ? imageSize_ : imageSize_ - 1U;
    if (value >= base_ && value - base_ <= maximumOffset) {
        address = value;
        return true;
    }
    if (value >= preferredBase_ && value - preferredBase_ <= maximumOffset) {
        const uint64_t offset = value - preferredBase_;
        if (offset > UINT64_MAX - base_) return false;
        address = base_ + offset;
        return true;
    }
    if (value <= maximumOffset) {
        if (value > UINT64_MAX - base_) return false;
        address = base_ + value;
        return true;
    }
    return false;
}

bool PeImage::initializeStaticTls(uint32_t slotIndex,
                                  uint64_t tlsVectorAddress,
                                  size_t slotCount,
                                  uint64_t& allocation) const {
    allocation = 0;
    constexpr uint64_t kMaxTlsBlockSize = 64ULL * 1024ULL * 1024ULL;
    if (!loaded_ || !hasTls() || memory_ == nullptr || tlsIndex_ == 0 ||
        slotIndex >= slotCount ||
        (tlsStart_ == 0 && tlsEnd_ != 0) ||
        tlsEnd_ < tlsStart_)
        return false;
    const uint64_t rawSize = tlsEnd_ - tlsStart_;
    const uint64_t totalSize = rawSize + static_cast<uint64_t>(tlsZeroFill_);
    if (totalSize < rawSize || totalSize > kMaxTlsBlockSize) return false;
    const uint64_t allocationSize = std::max<uint64_t>(totalSize, 1);
    if (allocationSize >
                std::numeric_limits<size_t>::max() -
                        (ROTTR_GUEST_PAGE_SIZE - 1U) ||
        slotIndex > (UINT64_MAX - tlsVectorAddress) / sizeof(uint64_t))
        return false;
    const uint64_t slotAddress =
            tlsVectorAddress + static_cast<uint64_t>(slotIndex) * sizeof(uint64_t);
    rottr_mem_result checked{};
    if (rottr_guest_check(memory_, static_cast<uintptr_t>(slotAddress),
                          sizeof(uint64_t), ROTTR_MEM_WRITE, &checked) != 1 ||
        rottr_guest_check(memory_, static_cast<uintptr_t>(tlsIndex_),
                          sizeof(slotIndex), ROTTR_MEM_WRITE, &checked) != 1)
        return false;

    std::vector<uint8_t> initialData(static_cast<size_t>(totalSize), 0);
    if (rawSize != 0 &&
        !read(tlsStart_, initialData.data(), static_cast<size_t>(rawSize)))
        return false;

    const std::size_t commitSize = static_cast<std::size_t>(
            (allocationSize + ROTTR_GUEST_PAGE_SIZE - 1U) &
            ~(static_cast<uint64_t>(ROTTR_GUEST_PAGE_SIZE) - 1U));
    void* region = rottr_guest_reserve_region(
            memory_, nullptr, static_cast<size_t>(allocationSize));
    if (region == nullptr) return false;
    const uint64_t blockAddress = reinterpret_cast<uintptr_t>(region);
    if (rottr_guest_commit_pages(memory_, static_cast<uintptr_t>(blockAddress),
                                 commitSize) != 0 ||
        (!initialData.empty() &&
         rottr_guest_write(memory_, static_cast<uintptr_t>(blockAddress),
                           initialData.data(), initialData.size()) != 0)) {
        rottr_guest_release_region(memory_, region, 0);
        return false;
    }

    const uint64_t blockPointer = blockAddress;
    if (rottr_guest_write(memory_, static_cast<uintptr_t>(tlsIndex_),
                          &slotIndex, sizeof(slotIndex)) != 0 ||
        rottr_guest_write(memory_, static_cast<uintptr_t>(slotAddress),
                          &blockPointer, sizeof(blockPointer)) != 0) {
        rottr_guest_release_region(memory_, region, 0);
        return false;
    }
    allocation = blockAddress;
    return true;
}

std::vector<uint64_t> PeImage::tlsCallbackAddresses() const {
    std::vector<uint64_t> result;
    if (!readTlsCallbackAddresses(result)) result.clear();
    return result;
}

bool PeImage::readTlsCallbackAddresses(
        std::vector<uint64_t>& addresses) const {
    addresses.clear();
    if (!hasTls() || tlsCallbacks_ == 0) return true;
    // The PE stores callback VAs; accept RVAs and preferred-base VAs in
    // synthetic fixtures too, while normalizing them to the loaded image.
    if (tlsCallbacks_ < base_ || tlsCallbacks_ - base_ >= imageSize_)
        return false;
    const uint64_t available =
            imageSize_ - (tlsCallbacks_ - base_);
    bool terminated = false;
    for (uint64_t off = 0; off + sizeof(uint64_t) <= available;
         off += sizeof(uint64_t)) {
        uint64_t addr = 0;
        if (!read(tlsCallbacks_ + off, &addr, sizeof(addr))) return false;
        if (addr == 0) {
            terminated = true;
            break;
        }
        uint64_t callbackAddress = 0;
        if (!normalizeTlsAddress(addr, false, callbackAddress)) return false;
        addresses.push_back(callbackAddress);
    }
    return terminated;
}

bool PeImage::runTlsCallbacks(rottr_cpu& cpu,
                              const X64GuestMemory& guest) const {
    return runTlsCallbacksWithReason(cpu, guest, 1U);
}

bool PeImage::runTlsCallbacksWithReason(rottr_cpu& cpu,
                                        const X64GuestMemory& guest,
                                        uint32_t reason) const {
    const std::vector<uint64_t> cbs = tlsCallbackAddresses();
    if (cbs.empty()) return true;
    const uint64_t kDllHandle = base_;
    for (uint64_t cb : cbs) {
        uint64_t result = 0;
        if (!rottr::callGuestProc(rottr::registerGuestCallback(cb), cpu, guest,
                                  kDllHandle, reason, 0, 0, result)) {
            return false;
        }
    }
    return true;
}

bool PeImage::callDllMain(rottr_cpu& cpu, const X64GuestMemory& guest,
                          uint32_t reason, uint64_t& outResult) const {
    if (!loaded() || !isDll()) return false;
    // PE DLLs may have no entry point. Windows skips DllMain in that case;
    // TLS callbacks (if present) are still dispatched separately.
    if (entryRva() == 0) {
        outResult = 1;
        return true;
    }
    uint64_t result = 0;
    if (!rottr::callGuestProc(rottr::registerGuestCallback(entryPoint()), cpu,
                              guest, base_, reason, 0, 0, result)) {
        return false;
    }
    outResult = result;
    return true;
}

PeUnwindTable* PeImage::unwindTable() {
    if (!loaded_) return nullptr;
    if (unwindTable_) return unwindTable_.get();
    if (fileBytes_.empty()) return nullptr;
    auto table = std::make_unique<PeUnwindTable>();
    if (!table->parseFromImage(fileBytes_.data(), fileBytes_.size(),
                               base_)) {
        return nullptr;
    }
    unwindTable_ = std::move(table);
    return unwindTable_.get();
}

int PeModuleRegistry::refCount(const std::string& name) const {
    const Module* module = findModuleEntry(name);
    return module == nullptr ? 0 : module->refs;
}

bool PeModuleRegistry::releaseModule(PeImage* image, rottr_cpu& cpu,
                                     const X64GuestMemory& memory) {
    if (image == nullptr) return false;
    Module* entry = nullptr;
    for (Module& module : modules_) {
        if (module.image.get() == image) {
            entry = &module;
            break;
        }
    }
    if (entry == nullptr) return false;
    if (entry->refs > 0) --entry->refs;
    if (entry->refs > 0) return true;
    if (!image->isDll()) return true;
    uint64_t result = 0;
    return image->callDllMain(cpu, memory, 0U, result);
}

std::string PeModuleRegistry::describe() const {
    std::string text = "Guest modules: " + std::to_string(modules_.size()) + "\n";
    for (const Module& module : modules_) {
        text += "  " + module.name + " refs=" + std::to_string(module.refs) +
                " imports=" + std::to_string(module.image->imports().size()) + "\n";
    }
    return text;
}

}  // namespace rottr
