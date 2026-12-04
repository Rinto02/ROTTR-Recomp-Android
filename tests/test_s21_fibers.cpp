// S21: fibers switch for real, and the topology/description calls answer with
// real data. The fiber round trip is proven by a guest thread that converts
// itself to a fiber, switches to a second fiber, and is switched back into: the
// counter reaches 2 (one increment per side) through two different guest stacks.
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include <unistd.h>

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

uint64_t allocPage(uint64_t size, uint64_t protection) {
    return reinterpret_cast<uint64_t>(rottr_VirtualAlloc(
            nullptr, size, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE, protection));
}

template <typename T>
T readAt(uint64_t address) {
    T value{};
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return value;
}

template <typename T>
void writeAt(uint64_t address, T value) {
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(T));
}

// Minimal x86-64 emitter: enough to express the guest routines without
// hand-written byte soup that hides a bug in the test itself.
struct Asm {
    std::vector<uint8_t> code;

    void bytes(std::initializer_list<uint8_t> values) {
        code.insert(code.end(), values);
    }
    void imm64(uint64_t value) {
        uint8_t raw[8];
        std::memcpy(raw, &value, sizeof(value));
        code.insert(code.end(), raw, raw + 8);
    }
    void imm32(uint32_t value) {
        uint8_t raw[4];
        std::memcpy(raw, &value, sizeof(value));
        code.insert(code.end(), raw, raw + 4);
    }
    void movRax(uint64_t value) { bytes({0x48, 0xb8}); imm64(value); }
    void movRcx(uint64_t value) { bytes({0x48, 0xb9}); imm64(value); }
    void movRdx(uint64_t value) { bytes({0x48, 0xba}); imm64(value); }
    void movR8(uint64_t value) { bytes({0x49, 0xb8}); imm64(value); }
    void xorEcx() { bytes({0x31, 0xc9}); }
    void xorEdx() { bytes({0x31, 0xd2}); }
    void callRax() { bytes({0xff, 0xd0}); }
    void subRsp(uint8_t amount) { bytes({0x48, 0x83, 0xec, amount}); }
    void addRsp(uint8_t amount) { bytes({0x48, 0x83, 0xc4, amount}); }
    void movMoffsRax(uint64_t address) { bytes({0x48, 0xa3}); imm64(address); }
    void movRaxMoffs(uint64_t address) { bytes({0x48, 0xa1}); imm64(address); }
    void movRcxPtrRcx() { bytes({0x48, 0x8b, 0x09}); }
    void incEax() { bytes({0xff, 0xc0}); }
    void ret() { bytes({0xc3}); }
    void hlt() { bytes({0xf4}); }
};

// Data slots shared by both guest routines.
constexpr uint64_t kCounter = 0x000;
constexpr uint64_t kDone = 0x008;
constexpr uint64_t kThreadFiber = 0x010;
constexpr uint64_t kFiberHandle = 0x018;
constexpr uint64_t kOutDescription = 0x020;
constexpr uint64_t kSetDescriptionResult = 0x030;
constexpr uint64_t kGetDescriptionResult = 0x038;
constexpr uint64_t kLogicalInfoQuery = 0x040;
constexpr uint64_t kLogicalInfoFill = 0x048;
constexpr uint64_t kProcessorNumber = 0x050;
constexpr uint64_t kNumaResult = 0x058;
constexpr uint64_t kNumaNode = 0x060;
constexpr uint64_t kReturnLength = 0x070;
constexpr uint64_t kLogicalBuffer = 0x200;
constexpr uint64_t kDescriptionText = 0x800;

}  // namespace

