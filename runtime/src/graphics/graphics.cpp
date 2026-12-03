// graphics.cpp
// Host-side graphics state used by the JNI Play path.
// D3D11/DXGI rendering is owned by DXVK (K1.5); this file keeps only the
// frame-pacing, adapter-info and perf-stats state that jni_bridge.cpp reads
// on guest start/stop. The diagnostic Vulkan renderer lives in jni_bridge.cpp
// and is stopped when DXVK owns the surface.
// S36: Swapchain, Present, resize and surface loss handling.

#include "graphics/graphics_types.h"
#include "graphics/vulkan_renderer.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#define ROTTR_GFX_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "ROTTR-Graphics", __VA_ARGS__)
#define ROTTR_GFX_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "ROTTR-Graphics", __VA_ARGS__)
#else
#define ROTTR_GFX_LOGE(...) fprintf(stderr, __VA_ARGS__)
#define ROTTR_GFX_LOGI(...) fprintf(stdout, __VA_ARGS__)
#endif

// Internal state
struct GraphicsState {
    bool initialized = false;
    uint32_t targetFPS = 60;
    double frameTimeMs = 1000.0 / 60.0;
    bool enableFramePacing = true;
    std::chrono::steady_clock::time_point lastFrameTime;

    // S36: Swapchain and presentation state
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue presentQueue = VK_NULL_HANDLE;
    uint32_t imageCount = 0;
    std::vector<VkImage> swapchainImages;
    std::vector<VkImageView> imageViews;
    VkFormat swapchainFormat = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapchainExtent{};
    uint32_t currentFrame = 0;
    std::vector<VkSemaphore> imageAvailableSemaphores;
    std::vector<VkSemaphore> renderFinishedSemaphores;
    std::vector<VkFence> inFlightFences;
    bool swapchainNeedsRecreate = false;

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

// S36: Recreate swapchain (handles resize, surface loss, OUT_OF_DATE)
static bool recreateSwapchain() {
    rottr::logBootReport("DXVK load probe: graphics swapchain recreation started");
    if (!g_state.device || !g_state.surface) {
        ROTTR_GFX_LOGE("Cannot recreate swapchain: device or surface not set");
        return false;
    }

    vkDeviceWaitIdle(g_state.device);

    // Clean up old swapchain resources
    for (auto fence : g_state.inFlightFences) {
        if (fence) vkDestroyFence(g_state.device, fence, nullptr);
    }
    for (auto sem : g_state.imageAvailableSemaphores) {
        if (sem) vkDestroySemaphore(g_state.device, sem, nullptr);
    }
    for (auto sem : g_state.renderFinishedSemaphores) {
        if (sem) vkDestroySemaphore(g_state.device, sem, nullptr);
    }
    for (auto view : g_state.imageViews) {
        if (view) vkDestroyImageView(g_state.device, view, nullptr);
    }
    if (g_state.swapchain) {
        vkDestroySwapchainKHR(g_state.device, g_state.swapchain, nullptr);
        g_state.swapchain = VK_NULL_HANDLE;
    }
    g_state.imageViews.clear();
    g_state.swapchainImages.clear();
    g_state.imageAvailableSemaphores.clear();
    g_state.renderFinishedSemaphores.clear();
    g_state.inFlightFences.clear();

    // Get surface capabilities
    VkSurfaceCapabilitiesKHR capabilities;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
        g_state.physicalDevice, g_state.surface, &capabilities);

