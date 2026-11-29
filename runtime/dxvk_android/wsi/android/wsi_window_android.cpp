#if defined(DXVK_WSI_ANDROID)

#include "wsi_platform_android.h"

#include "../../util/util_win32_compat.h"
#include "../../util/log/log.h"
#include "../../vulkan/vulkan_loader.h"

#include <android/native_window.h>

namespace dxvk::wsi {

  extern "C" ANativeWindow* rottr_wsi_android_window(HWND hWindow);
  extern "C" bool rottr_wsi_android_display(uint32_t* width, uint32_t* height,
                                            uint32_t* refreshNum,
                                            uint32_t* refreshDen);

  void AndroidWsiDriver::getWindowSize(
          HWND      hWindow,
          uint32_t* pWidth,
          uint32_t* pWeight) {
    uint32_t w = 0, h = 0, rn = 0, rd = 0;
    if (!rottr_wsi_android_display(&w, &h, &rn, &rd))
      w = h = 0;
    if (pWidth)  *pWidth  = w;
    if (pWeight) *pWeight = h;
  }

  void AndroidWsiDriver::resizeWindow(
          HWND             hWindow,
          DxvkWindowState* pState,
          uint32_t         width,
          uint32_t         weight) {
    (void)hWindow;
    (void)pState;
    (void)width;
    (void)weight;
    // Android owns the surface dimensions; DXVK observes them through WSI.
  }

  void AndroidWsiDriver::saveWindowState(
          HWND             hWindow,
          DxvkWindowState* pState,
          bool             saveStyle) {
    (void)hWindow;
    (void)pState;
    (void)saveStyle;
  }

  void AndroidWsiDriver::restoreWindowState(
          HWND             hWindow,
          DxvkWindowState* pState,
          bool             restoreCoordinates) {
    (void)hWindow;
    (void)pState;
    (void)restoreCoordinates;
  }

  bool AndroidWsiDriver::setWindowMode(
          HMONITOR         hMonitor,
          HWND             hWindow,
          DxvkWindowState* pState,
    const WsiMode&         mode) {
    (void)hMonitor;
    (void)hWindow;
    (void)pState;
    (void)mode;
    // Android always presents windowed; the requested mode is accepted.
    return true;
  }

  bool AndroidWsiDriver::enterFullscreenMode(
          HMONITOR         hMonitor,
          HWND             hWindow,
          DxvkWindowState* pState,
          bool             modeSwitch) {
    (void)hMonitor;
    (void)hWindow;
    (void)pState;
    (void)modeSwitch;
    return true;
  }

  bool AndroidWsiDriver::leaveFullscreenMode(
          HWND             hWindow,
          DxvkWindowState* pState) {
    (void)hWindow;
    (void)pState;
    return true;
  }

  bool AndroidWsiDriver::restoreDisplayMode() {
    return true;
  }

  HMONITOR AndroidWsiDriver::getWindowMonitor(HWND hWindow) {
    return isWindow(hWindow) ? getDefaultMonitor() : nullptr;
  }

  bool AndroidWsiDriver::isWindow(HWND hWindow) {
    if (hWindow == nullptr)
      return false;
    ANativeWindow* window = rottr_wsi_android_window(hWindow);
    if (window == nullptr)
      return false;
    ANativeWindow_release(window);
    return true;
  }

  bool AndroidWsiDriver::isMinimized(HWND hWindow) {
    (void)hWindow;
    return false;
  }

  bool AndroidWsiDriver::isOccluded(HWND hWindow) {
    (void)hWindow;
    return false;
  }

  void AndroidWsiDriver::updateFullscreenWindow(
          HMONITOR hMonitor,
          HWND     hWindow,
          bool     forceTopmost) {
    (void)hMonitor;
    (void)hWindow;
    (void)forceTopmost;
  }

  AndroidWsiDriver::~AndroidWsiDriver() {
    std::lock_guard<std::mutex> lock(m_windowMutex);
    for (const auto& entry : m_surfaceWindows)
      ANativeWindow_release(entry.second);
    m_surfaceWindows.clear();
  }

  VkResult AndroidWsiDriver::createSurface(
          HWND                hWindow,
          PFN_vkGetInstanceProcAddr pfnVkGetInstanceProcAddr,
          VkInstance          instance,
          VkSurfaceKHR*       pSurface) {
    if (pSurface == nullptr || pfnVkGetInstanceProcAddr == nullptr ||
        instance == VK_NULL_HANDLE)
      return VK_ERROR_INITIALIZATION_FAILED;
    *pSurface = VK_NULL_HANDLE;
    ANativeWindow* window = rottr_wsi_android_window(hWindow);
    if (window == nullptr)
      return VK_ERROR_SURFACE_LOST_KHR;

    auto pfnVkCreateAndroidSurfaceKHR =
      reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
        pfnVkGetInstanceProcAddr(instance, "vkCreateAndroidSurfaceKHR"));

    if (!pfnVkCreateAndroidSurfaceKHR) {
      ANativeWindow_release(window);
      return VK_ERROR_FEATURE_NOT_PRESENT;
    }

    VkAndroidSurfaceCreateInfoKHR info = {
      VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
    info.window = window;

    const VkResult result =
      (*pfnVkCreateAndroidSurfaceKHR)(instance, &info, nullptr, pSurface);
    if (result != VK_SUCCESS) {
      ANativeWindow_release(window);
      return result;
    }

    try {
      std::lock_guard<std::mutex> lock(m_windowMutex);
      m_surfaceWindows.emplace(*pSurface, window);
    } catch (...) {
      auto destroySurface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(
        pfnVkGetInstanceProcAddr(instance, "vkDestroySurfaceKHR"));
      if (destroySurface != nullptr)
        destroySurface(instance, *pSurface, nullptr);
      *pSurface = VK_NULL_HANDLE;
      ANativeWindow_release(window);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
  }

  void AndroidWsiDriver::destroySurface(
          PFN_vkDestroySurfaceKHR pfnVkDestroySurfaceKHR,
          VkInstance instance,
          VkSurfaceKHR surface) {
    if (pfnVkDestroySurfaceKHR == nullptr)
      return;

    pfnVkDestroySurfaceKHR(instance, surface, nullptr);

    std::lock_guard<std::mutex> lock(m_windowMutex);
    const auto entry = m_surfaceWindows.find(surface);
    if (entry != m_surfaceWindows.end()) {
      ANativeWindow_release(entry->second);
      m_surfaceWindows.erase(entry);
    }
  }

}

#endif