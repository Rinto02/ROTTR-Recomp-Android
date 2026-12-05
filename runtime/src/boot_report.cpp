#include "rottr/boot_report.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_exec.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <ucontext.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace rottr {
namespace {

constexpr int kCrashSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT};
constexpr size_t kCrashSignalCount =
        sizeof(kCrashSignals) / sizeof(kCrashSignals[0]);
constexpr size_t kMaxCrashModules = 64;
constexpr size_t kCrashModuleNameSize = 96;

struct CrashModule {
    uint64_t base = 0;
    uint64_t size = 0;
    char name[kCrashModuleNameSize]{};
};

volatile sig_atomic_t gReportFd = -1;
volatile sig_atomic_t gActionsFd = -1;
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "signal report instruction counter must be lock-free");
static_assert(std::atomic<bool>::is_always_lock_free,
              "signal report Vulkan state must be lock-free");
std::atomic<uint64_t> gActiveInstructionCount{0};
std::atomic<bool> gVulkanInitialized{false};
std::atomic<uint64_t> gPresentedFrames{0};
std::mutex gUnimplementedMutex;
std::set<std::string> gUnimplementedSet;
std::vector<std::string> gUnimplementedCalled;

// S33: DXVK probe state survives finish(); the old raw log lines were written
// into the report file and then truncated away (or corrupted a crash report).
constexpr size_t kProbeLogLimit = 64;
std::mutex gProbeLogMutex;
std::vector<std::string> gProbeLog;
DxvkLibraryProbe gDxvkProbe;
bool gDxvkProbeRecorded = false;
bool gDxvkDeviceAttempted = false;
bool gDxvkDeviceSucceeded = false;
uint32_t gDxvkDeviceHr = 0;

const rottr_cpu* gActiveCpu = nullptr;
const uint8_t* gActiveGuestMemory = nullptr;
uint64_t gActiveMemoryBase = 0;
size_t gActiveMemorySize = 0;
CrashModule gCrashModules[kMaxCrashModules]{};
volatile sig_atomic_t gCrashModuleCount = 0;
alignas(16) char gAlternateSignalStack[64U * 1024U]{};