    // Choose swapchain extent
    VkExtent2D extent = capabilities.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = 1280;
        extent.height = 720;
    }
    extent.width = std::max(capabilities.minImageExtent.width,
                            std::min(capabilities.maxImageExtent.width, extent.width));
    extent.height = std::max(capabilities.minImageExtent.height,
                             std::min(capabilities.maxImageExtent.height, extent.height));

    g_state.swapchainExtent = extent;

    // Choose image count
    uint32_t imageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) {
        imageCount = capabilities.maxImageCount;
    }
    g_state.imageCount = imageCount;

    // Create swapchain
    VkSwapchainCreateInfoKHR createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    createInfo.surface = g_state.surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = g_state.swapchainFormat;
    createInfo.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    createInfo.preTransform = capabilities.currentTransform;
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    createInfo.presentMode = VK_PRESENT_MODE_FIFO_KHR;  // VSync
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = VK_NULL_HANDLE;

    VkResult result = vkCreateSwapchainKHR(g_state.device, &createInfo, nullptr, &g_state.swapchain);
    if (result != VK_SUCCESS) {
        ROTTR_GFX_LOGE("Failed to create swapchain: %d", result);
        return false;
    }

    // Get swapchain images
    vkGetSwapchainImagesKHR(g_state.device, g_state.swapchain, &g_state.imageCount, nullptr);
    g_state.swapchainImages.resize(g_state.imageCount);
    vkGetSwapchainImagesKHR(g_state.device, g_state.swapchain, &g_state.imageCount, g_state.swapchainImages.data());

    // Create image views
    g_state.imageViews.resize(g_state.imageCount);
    for (size_t i = 0; i < g_state.imageCount; ++i) {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = g_state.swapchainImages[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = g_state.swapchainFormat;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;

        if (vkCreateImageView(g_state.device, &viewInfo, nullptr, &g_state.imageViews[i]) != VK_SUCCESS) {
            ROTTR_GFX_LOGE("Failed to create image view %zu", i);
            return false;
        }
    }

    // Create synchronization objects
    g_state.imageAvailableSemaphores.resize(g_state.imageCount);
    g_state.renderFinishedSemaphores.resize(g_state.imageCount);
    g_state.inFlightFences.resize(g_state.imageCount);

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (size_t i = 0; i < g_state.imageCount; ++i) {
        if (vkCreateSemaphore(g_state.device, &semInfo, nullptr, &g_state.imageAvailableSemaphores[i]) != VK_SUCCESS ||
            vkCreateSemaphore(g_state.device, &semInfo, nullptr, &g_state.renderFinishedSemaphores[i]) != VK_SUCCESS ||
            vkCreateFence(g_state.device, &fenceInfo, nullptr, &g_state.inFlightFences[i]) != VK_SUCCESS) {
            ROTTR_GFX_LOGE("Failed to create synchronization objects for frame %zu", i);
            return false;
        }
    }

    g_state.swapchainNeedsRecreate = false;
    g_state.currentFrame = 0;
    ROTTR_GFX_LOGI("Swapchain recreated successfully: %ux%u, %u images",
                   extent.width, extent.height, g_state.imageCount);
    rottr::logBootReport("DXVK load probe: graphics swapchain recreation SUCCEEDED");
    return true;
}

// Initialize graphics subsystem (stub: DXVK owns the real device/swapchain).
extern "C" bool graphics_init(int width, int height, HWND hwnd) {
    (void)width; (void)height; (void)hwnd;
    g_state.initialized = true;
    g_state.frameTimeMs = 1000.0 / g_state.targetFPS;
    g_state.lastFrameTime = std::chrono::steady_clock::now();
    g_state.perfStats.lastFPSUpdate = std::chrono::steady_clock::now();
    return true;
}

// S36: Initialize swapchain with Vulkan device/surface (called from Vulkan renderer)
extern "C" bool graphics_init_swapchain(VkPhysicalDevice physicalDevice, VkDevice device,
                                        VkQueue presentQueue, VkSurfaceKHR surface,
                                        uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);

    g_state.physicalDevice = physicalDevice;
    g_state.device = device;
    g_state.presentQueue = presentQueue;
    g_state.surface = surface;

    // Choose swapchain format
    g_state.swapchainFormat = VK_FORMAT_B8G8R8A8_UNORM;

    if (!recreateSwapchain()) {
        ROTTR_GFX_LOGE("Failed to initialize swapchain");
        return false;
    }

    g_state.initialized = true;
    g_state.frameTimeMs = 1000.0 / g_state.targetFPS;
    g_state.lastFrameTime = std::chrono::steady_clock::now();
    g_state.perfStats.lastFPSUpdate = std::chrono::steady_clock::now();

    ROTTR_GFX_LOGI("Swapchain initialized: %ux%u", width, height);
    return true;
}

