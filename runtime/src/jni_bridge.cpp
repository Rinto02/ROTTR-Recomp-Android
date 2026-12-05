// JNI exports for com.rottr.recomp.NativeBridge: owns the Vulkan render thread for the
// Surface supplied by the boot screen. All entry points are called on the UI thread.

#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "rottr/guest_mem.h"
#include "rottr/boot_report.h"
#include "rottr/fex_probe.h"
#include "rottr/kuser_shared.h"
#include "rottr/census.h"
#include "rottr/import_report.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_runtime.h"
#include "rottr/x64_decode.h"
#include "rottr/x64_bridge.h"
#include "rottr/vulkan_renderer.h"
#include "rottr/saf_fs.h"
#include "rottr/http_bridge.h"
#include "rottr/win32_host.h"
#include "rottr/settings.h"
#include "rottr/render_config.h"
#include "input/input_types.h"
#include "rottr/xinput.h"
#include "graphics/graphics_types.h"
#include "audio/audio_types.h"
#include "video/video_types.h"

#define LOG_TAG "ROTTR-Vulkan"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

// Shared with the Android HTTP bridge in rottr_core.
JavaVM* g_jvm = nullptr;

namespace {

// Fixed game/render surface target. The Android view can scale this buffer to the display.
constexpr int32_t kRenderWidth = 1280;
constexpr int32_t kRenderHeight = 720;

// S38: the extent the host really renders at, after the render-scale setting.
std::atomic<int32_t> g_renderWidth{kRenderWidth};
std::atomic<int32_t> g_renderHeight{kRenderHeight};
// S38: DXVK's own shader cache directory, reported before and after a run.
std::mutex g_shaderCacheMutex;
std::string g_dxvkShaderCachePath;

// S38: records what DXVK's cache directory holds. Comparing this line across
// restarts is what proves the cache survives; the project pipeline cache used by
// VulkanBackend is a different file and is not evidence for DXVK.
void logDxvkShaderCache(const char* when) {
    std::string path;
    {
        std::lock_guard<std::mutex> lock(g_shaderCacheMutex);
        path = g_dxvkShaderCachePath;
    }
    if (path.empty()) {
        rottr::logBootReport("S38: DXVK shader cache path not configured");
        return;
    }
    const rottr::ShaderCacheStatus status = rottr::inspectShaderCache(path);
    char line[224];
    std::snprintf(line, sizeof(line),
                  "S38: DXVK shader cache %s path=%s exists=%d writable=%d entries=%llu bytes=%llu",
                  when, path.c_str(), status.exists ? 1 : 0, status.writable ? 1 : 0,
                  static_cast<unsigned long long>(status.entryCount),
                  static_cast<unsigned long long>(status.totalBytes));
    rottr::logBootReport(line);
}

// These lines reach the ROTTR-logs file through the app's logcat capture.
void log_line(bool isError, const char* message) {
    __android_log_write(isError ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, LOG_TAG, message);
}

ANativeWindow* g_window = nullptr;
std::mutex g_wsiWindowMutex;
std::mutex g_xinputJavaMutex;
jclass g_nativeBridgeClass = nullptr;
jmethodID g_vibrationMethod = nullptr;
// S36: counts replacements of the Android Surface the guest swapchain draws on.
std::atomic<uint32_t> g_wsiWindowGeneration{0};
std::unique_ptr<rottr::VulkanRenderer> g_renderer;
std::thread g_thread;
std::atomic<bool> g_running{false};
std::atomic<bool> g_vulkanReady{false};
std::atomic<uint64_t> g_reportedFrames{0};
std::atomic<bool> g_guestSwapchainActive{false};
std::atomic<uint64_t> g_guestIps{0};
int g_stagesDone = 1;

struct GuestMemoryDeleter {
    void operator()(rottr_guest_mem* memory) const {
        if (memory != nullptr) rottr_guest_release(memory);
    }
};

struct GuestImageState {
    std::unique_ptr<rottr_guest_mem, GuestMemoryDeleter> memory;
    std::unique_ptr<rottr::PeModuleRegistry> modules;
    std::vector<uint64_t> tlsBlocks;
    std::vector<void*> processRegions;

    ~GuestImageState() {
        // Stop the KUSER_SHARED_DATA updater before the page is unmapped.
        rottr::setKuserSharedDataPage(0, 0);
        rottr::resetGuestHeaps();
        rottr::setGuestProcessCommandLine(0, 0);
        rottr::setGuestProcessEnvironment(0, 0);
        if (modules && !tlsBlocks.empty())
            modules->releaseThreadTLS(tlsBlocks);
        modules.reset();
        if (memory) {
            for (void* region : processRegions)
                rottr_guest_release_region(memory.get(), region, 0);
        }
    }
};

struct GuestModuleRegistryScope {
    explicit GuestModuleRegistryScope(rottr::PeModuleRegistry* registry) {
        rottr::setGuestModuleRegistry(registry);
    }

