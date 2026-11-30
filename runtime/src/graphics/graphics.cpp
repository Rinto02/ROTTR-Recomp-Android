// graphics.cpp
// Host-side graphics state used by the JNI Play path.
// D3D11/DXGI rendering is owned by DXVK (K1.5); this file keeps only the
// frame-pacing, adapter-info and perf-stats state that jni_bridge.cpp reads
// on guest start/stop. The diagnostic Vulkan renderer lives in jni_bridge.cpp
// and is stopped when DXVK owns the surface.

#include "graphics/graphics_types.h"
#include <cstdint>
#include <cstring>
#include <chrono>
#include <mutex>
#include <thread>

#if defined(__ANDROID__)
#include <android/log.h>
#define ROTTR_GFX_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "ROTTR-Graphics", __VA_ARGS__)
#define ROTTR_GFX_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "ROTTR-Graphics", __VA_ARGS__)
#endif

// Internal state
struct GraphicsState {
    bool initialized = false;
    uint32_t targetFPS = 60;
    double frameTimeMs = 1000.0 / 60.0;
    bool enableFramePacing = true;
    std::chrono::steady_clock::time_point lastFrameTime;

    struct PerfStats {
        uint64_t frameCount = 0;
        double currentFPS = 0.0;
        double avgFrameTimeMs = 0.0;
        double minFrameTimeMs = 9999.0;
        double maxFrameTimeMs = 0.0;
        std::chrono::steady_clock::time_point lastFPSUpdate;
        uint64_t framesSinceUpdate = 0;
    } perfStats;

    std::mutex stateMutex;
};

static GraphicsState g_state;

// Initialize graphics subsystem (stub: DXVK owns the real device/swapchain).
extern "C" bool graphics_init(int width, int height, HWND hwnd) {
    (void)width; (void)height; (void)hwnd;
    g_state.initialized = true;
    g_state.frameTimeMs = 1000.0 / g_state.targetFPS;
    g_state.lastFrameTime = std::chrono::steady_clock::now();
    g_state.perfStats.lastFPSUpdate = std::chrono::steady_clock::now();
    return true;
}

// Shutdown graphics subsystem.
extern "C" void graphics_shutdown(void) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.initialized = false;
    g_state.targetFPS = 60;
    g_state.frameTimeMs = 1000.0 / 60.0;
    g_state.enableFramePacing = true;
    g_state.lastFrameTime = std::chrono::steady_clock::time_point();
    g_state.perfStats = GraphicsState::PerfStats();
}

// Present the rendered frame to screen (stub: DXVK owns presentation).
extern "C" bool graphics_present(void) {
    if (!g_state.initialized) return false;
    return true;
}

// Render a video frame from YUV data (stub: not connected yet).
extern "C" bool graphics_render_frame(const VideoSample& sample) {
    (void)sample;
    return false;
}

// Get the current back buffer texture handle (no swapchain in this stub).
extern "C" void* graphics_get_back_buffer(void) {
    return nullptr;
}

// Get graphics adapter info.
extern "C" void graphics_get_adapter_info(int& adapter_id, char* name, int max_name_len) {
    adapter_id = 0;
    if (name && max_name_len > 0) {
        const char* adapter_name = "DXVK (D3D11 over Vulkan)";
        std::strncpy(name, adapter_name, max_name_len - 1);
        name[max_name_len - 1] = '\0';
    }
}

// Phase 6: Performance monitoring API.
extern "C" void graphics_get_perf_stats(double* out_fps, double* out_avg_frame_ms,
                                         double* out_min_frame_ms,
                                         double* out_max_frame_ms) {
    if (out_fps) *out_fps = 0.0;
    if (out_avg_frame_ms) *out_avg_frame_ms = 0.0;
    if (out_min_frame_ms) *out_min_frame_ms = 0.0;
    if (out_max_frame_ms) *out_max_frame_ms = 0.0;
    if (!g_state.initialized) return;

    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    auto& stats = g_state.perfStats;
    if (out_fps) *out_fps = stats.currentFPS;
    if (out_avg_frame_ms) *out_avg_frame_ms = stats.avgFrameTimeMs;
    if (out_min_frame_ms) *out_min_frame_ms = stats.minFrameTimeMs;
    if (out_max_frame_ms) *out_max_frame_ms = stats.maxFrameTimeMs;
}

// Phase 6: Set target FPS for frame pacing (30 or 60).
extern "C" void graphics_set_target_fps(uint32_t fps) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    if (fps == 30 || fps == 60) {
        g_state.targetFPS = fps;
        g_state.frameTimeMs = 1000.0 / fps;
    }
}

// Phase 6: Enable/disable frame pacing.
extern "C" void graphics_set_frame_pacing(bool enable) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.enableFramePacing = enable;
}
