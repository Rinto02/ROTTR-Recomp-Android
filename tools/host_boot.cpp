// Desktop boot runner: maps ROTTR.exe and its DLLs from a game folder on a
// Linux PC, builds the same guest process (PEB, TEB, loader data, process
// parameters) as the Android bridge, runs every DllMain and then the EXE entry
// on the x86-64 executor, and prints a boot report. No graphics, no audio.
//
//   rottr_host_boot <game-folder> [--exe ROTTR.exe] [--max-instructions N]
//
// It exists so a developer can iterate on the executor and the Windows API
// layer in seconds instead of building and installing an APK for every step.
// It never fakes a result: whatever stops the guest is printed as it happened.
#include "rottr/boot_report.h"
#include "rottr/guest_mem.h"
#include "rottr/kuser_shared.h"
#include "rottr/pe_loader.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"
#include "rottr/x64_exec.h"
#include "rottr/x64_runtime.h"

#include <dirent.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// Linux file systems are case sensitive, Windows names are not.
std::map<std::string, std::string> indexFolder(const std::string& dir) {
    std::map<std::string, std::string> files;
    if (DIR* handle = opendir(dir.c_str())) {
        while (const dirent* entry = readdir(handle))
            files[lower(entry->d_name)] = dir + "/" + entry->d_name;
        closedir(handle);
    }
    return files;
}

bool slurp(const std::string& path, std::vector<uint8_t>& bytes) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !bytes.empty();
}

