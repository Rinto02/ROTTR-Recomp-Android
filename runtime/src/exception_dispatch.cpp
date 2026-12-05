// C8: guest structured exception handling dispatcher.
#include "rottr/exception_dispatch.h"

#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/se_unwind.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace rottr {
namespace {

constexpr uint64_t kContinueExecution = 0xffffffffULL;  // EXCEPTION_CONTINUE_EXECUTION
constexpr uint64_t kContinueSearch = 0x0ULL;           // EXCEPTION_CONTINUE_SEARCH

// CONTEXT (x64) field offsets.
constexpr uint64_t kCtxContextFlags = 0x30;
constexpr uint64_t kCtxMxCsr = 0x34;
constexpr uint64_t kCtxEFlags = 0x44;
constexpr uint64_t kCtxRax = 0x78;
constexpr uint64_t kCtxRcx = 0x80;
constexpr uint64_t kCtxRdx = 0x88;
constexpr uint64_t kCtxRbx = 0x90;
constexpr uint64_t kCtxRsp = 0x98;
constexpr uint64_t kCtxRbp = 0xa0;
constexpr uint64_t kCtxRsi = 0xa8;
constexpr uint64_t kCtxRdi = 0xb0;
constexpr uint64_t kCtxR8 = 0xb8;
constexpr uint64_t kCtxR9 = 0xc0;
constexpr uint64_t kCtxR10 = 0xc8;
constexpr uint64_t kCtxR11 = 0xd0;
constexpr uint64_t kCtxR12 = 0xd8;
constexpr uint64_t kCtxR13 = 0xe0;
constexpr uint64_t kCtxR14 = 0xe8;
constexpr uint64_t kCtxR15 = 0xf0;
constexpr uint64_t kCtxRip = 0xf8;
constexpr uint64_t kCtxXmm0 = 0x100;
constexpr uint64_t kContextSize = 0x200;

// EXCEPTION_RECORD (x64) field offsets.
constexpr uint64_t kRecordCode = 0x00;
constexpr uint64_t kRecordFlags = 0x04;
constexpr uint64_t kRecordNested = 0x08;
constexpr uint64_t kRecordAddress = 0x10;
constexpr uint64_t kRecordNumberParameters = 0x18;
constexpr uint64_t kRecordInfo = 0x20;
constexpr uint64_t kRecordSize = 0x98;

bool guestRead(uint64_t address, void* dst, size_t size) {
    return rottr_guest_read(rottr_guest_default_mem(),
                            static_cast<uintptr_t>(address), dst, size) == 0;
}

bool guestWrite(uint64_t address, const void* src, size_t size) {
    return rottr_guest_write(rottr_guest_default_mem(),
                             static_cast<uintptr_t>(address), src, size) == 0;
}

// Exception records must not live in a guest callback's shadow space. A
// Windows x64 callee may freely use the 32-byte home area, which otherwise
// overlaps the EXCEPTION_POINTERS object when it is placed immediately below
// the raising function's RSP.
class GuestExceptionScratch {
public:
    GuestExceptionScratch() = default;
    ~GuestExceptionScratch() { release(); }

    GuestExceptionScratch(const GuestExceptionScratch&) = delete;
    GuestExceptionScratch& operator=(const GuestExceptionScratch&) = delete;

    bool allocate() {
        memory_ = rottr_guest_default_mem();
        if (memory_ == nullptr) return false;
        address_ = rottr_guest_reserve_region(
                memory_, nullptr, ROTTR_GUEST_PAGE_SIZE);
        if (address_ == nullptr) return false;
        if (rottr_guest_commit_pages(
                    memory_, reinterpret_cast<uintptr_t>(address_),
                    ROTTR_GUEST_PAGE_SIZE) != 0) {
            release();
            return false;
        }
        return true;
    }

    uint64_t address() const {
        return reinterpret_cast<uintptr_t>(address_);
    }

private:
    void release() {
        if (memory_ != nullptr && address_ != nullptr)
            rottr_guest_release_region(memory_, address_, 0);
        address_ = nullptr;
        memory_ = nullptr;
    }