// S36: Present the first game frame
// Creates/recreates swapchain, handles Present, resize, and surface loss
extern "C" bool graphics_present(void) {
    if (!g_state.initialized) return false;

    std::lock_guard<std::mutex> lock(g_state.stateMutex);

    // If swapchain needs recreation, recreate it
    if (g_state.swapchainNeedsRecreate) {
        if (!recreateSwapchain()) {
            ROTTR_GFX_LOGE("Failed to recreate swapchain");
            return false;
        }
    }

    // Wait for the fence of the current frame
    VkFence fence = g_state.inFlightFences[g_state.currentFrame];
    vkWaitForFences(g_state.device, 1, &fence, VK_TRUE, UINT64_MAX);
    vkResetFences(g_state.device, 1, &fence);

    // Acquire next image
    uint32_t imageIndex;
    VkResult result = vkAcquireNextImageKHR(
        g_state.device,
        g_state.swapchain,
        UINT64_MAX,
        g_state.imageAvailableSemaphores[g_state.currentFrame],
        VK_NULL_HANDLE,
        &imageIndex
    );

    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        rottr::logBootReport("DXVK load probe: vkAcquireNextImageKHR OUT_OF_DATE/SUBOPTIMAL");
        g_state.swapchainNeedsRecreate = true;
        return recreateSwapchain();
    } else if (result != VK_SUCCESS) {
        ROTTR_GFX_LOGE("Failed to acquire swapchain image: %d", result);
        return false;
    }
    rottr::logBootReport("DXVK load probe: vkAcquireNextImageKHR SUCCEEDED");

    // Submit render command (in real implementation, this would be the DXVK render commands)
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;

    VkSemaphore waitSemaphores[] = {g_state.imageAvailableSemaphores[g_state.currentFrame]};
    VkPipelineStageFlags waitStages[] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    submitInfo.waitSemaphoreCount = 1;
    submitInfo.pWaitSemaphores = waitSemaphores;
    submitInfo.pWaitDstStageMask = waitStages;
    submitInfo.commandBufferCount = 0;
    submitInfo.pCommandBuffers = nullptr;

    VkSemaphore signalSemaphores[] = {g_state.renderFinishedSemaphores[g_state.currentFrame]};
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = signalSemaphores;

    VkResult submitResult = vkQueueSubmit(g_state.presentQueue, 1, &submitInfo,
                                          g_state.inFlightFences[g_state.currentFrame]);
    if (submitResult != VK_SUCCESS) {
        ROTTR_GFX_LOGE("Failed to submit draw command: %d", submitResult);
        return false;
    }

    // Present
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = signalSemaphores;
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &g_state.swapchain;
    presentInfo.pImageIndices = &imageIndex;

    result = vkQueuePresentKHR(g_state.presentQueue, &presentInfo);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        rottr::logBootReport("DXVK load probe: vkQueuePresentKHR OUT_OF_DATE/SUBOPTIMAL");
        g_state.swapchainNeedsRecreate = true;
    } else if (result != VK_SUCCESS) {
        ROTTR_GFX_LOGE("Failed to present: %d", result);
        return false;
    }
    rottr::logBootReport("DXVK load probe: vkQueuePresentKHR SUCCEEDED");

    // Update performance stats
    auto& stats = g_state.perfStats;
    stats.frameCount++;
    auto now = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double, std::milli>(now - stats.lastFPSUpdate).count();
    if (elapsed >= 1000.0) {
        stats.currentFPS = stats.framesSinceUpdate * 1000.0 / elapsed;
        stats.lastFPSUpdate = now;
        stats.framesSinceUpdate = 0;
    }
    stats.framesSinceUpdate++;

    // Frame pacing
    if (g_state.enableFramePacing) {
        auto frameEnd = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double, std::milli>(frameEnd - g_state.lastFrameTime).count();
        double targetFrameTime = g_state.frameTimeMs;

        if (elapsed < targetFrameTime) {
            double sleepTime = targetFrameTime - elapsed;
            if (sleepTime > 2.0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(sleepTime - 1)));
            }
            while (std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - g_state.lastFrameTime).count() < targetFrameTime) {
                // busy wait
            }
        }
        g_state.lastFrameTime = std::chrono::steady_clock::now();
    }

    g_state.currentFrame = (g_state.currentFrame + 1) % g_state.imageCount;
    return true;
}

// Handle surface resize (called when window size changes)
extern "C" void graphics_on_resize(uint32_t width, uint32_t height) {
    if (!g_state.initialized) return;

    std::lock_guard<std::mutex> lock(g_state.stateMutex);
    g_state.swapchainNeedsRecreate = true;
    ROTTR_GFX_LOGI("Swapchain marked for recreate: %ux%u", width, height);
    char message[128];
    std::snprintf(message, sizeof(message),
                  "DXVK load probe: graphics resize event %ux%u", width, height);
    rottr::logBootReport(message);
}

// Shutdown graphics subsystem.
extern "C" void graphics_shutdown(void) {
    std::lock_guard<std::mutex> lock(g_state.stateMutex);

    // Clean up swapchain resources
    for (auto fence : g_state.inFlightFences) {
        if (fence) vkDestroyFence(g_state.device, fence, nullptr);
    }
    for (auto sem : g_state.imageAvailableSemaphores) {
        if (sem) vkDestroySemaphore(g_state.device, sem, nullptr);
    }
    for (auto sem : g_state.renderFinishedSemaphores) {
        if (sem) vkDestroySemaphore(g_state.device, sem, nullptr);
    }
    for (auto view : g_state.imageViews) {
        if (view) vkDestroyImageView(g_state.device, view, nullptr);
    }
    if (g_state.swapchain) {
        vkDestroySwapchainKHR(g_state.device, g_state.swapchain, nullptr);
        g_state.swapchain = VK_NULL_HANDLE;
    }
    g_state.imageViews.clear();
    g_state.swapchainImages.clear();
    g_state.imageAvailableSemaphores.clear();
    g_state.renderFinishedSemaphores.clear();
    g_state.inFlightFences.clear();

    g_state.initialized = false;
    g_state.targetFPS = 60;
    g_state.frameTimeMs = 1000.0 / 60.0;
    g_state.enableFramePacing = true;
    g_state.lastFrameTime = std::chrono::steady_clock::time_point();
    g_state.perfStats = GraphicsState::PerfStats();

    g_state.physicalDevice = VK_NULL_HANDLE;
    g_state.device = VK_NULL_HANDLE;
    g_state.presentQueue = VK_NULL_HANDLE;
    g_state.surface = VK_NULL_HANDLE;
    g_state.swapchain = VK_NULL_HANDLE;
    g_state.currentFrame = 0;
    g_state.swapchainNeedsRecreate = false;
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
