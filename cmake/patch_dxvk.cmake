# patch_dxvk.cmake
#
# Configured-time helper invoked by DxvkNative.cmake. Copies the Android WSI
# backend into the (untracked) DXVK source tree and idempotently patches DXVK's
# meson files so the native build targets Android instead of SDL/GLFW:
#   * meson.build          -> define DXVK_WSI_ANDROID for Android builds
#   * src/wsi/meson.build   -> compile the android/ backend, skip SDL/GLFW deps
#
# All edits are guarded by marker strings so re-running CMake is a no-op.

if(NOT DEFINED DXVK_SRC OR NOT DEFINED DXVK_ANDROID_WSI)
  message(FATAL_ERROR "patch_dxvk.cmake: DXVK_SRC and DXVK_ANDROID_WSI required")
endif()

set(WASI_DST "${DXVK_SRC}/src/wsi/android")
file(MAKE_DIRECTORY "${WASI_DST}")
file(GLOB ANDROID_WSI_FILES "${DXVK_ANDROID_WSI}/*.cpp" "${DXVK_ANDROID_WSI}/*.h")
foreach(f ${ANDROID_WSI_FILES})
  file(COPY "${f}" DESTINATION "${WASI_DST}")
endforeach()

# ---- meson.build -----------------------------------------------------------
set(MESON_TOP "${DXVK_SRC}/meson.build")
file(READ "${MESON_TOP}" TOP)
string(FIND "${TOP}" "DXVK_WSI_ANDROID" ANDROID_MARK)
if(ANDROID_MARK EQUAL -1)
  # DXVK 3.2 has no mandatory SDL/GLFW guard. Add the Android WSI compile
  # definition next to the optional native backend dependency declarations.
  string(REPLACE
    "  lib_glfw = dependency('glfw3', required: get_option('native_glfw'))"
    "  lib_glfw = dependency('glfw3', required: get_option('native_glfw'))\n  if host_machine.system() == 'android'\n    compiler_args += ['-DDXVK_WSI_ANDROID']\n  endif"
    TOP "${TOP}")
  file(WRITE "${MESON_TOP}" "${TOP}")
endif()
string(FIND "${TOP}" "DXVK_WSI_ANDROID" ANDROID_VERIFY)
if(ANDROID_VERIFY EQUAL -1)
  message(FATAL_ERROR "DXVK Android WSI: could not enable the Android compile definition")
endif()

# ---- src/wsi/meson.build ---------------------------------------------------
set(MESON_WSI "${DXVK_SRC}/src/wsi/meson.build")
file(READ "${MESON_WSI}" WSI)
string(FIND "${WSI}" "android/wsi_platform_android.cpp" WSI_MARK)
if(WSI_MARK EQUAL -1)
  # Add the Android backend sources.
  string(REPLACE
    "wsi_deps = [ dep_displayinfo ]"
    "if host_machine.system() == 'android'\n  wsi_src += files(\n    'android/wsi_platform_android.cpp',\n    'android/wsi_window_android.cpp',\n    'android/wsi_monitor_android.cpp',\n  )\nendif\n\nwsi_deps = [ dep_displayinfo ]"
    WSI "${WSI}")
  # Skip the SDL/GLFW partial-dependency block on Android (those libs are not
  # present in the NDK sysroot).
  string(REPLACE
    "else\n  wsi_deps += [\n    lib_sdl3.partial_dependency(compile_args: true, includes: true),\n    lib_sdl2.partial_dependency(compile_args: true, includes: true),\n    lib_glfw.partial_dependency(compile_args: true, includes: true),\n  ]\nendif"
    "else\n  if host_machine.system() != 'android'\n    wsi_deps += [\n      lib_sdl3.partial_dependency(compile_args: true, includes: true),\n      lib_sdl2.partial_dependency(compile_args: true, includes: true),\n      lib_glfw.partial_dependency(compile_args: true, includes: true),\n    ]\n  endif\nendif"
    WSI "${WSI}")
  file(WRITE "${MESON_WSI}" "${WSI}")
endif()
string(FIND "${WSI}" "android/wsi_platform_android.cpp" WSI_VERIFY)
if(WSI_VERIFY EQUAL -1)
  message(FATAL_ERROR "DXVK Android WSI: Android source files were not added to src/wsi/meson.build")