    rottr_guest_mem* memory_ = nullptr;
    void* address_ = nullptr;
};

struct VectoredEntry {
    uint64_t guestAddress = 0;
    bool first = false;
};

std::mutex g_vectoredMutex;
std::map<uint64_t, VectoredEntry> g_vectored;
uint64_t g_nextVectoredHandle = 1;

std::atomic<uint64_t> g_unhandledFilter{0};

void storeContext(rottr_cpu& cpu, uint64_t address) {
    uint64_t v = 0;
    v = cpu.gpr[0];  guestWrite(address + kCtxRax, &v, 8);
    v = cpu.gpr[1];  guestWrite(address + kCtxRcx, &v, 8);
    v = cpu.gpr[2];  guestWrite(address + kCtxRdx, &v, 8);
    v = cpu.gpr[3];  guestWrite(address + kCtxRbx, &v, 8);
    v = cpu.gpr[4];  guestWrite(address + kCtxRsp, &v, 8);
    v = cpu.gpr[5];  guestWrite(address + kCtxRbp, &v, 8);
    v = cpu.gpr[6];  guestWrite(address + kCtxRsi, &v, 8);
    v = cpu.gpr[7];  guestWrite(address + kCtxRdi, &v, 8);
    v = cpu.gpr[8];  guestWrite(address + kCtxR8, &v, 8);
    v = cpu.gpr[9];  guestWrite(address + kCtxR9, &v, 8);
    v = cpu.gpr[10]; guestWrite(address + kCtxR10, &v, 8);
    v = cpu.gpr[11]; guestWrite(address + kCtxR11, &v, 8);
    v = cpu.gpr[12]; guestWrite(address + kCtxR12, &v, 8);
    v = cpu.gpr[13]; guestWrite(address + kCtxR13, &v, 8);
    v = cpu.gpr[14]; guestWrite(address + kCtxR14, &v, 8);
    v = cpu.gpr[15]; guestWrite(address + kCtxR15, &v, 8);
    v = cpu.rip;     guestWrite(address + kCtxRip, &v, 8);
    v = cpu.rflags;  guestWrite(address + kCtxEFlags, &v, 8);
    uint32_t mxcsr = cpu.mxcsr;
    guestWrite(address + kCtxMxCsr, &mxcsr, sizeof(mxcsr));
    uint32_t flags = 0x10000b;  // CONTEXT_DEBUG | CONTEXT_AMD64 | CONTROL|INTEGER|SEGMENTS
    guestWrite(address + kCtxContextFlags, &flags, sizeof(flags));
    for (int i = 0; i < 16; ++i)
        guestWrite(address + kCtxXmm0 + i * 16, cpu.xmm[i], 16);
}

bool loadContext(rottr_cpu& cpu, uint64_t address) {
    uint64_t v = 0;
    if (!guestRead(address + kCtxRax, &v, 8)) return false;
    cpu.gpr[0] = v;
    if (!guestRead(address + kCtxRcx, &v, 8)) return false;
    cpu.gpr[1] = v;
    if (!guestRead(address + kCtxRdx, &v, 8)) return false;
    cpu.gpr[2] = v;
    if (!guestRead(address + kCtxRbx, &v, 8)) return false;
    cpu.gpr[3] = v;
    if (!guestRead(address + kCtxRsp, &v, 8)) return false;
    cpu.gpr[4] = v;
    if (!guestRead(address + kCtxRbp, &v, 8)) return false;
    cpu.gpr[5] = v;
    if (!guestRead(address + kCtxRsi, &v, 8)) return false;
    cpu.gpr[6] = v;
    if (!guestRead(address + kCtxRdi, &v, 8)) return false;
    cpu.gpr[7] = v;
    if (!guestRead(address + kCtxR8, &v, 8)) return false;
    cpu.gpr[8] = v;
    if (!guestRead(address + kCtxR9, &v, 8)) return false;
    cpu.gpr[9] = v;
    if (!guestRead(address + kCtxR10, &v, 8)) return false;
    cpu.gpr[10] = v;
    if (!guestRead(address + kCtxR11, &v, 8)) return false;
    cpu.gpr[11] = v;
    if (!guestRead(address + kCtxR12, &v, 8)) return false;
    cpu.gpr[12] = v;
    if (!guestRead(address + kCtxR13, &v, 8)) return false;
    cpu.gpr[13] = v;
    if (!guestRead(address + kCtxR14, &v, 8)) return false;
    cpu.gpr[14] = v;
    if (!guestRead(address + kCtxR15, &v, 8)) return false;
    cpu.gpr[15] = v;
    if (!guestRead(address + kCtxRip, &v, 8)) return false;
    cpu.rip = v;
    if (!guestRead(address + kCtxEFlags, &v, 8)) return false;
    cpu.rflags = v;
    uint32_t mxcsr = 0;
    if (!guestRead(address + kCtxMxCsr, &mxcsr, sizeof(mxcsr))) return false;
    cpu.mxcsr = mxcsr;
    for (int i = 0; i < 16; ++i)
        if (!guestRead(address + kCtxXmm0 + i * 16, cpu.xmm[i], 16)) return false;
    return true;
}

// Runs a guest handler with a single EXCEPTION_POINTERS argument. Returns the
// handler's disposition, or kContinueSearch when the call faults.
uint64_t callHandler(uint64_t guestAddress, rottr_cpu& cpu,
                     const X64GuestMemory& memory, uint64_t pointersAddress) {
    uint64_t result = kContinueSearch;
    if (guestAddress == 0) return kContinueSearch;
    if (!callGuestProc(registerGuestCallback(guestAddress), cpu, memory,
                       pointersAddress, 0, 0, 0, result))
        return kContinueSearch;
    return result;
}

// Walks guest frames with the .pdata unwind tables and runs the language
// handler's scope table, the way RtlDispatchException does. MSVC compiles
// __try/__except to a __C_specific_handler scope record whose handler address
// is EXCEPTION_EXECUTE_HANDLER (1); the record's jump target is the __except
// body. Without this walk RaiseException(0x406D1388), the SetThreadName
// idiom, was treated as unhandled and terminated the boot.
bool dispatchGuestFrames(rottr_cpu& cpu, const X64GuestMemory& memory,
                         uint64_t pointersAddress, uint64_t frameRsp) {
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) return false;