std::string hex(uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%llx", static_cast<unsigned long long>(value));
    return buffer;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <game-folder> [--exe ROTTR.exe] [--max-instructions N]\n",
                     argv[0]);
        return 2;
    }
    const std::string folder = argv[1];
    std::string exeName = "ROTTR.exe";
    uint64_t maxInstructions = UINT64_MAX;
    for (int i = 2; i + 1 < argc; i += 2) {
        if (std::string(argv[i]) == "--exe") exeName = argv[i + 1];
        else if (std::string(argv[i]) == "--max-instructions")
            maxInstructions = std::strtoull(argv[i + 1], nullptr, 10);
    }
    const std::map<std::string, std::string> files = indexFolder(folder);

    // Same address-space policy as the phone: the guest lives above 4 GiB, so
    // 32-bit truncation bugs show up here too. Block the low hint address that
    // rottr_guest_reserve tries first.
    mmap(reinterpret_cast<void*>(0x10000000ULL), 1ULL << 30, PROT_NONE,
         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    // Reserve a window big enough for the 58 MB EXE, the DLLs, heaps and stacks.
    rottr_guest_mem* memory = rottr_guest_reserve(ROTTR_GUEST_DEFAULT_RANGE_SIZE);
    if (memory == nullptr) {
        std::fprintf(stderr, "cannot reserve guest address space (need ~16 GiB of virtual space; "
                             "check `ulimit -v` and vm.overcommit_memory)\n");
        return 3;
    }
    rottr_guest_bind_process_mem(memory);
    rottr::ensureHostModulesRegistered();

    rottr::PeModuleRegistry registry(memory);
    registry.setFileOpener([&](const std::string& name, std::vector<uint8_t>& bytes) {
        const auto found = files.find(lower(name));
        return found != files.end() && slurp(found->second, bytes);
    });
    std::string error;
    rottr::PeImage* mainImage = registry.loadModule(exeName, &error);
    if (mainImage == nullptr) {
        std::printf("BOOT_FAIL cannot_map_exe: %s\n", error.c_str());
        return 4;
    }
    std::printf("mapped %s base=%s entry=%s modules=%zu\n", exeName.c_str(),
                hex(mainImage->base()).c_str(), hex(mainImage->entryPoint()).c_str(),
                registry.moduleCount());

    const size_t page = ROTTR_GUEST_PAGE_SIZE;
    auto region = [&](size_t size) -> uint64_t {
        size = (size + page - 1) & ~(page - 1);
        void* p = rottr_guest_reserve_region(memory, nullptr, size);
        if (p == nullptr || rottr_guest_commit_pages(memory, reinterpret_cast<uintptr_t>(p), size) != 0)
            return 0;
        return reinterpret_cast<uintptr_t>(p);
    };
    constexpr size_t kStack = 1U << 20U;
    const size_t tlsSlots = std::max<size_t>(1, registry.moduleCount());
    const uint64_t stack = region(kStack), teb = region(ROTTR_GUEST_TEB_SIZE), peb = region(page),
                   tls = region(tlsSlots * 8), params = region(page), imagePath = region(page),
                   curDir = region(page), cmdW = region(page), cmdA = region(page),
                   env = region(page), stub = region(page);
    const size_t loaderCapacity = registry.pebLoaderDataCapacity();
    const uint64_t loader = loaderCapacity ? region(loaderCapacity) : 0;
    uint64_t kuser = 0;
    if (void* fixed = rottr_guest_reserve_region(memory, reinterpret_cast<void*>(0x7FFE0000ULL), page)) {
        if (rottr_guest_commit_pages(memory, reinterpret_cast<uintptr_t>(fixed), page) == 0)
            kuser = reinterpret_cast<uintptr_t>(fixed);
    }
    if (kuser == 0) kuser = region(page);
    if (!stack || !teb || !peb || !tls || !params || !imagePath || !curDir || !cmdW || !cmdA ||
        !env || !stub || (loaderCapacity && !loader) || !kuser) {
        std::printf("BOOT_FAIL guest_process_setup_failed: could not allocate guest regions (stack=%d teb=%d peb=%d tls=%d params=%d loader=%d kuser=%d)\n",
                    stack != 0, teb != 0, peb != 0, tls != 0, params != 0, loader != 0, kuser != 0);
        return 5;
    }

    rottr_guest_write(memory, teb + 0x30, &teb, 8);
    rottr_guest_write(memory, teb + 0x58, &tls, 8);
    rottr_guest_write(memory, teb + 0x60, &peb, 8);
    std::vector<uint64_t> tlsBlocks;
    if (!registry.initializeThreadTLS(tls, tlsSlots, tlsBlocks)) {
        std::printf("BOOT_FAIL guest_process_setup_failed: static TLS\n");
        return 5;
    }

    const std::u16string curDirText =
        u"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Rise of the Tomb Raider";
    const std::u16string imageText = curDirText + u"\\ROTTR.exe";
    const std::u16string cmdText = u"\"ROTTR.exe\"";
    auto writeWide = [&](uint64_t at, const std::u16string& text, bool dbl) {
        std::vector<uint16_t> units(text.begin(), text.end());
        units.push_back(0);
        if (dbl) units.push_back(0);
        return rottr_guest_write(memory, at, units.data(), units.size() * 2) == 0;
    };
    auto writeUs = [&](uint64_t at, uint64_t buffer, const std::u16string& text) {
        struct { uint16_t len, max; uint32_t pad; uint64_t buf; } us{};
        us.len = static_cast<uint16_t>(text.size() * 2);
        us.max = static_cast<uint16_t>(us.len + 2);
        us.buf = buffer;
        return rottr_guest_write(memory, at, &us, sizeof(us)) == 0;
    };
    std::string cmdAnsi = "\"ROTTR.exe\"";
    const uint32_t pMax = static_cast<uint32_t>(page), pLen = 0x100, pFlags = 1;
    const uint64_t imageBase = mainImage->base();
    const uint64_t heap = rottr::guestProcessHeapHandle();
    const bool ok = writeWide(imagePath, imageText, false) && writeWide(curDir, curDirText, false) &&
        writeWide(cmdW, cmdText, false) && writeWide(env, u"", true) &&
        rottr_guest_write(memory, cmdA, cmdAnsi.c_str(), cmdAnsi.size() + 1) == 0 &&
        rottr_guest_write(memory, params, &pMax, 4) == 0 &&
        rottr_guest_write(memory, params + 4, &pLen, 4) == 0 &&
        rottr_guest_write(memory, params + 8, &pFlags, 4) == 0 &&
        writeUs(params + 0x38, curDir, curDirText) && writeUs(params + 0x60, imagePath, imageText) &&
        writeUs(params + 0x70, cmdW, cmdText) &&
        rottr_guest_write(memory, params + 0x80, &env, 8) == 0 &&
        rottr_guest_write(memory, peb + 0x10, &imageBase, 8) == 0 &&
        registry.initializePebLoaderData(peb, loader, loaderCapacity) &&
        rottr_guest_write(memory, peb + 0x20, &params, 8) == 0 &&
        rottr_guest_write(memory, peb + 0x30, &heap, 8) == 0 &&
        rottr::initializeGuestPebOsVersion(peb) &&
        rottr::initializeGuestTeb(teb, stack + kStack, stack, tls, peb,
                                  static_cast<uint32_t>(getpid()), rottr::guestMainThreadId());
    if (!ok) {
        std::printf("BOOT_FAIL guest_process_setup_failed: process parameters\n");
        return 5;
    }
    {
        std::vector<uint8_t> shared(rottr::kuser_shared::kPageSize, 0);
        rottr::kuserSharedDataInit(shared.data(), shared.size());
        rottr_guest_write(memory, kuser, shared.data(), shared.size());
        if (kuser == rottr::kuser_shared::kBaseAddress)
            rottr::setKuserSharedDataPage(kuser, shared.size());
    }
    rottr::setGuestModuleRegistry(&registry);
    rottr::setGuestProcessEnvironment(peb, teb);
    rottr::setGuestProcessCommandLine(cmdA, cmdW);

    // RtlUserThreadStart stub: call entry(PEB), then ExitProcess(result).
    const uint64_t exitProcess = rottr::resolveHostExport("kernel32.dll", "ExitProcess", 0, false);
    uint8_t code[40] = {0x48, 0x89, 0xC8, 0x48, 0x89, 0xD1, 0x48, 0x83, 0xEC, 0x28, 0xFF, 0xD0,
                        0x48, 0x83, 0xC4, 0x28, 0x48, 0x89, 0xC1, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,
                        0x48, 0x83, 0xEC, 0x28, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xF4};
    std::memcpy(code + 21, &exitProcess, 8);
    if (exitProcess == 0 || rottr_guest_write(memory, stub, code, sizeof(code)) != 0 ||
        rottr_guest_protect_pages(memory, static_cast<uintptr_t>(stub), page,
                                  ROTTR_MEM_READ | ROTTR_MEM_EXEC) != 0) {
        std::printf("BOOT_FAIL guest_process_setup_failed: thread start stub\n");
        return 5;
    }

    rottr_cpu cpu{};
    rottr_cpu_reset(&cpu, stub, stack + kStack - 8);
    cpu.gpr[1] = mainImage->entryPoint();
    cpu.gpr[2] = peb;
    cpu.gsBase = teb;
    rottr::X64GuestMemory guest{reinterpret_cast<uintptr_t>(rottr_guest_base(memory)),
                                static_cast<uint8_t*>(rottr_guest_base(memory)),
                                ROTTR_GUEST_DEFAULT_RANGE_SIZE, true, true, memory};
    rottr::resetExitRequest();
    rottr::resetGuestInstructionCount();

    auto describe = [&](uint64_t rip) {
        for (const char* name : {"rottr.exe", "bink2w64.dll", "steam_api64.dll", "ucrtbase.dll",
                                 "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll",
                                 "eossdk-win64-shipping.dll", "openvr_api.dll", "stream_engine.dll"}) {
            if (const rottr::PeImage* m = registry.findModule(name))
                if (rip >= m->base() && rip < m->base() + m->imageSize())
                    return std::string(name) + "!" + hex(rip - m->base());
        }
        return std::string("unmapped!") + hex(rip);
    };
    auto printTail = [&]() {
        std::printf("rip=%s (%s) instructions=%llu\n", hex(cpu.rip).c_str(), describe(cpu.rip).c_str(),
                    static_cast<unsigned long long>(rottr::totalGuestInstructionsExecuted()));
        std::printf("recent guest RIPs (oldest first):\n");
        for (uint64_t rip : rottr::recentGuestRips()) std::printf("  %s\n", describe(rip).c_str());
        std::printf("last API calls:\n");
        for (const auto& call : rottr::recentApiCalls(24))
            std::printf("  %s!%s -> 0x%llx (a0=0x%llx a1=0x%llx a2=0x%llx a3=0x%llx)\n",
                        call.module.c_str(), call.function.c_str(),
                        static_cast<unsigned long long>(call.result),
                        static_cast<unsigned long long>(call.arguments[0]),
                        static_cast<unsigned long long>(call.arguments[1]),
                        static_cast<unsigned long long>(call.arguments[2]),
                        static_cast<unsigned long long>(call.arguments[3]));
    };

    if (!registry.callEntryPoints(cpu, guest)) {
        std::printf("BOOT_FAIL dll_entry_point_failed: %s\n", registry.failedModuleName().c_str());
        rottr::X64StopReason reason = rottr::X64StopReason::InvalidCpuState;
        uint64_t rip = 0, fault = 0;
        if (rottr::lastX64StopReason(reason, rip, fault))
            std::printf("stop reason: %s rip=%s fault=%s\n", rottr::describeX64StopReason(reason),
                        describe(rip).c_str(), hex(fault).c_str());
        printTail();
        return 6;
    }
    std::printf("all DllMain entry points completed\n");

    const rottr::X64RunResult result = rottr::runX64Backend(cpu, guest, maxInstructions);
    if (rottr::isExitRequested())
        std::printf("guest exited: code=%u (0x%x)\n", rottr::getExitCode(), rottr::getExitCode());
    std::printf("STOP %s: %s\n", rottr::describeX64StopReason(result.reason), result.detail.c_str());
    printTail();
    return rottr::isExitRequested() && rottr::getExitCode() == 0 ? 0 : 7;
}
