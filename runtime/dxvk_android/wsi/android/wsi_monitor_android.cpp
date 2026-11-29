#if defined(DXVK_WSI_ANDROID)

#include "wsi_platform_android.h"

#include "../../util/util_win32_compat.h"
#include "../../util/log/log.h"

#include <android/native_window.h>

namespace dxvk::wsi {

  extern "C" bool rottr_wsi_android_display(uint32_t* width, uint32_t* height,
                                            uint32_t* refreshNum,
                                            uint32_t* refreshDen);

  namespace {
    // A single synthetic monitor. Android exposes exactly one display to the
    // guest; its identity is irrelevant beyond being non-null and stable.
    int g_monitorToken = 0;
    HMONITOR androidMonitor() {
      return reinterpret_cast<HMONITOR>(&g_monitorToken);
    }

    void fillMode(WsiMode* pMode) {
      uint32_t w = 0, h = 0, rn = 0, rd = 0;
      if (!rottr_wsi_android_display(&w, &h, &rn, &rd)) {
        w = 1920;
        h = 1080;
        rn = 60;
        rd = 1;
      }
      pMode->width = w;
      pMode->height = h;
      pMode->refreshRate.numerator = rn;
      pMode->refreshRate.denominator = rd ? rd : 1;
      pMode->bitsPerPixel = 32;
      pMode->interlaced = false;
    }
  }

  HMONITOR AndroidWsiDriver::getDefaultMonitor() {
    return androidMonitor();
  }

  HMONITOR AndroidWsiDriver::enumMonitors(uint32_t index) {
    return index == 0 ? androidMonitor() : nullptr;
  }

  HMONITOR AndroidWsiDriver::enumMonitors(
          const LUID *adapterLUID[],
          uint32_t    numLUIDs,
          uint32_t    index) {
    return index == 0 ? androidMonitor() : nullptr;
  }

  bool AndroidWsiDriver::getDisplayName(
          HMONITOR         hMonitor,
          WCHAR            (&Name)[32]) {
    static const char kName[] = "Android Display";
    size_t i = 0;
    for (; i < sizeof(kName) - 1 && i < 31; ++i)
      Name[i] = static_cast<WCHAR>(kName[i]);
    Name[i] = 0;
    return true;
  }

  bool AndroidWsiDriver::getDesktopCoordinates(
          HMONITOR         hMonitor,
          RECT*            pRect) {
    uint32_t w = 0, h = 0, rn = 0, rd = 0;
    if (!rottr_wsi_android_display(&w, &h, &rn, &rd))
      w = h = 0;
    pRect->left = 0;
    pRect->top = 0;
    pRect->right = static_cast<LONG>(w);
    pRect->bottom = static_cast<LONG>(h);
    return true;
  }

  bool AndroidWsiDriver::getDisplayMode(
          HMONITOR         hMonitor,
          uint32_t         modeNumber,
          WsiMode*         pMode) {
    // Only mode 0 (the current mode) exists.
    if (modeNumber != 0)
      return false;
    fillMode(pMode);
    return true;
  }

  bool AndroidWsiDriver::getCurrentDisplayMode(
          HMONITOR         hMonitor,
          WsiMode*         pMode) {
    fillMode(pMode);
    return true;
  }

  bool AndroidWsiDriver::getDesktopDisplayMode(
          HMONITOR         hMonitor,
          WsiMode*         pMode) {
    fillMode(pMode);
    return true;
  }

  WsiEdidData AndroidWsiDriver::getMonitorEdid(HMONITOR hMonitor) {
    // Android does not expose EDID to applications; return an empty blob so
    // HDR/colorimetry is simply not advertised.
    return WsiEdidData { };
  }

}

#endif