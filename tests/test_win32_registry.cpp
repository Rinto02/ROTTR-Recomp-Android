// Roadmap step 41: Implement registry and user-folder APIs.
// Pass: values persist after restart. The test writes in the parent process,
// then execs a fresh child process that reads the value back from disk.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

extern "C" {
namespace rottr {
uint64_t host_RegOpenKeyExA(uint64_t hkey, uint64_t subKey, uint64_t options,
                            uint64_t sam, uint64_t result, uint64_t, uint64_t,
                            uint64_t);
uint64_t host_RegCreateKeyExA(uint64_t hkey, uint64_t subKey, uint64_t reserved,
                              uint64_t classPtr, uint64_t options, uint64_t sam,
                              uint64_t sa, uint64_t result, uint64_t disposition);
uint64_t host_RegSetValueExA(uint64_t hkey, uint64_t valueName, uint64_t reserved,
                             uint64_t type, uint64_t data, uint64_t dataSize,
                             uint64_t, uint64_t);
uint64_t host_RegQueryValueExA(uint64_t hkey, uint64_t valueName, uint64_t reserved,
                               uint64_t type, uint64_t data, uint64_t size,
                               uint64_t, uint64_t);
uint64_t host_RegCloseKey(uint64_t hkey, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_RegDeleteValueA(uint64_t hkey, uint64_t valueName, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_RegEnumKeyExA(uint64_t hkey, uint64_t index, uint64_t name,
                            uint64_t nameLen, uint64_t reserved, uint64_t classPtr,
                            uint64_t classLen, uint64_t time);
uint64_t host_RegEnumValueA(uint64_t hkey, uint64_t index, uint64_t name,
                            uint64_t nameLen, uint64_t reserved, uint64_t type,
                            uint64_t data, uint64_t dataSize);
uint64_t host_RegFlushKey(uint64_t hkey, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t);
uint64_t host_GetEnvironmentVariableA(uint64_t name, uint64_t buffer, uint64_t size,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t);
uint64_t host_SHGetFolderPathA(uint64_t hwnd, uint64_t csidl, uint64_t token,
                               uint64_t flags, uint64_t path, uint64_t, uint64_t,
                               uint64_t);
uint64_t host_GetCurrentDirectoryA(uint64_t length, uint64_t buffer,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
uint64_t host_GetCurrentDirectoryW(uint64_t length, uint64_t buffer,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
}  // namespace rottr
}

namespace {

constexpr uint64_t kHkeyCurrentUser = 0x80000001ULL;
constexpr uint64_t kHkeyLocalMachine = 0x80000002ULL;
constexpr uint32_t kRegSz = 1;
constexpr uint32_t kRegDword = 4;
constexpr uint32_t kSuccess = 0;
constexpr uint32_t kFileNotFound = 2;
constexpr uint32_t kMoreData = 234;
constexpr uint32_t kNoMoreItems = 259;

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

bool querySeedString(uint64_t root, const char* keyPath,
                      const char* valueName, std::string& value) {
    uint64_t key = 0;
    if (rottr::host_RegOpenKeyExA(root, reinterpret_cast<uint64_t>(keyPath),
                                  0, 0, reinterpret_cast<uint64_t>(&key),
                                  0, 0, 0) != kSuccess)
        return false;
    uint32_t type = 0;
    uint32_t size = 0;
    if (rottr::host_RegQueryValueExA(
                key, reinterpret_cast<uint64_t>(valueName), 0,
                reinterpret_cast<uint64_t>(&type), 0,
                reinterpret_cast<uint64_t>(&size), 0, 0) != kSuccess ||
        type != kRegSz || size == 0) {
        rottr::host_RegCloseKey(key, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    std::vector<char> data(size);
    const bool read = rottr::host_RegQueryValueExA(
            key, reinterpret_cast<uint64_t>(valueName), 0,
            reinterpret_cast<uint64_t>(&type),
            reinterpret_cast<uint64_t>(data.data()),
            reinterpret_cast<uint64_t>(&size), 0, 0) == kSuccess;
    rottr::host_RegCloseKey(key, 0, 0, 0, 0, 0, 0, 0);
    if (!read || type != kRegSz || data.back() != '\0') return false;
    value.assign(data.data());
    return true;
}

bool querySeedDword(uint64_t root, const char* keyPath,
                    const char* valueName, uint32_t expected) {
    uint64_t key = 0;
    if (rottr::host_RegOpenKeyExA(root, reinterpret_cast<uint64_t>(keyPath),
                                  0, 0, reinterpret_cast<uint64_t>(&key),
                                  0, 0, 0) != kSuccess)
        return false;
    uint32_t type = 0;
    uint32_t size = sizeof(uint32_t);
    uint32_t value = 0;
    const bool read = rottr::host_RegQueryValueExA(
            key, reinterpret_cast<uint64_t>(valueName), 0,
            reinterpret_cast<uint64_t>(&type),
            reinterpret_cast<uint64_t>(&value),
            reinterpret_cast<uint64_t>(&size), 0, 0) == kSuccess;
    rottr::host_RegCloseKey(key, 0, 0, 0, 0, 0, 0, 0);
    return read && type == kRegDword && size == sizeof(value) &&
           value == expected;
}

bool checkSeededValues(const char* expectedMachineGuid) {
    std::string value;
    if (!querySeedString(kHkeyCurrentUser, "Software\\Valve\\Steam",
                         "SteamPath", value) ||
        value != "C:\\Program Files (x86)\\Steam")
        return false;
    if (!querySeedString(kHkeyCurrentUser, "Software\\Valve\\Steam",
                         "SteamExe", value) ||
        value != "C:\\Program Files (x86)\\Steam\\steam.exe")
        return false;
    if (!querySeedString(kHkeyLocalMachine,
                         "SOFTWARE\\Microsoft\\Cryptography",
                         "MachineGuid", value) ||
        value.size() != 36 || value[8] != '-' || value[13] != '-' ||
        value[18] != '-' || value[23] != '-' ||
        (expectedMachineGuid != nullptr && value != expectedMachineGuid))
        return false;
    if (!querySeedString(kHkeyLocalMachine,
                         "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                         "ProcessorNameString", value) ||
        value != "ROTTR Recomp x86-64 Virtual CPU")
        return false;
    if (!querySeedString(kHkeyLocalMachine,
                         "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                         "VendorIdentifier", value) ||
        value != "ROTTR-RECOMP")
        return false;
    if (!querySeedDword(kHkeyLocalMachine,
                        "SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x64",
                        "Installed", 1U))
        return false;
    return true;
}

bool checkVirtualCurrentDirectory() {
    const char expected[] =
            "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Rise of the Tomb Raider";
    char ansi[256] = {};
    const uint64_t ansiLength = rottr::host_GetCurrentDirectoryA(
            sizeof(ansi), reinterpret_cast<uint64_t>(ansi), 0, 0, 0, 0, 0, 0);
    if (ansiLength != std::strlen(expected) || std::strcmp(ansi, expected) != 0)
        return false;
    char smallAnsi[4] = {};
    if (rottr::host_GetCurrentDirectoryA(
                sizeof(smallAnsi), reinterpret_cast<uint64_t>(smallAnsi),
                0, 0, 0, 0, 0, 0) != std::strlen(expected) + 1U)
        return false;

    uint16_t wide[256] = {};
    const uint64_t wideLength = rottr::host_GetCurrentDirectoryW(
            sizeof(wide) / sizeof(wide[0]),
            reinterpret_cast<uint64_t>(wide), 0, 0, 0, 0, 0, 0);
    if (wideLength != std::strlen(expected) || wide[wideLength] != 0)
        return false;
    for (size_t i = 0; i < wideLength; ++i) {
        if (wide[i] != static_cast<uint8_t>(expected[i])) return false;
    }
    uint16_t smallWide[4] = {};
    return rottr::host_GetCurrentDirectoryW(
            4, reinterpret_cast<uint64_t>(smallWide), 0, 0, 0, 0, 0, 0) ==
            std::strlen(expected) + 1U;
}

int child(const char* path, bool expectDeleted,
          const char* expectedMachineGuid) {
    setenv("ROTTR_REGISTRY_FILE", path, 1);
    if (!checkSeededValues(expectedMachineGuid)) return 20;
    uint64_t key = 0;
    if (rottr::host_RegOpenKeyExA(kHkeyCurrentUser,
                                  reinterpret_cast<uint64_t>("Software\\ROTTR"),
                                  0, 0, reinterpret_cast<uint64_t>(&key), 0, 0,
                                  0) != kSuccess)
        return 10;
    uint32_t value = 0;
    uint32_t size = sizeof(value);
    uint32_t type = 0;
    if (rottr::host_RegQueryValueExA(key, reinterpret_cast<uint64_t>("Answer"), 0,
                                     reinterpret_cast<uint64_t>(&type),
                                     reinterpret_cast<uint64_t>(&value),
                                     reinterpret_cast<uint64_t>(&size), 0,
                                     0) != kSuccess)
        return 11;
    if (type != kRegDword || value != 0x12345678U) return 12;
    char name[32] = {};
    size = sizeof(name);
    const uint64_t nameStatus = rottr::host_RegQueryValueExA(
        key, reinterpret_cast<uint64_t>("Name"), 0,
        reinterpret_cast<uint64_t>(&type), reinterpret_cast<uint64_t>(name),
        reinterpret_cast<uint64_t>(&size), 0, 0);
    if (expectDeleted) {
        if (nameStatus != kFileNotFound) return 15;
    } else {
        if (nameStatus != kSuccess) return 13;
        if (type != kRegSz || std::strcmp(name, "Lara") != 0) return 14;
        rottr::host_RegDeleteValueA(key, reinterpret_cast<uint64_t>("Name"), 0, 0,
                                    0, 0, 0, 0);
    }
    rottr::host_RegCloseKey(key, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}

bool runChild(const char* executable, const char* mode, const char* path,
              const char* expectedMachineGuid) {
    const pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        char* const args[] = {const_cast<char*>(executable),
                              const_cast<char*>(mode),
                              const_cast<char*>(path),
                              const_cast<char*>(expectedMachineGuid), nullptr};
        execv(executable, args);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return false;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "  %s child exit status: %d\n", mode,
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--child") == 0) {
        return child(argv[2], false, argv[3]);
    }
    if (argc == 4 && std::strcmp(argv[1], "--check-deleted") == 0) {
        return child(argv[2], true, argv[3]);
    }

    // /tmp does not exist in Termux; ROTTR_TEST_TMP points at a writable dir.
    const char* tmpDir = std::getenv("ROTTR_TEST_TMP");
    char path[512] = {};
    std::snprintf(path, sizeof(path), "%s/rottr_step41_%ld.bin",
                  tmpDir ? tmpDir : "/tmp", static_cast<long>(getpid()));
    std::remove(path);
    setenv("ROTTR_REGISTRY_FILE", path, 1);

    uint64_t key = 0;
    uint32_t disposition = 0;
    uint64_t status = rottr::host_RegCreateKeyExA(
        kHkeyCurrentUser, reinterpret_cast<uint64_t>("Software\\ROTTR"), 0, 0, 0,
        0, 0, reinterpret_cast<uint64_t>(&key),
        reinterpret_cast<uint64_t>(&disposition));
    if (!expect(status == kSuccess && key != 0, "RegCreateKeyExA must create key"))
        return 1;
    if (!expect(disposition == 1, "new key must report REG_CREATED_NEW_KEY"))
        return 1;

    uint32_t answer = 0x12345678U;
    if (!expect(rottr::host_RegSetValueExA(
                    key, reinterpret_cast<uint64_t>("Answer"), 0, kRegDword,
                    reinterpret_cast<uint64_t>(&answer), sizeof(answer), 0, 0) ==
                    kSuccess,
                "RegSetValueExA(REG_DWORD) must succeed"))
        return 1;
    const char* lara = "Lara";
    if (!expect(rottr::host_RegSetValueExA(
                    key, reinterpret_cast<uint64_t>("Name"), 0, kRegSz,
                    reinterpret_cast<uint64_t>(lara), std::strlen(lara) + 1, 0,
                    0) == kSuccess,
                "RegSetValueExA(REG_SZ) must succeed"))
        return 1;

    // ---- Read back in this process ----
    uint32_t value = 0;
    uint32_t size = sizeof(value);
    uint32_t type = 0;
    if (!expect(rottr::host_RegQueryValueExA(
                    key, reinterpret_cast<uint64_t>("Answer"), 0,
                    reinterpret_cast<uint64_t>(&type),
                    reinterpret_cast<uint64_t>(&value),
                    reinterpret_cast<uint64_t>(&size), 0, 0) == kSuccess &&
                    type == kRegDword && value == 0x12345678U,
                "RegQueryValueExA must return the stored DWORD"))
        return 1;

    // Missing value reports ERROR_FILE_NOT_FOUND, never fake success.
    if (!expect(rottr::host_RegQueryValueExA(
                    key, reinterpret_cast<uint64_t>("Missing"), 0, 0, 0, 0, 0,
                    0) == kFileNotFound,
                "missing value must return ERROR_FILE_NOT_FOUND"))
        return 1;

    // Too-small buffer reports ERROR_MORE_DATA and the required size.
    char tiny[4] = {};
    size = sizeof(tiny);
    if (!expect(rottr::host_RegQueryValueExA(
                    key, reinterpret_cast<uint64_t>("Name"), 0, 0,
                    reinterpret_cast<uint64_t>(tiny),
                    reinterpret_cast<uint64_t>(&size), 0, 0) == kMoreData &&
                    size >= 5,
                "small buffer must return ERROR_MORE_DATA with required size"))
        return 1;

    // ---- Enumeration ----
    char valueName[64] = {};
    uint32_t valueNameLength = sizeof(valueName);
    if (!expect(rottr::host_RegEnumValueA(
                    key, 0, reinterpret_cast<uint64_t>(valueName),
                    reinterpret_cast<uint64_t>(&valueNameLength), 0, 0, 0, 0) ==
                    kSuccess &&
                    std::strcmp(valueName, "Answer") == 0,
                "RegEnumValueA must enumerate values in order"))
        return 1;
    valueNameLength = sizeof(valueName);
    if (!expect(rottr::host_RegEnumValueA(
                    key, 2, reinterpret_cast<uint64_t>(valueName),
                    reinterpret_cast<uint64_t>(&valueNameLength), 0, 0, 0, 0) ==
                    kNoMoreItems,
                "enumeration past the end must return ERROR_NO_MORE_ITEMS"))
        return 1;

    uint64_t software = 0;
    if (!expect(rottr::host_RegOpenKeyExA(
                    kHkeyCurrentUser, reinterpret_cast<uint64_t>("Software"), 0,
                    0, reinterpret_cast<uint64_t>(&software), 0, 0, 0) ==
                    kSuccess,
                "RegOpenKeyExA must open Software"))
        return 1;
    char childName[64] = {};
    uint32_t childLength = sizeof(childName);
    if (!expect(rottr::host_RegEnumKeyExA(
                    software, 0, reinterpret_cast<uint64_t>(childName),
                    reinterpret_cast<uint64_t>(&childLength), 0, 0, 0, 0) ==
                    kSuccess &&
                    std::strcmp(childName, "rottr") == 0,
                "RegEnumKeyExA must list the child key"))
        return 1;
    rottr::host_RegCloseKey(software, 0, 0, 0, 0, 0, 0, 0);

    // ---- Virtual process paths ----
    if (!expect(checkVirtualCurrentDirectory(),
                "GetCurrentDirectoryA/W must return the virtual game directory"))
        return 1;

    // ---- User folders ----
    char profile[512] = {};
    if (!expect(rottr::host_GetEnvironmentVariableA(
                    reinterpret_cast<uint64_t>("USERPROFILE"),
                    reinterpret_cast<uint64_t>(profile), sizeof(profile), 0, 0, 0,
                    0, 0) > 0 &&
                    profile[0] != '\0',
                "GetEnvironmentVariableA(USERPROFILE) must return a path"))
        return 1;
    char appdata[512] = {};
    if (!expect(rottr::host_SHGetFolderPathA(
                    0, 0x1a, 0, 0, reinterpret_cast<uint64_t>(appdata), 0, 0, 0) ==
                    0 &&
                    appdata[0] != '\0',
                "SHGetFolderPathA(CSIDL_APPDATA) must return a path"))
        return 1;

    // Capture the generated identity so child processes can prove it persisted.
    std::string machineGuid;
    if (!expect(querySeedString(
                    kHkeyLocalMachine, "SOFTWARE\\Microsoft\\Cryptography",
                    "MachineGuid", machineGuid),
                "MachineGuid must be seeded before restart"))
        return 1;

    // ---- Persist and restart: a fresh child process reads the values ----
    if (!expect(rottr::host_RegFlushKey(key, 0, 0, 0, 0, 0, 0, 0) == kSuccess,
                "RegFlushKey must succeed"))
        return 1;
    rottr::host_RegCloseKey(key, 0, 0, 0, 0, 0, 0, 0);

    char executable[512] = {};
    if (realpath(argv[0], executable) == nullptr) {
        std::snprintf(executable, sizeof(executable), "%s", argv[0]);
    }
    if (!expect(runChild(executable, "--child", path, machineGuid.c_str()),
                "fresh child process must read the persisted registry values"))
        return 1;
    // A second fresh process must observe the first child's deletion, proving
    // both writes and deletes survive restarts.
    if (!expect(runChild(executable, "--check-deleted", path, machineGuid.c_str()),
                "deletion must persist across the restart"))
        return 1;

    std::remove(path);
    std::puts("OK (registry persists across exec, folders resolve)");
    return 0;
}