    ~GuestModuleRegistryScope() {
        rottr::setGuestModuleRegistry(nullptr);
    }
};

std::mutex g_guestImageMutex;
std::unique_ptr<GuestImageState> g_guestImage;
uint64_t g_guestImageGeneration = 0;
std::mutex g_guestExecutionMutex;
std::mutex g_guestPauseMutex;
pthread_t g_guestExecutionThread{};
bool g_guestExecutionStarted = false;
bool g_guestExecutionPaused = false;
std::atomic<bool> g_guestUserStopRequested{false};

// SAF opener JNI cache. Resolved on the Java thread in build_saf_index, because
// FindClass from a native worker thread cannot see application classes.
std::mutex g_safJniMutex;
jclass g_safFolderClass = nullptr;     // global ref to GameFolder (openFileDescriptor)
jclass g_gameFolderClass = nullptr;    // global ref to GameFolder (indexTree)
jmethodID g_safOpenMethod = nullptr;   // GameFolder.openFileDescriptor
jobject g_safResolver = nullptr;       // global ref to the ContentResolver

bool stop_guest_execution();
bool start_guest_execution(GuestImageState* state, rottr::PeImage* mainImage,
                           const std::string& logDirectory,
                           const std::u16string& commandLineArguments,
                           std::string& error);

std::string vulkanReportState() {
    rottr::updateBootReportVulkanState(g_vulkanReady.load(),
                                       g_reportedFrames.load());
    return std::string(g_vulkanReady.load() ? "renderer_initialized" :
                                             "renderer_not_initialized") +
           ", presented_frames=" +
           std::to_string(g_reportedFrames.load());
}

void render_loop(rottr::VulkanRenderer* renderer) {
    using clock = std::chrono::steady_clock;
    const auto start = clock::now();
    auto lastReport = start;
    LOGI("Vulkan render thread started");
    bool bootOkLogged = false;
    while (g_running.load()) {
        const auto now = clock::now();
        const auto frameStart = clock::now();
        const uint64_t framesBefore = renderer->presentedFrames();
        if (!renderer->drawFrame(std::chrono::duration<float>(now - start).count())) {
            LOGE("rendering stopped after an unrecoverable Vulkan error");
            LOGE("BOOT_FAIL vulkan_render_error after %llu presented frames",
                 static_cast<unsigned long long>(renderer->presentedFrames()));
            break;
        }
        // S36: feed the measured frame time to the statistics the UI reads, but
        // only for frames that really reached the surface (not skipped ones).
        if (renderer->presentedFrames() != framesBefore)
            graphics_record_presented_frame(
                    std::chrono::duration<double, std::milli>(clock::now() - frameStart).count());
        if (!bootOkLogged && renderer->presentedFrames() > 0) {
            bootOkLogged = true;
            // This is our diagnostic renderer, not the game's swapchain: it
            // proves the host can present, so it is never reported as BOOT_OK.
            LOGI("HOST_RENDER_OK first diagnostic frame presented (frames=%llu)",
                 static_cast<unsigned long long>(renderer->presentedFrames()));
            // R2.2: an explicit, self-contained present probe line. The frame
            // is the one drawFrame() just cleared and handed to the surface;
            // presented_frames in vulkan_state counts it, and this line makes
            // the swapchain path visible in probe_log even when the game has
            // not started yet. It deliberately does not print BOOT_OK.
            const std::string presentProbe =
                    "S33 PRESENT: surface swapchain presented one cleared frame, presented_frames=" +
                    std::to_string(renderer->presentedFrames());
            rottr::logBootReport(presentProbe.c_str());
        }
        if (now - lastReport >= std::chrono::seconds(5)) {
            const uint64_t presented = renderer->presentedFrames();
            g_reportedFrames.store(presented);
            rottr::updateBootReportVulkanState(true, presented);
            LOGI("frames presented: %llu", static_cast<unsigned long long>(presented));
            lastReport = now;
        }
    }
    g_reportedFrames.store(renderer->presentedFrames());
    rottr::updateBootReportVulkanState(g_vulkanReady.load(),
                                       g_reportedFrames.load());
    LOGI("Vulkan render thread stopped; frames presented=%llu",
         static_cast<unsigned long long>(renderer->presentedFrames()));
}

void stop_rendering() {
    const bool wasRunning = g_running.load();
    if (wasRunning) LOGI("Stopping Vulkan renderer");
    g_running.store(false);
    if (g_thread.joinable()) g_thread.join();
    g_vulkanReady.store(false);
    rottr::updateBootReportVulkanState(false, g_reportedFrames.load());
    g_renderer.reset();  // destroys Vulkan objects before the window is released
    {
        std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
        if (g_window != nullptr) {
            ANativeWindow_release(g_window);
            g_window = nullptr;
        }
    }
    if (wasRunning) LOGI("Vulkan renderer stopped");
}

void stop_diagnostic_renderer() {
    const bool wasRunning = g_running.exchange(false);
    if (g_thread.joinable()) g_thread.join();
    g_renderer.reset();
    g_vulkanReady.store(true);  // DXVK now owns the active guest swapchain.
    g_reportedFrames.store(0);
    rottr::updateBootReportVulkanState(true, 0);
    if (wasRunning) LOGI("Diagnostic renderer stopped; DXVK guest swapchain is active");
}

bool start_rendering(ANativeWindow* window) {
    if (setenv("DXVK_HUD", "fps,frametimes,submissions", 0) != 0)
        LOGE("Could not configure DXVK FPS HUD");
    if (setenv("DXVK_WSI_DRIVER", "Android", 1) != 0) {
        LOGE("Could not select DXVK Android WSI driver");
        ANativeWindow_release(window);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
        g_window = window;  // takes over the caller's reference
    }
    LOGI("Starting Vulkan renderer: initial window=%dx%d format=%d",
         ANativeWindow_getWidth(window), ANativeWindow_getHeight(window),
         ANativeWindow_getFormat(window));

    // S38: the render scale decides the buffer extent. DXVK creates its swapchain
    // at the size the Android surface reports here, so scaling this buffer scales
    // the rendered resolution while the view keeps scaling it to the display.
    const int requestedScale = std::atoi(
            rottr::settings_get("graphics.render_scale", "100").c_str());
    const rottr::Extent renderExtent = rottr::scaledRenderExtent(
            static_cast<uint32_t>(kRenderWidth), static_cast<uint32_t>(kRenderHeight),
            requestedScale > 0 ? static_cast<uint32_t>(requestedScale) : 100u);
    if (renderExtent.width == 0 || renderExtent.height == 0) {
        LOGE("invalid render extent for render scale %d%%", requestedScale);
        stop_rendering();
        return false;
    }
    g_renderWidth.store(static_cast<int32_t>(renderExtent.width));
    g_renderHeight.store(static_cast<int32_t>(renderExtent.height));
    {
        char line[96];
        std::snprintf(line, sizeof(line), "S38: render scale %d%% -> %ux%u",
                      requestedScale, renderExtent.width, renderExtent.height);
        rottr::logBootReport(line);
    }
    const int geometryResult = ANativeWindow_setBuffersGeometry(
            window, static_cast<int32_t>(renderExtent.width),
            static_cast<int32_t>(renderExtent.height), 0);
    if (geometryResult != 0) {
        LOGE("ANativeWindow_setBuffersGeometry(%ux%u) failed: %d",
             renderExtent.width, renderExtent.height, geometryResult);
        stop_rendering();
        return false;
    }
    const int32_t bufferWidth = ANativeWindow_getWidth(window);
    const int32_t bufferHeight = ANativeWindow_getHeight(window);
    LOGI("Native render buffer after geometry: %dx%d format=%d (target %ux%u)",
         bufferWidth, bufferHeight, ANativeWindow_getFormat(window),
         renderExtent.width, renderExtent.height);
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
    rottr::logDxvkLoadStart();
    if (!renderer->init(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME, createSurface,
                        static_cast<uint32_t>(bufferWidth),
                        static_cast<uint32_t>(bufferHeight))) {
        LOGE("Vulkan renderer initialization failed");
        rottr::logDxvkRendererInitResult(false);
        stop_rendering();
        return false;
    }
    rottr::logDxvkRendererInitResult(true);
    {
        // S37: record what the phone GPU can do with BC textures. DXVK samples
        // BC directly, so this decides whether the CPU decode path is relevant.
        char line[96];
        std::snprintf(line, sizeof(line), "S37: textureCompressionBC=%d",
                      renderer->textureCompressionBc() ? 1 : 0);
        rottr::logBootReport(line);
    }
    rottr::logDxvkSwapchainCreationStart();
    renderer->setStagesDone(g_stagesDone);
    graphics_reset_frame_stats();
    g_renderer = std::move(renderer);
    g_reportedFrames.store(0);
    g_vulkanReady.store(true);
    rottr::updateBootReportVulkanState(true, 0);
    g_running.store(true);
    g_thread = std::thread(render_loop, g_renderer.get());
    LOGI("Vulkan renderer initialized successfully");
    rottr::logDxvkProbeComplete();
    return true;
}

bool read_fd(int fd, std::vector<uint8_t>& bytes, std::string& error) {
    constexpr off_t kMaxBytes = 512 * 1024 * 1024;
    struct stat info{};
    if (fstat(fd, &info) != 0 || info.st_size <= 0 || info.st_size > kMaxBytes) {
        LOGE("Executable load rejected input: cannot size it, empty, or larger than 512 MiB");
        error = "Cannot size the file, or it is empty or over 512 MiB.";
        return false;
    }
    try {
        bytes.resize(static_cast<size_t>(info.st_size));
    } catch (const std::bad_alloc&) {
        error = "Not enough memory to read the file.";
        return false;
    }
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = pread(fd, bytes.data() + done, bytes.size() - done, static_cast<off_t>(done));
        if (n <= 0) {
            LOGE("Executable read failed at offset %zu", done);
            error = "Could not read the complete file.";
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool read_saf_module(JNIEnv* env, jclass folderClass, jmethodID readMethod,
                     jobject resolver, jobject tree, const std::string& name,
                     std::vector<uint8_t>& bytes, std::string& error) {
    jstring moduleName = env->NewStringUTF(name.c_str());
    if (moduleName == nullptr) {
        error = "Could not allocate a module name for Android storage lookup.";
        return false;
    }
    auto content = static_cast<jbyteArray>(env->CallStaticObjectMethod(
            folderClass, readMethod, resolver, tree, moduleName));
    env->DeleteLocalRef(moduleName);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        error = "Android storage failed while reading dependency " + name + ".";
        return false;
    }
    if (content == nullptr) return false;

    const jsize length = env->GetArrayLength(content);
    if (length <= 0 || static_cast<uint64_t>(length) > (512ULL << 20U)) {
        env->DeleteLocalRef(content);
        error = "Dependency " + name + " is empty or larger than 512 MiB.";
        return false;
    }
    try {
        bytes.resize(static_cast<size_t>(length));
    } catch (const std::bad_alloc&) {
        env->DeleteLocalRef(content);
        error = "Not enough memory to read dependency " + name + ".";
        return false;
    }
    env->GetByteArrayRegion(content, 0, length,
                            reinterpret_cast<jbyte*>(bytes.data()));
    env->DeleteLocalRef(content);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        bytes.clear();
        error = "Android storage could not copy dependency " + name + ".";
        return false;
    }
    return true;
}

void* allocate_guest_region(GuestImageState& state, size_t size) {
    void* region = rottr_guest_reserve_region(state.memory.get(), nullptr, size);
    if (region == nullptr) return nullptr;
    const size_t committed =
            (size + ROTTR_GUEST_PAGE_SIZE - 1U) &
            ~(static_cast<size_t>(ROTTR_GUEST_PAGE_SIZE) - 1U);
    if (rottr_guest_commit_pages(
                state.memory.get(), reinterpret_cast<uintptr_t>(region),
                committed) != 0) {
        rottr_guest_release_region(state.memory.get(), region, 0);
        return nullptr;
    }
    state.processRegions.push_back(region);
    return region;
}

const char* stop_reason_name(rottr::X64StopReason reason) {
    return rottr::describeX64StopReason(reason);
}

std::string hexU64(uint64_t value) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%llx",
                  static_cast<unsigned long long>(value));
    return buf;
}

std::string utf16_to_utf8(const std::u16string& value) {
    std::string result;
    result.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        uint32_t cp = value[i];
        if (cp >= 0xD800U && cp <= 0xDBFFU && i + 1 < value.size() &&
            value[i + 1] >= 0xDC00U && value[i + 1] <= 0xDFFFU) {
            cp = 0x10000U + ((cp - 0xD800U) << 10U) +
                 (static_cast<uint32_t>(value[++i]) - 0xDC00U);
        } else if (cp >= 0xD800U && cp <= 0xDFFFU) {
            cp = 0xFFFDU;
        }
        if (cp <= 0x7FU) result.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FFU) {
            result.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            result.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0xFFFFU) {
            result.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            result.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            result.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            result.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            result.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            result.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            result.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }
    return result;
}

// The x64 executor reports an unimplemented import as "UNIMPL <dll>!<name>
// args=[...]". Reuse that name so the boot report lists the import that was
// actually hit even when the ud2 trap address is outside the module's IAT.
std::string unresolvedImportFromDetail(const std::string& detail) {
    constexpr const char* kMarker = "UNIMPL ";
    const size_t at = detail.find(kMarker);
    if (at == std::string::npos) return std::string();
    const size_t begin = at + std::strlen(kMarker);
    size_t end = detail.find(" args=", begin);
    if (end == std::string::npos) end = detail.find_first_of("\r\n", begin);
    if (end == std::string::npos) end = detail.size();
    if (end <= begin) return std::string();
    return detail.substr(begin, end - begin);
}

