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
van_add_python_test(NAME repository-input-method-selection SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_input_method.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")

# Sanitized builds (VAN_SANITIZE): ASan's fake stack gets the frames of
# returning functions back (cmake/VanCompiler.cmake)
if(VAN_SANITIZE)
    add_executable(repository_asan_fake_stack asan_fake_stack.cc)
    van_target_defaults(repository_asan_fake_stack)
    van_add_test(NAME repository-asan-fake-stack SUITE unit COMMAND repository_asan_fake_stack)
endif()

# tools/dev/dgx --sync into a local mirror through a stub ssh (skipped, 77,
# without git or rsync)
van_add_python_test(NAME tools-dgx-sync SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/dev/tests/test_dgx_sync.py"
    ARGS --script "${PROJECT_SOURCE_DIR}/tools/dev/dgx"
    SKIP_RETURN_CODE 77)

# tools/bt/hci_gen.py, the Bluetooth controller's table generator, on
# made-up packet definitions
van_add_python_test(NAME tools-bt-hci-gen SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/bt/tests/test_hci_gen.py"
    ARGS --gen "${PROJECT_SOURCE_DIR}/tools/bt/hci_gen.py")

# tools/dev/ios-device (macOS: xcrun, BSD stat) with a stub devicectl
if(CMAKE_HOST_APPLE)
    van_add_python_test(NAME tools-ios-device SUITE tooling
        SCRIPT "${PROJECT_SOURCE_DIR}/tools/dev/tests/test_ios_device.py"
        ARGS --script "${PROJECT_SOURCE_DIR}/tools/dev/ios-device")
endif()

# kernel/: the patch series, its scripts and the CPU profile copies (no kernel
# tree needed)
van_add_python_test(NAME kernel-series SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/kernel/scripts/verify-series.py")
van_add_python_test(NAME kernel-scripts SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/kernel/tests/test_kernel_scripts.py")
van_add_python_test(NAME kernel-cpu-profile SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/kernel/scripts/check-cpu-profile.py")

# kernel/: the boot test, on an aarch64 Linux host, in a work directory of its
# own (the test makes the kernel source, the kernels and the rootfs images
# there): the common suite in every userspace mode and of the freestanding
# kernel (run by the runtime's launcher with 16 KiB host pages); with an
# Android root (VAN_HARNESS_ANDROID_SYSROOT) also the common suite with the
# image's toybox and mksh, and the android suite (the Android kernel
# features) in every mode, with the binder misc devices, with
# binder.pending_frozen=0 (Android 13's profile) and of the freestanding
# kernel
set(VAN_KERNEL_WORK "" CACHE PATH "Work directory of the kernel boot test")
set(VAN_HARNESS_ANDROID_SYSROOT "" CACHE PATH "Android root for harness-android-toybox")
if(VAN_KERNEL_WORK AND VAN_PLATFORM STREQUAL "linux"
   AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(kernel_boot bash "${PROJECT_SOURCE_DIR}/kernel/tests/run-boot-test.sh"
        --work "${VAN_KERNEL_WORK}" --refresh --runs 3)
    foreach(mode engine ptrace seccomp)
        van_add_test(NAME kernel-k1-boot-${mode} SUITE integration TIMEOUT 1800
            COMMAND ${kernel_boot} --mode ${mode}
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-k1-boot-${mode}"
            REQUIRES "${VAN_KERNEL_WORK}"
            RESOURCE_LOCK van-kernel-work)
    endforeach()
    van_add_test(NAME kernel-k1-boot-freestanding SUITE integration TIMEOUT 1800
        COMMAND ${kernel_boot} --freestanding --host-page 16384
            --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-k1-boot-freestanding"
        REQUIRES "${VAN_KERNEL_WORK}"
        RESOURCE_LOCK van-kernel-work)
    # the same image on 4 vCPUs (SMP)
    van_add_test(NAME kernel-k1-boot-freestanding-smp SUITE integration TIMEOUT 1800
        COMMAND ${kernel_boot} --freestanding --host-page 16384 --vcpus 4
            --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-k1-boot-freestanding-smp"
        REQUIRES "${VAN_KERNEL_WORK}"
        RESOURCE_LOCK van-kernel-work)
    if(VAN_HARNESS_ANDROID_SYSROOT)
        set(android_root --android-sysroot "${VAN_HARNESS_ANDROID_SYSROOT}")
        set(android_inputs "${VAN_KERNEL_WORK}" "${VAN_HARNESS_ANDROID_SYSROOT}/system/bin/toybox"
            "${VAN_HARNESS_ANDROID_SYSROOT}/apex/com.android.tethering/etc/bpf/mainline/netd.o")
        van_add_test(NAME kernel-k1-boot-engine-android SUITE integration TIMEOUT 1800
            COMMAND ${kernel_boot} --mode engine ${android_root}
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-k1-boot-engine-android"
            REQUIRES ${android_inputs}
            RESOURCE_LOCK van-kernel-work)
        foreach(mode engine ptrace seccomp)
            van_add_test(NAME kernel-android-boot-${mode} SUITE integration TIMEOUT 1800
                COMMAND ${kernel_boot} --suite android --mode ${mode} ${android_root}
                    --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-android-boot-${mode}"
                REQUIRES ${android_inputs}
                RESOURCE_LOCK van-kernel-work)
        endforeach()
        van_add_test(NAME kernel-android-boot-engine-binder-misc SUITE integration TIMEOUT 1800
            COMMAND ${kernel_boot} --suite android --mode engine ${android_root}
                --append binder.misc_devices=1
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-android-boot-engine-binder-misc"
            REQUIRES ${android_inputs}
            RESOURCE_LOCK van-kernel-work)
        # a oneway call to a frozen process completes as before Linux 6.7
        # (k3binder --no-pending-frozen)
        van_add_test(NAME kernel-android-boot-engine-pending-frozen0 SUITE integration TIMEOUT 1800
            COMMAND ${kernel_boot} --suite android --mode engine ${android_root}
                --append binder.pending_frozen=0
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-android-boot-engine-pending-frozen0"
            REQUIRES ${android_inputs}
            RESOURCE_LOCK van-kernel-work)
        van_add_test(NAME kernel-android-boot-freestanding SUITE integration TIMEOUT 1800
            COMMAND ${kernel_boot} --suite android --freestanding --host-page 16384 ${android_root}
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-android-boot-freestanding"
            REQUIRES ${android_inputs}
            RESOURCE_LOCK van-kernel-work)
        van_add_test(NAME kernel-android-boot-freestanding-smp SUITE integration TIMEOUT 1800
            COMMAND ${kernel_boot} --suite android --freestanding --host-page 16384 --vcpus 4
                ${android_root}
                --scratch "${CMAKE_BINARY_DIR}/test-scratch/kernel-android-boot-freestanding-smp"
            REQUIRES ${android_inputs}
            RESOURCE_LOCK van-kernel-work)
    else()
        message(STATUS "kernel android boot tests: skipped, VAN_HARNESS_ANDROID_SYSROOT is not set")
    endif()
endif()
