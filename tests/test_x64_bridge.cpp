#include "rottr/x64_bridge.h"
#include "rottr/x64_runtime.h"
#include "x64_test_runner.h"
#include "rottr/guest_mem.h"

#include <cstdio>
#include <cstring>
#include <array>
#include <vector>

uint64_t host_com_arg_probe(
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t r15,
        uint64_t, uint64_t, uint64_t, uint64_t xmm3) {
    return r15 + xmm3;
}

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

// A simple host function: returns arg1 + arg2.
uint64_t host_add(uint64_t a, uint64_t b, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t) {
    return a + b;
}

// A host function that reads a stack argument (5th arg).
uint64_t host_stack_arg(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t a5, uint64_t, uint64_t,
                                   uint64_t) {
    return a5;
}

namespace {
rottr_cpu* g_nestedCallbackCpu = nullptr;
const rottr::X64GuestMemory* g_nestedCallbackMemory = nullptr;
uint64_t g_nestedCallbackHandle = 0;
bool g_nestedCallbackSucceeded = false;
}  // namespace

uint64_t host_invoke_nested_callback(
        uint64_t a1, uint64_t a2, uint64_t, uint64_t,
        uint64_t, uint64_t, uint64_t, uint64_t) {
    uint64_t result = 0;
    g_nestedCallbackSucceeded =
            g_nestedCallbackCpu != nullptr &&
            g_nestedCallbackMemory != nullptr &&
            rottr::callGuestProc(g_nestedCallbackHandle, *g_nestedCallbackCpu,
                                 *g_nestedCallbackMemory, a1, a2, 0, 0, result);
    return g_nestedCallbackSucceeded ? result : 0;
}

// A guest function (x86-64 machine code) that host code can call via callback:
//   mov rax, rcx
//   add rax, rdx
//   ret
constexpr std::array<uint8_t, 7> kGuestAddCode = {
    0x48, 0x89, 0xc8,  // mov rax, rcx
    0x48, 0x01, 0xd0,  // add rax, rdx
    0xc3,              // ret
};

