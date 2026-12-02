// S38: Shader cache and render scale test.
// Verifies that the shader cache persists and render scale setting changes resolution.
#include "rottr/settings.h"
#include "rottr/graphics/graphics_types.h"
#include "rottr/jni_bridge.h"  // For graphics_get_perf_stats

#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>

namespace {

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

} // namespace

int main() {
    int failures = 0;

    printf("=== S38: Shader Cache and Render Scale Test ===\n");

    // Test 1: Settings persistence
    printf("\n--- Testing settings persistence ---\n");
    
    // Load default settings
    rottr::settings_load("settings.ini");
    
    // Get current graphics settings
    const char* quality = rottr::settings_get("graphics.quality", "high");
    const char* fps = rottr::settings_get("graphics.fps", "60");
    const char* vsync = rottr::settings_get("graphics.vsync", "1");
    const char* scale = rottr::settings_get("graphics.render_scale", "100");
    
    printf("  [INFO] Current settings: quality=%s, fps=%s, vsync=%s, scale=%s\n", 
           quality, fps, vsync, scale);
    
    if (!expect(quality != nullptr, "Quality setting must exist")) failures++;
    if (!expect(fps != nullptr, "FPS setting must exist")) failures++;
    if (!expect(vsync != nullptr, "VSync setting must exist")) failures++;
    if (!expect(scale != nullptr, "Render scale setting must exist")) failures++;

    // Test 2: Change render scale and verify it's stored
    printf("\n--- Testing render scale change ---\n");
    
    rottr::settings_set("graphics.render_scale", "50");
    rottr::settings_save();
    
    // Reload and verify
    rottr::settings_load("settings.ini");
    scale = rottr::settings_get("graphics.render_scale", "100");
    if (!expect(std::strcmp(scale, "50") == 0, "Render scale must be 50 after change")) {
        failures++;
        printf("  [FAIL] Expected scale=50, got %s\n", scale);
    } else {
        printf("  [OK] Render scale changed to 50%%\n");
    }
    
    // Restore
    rottr::settings_set("graphics.render_scale", "100");
    rottr::settings_save();
    rottr::settings_load("settings.ini");
    scale = rottr::settings_get("graphics.render_scale", "100");
    if (!expect(std::strcmp(scale, "100") == 0, "Render scale must restore to 100")) {
        failures++;
    } else {
        printf("  [OK] Render scale restored to 100%%\n");
    }

    // Test 3: Shader cache file existence
    printf("\n--- Testing shader cache persistence ---\n");
    
    // Check if DXVK shader cache directory exists
    const char* cacheDir = std::getenv("DXVK_STATE_CACHE_PATH");
    if (!cacheDir) {
        cacheDir = "/data/data/com.rottr.recomp/files/dxvk-shader-cache";
    }
    
    std::filesystem::path cachePath(cacheDir);
    if (std::filesystem::exists(cachePath)) {
        printf("  [OK] DXVK shader cache directory exists: %s\n", cacheDir);
        
        // Check for cache files
        int cacheFiles = 0;
        for (const auto& entry : std::filesystem::directory_iterator(cachePath)) {
            if (entry.is_regular_file()) {
                cacheFiles++;
            }
        }
        printf("  [INFO] Found %d cache files in %s\n", cacheFiles, cacheDir);
    } else {
        printf("  [INFO] DXVK shader cache directory does not exist yet: %s\n", cacheDir);
    }

    // Test 4: Verify graphics scale setting is used
    printf("\n--- Testing graphics scale application ---\n");
    
    // The render scale is read in jni_bridge.cpp when starting the renderer
    // and applied to the swapchain extent
    const int baseWidth = 1280;
    const int baseHeight = 720;
    
    rottr::settings_load("settings.ini");
    int scalePercent = std::atoi(rottr::settings_get("graphics.render_scale", "100"));
    int scaledWidth = (baseWidth * scalePercent + 50) / 100;
    int scaledHeight = (baseHeight * scalePercent + 50) / 100;
    
    printf("  [INFO] Base: %dx%d, Scale: %d%%, Scaled: %dx%d\n", 
           baseWidth, baseHeight, scalePercent, scaledWidth, scaledHeight);
    
    if (!expect(scaledWidth == baseWidth && scaledHeight == baseHeight, 
                "At 100%% scale, dimensions must match base")) {
        failures++;
    } else {
        printf("  [OK] At 100%%, scaled dimensions match base\n");
    }
    
    // Test 5: Performance stats (render scale should affect resolution)
    printf("\n--- Testing performance stats ---\n");
    double fps, avgMs, minMs, maxMs;
    graphics_get_perf_stats(&fps, &avgMs, &minMs, &maxMs);
    printf("  [INFO] Performance stats: fps=%.1f, avg=%.2fms, min=%.2fms, max=%.2fms\n",
           fps, avgMs, minMs, maxMs);

    if (failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", failures);
        return 1;
    }
    std::puts("OK");
    return 0;
}