std::string attempt_guest_startup(GuestImageState& state,
                                  rottr::PeImage* mainImage,
                                  const std::u16string& commandLineArguments,
                                  rottr::BootReportSession& reportSession,
                                  rottr::BootReportData& reportData) {
    // R2.1: prove the DXVK libraries and D3D11 device path before executing
    // any guest DLL entry point. This is a host diagnostic, not BOOT_OK.
    rottr::logDxvkLoadStart();
    const rottr::DxvkLibraryProbe dxvkLibraries = rottr::probeDxvkLibraries();
    rottr::recordDxvkLibraryProbe(dxvkLibraries);
    if (dxvkLibraries.d3d11EntryResolved) {
        rottr::logDxvkDeviceCreationStart();
        const rottr::DxvkDeviceCreationProbe deviceProbe =
                rottr::probeDxvkDeviceCreation();
        if (deviceProbe.attempted) {
            rottr::logDxvkDeviceCreationResult(
                    deviceProbe.succeeded, deviceProbe.hr);
        } else {
            rottr::logBootReport(
                    ("DXVK D3D11 device probe skipped: " +
                     deviceProbe.detail).c_str());
        }
    } else {
        const std::string reason = dxvkLibraries.d3d11Error.empty()
                ? dxvkLibraries.detail : dxvkLibraries.d3d11Error;
        rottr::logBootReport(
                ("DXVK D3D11 device probe skipped: " + reason).c_str());
    }
    rottr::logDxvkProbeComplete();

    // S32: name the active CPU backend and whether a FEXCore core is present.
    rottr::logFexProbe();

    rottr::settings_load("settings.ini");
    rottr::settings_set("launch.command_line",
                        utf16_to_utf8(commandLineArguments));
    constexpr size_t kStackSize = 1U << 20U;
    constexpr size_t kPageSize = ROTTR_GUEST_PAGE_SIZE;
    const size_t tlsSlotCount =
            std::max<size_t>(1, state.modules->moduleCount());
    const size_t tlsVectorSize = tlsSlotCount * sizeof(uint64_t);

    void* stack = allocate_guest_region(state, kStackSize);
    void* teb = allocate_guest_region(state, ROTTR_GUEST_TEB_SIZE);
    void* peb = allocate_guest_region(state, kPageSize);
    void* tlsVector = allocate_guest_region(state, tlsVectorSize);
    void* processParameters = allocate_guest_region(state, kPageSize);
    void* imagePathWide = allocate_guest_region(state, kPageSize);
    void* currentDirectoryWide = allocate_guest_region(state, kPageSize);
    void* commandLineWide = allocate_guest_region(state, kPageSize);
    void* commandLineAnsiBuffer = allocate_guest_region(state, kPageSize);
    void* environment = allocate_guest_region(state, kPageSize);
    void* threadStartStub = allocate_guest_region(state, kPageSize);
    // K2.2 / S14: KUSER_SHARED_DATA page. Try to place it at the fixed
    // Windows address 0x7FFE0000 so guest code reading that address works.
    void* kuserSharedData = rottr_guest_reserve_region(state.memory.get(),
            reinterpret_cast<void*>(0x7FFE0000ULL), kPageSize);
    if (kuserSharedData != nullptr) {
        const size_t committed = (kPageSize + ROTTR_GUEST_PAGE_SIZE - 1U) &
                ~(static_cast<size_t>(ROTTR_GUEST_PAGE_SIZE) - 1U);
        if (rottr_guest_commit_pages(state.memory.get(),
                reinterpret_cast<uintptr_t>(kuserSharedData), committed) == 0) {
            state.processRegions.push_back(kuserSharedData);
        } else {
            kuserSharedData = nullptr;
        }
    }
    if (kuserSharedData == nullptr) {
        // Fall back to a random address.
        kuserSharedData = allocate_guest_region(state, kPageSize);
    }
    // Reserve the loader-list block with headroom so a DLL loaded later still
    // fits and the lists can be rebuilt in place (S15).
    const size_t loaderDataCapacity = state.modules->pebLoaderDataCapacity();
    void* loaderData = loaderDataCapacity == 0 ? nullptr :
            allocate_guest_region(state, loaderDataCapacity);
    if (stack == nullptr || teb == nullptr || peb == nullptr ||
        tlsVector == nullptr || processParameters == nullptr ||
        imagePathWide == nullptr || currentDirectoryWide == nullptr ||
        commandLineWide == nullptr ||
        commandLineAnsiBuffer == nullptr || environment == nullptr ||
        threadStartStub == nullptr || kuserSharedData == nullptr ||
        loaderData == nullptr) {
        reportData.stopReason = "guest_process_setup_failed";
        reportData.detail =
                "Could not allocate the guest stack, PEB/TEB, TLS vector, or loader data.";
        return "Guest process startup failed: could not allocate stack, PEB/TEB, TLS vector, or loader data.\n";
    }

    const uint64_t tebAddress = reinterpret_cast<uintptr_t>(teb);
    const uint64_t pebAddress = reinterpret_cast<uintptr_t>(peb);
    const uint64_t tlsAddress = reinterpret_cast<uintptr_t>(tlsVector);
    const uint64_t processParametersAddress =
            reinterpret_cast<uintptr_t>(processParameters);
    const uint64_t imagePathAddress = reinterpret_cast<uintptr_t>(imagePathWide);
    const uint64_t currentDirectoryAddress =
            reinterpret_cast<uintptr_t>(currentDirectoryWide);
    const uint64_t commandLineWideAddress =
            reinterpret_cast<uintptr_t>(commandLineWide);
    const uint64_t commandLineAnsiAddress =
            reinterpret_cast<uintptr_t>(commandLineAnsiBuffer);
    const uint64_t environmentAddress = reinterpret_cast<uintptr_t>(environment);
    const uint64_t kuserSharedDataAddress =
            reinterpret_cast<uintptr_t>(kuserSharedData);
    const uint64_t loaderDataAddress = reinterpret_cast<uintptr_t>(loaderData);
    const uint64_t processHeapHandle = rottr::guestProcessHeapHandle();
    if (rottr_guest_write(state.memory.get(), tebAddress + 0x30U,
                          &tebAddress, sizeof(tebAddress)) != 0 ||
        rottr_guest_write(state.memory.get(), tebAddress + 0x58U,
                          &tlsAddress, sizeof(tlsAddress)) != 0 ||
        rottr_guest_write(state.memory.get(), tebAddress + 0x60U,
                          &pebAddress, sizeof(pebAddress)) != 0 ||
        !state.modules->initializeThreadTLS(
                tlsAddress, tlsSlotCount, state.tlsBlocks)) {
        reportData.stopReason = "guest_process_setup_failed";
        reportData.detail = "Could not initialize the guest TEB and static TLS.";
        return "Guest process startup failed: could not initialize TEB and static TLS.\n";
    }
    // Build the x64 RTL_USER_PROCESS_PARAMETERS paths using the same virtual
    // Steam game directory exposed by GetModuleFileName and GetCurrentDirectory.
    struct GuestUnicodeString {
        uint16_t length;
        uint16_t maximumLength;
        uint32_t padding;
        uint64_t buffer;
    };
    static_assert(sizeof(GuestUnicodeString) == 16, "x64 UNICODE_STRING layout");
    const std::u16string currentDirectory =
            u"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Rise of the Tomb Raider";
    const std::u16string imagePath =
            currentDirectory + u"\\ROTTR.exe";
    std::u16string commandLine = u"\"ROTTR.exe\"";
    if (!commandLineArguments.empty()) {
        commandLine.push_back(u' ');
        commandLine += commandLineArguments;
    }
    const std::string commandLineAnsi = utf16_to_utf8(commandLine);
    if (commandLine.size() + 1U > kPageSize / sizeof(uint16_t) ||
        commandLineAnsi.size() + 1U > kPageSize) {
        reportData.stopReason = "command_line_too_long";
        reportData.detail = "Configured command line exceeds the guest process buffer limit.";
        return "Guest process startup failed: configured command line is too long.\n";
    }
    const auto writeWide = [&](uint64_t address, const std::u16string& value,
                               bool doubleTerminated) {
        std::vector<uint16_t> units;
        units.reserve(value.size() + (doubleTerminated ? 2U : 1U));
        for (char16_t character : value)
            units.push_back(static_cast<uint16_t>(character));
        units.push_back(0);
        if (doubleTerminated) units.push_back(0);
        return rottr_guest_write(state.memory.get(), address, units.data(),
                                 units.size() * sizeof(uint16_t)) == 0;
    };
    const auto writeUnicodeString = [&](uint64_t descriptor, uint64_t buffer,
                                        const std::u16string& value) {
        GuestUnicodeString string{};
        string.length = static_cast<uint16_t>(value.size() * sizeof(uint16_t));
        string.maximumLength = static_cast<uint16_t>(
                string.length + sizeof(uint16_t));
        string.buffer = buffer;
        return rottr_guest_write(state.memory.get(), descriptor, &string,
                                 sizeof(string)) == 0;
    };
    constexpr uint32_t kProcessParametersLength = 0x100U;
    const uint32_t parametersMaximumLength = static_cast<uint32_t>(kPageSize);
    const uint32_t parametersLength = kProcessParametersLength;
    const uint32_t parametersFlags = 1U;  // RTL_USER_PROC_PARAMS_NORMALIZED
    const uint64_t imageBase = mainImage->base();
    if (!writeWide(imagePathAddress, imagePath, false) ||
        !writeWide(currentDirectoryAddress, currentDirectory, false) ||
        !writeWide(commandLineWideAddress, commandLine, false) ||
        !writeWide(environmentAddress, u"", true) ||
        rottr_guest_write(state.memory.get(), commandLineAnsiAddress,
                          commandLineAnsi.c_str(), commandLineAnsi.size() + 1U) != 0 ||
        rottr_guest_write(state.memory.get(), processParametersAddress,
                          &parametersMaximumLength,
                          sizeof(parametersMaximumLength)) != 0 ||
        rottr_guest_write(state.memory.get(), processParametersAddress + 4U,
                          &parametersLength, sizeof(parametersLength)) != 0 ||
        rottr_guest_write(state.memory.get(), processParametersAddress + 8U,
                          &parametersFlags, sizeof(parametersFlags)) != 0 ||
        !writeUnicodeString(processParametersAddress + 0x38U,
                            currentDirectoryAddress, currentDirectory) ||
        !writeUnicodeString(processParametersAddress + 0x60U,
                            imagePathAddress, imagePath) ||
        !writeUnicodeString(processParametersAddress + 0x70U,
                            commandLineWideAddress, commandLine) ||
        rottr_guest_write(state.memory.get(), processParametersAddress + 0x80U,
                          &environmentAddress, sizeof(environmentAddress)) != 0 ||
        rottr_guest_write(state.memory.get(), pebAddress + 0x10U,
                          &imageBase, sizeof(imageBase)) != 0 ||
        !state.modules->initializePebLoaderData(
                pebAddress, loaderDataAddress, loaderDataCapacity) ||
        rottr_guest_write(state.memory.get(), pebAddress + 0x20U,
                          &processParametersAddress,
                          sizeof(processParametersAddress)) != 0 ||
        rottr_guest_write(state.memory.get(), pebAddress + 0x30U,
                          &processHeapHandle, sizeof(processHeapHandle)) != 0) {
        reportData.stopReason = "guest_process_setup_failed";
        reportData.detail = "Could not initialize guest process parameters.";
        return "Guest process startup failed: could not initialize process parameters.\n";
    }
    // S15: PEB version fields and the full TEB (stack bounds, Self, ClientId,
    // TLS vector, PEB pointer and LastErrorValue).
    const uint64_t stackBase = reinterpret_cast<uintptr_t>(stack) + kStackSize;
    const uint64_t stackLimit = reinterpret_cast<uintptr_t>(stack);
    if (!rottr::initializeGuestPebOsVersion(pebAddress) ||
        !rottr::initializeGuestTeb(tebAddress, stackBase, stackLimit,
                                   tlsAddress, pebAddress,
                                   static_cast<uint32_t>(getpid()),
                                   rottr::guestMainThreadId())) {
        reportData.stopReason = "guest_process_setup_failed";
        reportData.detail = "Could not initialize guest TEB and PEB fields.";
        return "Guest process startup failed: could not initialize TEB and PEB fields.\n";
    }
    // S14: KUSER_SHARED_DATA, written at the documented Windows 10 x64
    // offsets and kept current by its own updater.
    {
        std::vector<uint8_t> sharedData(rottr::kuser_shared::kPageSize, 0);
        rottr::kuserSharedDataInit(sharedData.data(), sharedData.size());
        if (rottr_guest_write(state.memory.get(), kuserSharedDataAddress,
                              sharedData.data(), sharedData.size()) != 0) {
            reportData.stopReason = "guest_process_setup_failed";
            reportData.detail = "Could not initialize KUSER_SHARED_DATA.";
            return "Guest process startup failed: could not initialize KUSER_SHARED_DATA.\n";
        }
        if (kuserSharedDataAddress == rottr::kuser_shared::kBaseAddress)
            rottr::setKuserSharedDataPage(kuserSharedDataAddress,
                                         sharedData.size());
    }
    // C7: publish the process environment and the guest command-line buffers.
    rottr::setGuestProcessEnvironment(pebAddress, tebAddress);
    rottr::setGuestProcessCommandLine(commandLineAnsiAddress,
                                      commandLineWideAddress);
    // D3: apply graphics options (resolution, quality, frame cap, VSync).
    {
        const std::string quality = rottr::settings_get("graphics.quality", "high");
        const int fps = std::atoi(rottr::settings_get("graphics.fps", "60").c_str());
        const int vsync = std::atoi(rottr::settings_get("graphics.vsync", "1").c_str());
        graphics_set_target_fps(static_cast<uint32_t>(fps > 0 ? fps : 60));
        graphics_set_frame_pacing(vsync != 0);
        reportData.detail = "graphics quality=" + quality;
    }

    const uintptr_t guestBase =
            reinterpret_cast<uintptr_t>(rottr_guest_base(state.memory.get()));
    rottr::X64GuestMemory guest{
            guestBase,
            static_cast<uint8_t*>(rottr_guest_base(state.memory.get())),
            ROTTR_GUEST_DEFAULT_RANGE_SIZE, true, true, state.memory.get()};

    // RtlUserThreadStart receives (entry point, PEB) in RCX/RDX. This small
    // guest stub invokes the EXE entry, then routes its return value to
    // kernel32!ExitProcess instead of returning into an absent caller.
    rottr::ensureHostModulesRegistered();
    const uint64_t exitProcessAddress = rottr::resolveHostExport(
            "kernel32.dll", "ExitProcess", 0, false);
    const uint64_t guestEntryPoint = mainImage->entryPoint();
    uint8_t threadStartCode[40] = {
        0x48, 0x89, 0xC8,             // mov rax, rcx
        0x48, 0x89, 0xD1,             // mov rcx, rdx
        0x48, 0x83, 0xEC, 0x28,       // sub rsp, 0x28
        0xFF, 0xD0,                   // call rax
        0x48, 0x83, 0xC4, 0x28,       // add rsp, 0x28
        0x48, 0x89, 0xC1,             // mov rcx, rax
        0x48, 0xB8,                   // mov rax, ExitProcess
        0, 0, 0, 0, 0, 0, 0, 0,
        0x48, 0x83, 0xEC, 0x28,       // sub rsp, 0x28
        0xFF, 0xD0,                   // call rax
        0x48, 0x83, 0xC4, 0x28,       // add rsp, 0x28
        0xF4                          // hlt if ExitProcess returns
    };
    std::memcpy(threadStartCode + 21U, &exitProcessAddress,
                sizeof(exitProcessAddress));
    const uint64_t threadStartAddress =
            reinterpret_cast<uintptr_t>(threadStartStub);
    if (mainImage->entryRva() == 0 || exitProcessAddress == 0) {
        reportData.stopReason = "guest_process_setup_failed";
        reportData.detail =
                "The EXE entry point or kernel32!ExitProcess export is null.";
        return "Guest process startup failed: null EXE entry point or ExitProcess export.\n";
    }
    if (rottr_guest_write(state.memory.get(), threadStartAddress,
                          threadStartCode, sizeof(threadStartCode)) != 0 ||
        rottr_guest_protect_pages(state.memory.get(),
                                  static_cast<uintptr_t>(threadStartAddress),
                                  kPageSize, ROTTR_MEM_READ | ROTTR_MEM_EXEC) != 0) {
        reportData.stopReason = "guest_process_setup_failed";
        reportData.detail = "Could not prepare the RtlUserThreadStart guest stub.";
        return "Guest process startup failed: could not prepare RtlUserThreadStart.\n";
    }

    rottr_cpu cpu{};
    const uint64_t stackTop =
            reinterpret_cast<uintptr_t>(stack) + kStackSize - sizeof(uint64_t);
    rottr_cpu_reset(&cpu, threadStartAddress, stackTop);
    cpu.gpr[1] = guestEntryPoint;
    cpu.gpr[2] = pebAddress;
    cpu.gsBase = tebAddress;

    rottr::resetExitRequest();
    rottr::resetGuestInstructionCount();
    reportSession.beginGuestExecution(cpu, guest, *state.modules);
    if (!state.modules->callEntryPoints(cpu, guest)) {
        reportSession.endGuestExecution();
        reportData.stopReason = "dll_entry_point_failed";
        rottr::captureFailedDllEntryApiCalls(reportData);
        const std::string failedModule = state.modules->failedModuleName();
        reportData.detail = failedModule.empty()
                ? "A dependency TLS callback or DllMain could not complete."
                : failedModule + ": dependency TLS callback or DllMain could "
                  "not complete.";
        // Name why the guest stopped, not just that it did: the boot report
        // carries the RIP, module RVA and opcode bytes, this adds the reason.
        rottr::X64StopReason stopReason = rottr::X64StopReason::InvalidCpuState;
        uint64_t stopRip = 0;
        uint64_t stopFault = 0;
        if (rottr::lastX64StopReason(stopReason, stopRip, stopFault)) {
            reportData.detail += " Stop reason: ";
            reportData.detail += rottr::describeX64StopReason(stopReason);
            reportData.detail += ", RIP=0x" + hexU64(stopRip);
            if (stopFault != 0)
                reportData.detail += ", fault=0x" + hexU64(stopFault);
            reportData.detail += ".";
            if (stopReason == rottr::X64StopReason::UnsupportedInstruction)
                LOGW("BOOT_FAIL unsupported instruction at 0x%llx",
                     static_cast<unsigned long long>(stopRip));
        }
        LOGE("BOOT_FAIL dll_entry_point_failed: %s", reportData.detail.c_str());
        rottr::captureBootReportGuestState(reportData, cpu, guest, *state.modules);
        return "Guest process startup stopped: " + reportData.detail + "\n";
    }

    // S20: the main guest thread is reachable by SuspendThread and
    // GetThreadContext for its whole run, not only inside host calls.
    rottr::registerGuestThreadSafepoint();
    const rottr::X64RunResult result =
            rottr::runX64Backend(cpu, guest, UINT64_MAX);
    rottr::unregisterGuestThreadSafepoint();
    bool detachSucceeded = true;
    bool guestThreadsJoined = true;
    if (rottr::isExitRequested()) {
        const uint32_t exitCode = rottr::getExitCode();
        rottr::requestX64ExecutionStop();
        guestThreadsJoined = rottr::joinGuestThreads();
        rottr::resetExitRequest();
        rottr::resetX64ExecutionStop();
        detachSucceeded = state.modules->detachEntryPoints(cpu, guest);
        rottr::setExitCode(exitCode);
    }
    reportSession.endGuestExecution();
    reportData.stopReason = rottr::isExitRequested()
                                    ? "guest_exit"
                                    : stop_reason_name(result.reason);
    reportData.detail = result.detail;
    if (!guestThreadsJoined)
        reportData.detail += " One or more guest-created threads could not be joined.";
    if (!detachSucceeded)
        reportData.detail += " One or more DLL_PROCESS_DETACH/TLS callbacks failed.";
    reportData.instructionsExecuted =
            rottr::totalGuestInstructionsExecuted();
    reportData.faultAddress = result.faultAddress;
    if (rottr::isExitRequested()) {
        reportData.hasExitCode = true;
        reportData.exitCode = rottr::getExitCode();
        reportData.detail += " Guest ExitProcess code=" +
                             std::to_string(reportData.exitCode) + ".";
    }
    reportData.vulkanState = vulkanReportState();
    rottr::captureBootReportGuestState(reportData, cpu, guest, *state.modules);
    std::string report =
            "Guest execution stopped after " +
            std::to_string(rottr::totalGuestInstructionsExecuted()) +
            " x86-64 instructions; stop reason=" +
            std::string(stop_reason_name(result.reason)) + ", RIP=0x";
    char rip[32];
    std::snprintf(rip, sizeof(rip), "%llx",
                  static_cast<unsigned long long>(cpu.rip));
    report += rip;
    if (result.reason == rottr::X64StopReason::UnsupportedInstruction) {
        std::string missing;
        for (rottr::PeImage* image : state.modules->initializationOrder()) {
            missing = image->missingImportAt(result.faultAddress);
            if (!missing.empty()) break;
        }
        // The executor already named the import behind the ud2 trap, so fall
        // back to its description when the trap address is not an IAT slot.
        if (missing.empty()) missing = unresolvedImportFromDetail(result.detail);
        if (!missing.empty()) {
            report += ", unresolved import " + missing;
            reportData.stopReason = "unresolved import trap";
            reportData.unresolvedImportsHit.push_back(missing);
            LOGE("BOOT_FAIL unresolved import trap: %s", missing.c_str());
        }
        if (!result.detail.empty()) report += "\n" + result.detail;
    } else if (result.reason == rottr::X64StopReason::StopRequested) {
        report += " (Stop requested)";
    } else if (result.reason == rottr::X64StopReason::InstructionBudgetExceeded) {
        report += " (instruction budget exhausted)";
    } else if (result.reason == rottr::X64StopReason::Halted) {
        report += " (guest executed HLT)";
    } else if (result.reason == rottr::X64StopReason::InvalidMemory) {
        report += ", fault address=0x";
        std::snprintf(rip, sizeof(rip), "%llx",
                      static_cast<unsigned long long>(result.faultAddress));
        report += rip;
    }
    report += "\n";
    return report;
}

