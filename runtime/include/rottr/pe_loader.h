// PE32+ image mapper for the guest memory manager. This maps and inspects a
// user-supplied executable; it never bypasses store or ownership checks.
#pragma once

#include "rottr/guest.h"
#include "rottr/guest_mem.h"
#include "rottr/x64_runtime.h"
#include "rottr/se_unwind.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rottr {

enum class PeLoadError : uint8_t {
    None,
    InvalidDosHeader,
    InvalidPeSignature,
    TruncatedHeaders,
    UnsupportedOptionalHeader,
    TooManySections,
    InvalidSectionTable,
    SectionOutOfRange,
    TruncatedSectionData,
    ImageOutOfRange,
    AllocationFailed,
    InvalidRelocationTable,
    UnsupportedRelocation,
    InvalidImportTable,
    InvalidExportTable,
    InvalidTlsDirectory,
    NotLoaded
};

const char* describePeLoadError(PeLoadError error);

struct PeSectionInfo {
    std::string name;
    uint32_t rva = 0;
    uint32_t virtualSize = 0;
    uint32_t rawSize = 0;
    uint32_t rawOffset = 0;
    uint32_t characteristics = 0;
    uint32_t protection = 0;  // ROTTR_MEM_* bits applied to this section
};

struct PeImportRequest {
    std::string module;
    std::string function;
    uint16_t ordinal = 0;
    bool byOrdinal = false;
    uint64_t iatRva = 0;
};

struct PeExport {
    std::string name;
    uint16_t ordinal = 0;
    uint64_t address = 0;       // guest address, or 0 for a forwarded export
    std::string forwarder;      // "DLL.Function" / "DLL.#ordinal" when forwarded
};

struct PeMissingImport {
    std::string description;    // "KERNEL32.dll!Sleep" or "KERNEL32.dll!#17"
    uint64_t trapAddress = 0;   // guest address of the trap thunk
    uint64_t iatRva = 0;
};

using PeImportResolver = std::function<bool(const PeImportRequest&, uint64_t& address)>;

struct PeLoadOptions {
    uint64_t loadBase = 0;               // guest address, 64 KB aligned; 0 picks the image's preferred base
    bool applyRelocations = true;        // Step 10: Apply DIR64 relocations
    bool resolveImports = true;          // Step 12: Resolve imports with traps
    bool applyProtections = true;        // Step 11: Apply section protections
    PeImportResolver importResolver;     // Import resolver callback

    // Step 15: PEB/TEB/GS base setup
    bool setupPEBTEB = false;           // Create Process/Thread Environment Blocks
    // Step 16: TLS callbacks
    bool setupTLS = false;               // Set up Thread Local Storage
    // Step 17: DllMain calling
    bool callDllMain = false;            // Call DllMain for loaded modules
    // Step 18: Import-free EXE loading
    bool entryReturns42 = false;         // Load EXE that returns 42 from entry point
};

class PeImage {
public:
    PeImage() = default;
    ~PeImage();
    PeImage(const PeImage&) = delete;
    PeImage& operator=(const PeImage&) = delete;
    PeImage(PeImage&& other) noexcept;
    PeImage& operator=(PeImage&& other) noexcept;

    // Maps `file` into `memory`. Every read of the untrusted file is bounds
    // checked; a truncated section table or payload is rejected, never padded
    // with data from outside the file.
    PeLoadError load(rottr_guest_mem* memory, const uint8_t* file, size_t fileSize,
                     const PeLoadOptions& options = {});
    void reset();

    bool loaded() const { return loaded_; }
    rottr_guest_mem* memory() const { return memory_; }
    uint64_t base() const { return base_; }
    uint64_t preferredBase() const { return preferredBase_; }
    uint32_t imageSize() const { return imageSize_; }
    uint32_t entryRva() const { return entryRva_; }
    uint64_t entryPoint() const { return loaded_ ? base_ + entryRva_ : 0; }
    bool isDll() const { return isDll_; }
    uint64_t trapBase() const { return trapBase_; }

    const std::vector<PeSectionInfo>& sections() const { return sections_; }
    const std::vector<PeImportRequest>& imports() const { return imports_; }
    const std::vector<PeMissingImport>& missingImports() const { return missingImports_; }
    const std::vector<PeExport>& exports() const { return exports_; }

    // Guest memory is authoritative: the host pointer is never used for guest
    // reads/writes unless the page check succeeds.
    bool read(uint64_t address, void* dst, size_t size) const;
    bool write(uint64_t address, const void* src, size_t size) const;

    bool vaToRva(uint64_t va, uint32_t& rva) const;
    bool findExport(const std::string& name, PeExport& result) const;
    bool findExportByOrdinal(uint16_t ordinal, PeExport& result) const;

    // Returns the "DLL!function" description when `address` is a missing-import
    // trap thunk. An empty string means the address is not a trap.
    std::string missingImportAt(uint64_t address) const;

