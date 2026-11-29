# patch_dxvk.cmake
#
# Configured-time helper invoked by DxvkNative.cmake. Copies the Android WSI
# backend into the (untracked) DXVK source tree and idempotently patches DXVK's
# meson files so the native build targets Android instead of SDL/GLFW:
#   * meson.build          -> define DXVK_WSI_ANDROID, drop the SDL/GLFW error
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
  # Make the SDL/GLFW requirement conditional on a non-Android host.
  string(REPLACE
    "  if (not lib_sdl3.found() and not lib_sdl2.found() and not lib_glfw.found())\n    error('SDL3, SDL2, or GLFW are required to build dxvk-native')\n  endif"
    "  if (not lib_sdl3.found() and not lib_sdl2.found() and not lib_glfw.found() and host_machine.system() != 'android')\n    error('SDL3, SDL2, or GLFW are required to build dxvk-native')\n  endif\n  if host_machine.system() == 'android'\n    compiler_args += ['-DDXVK_WSI_ANDROID']\n  endif"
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
# ---- src/wsi/wsi_platform.h + wsi_platform.cpp -----------------------------
# Compiling the Android files is not enough: register Android in the WSI
# bootstrap list so DXVK_WSI_DRIVER=Android can select it.
set(WSI_PLATFORM_H "${DXVK_SRC}/src/wsi/wsi_platform.h")
file(READ "${WSI_PLATFORM_H}" PLATFORM_H)
string(FIND "${PLATFORM_H}" "extern WsiBootstrap AndroidWSI;" PLATFORM_H_MARK)
if(PLATFORM_H_MARK EQUAL -1)
  string(REPLACE
    "#if defined(DXVK_WSI_GLFW)\n  extern WsiBootstrap GlfwWSI;\n#endif\n\n  void init();"
    "#if defined(DXVK_WSI_GLFW)\n  extern WsiBootstrap GlfwWSI;\n#endif\n#if defined(DXVK_WSI_ANDROID)\n  extern WsiBootstrap AndroidWSI;\n#endif\n\n  void init();"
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
    "#if defined(DXVK_WSI_GLFW)\n    &GlfwWSI,\n#endif\n  };"
    "#if defined(DXVK_WSI_GLFW)\n    &GlfwWSI,\n#endif\n#if defined(DXVK_WSI_ANDROID)\n    &AndroidWSI,\n#endif\n  };"
    PLATFORM_CPP "${PLATFORM_CPP}")
  string(FIND "${PLATFORM_CPP}" "&AndroidWSI" PLATFORM_CPP_MARK)
  if(PLATFORM_CPP_MARK EQUAL -1)
    message(FATAL_ERROR "DXVK Android WSI: could not register AndroidWSI bootstrap")
  endif()
  file(WRITE "${WSI_PLATFORM_CPP}" "${PLATFORM_CPP}")
endif()