struct GuestExecutionArgs {
    GuestImageState* state;
    rottr::PeImage* mainImage;
    std::string logDirectory;
    std::u16string commandLineArguments;
};

void* guest_execution_thread(void* opaque) {
    std::unique_ptr<GuestExecutionArgs> args(
            static_cast<GuestExecutionArgs*>(opaque));
    rottr::BootReportSession reportSession(args->logDirectory);
    if (!reportSession.ready())
        LOGE("Guest boot report unavailable: %s", reportSession.error().c_str());
    rottr::BootReportData reportData;
    reportData.vulkanState = vulkanReportState();
    GuestModuleRegistryScope registryScope(args->state->modules.get());
    std::string report;
    try {
        report = attempt_guest_startup(
                *args->state, args->mainImage, args->commandLineArguments,
                reportSession, reportData);
    } catch (const std::bad_alloc&) {
        reportSession.endGuestExecution();
        reportData.stopReason = "out_of_memory";
        report = "Guest execution stopped: not enough memory.\n";
    } catch (const std::exception& error) {
        reportSession.endGuestExecution();
        reportData.stopReason = "guest_execution_exception";
        report = std::string("Guest execution stopped by a native exception: ") +
                 error.what() + "\n";
    }
    reportData.detail = report;
    reportData.vulkanState = vulkanReportState();
    if (!reportSession.finish(reportData))
        LOGE("Could not write guest boot report: %s",
             reportSession.error().c_str());
    LOGI("%s", report.c_str());
    g_guestIps.store(0, std::memory_order_relaxed);
    return nullptr;
}