endif()
# ---- Vulkan surface lifetime hook -----------------------------------------
# DXVK 3.2's Presenter destroys and recreates VkSurfaceKHR on
# VK_ERROR_SURFACE_LOST_KHR. Route destruction through WSI so Android can
# release the ANativeWindow reference associated with that exact surface.
set(WSI_PLATFORM_H "${DXVK_SRC}/src/wsi/wsi_platform.h")
file(READ "${WSI_PLATFORM_H}" PLATFORM_H)
string(FIND "${PLATFORM_H}" "virtual void destroySurface(" DESTROY_H_MARK)
if(DESTROY_H_MARK EQUAL -1)
  string(REPLACE
    "            VkSurfaceKHR*       pSurface) = 0;\n  };\n\n  struct WsiBootstrap"
    "            VkSurfaceKHR*       pSurface) = 0;\n\n    virtual void destroySurface(PFN_vkDestroySurfaceKHR pfn, VkInstance instance, VkSurfaceKHR surface) {\n      if (pfn) pfn(instance, surface, nullptr);\n    }\n  };\n\n  void destroySurface(PFN_vkDestroySurfaceKHR pfn, VkInstance instance, VkSurfaceKHR surface);\n\n  struct WsiBootstrap"
    PLATFORM_H "${PLATFORM_H}")
  string(FIND "${PLATFORM_H}" "virtual void destroySurface(" DESTROY_H_MARK)
  if(DESTROY_H_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not add WsiDriver surface destruction hook")
  endif()
  file(WRITE "${WSI_PLATFORM_H}" "${PLATFORM_H}")
endif()

set(WSI_PLATFORM_CPP "${DXVK_SRC}/src/wsi/wsi_platform.cpp")
file(READ "${WSI_PLATFORM_CPP}" PLATFORM_CPP)
string(FIND "${PLATFORM_CPP}" "s_driver->destroySurface" DESTROY_CPP_MARK)
if(DESTROY_CPP_MARK EQUAL -1)
  string(REPLACE
    "    return s_driver->createSurface(hWindow, pfnVkGetInstanceProcAddr, instance, pSurface);\n  }"
    "    return s_driver->createSurface(hWindow, pfnVkGetInstanceProcAddr, instance, pSurface);\n  }\n\n  void destroySurface(PFN_vkDestroySurfaceKHR pfn, VkInstance instance, VkSurfaceKHR surface) {\n    s_driver->destroySurface(pfn, instance, surface);\n  }"
    PLATFORM_CPP "${PLATFORM_CPP}")
  string(FIND "${PLATFORM_CPP}" "s_driver->destroySurface" DESTROY_CPP_MARK)
  if(DESTROY_CPP_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not add surface destruction dispatch")
  endif()
  file(WRITE "${WSI_PLATFORM_CPP}" "${PLATFORM_CPP}")
endif()

set(PRESENTER_CPP "${DXVK_SRC}/src/dxvk/dxvk_presenter.cpp")
file(READ "${PRESENTER_CPP}" PRESENTER)
string(FIND "${PRESENTER}" "wsi::destroySurface(m_vki->vkDestroySurfaceKHR" PRESENTER_MARK)
if(PRESENTER_MARK EQUAL -1)
  string(REPLACE
    "#include \"../wsi/wsi_window.h\""
    "#include \"../wsi/wsi_window.h\"\n#include \"../wsi/wsi_platform.h\""
    PRESENTER "${PRESENTER}")
  string(REPLACE
    "    m_vki->vkDestroySurfaceKHR(m_vki->instance(), m_surface, nullptr);"
    "    wsi::destroySurface(m_vki->vkDestroySurfaceKHR, m_vki->instance(), m_surface);"
    PRESENTER "${PRESENTER}")
  string(FIND "${PRESENTER}" "wsi::destroySurface(m_vki->vkDestroySurfaceKHR" PRESENTER_MARK)
  if(PRESENTER_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not route Presenter surface destruction")
  endif()
  file(WRITE "${PRESENTER_CPP}" "${PRESENTER}")
endif()

# ---- guest swapchain activation hook --------------------------------------
# Once DXVK has created its real swapchain, stop the separate diagnostic
# Vulkan renderer. Keep the Java ANativeWindow reference alive so DXVK can
# recreate its surface after Android rotation or Surface replacement.
set(PRESENTER_CPP "${DXVK_SRC}/src/dxvk/dxvk_presenter.cpp")
file(READ "${PRESENTER_CPP}" PRESENTER)
string(FIND "${PRESENTER}" "rottr_wsi_android_guest_swapchain_created" GUEST_SWAPCHAIN_HOOK_MARK)
if(GUEST_SWAPCHAIN_HOOK_MARK EQUAL -1)
  string(REPLACE
    "namespace dxvk {"
    "#if defined(DXVK_WSI_ANDROID)\nextern \"C\" void rottr_wsi_android_guest_swapchain_created();\n#endif\n\nnamespace dxvk {"
    PRESENTER "${PRESENTER}")
  string(REPLACE
    "    // Import actual swap chain images"
    "#if defined(DXVK_WSI_ANDROID)\n    rottr_wsi_android_guest_swapchain_created();\n#endif\n\n    // Import actual swap chain images"
    PRESENTER "${PRESENTER}")
  string(FIND "${PRESENTER}" "rottr_wsi_android_guest_swapchain_created();" GUEST_SWAPCHAIN_HOOK_MARK)
  if(GUEST_SWAPCHAIN_HOOK_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not add guest swapchain activation hook")
  endif()
  file(WRITE "${PRESENTER_CPP}" "${PRESENTER}")
endif()

# ---- first game Present hook ----------------------------------------------
# The diagnostic renderer is not the game. Only a frame that DXVK presents for
# the guest swapchain may report BOOT_OK, so the presenter notifies the runtime
# on every presentImage call and the runtime logs the marker once.
set(PRESENTER_CPP "${DXVK_SRC}/src/dxvk/dxvk_presenter.cpp")
file(READ "${PRESENTER_CPP}" PRESENTER)
string(FIND "${PRESENTER}" "rottr_wsi_android_frame_presented" FRAME_HOOK_MARK)
if(FRAME_HOOK_MARK EQUAL -1)
  string(FIND "${PRESENTER}" "    PresenterSync& currSync = m_semaphores.at(m_frameIndex);" FRAME_ANCHOR_MARK)
  if(FRAME_ANCHOR_MARK EQUAL -1)
    message(WARNING
      "DXVK Android WSI: Presenter::presentImage anchor not found; "
      "BOOT_OK will not be emitted for the game's first frame")
  else()
    string(REPLACE
      "#if defined(DXVK_WSI_ANDROID)\nextern \"C\" void rottr_wsi_android_guest_swapchain_created();\n#endif"
      "#if defined(DXVK_WSI_ANDROID)\nextern \"C\" void rottr_wsi_android_guest_swapchain_created();\nextern \"C\" void rottr_wsi_android_frame_presented();\n#endif"
      PRESENTER "${PRESENTER}")
    string(REPLACE
      "    PresenterSync& currSync = m_semaphores.at(m_frameIndex);"
      "#if defined(DXVK_WSI_ANDROID)\n    rottr_wsi_android_frame_presented();\n#endif\n\n    PresenterSync& currSync = m_semaphores.at(m_frameIndex);"
      PRESENTER "${PRESENTER}")
    string(FIND "${PRESENTER}" "    rottr_wsi_android_frame_presented();" FRAME_HOOK_MARK)
    string(FIND "${PRESENTER}" "extern \"C\" void rottr_wsi_android_frame_presented();" FRAME_DECL_MARK)
    if(FRAME_HOOK_MARK EQUAL -1 OR FRAME_DECL_MARK EQUAL -1)
      message(WARNING
        "DXVK Android WSI: could not add the first-frame Present hook")
    else()
      file(WRITE "${PRESENTER_CPP}" "${PRESENTER}")
    endif()
  endif()
endif()
# ---- src/wsi/wsi_platform.h + wsi_platform.cpp -----------------------------
# Compiling the Android files is not enough: register Android in the WSI
# bootstrap list so DXVK_WSI_DRIVER=Android can select it.
set(WSI_PLATFORM_H "${DXVK_SRC}/src/wsi/wsi_platform.h")
file(READ "${WSI_PLATFORM_H}" PLATFORM_H)
string(FIND "${PLATFORM_H}" "extern WsiBootstrap AndroidWSI;" PLATFORM_H_MARK)
if(PLATFORM_H_MARK EQUAL -1)
  string(REPLACE
    "#if defined(DXVK_WSI_WAYLAND)\n  extern WsiBootstrap WaylandWSI;\n#endif\n\n  void init();"
    "#if defined(DXVK_WSI_WAYLAND)\n  extern WsiBootstrap WaylandWSI;\n#endif\n#if defined(DXVK_WSI_ANDROID)\n  extern WsiBootstrap AndroidWSI;\n#endif\n\n  void init();"
    PLATFORM_H "${PLATFORM_H}")
  string(FIND "${PLATFORM_H}" "extern WsiBootstrap AndroidWSI;" PLATFORM_H_MARK)
  if(PLATFORM_H_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not patch wsi_platform.h")
  endif()
  file(WRITE "${WSI_PLATFORM_H}" "${PLATFORM_H}")
endif()

set(WSI_PLATFORM_CPP "${DXVK_SRC}/src/wsi/wsi_platform.cpp")
file(READ "${WSI_PLATFORM_CPP}" PLATFORM_CPP)
string(FIND "${PLATFORM_CPP}" "&AndroidWSI" PLATFORM_CPP_MARK)
if(PLATFORM_CPP_MARK EQUAL -1)
  string(REPLACE
    "#if defined(DXVK_WSI_WAYLAND)\n    &WaylandWSI,\n#endif\n  };"
    "#if defined(DXVK_WSI_WAYLAND)\n    &WaylandWSI,\n#endif\n#if defined(DXVK_WSI_ANDROID)\n    &AndroidWSI,\n#endif\n  };"
    PLATFORM_CPP "${PLATFORM_CPP}")
  string(FIND "${PLATFORM_CPP}" "&AndroidWSI" PLATFORM_CPP_MARK)
  if(PLATFORM_CPP_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not register AndroidWSI bootstrap")
  endif()
  file(WRITE "${WSI_PLATFORM_CPP}" "${PLATFORM_CPP}")
endif()