bool writeAll(int fd, const char* data, size_t size) {
    size_t written = 0;
    while (written < size) {
        const ssize_t count = write(fd, data + written, size - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        written += static_cast<size_t>(count);
    }
    return true;
}

bool writeAll(int fd, const std::string& value) {
    return writeAll(fd, value.data(), value.size());
}

std::string jsonString(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size() + 2);
    escaped.push_back('"');
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\b': escaped += "\\b"; break;
            case '\f': escaped += "\\f"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default:
                if (ch < 0x20U) {
                    char buffer[7];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    escaped += buffer;
                } else {
                    escaped.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    escaped.push_back('"');
    return escaped;
}

std::string hexValue(uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << std::setw(16) << std::setfill('0') << value;
    return stream.str();
}

std::string cpuRegistersJson(const rottr_cpu& cpu) {
    static constexpr const char* names[16] = {
        "RAX", "RCX", "RDX", "RBX", "RSP", "RBP", "RSI", "RDI",
        "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15",
    };
    std::ostringstream stream;
    stream << '{';
    for (size_t i = 0; i < 16; ++i) {
        if (i != 0) stream << ',';
        stream << jsonString(names[i]) << ':' << jsonString(hexValue(cpu.gpr[i]));
    }
    stream << ",\"RIP\":" << jsonString(hexValue(cpu.rip))
           << ",\"RFLAGS\":" << jsonString(hexValue(cpu.rflags))
           << ",\"FS_BASE\":" << jsonString(hexValue(cpu.fsBase))
           << ",\"GS_BASE\":" << jsonString(hexValue(cpu.gsBase));
    for (size_t i = 0; i < 16; ++i) {
        std::ostringstream value;
        value << std::hex << std::setfill('0');
        for (uint8_t byte : cpu.xmm[i])
            value << std::setw(2) << static_cast<unsigned>(byte);
        stream << ",\"XMM" << i << "\":" << jsonString(value.str());
    }
    stream << '}';
    return stream.str();
}

std::string dxvkProbeJson() {
    std::lock_guard<std::mutex> lock(gProbeLogMutex);
    std::ostringstream stream;
    stream << "{\"library_probe_recorded\": "
           << (gDxvkProbeRecorded ? "true" : "false")
           << ", \"built_in\": " << (gDxvkProbe.builtIn ? "true" : "false")
           << ", \"d3d11_loaded\": "
           << (gDxvkProbe.d3d11Loaded ? "true" : "false")
           << ", \"d3d11_path\": " << jsonString(gDxvkProbe.d3d11Path)
           << ", \"d3d11_error\": " << jsonString(gDxvkProbe.d3d11Error)
           << ", \"d3d11_entry_resolved\": "
           << (gDxvkProbe.d3d11EntryResolved ? "true" : "false")
           << ", \"dxgi_loaded\": "
           << (gDxvkProbe.dxgiLoaded ? "true" : "false")
           << ", \"dxgi_path\": " << jsonString(gDxvkProbe.dxgiPath)
           << ", \"dxgi_error\": " << jsonString(gDxvkProbe.dxgiError)
           << ", \"dxgi_entry_resolved\": "
           << (gDxvkProbe.dxgiEntryResolved ? "true" : "false")
           << ", \"detail\": " << jsonString(gDxvkProbe.detail)
           << ", \"device_creation_attempted\": "
           << (gDxvkDeviceAttempted ? "true" : "false")
           << ", \"device_creation_succeeded\": "
           << (gDxvkDeviceSucceeded ? "true" : "false")
           << ", \"device_creation_hr\": " << jsonString(hexValue(gDxvkDeviceHr))
           << '}';
    return stream.str();
}

std::string probeLogJson() {
    std::lock_guard<std::mutex> lock(gProbeLogMutex);
    std::ostringstream stream;
    stream << '[';
    for (size_t i = 0; i < gProbeLog.size(); ++i) {
        if (i != 0) stream << ',';
        stream << jsonString(gProbeLog[i]);
    }
    stream << ']';
    return stream.str();
}

std::string serializeReport(const BootReportData& report,
                            const std::vector<ApiCallRecord>& apiCalls,
                            const std::vector<ApiImportCount>& topImports,
                            uint64_t droppedApiCalls) {
    std::ostringstream stream;
    stream << "{\n"
           << "  \"format_version\": 1,\n"
           << "  \"stop_reason\": " << jsonString(report.stopReason) << ",\n"
           << "  \"detail\": " << jsonString(report.detail) << ",\n"
           << "  \"ownership_gate\": "
           << jsonString(report.ownershipGate.empty() ? ownershipGateLine()
                                                     : report.ownershipGate)
           << ",\n"
           << "  \"guest_state_available\": "
           << (report.hasGuestState ? "true" : "false") << ",\n"
           << "  \"rip\": "
           << jsonString(report.hasGuestState ? hexValue(report.cpu.rip) : "")
           << ",\n"
           << "  \"rip_module_rva\": "
           << jsonString(report.ripModuleRva) << ",\n"
           << "  \"recent_guest_rips\": [";
    for (size_t i = 0; i < report.recentGuestRips.size(); ++i) {
        if (i != 0) stream << ',';
        stream << jsonString(report.recentGuestRips[i]);
    }
    stream << "],\n"
           << "  \"opcode_bytes\": [";
    for (size_t i = 0; i < report.opcodeByteCount; ++i) {
        if (i != 0) stream << ',';
        stream << jsonString(hexValue(report.opcodeBytes[i]).substr(16));
    }
    stream << "],\n"
           << "  \"registers\": "
           << (report.hasGuestState ? cpuRegistersJson(report.cpu) : "{}")
           << ",\n"
           << "  \"instructions_executed\": "
           << report.instructionsExecuted << ",\n"
           << "  \"exit_code\": ";
    if (report.hasExitCode)
        stream << report.exitCode;
    else
        stream << "null";
    stream << ",\n"
           << "  \"fault_address\": "
           << jsonString(report.faultAddress == 0 ? "" : hexValue(report.faultAddress))
           << ",\n"
           << "  \"thread_id\": ";
#if defined(__linux__) && defined(SYS_gettid)
    stream << static_cast<unsigned long long>(syscall(SYS_gettid));
#else
    stream << static_cast<unsigned long long>(getpid());
#endif
    stream << ",\n  \"threads\": [";
    if (report.hasGuestState) {
        stream << "{\"thread_id\": ";
#if defined(__linux__) && defined(SYS_gettid)
        stream << static_cast<unsigned long long>(syscall(SYS_gettid));
#else
        stream << static_cast<unsigned long long>(getpid());
#endif
        stream << ", \"instructions_executed\": "
               << report.instructionsExecuted << ", \"registers\": "
               << cpuRegistersJson(report.cpu) << '}';
    }
    stream << "],\n  \"modules\": [";
    for (size_t i = 0; i < report.modules.size(); ++i) {
        const BootReportModule& module = report.modules[i];
        if (i != 0) stream << ',';
        stream << "{\"name\":" << jsonString(module.name)
               << ",\"base\":" << jsonString(hexValue(module.base))
               << ",\"size\":" << module.size << '}';
    }
    stream << "],\n  \"recent_api_calls\": [";
    for (size_t i = 0; i < apiCalls.size(); ++i) {
        const ApiCallRecord& call = apiCalls[i];
        if (i != 0) stream << ',';
        stream << "{\"sequence\":" << call.sequence
               << ",\"thread_id\":" << call.threadId
               << ",\"module\":" << jsonString(call.module)
               << ",\"function\":" << jsonString(call.function)
               << ",\"arguments\":[";
        for (size_t argument = 0; argument < call.arguments.size(); ++argument) {
            if (argument != 0) stream << ',';
            stream << jsonString(hexValue(call.arguments[argument]));
        }
        stream << "],\"return\":" << jsonString(hexValue(call.result)) << '}';
    }
    stream << "],\n  \"failed_dll_entry_api_calls\": [";
    for (size_t i = 0; i < report.failedDllEntryApiCalls.size(); ++i) {
        const ApiCallRecord& call = report.failedDllEntryApiCalls[i];
        if (i != 0) stream << ',';
        stream << "{\"module\":" << jsonString(call.module)
               << ",\"function\":" << jsonString(call.function)
               << ",\"arguments\":[";
        for (size_t argument = 0; argument < call.arguments.size(); ++argument) {
            if (argument != 0) stream << ',';
            stream << jsonString(hexValue(call.arguments[argument]));
        }
        stream << "],\"return\":" << jsonString(hexValue(call.result)) << '}';
    }
    stream << "],\n  \"top_imports\": [";
    for (size_t i = 0; i < topImports.size(); ++i) {
        if (i != 0) stream << ',';
        stream << "{\"module\":" << jsonString(topImports[i].module)
               << ",\"function\":" << jsonString(topImports[i].function)
               << ",\"calls\":" << topImports[i].calls << '}';
    }
    stream << "],\n  \"api_calls_dropped\": " << droppedApiCalls << ",\n"
           << "  \"unresolved_imports_hit\": [";
    for (size_t i = 0; i < report.unresolvedImportsHit.size(); ++i) {
        if (i != 0) stream << ',';
        stream << jsonString(report.unresolvedImportsHit[i]);
    }
    stream << "],\n"
           << "  \"vulkan_state\": " << jsonString(report.vulkanState) << ",\n"
           << "  \"unimplemented_called\": [";
    for (size_t i = 0; i < report.unimplementedCalled.size(); ++i) {
        if (i != 0) stream << ',';
        stream << jsonString(report.unimplementedCalled[i]);
    }
    stream << "],\n"
           << "  \"dxvk\": " << dxvkProbeJson() << ",\n"
           << "  \"probe_log\": " << probeLogJson() << "\n"
           << "}\n";
    return stream.str();
}

void signalWriteLiteral(const char* text, size_t length) {
    const int fd = gReportFd;
    if (fd >= 0) writeAll(fd, text, length);
}

void signalWriteString(const char* text) {
    signalWriteLiteral("\"", 1);
    if (text != nullptr) {
        for (size_t i = 0; text[i] != '\0'; ++i) {
            const char ch = text[i];
            if (ch == '"' || ch == '\\') {
                signalWriteLiteral("\\", 1);
                signalWriteLiteral(&text[i], 1);
            } else if (ch == '\n') {
                signalWriteLiteral("\\n", 2);
            } else if (ch == '\r') {
                signalWriteLiteral("\\r", 2);
            } else if (static_cast<unsigned char>(ch) >= 0x20U) {
                signalWriteLiteral(&text[i], 1);
            }
        }
    }
    signalWriteLiteral("\"", 1);
}

void signalWriteHex(uint64_t value) {
    signalWriteLiteral("\"", 1);
    static constexpr char digits[] = "0123456789abcdef";
    char buffer[18] = {'0', 'x'};
    for (int i = 0; i < 16; ++i) {
        const unsigned shift = static_cast<unsigned>((15 - i) * 4);
        buffer[2 + i] = digits[(value >> shift) & 0xfU];
    }
    signalWriteLiteral(buffer, sizeof(buffer));
    signalWriteLiteral("\"", 1);
}

void signalWriteModuleRva(const char* name, uint64_t rva) {
    static constexpr char digits[] = "0123456789abcdef";
    signalWriteLiteral("\"", 1);
    if (name != nullptr) {
        for (size_t i = 0; name[i] != '\0'; ++i) {
            const char ch = name[i];
            if (ch == '"' || ch == '\\') signalWriteLiteral("\\", 1);
            if (static_cast<unsigned char>(ch) >= 0x20U)
                signalWriteLiteral(&name[i], 1);
        }
    }
    signalWriteLiteral("!0x", 3);
    char buffer[16];
    for (int i = 0; i < 16; ++i) {
        const unsigned shift = static_cast<unsigned>((15 - i) * 4);
        buffer[i] = digits[(rva >> shift) & 0xfU];
    }
    signalWriteLiteral(buffer, sizeof(buffer));
    signalWriteLiteral("\"", 1);
}

void signalWriteCpu(const rottr_cpu& cpu) {
    static constexpr const char* names[16] = {
        "RAX", "RCX", "RDX", "RBX", "RSP", "RBP", "RSI", "RDI",
        "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15",
    };
    signalWriteLiteral("{", 1);
    for (size_t i = 0; i < 16; ++i) {
        if (i != 0) signalWriteLiteral(",", 1);
        signalWriteString(names[i]);
        signalWriteLiteral(":", 1);
        signalWriteHex(cpu.gpr[i]);
    }
    signalWriteLiteral(",\"RIP\":", sizeof(",\"RIP\":") - 1);
    signalWriteHex(cpu.rip);
    signalWriteLiteral(",\"RFLAGS\":", sizeof(",\"RFLAGS\":") - 1);
    signalWriteHex(cpu.rflags);
    signalWriteLiteral(",\"FS_BASE\":", sizeof(",\"FS_BASE\":") - 1);
    signalWriteHex(cpu.fsBase);
    signalWriteLiteral(",\"GS_BASE\":", sizeof(",\"GS_BASE\":") - 1);
    signalWriteHex(cpu.gsBase);
    for (size_t i = 0; i < 16; ++i) {
        char name[8] = {'"', 'X', 'M', 'M', '0', '"', ':', '\0'};
        name[4] = static_cast<char>('0' + i);
        if (i >= 10) {
            name[4] = static_cast<char>('0' + (i / 10));
            name[5] = static_cast<char>('0' + (i % 10));
            name[6] = '"';
            name[7] = ':';
            signalWriteLiteral(",", 1);
            signalWriteLiteral(name, sizeof(name));
        } else {
            signalWriteLiteral(",", 1);
            signalWriteLiteral(name, 7);
        }
        signalWriteLiteral("\"", 1);
        static constexpr char digits[] = "0123456789abcdef";
        for (uint8_t byte : cpu.xmm[i]) {
            char pair[2] = {digits[(byte >> 4U) & 0xfU],
                            digits[byte & 0xfU]};
            signalWriteLiteral(pair, sizeof(pair));
        }
        signalWriteLiteral("\"", 1);
    }
    signalWriteLiteral("}", 1);
}

uint64_t nativeProgramCounter(void* context) {
    if (context == nullptr) return 0;
    const auto* state = static_cast<const ucontext_t*>(context);
#if defined(__aarch64__)
    return static_cast<uint64_t>(state->uc_mcontext.pc);
#elif defined(__x86_64__) && defined(REG_RIP)
    return static_cast<uint64_t>(state->uc_mcontext.gregs[REG_RIP]);
#else
    (void)state;
    return 0;
#endif
}

void crashHandler(int signalNumber, siginfo_t*, void* context) {
    const int reportFd = gReportFd;
    if (reportFd >= 0) {
        const char prefix[] = "{\"format_version\":1,\"stop_reason\":\"native_signal\","
                              "\"signal\":";
        signalWriteLiteral(prefix, sizeof(prefix) - 1);
        char number[16];
        size_t count = 0;
        unsigned value = signalNumber < 0 ? 0U : static_cast<unsigned>(signalNumber);
        do {
            number[count++] = static_cast<char>('0' + value % 10U);
            value /= 10U;
        } while (value != 0 && count < sizeof(number));
        while (count != 0)
            signalWriteLiteral(&number[--count], 1);
        signalWriteLiteral(",\"native_pc\":", sizeof(",\"native_pc\":") - 1);
        signalWriteHex(nativeProgramCounter(context));
        if (gActiveCpu != nullptr) {
            signalWriteLiteral(",\"rip\":", sizeof(",\"rip\":") - 1);
            signalWriteHex(gActiveCpu->rip);
            signalWriteLiteral(",\"registers\":",
                               sizeof(",\"registers\":") - 1);
            signalWriteCpu(*gActiveCpu);
            signalWriteLiteral(",\"opcode_bytes\":[",
                               sizeof(",\"opcode_bytes\":[") - 1);
            bool first = true;
            if (gActiveGuestMemory != nullptr &&
                gActiveCpu->rip >= gActiveMemoryBase) {
                const uint64_t offset = gActiveCpu->rip - gActiveMemoryBase;
                if (offset < gActiveMemorySize) {
                    const size_t available = std::min<size_t>(
                            15, gActiveMemorySize - static_cast<size_t>(offset));
                    static constexpr char digits[] = "0123456789abcdef";
                    for (size_t i = 0; i < available; ++i) {
                        if (!first) signalWriteLiteral(",", 1);
                        char byte[4] = {'"', digits[gActiveGuestMemory[offset + i] >> 4U],
                                        digits[gActiveGuestMemory[offset + i] & 0xfU],
                                        '"'};
                        signalWriteLiteral(byte, sizeof(byte));
                        first = false;
                    }
                }
            }
            signalWriteLiteral("]", 1);
            const sig_atomic_t moduleCount = gCrashModuleCount;
            bool moduleFound = false;
            signalWriteLiteral(",\"rip_module_rva\":",
                               sizeof(",\"rip_module_rva\":") - 1);
            for (sig_atomic_t i = 0; i < moduleCount; ++i) {
                const CrashModule& module = gCrashModules[i];
                if (gActiveCpu->rip < module.base ||
                    gActiveCpu->rip - module.base >= module.size)
                    continue;
                char moduleName[kCrashModuleNameSize + 1]{};
                std::memcpy(moduleName, module.name, kCrashModuleNameSize);
                signalWriteModuleRva(moduleName, gActiveCpu->rip - module.base);
                moduleFound = true;
                break;
            }
            if (!moduleFound) signalWriteLiteral("null", 4);
        } else {
            signalWriteLiteral(",\"rip\":null,\"registers\":{},"
                               "\"opcode_bytes\":[],\"rip_module_rva\":null",
                               sizeof(",\"rip\":null,\"registers\":{},"
                                      "\"opcode_bytes\":[],"
                                      "\"rip_module_rva\":null") - 1);
        }
        signalWriteLiteral(",\"instructions_executed\":",
                           sizeof(",\"instructions_executed\":") - 1);
        uint64_t instructionCount =
                gActiveInstructionCount.load(std::memory_order_relaxed);
        char digits[24];
        size_t digitCount = 0;
        do {
            digits[digitCount++] =
                    static_cast<char>('0' + instructionCount % 10U);
            instructionCount /= 10U;
        } while (instructionCount != 0 && digitCount < sizeof(digits));
        while (digitCount != 0)
            signalWriteLiteral(&digits[--digitCount], 1);
        signalWriteLiteral(",\"threads\":[",
                           sizeof(",\"threads\":[") - 1);
        if (gActiveCpu != nullptr) {
            signalWriteLiteral("{\"registers\":", sizeof("{\"registers\":") - 1);
            signalWriteCpu(*gActiveCpu);
            signalWriteLiteral("}", 1);
        }
        signalWriteLiteral("],\"exit_code\":null,",
                           sizeof("],\"exit_code\":null,") - 1);
        writeApiTraceSignalSafe(reportFd);
        signalWriteLiteral(",\"unresolved_imports_hit\":[],"
                           "\"vulkan_state\":{\"initialized\":",
                           sizeof(",\"unresolved_imports_hit\":[],"
                                  "\"vulkan_state\":{\"initialized\":") - 1);
        const bool vulkanInitialized =
                gVulkanInitialized.load(std::memory_order_relaxed);
        const char* vulkanPrefix =
                vulkanInitialized ? "true,\"presented_frames\":"
                                  : "false,\"presented_frames\":";
        signalWriteLiteral(
                vulkanPrefix,
                vulkanInitialized
                        ? sizeof("true,\"presented_frames\":") - 1
                        : sizeof("false,\"presented_frames\":") - 1);
        uint64_t presentedFrames =
                gPresentedFrames.load(std::memory_order_relaxed);
        digitCount = 0;
        do {
            digits[digitCount++] =
                    static_cast<char>('0' + presentedFrames % 10U);
            presentedFrames /= 10U;
        } while (presentedFrames != 0 && digitCount < sizeof(digits));
        while (digitCount != 0)
            signalWriteLiteral(&digits[--digitCount], 1);
        signalWriteLiteral("}}", 2);
        signalWriteLiteral("}\n", 2);
    }
    static constexpr char nextActions[] =
            "Native crash captured. Share boot_report_<time>.json and the matching "
            "ROTTR log. The process exited from a fatal native signal.\n";
    const int actionsFd = gActionsFd;
    if (actionsFd >= 0)
        writeAll(actionsFd, nextActions, sizeof(nextActions) - 1);
    _exit(128 + signalNumber);
}

bool installCrashHandlers(BootReportSession& session,
                          int reportFd, int actionsFd,
                          struct sigaction oldActions[kCrashSignalCount],
                          stack_t& oldStack, size_t& installedCount,
                          bool& oldStackSaved, std::string& error) {
    stack_t signalStack{};
    signalStack.ss_sp = gAlternateSignalStack;
    signalStack.ss_size = sizeof(gAlternateSignalStack);
    if (sigaltstack(&signalStack, &oldStack) != 0) {
        error = "Could not install alternate signal stack: " +
                std::string(std::strerror(errno));
        return false;
    }
    oldStackSaved = true;

    struct sigaction action{};
    action.sa_sigaction = crashHandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    for (size_t i = 0; i < kCrashSignalCount; ++i) {
        if (sigaction(kCrashSignals[i], &action, &oldActions[i]) != 0) {
            error = "Could not install native crash handler: " +
                    std::string(std::strerror(errno));
            for (size_t j = 0; j < installedCount; ++j)
                sigaction(kCrashSignals[j], &oldActions[j], nullptr);
            sigaltstack(&oldStack, nullptr);
            oldStackSaved = false;
            installedCount = 0;
            return false;
        }
        ++installedCount;
    }
    gReportFd = reportFd;
    gActionsFd = actionsFd;
    (void)session;
    return true;
}

std::string makeReportPath(const std::string& directory) {
    timespec now{};
    if (clock_gettime(CLOCK_REALTIME, &now) != 0)
        return {};
    tm time{};
    if (gmtime_r(&now.tv_sec, &time) == nullptr) return {};
    char filename[96];
    const int length = std::snprintf(
            filename, sizeof(filename),
            "boot_report_%04d%02d%02d_%02d%02d%02d_%03ld_%ld.json",
            time.tm_year + 1900, time.tm_mon + 1, time.tm_mday, time.tm_hour,
            time.tm_min, time.tm_sec, now.tv_nsec / 1000000L,
            static_cast<long>(getpid()));
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(filename))
        return {};
    return directory + "/" + filename;
}

}  // namespace

