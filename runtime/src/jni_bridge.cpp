// JNI exports for com.rottr.recomp.NativeBridge: owns the Vulkan render thread for the
// Surface supplied by the boot screen. All entry points are called on the UI thread.

#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "rottr/guest_mem.h"
#include "rottr/pe_loader.h"
#include "rottr/x64_runtime.h"
#include "rottr/vulkan_renderer.h"
#include "rottr/win32_host.h"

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
    switch (reason) {
        case rottr::X64StopReason::Halted: return "halted";
        case rottr::X64StopReason::Returned: return "returned";
        case rottr::X64StopReason::InstructionBudgetExceeded:
            return "instruction budget exceeded";
        case rottr::X64StopReason::InvalidMemory: return "invalid memory";
        case rottr::X64StopReason::ReadOnlyMemory: return "read-only memory";
        case rottr::X64StopReason::UnsupportedInstruction:
            return "unsupported instruction";
        case rottr::X64StopReason::InvalidCpuState: return "invalid CPU state";
    }
    return "unknown";
}

std::string attempt_guest_startup(GuestImageState& state,
                                  rottr::PeImage* mainImage) {
    constexpr size_t kStackSize = 1U << 20U;
    constexpr size_t kPageSize = ROTTR_GUEST_PAGE_SIZE;
    constexpr uint64_t kInstructionBudget = 20000;
    const size_t tlsSlotCount =
            std::max<size_t>(1, state.modules->moduleCount());
    const size_t tlsVectorSize = tlsSlotCount * sizeof(uint64_t);

    void* stack = allocate_guest_region(state, kStackSize);
    void* teb = allocate_guest_region(state, kPageSize);
    void* peb = allocate_guest_region(state, kPageSize);
    void* tlsVector = allocate_guest_region(state, tlsVectorSize);
    if (stack == nullptr || teb == nullptr || peb == nullptr ||
        tlsVector == nullptr)
        return "Guest process startup failed: could not allocate stack, PEB/TEB, or TLS vector.\n";

    const uint64_t tebAddress = reinterpret_cast<uintptr_t>(teb);
    const uint64_t pebAddress = reinterpret_cast<uintptr_t>(peb);
    const uint64_t tlsAddress = reinterpret_cast<uintptr_t>(tlsVector);
    if (rottr_guest_write(state.memory.get(), tebAddress + 0x30U,
                          &tebAddress, sizeof(tebAddress)) != 0 ||
        rottr_guest_write(state.memory.get(), tebAddress + 0x58U,
                          &tlsAddress, sizeof(tlsAddress)) != 0 ||
        rottr_guest_write(state.memory.get(), tebAddress + 0x60U,
                          &pebAddress, sizeof(pebAddress)) != 0 ||
        !state.modules->initializeThreadTLS(
                tlsAddress, tlsSlotCount, state.tlsBlocks))
        return "Guest process startup failed: could not initialize TEB and static TLS.\n";

    const uintptr_t guestBase =
            reinterpret_cast<uintptr_t>(rottr_guest_base(state.memory.get()));
    rottr::X64GuestMemory guest{
            guestBase,
            static_cast<uint8_t*>(rottr_guest_base(state.memory.get())),
            ROTTR_GUEST_DEFAULT_RANGE_SIZE, true, true};
    rottr_cpu cpu{};
    const uint64_t stackTop =
            reinterpret_cast<uintptr_t>(stack) + kStackSize - sizeof(uint64_t);
    rottr_cpu_reset(&cpu, mainImage->entryPoint(), stackTop);
    cpu.gsBase = tebAddress;

    if (!state.modules->callEntryPoints(cpu, guest))
        return "Guest process startup stopped: a dependency TLS callback or "
               "DllMain could not complete.\n";

    const rottr::X64RunResult result =
            rottr::runX64Backend(cpu, guest, kInstructionBudget);
    const bool budgetExhausted =
            result.instructionsExecuted >= kInstructionBudget;
    std::string report =
            "Guest entry attempt: executed " +
            std::to_string(result.instructionsExecuted) +
            " x86-64 instructions; stop reason=" +
            std::string(stop_reason_name(result.reason)) + ", RIP=0x";
    char rip[32];
    std::snprintf(rip, sizeof(rip), "%llx",
                  static_cast<unsigned long long>(cpu.rip));
    report += rip;
    if (result.reason == rottr::X64StopReason::UnsupportedInstruction) {
        for (rottr::PeImage* image : state.modules->initializationOrder()) {
            const std::string missing = image->missingImportAt(result.faultAddress);
            if (!missing.empty()) {
                report += ", unresolved import " + missing;
                break;
            }
        }
        if (!result.detail.empty()) report += "\n" + result.detail;
    } else if (budgetExhausted ||
               result.reason == rottr::X64StopReason::InstructionBudgetExceeded) {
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

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeX64RuntimeStatus(JNIEnv* env, jclass) {
    const std::string status = rottr::describeWindowsX64ExecutionBackend();
    return env->NewStringUTF(status.c_str());
}


JNIEXPORT jstring JNICALL
Java_com_rottr_recomp_NativeBridge_nativeLoadGameImage(
        JNIEnv* env, jclass, jint fd, jobject resolver, jobject tree) {
    LOGI("Starting guest PE mapping and bounded entry-point probe");
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_guestImageMutex);
        g_guestImage.reset();
        generation = ++g_guestImageGeneration;
    }
    try {
        if (resolver == nullptr || tree == nullptr)
            return env->NewStringUTF("0\nGame folder access is unavailable.\n");

        std::vector<uint8_t> executableBytes;
        std::string error;
        if (!read_fd(fd, executableBytes, error))
            return env->NewStringUTF(
                    ("0\nCould not read ROTTR.exe: " + error + "\n").c_str());
        LOGI("Read ROTTR.exe (%zu bytes); resolving PE imports and available DLLs",
             executableBytes.size());

        auto state = std::make_unique<GuestImageState>();
        state->memory.reset(
                rottr_guest_reserve(ROTTR_GUEST_DEFAULT_RANGE_SIZE));
        if (!state->memory)
            return env->NewStringUTF("0\nCould not reserve guest address space.\n");
        state->modules =
                std::make_unique<rottr::PeModuleRegistry>(state->memory.get());

        jclass folderClass = env->FindClass("com/rottr/recomp/GameFolder");
        if (folderClass == nullptr || env->ExceptionCheck()) {
            env->ExceptionClear();
            return env->NewStringUTF(
                    "0\nAndroid game-folder reader is unavailable.\n");
        }
        const jmethodID readMethod = env->GetStaticMethodID(
                folderClass, "readNamedFile",
                "(Landroid/content/ContentResolver;Landroid/net/Uri;"
                "Ljava/lang/String;)[B");
        if (readMethod == nullptr || env->ExceptionCheck()) {
            env->ExceptionClear();
            env->DeleteLocalRef(folderClass);
            return env->NewStringUTF("0\nAndroid DLL reader is unavailable.\n");
        }

        std::string storageFailure;
        state->modules->setFileOpener(
                [env, folderClass, readMethod, resolver, tree, &storageFailure](
                        const std::string& name, std::vector<uint8_t>& bytes) {
                    std::string readError;
                    LOGI("Looking up game-folder dependency %s", name.c_str());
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
            return env->NewStringUTF(
                    (std::string("0\nPE image load failed: ") +
                     rottr::describePeLoadError(loadStatus) + "\n").c_str());
        }
        rottr::PeImage* mainImage =
                state->modules->addImage(std::move(executable), "ROTTR.exe");
        if (mainImage == nullptr) {
            env->DeleteLocalRef(folderClass);
            return env->NewStringUTF(
                    "0\nCould not retain the loaded ROTTR.exe image.\n");
        }

        std::string report =
                "Mapped ROTTR.exe and available DLL dependencies into guest memory.\n";
        LOGI("Starting bounded x86-64 entry-point probe for ROTTR.exe");
        {
            GuestModuleRegistryScope registryScope(state->modules.get());
            report += attempt_guest_startup(*state, mainImage);
        }
        if (!storageFailure.empty()) report += storageFailure + "\n";
        state->modules->setFileOpener({});
        env->DeleteLocalRef(folderClass);
        const std::vector<rottr::PeImage*> images =
                state->modules->initializationOrder();
        size_t importCount = 0;
        size_t unresolvedCount = 0;
        report += "Guest images mapped after startup probe: " +
                  std::to_string(images.size()) + "\n";
        report += "ROTTR.exe imports: " +
                  std::to_string(mainImage->imports().size()) +
                  "; unresolved: " +
                  std::to_string(mainImage->missingImports().size()) + "\n";
        for (const rottr::PeImage* image : images) {
            importCount += image->imports().size();
            unresolvedCount += image->missingImports().size();
        }
        report += "Imports across mapped images: " +
                  std::to_string(importCount) + "; unresolved: " +
                  std::to_string(unresolvedCount) + "\n";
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
        report += "This is a bounded startup probe, not gameplay: unresolved imports, "
                  "complete Windows process services, CPU coverage, and the D3D11/DXGI "
                  "to Vulkan COM bridge are still incomplete.\n";
        LOGI("Guest PE images mapped=%zu imports=%zu unresolved=%zu",
             images.size(), importCount, unresolvedCount);
        {
            std::lock_guard<std::mutex> lock(g_guestImageMutex);
            if (generation != g_guestImageGeneration)
                return env->NewStringUTF("0\nGuest image load cancelled.\n");
            g_guestImage = std::move(state);
        }
        return env->NewStringUTF(("1\n" + report).c_str());
    } catch (const std::bad_alloc&) {
        LOGE("Guest PE image load ran out of memory");
        return env->NewStringUTF(
                "0\nNot enough memory to map the executable and dependencies.\n");
    }
}

JNIEXPORT void JNICALL
Java_com_rottr_recomp_NativeBridge_nativeReleaseGameImage(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_guestImageMutex);
    ++g_guestImageGeneration;
    g_guestImage.reset();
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
