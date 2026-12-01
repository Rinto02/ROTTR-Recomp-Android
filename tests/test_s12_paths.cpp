#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "rottr/x64_runtime.h"

extern "C" uint64_t host_CreateFileA(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_ReadFile(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_CloseHandle(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_FindFirstFileA(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_FindNextFileA(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint64_t host_FindClose(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
extern "C" uint32_t rottr_GetLastError(void);

namespace {
bool expect(bool c, const char* m) { if (!c) std::fprintf(stderr, "FAIL: %s\n", m); return c; }
}

int main() {
    const char* saveDir = std::getenv("ROTTR_TEST_TMP");
    if (!saveDir) saveDir = "/tmp/rottr_saves";
    setenv("ROTTR_SAVE_DIR", saveDir, 1);
    std::filesystem::create_directories(std::string(saveDir) + "/Documents");
    {
        std::ofstream ofs(std::string(saveDir) + "/Documents/s12test.txt");
        ofs << "hello s12";
    }

    const char* docPath = "C:\\Users\\Player\\Documents\\s12test.txt";
    uint64_t h = host_CreateFileA(reinterpret_cast<uint64_t>(docPath),
        0x80000000ULL, 0, 0, 3, 0x80, 0, 0);
    if (h == (uint64_t)-1) std::fprintf(stderr, "lasterr=%u\n", (unsigned)rottr_GetLastError());
    if (!expect(h != (uint64_t)-1, "CreateFileA under Documents must succeed")) return 1;
    char buf[64] = {0};
    uint64_t readn = 0;
    host_ReadFile(h, reinterpret_cast<uint64_t>(buf), 9, reinterpret_cast<uint64_t>(&readn), 0,0,0,0);
    if (!expect(readn == 9 && std::strcmp(buf, "hello s12") == 0, "content must persist")) return 1;
    host_CloseHandle(h,0,0,0,0,0,0,0);

    uint8_t findData[320] = {0};
    uint64_t fh = host_FindFirstFileA(reinterpret_cast<uint64_t>("C:\\Users\\Player\\Documents"), reinterpret_cast<uint64_t>(findData),0,0,0,0,0,0);
    if (!expect(fh != (uint64_t)-1, "FindFirstFileA under Documents must succeed")) return 1;
    bool found = false;
    if (std::strstr(reinterpret_cast<char*>(findData + 36), "s12test.txt")) found = true;
    while (host_FindNextFileA(fh, reinterpret_cast<uint64_t>(findData),0,0,0,0,0,0)) {
        if (std::strstr(reinterpret_cast<char*>(findData + 36), "s12test.txt")) found = true;
    }
    host_FindClose(fh,0,0,0,0,0,0,0);
    if (!expect(found, "Documents listing must include s12test.txt")) return 1;

    std::puts("OK");
    return 0;
}