void captureBootReportGuestState(BootReportData& report,
                                 const rottr_cpu& cpu,
                                 const X64GuestMemory& memory,
                                 const PeModuleRegistry& modules) {
    report.cpu = cpu;
    report.hasGuestState = true;
    // A2: the report's count is every guest instruction since boot, not only
    // the last runX64Backend call.
    report.instructionsExecuted = totalGuestInstructionsExecuted();
    report.ripModuleRva.clear();
    report.opcodeByteCount = 0;
    report.modules.clear();
    const std::vector<PeImage*> images = modules.initializationOrder();
    // A1: name the call path that led to the stopped RIP. recentGuestRips() is
    // thread-local, and captureBootReportGuestState runs on the stopped thread.
    report.recentGuestRips.clear();
    for (const uint64_t rip : recentGuestRips()) {
        std::string description;
        for (const PeImage* image : images) {
            if (image == nullptr) continue;
            if (rip < image->base() || rip - image->base() >= image->imageSize())
                continue;
            description = modules.moduleName(image) + "!" +
                          hexValue(rip - image->base());
            break;
        }
        if (description.empty())
            description = "unmapped_guest!" + hexValue(rip);
        report.recentGuestRips.push_back(description);
    }
    for (const PeImage* image : images) {
        if (image == nullptr) continue;
        const std::string name = modules.moduleName(image);
        report.modules.push_back(
                {name, image->base(), static_cast<uint64_t>(image->imageSize())});
        if (cpu.rip < image->base() ||
            cpu.rip - image->base() >= image->imageSize())
            continue;
        const uint64_t rva = cpu.rip - image->base();
        report.ripModuleRva = name + "!" + hexValue(rva);
        const size_t available = static_cast<size_t>(
                std::min<uint64_t>(report.opcodeBytes.size(),
                                   image->imageSize() - rva));
        for (size_t i = 0; i < available; ++i) {
            if (!image->read(cpu.rip + i, &report.opcodeBytes[i], 1)) break;
            ++report.opcodeByteCount;
        }
        return;
    }

    if (memory.data != nullptr && cpu.rip >= memory.base) {
        const uint64_t offset = cpu.rip - memory.base;
        if (offset < memory.size) {
            report.ripModuleRva = "unmapped_guest!" + hexValue(cpu.rip);
            report.opcodeByteCount = std::min(
                    report.opcodeBytes.size(),
                    memory.size - static_cast<size_t>(offset));
            std::memcpy(report.opcodeBytes.data(), memory.data + offset,
                        report.opcodeByteCount);
        }
    }
}

