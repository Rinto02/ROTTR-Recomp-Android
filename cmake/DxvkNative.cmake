# DxvkNative.cmake
#
# Fetches the pinned DXVK Native release at configure time when no local source
# override is supplied, then builds it for Android arm64-v8a with the NDK.
# DXVK v3.2 is pinned to its upstream release commit; Android WSI patch anchors
# and the WsiDriver ABI are checked against this exact source revision.
# The Meson build runs through an ExternalProject and uses the generated cross file.
#
# Produces:
#   rottr::dxvk_d3d11  -> libdxvk_d3d11.so
#   rottr::dxvk_dxgi   -> libdxvk_dxgi.so
#
# Android enables this by default. Set -DROTTR_BUILD_DXVK=OFF to disable it, or
# set DXVK_SOURCE_DIR to a local checkout at the exact pinned revision.

include(ExternalProject)

function(rottr_add_dxvk_native)
  if(NOT ROTTR_BUILD_DXVK)
    return()
  endif()

  set(DXVK_PINNED_TAG "v3.2")
  set(DXVK_PINNED_COMMIT "1011dd97474a1c8c2608f3466429e4df45b36b7c")
  if(DXVK_SOURCE_DIR)
    if(NOT EXISTS "${DXVK_SOURCE_DIR}/meson.build")
      message(FATAL_ERROR "DXVK_SOURCE_DIR is set but does not contain meson.build: ${DXVK_SOURCE_DIR}")
    endif()
    set(_DXVK_SOURCE_DIR "${DXVK_SOURCE_DIR}")
  else()
    include(FetchContent)
    FetchContent_Declare(dxvk_native_source
      GIT_REPOSITORY https://github.com/doitsujin/dxvk.git
      GIT_TAG ${DXVK_PINNED_TAG}
      GIT_SHALLOW TRUE
      GIT_PROGRESS TRUE
    )
    FetchContent_GetProperties(dxvk_native_source)
    if(NOT dxvk_native_source_POPULATED)
      FetchContent_Populate(dxvk_native_source)
    endif()
    set(_DXVK_SOURCE_DIR "${dxvk_native_source_SOURCE_DIR}")
  endif()

  execute_process(
    COMMAND git -C "${_DXVK_SOURCE_DIR}" rev-parse HEAD
    RESULT_VARIABLE DXVK_REV_RESULT
    OUTPUT_VARIABLE DXVK_ACTUAL_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  if(NOT DXVK_REV_RESULT EQUAL 0 OR NOT DXVK_ACTUAL_COMMIT STREQUAL DXVK_PINNED_COMMIT)
    message(FATAL_ERROR
      "DXVK source must be pinned to ${DXVK_PINNED_TAG} (${DXVK_PINNED_COMMIT}); "
      "found '${DXVK_ACTUAL_COMMIT}' in ${_DXVK_SOURCE_DIR}")
  endif()
  set(DXVK_SOURCE_DIR "${_DXVK_SOURCE_DIR}")

  find_program(MESON_EXECUTABLE meson)
  if(NOT MESON_EXECUTABLE)
    message(FATAL_ERROR
      "DXVK: meson not found. The Android build needs DXVK for D3D11; install "
      "meson and glslang, or set -DROTTR_BUILD_DXVK=OFF for a no-graphics build.")
  endif()

  set(DXVK_BUILD_DIR "${CMAKE_BINARY_DIR}/dxvk-build")
  set(DXVK_CROSS "${CMAKE_BINARY_DIR}/dxvk-android-arm64.cross")
  set(DXVK_WSI_SRC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../runtime/dxvk_android/wsi/android")

  # Generate the meson cross file from the template using the active toolchain.
  set(C_COMPILER "${CMAKE_C_COMPILER}")
  set(CXX_COMPILER "${CMAKE_CXX_COMPILER}")
  set(C_ARGS "'-march=armv8-a'")
  set(CXX_ARGS "'-march=armv8-a'")
  # libandroid provides ANativeWindow_*; the rottr_wsi_android_* bridge lives in
  # librottr_android.so and is resolved at runtime, so keep shared-library
  # undefined symbols allowed (-z undefs overrides the NDK's --no-undefined).
  set(LINK_ARGS "'-llog', '-landroid', '-Wl,-z,undefs'")
  configure_file(
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/android-arm64.meson.cross.in"
    "${DXVK_CROSS}"
    @ONLY)

  # Copy the Android WSI backend into the DXVK tree and patch its meson files.
  execute_process(COMMAND ${CMAKE_COMMAND}
    -DDXVK_SRC=${DXVK_SOURCE_DIR}
    -DDXVK_ANDROID_WSI=${DXVK_WSI_SRC}
    -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/patch_dxvk.cmake"
    RESULT_VARIABLE DXVK_PATCH_RESULT)
  if(NOT DXVK_PATCH_RESULT EQUAL 0)
    message(FATAL_ERROR "DXVK Android WSI patch failed for pinned source ${DXVK_PINNED_TAG}")
  endif()

  set(DXVK_D3D11_SO "${DXVK_BUILD_DIR}/src/d3d11/libdxvk_d3d11.so")
  set(DXVK_DXGI_SO  "${DXVK_BUILD_DIR}/src/dxgi/libdxvk_dxgi.so")

  ExternalProject_Add(dxvk_native
    SOURCE_DIR        "${DXVK_SOURCE_DIR}"
    BINARY_DIR        "${DXVK_BUILD_DIR}"
    CONFIGURE_COMMAND "${MESON_EXECUTABLE}" setup "${DXVK_BUILD_DIR}"
                        "${DXVK_SOURCE_DIR}"
                        --cross-file "${DXVK_CROSS}"
                        -Denable_d3d11=true
                        -Denable_dxgi=true
                        -Denable_d3d10=false
                        -Denable_d3d8=false
                        -Denable_d3d9=false
                        -Dnative_sdl3=disabled
                        -Dnative_sdl2=disabled
                        -Dnative_glfw=disabled
    BUILD_COMMAND     "${MESON_EXECUTABLE}" compile -C "${DXVK_BUILD_DIR}" dxvk_d3d11 dxvk_dxgi
    INSTALL_COMMAND   ""
    BUILD_BYPRODUCTS  "${DXVK_D3D11_SO}" "${DXVK_DXGI_SO}"
    BUILD_ALWAYS      TRUE
    USES_TERMINAL_CONFIGURE TRUE
    USES_TERMINAL_BUILD     TRUE)

  add_library(rottr_dxvk_d3d11 SHARED IMPORTED GLOBAL)
  set_target_properties(rottr_dxvk_d3d11 PROPERTIES
    IMPORTED_LOCATION "${DXVK_D3D11_SO}")
  add_library(rottr_dxvk_dxgi SHARED IMPORTED GLOBAL)
  set_target_properties(rottr_dxvk_dxgi PROPERTIES
    IMPORTED_LOCATION "${DXVK_DXGI_SO}")

  add_dependencies(rottr_dxvk_d3d11 dxvk_native)
  add_dependencies(rottr_dxvk_dxgi  dxvk_native)
endfunction()