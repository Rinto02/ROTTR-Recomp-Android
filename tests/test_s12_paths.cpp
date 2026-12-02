#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "rottr/x64_runtime.h"
#include "rottr/saf_fs.h"

extern "C" uint64_t host_CreateFileA(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_ReadFile(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_WriteFile(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_CloseHandle(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_FindFirstFileA(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_FindNextFileA(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_FindClose(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint32_t rottr_GetLastError(void);

namespace {
bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

bool writeGuestFile(const std::string& path, const std::string& contents) {
    uint64_t handle = host_CreateFileA(reinterpret_cast<uint64_t>(path.c_str()),
                                       0x40000000ULL, 0, 0, 2, 0x80, 0, 0);
    if (handle == static_cast<uint64_t>(-1)) return false;
    uint64_t written = 0;
    const bool ok = host_WriteFile(handle,
            reinterpret_cast<uint64_t>(contents.data()), contents.size(),
            reinterpret_cast<uint64_t>(&written), 0, 0, 0, 0) != 0 &&
            written == contents.size();
    host_CloseHandle(handle, 0, 0, 0, 0, 0, 0, 0);
    return ok;
}

std::string readGuestFile(const std::string& path) {
    uint64_t handle = host_CreateFileA(reinterpret_cast<uint64_t>(path.c_str()),
                                       0x80000000ULL, 0, 0, 3, 0x80, 0, 0);
    if (handle == static_cast<uint64_t>(-1)) return {};
    char buffer[128] = {0};
    uint64_t read = 0;
    host_ReadFile(handle, reinterpret_cast<uint64_t>(buffer), sizeof(buffer) - 1,
                  reinterpret_cast<uint64_t>(&read), 0, 0, 0, 0);
    host_CloseHandle(handle, 0, 0, 0, 0, 0, 0, 0);
    return std::string(buffer, static_cast<size_t>(read));
}
}  // namespace

int main() {
    const char* base = std::getenv("ROTTR_TEST_TMP");
    if (!base) base = "/tmp/rottr_saves";
    const std::string saveDir = std::string(base) + "/s12";
    const std::string gameDir = saveDir + "/game";
    std::filesystem::remove_all(saveDir);
    std::filesystem::create_directories(saveDir + "/Documents");
    std::filesystem::create_directories(gameDir);
    {
        std::ofstream ofs(gameDir + "/readonly.bin");
        ofs << "abc";
    }

    setenv("ROTTR_SAVE_DIR", saveDir.c_str(), 1);
    setenv("ROTTR_OVERLAY_DIR", (saveDir + "/overlay").c_str(), 1);
    rottr::saf_set_save_root(saveDir);
    rottr::saf_set_virtual_game_root(gameDir);

    const std::string documentsFile = "C:\\Users\\Player\\Documents\\s12test.txt";
    if (!expect(writeGuestFile(documentsFile, "hello s12"),
                "CreateFileA CREATE_ALWAYS + WriteFile under Documents must work"))
        return 1;
    if (!expect(std::filesystem::exists(saveDir + "/Documents/s12test.txt"),
                "Documents file must persist in the app save directory"))
        return 1;
    if (!expect(readGuestFile(documentsFile) == "hello s12",
                "reopened Documents file must contain the written bytes"))
        return 1;

    if (!expect(rottr::saf_write_file(documentsFile, "writer", 6),
                "registered SAF writer must create a file"))
        return 1;
    {
        std::ifstream in(saveDir + "/Documents/s12test.txt");
        std::string contents((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
        if (!expect(contents == "writer", "SAF writer must persist its bytes"))
            return 1;
    }

    uint8_t findData[320] = {0};
    uint64_t findHandle = host_FindFirstFileA(
            reinterpret_cast<uint64_t>("C:\\Users\\Player\\Documents"),
            reinterpret_cast<uint64_t>(findData), 0, 0, 0, 0, 0, 0);
    bool found = false;
    if (findHandle != static_cast<uint64_t>(-1)) {
        if (std::strstr(reinterpret_cast<char*>(findData + 36), "s12test.txt"))
            found = true;
        while (host_FindNextFileA(findHandle, reinterpret_cast<uint64_t>(findData),
                                  0, 0, 0, 0, 0, 0)) {
            if (std::strstr(reinterpret_cast<char*>(findData + 36), "s12test.txt"))
                found = true;
        }
        host_FindClose(findHandle, 0, 0, 0, 0, 0, 0, 0);
    }
    if (!expect(found, "Documents listing must include s12test.txt"))
        return 1;

    const std::string readonlyPath = gameDir + "/readonly.bin";
    if (!expect(readGuestFile(readonlyPath) == "abc",
                "game file must still be readable through the game root"))
        return 1;
    const std::string gameWritePath = gameDir + "/saved/overlay.dat";
    if (!expect(writeGuestFile(gameWritePath, "overlay"),
                "writing a game path must succeed through the overlay"))
        return 1;
    if (!expect(!std::filesystem::exists(gameDir + "/saved/overlay.dat"),
                "nothing may be written into the read-only game folder"))
        return 1;
    if (!expect(std::filesystem::exists(saveDir + "/overlay/saved/overlay.dat"),
                "game write must land in the save overlay"))
        return 1;
    if (!expect(readGuestFile(gameWritePath) == "overlay",
                "overlay file must be readable through the guest path"))
        return 1;

    std::puts("OK");
    return 0;
}