    rottr_cpu frame = cpu;
    frame.gpr[4] = frameRsp;
    for (int depth = 0; depth < 64; ++depth) {
        const uint64_t controlPc = frame.rip;
        PeImage* image = nullptr;
        for (PeImage* candidate : registry->initializationOrder()) {
            if (candidate == nullptr || !candidate->loaded()) continue;
            if (controlPc >= candidate->base() &&
                controlPc < candidate->base() + candidate->imageSize()) {
                image = candidate;
                break;
            }
        }
        if (image == nullptr) return false;
        PeUnwindTable* table = image->unwindTable();
        if (table == nullptr) return false;
        SeRuntimeFunction function;
        if (!table->lookup(controlPc, function)) return false;
        SeUnwindInfo info;
        if (!table->decode(function, info)) return false;

        if (info.hasExceptionHandler && info.exceptionHandlerRva != 0) {
            std::vector<SeScopeRecord> records;
            const uint64_t pc = controlPc > image->base() ? controlPc - 1
                                                          : controlPc;
            // Handler data for C++ EH is a FuncInfo structure whose first dword
            // is the 0x19930520 magic, not a scope table.
            uint32_t handlerDataMagic = 0;
            const bool isScopeData =
                    info.handlerDataRva != 0 &&
                    guestRead(image->base() + info.handlerDataRva,
                              &handlerDataMagic, sizeof(handlerDataMagic)) &&
                    handlerDataMagic != 0x19930520U;
            if (isScopeData && table->scopeTable(info, records)) {
                for (const SeScopeRecord& record : records) {
                    if (pc < image->base() + record.beginAddress ||
                        pc >= image->base() + record.endAddress)
                        continue;
                    const uint64_t handler = record.handlerAddress;
                    bool execute = false;
                    if (handler == 1) {  // EXCEPTION_EXECUTE_HANDLER
                        execute = true;
                    } else if (handler != 0) {
                        // A filter function: (ExceptionPointers, EstablisherFrame).
                        rottr_cpu saved = frame;
                        uint64_t disposition = 0;
                        const bool ok = callGuestProc(
                                registerGuestCallback(image->base() + handler),
                                frame, memory, pointersAddress, frame.gpr[4],
                                0, 0, disposition);
                        if (ok) {
                            frame = saved;
                            if (disposition == kContinueExecution) {
                                cpu = saved;
                                return true;
                            }
                            execute = disposition == 1;
                        } else {
                            frame = saved;
                        }
                    }
                    if (execute) {
                        frame.rip = image->base() + record.jumpTarget;
                        cpu = frame;
                        return true;
                    }
                }
            }
        }

        SeContext se;
        se.rip = frame.rip;
        se.rsp = frame.gpr[4];
        for (int i = 0; i < 16; ++i) se.gpr[i] = frame.gpr[i];
        SeStackReader reader = [](uint64_t address, void* dst, size_t size) {
            return guestRead(address, dst, size);
        };
        if (!table->virtualUnwind(function, info, se, reader)) return false;
        frame.rip = se.rip;
        frame.gpr[4] = se.rsp;
        for (int i = 0; i < 16; ++i) frame.gpr[i] = se.gpr[i];
    }
    return false;
}

}  // namespace

