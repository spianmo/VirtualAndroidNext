# SPDX-License-Identifier: GPL-2.0-or-later
#
# Repository-wide checks. Component tests live beside their component.

van_add_python_test(NAME repository-license-headers SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_license_headers.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
van_add_python_test(NAME repository-environment-portability SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_portability.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
van_add_python_test(NAME repository-cmake-tests SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_cmake_tests.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
van_add_python_test(NAME repository-no-x18 SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_x18.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")

# kernel/: the patch series, its scripts and the CPU profile copies (no kernel
# tree needed)
van_add_python_test(NAME kernel-series SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/kernel/scripts/verify-series.py")
van_add_python_test(NAME kernel-scripts SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/kernel/tests/test_kernel_scripts.py")
van_add_python_test(NAME kernel-cpu-profile SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/kernel/scripts/check-cpu-profile.py")

# kernel/: the K1 boot test, on an aarch64 Linux host, in a work directory of
# its own (the test makes the kernel source, the kernel and the rootfs there)
set(VAN_KERNEL_WORK "" CACHE PATH "Work directory of the kernel boot test")
if(VAN_KERNEL_WORK AND VAN_PLATFORM STREQUAL "linux"
   AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    foreach(mode ptrace seccomp)
        van_add_test(NAME kernel-k1-boot-${mode} SUITE integration TIMEOUT 1800
            COMMAND bash "${PROJECT_SOURCE_DIR}/kernel/tests/run-boot-test.sh"
                --work "${VAN_KERNEL_WORK}" --refresh --runs 3 --mode ${mode}
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-k1-boot-${mode}"
            REQUIRES "${VAN_KERNEL_WORK}"
            RESOURCE_LOCK van-kernel-work)
    endforeach()
endif()
