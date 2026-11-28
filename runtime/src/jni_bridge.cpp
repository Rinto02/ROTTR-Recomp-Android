// JNI exports for com.rottr.recomp.NativeBridge: owns the Vulkan render thread for the
// Surface supplied by the boot screen. All entry points are called on the UI thread.

#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "rottr/pe_inspect.h"
#include "rottr/x64_runtime.h"
#include "rottr/vulkan_renderer.h"

#define LOG_TAG "ROTTR-Vulkan"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

// Fixed game/render surface target. The Android view can scale this buffer to the display.
constexpr int32_t kRenderWidth = 1280;
constexpr int32_t kRenderHeight = 720;

// These lines reach the ROTTR-logs file through the app's logcat capture.
void log_line(bool isError, const char* message) {
    __android_log_write(isError ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, LOG_TAG, message);
}

ANativeWindow* g_window = nullptr;
std::unique_ptr<rottr::VulkanRenderer> g_renderer;
std::thread g_thread;
std::atomic<bool> g_running{false};
int g_stagesDone = 1;

void render_loop(rottr::VulkanRenderer* renderer) {
    using clock = std::chrono::steady_clock;
    const auto start = clock::now();
    auto lastReport = start;
    LOGI("Vulkan render thread started");
    while (g_running.load()) {
        const auto now = clock::now();
        if (!renderer->drawFrame(std::chrono::duration<float>(now - start).count())) {
            LOGE("rendering stopped after an unrecoverable Vulkan error");
            break;
        }
        if (now - lastReport >= std::chrono::seconds(5)) {
            LOGI("frames presented: %llu", static_cast<unsigned long long>(renderer->presentedFrames()));
            lastReport = now;
        }
    }
    LOGI("Vulkan render thread stopped; frames presented=%llu",
         static_cast<unsigned long long>(renderer->presentedFrames()));
}

void stop_rendering() {
    const bool wasRunning = g_running.load();
    if (wasRunning) LOGI("Stopping Vulkan renderer");
    g_running.store(false);
    if (g_thread.joinable()) g_thread.join();
    g_renderer.reset();  // destroys Vulkan objects before the window is released
    if (g_window != nullptr) {
        ANativeWindow_release(g_window);
        g_window = nullptr;
    }
    if (wasRunning) LOGI("Vulkan renderer stopped");
}

bool start_rendering(ANativeWindow* window) {
    g_window = window;  // takes over the caller's reference
    LOGI("Starting Vulkan renderer: initial window=%dx%d format=%d",
         ANativeWindow_getWidth(window), ANativeWindow_getHeight(window),
         ANativeWindow_getFormat(window));

    // Set the native buffer size before creating the Vulkan Android surface. This keeps
    // swapchain images at 720p instead of allocating full device-resolution buffers.
    const int geometryResult = ANativeWindow_setBuffersGeometry(
            window, kRenderWidth, kRenderHeight, 0);
    if (geometryResult != 0) {
        LOGE("ANativeWindow_setBuffersGeometry(1280x720) failed: %d", geometryResult);
        stop_rendering();
        return false;
    }
    const int32_t bufferWidth = ANativeWindow_getWidth(window);
    const int32_t bufferHeight = ANativeWindow_getHeight(window);
    LOGI("Native render buffer after geometry: %dx%d format=%d (target 1280x720)",
         bufferWidth, bufferHeight, ANativeWindow_getFormat(window));
    // Not fatal: some devices still report the old size at this point.
    if (bufferWidth <= 0 || bufferHeight <= 0) {
        LOGE("invalid native buffer size");
        stop_rendering();
        return false;
    }

    auto renderer = std::make_unique<rottr::VulkanRenderer>(log_line);
    const auto createSurface = [window](VkInstance instance, VkSurfaceKHR* surface) {
        VkAndroidSurfaceCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        info.window = window;
        return vkCreateAndroidSurfaceKHR(instance, &info, nullptr, surface);
    };
    LOGI("Initializing Vulkan instance, Android surface, device and swapchain");
    if (!renderer->init(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME, createSurface,
                        static_cast<uint32_t>(bufferWidth),
                        static_cast<uint32_t>(bufferHeight))) {
        LOGE("Vulkan renderer initialization failed");
        stop_rendering();
        return false;
    }
    renderer->setStagesDone(g_stagesDone);
    g_renderer = std::move(renderer);
    g_running.store(true);
    g_thread = std::thread(render_loop, g_renderer.get());
    LOGI("Vulkan renderer initialized successfully");
    return true;
}

// Reads the whole file behind fd (which stays owned by the caller) and checks its headers.
std::string inspect_fd(int fd, bool& passed) {
    constexpr off_t kMaxBytes = 512 * 1024 * 1024;
    struct stat info{};
    if (fstat(fd, &info) != 0 || info.st_size <= 0 || info.st_size > kMaxBytes) {
        LOGE("PE inspection rejected input: cannot size it, empty, or larger than 512 MiB");
        return "Header check failed: cannot size the file, or it is empty or over 512 MiB\n";
    }
    LOGI("Read-only PE inspection started: %lld bytes",
         static_cast<long long>(info.st_size));
    std::vector<uint8_t> bytes;
    try {
        bytes.resize(static_cast<size_t>(info.st_size));
    } catch (const std::bad_alloc&) {
        return "Header check failed: not enough memory\n";
    }
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = pread(fd, bytes.data() + done, bytes.size() - done, static_cast<off_t>(done));
        if (n <= 0) {
            LOGE("PE inspection read failed at offset %zu", done);
            return "Header check failed: could not read the file\n";
        }
        done += static_cast<size_t>(n);
    }
    const rottr::PeReport report = rottr::inspectPe(bytes.data(), bytes.size());
    passed = report.passed();
    LOGI("Read-only PE inspection completed: %s", passed ? "passed" : "failed");
    return rottr::describePe(report);
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeX64RuntimeStatus(JNIEnv* env, jclass) {
    const std::string status = rottr::describeWindowsX64ExecutionBackend();
    return env->NewStringUTF(status.c_str());
}


// Returns "1\n<report>" if the check passed, otherwise "0\n<report>". Report text is ASCII.
JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeInspectExe(JNIEnv* env, jclass, jint fd) {
    bool passed = false;
    const std::string text = inspect_fd(fd, passed);
    return env->NewStringUTF(((passed ? "1\n" : "0\n") + text).c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetSurface(JNIEnv* env, jclass, jobject surface) {
    if (surface == nullptr) {
        LOGI("nativeSetSurface received null; stopping renderer");
        stop_rendering();
        return JNI_FALSE;
    }
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (window == nullptr) {
        LOGE("ANativeWindow_fromSurface returned null");
        return JNI_FALSE;
    }
    LOGI("nativeSetSurface received window %dx%d format=%d",
         ANativeWindow_getWidth(window), ANativeWindow_getHeight(window),
         ANativeWindow_getFormat(window));
    if (window == g_window && g_renderer != nullptr) {
        ANativeWindow_release(window);  // already rendering to it; size changes are handled there
        return JNI_TRUE;
    }
    stop_rendering();
    return start_rendering(window) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeReleaseSurface(JNIEnv*, jclass) {
    LOGI("nativeReleaseSurface called");
    stop_rendering();
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetStagesDone(JNIEnv*, jclass, jint count) {
    LOGI("Boot stages completed: %d", count);
    g_stagesDone = count;
    if (g_renderer != nullptr) g_renderer->setStagesDone(count);
}

}  // extern "C"
