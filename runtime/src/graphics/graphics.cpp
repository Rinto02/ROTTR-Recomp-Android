// graphics.cpp
// Host-side frame bookkeeping for the Android renderer.
//
// The live swap-chain and Present path belongs to the diagnostic
// VulkanRenderer (src/vk/vulkan_renderer.cpp) and, for the game, to DXVK. This
// file used to keep a second swapchain that no code ever initialised: its
// "Present" submitted empty command buffers and reported frames nobody
// rendered. That duplicate is gone. What remains is what the JNI path really
// reads: the frame statistics behind the UI and the benchmark report, the
// adapter description, and the requested frame pacing.

#include "graphics/graphics_types.h"
#include "rottr/boot_report.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
#include <android/log.h>
#define ROTTR_GFX_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "ROTTR-Graphics", __VA_ARGS__)
#define ROTTR_GFX_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "ROTTR-Graphics", __VA_ARGS__)
#else
#define ROTTR_GFX_LOGE(...) fprintf(stderr, __VA_ARGS__)
#define ROTTR_GFX_LOGI(...) fprintf(stdout, __VA_ARGS__)
#endif

namespace {

struct PerfStats {
    uint64_t frameCount = 0;
    double currentFPS = 0.0;
    double avgFrameTimeMs = 0.0;
    double minFrameTimeMs = 0.0;
    double maxFrameTimeMs = 0.0;
    double totalFrameTimeMs = 0.0;
    double windowFrameTimeMs = 0.0;
    uint64_t windowFrameCount = 0;
};

struct GraphicsState {
    bool initialized = false;
    uint32_t targetFPS = 60;
    double frameTimeMs = 1000.0 / 60.0;
    bool enableFramePacing = true;
    uint32_t requestedWidth = 0;
    uint32_t requestedHeight = 0;
    PerfStats perfStats;
    std::mutex stateMutex;
};

GraphicsState g_state;

}  // namespace

// Records one frame that the live renderer really presented. The duration is
// the time from acquire to Present, so the average FPS is computed from measured
// frame work rather than from the wall clock of a test harness.
extern "C" void graphics_record_presented_frame(double frame_ms) {
    if (frame_ms < 0.0) frame_ms = 0.0;

    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    PerfStats& stats = g_state.perfStats;
    ++stats.frameCount;
    stats.totalFrameTimeMs += frame_ms;
    if (stats.frameCount == 1 || frame_ms < stats.minFrameTimeMs)
        stats.minFrameTimeMs = frame_ms;
    if (frame_ms > stats.maxFrameTimeMs) stats.maxFrameTimeMs = frame_ms;
    stats.avgFrameTimeMs = stats.totalFrameTimeMs / static_cast<double>(stats.frameCount);

    // One-second window, measured with the presented frames themselves.
    ++stats.windowFrameCount;
    stats.windowFrameTimeMs += frame_ms;
    if (stats.windowFrameTimeMs >= 1000.0) {
        stats.currentFPS = static_cast<double>(stats.windowFrameCount) * 1000.0 /
                           stats.windowFrameTimeMs;
        stats.windowFrameCount = 0;
        stats.windowFrameTimeMs = 0.0;
    }
}

extern "C" void graphics_reset_frame_stats(void) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.perfStats = PerfStats();
}

// Initialize the frame-pacing state (called once at startup).
extern "C" bool graphics_init(int width, int height, HWND hwnd) {
    (void)hwnd;
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.initialized = true;
    g_state.requestedWidth = width > 0 ? static_cast<uint32_t>(width) : 0;
    g_state.requestedHeight = height > 0 ? static_cast<uint32_t>(height) : 0;
    g_state.frameTimeMs = 1000.0 / g_state.targetFPS;
    g_state.perfStats = PerfStats();
    return true;
}

// The Android shell presents through VulkanRenderer, never through this entry
// point. Report that instead of pretending a frame was shown.
extern "C" bool graphics_present(void) {
    static bool warned = false;
    if (!warned) {
        warned = true;
        ROTTR_GFX_LOGE("graphics_present is not the Android Present path; "
                       "VulkanRenderer/DXVK present the frame\n");
    }
    return false;
}

// Records a window size change reported by the platform shell. The live
// renderer reads the surface's own extent, so this only feeds the report.
extern "C" void graphics_on_resize(uint32_t width, uint32_t height) {
    char message[128];
    std::snprintf(message, sizeof(message),
                  "DXVK load probe: graphics resize notification %ux%u", width, height);
    rottr::logBootReport(message);
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.requestedWidth = width;
    g_state.requestedHeight = height;
}

extern "C" void graphics_shutdown(void) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.initialized = false;
    g_state.targetFPS = 60;
    g_state.frameTimeMs = 1000.0 / 60.0;
    g_state.enableFramePacing = true;
    g_state.requestedWidth = 0;
    g_state.requestedHeight = 0;
    g_state.perfStats = PerfStats();
}

// Render a video frame from YUV data (stub: not connected yet).
extern "C" bool graphics_render_frame(const VideoSample& sample) {
    (void)sample;
    return false;
}

// Get the current back buffer texture handle (no swapchain in this module).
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

// Phase 6: Performance monitoring API. Returns the measured values even before
// graphics_init, because the renderer records frames as soon as it starts.
extern "C" void graphics_get_perf_stats(double* out_fps, double* out_avg_frame_ms,
                                        double* out_min_frame_ms,
                                        double* out_max_frame_ms) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    const PerfStats& stats = g_state.perfStats;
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