bool stop_guest_execution() {
    {
        std::lock_guard<std::mutex> pauseLock(g_guestPauseMutex);
        if (g_guestExecutionPaused) {
            rottr::startTheWorld();
            g_guestExecutionPaused = false;
        }
    }
    std::lock_guard<std::mutex> lock(g_guestExecutionMutex);
    if (!g_guestExecutionStarted) {
        rottr::requestX64ExecutionStop();
        if (!rottr::joinGuestThreads()) {
            LOGE("Could not join one or more guest-created threads");
            return false;
        }
        return true;
    }
    rottr::requestX64ExecutionStop();
    const int result = pthread_join(g_guestExecutionThread, nullptr);
    if (result != 0) {
        LOGE("Could not join guest execution thread: %s", std::strerror(result));
        return false;
    }
    g_guestExecutionStarted = false;
    if (!rottr::joinGuestThreads()) {
        LOGE("Could not join one or more guest-created threads");
        return false;
    }
    rottr::setX64HeartbeatCallback({});
    // One Play path: stop host subsystems after the guest stops.
    video_shutdown();
    input_shutdown();
    audio_shutdown();
    // D1: persist settings on shutdown (no-op when storage is unavailable).
    rottr::settings_save();
    // D3: benchmark report (actual adapter, resolution and frame time).
    {
        int adapterId = 0;
        char adapterName[128] = {0};
        graphics_get_adapter_info(adapterId, adapterName, sizeof(adapterName));
        double fps = 0.0, avgMs = 0.0, minMs = 0.0, maxMs = 0.0;
        graphics_get_perf_stats(&fps, &avgMs, &minMs, &maxMs);
        LOGI("ROTTR benchmark: adapter=%s id=%d fps=%.1f avg=%.2fms min=%.2fms max=%.2fms",
             adapterName, adapterId, fps, avgMs, minMs, maxMs);
    }
    return true;
}

bool start_guest_execution(GuestImageState* state, rottr::PeImage* mainImage,
                           const std::string& logDirectory,
                           const std::u16string& commandLineArguments,
                           std::string& error) {
    std::lock_guard<std::mutex> lock(g_guestExecutionMutex);
    if (g_guestUserStopRequested.load()) {
        error = "Guest execution was cancelled by Stop.";
        return false;
    }
    if (g_guestExecutionStarted) {
        error = "A guest execution thread is already active.";
        return false;
    }
    // One Play path: initialize host subsystems before the guest starts.
    // Graphics is owned by DXVK/start_rendering (K1.5); audio/input/video
    // are started here and stopped in stop_guest_execution().
    if (!audio_init(48000, AudioChannel::STEREO, AudioFormat::FLOAT)) {
        LOGE("audio_init failed; continuing without audio");
    }
    if (!input_init()) {
        LOGE("input_init failed; continuing without input");
    }
    if (!video_init(1280, 720)) {
        LOGE("video_init failed; continuing without video");
    }
    std::unique_ptr<GuestExecutionArgs> args;
    try {
        args.reset(new GuestExecutionArgs{
                state, mainImage, logDirectory, commandLineArguments});
    } catch (const std::bad_alloc&) {
        error = "Could not allocate guest execution thread state.";
        return false;
    }
    if (!args) {
        error = "Could not allocate guest execution thread state.";
        return false;
    }
    struct HeartbeatMetrics {
        uint64_t previousInstructions = 0;
        std::chrono::steady_clock::time_point previousTime =
                std::chrono::steady_clock::now();
    };
    std::shared_ptr<HeartbeatMetrics> metrics;
    try {
        metrics = std::make_shared<HeartbeatMetrics>();
    } catch (const std::bad_alloc&) {
        error = "Could not allocate guest heartbeat state.";
        return false;
    }
    rottr::resetX64ExecutionStop();
    try {
        rottr::setX64HeartbeatCallback([modules = state->modules.get(),
                                        memory = state->memory.get(), metrics](
                                           const rottr_cpu& cpu,
                                           uint64_t instructionsExecuted) {
        const auto now = std::chrono::steady_clock::now();
        const double seconds =
                std::chrono::duration<double>(now - metrics->previousTime).count();
        const uint64_t delta = instructionsExecuted >= metrics->previousInstructions
                                       ? instructionsExecuted - metrics->previousInstructions
                                       : instructionsExecuted;
        const uint64_t instructionsPerSecond =
                seconds > 0.0 ? static_cast<uint64_t>(delta / seconds) : 0;
        g_guestIps.store(instructionsPerSecond, std::memory_order_relaxed);
        metrics->previousInstructions = instructionsExecuted;
        metrics->previousTime = now;
        std::string module = "unknown";
        uint64_t rva = cpu.rip;
        for (rottr::PeImage* image : modules->initializationOrder()) {
            if (cpu.rip >= image->base() &&
                cpu.rip - image->base() < image->imageSize()) {
                module = modules->moduleName(image);
                rva = cpu.rip - image->base();
                break;
            }
        }
        const size_t committedBytes = rottr_guest_committed_bytes(memory);
        LOGI("Guest heartbeat: instructions=%llu ips=%llu RIP=%s!0x%llx "
             "live_guest_threads=1 committed_guest_bytes=%zu",
             static_cast<unsigned long long>(instructionsExecuted),
             static_cast<unsigned long long>(instructionsPerSecond),
             module.c_str(), static_cast<unsigned long long>(rva),
             committedBytes);
        });
    } catch (const std::bad_alloc&) {
        error = "Could not allocate guest heartbeat callback state.";
        return false;
    }

    pthread_attr_t attributes;
    int result = pthread_attr_init(&attributes);
    if (result != 0) {
        rottr::setX64HeartbeatCallback({});
        error = std::string("Could not initialize guest thread attributes: ") +
                std::strerror(result);
        return false;
    }
    constexpr size_t kNativeStackSize = 16U * 1024U * 1024U;
    result = pthread_attr_setstacksize(&attributes, kNativeStackSize);
    if (result == 0) {
        result = pthread_create(&g_guestExecutionThread, &attributes,
                                guest_execution_thread, args.get());
    }
    pthread_attr_destroy(&attributes);
    if (result != 0) {
        rottr::setX64HeartbeatCallback({});
        error = std::string("Could not start guest execution thread: ") +
                std::strerror(result);
        return false;
    }
    args.release();
    g_guestExecutionStarted = true;
    return true;
}

}  // namespace

// Called by DXVK only after vkCreateSwapchainKHR succeeds. Keep g_window alive:
// Android WSI owns an additional ANativeWindow reference for each VkSurfaceKHR
// and needs the current Java Surface when Presenter recreates a lost surface.
extern "C" void rottr_wsi_android_guest_swapchain_created() {
    if (g_guestSwapchainActive.exchange(true)) return;
    LOGI("DXVK guest swapchain created; disabling diagnostic presentation");
    stop_diagnostic_renderer();
}

// Called by the patched DXVK presenter for every guest swapchain Present. The
// game is only considered booted once one of its own frames reached the screen,
// so BOOT_OK is logged here and nowhere else.
extern "C" void rottr_wsi_android_frame_presented() {
    static std::atomic<uint64_t> guestFrames{0};
    static std::atomic<bool> bootOkLogged{false};
    const uint64_t frames = guestFrames.fetch_add(1) + 1;
    g_reportedFrames.store(frames);
    rottr::updateBootReportVulkanState(true, frames);
    if (bootOkLogged.exchange(true)) return;
    LOGI("BOOT_OK first game frame presented (frames=%llu)",
         static_cast<unsigned long long>(frames));
}

// DXVK Native Android WSI bridge. Guest HWNDs are synthetic process-local
// handles; the game's single window is backed by the active Java Surface.
extern "C" ANativeWindow* rottr_wsi_android_window(void* hwnd) {
    if (hwnd == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
    if (g_window == nullptr) return nullptr;
    ANativeWindow_acquire(g_window);
    return g_window;
}

extern "C" bool rottr_wsi_android_display(uint32_t* width, uint32_t* height,
                                          uint32_t* refreshNum,
                                          uint32_t* refreshDen) {
    std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
    if (g_window == nullptr) return false;
    const int32_t nativeWidth = ANativeWindow_getWidth(g_window);
    const int32_t nativeHeight = ANativeWindow_getHeight(g_window);
    if (nativeWidth <= 0 || nativeHeight <= 0) return false;
    if (width != nullptr) *width = static_cast<uint32_t>(nativeWidth);
    if (height != nullptr) *height = static_cast<uint32_t>(nativeHeight);
    if (refreshNum != nullptr) *refreshNum = 60;
    if (refreshDen != nullptr) *refreshDen = 1;
    return true;
}

extern "C" {

extern "C" void rottr_xinput_vibrate(uint16_t left, uint16_t right) {
    JavaVM* vm = g_jvm;
    if (vm == nullptr) {
        if (left != 0 || right != 0)
            LOGE("XInput vibration requested before JNI VM initialization");
        return;
    }

    JNIEnv* env = nullptr;
    const jint envResult = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    const bool attached = envResult == JNI_EDETACHED;
    if (attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        LOGE("Could not attach XInput vibration thread to the Java VM");
        return;
    }
    if (!attached && envResult != JNI_OK) {
        LOGE("Could not access JNI environment for XInput vibration");
        return;
    }

    jclass callbackClass = nullptr;
    jmethodID callbackMethod = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_xinputJavaMutex);
        callbackClass = g_nativeBridgeClass;
        callbackMethod = g_vibrationMethod;
    }
    if (callbackClass == nullptr || callbackMethod == nullptr) {
        if (left != 0 || right != 0)
            LOGE("XInput vibration callback is not initialized");
    } else {
        env->CallStaticVoidMethod(callbackClass, callbackMethod,
                                  static_cast<jint>(left),
                                  static_cast<jint>(right));
        if (env->ExceptionCheck()) {
            env->ExceptionDescribe();
            env->ExceptionClear();
            LOGE("Java XInput vibration callback failed");
        }
    }
    if (attached) vm->DetachCurrentThread();
}

JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeX64RuntimeStatus(JNIEnv* env, jclass) {
    const std::string status = rottr::describeWindowsX64ExecutionBackend();
    return env->NewStringUTF(status.c_str());
}


