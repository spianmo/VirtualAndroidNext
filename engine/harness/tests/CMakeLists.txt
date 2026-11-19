# SPDX-License-Identifier: GPL-2.0-or-later
#
# van-user tests (Linux aarch64 only):
#   harness-unit             guest memory (mmap family, brk, permissions, maps text),
#                            path resolution under a root, ELF loading and the
#                            initial stack, run against small generated programs (unit)
#   harness-static           the guest programs below, natively and under van-user:
#                            same stdout, stderr and exit status (integration)
#   harness-busybox          applets of a static busybox (VAN_HARNESS_BUSYBOX) (integration)
#   harness-android-toybox   the API image's own toybox through linker64, from a root
#                            made by tools/make_android_sysroot.py
#                            (VAN_HARNESS_ANDROID_SYSROOT) (integration)
#   harness-bench            native vs van-user time of the benchmark (integration, perf)
#
# Guest programs are built for the guest, which is the host's ABI here: plain
# warnings-as-errors, no host policy (sanitizers, the x18 reservation).

add_executable(harness_unit_tests test_harness.cc)
target_link_libraries(harness_unit_tests PRIVATE van_user_core)
target_include_directories(harness_unit_tests PRIVATE "${PROJECT_SOURCE_DIR}/engine/tests")
van_target_defaults(harness_unit_tests)
van_add_test(NAME harness-unit SUITE unit COMMAND harness_unit_tests)

set(guest_dir "${CMAKE_CURRENT_BINARY_DIR}/guest")
set(VAN_HARNESS_GUESTS)
function(van_harness_guest name)
    cmake_parse_arguments(G "" "" "SOURCES;OPTIONS;LINK;LIBS" ${ARGN})
    set(target harness_guest_${name})
    add_executable(${target} ${G_SOURCES})
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/guest")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror ${G_OPTIONS})
    target_link_options(${target} PRIVATE ${G_LINK})
    target_link_libraries(${target} PRIVATE ${G_LIBS})
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${guest_dir}"
        POSITION_INDEPENDENT_CODE OFF)
    set(VAN_HARNESS_GUESTS ${VAN_HARNESS_GUESTS} ${target} PARENT_SCOPE)
endfunction()

van_harness_guest(arith SOURCES guest/arith.c OPTIONS -O2 LINK -static)
van_harness_guest(strings SOURCES guest/strings.c OPTIONS -O2 LINK -static)
van_harness_guest(strings_static_pie SOURCES guest/strings.c OPTIONS -O2 -fPIE LINK -static-pie)
van_harness_guest(strings_dynamic SOURCES guest/strings.c OPTIONS -O2 -fPIE LINK -pie)
van_harness_guest(fpneon_O2 SOURCES guest/fpneon.c OPTIONS -O2 LINK -static LIBS m)
van_harness_guest(fpneon_O3 SOURCES guest/fpneon.c OPTIONS -O3 LINK -static LIBS m)
van_harness_guest(crc SOURCES guest/crc.c OPTIONS -O2 -march=armv8-a+crc LINK -static)
van_harness_guest(atomics_llsc SOURCES guest/atomics.c
    OPTIONS -O2 -march=armv8-a -mno-outline-atomics LINK -static LIBS atomic)
van_harness_guest(atomics_lse SOURCES guest/atomics.c OPTIONS -O2 -march=armv8.1-a LINK -static LIBS atomic)
van_harness_guest(atomics_outline SOURCES guest/atomics.c OPTIONS -O2 -moutline-atomics LINK -static LIBS atomic)
# The profile's optional extensions (dotprod, fp16, rdm, aes/pmull, sha1/2/3/512, jscvt, lrcpc).
set(profile_march -march=armv8.3-a+crypto+sha3+dotprod+fp16+rcpc+nosm4)
van_harness_guest(isa_ext SOURCES guest/isa_ext.c OPTIONS -O2 ${profile_march} LINK -static)
van_harness_guest(fpneon_profile SOURCES guest/fpneon.c OPTIONS -O3 ${profile_march} LINK -static LIBS m)
van_harness_guest(arith_profile SOURCES guest/arith.c OPTIONS -O3 ${profile_march} LINK -static)
van_harness_guest(sortprint SOURCES guest/sortprint.c OPTIONS -O2 LINK -static)
van_harness_guest(bench SOURCES guest/bench.c OPTIONS -O2 LINK -static)
van_harness_guest(sysprobe SOURCES guest/sysprobe.c OPTIONS -O2 LINK -static)
van_harness_guest(cxx SOURCES guest/cxx.cc OPTIONS -O2 LINK -static)
add_custom_target(harness_guests ALL DEPENDS ${VAN_HARNESS_GUESTS})

set(compare "${CMAKE_CURRENT_SOURCE_DIR}/harness_compare.py")
van_add_python_test(NAME harness-static SUITE integration TIMEOUT 900
    SCRIPT "${compare}"
    ARGS --van-user $<TARGET_FILE:van-user> --suite static --guest-dir "${guest_dir}")

# A static busybox (Ubuntu's busybox-static, or one built from source).
find_program(VAN_HARNESS_BUSYBOX_FOUND NAMES busybox)
set(VAN_HARNESS_BUSYBOX "${VAN_HARNESS_BUSYBOX_FOUND}" CACHE FILEPATH "Static busybox for harness-busybox")
# An Android root from tools/make_android_sysroot.py (needs an unpacked image).
set(VAN_HARNESS_ANDROID_SYSROOT "" CACHE PATH "Android root for harness-android-toybox")

if(VAN_HARNESS_BUSYBOX)
    set(sysroot_arg)
    if(VAN_HARNESS_ANDROID_SYSROOT)
        set(sysroot_arg --sysroot "${VAN_HARNESS_ANDROID_SYSROOT}")
    endif()
    van_add_python_test(NAME harness-busybox SUITE integration TIMEOUT 900
        SCRIPT "${compare}"
        ARGS --van-user $<TARGET_FILE:van-user> --suite busybox --busybox "${VAN_HARNESS_BUSYBOX}"
             ${sysroot_arg}
        REQUIRES "${VAN_HARNESS_BUSYBOX}")
else()
    message(STATUS "harness-busybox: skipped, no busybox (set VAN_HARNESS_BUSYBOX)")
endif()

if(VAN_HARNESS_ANDROID_SYSROOT)
    van_add_python_test(NAME harness-android-toybox SUITE integration TIMEOUT 900
        SCRIPT "${compare}"
        ARGS --van-user $<TARGET_FILE:van-user> --suite android --sysroot "${VAN_HARNESS_ANDROID_SYSROOT}"
        REQUIRES "${VAN_HARNESS_ANDROID_SYSROOT}/system/bin/toybox"
                 "${VAN_HARNESS_ANDROID_SYSROOT}/apex/com.android.runtime/bin/linker64")
else()
    message(STATUS "harness-android-toybox: skipped, VAN_HARNESS_ANDROID_SYSROOT is not set")
endif()

van_add_python_test(NAME harness-bench SUITE integration LABELS perf TIMEOUT 900
    SCRIPT "${compare}"
    ARGS --van-user $<TARGET_FILE:van-user> --suite bench --guest-dir "${guest_dir}")
