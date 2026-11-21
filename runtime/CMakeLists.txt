# SPDX-License-Identifier: GPL-2.0-or-later
#
# runtime: the host side of the UML kernel's bridge (runtime/README.md).
#
#   van_runtime                 the board, its backends, device memory, the
#                               interrupt kick and the C ABI of
#                               include/van/um_host.h; linked into the Linux
#                               kernel's host bundle by kernel/scripts/build.sh
#   van_runtime_android         the Android extension: pipe services and the
#                               host renderer (with services/)
#   van_runtime_test_extension  test pipe services for the kernel's board
#                               boot test (a test target: only test kernels
#                               link it)
#   van_runtime_test_fake_gfx   a stand-in renderer for the Android
#                               extension's unit test (a test target)

add_library(van_runtime STATIC
    src/config.cpp
    src/device_memory.cpp
    src/host_io.cpp
    src/json.cpp
    src/runtime.cpp
    src/um_host.cpp
)
add_library(van::runtime ALIAS van_runtime)
target_include_directories(van_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(van_runtime PUBLIC van::devices)
# Runs inside the kernel's host bundle: no exceptions (the bundle has no
# exception runtime); RTTI as the devices library it extends.
van_target_defaults(van_runtime NO_EXCEPTIONS)
target_compile_options(van_runtime PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

# The Android extension ("android"): the pipe services of services/ and the
# host renderer of gfx/ (loaded with dlopen(); only its C header is used
# here). Linked whole into the kernel's host bundle by
# kernel/scripts/build.sh --android-extension.
if(TARGET van_services)
    add_library(van_runtime_android STATIC android/android_extension.cpp)
    target_include_directories(van_runtime_android PRIVATE "${PROJECT_SOURCE_DIR}/gfx/include")
    target_link_libraries(van_runtime_android PUBLIC van_runtime van::services ${CMAKE_DL_LIBS})
    van_target_defaults(van_runtime_android NO_EXCEPTIONS)
    target_compile_options(van_runtime_android PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)
endif()

add_library(van_runtime_test_extension STATIC tests/extension/test_extension.cpp)
target_link_libraries(van_runtime_test_extension PUBLIC van_runtime)
van_target_defaults(van_runtime_test_extension NO_EXCEPTIONS)
target_compile_options(van_runtime_test_extension PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

if(NOT VAN_HOST_RUNNABLE)
    return()
endif()

add_executable(van-runtime-test-config tests/test_config.cpp)
target_link_libraries(van-runtime-test-config PRIVATE van_runtime)
target_include_directories(van-runtime-test-config PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(TARGET van_images)
    target_link_libraries(van-runtime-test-config PRIVATE van_images)
    target_compile_definitions(van-runtime-test-config PRIVATE VAN_RUNTIME_TEST_IMAGES=1)
else()
    target_compile_definitions(van-runtime-test-config PRIVATE VAN_RUNTIME_TEST_IMAGES=0)
endif()
van_target_defaults(van-runtime-test-config)
van_add_test(NAME runtime-config SUITE unit COMMAND van-runtime-test-config)

add_executable(van-runtime-test-runtime tests/test_runtime.cpp)
target_link_libraries(van-runtime-test-runtime PRIVATE van_runtime)
van_target_defaults(van-runtime-test-runtime)
van_add_test(NAME runtime-board SUITE unit COMMAND van-runtime-test-runtime)

# The Android extension without a kernel, with a stand-in renderer
# (tests/android/fake_gfx.cpp, loaded with dlopen()): renderer threads and
# the DMA hook's bounds. The extension is linked whole, as in the kernel's
# bundle (its van_runtime_extensions() replaces the runtime's weak one).
if(TARGET van_runtime_android)
    find_package(Threads REQUIRED)
    add_library(van_runtime_test_fake_gfx MODULE tests/android/fake_gfx.cpp)
    target_include_directories(van_runtime_test_fake_gfx PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(van_runtime_test_fake_gfx PRIVATE Threads::Threads)
    set_target_properties(van_runtime_test_fake_gfx PROPERTIES CXX_VISIBILITY_PRESET hidden)
    van_target_defaults(van_runtime_test_fake_gfx)

    add_executable(van-runtime-test-android tests/test_android.cpp)
    target_link_libraries(van-runtime-test-android PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    target_include_directories(van-runtime-test-android PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(van-runtime-test-android PRIVATE
        "VAN_TEST_FAKE_GFX=\"$<TARGET_FILE:van_runtime_test_fake_gfx>\"")
    add_dependencies(van-runtime-test-android van_runtime_test_fake_gfx)
    van_target_defaults(van-runtime-test-android)
    van_add_test(NAME runtime-android SUITE unit COMMAND van-runtime-test-android)
endif()

# The Android launcher (scripts/run-android.sh) with a stand-in kernel:
# --stdin, and the kernel stopped when the script is.
van_add_python_test(NAME runtime-scripts SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_run_android.py")

# The board boot test (kernel/tests/run-boot-test.sh --suite board): the
# kernel drives the runtime's devices through stock drivers, with userspace
# on the engine and in the ptrace and seccomp modes. Linux aarch64 with a
# kernel work directory (VAN_KERNEL_WORK, as the kernel boot tests).
if(VAN_KERNEL_WORK AND VAN_PLATFORM STREQUAL "linux"
   AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    foreach(mode engine ptrace seccomp)
        van_add_test(NAME runtime-board-boot-${mode} SUITE integration TIMEOUT 1800
            COMMAND bash "${PROJECT_SOURCE_DIR}/kernel/tests/run-boot-test.sh"
                --work "${VAN_KERNEL_WORK}" --refresh --runs 3 --suite board --mode ${mode}
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/runtime-board-boot-${mode}"
            REQUIRES "${VAN_KERNEL_WORK}"
            RESOURCE_LOCK van-kernel-work)
    endforeach()
endif()

# The Android boot test (tests/android-boot-test.sh; runtime/README.md,
# Running Android): an installed stock image (VAN_ANDROID_IMAGE, a vanimg
# store directory such as <store>/android-37.0_default_arm64-v8a-r6) to
# sys.boot_completed with the renderer and SELinux enforcing, in engine and
# ptrace mode; the kernel is built from the series in VAN_KERNEL_WORK.
set(VAN_ANDROID_IMAGE "" CACHE PATH "An installed image (vanimg install) for the Android boot test")
if(VAN_KERNEL_WORK AND VAN_ANDROID_IMAGE AND TARGET vanimg AND TARGET van_gfx
   AND TARGET van_runtime_android AND VAN_PLATFORM STREQUAL "linux"
   AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    foreach(mode engine ptrace)
        van_add_test(NAME runtime-android-boot-${mode} SUITE integration TIMEOUT 3600
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
                --work "${VAN_KERNEL_WORK}" --image "${VAN_ANDROID_IMAGE}"
                --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                --mode ${mode} --selinux enforcing --timeout 2400
            REQUIRES "${VAN_KERNEL_WORK}" "${VAN_ANDROID_IMAGE}/manifest.json"
            RESOURCE_LOCK van-kernel-work)
    endforeach()
endif()
