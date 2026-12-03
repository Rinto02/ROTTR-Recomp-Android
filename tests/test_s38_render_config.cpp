// S38: render scale and DXVK shader-cache accounting.
//
// The boot report claims "render scale N% -> WxH" and "cache entries=N", so this
// test pins the arithmetic and the directory reader that produce those lines.
#include "rottr/render_config.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

bool extentIs(rottr::Extent extent, uint32_t width, uint32_t height) {
    return extent.width == width && extent.height == height;
}

void writeFile(const std::string& path, const std::string& contents) {
    std::ofstream out(path, std::ios::binary);
    out << contents;
}

}  // namespace

int main() {
    // ---- 1. Render scale arithmetic on the 1280x720 render target. ----
    expect(extentIs(rottr::scaledRenderExtent(1280, 720, 100), 1280, 720),
           "100% keeps the 1280x720 render target");
    expect(extentIs(rottr::scaledRenderExtent(1280, 720, 75), 960, 540),
           "75% renders at 960x540");
    expect(extentIs(rottr::scaledRenderExtent(1280, 720, 50), 640, 360),
           "50% renders at 640x360");
    expect(extentIs(rottr::scaledRenderExtent(1280, 720, 25), 320, 180),
           "25% renders at 320x180");

    // ---- 2. Out-of-range values are clamped, not trusted. ----
    expect(extentIs(rottr::scaledRenderExtent(1280, 720, 0), 320, 180),
           "0% clamps to the 25% floor");
    expect(extentIs(rottr::scaledRenderExtent(1280, 720, 1000), 1280, 720),
           "1000% clamps to 100%");

    // ---- 3. Odd results are rounded down to an even extent. ----
    const rottr::Extent odd = rottr::scaledRenderExtent(1279, 721, 75);
    expect(odd.width == 958 && odd.height == 540,
           "75% of 1279x721 rounds down to an even 958x540");
    expect(odd.width % 2 == 0 && odd.height % 2 == 0,
           "a scaled extent is always even");

    // ---- 4. A zero base extent means 'not configured'. ----
    expect(extentIs(rottr::scaledRenderExtent(0, 720, 100), 0, 0),
           "a zero width is reported as not configured");
    expect(extentIs(rottr::scaledRenderExtent(1280, 0, 100), 0, 0),
           "a zero height is reported as not configured");

    // ---- 5. Cache inspection reads real files and ignores everything else. ----
    const char* base = std::getenv("ROTTR_TEST_TMP");
    if (!base) base = "/tmp/rottr_saves";
    const std::string dir = std::string(base) + "/s38/cache";
    std::filesystem::remove_all(std::string(base) + "/s38");
    std::filesystem::create_directories(dir);

    {
        const rottr::ShaderCacheStatus missing =
                rottr::inspectShaderCache(dir + "/does-not-exist");
        expect(!missing.exists, "a missing cache directory is reported as absent");
        expect(missing.entryCount == 0 && missing.totalBytes == 0,
               "a missing cache directory reports no entries");

        const rottr::ShaderCacheStatus empty = rottr::inspectShaderCache(dir);
        expect(empty.exists, "an existing cache directory is reported");
        expect(empty.writable, "an app-private cache directory is writable");
        expect(empty.entryCount == 0 && empty.totalBytes == 0,
               "an empty cache directory reports no entries");

        writeFile(dir + "/rottr.dxvk-cache", "1234567890");
        writeFile(dir + "/dxvk_state.dxvk-cache", "12345");
        writeFile(dir + "/notes.txt", "ignored");
        writeFile(dir + "/tmp.dxvk-cache.part", "ignored");

        const rottr::ShaderCacheStatus filled = rottr::inspectShaderCache(dir);
        expect(filled.exists && filled.writable, "the filled cache stays writable");
        expect(filled.entryCount == 2, "only .dxvk-cache files are counted");
        expect(filled.totalBytes == 15, "cache bytes are summed from the files");

        // Grow the cache: the second reading must see the new bytes, which is
        // what proves the boot-report "after run" line tracks real writes.
        writeFile(dir + "/rottr.dxvk-cache", "12345678901234567890");
        const rottr::ShaderCacheStatus grown = rottr::inspectShaderCache(dir);
        expect(grown.entryCount == 2 && grown.totalBytes == 25,
               "a rewritten cache file changes the reported size");
    }

    std::filesystem::remove_all(std::string(base) + "/s38");
    const rottr::ShaderCacheStatus emptyPath = rottr::inspectShaderCache("");
    expect(!emptyPath.exists, "an empty path is not treated as a cache");

    if (g_failures == 0) std::printf("S38 render config: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