void updateBootReportInstructionCount(uint64_t executed) {
    gActiveInstructionCount.store(executed, std::memory_order_relaxed);
}

void captureFailedDllEntryApiCalls(BootReportData& report) {
    report.failedDllEntryApiCalls = recentApiCalls(16);
}

void updateBootReportVulkanState(bool initialized, uint64_t presentedFrames) {
    gPresentedFrames.store(presentedFrames, std::memory_order_relaxed);
    gVulkanInitialized.store(initialized, std::memory_order_relaxed);
}

void logBootReport(const char* message) {
    if (message == nullptr) return;
    std::fprintf(stderr, "DXVK_PROBE: %s\n", message);
    std::lock_guard<std::mutex> lock(gProbeLogMutex);
    gProbeLog.emplace_back(message);
    if (gProbeLog.size() > kProbeLogLimit)
        gProbeLog.erase(gProbeLog.begin());
}

void rottrUnimplemented(const char* dll, const char* fn) {
    const std::string module = dll == nullptr ? "unknown.dll" : dll;
    const std::string function = fn == nullptr ? "unknown" : fn;
    const std::string entry = module + "!" + function;
    {
        std::lock_guard<std::mutex> lock(gUnimplementedMutex);
        if (!gUnimplementedSet.insert(entry).second) return;
        gUnimplementedCalled.push_back(entry);
    }
    std::fprintf(stderr, "UNIMPL %s\n", entry.c_str());
}

