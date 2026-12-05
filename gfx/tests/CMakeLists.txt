# SPDX-License-Identifier: GPL-2.0-or-later
#
# gfx tests (gfx/README.md, Tests).

# The services without a renderer: GLProcessPipe, refcount, waker, PNG.
add_executable(van-gfx-test-services test_services.cpp)
target_include_directories(van-gfx-test-services PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(van-gfx-test-services PRIVATE van_gfx_services)
van_target_defaults(van-gfx-test-services)
van_add_test(NAME gfx-services SUITE unit COMMAND van-gfx-test-services)

# The frame thread's pacing and the surface ring (src/frame_pacing.h).
add_executable(van-gfx-test-frame-pacing test_frame_pacing.cpp)
target_include_directories(van-gfx-test-frame-pacing PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(van-gfx-test-frame-pacing PRIVATE Threads::Threads)
van_target_defaults(van-gfx-test-frame-pacing)
van_add_test(NAME gfx-frame-pacing SUITE unit COMMAND van-gfx-test-frame-pacing)

# The GPU gate's bookkeeping (src/gpu_gate.h).
add_executable(van-gfx-test-gpu-gate test_gpu_gate.cpp)
target_include_directories(van-gfx-test-gpu-gate PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(van-gfx-test-gpu-gate PRIVATE Threads::Threads)
van_target_defaults(van-gfx-test-gpu-gate)
van_add_test(NAME gfx-gpu-gate SUITE unit COMMAND van-gfx-test-gpu-gate)

# The gfxstream pin in gfx/source.env is well formed.
van_add_test(NAME gfx-source-pin SUITE tooling
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build-gfxstream.sh" --check-pin)
# The prefix check of CMakeLists.txt (cmake/VanGfxPrefix.cmake): the patch
# ids of gfxstream and, on macOS, of ANGLE, ANGLE's notices.
van_add_test(NAME gfx-prefix-check SUITE tooling
    COMMAND "${CMAKE_COMMAND}" "-DPATCH_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../patches"
        "-DSCRATCH=${CMAKE_BINARY_DIR}/test-scratch/gfx-prefix-check"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/test_prefix_check.cmake")
# build-angle.sh with stub tools: the source's tree digest, the notices of
# the code it compiles in.
van_add_python_test(NAME gfx-angle-script SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/test_angle_script.py"
    ARGS --gfx "${CMAKE_CURRENT_SOURCE_DIR}/..")
# build-moltenvk.sh with stub tools: the pin, the settings, the notices of
# what the library contains, its checks.
van_add_python_test(NAME gfx-moltenvk-script SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/test_moltenvk_script.py"
    ARGS --gfx "${CMAKE_CURRENT_SOURCE_DIR}/..")
# build-gfxstream.sh with stub tools: bounded configure and build, -j <= 16.
van_add_python_test(NAME gfx-build-script SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/test_build_script.py"
    ARGS --script "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/build-gfxstream.sh"
         --source-env "${CMAKE_CURRENT_SOURCE_DIR}/../source.env")

if(NOT TARGET van_gfx)
    return()
endif()

# End to end, no guest: libvan_gfx loaded with dlopen(), devices' pipe core,
# hand-encoded renderControl/GLESv2 (test_protocol.cpp). One case per
# process. Headless EGL on Linux: Mesa (llvmpipe, surfaceless) unless
# VAN_GFX_EGL_VENDOR names another glvnd vendor file; on macOS ANGLE on
# Metal from the prefix.
add_executable(van-gfx-test-protocol test_protocol.cpp)
target_include_directories(van-gfx-test-protocol PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries(van-gfx-test-protocol PRIVATE van::devices ${CMAKE_DL_LIBS})
if(VAN_PLATFORM STREQUAL "macos")
    # Metal refusing command buffers as iOS refuses a background
    # application's (metal_refuse.h): linked by the GPU gate's cases, and
    # inserted into the in-process guest's probe by runtime-vm-darwin-gpu
    enable_language(OBJCXX)
    add_library(van-gfx-test-metal-refuse SHARED metal_refuse.mm)
    target_link_libraries(van-gfx-test-metal-refuse PRIVATE "-framework Foundation" "-framework Metal")
    target_compile_options(van-gfx-test-metal-refuse PRIVATE -fobjc-arc -Wall -Wextra -Werror)
    van_target_defaults(van-gfx-test-metal-refuse)
    # reads the surfaces of the surface present path
    target_link_libraries(van-gfx-test-protocol PRIVATE "-framework IOSurface" "-framework CoreFoundation"
        van-gfx-test-metal-refuse)
endif()
van_target_defaults(van-gfx-test-protocol)
add_dependencies(van-gfx-test-protocol van_gfx)

set(gfx_egl_vendor "${VAN_GFX_EGL_VENDOR}")
if(NOT gfx_egl_vendor AND EXISTS "/usr/share/glvnd/egl_vendor.d/50_mesa.json")
    set(gfx_egl_vendor "/usr/share/glvnd/egl_vendor.d/50_mesa.json")
endif()
set(gfx_env "")
if(VAN_PLATFORM STREQUAL "linux")
    set(gfx_env "EGL_PLATFORM=surfaceless")
endif()
if(gfx_egl_vendor)
    list(APPEND gfx_env "__EGL_VENDOR_LIBRARY_FILENAMES=${gfx_egl_vendor}")
endif()
if(gfx_egl_vendor MATCHES "mesa")
    list(APPEND gfx_env "LIBGL_ALWAYS_SOFTWARE=1" "GALLIUM_DRIVER=llvmpipe")
endif()
if(VAN_SANITIZE)
    # gfxstream and Mesa are not instrumented; their process-lifetime
    # allocations are not ours to report.
    list(APPEND gfx_env
        "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp:print_suppressions=0"
        "ASAN_OPTIONS=detect_odr_violation=0")
endif()
if("${CMAKE_CXX_FLAGS} ${CMAKE_EXE_LINKER_FLAGS}" MATCHES "-fsanitize=thread")
    # A ThreadSanitizer build (gfx/README.md, Tests): gfxstream's own lock
    # orders are not ours to report.
    list(APPEND gfx_env
        "TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tsan.supp:print_suppressions=0")
endif()

set(gfx_cases protocol gles1 processes display compose update_color_buffer_yuv read_color_buffer_yuv
    read_pixels_other_context teardown_open
    teardown_racing_opens
    environment dma dma_bounds dma_buffers fault_signals sync_lifetime gpu_pause vulkan_missing vulkan_without_memory)
if(VAN_PLATFORM STREQUAL "macos")
    # Metal's refusals and a failed command buffer (metal_refuse.h)
    list(APPEND gfx_cases gpu_refusal gpu_refusal_teardown gpu_lost)
    # Vulkan on the prefix's MoltenVK (gfx/README.md, Vulkan)
    if(EXISTS "${VAN_GFXSTREAM_PREFIX}/lib/libMoltenVK.dylib")
        list(APPEND gfx_cases vulkan)
    else()
        message(STATUS "gfx-vulkan: skipped, the gfxstream prefix has no MoltenVK (build-gfxstream.sh --moltenvk)")
    endif()
endif()
foreach(case ${gfx_cases})
    string(REPLACE "_" "-" name "${case}")
    set(case_env ${gfx_env})
    if(case STREQUAL "sync_lifetime")
        # A write to a freed fence must corrupt a free list that the next
        # allocation of its size reads: glibc without its per-thread caches,
        # Apple's malloc without the nano zone (checksummed free lists)
        list(APPEND case_env "GLIBC_TUNABLES=glibc.malloc.tcache_count=0" "MallocNanoZone=0")
    endif()
    # the Mac's cases of long GPU work and of the GPU gate: one at a time
    # with the Mac's other GPU cases (runtime-vm-darwin*: another process's
    # GPU hang or long work fails a run or its timings)
    set(case_lock)
    if(VAN_PLATFORM STREQUAL "macos" AND case MATCHES "^(sync_lifetime|gpu_|vulkan$)")
        set(case_lock RESOURCE_LOCK van-mac-gpu)
    endif()
    van_add_test(NAME gfx-${name} SUITE integration TIMEOUT 300
        COMMAND van-gfx-test-protocol --lib $<TARGET_FILE:van_gfx>
            --expect-renderer "${VAN_GFX_EXPECT_RENDERER}" ${case}
        ENVIRONMENT ${case_env}
        REQUIRES "${van_gfx_backend}"
        ${case_lock})
endforeach()
