cmake_minimum_required(VERSION 3.22)
project(rottr_recomp C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# An Android-targeting compiler without an NDK sysroot can still build the
# portable core and host unit tests, but cannot package the JNI/DXVK targets.
if(ANDROID AND NOT CMAKE_CROSSCOMPILING AND NOT CMAKE_ANDROID_NDK)
    set(ROTTR_ANDROID_HOST_TESTS ON CACHE BOOL "Build portable core + host tests for Android-targeting host compilers" FORCE)
endif()

# F1: DXVK Native is fetched at configure time and enabled by default on Android.
if(ANDROID)
    set(_ROTTR_BUILD_DXVK_DEFAULT ON)
else()
    set(_ROTTR_BUILD_DXVK_DEFAULT OFF)
endif()
option(ROTTR_BUILD_DXVK "Build pinned DXVK Native for Android arm64 and link it in" ${_ROTTR_BUILD_DXVK_DEFAULT})
unset(_ROTTR_BUILD_DXVK_DEFAULT)
set(DXVK_SOURCE_DIR "" CACHE PATH "Optional local DXVK v3.2 checkout override; empty fetches the pinned source")

# F2: generate COM thunks from the mingw-w64 D3D11/DXGI headers at configure
# time. Missing headers are explicit: the runtime builds without COM thunks and
# records the exact user-supplied dependency instead of silently using an empty table.
set(COM_HEADER_DIR "${CMAKE_CURRENT_LIST_DIR}/bin_input" CACHE PATH "mingw d3d11/dxgi headers")
set(COM_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
set(COM_GEN_SRC "")
find_program(PYTHON3_EXECUTABLE NAMES python3 python)
set(COM_HAS_HEADERS TRUE)
foreach(_com_header d3d11.h dxgi.h)
    if(NOT EXISTS "${COM_HEADER_DIR}/${_com_header}")
        set(COM_HAS_HEADERS FALSE)
    endif()
endforeach()
if(NOT COM_HAS_HEADERS)
    if(ANDROID AND NOT ROTTR_ANDROID_HOST_TESTS)
        message(FATAL_ERROR "mingw-w64 D3D11/DXGI headers are missing from bin_input/; "
                "the Android graphics build requires them for COM thunk generation. "
                "Owner input for K1.6: place the headers in bin_input/.")
    else()
        message(WARNING "NO HEADERS: COM thunks disabled")
    endif()
elseif(NOT PYTHON3_EXECUTABLE)
    message(WARNING "Python3 not found: COM thunks disabled")
else()
    execute_process(COMMAND ${PYTHON3_EXECUTABLE}
        "${CMAKE_CURRENT_LIST_DIR}/tools/gen_com_thunks.py"
        --headers-dir "${COM_HEADER_DIR}" --out-dir "${COM_GEN_DIR}"
        RESULT_VARIABLE COM_GEN_RESULT)
    if(NOT COM_GEN_RESULT EQUAL 0)
        message(FATAL_ERROR "COM thunk generator failed (exit ${COM_GEN_RESULT})")
    endif()
    if(NOT EXISTS "${COM_GEN_DIR}/com_thunks_gen.cpp")
        message(FATAL_ERROR "COM thunk generator did not produce com_thunks_gen.cpp")
    endif()
    set(COM_GEN_SRC "${COM_GEN_DIR}/com_thunks_gen.cpp")
    # S34: native entry points that let host code call a guest-implemented COM
    # interface through the x64 executor.
    set(COM_HOST_GEN_SRC "${COM_GEN_DIR}/com_host_thunks_gen.cpp")
endif()
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_FORMATTER OFF CACHE BOOL "" FORCE)
# Tarballs instead of git clones: git refuses to operate on a checkout under
# /storage/emulated/0 (FUSE "dubious ownership") and the pinned hashes make the
# dependency immutable.
FetchContent_Declare(
    zydis
    URL https://github.com/zyantific/zydis/archive/refs/tags/v4.1.1.tar.gz
    URL_HASH SHA256=45c6d4d499a1cc80780f7834747c637509777c01dca1e98c5e7c0bfaccdb1514
)
# Zydis' tarball has no submodule for zycore, so fetch the exact zycore
# commit its v4.1.1 tag points at and hand it over explicitly.
FetchContent_Declare(
    zycore
    URL https://github.com/zyantific/zycore-c/archive/0b2432ced0884fd152b471d97ecf0258ff4d859f.tar.gz
    URL_HASH SHA256=698e4623e661db312eb9da327519f53f0a9dd7fbbfacf02159687bca62369467
)
FetchContent_MakeAvailable(zycore)
set(ZYAN_ZYCORE_PATH "${zycore_SOURCE_DIR}" CACHE PATH "" FORCE)
FetchContent_MakeAvailable(zydis)

# B6: Berkeley SoftFloat for x87 80-bit (extF80) arithmetic.
FetchContent_Declare(
    softfloat
    URL https://github.com/ucb-bar/berkeley-softfloat-3/archive/afdc157e71f0d97508301ac0965defead49c679b.tar.gz
    URL_HASH SHA256=fe5b8f89b44a706c16d1b780dbc8ea119f6e341c3b8d3b3e0952e0e98ba5a829
)
FetchContent_MakeAvailable(softfloat)
if(NOT TARGET softfloat)
    # Berkeley SoftFloat 3e ships Makefiles rather than CMake metadata.
    # Build its generic sources with the x86-64 NaN specialization used by
    # the emulated Windows guest, independent of the host CPU architecture.
    file(READ "${softfloat_SOURCE_DIR}/build/Linux-x86_64-GCC/Makefile"
         SOFTFLOAT_MAKEFILE)
    function(rottr_softfloat_objects section source_subdir output_var)
        string(FIND "${SOFTFLOAT_MAKEFILE}" "${section} =" section_start)
        if(section_start EQUAL -1)
            message(FATAL_ERROR "SoftFloat Makefile is missing ${section}")
        endif()
        string(SUBSTRING "${SOFTFLOAT_MAKEFILE}" ${section_start} -1 section_text)
        string(FIND "${section_text}" "\n\n" section_end)
        if(section_end EQUAL -1)
            message(FATAL_ERROR "Could not parse SoftFloat ${section}")
        endif()
        string(SUBSTRING "${section_text}" 0 ${section_end} section_block)
        string(REGEX MATCHALL "[A-Za-z0-9_]+[$][(]OBJ[)]" object_tokens
               "${section_block}")
        set(object_sources)
        foreach(object IN LISTS object_tokens)
            string(REPLACE "$(OBJ)" "" object_name "${object}")
            if(source_subdir STREQUAL "")
                list(APPEND object_sources
                    "${softfloat_SOURCE_DIR}/source/${object_name}.c")
            else()
                list(APPEND object_sources
                    "${softfloat_SOURCE_DIR}/source/${source_subdir}/${object_name}.c")
            endif()
        endforeach()
        set(${output_var} "${object_sources}" PARENT_SCOPE)
    endfunction()
    rottr_softfloat_objects(OBJS_PRIMITIVES "" SOFTFLOAT_PRIMITIVE_SOURCES)
    rottr_softfloat_objects(OBJS_SPECIALIZE "8086-SSE" SOFTFLOAT_SPECIALIZE_SOURCES)
    rottr_softfloat_objects(OBJS_OTHERS "" SOFTFLOAT_OTHER_SOURCES)
    add_library(softfloat STATIC
        ${SOFTFLOAT_PRIMITIVE_SOURCES}
        ${SOFTFLOAT_SPECIALIZE_SOURCES}
        ${SOFTFLOAT_OTHER_SOURCES})
    target_include_directories(softfloat PUBLIC
        "${softfloat_SOURCE_DIR}/source/include"
        "${softfloat_SOURCE_DIR}/source/8086-SSE"
        "${softfloat_SOURCE_DIR}/build/Linux-x86_64-GCC")
    target_compile_definitions(softfloat PUBLIC
        SOFTFLOAT_FAST_INT64
        SOFTFLOAT_ROUND_ODD
        SOFTFLOAT_FAST_DIV32TO16
        SOFTFLOAT_FAST_DIV64TO32
        INLINE_LEVEL=5)
    set_target_properties(softfloat PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# Portable part: guest state, Remill helpers, Win32 stubs and runtime probes.
add_library(rottr_core STATIC
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/guest.c
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/guest_mem.c
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/pe_loader.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/se_unwind.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/exception_dispatch.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/native_helpers.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/dxvk_caps_shim.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/dxvk_probe.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/swapchain_policy.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/render_config.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/remill_intrinsics.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_stubs.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_cpu_backend.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_runtime.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_decoder.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_decode.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_exec.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_interpreter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/x64_bridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/boot_report.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/kuser_shared.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/census.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/pe_inspect.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_host.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_user.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_extra.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/crypto.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/bcrypt_host.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/gdi_host.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/voice_mixer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/waveout.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_locale.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/saf_fs.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/settings.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_registry.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_window.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_com.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_net.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/input/directinput_host.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/http_bridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/win32_system.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/import_report.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/arm64_emitter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/arm64_code_buffer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/arm64_block_translator.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/arm64_translator_runtime.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/arm64_block_cache.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/fex_probe.cpp
    ${ROTTR_FEX_SOURCES}
)
target_include_directories(rottr_core PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/runtime/include
    ${softfloat_SOURCE_DIR}/source/include)
# win32_extra.cpp includes the shared audio host headers from runtime/src/audio.
target_include_directories(rottr_core PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src)
target_compile_options(rottr_core PRIVATE -Wall -Wextra -Werror)
execute_process(COMMAND git rev-parse --short=8 HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
    OUTPUT_VARIABLE ROTTR_BUILD_SHA OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT ROTTR_BUILD_SHA)
    set(ROTTR_BUILD_SHA "unknown")
endif()
# Only fex_probe.cpp sees the commit id, so a new commit recompiles one file.
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/runtime/src/fex_probe.cpp
    PROPERTIES COMPILE_DEFINITIONS ROTTR_BUILD_SHA="${ROTTR_BUILD_SHA}")
target_link_libraries(rottr_core PUBLIC Zydis softfloat ${CMAKE_DL_LIBS})
if(ROTTR_ANDROID_HOST_TESTS)
    # This host build lacks the NDK's liblog and Android modules; use portable fallbacks.
    target_compile_definitions(rottr_core PUBLIC ROTTR_HOST_BUILD=1)
endif()
# B2: run guest code through the Zydis-driven executor by default. Configure
# with -DROTTR_X64_EXEC=OFF to fall back to the old interpreter/translator.
option(ROTTR_X64_EXEC "Use the x64_exec executor in runX64Backend" ON)
if(ROTTR_X64_EXEC)
    target_compile_definitions(rottr_core PUBLIC ROTTR_X64_EXEC=1)
endif()
# S32: optional FEXCore backend. Set ROTTR_CPU_BACKEND=fex to link FEXCore and
# build the adapter (fex_backend.cpp). This is a new third-party dependency: the
# owner accepted it; do not flip it silently. The adapter currently refuses to
# run (UnsupportedInstruction) because FEXCore needs the guest memory mapping
# registered before it can execute a guest block; linking the core alone does
# not make it a working CPU backend.
set(ROTTR_CPU_BACKEND "" CACHE STRING "CPU backend: empty (default builtin executor) or fex")
set(ROTTR_FEX_SOURCE_DIR "" CACHE PATH "Path to FEXCore checkout; required when ROTTR_CPU_BACKEND=fex")
if(ROTTR_CPU_BACKEND STREQUAL "fex")
    if(NOT ROTTR_FEX_SOURCE_DIR)
        message(FATAL_ERROR "ROTTR_CPU_BACKEND=fex requires ROTTR_FEX_SOURCE_DIR to point at a FEXCore checkout")
    endif()
    target_compile_definitions(rottr_core PUBLIC ROTTR_CPU_BACKEND_FEX=1)
    list(APPEND ROTTR_FEX_SOURCES
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/fex_backend.cpp)

    # FEXCore is a large third-party C++20 project. Its CMake refuses Android
    # hosts outright, but the core itself builds with the Android NDK (proven
    # on this device): cmake/fexcore-android.patch relaxes that one platform
    # check. The FEX source is NOT committed here; point ROTTR_FEX_SOURCE_DIR
    # at a checked-out copy (FEX repo root, with submodules).
    if(NOT EXISTS "${ROTTR_FEX_SOURCE_DIR}/FEXCore/CMakeLists.txt")
        message(FATAL_ERROR "ROTTR_FEX_SOURCE_DIR must be the FEX repo root "
            "(it contains FEXCore/)")
    endif()
    find_package(Git QUIET)
    execute_process(
        COMMAND git apply --reverse --check
            ${CMAKE_CURRENT_LIST_DIR}/cmake/fexcore-android.patch
        WORKING_DIRECTORY ${ROTTR_FEX_SOURCE_DIR}
        RESULT_VARIABLE FEX_PATCH_PRESENT
        OUTPUT_QUIET ERROR_QUIET)
    if(NOT FEX_PATCH_PRESENT EQUAL 0)
        execute_process(
            COMMAND git apply ${CMAKE_CURRENT_LIST_DIR}/cmake/fexcore-android.patch
            WORKING_DIRECTORY ${ROTTR_FEX_SOURCE_DIR}
            RESULT_VARIABLE FEX_PATCH_RESULT
            ERROR_VARIABLE FEX_PATCH_ERROR)
        if(NOT FEX_PATCH_RESULT EQUAL 0)
            message(FATAL_ERROR "Could not apply the Android host patch to "
                "FEXCore: ${FEX_PATCH_ERROR}")
        endif()
        message(STATUS "FEXCore: applied the Android host patch")
    endif()
    message(WARNING "ROTTR_CPU_BACKEND=fex: the FEXCore adapter cannot register "
        "guest memory yet, so runOnActiveCpuBackend reports UnsupportedInstruction "
        "for every guest block. tools/fex_spike measures the core itself.")
    set(BUILD_FEXCONFIG OFF CACHE BOOL "" FORCE)
    set(ENABLE_GDB_SYMBOLS OFF CACHE BOOL "" FORCE)
    # FEX's glibc jemalloc shim does not build against bionic; the dummy
    # allocator target provides the same symbols.
    set(ENABLE_JEMALLOC_GLIBC_ALLOC OFF CACHE BOOL "" FORCE)
    set(ENABLE_FEX_ALLOCATOR OFF CACHE BOOL "" FORCE)
    # FEX's unittests need NASM; we only want the core library.
    set(_rottr_build_testing ${BUILD_TESTING})
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    add_subdirectory(${ROTTR_FEX_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/fex-core)
    set(BUILD_TESTING ${_rottr_build_testing} CACHE BOOL "" FORCE)
    # FEXCore is a static archive whose own dependencies live in FEXCore_Base
    # (allocator, config, logging) plus fmt/unordered_dense; link both.
    target_link_libraries(rottr_core PUBLIC FEXCore FEXCore_Base JemallocDummy)
    target_include_directories(rottr_core PUBLIC
        ${ROTTR_FEX_SOURCE_DIR}/FEXCore/include)

    # S32: throughput spike. Runs an identity-mapped loop on the real core.
    # Off by default: it still crashes inside FEXCore's host-feature detection
    # on bionic's libc++ (fextl/functional.h move_only_function static assert),
    # so enabling it must be a deliberate debugging step, not the default build.
    option(ROTTR_FEX_SPIKE "Build the crashing FEXCore throughput spike" OFF)
    if(ROTTR_FEX_SPIKE)
    add_executable(fex_spike tools/fex_spike.cpp)
    target_link_libraries(fex_spike PRIVATE FEXCore FEXCore_Base Common JemallocDummy)
    target_include_directories(fex_spike PRIVATE
        ${ROTTR_FEX_SOURCE_DIR}/FEXCore/include)
    set_target_properties(fex_spike PROPERTIES CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(fex_spike PRIVATE -Wall -Wextra)
    endif()
    endif()
endif()
set_target_properties(rottr_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# S34: build the COM proxy and its host-to-guest callback thunks into the
# portable core on an AArch64 host, so the callback path is host-testable.
# The Android build below keeps compiling them into rottr_runtime.
set(ROTTR_COM_HOST_BUILD OFF)
if(COM_GEN_SRC AND ROTTR_ANDROID_HOST_TESTS AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    enable_language(ASM)
    target_sources(rottr_core PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/com_proxy.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/com_coverage.cpp
        ${COM_GEN_SRC}
        ${COM_HOST_GEN_SRC}
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/aapcs64_call.S)
    target_include_directories(rottr_core PRIVATE ${COM_GEN_DIR})
    target_compile_definitions(rottr_core PUBLIC ROTTR_HAVE_COM_GEN=1)
    set(ROTTR_COM_HOST_BUILD ON)
endif()

if(ANDROID AND NOT ROTTR_ANDROID_HOST_TESTS)
    set(COM_AAPCS_SRC "")
    if(COM_GEN_SRC)
        if(NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
            message(FATAL_ERROR "Generated COM proxy calls require Android arm64-v8a (AAPCS64)")
        endif()
        enable_language(ASM)
        set(COM_AAPCS_SRC ${CMAKE_CURRENT_LIST_DIR}/runtime/src/aapcs64_call.S)
    endif()
    add_library(rottr_runtime STATIC
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/graphics.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/dxgi_vk_format.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/dxbc_shader.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/d3d11_device.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/d3d11_host.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/dxgi_behavior.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/bc_decode.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/d3d11_dispatch.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/vulkan_backend.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/audio.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/audio_mix.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/guest_audio_structs.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/xaudio_host.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/wasapi_host.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/dsound_host.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/input/input.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/input/xinput_host.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/input/touch_controls.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/video/video.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/performance.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/com_dispatch_stub.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/com_proxy.cpp
        ${CMAKE_CURRENT_LIST_DIR}/runtime/src/com_coverage.cpp
        ${COM_GEN_SRC}
        ${COM_HOST_GEN_SRC}
        ${COM_AAPCS_SRC}
    )
    target_include_directories(rottr_runtime PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}/runtime/include ${CMAKE_CURRENT_LIST_DIR}/runtime/src)
    if(COM_GEN_SRC)
        target_include_directories(rottr_runtime PRIVATE ${COM_GEN_DIR})
        target_compile_definitions(rottr_runtime PRIVATE ROTTR_HAVE_COM_GEN=1)
    endif()
    target_link_libraries(rottr_runtime PUBLIC rottr_core)

    # vkd3d-shader is the DXBC -> SPIR-V compiler. Keep the build usable for
    # developers without the optional library, but never fake successful translation.
    find_path(VKD3D_SHADER_INCLUDE_DIR vkd3d_shader.h)
    find_library(VKD3D_SHADER_LIBRARY NAMES vkd3d-shader vkd3d_shader)
    if(VKD3D_SHADER_INCLUDE_DIR AND VKD3D_SHADER_LIBRARY)
        target_include_directories(rottr_runtime PRIVATE ${VKD3D_SHADER_INCLUDE_DIR})
        target_link_libraries(rottr_runtime PRIVATE ${VKD3D_SHADER_LIBRARY})
        target_compile_definitions(rottr_runtime PRIVATE ROTTR_HAS_VKD3D_SHADER=1)
    endif()
    target_compile_options(rottr_runtime PRIVATE -Wall -Wextra -Werror)
    set_target_properties(rottr_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_library(rottr_android SHARED ${CMAKE_CURRENT_LIST_DIR}/runtime/src/jni_bridge.cpp
                                       ${CMAKE_CURRENT_LIST_DIR}/runtime/src/vk/vulkan_renderer.cpp
    )
    target_include_directories(rottr_android PRIVATE ${CMAKE_CURRENT_LIST_DIR}/runtime/include)
    target_link_libraries(rottr_android PRIVATE rottr_runtime android log OpenSLES vulkan aaudio)
    target_compile_options(rottr_android PRIVATE -Wall -Wextra -Werror)
    set_target_properties(rottr_android PROPERTIES ANDROID_SO_UNDEFINED OFF)

    # F1: build the pinned DXVK Native source by default for Android arm64 and
    # link its D3D11/DXGI libraries when the Meson toolchain is available.
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/DxvkNative.cmake)
    rottr_add_dxvk_native()
    if(TARGET rottr_dxvk_d3d11)
        target_compile_definitions(rottr_runtime PRIVATE ROTTR_HAVE_DXVK=1)
        # S33: the load probe lives in rottr_core, so it must know this build
        # links DXVK even though the Android block defines it here.
        target_compile_definitions(rottr_core PRIVATE ROTTR_HAVE_DXVK=1)
        target_link_libraries(rottr_android PRIVATE rottr_dxvk_d3d11 rottr_dxvk_dxgi)
    endif()
    return()
endif()

enable_testing()
# Tests verify with assert(); -DNDEBUG from CMAKE_CXX_FLAGS_RELEASE would turn
# every check into a no-op. -UNDEBUG comes later on the command line and keeps
# assertions live for the test binaries only.
add_compile_options(-UNDEBUG)

add_executable(test_guest tests/test_guest.c)
target_link_libraries(test_guest PRIVATE rottr_core)
add_test(NAME guest COMMAND test_guest)

add_executable(test_guest_mem tests/test_guest_mem.c)
target_link_libraries(test_guest_mem PRIVATE rottr_core)
target_compile_options(test_guest_mem PRIVATE -Wall -Wextra -Werror)
add_test(NAME guest_mem COMMAND test_guest_mem)

add_executable(test_pe_inspect tests/test_pe_inspect.cpp runtime/src/pe_inspect.cpp)
target_include_directories(test_pe_inspect PRIVATE runtime/include)
target_compile_features(test_pe_inspect PRIVATE cxx_std_17)
target_compile_options(test_pe_inspect PRIVATE -Wall -Wextra -Werror)
add_test(NAME pe_inspect COMMAND test_pe_inspect)

add_executable(test_pe_loader tests/test_pe_loader.cpp)
target_link_libraries(test_pe_loader PRIVATE rottr_core)
target_compile_options(test_pe_loader PRIVATE -Wall -Wextra -Werror)
add_test(NAME pe_loader COMMAND test_pe_loader)

add_executable(test_se_unwind tests/test_se_unwind.cpp)
target_link_libraries(test_se_unwind PRIVATE rottr_core)
target_include_directories(test_se_unwind PRIVATE tests)
target_compile_options(test_se_unwind PRIVATE -Wall -Wextra -Werror)
add_test(NAME se_unwind COMMAND test_se_unwind)

add_executable(test_seh_dispatch tests/test_seh_dispatch.cpp)
target_link_libraries(test_seh_dispatch PRIVATE rottr_core)
target_include_directories(test_seh_dispatch PRIVATE tests)
target_compile_options(test_seh_dispatch PRIVATE -Wall -Wextra -Werror)
add_test(NAME seh_dispatch COMMAND test_seh_dispatch)

add_executable(test_runtime tests/test_runtime.cpp)
target_link_libraries(test_runtime PRIVATE rottr_core)
target_compile_options(test_runtime PRIVATE -Wall -Wextra -Werror)
add_test(NAME runtime COMMAND test_runtime)

add_executable(test_x64_interpreter tests/test_x64_interpreter.cpp)
target_link_libraries(test_x64_interpreter PRIVATE rottr_core)
target_compile_options(test_x64_interpreter PRIVATE -Wall -Wextra -Werror)
add_test(NAME x64_interpreter COMMAND test_x64_interpreter)

add_executable(test_s22_pipes tests/test_s22_pipes.cpp)
add_executable(test_s23_advapi tests/test_s23_advapi.cpp)
add_executable(test_s24_dbghelp_ole tests/test_s24_dbghelp_ole.cpp)
add_executable(test_s25_hw tests/test_s25_hw.cpp)
target_link_libraries(test_s25_hw PRIVATE rottr_core)
target_compile_options(test_s25_hw PRIVATE -Wall -Wextra -Werror)
add_test(NAME s25_hw COMMAND test_s25_hw)
target_link_libraries(test_s24_dbghelp_ole PRIVATE rottr_core)
target_compile_options(test_s24_dbghelp_ole PRIVATE -Wall -Wextra -Werror)
add_test(NAME s24_dbghelp_ole COMMAND test_s24_dbghelp_ole)
target_link_libraries(test_s23_advapi PRIVATE rottr_core)
target_compile_options(test_s23_advapi PRIVATE -Wall -Wextra -Werror)
add_test(NAME s23_advapi COMMAND test_s23_advapi)
target_link_libraries(test_s22_pipes PRIVATE rottr_core)
target_compile_options(test_s22_pipes PRIVATE -Wall -Wextra -Werror)
add_test(NAME s22_pipes COMMAND test_s22_pipes)

add_executable(test_s20_thread_context tests/test_s20_thread_context.cpp)
target_link_libraries(test_s20_thread_context PRIVATE rottr_core)
target_compile_options(test_s20_thread_context PRIVATE -Wall -Wextra -Werror)
add_test(NAME s20_thread_context COMMAND test_s20_thread_context)

add_executable(test_s21_fibers tests/test_s21_fibers.cpp)
target_link_libraries(test_s21_fibers PRIVATE rottr_core)
target_compile_options(test_s21_fibers PRIVATE -Wall -Wextra -Werror)
add_test(NAME s21_fibers COMMAND test_s21_fibers)

add_executable(test_s15_peb_teb tests/test_s15_peb_teb.cpp)
target_link_libraries(test_s15_peb_teb PRIVATE rottr_core)
target_compile_options(test_s15_peb_teb PRIVATE -Wall -Wextra -Werror)
add_test(NAME s15_peb_teb COMMAND test_s15_peb_teb)

add_executable(test_kuser_shared tests/test_kuser_shared.cpp)
target_link_libraries(test_kuser_shared PRIVATE rottr_core)
target_compile_options(test_kuser_shared PRIVATE -Wall -Wextra -Werror)
add_test(NAME kuser_shared COMMAND test_kuser_shared)

add_executable(test_x64_exec tests/test_x64_exec.cpp)
target_link_libraries(test_x64_exec PRIVATE rottr_core)
target_compile_options(test_x64_exec PRIVATE -Wall -Wextra -Werror)
add_test(NAME x64_exec COMMAND test_x64_exec)

add_executable(test_x87 tests/test_x87.cpp)
target_link_libraries(test_x87 PRIVATE rottr_core)
target_compile_options(test_x87 PRIVATE -Wall -Wextra -Werror)
add_test(NAME x87 COMMAND test_x87)

add_executable(test_x64_bridge tests/test_x64_bridge.cpp)
target_link_libraries(test_x64_bridge PRIVATE rottr_core)
target_compile_options(test_x64_bridge PRIVATE -Wall -Wextra -Werror)
add_test(NAME x64_bridge COMMAND test_x64_bridge)

add_executable(test_x64_atomics tests/test_x64_atomics.cpp)
target_link_libraries(test_x64_atomics PRIVATE rottr_core)
target_compile_options(test_x64_atomics PRIVATE -Wall -Wextra -Werror -pthread)
add_test(NAME x64_atomics COMMAND test_x64_atomics)

add_executable(test_x64_cpuid tests/test_x64_cpuid.cpp)
target_link_libraries(test_x64_cpuid PRIVATE rottr_core)
target_compile_options(test_x64_cpuid PRIVATE -Wall -Wextra -Werror)
add_test(NAME x64_cpuid COMMAND test_x64_cpuid)

if(ROTTR_COM_HOST_BUILD)
    add_executable(test_s34_com_guest tests/test_s34_com_guest.cpp)
    target_link_libraries(test_s34_com_guest PRIVATE rottr_core)
    target_include_directories(test_s34_com_guest PRIVATE ${COM_GEN_DIR})
    target_compile_options(test_s34_com_guest PRIVATE -Wall -Wextra -Werror)
    add_test(NAME s34_com_guest COMMAND test_s34_com_guest)

    add_executable(test_s35_interface_coverage tests/test_s35_interface_coverage.cpp)
    target_link_libraries(test_s35_interface_coverage PRIVATE rottr_core)
    target_include_directories(test_s35_interface_coverage PRIVATE ${COM_GEN_DIR})
    target_compile_options(test_s35_interface_coverage PRIVATE -Wall -Wextra -Werror)
    add_test(NAME s35_interface_coverage COMMAND test_s35_interface_coverage)
endif()

add_executable(test_s33_dxvk_probe tests/test_s33_dxvk_probe.cpp)
target_link_libraries(test_s33_dxvk_probe PRIVATE rottr_core)
target_compile_options(test_s33_dxvk_probe PRIVATE -Wall -Wextra -Werror)
add_test(NAME s33_dxvk_probe COMMAND test_s33_dxvk_probe)

add_executable(test_s31_interpreter tests/test_s31_interpreter.cpp)
target_link_libraries(test_s31_interpreter PRIVATE rottr_core)
target_compile_options(test_s31_interpreter PRIVATE -Wall -Wextra -Werror)
add_test(NAME s31_interpreter COMMAND test_s31_interpreter)

add_executable(test_x64_vex_audit tests/test_x64_vex_audit.cpp)
target_link_libraries(test_x64_vex_audit PRIVATE rottr_core)
target_compile_options(test_x64_vex_audit PRIVATE -Wall -Wextra -Werror)
add_test(NAME x64_vex_audit COMMAND test_x64_vex_audit)

add_executable(test_census_support tests/test_census_support.cpp)
target_link_libraries(test_census_support PRIVATE rottr_core)
target_compile_options(test_census_support PRIVATE -Wall -Wextra -Werror)
add_test(NAME census_support COMMAND test_census_support)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    add_executable(test_x64_differential tests/test_x64_differential.cpp)
    target_link_libraries(test_x64_differential PRIVATE rottr_core)
    target_compile_options(test_x64_differential PRIVATE -Wall -Wextra -Werror)
    add_test(NAME x64_differential COMMAND test_x64_differential)
endif()

add_test(NAME x64_interpreter_translated COMMAND test_x64_interpreter)
set_tests_properties(x64_interpreter_translated PROPERTIES ENVIRONMENT "ROTTR_TRANSLATED_TESTS=1")
add_test(NAME x64_bridge_translated COMMAND test_x64_bridge)
set_tests_properties(x64_bridge_translated PROPERTIES ENVIRONMENT "ROTTR_TRANSLATED_TESTS=1")
add_test(NAME x64_atomics_translated COMMAND test_x64_atomics)
set_tests_properties(x64_atomics_translated PROPERTIES ENVIRONMENT "ROTTR_TRANSLATED_TESTS=1")
add_test(NAME x64_cpuid_translated COMMAND test_x64_cpuid)
set_tests_properties(x64_cpuid_translated PROPERTIES ENVIRONMENT "ROTTR_TRANSLATED_TESTS=1")

add_executable(test_win32_exit tests/test_win32_exit.cpp)
target_link_libraries(test_win32_exit PRIVATE rottr_core)
target_compile_options(test_win32_exit PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_exit COMMAND test_win32_exit)

add_executable(test_pe_execute tests/test_pe_execute.cpp)
target_link_libraries(test_pe_execute PRIVATE rottr_core)
target_compile_options(test_pe_execute PRIVATE -Wall -Wextra -Werror)
add_test(NAME pe_execute COMMAND test_pe_execute)

add_executable(test_win32_handles tests/test_win32_handles.cpp)
target_link_libraries(test_win32_handles PRIVATE rottr_core)
target_compile_options(test_win32_handles PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_handles COMMAND test_win32_handles)

add_executable(test_win32_heap tests/test_win32_heap.cpp)
target_link_libraries(test_win32_heap PRIVATE rottr_core)
target_compile_options(test_win32_heap PRIVATE -Wall -Wextra -Werror -pthread)
add_test(NAME win32_heap COMMAND test_win32_heap)

add_executable(test_process_memory tests/test_process_memory.cpp)
target_link_libraries(test_process_memory PRIVATE rottr_core)
target_compile_options(test_process_memory PRIVATE -Wall -Wextra -Werror)
add_test(NAME process_memory COMMAND test_process_memory)

add_executable(test_s12_paths tests/test_s12_paths.cpp)
target_link_libraries(test_s12_paths PRIVATE rottr_core)
target_compile_options(test_s12_paths PRIVATE -Wall -Wextra -Werror)
add_test(NAME s12_paths COMMAND test_s12_paths)

add_executable(test_win32_files tests/test_win32_files.cpp)
target_link_libraries(test_win32_files PRIVATE rottr_core)
target_compile_options(test_win32_files PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_files COMMAND test_win32_files)

add_executable(test_win32_encoding tests/test_win32_encoding.cpp)
target_link_libraries(test_win32_encoding PRIVATE rottr_core)
target_compile_options(test_win32_encoding PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_encoding COMMAND test_win32_encoding)

add_executable(test_win32_mmap tests/test_win32_mmap.cpp)
target_link_libraries(test_win32_mmap PRIVATE rottr_core)
target_compile_options(test_win32_mmap PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_mmap COMMAND test_win32_mmap)

add_executable(test_win32_time tests/test_win32_time.cpp)
target_link_libraries(test_win32_time PRIVATE rottr_core)
target_compile_options(test_win32_time PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_time COMMAND test_win32_time)

add_executable(test_win32_registry tests/test_win32_registry.cpp)
target_link_libraries(test_win32_registry PRIVATE rottr_core)
target_compile_options(test_win32_registry PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_registry COMMAND test_win32_registry)

add_executable(test_win32_process tests/test_win32_process.cpp)
target_link_libraries(test_win32_process PRIVATE rottr_core)
target_compile_options(test_win32_process PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_process COMMAND test_win32_process)

add_executable(test_win32_window tests/test_win32_window.cpp)
target_link_libraries(test_win32_window PRIVATE rottr_core)
target_compile_options(test_win32_window PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_window COMMAND test_win32_window)

add_executable(test_win32_com tests/test_win32_com.cpp)
target_link_libraries(test_win32_com PRIVATE rottr_core)
target_compile_options(test_win32_com PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_com COMMAND test_win32_com)

add_executable(test_win32_net tests/test_win32_net.cpp)
target_link_libraries(test_win32_net PRIVATE rottr_core)
target_compile_options(test_win32_net PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_net COMMAND test_win32_net)

add_executable(test_s27_http tests/test_s27_http.cpp)
target_link_libraries(test_s27_http PRIVATE rottr_core)
target_compile_options(test_s27_http PRIVATE -Wall -Wextra -Werror)
add_test(NAME s27_http COMMAND test_s27_http)

add_executable(test_s27_http_bridge tests/test_s27_http_bridge.cpp)
target_link_libraries(test_s27_http_bridge PRIVATE rottr_core)
target_compile_options(test_s27_http_bridge PRIVATE -Wall -Wextra -Werror)
add_test(NAME s27_http_bridge COMMAND test_s27_http_bridge)

add_executable(test_import_report tests/test_import_report.cpp)
target_link_libraries(test_import_report PRIVATE rottr_core)
target_include_directories(test_import_report PRIVATE tests)
target_compile_options(test_import_report PRIVATE -Wall -Wextra -Werror)
add_test(NAME import_report COMMAND test_import_report)

find_program(LLVM_MC_EXECUTABLE NAMES llvm-mc llvm-mc-18 llvm-mc-19 llvm-mc-20 llvm-mc-21)
add_executable(test_arm64_emitter tests/test_arm64_emitter.cpp)
target_link_libraries(test_arm64_emitter PRIVATE rottr_core)
target_compile_options(test_arm64_emitter PRIVATE -Wall -Wextra -Werror)
if(LLVM_MC_EXECUTABLE)
  target_compile_definitions(test_arm64_emitter PRIVATE LLVM_MC_PATH="${LLVM_MC_EXECUTABLE}")
endif()
add_test(NAME arm64_emitter COMMAND test_arm64_emitter)
set_tests_properties(arm64_emitter PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_arm64_code_buffer tests/test_arm64_code_buffer.cpp)
target_link_libraries(test_arm64_code_buffer PRIVATE rottr_core)
target_compile_options(test_arm64_code_buffer PRIVATE -Wall -Wextra -Werror)
add_test(NAME arm64_code_buffer COMMAND test_arm64_code_buffer)
set_tests_properties(arm64_code_buffer PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_arm64_block_translator tests/test_arm64_block_translator.cpp)
target_link_libraries(test_arm64_block_translator PRIVATE rottr_core)
target_compile_options(test_arm64_block_translator PRIVATE -Wall -Wextra -Werror)
add_test(NAME arm64_block_translator COMMAND test_arm64_block_translator)
set_tests_properties(arm64_block_translator PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_arm64_translation tests/test_arm64_translation.cpp)
target_link_libraries(test_arm64_translation PRIVATE rottr_core)
target_compile_options(test_arm64_translation PRIVATE -Wall -Wextra -Werror)
add_test(NAME arm64_translation COMMAND test_arm64_translation)
set_tests_properties(arm64_translation PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_arm64_block_cache tests/test_arm64_block_cache.cpp)
target_link_libraries(test_arm64_block_cache PRIVATE rottr_core)
target_compile_options(test_arm64_block_cache PRIVATE -Wall -Wextra -Werror)
add_test(NAME arm64_block_cache COMMAND test_arm64_block_cache)
set_tests_properties(arm64_block_cache PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_arm64_faults tests/test_arm64_faults.cpp)
target_link_libraries(test_arm64_faults PRIVATE rottr_core)
target_compile_options(test_arm64_faults PRIVATE -Wall -Wextra -Werror)
add_test(NAME arm64_faults COMMAND test_arm64_faults)
set_tests_properties(arm64_faults PROPERTIES SKIP_RETURN_CODE 77)

add_executable(rottr_import_report tools/import_report.cpp)
target_link_libraries(rottr_import_report PRIVATE rottr_core)
target_compile_options(rottr_import_report PRIVATE -Wall -Wextra -Werror)

# Desktop boot runner (no graphics): run ROTTR.exe from a game folder on a PC.
add_executable(rottr_host_boot tools/host_boot.cpp)
target_link_libraries(rottr_host_boot PRIVATE rottr_core)
target_compile_options(rottr_host_boot PRIVATE -Wall -Wextra -Werror)

add_executable(arm64_bench tools/arm64_bench.cpp)
target_link_libraries(arm64_bench PRIVATE rottr_core)
target_compile_options(arm64_bench PRIVATE -Wall -Wextra -Werror)
add_test(NAME arm64_bench COMMAND arm64_bench)
set_tests_properties(arm64_bench PROPERTIES SKIP_RETURN_CODE 77)

add_executable(test_win32_sync tests/test_win32_sync.cpp)
target_link_libraries(test_win32_sync PRIVATE rottr_core)
target_compile_options(test_win32_sync PRIVATE -Wall -Wextra -Werror -pthread)
add_test(NAME win32_sync COMMAND test_win32_sync)

add_executable(test_win32_threadpool tests/test_win32_threadpool.cpp)
target_link_libraries(test_win32_threadpool PRIVATE rottr_core)
target_compile_options(test_win32_threadpool PRIVATE -Wall -Wextra -Werror -pthread)
add_test(NAME win32_threadpool COMMAND test_win32_threadpool)

add_executable(test_win32_threads tests/test_win32_threads.cpp)
target_link_libraries(test_win32_threads PRIVATE rottr_core)
target_compile_options(test_win32_threads PRIVATE -Wall -Wextra -Werror -pthread)
add_test(NAME win32_threads COMMAND test_win32_threads)

add_executable(test_pe_modules tests/test_pe_modules.cpp)
target_link_libraries(test_pe_modules PRIVATE rottr_core)
target_compile_options(test_pe_modules PRIVATE -Wall -Wextra -Werror)
add_test(NAME pe_modules COMMAND test_pe_modules)

add_executable(test_s16_ownership tests/test_s16_ownership.cpp)
target_link_libraries(test_s16_ownership PRIVATE rottr_core)
target_include_directories(test_s16_ownership PRIVATE tests)
target_compile_options(test_s16_ownership PRIVATE -Wall -Wextra -Werror)
add_test(NAME s16_ownership COMMAND test_s16_ownership)

add_executable(test_s16_ownership_fault tests/test_s16_ownership_fault.cpp)
target_link_libraries(test_s16_ownership_fault PRIVATE rottr_core)
target_include_directories(test_s16_ownership_fault PRIVATE tests)
target_compile_options(test_s16_ownership_fault PRIVATE -Wall -Wextra -Werror)
add_test(NAME s16_ownership_fault COMMAND test_s16_ownership_fault)

add_executable(test_win32_gs tests/test_win32_gs.cpp)
target_link_libraries(test_win32_gs PRIVATE rottr_core)
target_compile_options(test_win32_gs PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_gs COMMAND test_win32_gs)

add_executable(test_win32_tls tests/test_win32_tls.cpp)
target_link_libraries(test_win32_tls PRIVATE rottr_core)
target_compile_options(test_win32_tls PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_tls COMMAND test_win32_tls)

add_executable(test_win32_dllmain tests/test_win32_dllmain.cpp)
target_link_libraries(test_win32_dllmain PRIVATE rottr_core)
target_compile_options(test_win32_dllmain PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_dllmain COMMAND test_win32_dllmain)

add_executable(test_win32_crt_provider tests/test_win32_crt_provider.cpp)
target_link_libraries(test_win32_crt_provider PRIVATE rottr_core)
target_compile_options(test_win32_crt_provider PRIVATE -Wall -Wextra -Werror)
add_test(NAME win32_crt_provider COMMAND test_win32_crt_provider)

add_executable(test_x64_runtime tests/test_x64_runtime.cpp)
target_link_libraries(test_x64_runtime PRIVATE rottr_core)
target_compile_options(test_x64_runtime PRIVATE -Wall -Wextra -Werror)
add_test(NAME x64_runtime COMMAND test_x64_runtime)

add_executable(test_dxgi_vk_format tests/test_dxgi_vk_format.cpp runtime/src/graphics/dxgi_vk_format.cpp)
target_include_directories(test_dxgi_vk_format PRIVATE runtime/src)
target_compile_options(test_dxgi_vk_format PRIVATE -Wall -Wextra -Werror)
add_test(NAME dxgi_vk_format COMMAND test_dxgi_vk_format)

add_executable(test_dxbc_shader tests/test_dxbc_shader.cpp runtime/src/graphics/dxbc_shader.cpp)
target_include_directories(test_dxbc_shader PRIVATE runtime/src)
target_compile_options(test_dxbc_shader PRIVATE -Wall -Wextra -Werror)
add_test(NAME dxbc_shader COMMAND test_dxbc_shader)

add_executable(test_d3d11_device tests/test_d3d11_device.cpp runtime/src/graphics/d3d11_device.cpp runtime/src/graphics/dxgi_vk_format.cpp)
target_include_directories(test_d3d11_device PRIVATE runtime/src)
target_compile_options(test_d3d11_device PRIVATE -Wall -Wextra -Werror)
add_test(NAME d3d11_device COMMAND test_d3d11_device)

add_executable(test_bc_decode tests/test_bc_decode.cpp runtime/src/graphics/bc_decode.cpp)
target_include_directories(test_bc_decode PRIVATE runtime/include runtime/src)
target_compile_options(test_bc_decode PRIVATE -Wall -Wextra -Werror)
add_test(NAME bc_decode COMMAND test_bc_decode)

add_executable(test_s37_bc_fallback tests/test_s37_bc_fallback.cpp
    runtime/src/graphics/bc_decode.cpp)
target_include_directories(test_s37_bc_fallback PRIVATE runtime/include runtime/src)
target_compile_options(test_s37_bc_fallback PRIVATE -Wall -Wextra -Werror)
add_test(NAME s37_bc_fallback COMMAND test_s37_bc_fallback)

# S40: XAudio2 / DirectSound voice mixing.
add_executable(test_s40_voice_mixer tests/test_s40_voice_mixer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/voice_mixer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/guest_audio_structs.cpp)
target_include_directories(test_s40_voice_mixer PRIVATE runtime/include runtime/src)
target_compile_options(test_s40_voice_mixer PRIVATE -Wall -Wextra -Werror)
add_test(NAME s40_voice_mixer COMMAND test_s40_voice_mixer)

# S41: waveOut device queue.
add_executable(test_s41_waveout tests/test_s41_waveout.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/voice_mixer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/waveout.cpp)
target_include_directories(test_s41_waveout PRIVATE runtime/include runtime/src)
target_compile_options(test_s41_waveout PRIVATE -Wall -Wextra -Werror)
add_test(NAME s41_waveout COMMAND test_s41_waveout)

add_executable(test_xinput_state tests/test_xinput_state.cpp
    runtime/src/input/xinput_host.cpp)
target_link_libraries(test_xinput_state PRIVATE rottr_core)
target_include_directories(test_xinput_state PRIVATE runtime/include runtime/src)
target_compile_options(test_xinput_state PRIVATE -Wall -Wextra -Werror)
add_test(NAME xinput_state COMMAND test_xinput_state)

add_executable(test_directinput tests/test_directinput.cpp
    runtime/src/input/xinput_host.cpp)
target_link_libraries(test_directinput PRIVATE rottr_core)
target_include_directories(test_directinput PRIVATE runtime/include runtime/src)
target_compile_options(test_directinput PRIVATE -Wall -Wextra -Werror)
add_test(NAME directinput COMMAND test_directinput)

add_executable(test_guest_pause tests/test_guest_pause.cpp)
target_link_libraries(test_guest_pause PRIVATE rottr_core)
target_compile_options(test_guest_pause PRIVATE -Wall -Wextra -Werror)
add_test(NAME guest_pause COMMAND test_guest_pause)

# S36: swapchain/present policy and presented-frame statistics.
add_executable(test_s39_audio_mix tests/test_s39_audio_mix.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/audio/audio_mix.cpp)
target_include_directories(test_s39_audio_mix PRIVATE runtime/include runtime/src)
target_compile_options(test_s39_audio_mix PRIVATE -Wall -Wextra -Werror)
add_test(NAME s39_audio_mix COMMAND test_s39_audio_mix)

add_executable(test_s38_render_config tests/test_s38_render_config.cpp
    ${CMAKE_CURRENT_LIST_DIR}/runtime/src/graphics/render_config.cpp)
target_include_directories(test_s38_render_config PRIVATE runtime/include runtime/src)
target_compile_options(test_s38_render_config PRIVATE -Wall -Wextra -Werror)
add_test(NAME s38_render_config COMMAND test_s38_render_config)

# S32: CPU backend selection and the FEXCore probe.
add_executable(test_s32_cpu_backend tests/test_s32_cpu_backend.cpp)
target_link_libraries(test_s32_cpu_backend PRIVATE rottr_core)
target_compile_options(test_s32_cpu_backend PRIVATE -Wall -Wextra -Werror)
add_test(NAME s32_cpu_backend COMMAND test_s32_cpu_backend)

# S47: the documented-failure review of the audit's fake-success findings.
add_executable(test_s47_audit_failures tests/test_s47_audit_failures.cpp)
target_link_libraries(test_s47_audit_failures PRIVATE rottr_core)
target_compile_options(test_s47_audit_failures PRIVATE -Wall -Wextra -Werror)
add_test(NAME s47_audit_failures COMMAND test_s47_audit_failures)

add_executable(test_s36_swapchain tests/test_s36_swapchain.cpp
    runtime/src/graphics/graphics.cpp)
target_link_libraries(test_s36_swapchain PRIVATE rottr_core)
target_include_directories(test_s36_swapchain PRIVATE runtime/include runtime/src)
target_compile_options(test_s36_swapchain PRIVATE -Wall -Wextra -Werror)
add_test(NAME s36_swapchain COMMAND test_s36_swapchain)

find_package(Vulkan)
if(Vulkan_FOUND)
  add_executable(test_vulkan tests/test_vulkan.cpp
      runtime/src/vk/vulkan_renderer.cpp
      runtime/src/graphics/swapchain_policy.cpp)
  target_include_directories(test_vulkan PRIVATE runtime/include)
  target_link_libraries(test_vulkan PRIVATE Vulkan::Vulkan)
  target_compile_features(test_vulkan PRIVATE cxx_std_17)
  target_compile_options(test_vulkan PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers)
  add_test(NAME vulkan COMMAND test_vulkan)
  set_tests_properties(vulkan PROPERTIES SKIP_RETURN_CODE 77)
endif()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  foreach(name recon functions harness lifted stubs com_gen)
    add_test(NAME ${name} COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_${name}.py)
  endforeach()
  set_tests_properties(harness lifted PROPERTIES SKIP_REGULAR_EXPRESSION "OK \\(skipped=")
endif()
