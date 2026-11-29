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
    // The ANativeWindow size is owned by the Android window manager; a guest
    // resize is a no-op and the next frame simply uses the new surface size.
  }

  void AndroidWsiDriver::saveWindowState(
          HWND             hWindow,
          DxvkWindowState* pState,
          bool             saveStyle) {
  }

  void AndroidWsiDriver::restoreWindowState(
          HWND             hWindow,
          DxvkWindowState* pState,
          bool             restoreCoordinates) {
  }

  bool AndroidWsiDriver::setWindowMode(
          HMONITOR         hMonitor,
          HWND             hWindow,
          DxvkWindowState* pState,
    const WsiMode&         mode) {
    // Android always presents windowed; the requested mode is accepted.
    return true;
  }

  bool AndroidWsiDriver::enterFullscreenMode(
          HMONITOR         hMonitor,
          HWND             hWindow,
          DxvkWindowState* pState,
          bool             modeSwitch) {
    return true;
  }

  bool AndroidWsiDriver::leaveFullscreenMode(
          HWND             hWindow,
          DxvkWindowState* pState) {
    return true;
  }

  bool AndroidWsiDriver::restoreDisplayMode() {
    return true;
  }

  HMONITOR AndroidWsiDriver::getWindowMonitor(HWND hWindow) {
    return getDefaultMonitor();
  }

  bool AndroidWsiDriver::isWindow(HWND hWindow) {
    return hWindow != nullptr;
  }

  bool AndroidWsiDriver::isMinimized(HWND hWindow) {
    return false;
  }

  bool AndroidWsiDriver::isOccluded(HWND hWindow) {
    return false;
  }

  void AndroidWsiDriver::updateFullscreenWindow(
          HMONITOR hMonitor,
          HWND     hWindow,
          bool     forceTopmost) {
  }

  VkResult AndroidWsiDriver::createSurface(
          HWND                hWindow,
          PFN_vkGetInstanceProcAddr pfnVkGetInstanceProcAddr,
          VkInstance          instance,
          VkSurfaceKHR*       pSurface) {
    ANativeWindow* window = rottr_wsi_android_window(hWindow);
    if (window == nullptr)
      return VK_ERROR_SURFACE_LOST_KHR;

    auto pfnVkCreateAndroidSurfaceKHR =
      reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
        pfnVkGetInstanceProcAddr(instance, "vkCreateAndroidSurfaceKHR"));

    if (!pfnVkCreateAndroidSurfaceKHR)
      return VK_ERROR_FEATURE_NOT_PRESENT;

    VkAndroidSurfaceCreateInfoKHR info = {
      VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
    info.window = window;

    return (*pfnVkCreateAndroidSurfaceKHR)(instance, &info, nullptr, pSurface);
  }

}

#endif