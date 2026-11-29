#pragma once

// DXVK's Vulkan loader includes vulkan.h. Enable the Android platform
// declarations before that include so VkAndroidSurfaceCreateInfoKHR and
// vkCreateAndroidSurfaceKHR are available to this WSI backend.
#if defined(__ANDROID__) && !defined(VK_USE_PLATFORM_ANDROID_KHR)
#define VK_USE_PLATFORM_ANDROID_KHR 1
#endif

#include "../wsi_platform.h"

#include <android/native_window.h>
#include <mutex>
#include <unordered_map>

namespace dxvk::wsi {

  /**
   * \brief Android WSI driver.
   *
   * Maps a guest \c HWND to the process-wide \c ANativeWindow supplied by the
   * Android shell and creates a \c VkSurfaceKHR through
   * \c VK_KHR_android_surface. There is a single logical monitor whose size
   * and refresh rate come from the shell (the real display).
   */
  class AndroidWsiDriver : public WsiDriver {
  public:
    ~AndroidWsiDriver() override;

    // Platform
    virtual std::vector<const char *> getInstanceExtensions();

    // Monitor
    virtual HMONITOR getDefaultMonitor();

    virtual HMONITOR enumMonitors(uint32_t index);

    virtual HMONITOR enumMonitors(const LUID *adapterLUID[], uint32_t numLUIDs, uint32_t index);

    virtual bool getDisplayName(
            HMONITOR         hMonitor,
            WCHAR            (&Name)[32]);

    virtual bool getDesktopCoordinates(
            HMONITOR         hMonitor,
            RECT*            pRect);

    virtual bool getDisplayMode(
            HMONITOR         hMonitor,
            uint32_t         modeNumber,
            WsiMode*         pMode);

    virtual bool getCurrentDisplayMode(
            HMONITOR         hMonitor,
            WsiMode*         pMode);

    virtual bool getDesktopDisplayMode(
            HMONITOR         hMonitor,
            WsiMode*         pMode);

    virtual WsiEdidData getMonitorEdid(HMONITOR hMonitor);

    // Window

    virtual void getWindowSize(
            HWND      hWindow,
            uint32_t* pWidth,
            uint32_t* pWeight);

    virtual void resizeWindow(
            HWND             hWindow,
            DxvkWindowState* pState,
            uint32_t         width,
            uint32_t         weight);

    virtual void saveWindowState(
            HWND             hWindow,
            DxvkWindowState* pState,
            bool             saveStyle);

    virtual void restoreWindowState(
            HWND             hWindow,
            DxvkWindowState* pState,
            bool             restoreCoordinates);

    virtual bool setWindowMode(
            HMONITOR         hMonitor,
            HWND             hWindow,
            DxvkWindowState* pState,
      const WsiMode&         mode);

    virtual bool enterFullscreenMode(
            HMONITOR         hMonitor,
            HWND             hWindow,
            DxvkWindowState* pState,
            bool             modeSwitch);

    virtual bool leaveFullscreenMode(
            HWND             hWindow,
            DxvkWindowState* pState);

    virtual bool restoreDisplayMode();

    virtual HMONITOR getWindowMonitor(HWND hWindow);

    virtual bool isWindow(HWND hWindow);

    virtual bool isMinimized(HWND hWindow);

    virtual bool isOccluded(HWND hWindow);

    virtual void updateFullscreenWindow(
            HMONITOR hMonitor,
            HWND     hWindow,
            bool     forceTopmost);

    virtual VkResult createSurface(
            HWND                hWindow,
            PFN_vkGetInstanceProcAddr pfnVkGetInstanceProcAddr,
            VkInstance          instance,
            VkSurfaceKHR*       pSurface);

    virtual void destroySurface(
            PFN_vkDestroySurfaceKHR pfnVkDestroySurfaceKHR,
            VkInstance          instance,
            VkSurfaceKHR        surface);

  private:
    // Each surface owns one acquired native-window reference. DXVK releases it
    // through destroySurface after destroying the corresponding VkSurfaceKHR.
    std::mutex m_windowMutex;
    std::unordered_map<VkSurfaceKHR, ANativeWindow*> m_surfaceWindows;
  };

}