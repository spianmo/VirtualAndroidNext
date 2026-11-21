# SPDX-License-Identifier: GPL-2.0-or-later
#
# runtime: the host side of the UML kernel's bridge (runtime/README.md).
#
#   van_runtime                 the board, its backends, device memory, the
#                               interrupt kick and the C ABI of
#                               include/van/um_host.h; linked into the Linux
#                               kernel's host bundle by kernel/scripts/build.sh
#   van_runtime_test_extension  test pipe services for the kernel's board
#                               boot test (a test target: only test kernels
#                               link it)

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
