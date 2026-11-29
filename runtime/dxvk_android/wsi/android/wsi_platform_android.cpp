#if defined(DXVK_WSI_ANDROID)

#include "wsi_platform_android.h"

#include "../../util/util_error.h"
#include "../../util/util_string.h"

#include <android/native_window.h>

namespace dxvk::wsi {

  // Provided by the Android shell (android_main.cpp). Returns the
  // ANativeWindow associated with a guest HWND, or nullptr if none is set.
  extern "C" ANativeWindow* rottr_wsi_android_window(HWND hWindow);

  // Provided by the Android shell. Fills the real display size and refresh
  // rate. Returns false if the metrics are not available yet.
  extern "C" bool rottr_wsi_android_display(uint32_t* width, uint32_t* height,
                                            uint32_t* refreshNum,
                                            uint32_t* refreshDen);

  std::vector<const char *> AndroidWsiDriver::getInstanceExtensions() {
    return { VK_KHR_ANDROID_SURFACE_EXTENSION_NAME };
  }

  static bool createAndroidWsiDriver(WsiDriver **driver) {
    try {
      *driver = new AndroidWsiDriver();
    } catch (const DxvkError& e) {
      return false;
    }
    return true;
  }

  WsiBootstrap AndroidWSI = {
    "Android",
    createAndroidWsiDriver
  };

}

#endif