// S38: render scale and DXVK shader-cache inspection.
//
// Kept free of Vulkan and JNI so the host test can verify the arithmetic and the
// directory accounting; jni_bridge.cpp supplies the real paths and logs the
// results into the boot report.
#pragma once

#include "rottr/swapchain_policy.h"

#include <cstdint>
#include <string>

namespace rottr {

// Resolution the host renders at for a render-scale percentage. `percent` is
// clamped to 25..100, both dimensions are rounded down to an even number (some
// Android swapchains reject odd extents) and never below 2. A zero base extent
// returns {0, 0}, which callers must treat as "not configured".
Extent scaledRenderExtent(uint32_t baseWidth, uint32_t baseHeight, uint32_t percent);

struct ShaderCacheStatus {
    bool exists = false;
    bool writable = false;
    // DXVK writes one `<name>.dxvk-cache` file per application/device pair.
    uint64_t entryCount = 0;
    uint64_t totalBytes = 0;
};

// Reads the DXVK shader cache directory. Never creates or modifies it.
ShaderCacheStatus inspectShaderCache(const std::string& directory);

}  // namespace rottr