void recordDxvkLibraryProbe(const DxvkLibraryProbe& probe) {
    {
        std::lock_guard<std::mutex> lock(gProbeLogMutex);
        gDxvkProbe = probe;
        gDxvkProbeRecorded = true;
    }
    char line[512];
    std::snprintf(
            line, sizeof(line),
            "DXVK libraries: built_in=%s d3d11_loaded=%s (%s) dxgi_loaded=%s (%s)%s%s",
            probe.builtIn ? "yes" : "no", probe.d3d11Loaded ? "yes" : "no",
            probe.d3d11Path.empty() ? "no path" : probe.d3d11Path.c_str(),
            probe.dxgiLoaded ? "yes" : "no",
            probe.dxgiPath.empty() ? "no path" : probe.dxgiPath.c_str(),
            probe.detail.empty() ? "" : " detail=",
            probe.detail.empty() ? "" : probe.detail.c_str());
    logBootReport(line);
}

void recordDxvkDeviceCreation(bool success, uint32_t hr) {
    {
        std::lock_guard<std::mutex> lock(gProbeLogMutex);
        gDxvkDeviceAttempted = true;
        gDxvkDeviceSucceeded = success;
        gDxvkDeviceHr = hr;
    }
}

void logDxvkLoadStart() {
    logBootReport("DXVK load probe: starting Vulkan renderer initialization");
}