extern "C" {
namespace rottr {
uint64_t host_CreateThread(uint64_t sa, uint64_t stackSize, uint64_t start,
                           uint64_t param, uint64_t flags, uint64_t, uint64_t,
                           uint64_t);
uint64_t host_WaitForSingleObject(uint64_t handle, uint64_t timeout, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t);
uint64_t host_GetExitCodeThread(uint64_t handle, uint64_t exitCodePtr, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_CreateFiberEx(uint64_t commit, uint64_t reserve, uint64_t flags,
                            uint64_t start, uint64_t param, uint64_t, uint64_t,
                            uint64_t);
uint64_t host_ConvertThreadToFiber(uint64_t param, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t);
uint64_t host_ConvertFiberToThread(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_IsThreadAFiber(uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_DeleteFiber(uint64_t fiber, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_SwitchToFiber(uint64_t fiber, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t);
}  // namespace rottr
}

int main() {
    const uint64_t code =
            allocPage(0x1000, ROTTR_PAGE_EXECUTE_READWRITE);
    const uint64_t data = allocPage(0x2000, ROTTR_PAGE_READWRITE);
    if (!expect(code != 0 && data != 0, "guest pages must allocate"))
        return 1;
    const uint64_t mainRoutine = code;
    const uint64_t fiberRoutine = code + 0x100;
    const uint64_t queryRoutine = code + 0x200;

    rottr::ensureHostModulesRegistered();
    const uint64_t convertThreadToFiber = rottr::resolveHostExport(
            "kernel32.dll", "ConvertThreadToFiberEx", 0, false);
    const uint64_t switchToFiber =
            rottr::resolveHostExport("kernel32.dll", "SwitchToFiber", 0, false);
    const uint64_t convertFiberToThread = rottr::resolveHostExport(
            "kernel32.dll", "ConvertFiberToThread", 0, false);
    const uint64_t setThreadDescription = rottr::resolveHostExport(
            "kernel32.dll", "SetThreadDescription", 0, false);
    const uint64_t getThreadDescription = rottr::resolveHostExport(
            "kernel32.dll", "GetThreadDescription", 0, false);
    const uint64_t logicalInfo = rottr::resolveHostExport(
            "kernel32.dll", "GetLogicalProcessorInformationEx", 0, false);
    const uint64_t processorNumber = rottr::resolveHostExport(
            "kernel32.dll", "GetCurrentProcessorNumber", 0, false);
    const uint64_t numaHighest = rottr::resolveHostExport(
            "kernel32.dll", "GetNumaHighestNodeNumber", 0, false);
    if (!expect(convertThreadToFiber != 0 && convertFiberToThread != 0 &&
                        switchToFiber != 0 &&
                        setThreadDescription != 0 &&
                        getThreadDescription != 0 && logicalInfo != 0 &&
                        processorNumber != 0 && numaHighest != 0,
                "S21 exports must resolve from kernel32.dll"))
        return 1;

    const uint64_t convertedThreadFiber = rottr::host_ConvertThreadToFiber(
            0x1234, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(convertedThreadFiber != 0 &&
                        rottr::host_IsThreadAFiber(0, 0, 0, 0, 0, 0, 0, 0) == 1,
                "ConvertThreadToFiber must mark the test thread as a fiber") ||
        !expect(rottr::host_ConvertFiberToThread(
                        0, 0, 0, 0, 0, 0, 0, 0) == 1 &&
                        rottr::host_IsThreadAFiber(
                                0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "ConvertFiberToThread must restore ordinary thread state") ||
        !expect(rottr::host_ConvertFiberToThread(
                        0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                        rottr::host_GetLastError(
                                0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "ConvertFiberToThread must reject a non-fiber thread"))
        return 1;

    // ---- fiber round trip ----
    // The second fiber increments a guest counter and switches back; the thread
    // fiber resumes after its own SwitchToFiber call and increments again.
    Asm fiber;
    fiber.movRaxMoffs(data + kCounter);
    fiber.incEax();
    fiber.movMoffsRax(data + kCounter);
    fiber.movRcx(data + kThreadFiber);
    fiber.movRcxPtrRcx();
    fiber.subRsp(0x28);
    fiber.movRax(switchToFiber);
    fiber.callRax();
    fiber.addRsp(0x28);
    fiber.hlt();
    std::memcpy(reinterpret_cast<void*>(fiberRoutine), fiber.code.data(),
                fiber.code.size());

    Asm mainCode;
    mainCode.movRax(convertThreadToFiber);
    mainCode.xorEcx();
    mainCode.callRax();
    mainCode.movMoffsRax(data + kThreadFiber);
    mainCode.movRcx(data + kFiberHandle);
    mainCode.movRcxPtrRcx();
    mainCode.movRax(switchToFiber);
    mainCode.callRax();
    mainCode.movRax(7);
    mainCode.movMoffsRax(data + 0x18 + 0x100);  // resume marker
    mainCode.movRaxMoffs(data + kCounter);
    mainCode.incEax();
    mainCode.movMoffsRax(data + kCounter);
    mainCode.movRax(1);
    mainCode.movMoffsRax(data + kDone);
    mainCode.ret();
    std::memcpy(reinterpret_cast<void*>(mainRoutine), mainCode.code.data(),
                mainCode.code.size());

    const uint64_t fiberHandle = rottr::host_CreateFiberEx(
            0, 0x10000, 0, fiberRoutine, 0, 0, 0, 0);
    if (!expect(fiberHandle != 0, "CreateFiberEx must create a fiber"))
        return 1;
    writeAt<uint64_t>(data + kFiberHandle, fiberHandle);

    const uint64_t fiberThread =
            rottr::host_CreateThread(0, 0, mainRoutine, 0, 0, 0, 0, 0);
    if (!expect(fiberThread != 0 && fiberThread != static_cast<uint64_t>(-1),
                "CreateThread must start the fiber test thread"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(fiberThread, 5000, 0, 0, 0, 0,
                                                0, 0) == 0,
                "the fiber test thread must finish"))
        return 1;
    const uint32_t counter = readAt<uint32_t>(data + kCounter);
    const uint32_t done = readAt<uint32_t>(data + kDone);
    if (!expect(counter == 2 && done == 1,
                "both stacks must run after the fiber switches")) {
        std::fprintf(stderr, "  counter=%u done=%u\n",
                     static_cast<unsigned>(counter), static_cast<unsigned>(done));
        return 1;
    }
    rottr::host_CloseHandle(fiberThread, 0, 0, 0, 0, 0, 0, 0);
    rottr::host_DeleteFiber(fiberHandle, 0, 0, 0, 0, 0, 0, 0);

    // Switching without a fiber on this thread must fail with a parameter error
    // instead of silently doing nothing.
    if (!expect(rottr::host_SwitchToFiber(fiberHandle, 0, 0, 0, 0, 0, 0, 0) ==
                        0 &&
                        rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0) == 87,
                "SwitchToFiber must reject a non-fiber thread"))
        return 1;

    // ---- thread description and topology, driven from guest code ----
    const char16_t name[] = u"Worker";
    std::memcpy(reinterpret_cast<void*>(data + kDescriptionText), name,
                sizeof(name));

    Asm query;
    // SetThreadDescription(GetCurrentThread(), L"Worker")
    query.movRcx(static_cast<uint64_t>(-2));
    query.movRdx(data + kDescriptionText);
    query.movRax(setThreadDescription);
    query.callRax();
    query.movMoffsRax(data + kSetDescriptionResult);
    // GetThreadDescription(GetCurrentThread(), &out)
    query.movRcx(static_cast<uint64_t>(-2));
    query.movRdx(data + kOutDescription);
    query.movRax(getThreadDescription);
    query.callRax();
    query.movMoffsRax(data + kGetDescriptionResult);
    // GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len)
    query.xorEcx();
    query.xorEdx();
    query.movR8(data + kReturnLength);
    query.movRax(logicalInfo);
    query.callRax();
    query.movMoffsRax(data + kLogicalInfoQuery);
    // ... again with the buffer size it asked for.
    query.xorEcx();
    query.movRdx(data + kLogicalBuffer);
    query.movR8(data + kReturnLength);
    query.movRax(logicalInfo);
    query.callRax();
    query.movMoffsRax(data + kLogicalInfoFill);
    // GetCurrentProcessorNumber()
    query.movRax(processorNumber);
    query.callRax();
    query.movMoffsRax(data + kProcessorNumber);
    // GetNumaHighestNodeNumber(&node)
    query.movRcx(data + kNumaNode);
    query.movRax(numaHighest);
    query.callRax();
    query.movMoffsRax(data + kNumaResult);
    query.ret();
    std::memcpy(reinterpret_cast<void*>(queryRoutine), query.code.data(),
                query.code.size());

    const uint64_t queryThread =
            rottr::host_CreateThread(0, 0, queryRoutine, 0, 0, 0, 0, 0);
    if (!expect(queryThread != 0 && queryThread != static_cast<uint64_t>(-1),
                "CreateThread must start the query thread"))
        return 1;
    if (!expect(rottr::host_WaitForSingleObject(queryThread, 5000, 0, 0, 0, 0,
                                                0, 0) == 0,
                "the query thread must finish"))
        return 1;

    const uint64_t setResult = readAt<uint64_t>(data + kSetDescriptionResult);
    const uint64_t getResult = readAt<uint64_t>(data + kGetDescriptionResult);
    const uint64_t descriptionPtr = readAt<uint64_t>(data + kOutDescription);
    if (!expect(setResult == 0 && getResult == 0,
                "SetThreadDescription/GetThreadDescription must return S_OK"))
        return 1;
    if (!expect(descriptionPtr != 0,
                "GetThreadDescription must hand back a guest string"))
        return 1;
    const auto* wide = reinterpret_cast<const char16_t*>(descriptionPtr);
    std::u16string returned(wide);
    if (!expect(returned == u"Worker",
                "GetThreadDescription must return the stored description")) {
        std::fprintf(stderr, "  description length=%zu\n", returned.size());
        return 1;
    }

    const uint64_t queryResult = readAt<uint64_t>(data + kLogicalInfoQuery);
    const uint64_t fillResult = readAt<uint64_t>(data + kLogicalInfoFill);
    const uint32_t requiredLength = readAt<uint32_t>(data + kReturnLength);
    if (!expect(queryResult == 0 && fillResult == 1,
                "GetLogicalProcessorInformationEx must size, then fill"))
        return 1;
    // Each relation entry is 48 bytes for one processor.
    if (!expect(requiredLength >= 48 && requiredLength % 48 == 0,
                "the size query must report whole processor entries")) {
        std::fprintf(stderr, "  required=%u\n",
                     static_cast<unsigned>(requiredLength));
        return 1;
    }
    uint32_t entryCount = 0;
    for (uint32_t offset = 0; offset + 8 <= requiredLength;) {
        const uint32_t relationship =
                readAt<uint32_t>(data + kLogicalBuffer + offset);
        const uint32_t size =
                readAt<uint32_t>(data + kLogicalBuffer + offset + 4);
        if (!expect(relationship == 0 && size == 48,
                    "filled entries must describe processor cores"))
            return 1;
        ++entryCount;
        offset += size;
    }
    if (!expect(entryCount >= 1, "at least one processor core is reported"))
        return 1;

    const uint64_t processor = readAt<uint64_t>(data + kProcessorNumber);
    const long online = sysconf(_SC_NPROCESSORS_ONLN);
    if (!expect(processor < static_cast<uint64_t>(online > 0 ? online : 1),
                "GetCurrentProcessorNumber must name an online processor"))
        return 1;
    if (!expect(readAt<uint64_t>(data + kNumaResult) == 1 &&
                        readAt<uint32_t>(data + kNumaNode) == 0,
                "a phone is one NUMA node"))
        return 1;

    rottr::host_CloseHandle(queryThread, 0, 0, 0, 0, 0, 0, 0);
    std::puts("OK");
    return 0;
}
