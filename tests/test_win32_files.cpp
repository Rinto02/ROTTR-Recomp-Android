// Roadmap step 34: Implement files and paths.
// Pass: case-insensitive open, seek past 4 GB and directory listing work.
#include "rottr/x64_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <vector>

extern "C" {
namespace rottr {
uint64_t host_CreateFileA(uint64_t namePtr, uint64_t access,
                          uint64_t share, uint64_t sa,
                          uint64_t disp, uint64_t flags,
                          uint64_t templateFile, uint64_t);
uint64_t host_ReadFile(uint64_t handle, uint64_t buffer,
                       uint64_t bytesToRead, uint64_t bytesRead,
                       uint64_t overlapped, uint64_t, uint64_t, uint64_t);
uint64_t host_WriteFile(uint64_t handle, uint64_t buffer,
                        uint64_t bytesToWrite, uint64_t bytesWritten,
                        uint64_t overlapped, uint64_t, uint64_t, uint64_t);
uint64_t host_CloseHandle(uint64_t handle, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t);
uint64_t host_SetFilePointer(uint64_t handle, uint64_t distance,
                             uint64_t high, uint64_t method,
                             uint64_t, uint64_t, uint64_t,
                             uint64_t);
uint64_t host_GetFileType(uint64_t handle, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_SetEndOfFile(uint64_t handle, uint64_t, uint64_t, uint64_t,
                           uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_GetFileSize(uint64_t handle, uint64_t highSizePtr,
                          uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t);
uint64_t host_GetFileSizeEx(uint64_t handle, uint64_t sizePtr,
                            uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t);
uint64_t host_FlushFileBuffers(uint64_t handle, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_SetFilePointerEx(uint64_t handle, uint64_t distance,
                               uint64_t newPositionPtr, uint64_t method,
                               uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_DeleteFileA(uint64_t path, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t host_FindFirstFileA(uint64_t pathPtr, uint64_t findDataPtr,
                             uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t);
uint64_t host_FindNextFileA(uint64_t handle, uint64_t findDataPtr,
                            uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t);
uint64_t host_FindClose(uint64_t handle, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t);
}  // namespace rottr
}

namespace {
[[maybe_unused]] bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}
}  // namespace

static const size_t kFindDataSize = 310;

// /tmp does not exist in Termux; ROTTR_TEST_TMP points at a writable dir.
static std::string testRoot() {
    const char* env = std::getenv("ROTTR_TEST_TMP");
    return std::string(env ? env : "/tmp") + "/rottr_step34_test";
}

static std::u16string widen(const std::string& ascii) {
    return std::u16string(ascii.begin(), ascii.end());
}

int main() {
    const std::string testDirPath = testRoot();
    const std::string testFileStr = testDirPath + "/HelloWorld.txt";
    const char* testFile = testFileStr.c_str();
    std::error_code directoryError;
    std::filesystem::create_directories(testDirPath, directoryError);
    if (directoryError) {
        std::fprintf(stderr, "cannot create test directory: %s\n",
                     directoryError.message().c_str());
        return 1;
    }

    {
        FILE* f = std::fopen(testFile, "wb");
        if (!f) { std::fprintf(stderr, "cannot create test file\n"); return 1; }
        const char* content = "Hello, ROTTR!";
        std::fwrite(content, 1, std::strlen(content), f);
        std::fclose(f);
    }

    // ---- Test 1: case-insensitive open ----
    const std::string wrongCaseStr = testDirPath + "/helloworld.TXT";
    const char* wrongCase = wrongCaseStr.c_str();
    uint64_t h = rottr::host_CreateFileA(reinterpret_cast<uint64_t>(wrongCase),
                                         0, 0, 0, 0, 0, 0, 0);
    if (!expect(h != static_cast<uint64_t>(-1) && h != 0,
                "case-insensitive open must succeed"))
        return 1;
    if (!expect(rottr::host_GetFileType(h, 0, 0, 0, 0, 0, 0, 0) == 1,
                "disk file handle must report FILE_TYPE_DISK"))
        return 1;

    uint8_t buf[64] = {};
    uint32_t bytesRead = 0;
    uint64_t readResult = rottr::host_ReadFile(h, reinterpret_cast<uint64_t>(buf),
                                               16, reinterpret_cast<uint64_t>(&bytesRead),
                                               0, 0, 0, 0);
    if (!expect(readResult == 1, "ReadFile must return TRUE"))
        return 1;
    if (!expect(bytesRead == 13,
                "ReadFile must report the number of bytes actually read"))
        return 1;
    if (!expect(std::memcmp(buf, "Hello, ROTTR!", 14) == 0,
                "case-insensitive open must read correct content"))
        return 1;
    bytesRead = UINT32_MAX;
    if (!expect(rottr::host_ReadFile(
                    h, 0, 0, reinterpret_cast<uint64_t>(&bytesRead),
                    0, 0, 0, 0) == 1 && bytesRead == 0,
                "zero-byte ReadFile must succeed and write a zero count"))
        return 1;
    rottr::host_CloseHandle(h, 0, 0, 0, 0, 0, 0, 0);

    // ---- Test 2: seek past 4 GB ----
    uint64_t h2 = rottr::host_CreateFileA(reinterpret_cast<uint64_t>(testFile),
                                          0, 0, 0, 0, 0, 0, 0);
    if (!expect(h2 != static_cast<uint64_t>(-1) && h2 != 0,
                "CreateFileA must succeed for seek test"))
        return 1;
    uint64_t newPos = rottr::host_SetFilePointer(h2, 0, 5, 0, 0, 0, 0, 0);
    if (!expect(newPos != static_cast<uint64_t>(-1),
                "SetFilePointer past 4 GB must succeed"))
        return 1;
    if (!expect(newPos == static_cast<uint64_t>(5ULL << 32),
                "SetFilePointer must return correct 64-bit position"))
        return 1;
    rottr::host_CloseHandle(h2, 0, 0, 0, 0, 0, 0, 0);

    // ---- Test 3: directory listing ----
    const char* testDir = testDirPath.c_str();
    uint8_t findData[kFindDataSize] = {};
    uint64_t findHandle = rottr::host_FindFirstFileA(
        reinterpret_cast<uint64_t>(testDir),
        reinterpret_cast<uint64_t>(findData), 0, 0, 0, 0, 0, 0);
    if (!expect(findHandle != static_cast<uint64_t>(-1) && findHandle != 0,
                "FindFirstFileA must succeed"))
        return 1;

    std::string fileName(reinterpret_cast<const char*>(findData + 36));
    bool foundHelloWorld = fileName.find("HelloWorld") != std::string::npos;
    if (!expect(foundHelloWorld, "directory listing must find HelloWorld.txt")) {
        std::fprintf(stderr, "  found entry: %s\n", fileName.c_str());
        rottr::host_FindClose(findHandle, 0, 0, 0, 0, 0, 0, 0);
        return 1;
    }
    rottr::host_FindClose(findHandle, 0, 0, 0, 0, 0, 0, 0);

    // ---- Test 4: ReadFile at EOF returns FALSE ----
    uint64_t h3 = rottr::host_CreateFileA(reinterpret_cast<uint64_t>(testFile),
                                          0, 0, 0, 0, 0, 0, 0);
    if (!expect(h3 != static_cast<uint64_t>(-1) && h3 != 0,
                "CreateFileA must succeed for EOF test"))
        return 1;
    uint8_t eofBuf[64] = {};
    bytesRead = 0;
    rottr::host_ReadFile(h3, reinterpret_cast<uint64_t>(eofBuf), 64, 0, 0, 0, 0, 0);
    bytesRead = UINT32_MAX;
    uint64_t eofResult2 = rottr::host_ReadFile(h3, reinterpret_cast<uint64_t>(eofBuf),
                                               64, reinterpret_cast<uint64_t>(&bytesRead),
                                               0, 0, 0, 0);
    if (!expect(eofResult2 == 0 && bytesRead == 0,
                "ReadFile at EOF must return FALSE and report zero bytes"))
        return 1;
    rottr::host_CloseHandle(h3, 0, 0, 0, 0, 0, 0, 0);

    // ---- Test 5: writable handle can truncate at its current position ----
    const std::string truncateFileStr = testDirPath + "/Truncate.txt";
    const char* truncateFile = truncateFileStr.c_str();
    {
        FILE* f = std::fopen(truncateFile, "wb");
        if (!f) { std::fprintf(stderr, "cannot create truncate test file\n"); return 1; }
        std::fwrite("123456789", 1, 9, f);
        std::fclose(f);
    }
    constexpr uint64_t kGenericRead = 0x80000000ULL;
    constexpr uint64_t kGenericWrite = 0x40000000ULL;
    uint64_t writable = rottr::host_CreateFileA(
        reinterpret_cast<uint64_t>(truncateFile),
        kGenericRead | kGenericWrite, 0, 0, 3, 0, 0, 0);
    if (!expect(writable != static_cast<uint64_t>(-1) && writable != 0,
                "CreateFileA must open an existing file for read/write"))
        return 1;
    uint32_t highSize = 1;
    if (!expect(rottr::host_GetFileSize(
                    writable, reinterpret_cast<uint64_t>(&highSize),
                    0, 0, 0, 0, 0, 0) == 9 && highSize == 0,
                "GetFileSize must return the low part and write the high part"))
        return 1;
    int64_t fileSize = 0;
    if (!expect(rottr::host_GetFileSizeEx(
                    writable, reinterpret_cast<uint64_t>(&fileSize),
                    0, 0, 0, 0, 0, 0) == 1 && fileSize == 9,
                "GetFileSizeEx must return the full file length"))
        return 1;
    if (!expect(rottr::host_FlushFileBuffers(
                    writable, 0, 0, 0, 0, 0, 0, 0) == 1,
                "FlushFileBuffers must flush a writable disk handle"))
        return 1;
    uint32_t bytesWritten = UINT32_MAX;
    if (!expect(rottr::host_WriteFile(
                    writable, reinterpret_cast<uint64_t>("Z"), 1,
                    reinterpret_cast<uint64_t>(&bytesWritten), 0, 0, 0, 0) == 1 &&
                    bytesWritten == 1,
                "WriteFile must report the number of bytes written"))
        return 1;
    bytesWritten = UINT32_MAX;
    if (!expect(rottr::host_WriteFile(
                    writable, 0, 0, reinterpret_cast<uint64_t>(&bytesWritten),
                    0, 0, 0, 0) == 1 && bytesWritten == 0,
                "zero-byte WriteFile must succeed and write a zero count"))
        return 1;
    int64_t newPosition = -1;
    if (!expect(rottr::host_SetFilePointerEx(
                    writable, 2, reinterpret_cast<uint64_t>(&newPosition),
                    0, 0, 0, 0, 0) == 1 && newPosition == 2,
                "SetFilePointerEx must seek and return the new position"))
        return 1;
    if (!expect(rottr::host_SetFilePointer(writable, 4, 0, 0, 0, 0, 0, 0) == 4,
                "SetFilePointer must position before truncation"))
        return 1;
    if (!expect(rottr::host_SetEndOfFile(writable, 0, 0, 0, 0, 0, 0, 0) == 1,
                "SetEndOfFile must truncate a writable file"))
        return 1;
    rottr::host_CloseHandle(writable, 0, 0, 0, 0, 0, 0, 0);

    struct stat truncateStat{};
    if (!expect(stat(truncateFile, &truncateStat) == 0 && truncateStat.st_size == 4,
                "SetEndOfFile must set the file length to the current position"))
        return 1;

    uint64_t readOnly = rottr::host_CreateFileA(
        reinterpret_cast<uint64_t>(truncateFile), kGenericRead, 0, 0, 3, 0, 0, 0);
    if (!expect(readOnly != static_cast<uint64_t>(-1) && readOnly != 0,
                "CreateFileA must still open read-only handles"))
        return 1;
    if (!expect(rottr::host_SetEndOfFile(readOnly, 0, 0, 0, 0, 0, 0, 0) == 0,
                "SetEndOfFile must reject a read-only handle"))
        return 1;
    if (!expect(rottr::host_FlushFileBuffers(
                    readOnly, 0, 0, 0, 0, 0, 0, 0) == 0,
                "FlushFileBuffers must reject a read-only handle"))
        return 1;
    if (!expect(rottr::host_WriteFile(readOnly, reinterpret_cast<uint64_t>("x"),
                                      1, 0, 0, 0, 0, 0) == 0,
                "WriteFile must reject a read-only handle"))
        return 1;
    rottr::host_CloseHandle(readOnly, 0, 0, 0, 0, 0, 0, 0);

    uint64_t writeOnly = rottr::host_CreateFileA(
        reinterpret_cast<uint64_t>(truncateFile), kGenericWrite, 0, 0, 3, 0, 0, 0);
    if (!expect(writeOnly != static_cast<uint64_t>(-1) && writeOnly != 0,
                "CreateFileA must open an existing file for write"))
        return 1;
    if (!expect(rottr::host_ReadFile(writeOnly, reinterpret_cast<uint64_t>(eofBuf),
                                     1, 0, 0, 0, 0, 0) == 0,
                "ReadFile must reject a write-only handle"))
        return 1;
    rottr::host_CloseHandle(writeOnly, 0, 0, 0, 0, 0, 0, 0);

    uint64_t largeFile = rottr::host_CreateFileA(
        reinterpret_cast<uint64_t>(truncateFile),
        kGenericRead | kGenericWrite, 0, 0, 3, 0, 0, 0);
    if (!expect(largeFile != static_cast<uint64_t>(-1) && largeFile != 0,
                "CreateFileA must reopen the file for large-size testing"))
        return 1;
    constexpr uint64_t kLargeFileSize = 5ULL * 1024 * 1024 * 1024;
    if (!expect(rottr::host_SetFilePointerEx(
                    largeFile, kLargeFileSize, 0, 0, 0, 0, 0, 0) == 1 &&
                    rottr::host_SetEndOfFile(
                        largeFile, 0, 0, 0, 0, 0, 0, 0) == 1,
                "SetFilePointerEx and SetEndOfFile must support offsets above 4 GB"))
        return 1;
    highSize = 0;
    if (!expect(rottr::host_GetFileSize(
                    largeFile, reinterpret_cast<uint64_t>(&highSize),
                    0, 0, 0, 0, 0, 0) == 0x40000000ULL && highSize == 1,
                "GetFileSize must report both halves of a size above 4 GB"))
        return 1;
    fileSize = 0;
    if (!expect(rottr::host_GetFileSizeEx(
                    largeFile, reinterpret_cast<uint64_t>(&fileSize),
                    0, 0, 0, 0, 0, 0) == 1 &&
                    fileSize == static_cast<int64_t>(kLargeFileSize),
                "GetFileSizeEx must preserve sizes above 4 GB"))
        return 1;
    rottr::host_CloseHandle(largeFile, 0, 0, 0, 0, 0, 0, 0);
    std::error_code cleanupError;
    std::filesystem::remove(truncateFile, cleanupError);
    if (!expect(!cleanupError, "large sparse test file must be removable"))
        return 1;

    if (!expect(rottr::host_GetFileType(0, 0, 0, 0, 0, 0, 0, 0) == 0,
                "invalid handles must report FILE_TYPE_UNKNOWN"))
        return 1;

    // ---- Test 6: wide path APIs decode guest UTF-16 paths ----
    std::vector<uint8_t> guestData(0x1000, 0);
    const uint64_t guestBase =
        reinterpret_cast<uint64_t>(guestData.data());
    rottr::X64GuestMemory guestMemory{
        guestBase, guestData.data(), guestData.size(), true, true};
    rottr_cpu guestCpu{};
    guestCpu.gpr[4] = guestBase + 0x800;
    rottr::registerHostModules();
    auto invokeWidePath = [&](const char* api, const std::u16string& path,
                              uint64_t access = 0) {
        constexpr size_t kPathOffset = 0x100;
        std::fill(guestData.begin() + kPathOffset, guestData.begin() + 0x800, 0);
        std::memcpy(guestData.data() + kPathOffset, path.data(),
                    path.size() * sizeof(char16_t));
        guestCpu.gpr[1] = guestBase + kPathOffset;
        guestCpu.gpr[2] = access;
        guestCpu.gpr[9] = 0;
        guestCpu.gpr[10] = 0;
        const uint64_t stackArgs[4] = {3, 0, 0, 0};
        std::memcpy(guestData.data() + 0x828, stackArgs, sizeof(stackArgs));
        const uint64_t proc =
            rottr::resolveHostExport("kernel32.dll", api, 0, false);
        uint64_t result = 0;
        if (proc == 0 ||
            !rottr::callHostProc(proc, guestCpu, guestMemory, result))
            return static_cast<uint64_t>(-1);
        return result;
    };

    const std::string unicodeUtf8Path =
        testDirPath + "/\xCE\xA9Wide.txt";
    const std::u16string unicodeWidePath =
        widen(testDirPath) + u"/\u03A9Wide.txt";
    {
        FILE* f = std::fopen(unicodeUtf8Path.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot create Unicode test file\n"); return 1; }
        std::fclose(f);
    }
    const uint64_t wideFile = invokeWidePath(
        "CreateFileW", unicodeWidePath, kGenericRead);
    if (!expect(wideFile != static_cast<uint64_t>(-1) && wideFile != 0,
                "CreateFileW must open a UTF-16 path"))
        return 1;
    if (!expect(invokeWidePath("GetFileAttributesW", unicodeWidePath) == 0x20,
                "GetFileAttributesW must report file attributes"))
        return 1;
    rottr::host_CloseHandle(wideFile, 0, 0, 0, 0, 0, 0, 0);
    if (!expect(invokeWidePath("DeleteFileW", unicodeWidePath) == 1 &&
                    !std::filesystem::exists(unicodeUtf8Path),
                "DeleteFileW must remove a UTF-16 path"))
        return 1;

    const std::u16string unicodeDirPath =
        widen(testDirPath) + u"/\u03A9Dir";
    const std::string unicodeUtf8Dir =
        testDirPath + "/\xCE\xA9" "Dir";
    if (!expect(invokeWidePath("CreateDirectoryW", unicodeDirPath) == 1 &&
                    std::filesystem::is_directory(unicodeUtf8Dir),
                "CreateDirectoryW must create a UTF-16 path"))
        return 1;
    if (!expect(invokeWidePath("RemoveDirectoryW", unicodeDirPath) == 1 &&
                    !std::filesystem::exists(unicodeUtf8Dir),
                "RemoveDirectoryW must remove an empty UTF-16 directory"))
        return 1;

    const std::string deleteFileStr = testDirPath + "/DeleteA.txt";
    const char* deleteFile = deleteFileStr.c_str();
    {
        FILE* f = std::fopen(deleteFile, "wb");
        if (!f) { std::fprintf(stderr, "cannot create DeleteFileA test file\n"); return 1; }
        std::fclose(f);
    }
    if (!expect(rottr::host_DeleteFileA(
                    reinterpret_cast<uint64_t>(deleteFile),
                    0, 0, 0, 0, 0, 0, 0) == 1 &&
                    !std::filesystem::exists(deleteFile),
                "DeleteFileA must remove an existing file"))
        return 1;

    std::puts("OK");
    return 0;
}