void logDxvkRendererInitResult(bool success) {
    if (success) {
        logBootReport("DXVK load probe: Vulkan renderer init SUCCEEDED");
    } else {
        logBootReport("DXVK load probe: Vulkan renderer init FAILED");
    }
}

void logDxvkSwapchainCreationStart() {
    logBootReport("DXVK load probe: Vulkan swapchain creation started");
}

void logDxvkSwapchainCreationResult(bool success) {
    if (success) {
        logBootReport("DXVK load probe: Vulkan swapchain creation SUCCEEDED");
    } else {
        logBootReport("DXVK load probe: Vulkan swapchain creation FAILED");
    }
}

void logDxvkDeviceCreationStart() {
    logBootReport("DXVK load probe: D3D11 device creation started");
}

void logDxvkDeviceCreationResult(bool success, uint32_t hr) {
    recordDxvkDeviceCreation(success, hr);
    char line[128];
    std::snprintf(line, sizeof(line), "DXVK load probe: D3D11 device creation %s (hr=0x%08X)",
                  success ? "SUCCEEDED" : "FAILED", static_cast<unsigned>(hr));
    logBootReport(line);
}

void logDxvkProbeComplete() {
    logBootReport("DXVK load probe: completed");
}

// ---- S16: ownership gate ----
namespace {
std::mutex g_ownershipGateMutex;
std::string g_ownershipGateLine;

std::string lowercase(std::string text) {
    for (char& character : text)
        character = static_cast<char>(std::tolower(
                static_cast<unsigned char>(character)));
    return text;
}
}  // namespace

