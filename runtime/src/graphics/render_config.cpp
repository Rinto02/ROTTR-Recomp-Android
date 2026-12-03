// S38: render scale arithmetic and DXVK shader-cache inspection.
#include "rottr/render_config.h"

#include <algorithm>
#include <cstdint>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rottr {
namespace {

constexpr uint32_t kMinPercent = 25;
constexpr uint32_t kMaxPercent = 100;

bool hasCacheSuffix(const std::string& name) {
    static const std::string suffix = ".dxvk-cache";
    return name.size() > suffix.size() &&
           name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

Extent scaledRenderExtent(uint32_t baseWidth, uint32_t baseHeight, uint32_t percent) {
    if (baseWidth == 0 || baseHeight == 0) return {};
    const uint32_t clamped = std::max(kMinPercent, std::min(kMaxPercent, percent));
    Extent extent;
    extent.width = static_cast<uint32_t>(
            (static_cast<uint64_t>(baseWidth) * clamped / 100u) & ~1ull);
    extent.height = static_cast<uint32_t>(
            (static_cast<uint64_t>(baseHeight) * clamped / 100u) & ~1ull);
    if (extent.width < 2) extent.width = 2;
    if (extent.height < 2) extent.height = 2;
    return extent;
}

ShaderCacheStatus inspectShaderCache(const std::string& directory) {
    ShaderCacheStatus status;
    if (directory.empty()) return status;
    DIR* dir = opendir(directory.c_str());
    if (dir == nullptr) return status;
    status.exists = true;
    status.writable = access(directory.c_str(), W_OK | X_OK) == 0;

    while (const dirent* entry = readdir(dir)) {
        const std::string name(entry->d_name);
        if (name == "." || name == ".." || !hasCacheSuffix(name)) continue;
        const std::string path = directory + "/" + name;
        struct stat info {};
        if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) continue;
        ++status.entryCount;
        if (info.st_size > 0)
            status.totalBytes += static_cast<uint64_t>(info.st_size);
    }
    closedir(dir);
    return status;
}

}  // namespace rottr