static void build_saf_index(JNIEnv* env, jobject resolver, jobject tree) {
    if (resolver == nullptr || tree == nullptr) return;
    if (g_jvm == nullptr) env->GetJavaVM(&g_jvm);
    rottr::httpBridgeInitialize(env);
    jclass folderClass = env->FindClass("com/rottr/recomp/GameFolder");
    if (folderClass == nullptr || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    if (g_gameFolderClass != nullptr) {
        env->DeleteGlobalRef(g_gameFolderClass);
        g_gameFolderClass = nullptr;
    }
    g_gameFolderClass = static_cast<jclass>(env->NewGlobalRef(folderClass));
    const jmethodID indexMethod = env->GetStaticMethodID(
            folderClass, "indexTree",
            "(Landroid/content/ContentResolver;Landroid/net/Uri;)[Ljava/lang/String;");
    if (indexMethod == nullptr || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(folderClass);
        return;
    }
    jobjectArray result = static_cast<jobjectArray>(
            env->CallStaticObjectMethod(folderClass, indexMethod, resolver, tree));
    if (env->ExceptionCheck() || result == nullptr) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(folderClass);
        return;
    }
    const jsize len = env->GetArrayLength(result);
    rottr::saf_index_reset();
    for (jsize i = 0; i + 3 < len; i += 4) {
        auto rel = static_cast<jstring>(env->GetObjectArrayElement(result, i));
        auto uri = static_cast<jstring>(env->GetObjectArrayElement(result, i + 1));
        auto sizeStr = static_cast<jstring>(env->GetObjectArrayElement(result, i + 2));
        auto isDirStr = static_cast<jstring>(env->GetObjectArrayElement(result, i + 3));
        const char* relChars = rel ? env->GetStringUTFChars(rel, nullptr) : nullptr;
        const char* uriChars = uri ? env->GetStringUTFChars(uri, nullptr) : nullptr;
        const char* sizeChars = sizeStr ? env->GetStringUTFChars(sizeStr, nullptr) : nullptr;
        const char* isDirChars = isDirStr ? env->GetStringUTFChars(isDirStr, nullptr) : nullptr;
        std::string relS = relChars ? relChars : "";
        std::string uriS = uriChars ? uriChars : "";
        uint64_t size = 0;
        if (sizeChars) size = std::strtoull(sizeChars, nullptr, 10);
        bool isDir = isDirChars && std::string(isDirChars) == "1";
        if (!relS.empty() && !uriS.empty())
            rottr::saf_index_add(relS, uriS, size, isDir);
        if (relChars) env->ReleaseStringUTFChars(rel, relChars);
        if (uriChars) env->ReleaseStringUTFChars(uri, uriChars);
        if (sizeChars) env->ReleaseStringUTFChars(sizeStr, sizeChars);
        if (isDirChars) env->ReleaseStringUTFChars(isDirStr, isDirChars);
        if (rel) env->DeleteLocalRef(rel);
        if (uri) env->DeleteLocalRef(uri);
        if (sizeStr) env->DeleteLocalRef(sizeStr);
        if (isDirStr) env->DeleteLocalRef(isDirStr);
    }
    // Cache the class, method ID and resolver as global references on this (Java)
    // thread, replacing and releasing the ones from any previous index build.
    jclass openerClass = static_cast<jclass>(env->NewGlobalRef(folderClass));
    const jmethodID openMethod = env->GetStaticMethodID(
            folderClass, "openFileDescriptor",
            "(Landroid/content/ContentResolver;Ljava/lang/String;)I");
    if (env->ExceptionCheck()) env->ExceptionClear();
    jobject openerResolver = env->NewGlobalRef(resolver);
    if (openerClass == nullptr || openMethod == nullptr || openerResolver == nullptr) {
        LOGE("SAF opener unavailable: GameFolder.openFileDescriptor could not be resolved");
        if (openerClass != nullptr) env->DeleteGlobalRef(openerClass);
        if (openerResolver != nullptr) env->DeleteGlobalRef(openerResolver);
        rottr::saf_set_opener({});
        std::lock_guard<std::mutex> lock(g_safJniMutex);
        if (g_safFolderClass != nullptr) env->DeleteGlobalRef(g_safFolderClass);
        if (g_safResolver != nullptr) env->DeleteGlobalRef(g_safResolver);
        g_safFolderClass = nullptr;
        g_safOpenMethod = nullptr;
        g_safResolver = nullptr;
    } else {
        {
            std::lock_guard<std::mutex> lock(g_safJniMutex);
            if (g_safFolderClass != nullptr) env->DeleteGlobalRef(g_safFolderClass);
            if (g_safResolver != nullptr) env->DeleteGlobalRef(g_safResolver);
            g_safFolderClass = openerClass;
            g_safOpenMethod = openMethod;
            g_safResolver = openerResolver;
        }
        rottr::saf_set_opener([](const std::string& uri) -> int {
            if (g_jvm == nullptr) return -1;
            JNIEnv* e = nullptr;
            bool attached = false;
            if (g_jvm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK) {
                if (g_jvm->AttachCurrentThread(&e, nullptr) == JNI_OK) attached = true;
                else return -1;
            }
            if (e == nullptr) {
                if (attached) g_jvm->DetachCurrentThread();
                return -1;
            }
            int fd = -1;
            {
                std::lock_guard<std::mutex> lock(g_safJniMutex);
                if (g_safFolderClass != nullptr && g_safOpenMethod != nullptr &&
                    g_safResolver != nullptr) {
                    jstring uriStr = e->NewStringUTF(uri.c_str());
                    if (uriStr != nullptr) {
                        fd = e->CallStaticIntMethod(g_safFolderClass, g_safOpenMethod,
                                                    g_safResolver, uriStr);
                        if (e->ExceptionCheck()) {
                            e->ExceptionClear();
                            fd = -1;
                        }
                        e->DeleteLocalRef(uriStr);
                    } else if (e->ExceptionCheck()) {
                        e->ExceptionClear();
                    }
                }
            }
            if (attached) g_jvm->DetachCurrentThread();
            return fd;
        });
    }
    env->DeleteLocalRef(result);
    env->DeleteLocalRef(folderClass);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeBuildSafIndex(JNIEnv* env, jclass, jobject resolver, jobject tree) {
    build_saf_index(env, resolver, tree);
}

JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeLoadGameImage(
        JNIEnv* env, jclass, jint fd, jobject resolver, jobject tree,
        jstring reportDirectory, jstring commandLineText) {
    if (g_jvm == nullptr) env->GetJavaVM(&g_jvm);
    rottr::httpBridgeInitialize(env);
    LOGI("Starting guest PE mapping and execution startup");
        if (!stop_guest_execution())
            return env->NewStringUTF(
                    "0\nCould not stop the previous guest execution thread.\n");
        g_guestUserStopRequested.store(false);
    // A fresh launch starts with an empty API trace and dropped-call counter.
    rottr::resetApiCallRing();
    std::string logDirectory;
    if (reportDirectory != nullptr) {
        const char* path = env->GetStringUTFChars(reportDirectory, nullptr);
        if (path != nullptr) {
            logDirectory = path;
            env->ReleaseStringUTFChars(reportDirectory, path);
        } else if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    }
    rottr::BootReportSession bootReportSession(logDirectory);
    if (!bootReportSession.ready())
        LOGE("Boot report unavailable: %s", bootReportSession.error().c_str());
    rottr::BootReportData bootReportData;
    bootReportData.vulkanState = vulkanReportState();
    const auto failLoad = [&](const std::string& reason,
                              const std::string& detail) -> jstring {
        LOGE("BOOT_FAIL %s: %s", reason.c_str(), detail.c_str());
        bootReportData.stopReason = reason;
        bootReportData.detail = detail;
        bootReportData.vulkanState = vulkanReportState();
        if (!bootReportSession.finish(bootReportData))
            LOGE("Could not write boot report: %s",
                 bootReportSession.error().c_str());
        const std::string response = "0\n" + detail + "\n";
        return env->NewStringUTF(response.c_str());
    };
    std::u16string commandLineArguments;
    if (commandLineText != nullptr) {
        const jsize length = env->GetStringLength(commandLineText);
        if (length > 2000)
            return failLoad("command_line_too_long",
                            "Command-line arguments are limited to 2000 UTF-16 characters.");
        const jchar* characters = env->GetStringChars(commandLineText, nullptr);
        if (characters == nullptr) {
            if (env->ExceptionCheck()) env->ExceptionClear();
            return failLoad("command_line_unavailable",
                            "Could not read configured command-line arguments.");
        }
        commandLineArguments.assign(
                reinterpret_cast<const char16_t*>(characters),
                static_cast<size_t>(length));
        env->ReleaseStringChars(commandLineText, characters);
    }
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_guestImageMutex);
        g_guestImage.reset();
        generation = ++g_guestImageGeneration;
    }
    try {
        if (resolver == nullptr || tree == nullptr)
            return failLoad("storage_unavailable",
                            "Game folder access is unavailable.");
        if (g_jvm == nullptr) env->GetJavaVM(&g_jvm);
        build_saf_index(env, resolver, tree);
        LOGI("SAF index built; entries available for fast file access");
        std::vector<uint8_t> executableBytes;
        std::string error;
        if (!read_fd(fd, executableBytes, error))
            return failLoad("executable_read_failed",
                            "Could not read ROTTR.exe: " + error);
        LOGI("Read ROTTR.exe (%zu bytes); resolving PE imports and available DLLs",
             executableBytes.size());

        auto state = std::make_unique<GuestImageState>();
        state->memory.reset(
                rottr_guest_reserve(ROTTR_GUEST_DEFAULT_RANGE_SIZE));
        if (!state->memory)
            return failLoad("guest_memory_reservation_failed",
                            "Could not reserve guest address space.");
        // Everything the guest can be handed (VirtualAlloc, thread stacks, the
        // environment block, ...) must come from the memory its CPU can access.
        // Releasing this memory unbinds it.
        rottr_guest_bind_process_mem(state->memory.get());
        state->modules =
                std::make_unique<rottr::PeModuleRegistry>(state->memory.get());

        jclass folderClass = env->FindClass("com/rottr/recomp/GameFolder");
        if (folderClass == nullptr || env->ExceptionCheck()) {
            env->ExceptionClear();
            return failLoad("android_storage_reader_unavailable",
                            "Android game-folder reader is unavailable.");
        }
        const jmethodID readMethod = env->GetStaticMethodID(
                folderClass, "readNamedFile",
                "(Landroid/content/ContentResolver;Landroid/net/Uri;"
                "Ljava/lang/String;)[B");
        if (readMethod == nullptr || env->ExceptionCheck()) {
            env->ExceptionClear();
            env->DeleteLocalRef(folderClass);
            return failLoad("android_dependency_reader_unavailable",
                            "Android DLL reader is unavailable.");
        }

        std::string storageFailure;
        // Local filesystem fallback for ROTTR-game folder in repo
        const std::string localGameRoot = "/storage/emulated/0/Download/ROTTR/ROTTR-game";
        auto readLocalFile = [&](const std::string& name, std::vector<uint8_t>& bytes) -> bool {
            std::string path = localGameRoot + "/" + name;
            std::ifstream file(path, std::ios::binary);
            if (!file) return false;
            file.seekg(0, std::ios::end);
            size_t size = file.tellg();
            file.seekg(0, std::ios::beg);
            if (size == 0 || size > (512ULL << 20)) return false;
            bytes.resize(size);
            file.read(reinterpret_cast<char*>(bytes.data()), size);
            return file.good();
        };
        state->modules->setFileOpener(
                [env, folderClass, readMethod, resolver, tree, &storageFailure, readLocalFile](
                        const std::string& name, std::vector<uint8_t>& bytes) {
                    // Try local filesystem first (works without SAF permission)
                    if (readLocalFile(name, bytes)) {
                        LOGI("Dependency %s found in local game folder", name.c_str());
                        return true;
                    }
                    std::string readError;
                    LOGI("Looking up game-folder dependency %s via SAF", name.c_str());
                    const bool opened = read_saf_module(
                            env, folderClass, readMethod, resolver, tree, name,
                            bytes, readError);
                    LOGI("Dependency lookup %s: %s%s", name.c_str(),
                         opened ? "found" : "not found",
                         opened ? "" : (readError.empty() ? "" : " (storage error)"));
                    if (!readError.empty())
                        storageFailure = std::move(readError);
                    return opened;
                });

        auto executable = std::make_unique<rottr::PeImage>();
        rottr::PeLoadOptions options;
        options.importResolver = [&modules = *state->modules](
                                         const rottr::PeImportRequest& request,
                                         uint64_t& address) {
            return modules.resolveImport(request, address);
        };
        LOGI("Beginning ROTTR.exe PE mapping and import resolution");
        const rottr::PeLoadError loadStatus = executable->load(
                state->memory.get(), executableBytes.data(),
                executableBytes.size(), options);
        LOGI("ROTTR.exe PE mapping finished with status=%s",
             rottr::describePeLoadError(loadStatus));
        if (loadStatus != rottr::PeLoadError::None) {
            env->DeleteLocalRef(folderClass);
            return failLoad("pe_image_load_failed",
                            std::string("PE image load failed: ") +
                                    rottr::describePeLoadError(loadStatus));
        }
        rottr::PeImage* mainImage =
                state->modules->addImage(std::move(executable), "ROTTR.exe");
        if (mainImage == nullptr) {
            env->DeleteLocalRef(folderClass);
            return failLoad("guest_module_registry_failed",
                            "Could not retain the loaded ROTTR.exe image.");
        }

        std::string report =
                "Mapped ROTTR.exe and available DLL dependencies into guest memory.\n";
        if (!storageFailure.empty()) report += storageFailure + "\n";
        state->modules->setFileOpener({});
        env->DeleteLocalRef(folderClass);
        const std::vector<rottr::PeImage*> images =
                state->modules->initializationOrder();
        size_t importCount = 0;
        size_t unresolvedCount = 0;
        size_t unimplementedCount = 0;
        report += "Guest images mapped: " +
                  std::to_string(images.size()) + "\n";
        report += "ROTTR.exe imports: " +
                  std::to_string(mainImage->imports().size()) +
                  "; unresolved: " +
                  std::to_string(mainImage->missingImports().size()) + "\n";
        for (const rottr::PeImage* image : images) {
            importCount += image->imports().size();
            unresolvedCount += image->missingImports().size();
            for (const rottr::PeImportRequest& import : image->imports()) {
                if (rottr::isHostExportUnimplemented(
                            import.module, import.function, import.ordinal,
                            import.byOrdinal))
                    ++unimplementedCount;
            }
        }
        report += "Imports across mapped images: " +
                  std::to_string(importCount) + "; unresolved: " +
                  std::to_string(unresolvedCount) + "; unimplemented: " +
                  std::to_string(unimplementedCount) + "\n";
        // Keep the complete unresolved-import list next to the report, so the
        // whole gap is visible instead of only the import that trapped.
        if (!logDirectory.empty()) {
            const std::string dumpPath = logDirectory + "/missing_imports.txt";
            if (std::FILE* dump = std::fopen(dumpPath.c_str(), "w")) {
                for (const rottr::PeImage* image : images) {
                    for (const rottr::PeMissingImport& missing :
                         image->missingImports())
                        std::fprintf(dump, "%s\n", missing.description.c_str());
                    for (const rottr::PeImportRequest& import : image->imports()) {
                        if (!rottr::isHostExportUnimplemented(
                                    import.module, import.function, import.ordinal,
                                    import.byOrdinal))
                            continue;
                        if (import.byOrdinal) {
                            std::fprintf(dump, "UNIMPL %s!#%u\n",
                                         import.module.c_str(), import.ordinal);
                        } else {
                            std::fprintf(dump, "UNIMPL %s!%s\n",
                                         import.module.c_str(), import.function.c_str());
                        }
                    }
                }
                std::fclose(dump);
                LOGI("Missing-import list saved: %s", dumpPath.c_str());
            } else {
                LOGE("Could not write %s", dumpPath.c_str());
            }
        }
        size_t shown = 0;
        for (const rottr::PeImage* image : images) {
            for (const rottr::PeMissingImport& missing :
                 image->missingImports()) {
                if (shown == 8) break;
                report += "  Missing: " + missing.description + "\n";
                ++shown;
            }
            if (shown == 8) break;
        }
        LOGI("Guest PE images mapped=%zu imports=%zu unresolved=%zu",
             images.size(), importCount, unresolvedCount);
        {
            std::lock_guard<std::mutex> lock(g_guestImageMutex);
            if (generation != g_guestImageGeneration)
                return failLoad("guest_image_load_cancelled",
                                "Guest image load cancelled.");
            g_guestImage = std::move(state);
        }
        report += "Guest image mapped; starting unbounded execution on a dedicated "
                  "16 MiB native stack. Heartbeats are written to ROTTR-logs.\n";
        bootReportData.stopReason = "guest_image_mapped";
        bootReportData.detail = report;
        bootReportData.vulkanState = vulkanReportState();
        if (!bootReportSession.finish(bootReportData))
            LOGE("Could not write boot report: %s",
                 bootReportSession.error().c_str());
        else
            LOGI("Machine-readable boot report saved: %s",
                 bootReportSession.reportPath().c_str());

        {
            std::lock_guard<std::mutex> lock(g_guestImageMutex);
            if (generation != g_guestImageGeneration || !g_guestImage)
                return env->NewStringUTF("0\nGuest image load cancelled.\n");
            std::string threadError;
            if (!start_guest_execution(g_guestImage.get(), mainImage,
                                       logDirectory, commandLineArguments,
                                       threadError)) {
                g_guestImage.reset();
                rottr::BootReportSession failureSession(logDirectory);
                rottr::BootReportData failureData;
                failureData.stopReason = "guest_execution_thread_failed";
                failureData.detail = threadError;
                failureData.vulkanState = vulkanReportState();
                if (!failureSession.finish(failureData))
                    LOGE("Could not write thread failure report: %s",
                         failureSession.error().c_str());
                return env->NewStringUTF(("0\n" + threadError + "\n").c_str());
            }
        }
        return env->NewStringUTF(("1\n" + report).c_str());
    } catch (const std::bad_alloc&) {
        LOGE("Guest PE image load ran out of memory");
        return failLoad("out_of_memory",
                        "Not enough memory to map the executable and dependencies.");
    }
}

JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeAnalyzeGameFiles(
        JNIEnv* env, jclass, jobject resolver, jobjectArray files) {
    const auto throwIOException = [env](const std::string& message) {
        jclass exceptionClass = env->FindClass("java/io/IOException");
        if (exceptionClass != nullptr)
            env->ThrowNew(exceptionClass, message.c_str());
    };
    if (resolver == nullptr || files == nullptr) {
        throwIOException("Game folder access is unavailable.");
        return nullptr;
    }

    jclass folderClass = env->FindClass("com/rottr/recomp/GameFolder");
    if (folderClass == nullptr || env->ExceptionCheck()) return nullptr;
    const jmethodID openMethod = env->GetStaticMethodID(
            folderClass, "openFileDescriptor",
            "(Landroid/content/ContentResolver;Ljava/lang/String;)I");
    if (openMethod == nullptr || env->ExceptionCheck()) {
        env->DeleteLocalRef(folderClass);
        return nullptr;
    }

    try {
        const jsize fileCount = env->GetArrayLength(files);
        if ((fileCount & 1) != 0) {
            throwIOException("The game-folder file index is incomplete.");
            return nullptr;
        }
        constexpr uint64_t kMaxModuleBytes = 512ULL * 1024 * 1024;
        constexpr uint64_t kMaxCensusBytes = 2ULL * 1024 * 1024 * 1024;
        uint64_t totalBytes = 0;
        std::vector<rottr::CensusImage> images;
        images.reserve(static_cast<size_t>(fileCount / 2));
        for (jsize i = 0; i < fileCount; i += 2) {
            auto nameObject = static_cast<jstring>(env->GetObjectArrayElement(files, i));
            auto uriObject = static_cast<jstring>(env->GetObjectArrayElement(files, i + 1));
            if (nameObject == nullptr || uriObject == nullptr || env->ExceptionCheck()) {
                if (nameObject != nullptr) env->DeleteLocalRef(nameObject);
                if (uriObject != nullptr) env->DeleteLocalRef(uriObject);
                return nullptr;
            }
            const char* nameChars = env->GetStringUTFChars(nameObject, nullptr);
            if (nameChars == nullptr || env->ExceptionCheck()) {
                if (nameChars != nullptr) env->ReleaseStringUTFChars(nameObject, nameChars);
                env->DeleteLocalRef(nameObject);
                env->DeleteLocalRef(uriObject);
                return nullptr;
            }
            rottr::CensusImage image;
            image.name = nameChars;
            const jint fd = env->CallStaticIntMethod(
                    folderClass, openMethod, resolver, uriObject);
            env->ReleaseStringUTFChars(nameObject, nameChars);
            env->DeleteLocalRef(nameObject);
            env->DeleteLocalRef(uriObject);
            if (env->ExceptionCheck()) return nullptr;
            if (fd < 0) {
                throwIOException("Could not open " + image.name);
                return nullptr;
            }

            bool readOk = true;
            uint8_t buffer[64 * 1024];
            for (;;) {
                const ssize_t count = ::read(fd, buffer, sizeof(buffer));
                if (count < 0) {
                    if (errno == EINTR) continue;
                    readOk = false;
                    break;
                }
                if (count == 0) break;
                const uint64_t amount = static_cast<uint64_t>(count);
                if (image.bytes.size() > kMaxModuleBytes - amount ||
                    totalBytes > kMaxCensusBytes - amount) {
                    readOk = false;
                    break;
                }
                const size_t offset = image.bytes.size();
                image.bytes.resize(offset + static_cast<size_t>(count));
                std::memcpy(image.bytes.data() + offset, buffer,
                        static_cast<size_t>(count));
                totalBytes += amount;
            }
            ::close(fd);
            if (!readOk) {
                throwIOException("Could not read " + image.name
                        + " or the EXE/DLL set exceeds the census memory limit.");
                return nullptr;
            }
            images.push_back(std::move(image));
        }
        const rottr::CensusResult result = rottr::analyzeCensus(images);
        return env->NewStringUTF(result.json.c_str());
    } catch (const std::bad_alloc&) {
        throwIOException("Not enough memory to analyze the selected EXE/DLL files.");
    } catch (const std::exception& error) {
        throwIOException(std::string("Census failed: ") + error.what());
    }
    return nullptr;
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeReleaseGameImage(JNIEnv*, jclass) {
    if (!stop_guest_execution()) return;
    g_guestSwapchainActive.store(false);
    rottr::rottr_xinput_set_connected(false);
    rottr::rottr_xinput_set_physical_connected(false);
    std::lock_guard<std::mutex> lock(g_guestImageMutex);
    ++g_guestImageGeneration;
    g_guestImage.reset();
    logDxvkShaderCache("after run");
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeStopGameExecution(JNIEnv*, jclass) {
    g_guestUserStopRequested.store(true);
    stop_guest_execution();
    g_guestIps.store(0, std::memory_order_relaxed);
    logDxvkShaderCache("after run");
}

JNIEXPORT jboolean JNICALL
Java_com_rottr_recomp_NativeBridge_nativePauseGameExecution(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_guestPauseMutex);
    if (g_guestExecutionPaused) return JNI_TRUE;
    if (!rottr::stopTheWorld(1000)) {
        rottr::logBootReport(
                "S44: guest pause failed; a guest thread did not reach a safe point");
        LOGE("S44: Could not pause guest threads at safe points");
        return JNI_FALSE;
    }
    g_guestExecutionPaused = true;
    rottr::logBootReport("S44: guest execution paused at safe points");
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeResumeGameExecution(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_guestPauseMutex);
    if (!g_guestExecutionPaused) return;
    rottr::startTheWorld();
    g_guestExecutionPaused = false;
    rottr::logBootReport("S44: guest execution resumed");
}

JNIEXPORT jboolean JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetSurface(JNIEnv* env, jclass, jobject surface) {
    if (surface == nullptr) {
        LOGI("nativeSetSurface received null");
        if (g_guestSwapchainActive.load()) {
            ANativeWindow* oldWindow = nullptr;
            {
                std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
                oldWindow = g_window;
                g_window = nullptr;
            }
            if (oldWindow != nullptr) ANativeWindow_release(oldWindow);
            // S36: report the paused surface so a resume that never delivers a
            // new Surface is visible in the boot report instead of a frozen app.
            const uint32_t generation = g_wsiWindowGeneration.fetch_add(1) + 1;
            char message[96];
            std::snprintf(message, sizeof(message),
                          "DXVK load probe: WSI window detached generation=%u",
                          generation);
            rottr::logBootReport(message);
        } else {
            stop_rendering();
        }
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
    if (g_guestSwapchainActive.load()) {
        // S36: a resumed Surface arrives here while DXVK still owns the
        // swapchain. Give it the same buffer geometry as the first Surface,
        // otherwise the swapchain DXVK recreates after the surface loss would
        // jump to full display resolution.
        const int32_t scaledWidth = g_renderWidth.load();
        const int32_t scaledHeight = g_renderHeight.load();
        const int geometry = ANativeWindow_setBuffersGeometry(
                window, scaledWidth, scaledHeight, 0);
        if (geometry != 0) {
            LOGW("ANativeWindow_setBuffersGeometry(%dx%d) on the replacement Surface failed: %d",
                 scaledWidth, scaledHeight, geometry);
        }
        ANativeWindow* oldWindow = nullptr;
        const uint32_t generation = g_wsiWindowGeneration.fetch_add(1) + 1;
        {
            std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
            oldWindow = g_window;
            g_window = window;  // transfer the new Java Surface reference to WSI.
        }
        if (oldWindow != nullptr) ANativeWindow_release(oldWindow);
        LOGI("Updated active DXVK WSI window generation=%u buffer=%dx%d; "
             "Presenter will recreate a lost surface",
             generation, ANativeWindow_getWidth(window), ANativeWindow_getHeight(window));
        char message[128];
        std::snprintf(message, sizeof(message),
                      "DXVK load probe: WSI window replaced generation=%u buffer=%dx%d",
                      generation, ANativeWindow_getWidth(window),
                      ANativeWindow_getHeight(window));
        rottr::logBootReport(message);
        return JNI_TRUE;
    }
    if (window == g_window && g_renderer != nullptr) {
        ANativeWindow_release(window);  // same window; out-of-date swapchain is rebuilt by drawFrame
        return JNI_TRUE;
    }
    stop_rendering();
    return start_rendering(window) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeReleaseSurface(JNIEnv*, jclass) {
    LOGI("nativeReleaseSurface called");
    if (g_guestSwapchainActive.load()) {
        ANativeWindow* oldWindow = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_wsiWindowMutex);
            oldWindow = g_window;
            g_window = nullptr;
        }
        if (oldWindow != nullptr) ANativeWindow_release(oldWindow);
        return;
    }
    stop_rendering();
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeInitTouchControls(JNIEnv* env, jclass clazz,
                                                           jint width, jint height) {
    if (width <= 0 || height <= 0) return;
    if (g_jvm == nullptr) env->GetJavaVM(&g_jvm);
    {
        std::lock_guard<std::mutex> lock(g_xinputJavaMutex);
        if (g_nativeBridgeClass == nullptr) {
            jclass globalClass = static_cast<jclass>(env->NewGlobalRef(clazz));
            if (globalClass == nullptr) {
                LOGE("Could not retain NativeBridge class for XInput vibration");
            } else {
                jmethodID method = env->GetStaticMethodID(
                        globalClass, "vibrateFromGuest", "(II)V");
                if (method == nullptr || env->ExceptionCheck()) {
                    if (env->ExceptionCheck()) env->ExceptionClear();
                    env->DeleteGlobalRef(globalClass);
                    LOGE("NativeBridge.vibrateFromGuest(int,int) is unavailable");
                } else {
                    g_nativeBridgeClass = globalClass;
                    g_vibrationMethod = method;
                }
            }
        }
    }
    touch_controls_init(width, height);
    LOGI("Virtual touch controls connected to guest XInput: %dx%d", width, height);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeTouchDown(JNIEnv*, jclass, jint pointerId,
                                                   jint x, jint y) {
    touch_controls_on_touch_down_c(pointerId, x, y);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeTouchMove(JNIEnv*, jclass, jint pointerId,
                                                   jint x, jint y) {
    touch_controls_on_touch_move_c(pointerId, x, y);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeTouchUp(JNIEnv*, jclass, jint pointerId,
                                                 jint x, jint y) {
    touch_controls_on_touch_up_c(pointerId, x, y);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeGamepadButton(JNIEnv*, jclass, jint button,
                                                       jboolean pressed) {
    if (button <= 0 || button > 0xffff) return;
    const uint16_t mask = static_cast<uint16_t>(button);
    constexpr uint16_t kXInputButtons = 0xf3ff;
    if ((mask & static_cast<uint16_t>(~kXInputButtons)) != 0
            || (mask & static_cast<uint16_t>(mask - 1)) != 0) {
        LOGW("Ignoring invalid Android gamepad button mask: 0x%x", button);
        return;
    }
    rottr::rottr_xinput_set_physical_button(mask, pressed == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeGamepadTrigger(JNIEnv*, jclass, jboolean left,
                                                        jboolean pressed) {
    rottr::rottr_xinput_set_physical_trigger(left == JNI_TRUE,
                                              pressed == JNI_TRUE ? 255 : 0);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeGamepadAxes(JNIEnv*, jclass,
        jint leftTrigger, jint rightTrigger, jint thumbLX, jint thumbLY,
        jint thumbRX, jint thumbRY) {
    rottr::rottr_xinput_set_physical_axes(
            static_cast<uint8_t>(std::clamp(leftTrigger, 0, 255)),
            static_cast<uint8_t>(std::clamp(rightTrigger, 0, 255)),
            static_cast<int16_t>(std::clamp(thumbLX, -32768, 32767)),
            static_cast<int16_t>(std::clamp(thumbLY, -32768, 32767)),
            static_cast<int16_t>(std::clamp(thumbRX, -32768, 32767)),
            static_cast<int16_t>(std::clamp(thumbRY, -32768, 32767)));
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetPhysicalControllerConnected(
        JNIEnv*, jclass, jboolean connected) {
    rottr::rottr_xinput_set_physical_connected(connected == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetStagesDone(JNIEnv*, jclass, jint count) {
    LOGI("Boot stages completed: %d", count);
    g_stagesDone = count;
    if (g_renderer != nullptr) g_renderer->setStagesDone(count);
}

// I2: onTrimMemory releases caches (not game state). The per-thread decode
// cache is dropped; the translated code cache is retained because releasing it
// mid-execution would crash the running guest.
JNIEXPORT jlong JNICALL
Java_com_rottr_recomp_NativeBridge_nativeGuestIps(JNIEnv*, jclass) {
    return static_cast<jlong>(g_guestIps.load(std::memory_order_relaxed));
}

JNIEXPORT jboolean JNICALL
Java_com_rottr_recomp_NativeBridge_nativeGuestSwapchainActive(JNIEnv*, jclass) {
    return g_guestSwapchainActive.load() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetDxvkShaderCachePath(
        JNIEnv* env, jclass, jstring path) {
    if (path == nullptr) return;
    const char* utfPath = env->GetStringUTFChars(path, nullptr);
    if (utfPath == nullptr) return;
    const bool set = setenv("DXVK_SHADER_CACHE_PATH", utfPath, 1) == 0;
    if (set) {
        LOGI("DXVK shader cache path: %s", utfPath);
        std::lock_guard<std::mutex> lock(g_shaderCacheMutex);
        g_dxvkShaderCachePath = utfPath;
    } else {
        LOGE("Could not set DXVK_SHADER_CACHE_PATH");
    }
    env->ReleaseStringUTFChars(path, utfPath);
    logDxvkShaderCache(set ? "configured" : "configure failed");
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetRenderScale(JNIEnv*, jclass, jint percent) {
    // S38: applied by start_rendering, which sizes the Android buffer (and so the
    // DXVK swapchain) from this value.
    const int clamped = percent < 25 ? 25 : (percent > 100 ? 100 : percent);
    rottr::settings_set("graphics.render_scale", std::to_string(clamped));
    LOGI("S38 render scale set to %d%%", clamped);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeSetSaveDirectory(
        JNIEnv* env, jclass, jstring path) {
    if (path == nullptr) return;
    if (g_jvm == nullptr) env->GetJavaVM(&g_jvm);
    rottr::httpBridgeInitialize(env);
    const char* utfPath = env->GetStringUTFChars(path, nullptr);
    if (utfPath == nullptr) return;
    const std::string directory(utfPath);
    rottr::saf_make_parent_directories(directory + "/probe");
    rottr::saf_set_save_root(directory);
    LOGI("S12 save root: %s (overlay %s)", rottr::saf_save_root().c_str(),
         rottr::saf_overlay_root().c_str());
    env->ReleaseStringUTFChars(path, utfPath);
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeTrimMemory(JNIEnv*, jclass, jint level) {
    rottr::x64ThreadDecodeCache().releaseMemory();
    LOGI("onTrimMemory(level=%d): released decode cache; guest state kept", level);
}


}  // extern "C"