uint64_t addVectoredExceptionHandler(uint64_t first, uint64_t guestAddress) {
    if (guestAddress == 0) return 0;
    std::lock_guard<std::mutex> lock(g_vectoredMutex);
    const uint64_t handle = g_nextVectoredHandle++;
    VectoredEntry entry;
    entry.guestAddress = guestAddress;
    entry.first = first != 0;
    g_vectored.emplace(handle, entry);
    return handle;
}

uint64_t removeVectoredExceptionHandler(uint64_t handle) {
    std::lock_guard<std::mutex> lock(g_vectoredMutex);
    return g_vectored.erase(handle) != 0 ? 1 : 0;
}

void setUnhandledExceptionFilter(uint64_t guestAddress) {
    g_unhandledFilter.store(guestAddress, std::memory_order_release);
}

uint64_t getUnhandledExceptionFilter() {
    return g_unhandledFilter.load(std::memory_order_acquire);
}

bool captureGuestContext(rottr_cpu& cpu, const X64GuestMemory& memory,
                         uint64_t contextAddress) {
    (void)memory;
    if (contextAddress == 0) return false;
    storeContext(cpu, contextAddress);
    return true;
}

bool continueGuestExecution(rottr_cpu& cpu, const X64GuestMemory& memory,
                            uint64_t contextAddress) {
    (void)memory;
    if (contextAddress == 0) return false;
    return loadContext(cpu, contextAddress);
}

void raiseFailFast(rottr_cpu& cpu, uint64_t code) {
    (void)cpu;
    setExitCode(static_cast<uint32_t>(code));
    requestX64ExecutionStop();
}