bool isOwnershipCheckModule(const std::string& moduleName) {
    // Steam ships the check in steam_api64.dll / steamclient64.dll;
    // Epic ships it in EOSSDK-Win64-Shipping.dll and its EOS* siblings.
    const std::string name = lowercase(moduleName);
    return name.rfind("steam_api", 0) == 0 ||
           name.rfind("steamclient", 0) == 0 ||
           name.rfind("eossdk", 0) == 0 ||
           name.rfind("eos_", 0) == 0;
}

void noteOwnershipGateUnavailable(const std::string& moduleName,
                                  const std::string& reason) {
    {
        std::lock_guard<std::mutex> lock(g_ownershipGateMutex);
        if (!g_ownershipGateLine.empty()) return;
        g_ownershipGateLine =
                "HG-1: ownership check could not be satisfied legitimately (" +
                moduleName + ": " + reason + ")";
    }
    // Never fake a positive result; the line is a report entry only.
    std::fprintf(stderr, "%s\n", ownershipGateLine().c_str());
}

std::string ownershipGateLine() {
    std::lock_guard<std::mutex> lock(g_ownershipGateMutex);
    return g_ownershipGateLine;
}

BootReportSession::BootReportSession(const std::string& directory) {
    gActiveInstructionCount.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(gUnimplementedMutex);
        gUnimplementedSet.clear();
        gUnimplementedCalled.clear();
    }
    if (directory.empty()) {
        error_ = "Diagnostics directory was empty.";
        return;
    }
    if (mkdir(directory.c_str(), 0755) != 0 && errno != EEXIST) {
        error_ = "Could not create diagnostics directory: " +
                 std::string(std::strerror(errno));
        return;
    }
    reportPath_ = makeReportPath(directory);
    if (reportPath_.empty()) {
        error_ = "Could not generate a timestamped boot report path.";
        return;
    }
    reportFd_ = open(reportPath_.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC,
                     0644);
    if (reportFd_ < 0) {
        error_ = "Could not open boot report: " +
                 std::string(std::strerror(errno));
        return;
    }
    const std::string actionsPath = directory + "/next_actions.txt";
    actionsFd_ = open(actionsPath.c_str(),
                      O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (actionsFd_ < 0) {
        error_ = "Could not open next_actions.txt: " +
                 std::string(std::strerror(errno));
        close(reportFd_);
        reportFd_ = -1;
        return;
    }
    handlersInstalled_ = installCrashHandlers(
            *this, reportFd_, actionsFd_, oldActions_, oldSignalStack_,
            installedSignalCount_, oldSignalStackSaved_, error_);
}