int main() {
    // ---- Step 29: guest-to-host call bridge ----
    // Reserve guest memory first so we know the base for code generation.
    rottr_guest_mem* mem = rottr_guest_reserve(0x4000);
    if (!expect(mem != nullptr, "guest reserve")) return 1;
    uintptr_t base = (uintptr_t)rottr_guest_base(mem);
    rottr_guest_commit_pages(mem, base, 0x4000);

    // Register host_add as a host-call proc.
    uint64_t addAddr = rottr::addHostCallProc(reinterpret_cast<rottr::HostProc>(&host_add));
    uint64_t stackAddr = rottr::addHostCallProc(
        reinterpret_cast<rottr::HostProc>(&host_stack_arg));

    // Build a tiny guest program:
    //   mov rax, <addAddr>; call rax; hlt          -> host_add(3,4) = 7
    //   mov rax, <stackAddr>; hlt                   -> (just to use it)
    // Second program:
    //   mov rcx, 10; mov rdx, 20; mov r8, 30; mov r9, 40;
    //   reserve shadow space and store arg #5; call rax; hlt
    //   -> host_stack_arg(10,20,30,40,100) = 100
    constexpr std::size_t kCodeSize = 256;
    std::vector<uint8_t> code(kCodeSize, 0);
    std::size_t pc = 0;

    // Helper to emit
    auto emit = [&](uint8_t b) { code[pc++] = b; };

    // mov rcx, 3
    emit(0x48); emit(0xb9);
    for (int i = 0; i < 8; ++i) emit((uint8_t)(((uint64_t)3 >> (i * 8)) & 0xff));
    // mov rdx, 4
    emit(0x48); emit(0xba);
    for (int i = 0; i < 8; ++i) emit((uint8_t)(((uint64_t)4 >> (i * 8)) & 0xff));
    // mov rax, addAddr
    emit(0x48); emit(0xb8);
    for (int i = 0; i < 8; ++i) emit((uint8_t)((addAddr >> (i * 8)) & 0xff));
    // call rax (FF D0)
    emit(0xff); emit(0xd0);
    // hlt
    emit(0xf4);

    const std::size_t stackCallOffset = pc;
    // mov rcx, 10
    emit(0x48); emit(0xb9);
    for (int i = 0; i < 8; ++i) emit((uint8_t)(((uint64_t)10 >> (i * 8)) & 0xff));
    // mov rdx, 20
    emit(0x48); emit(0xba);
    for (int i = 0; i < 8; ++i) emit((uint8_t)(((uint64_t)20 >> (i * 8)) & 0xff));
    // mov r8, 30
    emit(0x49); emit(0xb8);
    for (int i = 0; i < 8; ++i) emit((uint8_t)(((uint64_t)30 >> (i * 8)) & 0xff));
    // mov r9, 40
    emit(0x49); emit(0xb9);
    for (int i = 0; i < 8; ++i) emit((uint8_t)(((uint64_t)40 >> (i * 8)) & 0xff));
    // sub rsp, 0x30 (shadow space, stack argument, and 16-byte alignment)
    emit(0x48); emit(0x83); emit(0xec); emit(0x30);
    // mov qword ptr [rsp + 0x20], 100 (fifth Windows x64 argument)
    emit(0x48); emit(0xc7); emit(0x44); emit(0x24); emit(0x20);
    emit(100); emit(0); emit(0); emit(0);
    // mov rax, stackAddr
    emit(0x48); emit(0xb8);
    for (int i = 0; i < 8; ++i) emit((uint8_t)((stackAddr >> (i * 8)) & 0xff));
    // call rax
    emit(0xff); emit(0xd0);
    // add rsp, 0x30
    emit(0x48); emit(0x83); emit(0xc4); emit(0x30);
    // hlt
    emit(0xf4);

    // Copy code into guest memory.
    rottr_guest_write(mem, base, code.data(), pc);

    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, base, base + 4096);

    rottr::X64GuestMemory guest{
        base, reinterpret_cast<uint8_t*>(rottr_guest_base(mem)), 0x4000, true, true};
    rottr_mem_result r;
    rottr_guest_translate(mem, base, 4096, &r);
    guest.data = static_cast<uint8_t*>(r.host);

    rottr::registerHostModules();
    const uint64_t loadLibrary = rottr::resolveHostExport(
            "kernel32.dll", "LoadLibraryA", 0, false);
    const uint64_t getProcAddress = rottr::resolveHostExport(
            "kernel32.dll", "GetProcAddress", 0, false);
    const uint64_t getTickCount = rottr::resolveHostExport(
            "KERNEL32.DLL", "GetTickCount", 0, false);
    const uint64_t setErrorMode = rottr::resolveHostExport(
            "kernel32.dll", "SetErrorMode", 0, false);
    const uint64_t outputDebugStringA = rottr::resolveHostExport(
            "kernel32.dll", "OutputDebugStringA", 0, false);
    const uint64_t setThreadPriority = rottr::resolveHostExport(
            "kernel32.dll", "SetThreadPriority", 0, false);
    const uint64_t getTickCountKernelbase = rottr::resolveHostExport(
            "kernelbase.dll", "GetTickCount", 0, false);
    const uint64_t getTopWindow = rottr::resolveHostExport(
            "user32.dll", "GetTopWindow", 0, false);
    const uint64_t getWindowLongA = rottr::resolveHostExport(
            "user32.dll", "GetWindowLongA", 0, false);
    const uint64_t getActiveWindow = rottr::resolveHostExport(
            "user32.dll", "GetActiveWindow", 0, false);
    const uint64_t getWindowThreadProcessId = rottr::resolveHostExport(
            "user32.dll", "GetWindowThreadProcessId", 0, false);
    const uint64_t getWindow = rottr::resolveHostExport(
            "user32.dll", "GetWindow", 0, false);
    if (!expect(getTickCountKernelbase == getTickCount,
                "kernelbase exports must forward to kernel32") ||
        !expect(setErrorMode != 0 && outputDebugStringA != 0 &&
                setThreadPriority != 0,
                "observed KERNEL32 startup imports must be registered") ||
        !expect(getTopWindow != 0 && getWindowLongA != 0 &&
                getActiveWindow != 0 && getWindowThreadProcessId != 0 &&
                getWindow != 0,
                "observed USER32 window imports must be registered"))
        return 1;
    const uint64_t moduleNameAddress = base + 0x1000;
    const uint64_t functionNameAddress = base + 0x1020;
    const uint64_t missingModuleAddress = base + 0x1040;
    const char moduleName[] = "KERNEL32.DLL";
    const char functionName[] = "GetTickCount";
    const char missingModuleName[] = "not-a-runtime.dll";
    rottr_guest_write(mem, moduleNameAddress, moduleName, sizeof(moduleName));
    rottr_guest_write(mem, functionNameAddress, functionName, sizeof(functionName));
    rottr_guest_write(mem, missingModuleAddress, missingModuleName,
                      sizeof(missingModuleName));
    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.gpr[1] = moduleNameAddress;
    uint64_t moduleHandle = 0;
    if (!expect(loadLibrary != 0 && getProcAddress != 0 && getTickCount != 0 &&
                rottr::callHostProc(loadLibrary, cpu, guest, moduleHandle),
                "LoadLibraryA must resolve a registered Windows API module")) {
        return 1;
    }
    cpu.gpr[1] = moduleHandle;
    cpu.gpr[2] = functionNameAddress;
    uint64_t dynamicProc = 0;
    if (!expect(rottr::callHostProc(getProcAddress, cpu, guest, dynamicProc) &&
                dynamicProc == getTickCount,
                "GetProcAddress must return a callable host export address")) {
        return 1;
    }
    cpu.gpr[1] = missingModuleAddress;
    uint64_t missingHandle = 0;
    if (!expect(rottr::callHostProc(loadLibrary, cpu, guest, missingHandle) &&
                missingHandle == 0,
                "LoadLibraryA must fail explicitly for an unregistered module")) {
        return 1;
    }
    const uint64_t getLastError = rottr::resolveHostExport(
            "kernel32.dll", "GetLastError", 0, false);
    uint64_t lastError = 0;
    if (!expect(rottr::callHostProc(getLastError, cpu, guest, lastError) &&
                lastError == 126,
                "failed dynamic module lookup must set ERROR_MOD_NOT_FOUND")) {
        return 1;
    }

    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.gpr[1] = 0x1234;
    uint64_t errorModeResult = 0;
    if (!expect(rottr::callHostProc(setErrorMode, cpu, guest,
                                   errorModeResult) && errorModeResult == 0,
                "SetErrorMode must return the previous process error mode"))
        return 1;
    cpu.gpr[1] = 0;
    if (!expect(rottr::callHostProc(setErrorMode, cpu, guest,
                                   errorModeResult) && errorModeResult == 0x1234,
                "SetErrorMode must preserve and update its process mode"))
        return 1;
    const char debugText[] = "host API regression";
    rottr_guest_write(mem, base + 0x1100, debugText, sizeof(debugText));
    cpu.gpr[1] = base + 0x1100;
    uint64_t debugResult = 1;
    if (!expect(rottr::callHostProc(outputDebugStringA, cpu, guest, debugResult) &&
                debugResult == 0,
                "OutputDebugStringA must safely consume a guest string"))
        return 1;
    cpu.gpr[1] = static_cast<uint64_t>(-2LL);
    cpu.gpr[2] = 0;
    uint64_t priorityResult = 0;
    if (!expect(rottr::callHostProc(setThreadPriority, cpu, guest, priorityResult) &&
                priorityResult != 0,
                "SetThreadPriority must resolve for guest threads"))
        return 1;

    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.gpr[1] = 0;
    uint64_t windowResult = 0;
    if (!expect(rottr::callHostProc(getTopWindow, cpu, guest, windowResult) &&
                windowResult == 0x10000ULL,
                "GetTopWindow(NULL) must return the synthetic guest window") ||
        !expect(rottr::callHostProc(getActiveWindow, cpu, guest, windowResult) &&
                windowResult == 0x10000ULL,
                "GetActiveWindow must return the synthetic guest window"))
        return 1;
    cpu.gpr[1] = 0x10000ULL;
    cpu.gpr[2] = 0;
    if (!expect(rottr::callHostProc(getWindowLongA, cpu, guest, windowResult) &&
                windowResult == 0,
                "GetWindowLongA must recognize the synthetic guest window"))
        return 1;
    cpu.gpr[1] = 0x10000ULL;
    cpu.gpr[2] = base + 0x1180;
    if (!expect(rottr::callHostProc(
                    getWindowThreadProcessId, cpu, guest, windowResult) &&
                windowResult != 0,
                "GetWindowThreadProcessId must return the guest thread ID"))
        return 1;
    uint32_t reportedPid = 0;
    if (!expect(rottr_guest_read(mem, base + 0x1180, &reportedPid,
                                sizeof(reportedPid)) == 0 && reportedPid != 0,
                "GetWindowThreadProcessId must fill the process ID output"))
        return 1;
    cpu.gpr[1] = 0x10000ULL;
    cpu.gpr[2] = 4; // GW_OWNER
    if (!expect(rottr::callHostProc(getWindow, cpu, guest, windowResult) &&
                windowResult == 0,
                "GetWindow must report that the synthetic HWND has no owner"))
        return 1;

    auto result = runX64ForTest(cpu, guest, 64);
    std::fprintf(stderr, "DEBUG: reason=%d rax=0x%llx rip=0x%llx executed=%llu\n",
            (int)result.reason,
            (unsigned long long)cpu.gpr[0],
            (unsigned long long)cpu.rip,
            (unsigned long long)result.instructionsExecuted);
    if (!expect(result.reason == rottr::X64StopReason::Halted,
                "guest-to-host bridge call must reach HLT") ||
        !expect(cpu.gpr[0] == 7, "host_add(3,4) must return 7 in RAX") ||
        !expect(result.instructionsExecuted > 0, "instructions must be counted")) {
        return 1;
    }

    // COM thunks preserve all 16 Win64 positional words plus XMM0-3.
    const uint64_t comAddr = rottr::addHostComCallProc(
            reinterpret_cast<rottr::HostComProc>(&host_com_arg_probe));
    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.gpr[1] = 0x11;
    cpu.gpr[2] = 0x22;
    cpu.gpr[9] = 0x33;
    cpu.gpr[10] = 0x44;
    cpu.gpr[4] = base + 0x1800;
    uint64_t comStack[12];
    for (size_t i = 0; i < 12; ++i) comStack[i] = 0x50U + i;
    rottr_guest_write(mem, cpu.gpr[4] + 0x28, comStack, sizeof(comStack));
    const uint64_t xmm3 = 0x77;
    std::memcpy(cpu.xmm[3], &xmm3, sizeof(xmm3));
    uint64_t comResult = 0;
    if (!expect(rottr::callHostProc(comAddr, cpu, guest, comResult) &&
                comResult == comStack[11] + xmm3,
                "COM host call must preserve the last stack argument and XMM3"))
        return 1;

    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.rip = base + stackCallOffset;
    auto stackResult = runX64ForTest(cpu, guest, 64);
    if (!expect(stackResult.reason == rottr::X64StopReason::Halted,
                "Windows x64 stack-argument call must reach HLT") ||
        !expect(cpu.gpr[0] == 100,
                "fifth host argument must be read after return address and shadow space") ||
        !expect(cpu.gpr[4] == base + 4096,
                "host call must restore RSP before guest cleanup")) {
        return 1;
    }

    // ---- Step 30: host-to-guest callback ----
    // Write guest add code into guest memory.
    uintptr_t cbAddr = base + 0x2000;
    rottr_guest_write(mem, cbAddr, kGuestAddCode.data(), kGuestAddCode.size());

    uint64_t cbHandle = rottr::registerGuestCallback(cbAddr);
    if (!expect(cbHandle != 0, "callback registration must return handle")) return 1;
    if (!expect(rottr::resolveGuestCallback(cbHandle) == cbAddr,
                "callback resolution must return guest addr")) {
        return 1;
    }

    // Set up CPU and invoke the guest callback via the bridge.
    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.gpr[4] = base + 0x3000; // stack
    cpu.rip = base + 0x100;
    cpu.gpr[3] = 0x12345678;
    uint64_t cbResult = 0;
    bool ok = rottr::callGuestProc(cbHandle, cpu, guest, 7, 8, 0, 0, cbResult);
    if (!expect(ok, "callGuestProc must succeed") ||
        !expect(cbResult == 15, "guest callback 7+8 must return 15 in RAX") ||
        !expect(cpu.gpr[4] == base + 0x3000 && cpu.rip == base + 0x100 &&
                cpu.gpr[3] == 0x12345678,
                "host-to-guest callback must restore the caller CPU state")) {
        return 1;
    }

    // A guest callback can call a host API which synchronously invokes a
    // second guest callback. The outer callback must resume with its CPU state
    // intact, and the original host caller state must be fully restored.
    rottr_guest_write(mem, base + 0x2200, kGuestAddCode.data(),
                      kGuestAddCode.size());
    const uint64_t nestedHandle =
            rottr::registerGuestCallback(base + 0x2200);
    const uint64_t nestedHostAddr = rottr::addHostCallProc(
            reinterpret_cast<rottr::HostProc>(&host_invoke_nested_callback));
    std::vector<uint8_t> outerCallback = {
        0x48, 0xb9, 7, 0, 0, 0, 0, 0, 0, 0,  // mov rcx, 7
        0x48, 0xba, 8, 0, 0, 0, 0, 0, 0, 0,  // mov rdx, 8
        0x48, 0xb8,                           // mov rax, nestedHostAddr
    };
    for (unsigned i = 0; i < 8; ++i)
        outerCallback.push_back(
                static_cast<uint8_t>(nestedHostAddr >> (i * 8)));
    const uint8_t outerCallbackTail[] = {
        0x48, 0x83, 0xec, 0x28,  // sub rsp, 0x28 (home area and alignment)
        0xff, 0xd0,              // call rax
        0x48, 0x83, 0xc4, 0x28,  // add rsp, 0x28
        0xc3,                    // ret
    };
    outerCallback.insert(outerCallback.end(), std::begin(outerCallbackTail),
                         std::end(outerCallbackTail));
    rottr_guest_write(mem, base + 0x2300, outerCallback.data(),
                      outerCallback.size());
    g_nestedCallbackCpu = &cpu;
    g_nestedCallbackMemory = &guest;
    g_nestedCallbackHandle = nestedHandle;

    rottr_cpu_reset(&cpu, base + 0x100, base + 0x3000);
    cpu.gpr[3] = 0x3333333333333333;
    cpu.gpr[5] = 0x5555555555555555;
    cpu.gpr[6] = 0x6666666666666666;
    cpu.gpr[7] = 0x7777777777777777;
    cpu.gpr[12] = 0xcccccccccccccccc;
    cpu.gpr[13] = 0xdddddddddddddddd;
    cpu.gpr[14] = 0xeeeeeeeeeeeeeeee;
    cpu.gpr[15] = 0xffffffffffffffff;
    cpu.rflags = 0x246;
    cpu.fsBase = base + 0x1110;
    cpu.gsBase = base + 0x2220;
    cpu.xmm[0][0] = 0xa5;
    const rottr_cpu originalCpu = cpu;
    const uint64_t outerHandle = rottr::registerGuestCallback(base + 0x2300);
    const bool nestedOk = rottr::callGuestProc(
            outerHandle, cpu, guest, 0, 0, 0, 0, cbResult);
    if (!expect(nestedOk && g_nestedCallbackSucceeded && cbResult == 15,
                "nested guest callback must return through the outer callback") ||
        !expect(std::memcmp(&cpu, &originalCpu, sizeof(cpu)) == 0,
                "nested callbacks must preserve the complete caller CPU state")) {
        return 1;
    }

    constexpr std::array<uint8_t, 2> kGuestLoopCode = {0xeb, 0xfe};
    uintptr_t loopAddr = base + 0x2100;
    rottr_guest_write(mem, loopAddr, kGuestLoopCode.data(), kGuestLoopCode.size());
    const uint64_t loopHandle = rottr::registerGuestCallback(loopAddr);
    rottr_cpu_reset(&cpu, base, base + 4096);
    cpu.gpr[4] = base + 0x3000;
    if (!expect(!rottr::callGuestProc(loopHandle, cpu, guest, 0, 0, 0, 0, cbResult),
                "non-terminating guest callback must stop at its instruction limit")) {
        return 1;
    }

    // ---- a new launch must not inherit the previous launch's API trace ----
    if (!expect(!rottr::recentApiCalls(8).empty(),
                "guest host calls must be recorded in the API ring"))
        return 1;
    rottr::resetApiCallRing();
    if (!expect(rottr::recentApiCalls(8).empty(),
                "starting a new launch must clear the previous API trace") ||
        !expect(rottr::droppedApiCallCount() == 0,
                "starting a new launch must reset the dropped-call counter"))
        return 1;

    rottr_guest_release(mem);
    std::puts("OK");
    return 0;
}