    // TLS directory (data directory 9). Address fields are normalized to the
    // loaded guest image; all fields are zero when there is no TLS directory.
    bool hasTls() const { return tlsDirectorySize_ != 0; }
    uint64_t tlsStart() const { return tlsStart_; }
    uint64_t tlsEnd() const { return tlsEnd_; }
    uint64_t tlsIndex() const { return tlsIndex_; }
    uint64_t tlsCallbacks() const { return tlsCallbacks_; }
    uint32_t tlsZeroFill() const { return tlsZeroFill_; }

    // Guest addresses of all TLS callbacks (empty when no TLS directory or
    // the callback array is empty). Reads guest memory directly.
    std::vector<uint64_t> tlsCallbackAddresses() const;

    // Lazily builds and returns the .pdata unwind table for this image, or
    // nullptr when the image has no exception directory. Used by the guest
    // exception dispatcher (C8).
    PeUnwindTable* unwindTable();

    // Runs every TLS callback for this image in order (step 16). Each
    // callback is called as (imageBase, DLL_PROCESS_ATTACH, 0). Returns
    // false if any callback faults. The CPU's RIP/RSP are preserved across
    // each call.
    bool runTlsCallbacks(rottr_cpu& cpu, const X64GuestMemory& guest) const;

    // Runs every TLS callback for this image with an explicit reason
    // (DLL_PROCESS_ATTACH/DLL_THREAD_ATTACH/DLL_THREAD_DETACH). Returns false
    // if any callback faults.
    bool runTlsCallbacksWithReason(rottr_cpu& cpu, const X64GuestMemory& guest,
                                   uint32_t reason) const;

    // Calls DllMain at this image's entry point with the given reason
    // (step 17). Returns false if the call faults; outResult receives the
    // BOOL return value. CPU RIP/RSP are preserved.
    bool callDllMain(rottr_cpu& cpu, const X64GuestMemory& guest,
                     uint32_t reason, uint64_t& outResult) const;

    std::string describe() const;

private:
    bool normalizeTlsAddress(uint64_t value, bool allowImageEnd,
                             uint64_t& address) const;
    bool readTlsCallbackAddresses(std::vector<uint64_t>& addresses) const;
    bool initializeStaticTls(uint32_t slotIndex, uint64_t tlsVectorAddress,
                             size_t slotCount, uint64_t& allocation) const;

    friend class PeModuleRegistry;

    rottr_guest_mem* memory_ = nullptr;
    uint64_t base_ = 0;
    uint64_t preferredBase_ = 0;
    uint64_t trapBase_ = 0;
    size_t trapBytes_ = 0;
    uint32_t imageSize_ = 0;
    uint32_t headersSize_ = 0;
    uint32_t entryRva_ = 0;
    bool isDll_ = false;
    bool loaded_ = false;

    uint32_t exportDirRva_ = 0;
    uint32_t exportDirSize_ = 0;
    uint64_t tlsStart_ = 0;
    uint64_t tlsEnd_ = 0;
    uint64_t tlsIndex_ = 0;
    uint64_t tlsCallbacks_ = 0;
    uint32_t tlsDirectorySize_ = 0;
    uint32_t tlsZeroFill_ = 0;
    uint32_t staticTlsSlotIndex_ = 0xffffffffU;

    std::vector<uint8_t> fileBytes_;
    std::unique_ptr<PeUnwindTable> unwindTable_;

    std::vector<PeSectionInfo> sections_;
    std::vector<PeImportRequest> imports_;
    std::vector<PeMissingImport> missingImports_;
    std::vector<PeExport> exports_;
};

// Loads DLLs from the user's own game folder. The opener is supplied by the
// application; nothing is read from the network or from bundled game data.
// Maps an api-ms-win-* / ext-ms-win-* contract name to the implementing
// system module (for example api-ms-win-core-file -> kernel32.dll). Returns an
// empty string for unknown contracts.
std::string resolveApiSetModuleName(const std::string& name);

class PeModuleRegistry {
public:
    explicit PeModuleRegistry(rottr_guest_mem* memory) : memory_(memory) {}

    using FileOpener = std::function<bool(const std::string& name, std::vector<uint8_t>& bytes)>;
    void setFileOpener(FileOpener opener) { opener_ = std::move(opener); }

