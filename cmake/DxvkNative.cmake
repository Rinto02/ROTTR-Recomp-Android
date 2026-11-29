# DxvkNative.cmake
#
# Builds DXVK (native flavor) for Android arm64-v8a with the NDK and exposes the
# resulting D3D11/DXGI shared libraries to the main target. DXVK is meson-based,
# so this drives `meson setup` / `meson compile` through an ExternalProject using
# a generated Android cross file. The DXVK sources live in the untracked
# `bin_input/dxvk source` directory (DXVK_SOURCE_DIR); they are never committed.
#
# Produces:
#   rottr::dxvk_d3d11  -> libdxvk_d3d11.so
#   rottr::dxvk_dxgi   -> libdxvk_dxgi.so
#
# Enable with -DROTTR_BUILD_DXVK=ON and point -DDXVK_SOURCE_DIR at the checkout.

include(ExternalProject)

function(rottr_add_dxvk_native)
  if(NOT ROTTR_BUILD_DXVK)
    return()
  endif()

  if(NOT DEFINED DXVK_SOURCE_DIR OR NOT EXISTS "${DXVK_SOURCE_DIR}/meson.build")
    message(WARNING "DXVK: ROTTR_BUILD_DXVK=ON but DXVK_SOURCE_DIR is not a DXVK checkout; skipping.")
    return()
  endif()

  find_program(MESON_EXECUTABLE meson)
  if(NOT MESON_EXECUTABLE)
    message(WARNING "DXVK: meson not found; skipping DXVK build.")
    return()
  endif()

  set(DXVK_BUILD_DIR "${CMAKE_BINARY_DIR}/dxvk-build")
  set(DXVK_CROSS "${CMAKE_BINARY_DIR}/dxvk-android-arm64.cross")
  set(DXVK_WSI_SRC "${CMAKE_CURRENT_LIST_DIR}/../runtime/dxvk_android/wsi/android")

  # Generate the meson cross file from the template using the active toolchain.
  set(C_ARGS "'-march=armv8-a'")
  set(CXX_ARGS "'-march=armv8-a'")
  set(LINK_ARGS "'-llog'")
  configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/android-arm64.meson.cross.in"
    "${DXVK_CROSS}"
    @ONLY)

  # Copy the Android WSI backend into the DXVK tree and patch its meson files.
  execute_process(COMMAND ${CMAKE_COMMAND}
    -DDXVK_SRC=${DXVK_SOURCE_DIR}
    -DDXVK_ANDROID_WSI=${DXVK_WSI_SRC}
    -P "${CMAKE_CURRENT_LIST_DIR}/patch_dxvk.cmake")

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