BootReportSession::~BootReportSession() {
    if (!written_ && reportFd_ >= 0) {
        BootReportData fallback;
        fallback.detail =
                "The guest startup path exited before a detailed execution report was assembled.";
        finish(fallback);
    } else {
        closeSession();
    }
}

bool BootReportSession::finish(const BootReportData& report) {
    if (written_) return reportFd_ >= 0;
    if (reportFd_ < 0) {
        closeSession();
        written_ = true;
        return false;
    }
    const std::vector<ApiCallRecord> apiCalls = recentApiCalls(64);
    const std::vector<ApiImportCount> imports = topApiImports(50);
    BootReportData reportWithUnimplemented = report;
    {
        std::lock_guard<std::mutex> lock(gUnimplementedMutex);
        reportWithUnimplemented.unimplementedCalled = gUnimplementedCalled;
    }
    const std::string serialized = serializeReport(
            reportWithUnimplemented, apiCalls, imports, droppedApiCallCount());
    const bool reportWritten =
            ftruncate(reportFd_, 0) == 0 && lseek(reportFd_, 0, SEEK_SET) >= 0 &&
            writeAll(reportFd_, serialized);
    const char* nextAction =
            report.stopReason == "unsupported instruction"
                    ? "The executor stopped on an unsupported instruction. Share the "
                      "RIP/module, opcode bytes, and register state from the report."
                    : report.stopReason.find("unresolved import") != std::string::npos
                              ? "Resolve the reported guest import without faking ownership "
                                "or licensing results."
                              : "Inspect stop_reason, RIP/module, opcode bytes, and register "
                                "state in the boot report.";
    const std::string actionText = std::string(nextAction) +
            " Include this file with the ROTTR log when reporting a blocker.\n";
    const bool actionsWritten =
            actionsFd_ >= 0 && ftruncate(actionsFd_, 0) == 0 &&
            lseek(actionsFd_, 0, SEEK_SET) >= 0 &&
            writeAll(actionsFd_, actionText);
    written_ = true;
    closeSession();
    return reportWritten && actionsWritten;
}

void BootReportSession::beginGuestExecution(
        const rottr_cpu& cpu, const X64GuestMemory& memory,
        const PeModuleRegistry& modules) {
    gActiveInstructionCount.store(0, std::memory_order_relaxed);
    gActiveCpu = &cpu;
    gActiveGuestMemory = memory.data;
    gActiveMemoryBase = memory.base;
    gActiveMemorySize = memory.size;
    gCrashModuleCount = 0;
    for (PeImage* image : modules.initializationOrder()) {
        if (image == nullptr ||
            gCrashModuleCount >= static_cast<sig_atomic_t>(kMaxCrashModules))
            continue;
        CrashModule& target = gCrashModules[gCrashModuleCount];
        target.base = image->base();
        target.size = image->imageSize();
        const std::string name = modules.moduleName(image);
        const size_t length =
                std::min(name.size(), kCrashModuleNameSize - 1U);
        std::memcpy(target.name, name.data(), length);
        target.name[length] = '\0';
        ++gCrashModuleCount;
    }
}

void BootReportSession::endGuestExecution() {
    gActiveCpu = nullptr;
    gActiveGuestMemory = nullptr;
    gActiveMemoryBase = 0;
    gActiveMemorySize = 0;
    gCrashModuleCount = 0;
}

void BootReportSession::closeSession() {
    endGuestExecution();
    if (handlersInstalled_) {
        for (size_t i = 0; i < installedSignalCount_; ++i)
            sigaction(kCrashSignals[i], &oldActions_[i], nullptr);
        if (oldSignalStackSaved_) sigaltstack(&oldSignalStack_, nullptr);
        handlersInstalled_ = false;
        installedSignalCount_ = 0;
        oldSignalStackSaved_ = false;
    }
    gReportFd = -1;
    gActionsFd = -1;
    if (reportFd_ >= 0) {
        close(reportFd_);
        reportFd_ = -1;
    }
    if (actionsFd_ >= 0) {
        close(actionsFd_);
        actionsFd_ = -1;
    }
}

}  // namespace rottr