bool raiseGuestException(rottr_cpu& cpu, const X64GuestMemory& memory,
                         uint64_t code, uint64_t flags,
                         uint64_t exceptionAddress, uint64_t info0,
                         uint64_t info1, uint32_t parameterCount,
                         bool fromHostCall) {
    const uint64_t rsp = cpu.gpr[4];
    // A host import is entered with the guest return address pushed by CALL.
    // The guest CPU still reports the CALL itself, but the exception context
    // (and EXCEPTION_CONTINUE_EXECUTION resume point) is that return address.
    if (fromHostCall) {
        uint64_t returnAddress = 0;
        if (guestRead(rsp, &returnAddress, sizeof(returnAddress)) &&
            returnAddress != 0) {
            cpu.rip = returnAddress;
            exceptionAddress = returnAddress;
        }
    }
    GuestExceptionScratch scratch;
    if (!scratch.allocate()) {
        setExitCode(static_cast<uint32_t>(code));
        requestX64ExecutionStop();
        return false;
    }
    const uint64_t recordAddress = scratch.address();
    const uint64_t contextAddress = recordAddress + kRecordSize;
    const uint64_t pointersAddress = contextAddress + kContextSize;

    uint32_t code32 = static_cast<uint32_t>(code);
    uint32_t flags32 = static_cast<uint32_t>(flags);
    uint64_t nested = 0;
    uint32_t numberParameters = parameterCount > 15U ? 15U : parameterCount;
    uint32_t unusedAlignment = 0;
    guestWrite(recordAddress + kRecordCode, &code32, sizeof(code32));
    guestWrite(recordAddress + kRecordFlags, &flags32, sizeof(flags32));
    guestWrite(recordAddress + kRecordNested, &nested, sizeof(nested));
    guestWrite(recordAddress + kRecordAddress, &exceptionAddress, 8);
    guestWrite(recordAddress + kRecordNumberParameters, &numberParameters,
               sizeof(numberParameters));
    guestWrite(recordAddress + 0x1c, &unusedAlignment, sizeof(unusedAlignment));
    guestWrite(recordAddress + kRecordInfo, &info0, 8);
    guestWrite(recordAddress + kRecordInfo + 8, &info1, 8);

    storeContext(cpu, contextAddress);
    uint64_t recordPtr = recordAddress;
    uint64_t contextPtr = contextAddress;
    guestWrite(pointersAddress, &recordPtr, 8);
    guestWrite(pointersAddress + 8, &contextPtr, 8);

    // Keep callback execution on the guest's real stack. The exception record,
    // CONTEXT, and EXCEPTION_POINTERS live in a separate committed guest page,
    // so callback home-space stores cannot overwrite them.
    // A host import was entered through a guest CALL whose return address is
    // at [rsp], so its frame base is rsp+8.
    const uint64_t frameRsp = rsp + (fromHostCall ? 8 : 0);

    std::vector<VectoredEntry> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_vectoredMutex);
        snapshot.reserve(g_vectored.size());
        for (const auto& kv : g_vectored) snapshot.push_back(kv.second);
    }
    for (int pass = 0; pass < 2; ++pass) {
        const bool wantFirst = pass == 0;
        for (const VectoredEntry& entry : snapshot) {
            if (entry.first != wantFirst) continue;
            if (callHandler(entry.guestAddress, cpu, memory, pointersAddress) ==
                kContinueExecution) {
                loadContext(cpu, contextAddress);
                // The CONTEXT keeps the host-call return slot on RSP; the
                // caller expects the frame base when the raise resumes.
                if (fromHostCall) cpu.gpr[4] += 8;
                return true;
            }
        }
    }

    // Frame-based SEH: .pdata + __C_specific_handler scope tables.
    if (dispatchGuestFrames(cpu, memory, pointersAddress, frameRsp))
        return true;

    const uint64_t filter = getUnhandledExceptionFilter();
    if (filter != 0 &&
        callHandler(filter, cpu, memory, pointersAddress) ==
                kContinueExecution) {
        loadContext(cpu, contextAddress);
        if (fromHostCall) cpu.gpr[4] += 8;
        return true;
    }

    // Unhandled: terminate with the exception code.
    setExitCode(static_cast<uint32_t>(code));
    requestX64ExecutionStop();
    return false;
}

uint64_t rtlLookupFunctionEntry(rottr_cpu& cpu, const X64GuestMemory& memory,
                                uint64_t controlPc, uint64_t imageBasePtr) {
    (void)memory;
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr) return 0;
    for (PeImage* image : registry->initializationOrder()) {
        if (image == nullptr || !image->loaded()) continue;
        if (controlPc < image->base() ||
            controlPc >= image->base() + image->imageSize())
            continue;
        PeUnwindTable* table = image->unwindTable();
        if (table == nullptr) return 0;
        SeRuntimeFunction function;
        if (!table->lookup(controlPc, function)) return 0;
        if (imageBasePtr != 0) {
            const uint64_t base = image->base();
            guestWrite(imageBasePtr, &base, sizeof(base));
        }
        const uint64_t out = (cpu.gpr[4] - 0x18) & ~0xfULL;
        const uint32_t begin = function.beginRva;
        const uint32_t end = function.endRva;
        const uint32_t unwind = function.unwindInfoRva;
        guestWrite(out, &begin, sizeof(begin));
        guestWrite(out + 4, &end, sizeof(end));
        guestWrite(out + 8, &unwind, sizeof(unwind));
        return out;
    }
    return 0;
}