    // Takes ownership of an already mapped image (used for the main EXE).
    PeImage* addImage(std::unique_ptr<PeImage> image, const std::string& name);
    PeImage* mainModule() const;
    PeImage* findModule(const std::string& name) const;
    PeImage* findModuleByBase(uint64_t base) const;
    std::string moduleName(const PeImage* image) const;
    // Loaded guest images in Windows loader order (main EXE first).
    std::vector<PeImage*> loadedModules() const;
    // Size and initialize the x64 PEB_LDR_DATA block and its three circular lists.
    size_t pebLoaderDataSize() const;
    // pebLoaderDataSize() rounded up to Windows allocation granularity, so a
    // module loaded later still fits in the reserved block.
    size_t pebLoaderDataCapacity() const;
    bool initializePebLoaderData(uint64_t pebAddress, uint64_t storageAddress,
                                 size_t storageSize) const;
    // Rebuilds every loader list in the storage reserved at startup so a
    // module loaded after startup appears in PEB->Ldr too.
    bool refreshPebLoaderData() const;
    bool resolveModuleExport(uint64_t base, const std::string& name,
                             uint16_t ordinal, bool byOrdinal,
                             uint64_t& address);
    PeImage* loadModule(const std::string& name, std::string* error,
                        const PeLoadOptions& options = {});
    // Used as the import resolver of the main EXE and of every guest DLL.
    bool resolveImport(const PeImportRequest& request, uint64_t& address);

    // Order in which module entry points must run: dependencies first.
    std::vector<PeImage*> initializationOrder() const;
    int refCount(const std::string& name) const;

    // FreeLibrary: decrement the module's reference count and, when it reaches
    // zero, call DllMain(DLL_PROCESS_DETACH). Returns false if the image is
    // unknown or the detach entry point faults.
    bool releaseModule(PeImage* image, rottr_cpu& cpu,
                       const X64GuestMemory& memory);

    // Step 16: Invoke a loaded module's TLS callbacks (DLL_PROCESS_ATTACH).
    // Returns false if any callback faults.
    bool runTlsCallbacks(PeImage* image, rottr_cpu& cpu,
                         const X64GuestMemory& memory);

    // Invoke every loaded module's TLS callbacks with the given reason
    // (DLL_THREAD_ATTACH = 2, DLL_THREAD_DETACH = 0). Returns false if any
    // callback faults.
    bool runThreadCallbacks(rottr_cpu& cpu, const X64GuestMemory& memory,
                            uint32_t reason);

    // Creates one thread's static TLS blocks and stores their addresses in
    // the caller-provided TEB TLS vector. The caller owns the vector storage
    // and must release returned block allocations when the thread exits.
    bool initializeThreadTLS(uint64_t tlsVectorAddress, size_t slotCount,
                             std::vector<uint64_t>& allocations);
    bool releaseThreadTLS(const std::vector<uint64_t>& allocations) const;

    // Step 17: Call each loaded DLL's DllMain with DLL_PROCESS_ATTACH in
    // dependency order. Returns false if an entry point faults or rejects load.
    bool callEntryPoints(rottr_cpu& cpu, const X64GuestMemory& memory);
    // Name of the DLL whose TLS callback or DllMain rejected process attach in
    // the most recent callEntryPoints() failure (empty when none failed).
    const std::string& failedModuleName() const { return failedModuleName_; }
    // Run DLL_PROCESS_DETACH in reverse initialization order for initialized DLLs.
    bool detachEntryPoints(rottr_cpu& cpu, const X64GuestMemory& memory);
    // Initializes a DLL loaded during guest execution. Static TLS must already
    // be available for modules with TLS; dynamic TLS allocation is not yet
    // supported.
    bool initializeModule(PeImage* image, rottr_cpu& cpu,
                          const X64GuestMemory& memory,
                          bool staticTlsReady);
    size_t moduleCount() const { return modules_.size(); }
    std::string describe() const;

    // Records the innermost module that failed to initialize so the caller can
    // name it in the boot report instead of reporting a generic failure.
    void noteFailedModule(const std::string& name) {
        if (failedModuleName_.empty()) failedModuleName_ = name;
    }

    // E3: true for optional-hardware DLLs (OpenVR, Tobii, ...). These are
    // loaded dynamically by the game; when they cannot load or their entry
    // point reports no hardware, the failure must propagate as the DLL's own
    // result and never abort the process.
    static bool isOptionalHardwareModule(const std::string& name);

private:
    struct Module {
        std::string name;
        std::unique_ptr<PeImage> image;
        int refs = 0;
        bool loading = false;
        bool failed = false;
        bool initializing = false;
        bool initialized = false;
        bool ownershipGateRejected = false;
        std::vector<std::string> dependencies;
    };

    std::string failedModuleName_;
    // Loader-list storage reserved by initializePebLoaderData(), so a module
    // loaded later can be published without moving the block.
    mutable uint64_t pebLoaderPeb_ = 0;
    mutable uint64_t pebLoaderStorage_ = 0;
    mutable size_t pebLoaderStorageSize_ = 0;

    static std::string normalize(const std::string& name);
    Module* findModuleEntry(const std::string& name);
    const Module* findModuleEntry(const std::string& name) const;
    bool resolveImportAtDepth(const PeImportRequest& request, uint64_t& address,
                              unsigned depth);
    bool resolveExport(PeImage* image, const std::string& name, uint16_t ordinal,
                       bool byOrdinal, uint64_t& address, int depth);

    rottr_guest_mem* memory_;
    FileOpener opener_;
    std::vector<Module> modules_;
};

}  // namespace rottr