uint64_t rtlVirtualUnwind(rottr_cpu& cpu, const X64GuestMemory& memory,
                          uint64_t imageBase, uint64_t controlPc,
                          uint64_t contextRecord) {
    (void)cpu;
    (void)memory;
    (void)imageBase;
    PeModuleRegistry* registry = activeGuestModuleRegistry();
    if (registry == nullptr || contextRecord == 0) return 0;
    for (PeImage* image : registry->initializationOrder()) {
        if (image == nullptr || !image->loaded()) continue;
        if (controlPc < image->base() ||
            controlPc >= image->base() + image->imageSize())
            continue;
        PeUnwindTable* table = image->unwindTable();
        if (table == nullptr) return 0;
        SeRuntimeFunction function;
        if (!table->lookup(controlPc, function)) return 0;
        SeUnwindInfo info;
        if (!table->decode(function, info)) return 0;
        rottr_cpu context{};
        if (!loadContext(context, contextRecord)) return 0;
        SeContext se;
        se.rip = context.rip;
        se.rsp = context.gpr[4];
        for (int i = 0; i < 16; ++i) se.gpr[i] = context.gpr[i];
        SeStackReader reader = [](uint64_t address, void* dst, size_t size) {
            return guestRead(address, dst, size);
        };
        if (!table->virtualUnwind(function, info, se, reader)) return 0;
        context.rip = se.rip;
        context.gpr[4] = se.rsp;
        for (int i = 0; i < 16; ++i) context.gpr[i] = se.gpr[i];
        storeContext(context, contextRecord);
        if (info.hasExceptionHandler && info.exceptionHandlerRva != 0)
            return image->base() + info.exceptionHandlerRva;
        return 0;
    }
    return 0;
}

uint64_t rtlUnwindEx(rottr_cpu& cpu, const X64GuestMemory& memory,
                     uint64_t targetFrame, uint64_t targetIp,
                     uint64_t exceptionRecord, uint64_t contextRecord) {
    (void)targetIp;
    if (contextRecord == 0) return 0;
    for (int frame = 0; frame < 64; ++frame) {
        if (!loadContext(cpu, contextRecord)) return 0;
        const uint64_t rip = cpu.rip;
        PeModuleRegistry* registry = activeGuestModuleRegistry();
        if (registry == nullptr) break;
        bool unwound = false;
        for (PeImage* image : registry->initializationOrder()) {
            if (image == nullptr || !image->loaded()) continue;
            if (rip < image->base() ||
                rip >= image->base() + image->imageSize())
                continue;
            PeUnwindTable* table = image->unwindTable();
            if (table != nullptr) {
                SeRuntimeFunction function;
                if (table->lookup(rip, function)) {
                    SeUnwindInfo info;
                    if (table->decode(function, info) && info.hasExceptionHandler &&
                        info.exceptionHandlerRva != 0) {
                        const uint64_t handler =
                                image->base() + info.exceptionHandlerRva;
                        uint64_t result = 0;
                        callGuestProc(registerGuestCallback(handler), cpu, memory,
                                      exceptionRecord, contextRecord, 0, 0,
                                      result);
                        if (!loadContext(cpu, contextRecord)) return 0;
                    }
                }
            }
            const uint64_t before = cpu.gpr[4];
            rtlVirtualUnwind(cpu, memory, image->base(), rip, contextRecord);
            if (!loadContext(cpu, contextRecord)) return 0;
            if (cpu.gpr[4] == before && cpu.rip == rip) break;
            if (targetFrame != 0 && cpu.gpr[4] == targetFrame) return 1;
            if (cpu.rip == 0) return 1;
            unwound = true;
            break;
        }
        if (!unwound) break;
    }
    return 1;
}

}  // namespace rottr