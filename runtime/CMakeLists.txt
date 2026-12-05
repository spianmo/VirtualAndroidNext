# SPDX-License-Identifier: GPL-2.0-or-later
#
# runtime: the host side of the UML kernel's bridge (runtime/README.md).
#
#   van_runtime                 the board, its backends, device memory, the
#                               interrupt kick and the C ABI of
#                               include/van/um_host.h, the in-process
#                               guest's host-peripheral checks and audio
#                               rings (src/vm_host.*, src/host_audio.*);
#                               linked into the Linux kernel's host bundle
#                               by kernel/scripts/build.sh
#   van_runtime_instance        an instance's boot planned (src/instance.h)
#                               for van-run and libvan_vm; not in the
#                               kernel's host bundle (no streams there)
#   van_runtime_adb_network     adb on the network (src/adb_network.h),
#                               for libvan_vm (Apple hosts)
#   van_runtime_android         the Android extension: pipe services, the
#                               host renderer (with services/), the
#                               Bluetooth controller's port endpoint, the
#                               guest's display cutout and the guest's
#                               files through its adbd
#   van_runtime_net_slirp       the slirp network (net.backend and
#                               wifi.backend = slirp, src/net_slirp.*) on
#                               van_slirp, libslirp of third_party/libslirp/
#                               fetch.sh with the GLib shim van_slirp_glib;
#                               built when VAN_LIBSLIRP_SOURCE names the
#                               fetched tree; linked whole into van-kernel,
#                               van-run, van-run-bridges and libvan_vm
#   van_runtime_test_extension  test pipe services for the kernel's board
#                               boot test (a test target: only test kernels
#                               link it)
#   van_runtime_test_fake_gfx   a stand-in renderer for the Android
#                               extension's unit test (a test target)
#   van_kernel_image            the freestanding kernel's image format:
#                               parsing, checks, placement (all platforms)
#   van_kernel_host             the host of the freestanding kernel: the
#                               window, the bridge table, the vCPU thread
#                               (include/van/kernel_host.h; Linux, macOS,
#                               iOS, the iOS Simulator)
#   van-kernel                  its launcher, with the Android extension when
#                               services/ is built
#   van_kernel_package()        a kernel package for Darwin hosts: the image
#                               in a signed section of a dylib (on iOS a
#                               framework) (include/van/kernel_package.h);
#                               with VAN_KERNEL_IMAGE set, libvan_kernel.dylib
#                               (macOS) or VanKernel.framework (iOS and the
#                               iOS Simulator)
#   van_vm                      the in-process guest (include/van/vm.h):
#                               libvan_vm.dylib (macOS), VanVM.framework (iOS
#                               and the iOS Simulator)
#   van_host_check              VanHostCheck.framework (iOS, a test target):
#                               the kernel host's checks of
#                               runtime-kernel-host-darwin and -image for an
#                               application on a device (tools/spikes/
#                               ios-host-check)
#   van-kernel-test             the launcher with the test extension, for the
#                               kernel's boot tests (a test target)
#   van-run-bridges             van-run with a synthetic host for the guest's
#                               peripherals, for the bridges boot test (a
#                               test target)

add_library(van_runtime STATIC
    src/config.cpp
    src/device_memory.cpp
    src/host_io.cpp
    src/json.cpp
    src/kernel_cmdline.cpp
    src/port_models.cpp
    src/runtime.cpp
    src/um_host.cpp
    src/host_audio.cpp
    src/vm_host.cpp
    src/vm_input.cpp
    src/working_set.cpp
)
add_library(van::runtime ALIAS van_runtime)
target_include_directories(van_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(van_runtime PUBLIC van::devices)
# Runs inside the kernel's host bundle: no exceptions (the bundle has no
# exception runtime); RTTI as the devices library it extends.
van_target_defaults(van_runtime NO_EXCEPTIONS)
target_compile_options(van_runtime PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

# An instance's boot planned (src/instance.h) for van-run and the in-process
# guest; not in the kernel's host bundle, whose C++ runtime has no streams.
add_library(van_runtime_instance STATIC src/instance.cpp)
target_link_libraries(van_runtime_instance PUBLIC van_runtime)
van_target_defaults(van_runtime_instance NO_EXCEPTIONS)

# adb on the network (README.md, adb on the network): the listener that
# does adb's authentication itself before a computer reaches the guest's
# adbd (src/adb_auth.*, src/adb_network.*), for libvan_vm; Apple hosts
# (Security.framework and CommonCrypto verify and name the keys)
if(APPLE)
    add_library(van_runtime_adb_network STATIC src/adb_auth.cpp src/adb_network.cpp)
    target_link_libraries(van_runtime_adb_network PUBLIC van_runtime "-framework Security"
        "-framework CoreFoundation")
    van_target_defaults(van_runtime_adb_network NO_EXCEPTIONS)
endif()

# The Android extension ("android"): the pipe services of services/ and the
# host renderer of gfx/ (loaded with dlopen(); only its C header is used
# here). Linked whole into the kernel's host bundle by
# kernel/scripts/build.sh --android-extension.
if(TARGET van_services)
    add_library(van_runtime_android STATIC android/android_extension.cpp android/apk_profile.cpp
        android/bluetooth.cpp android/fingerprint_requests.cpp android/guest_adb.cpp android/guest_cutout.cpp
        android/guest_files.cpp android/guest_keyboard.cpp android/guest_notifications.cpp
        android/userdata_grow.cpp android/host_codecs.cpp android/ring_vibration.cpp)
    # guest_adb.cpp includes the keyboard haptics overlay's APK, generated
    # by android/overlays/build-overlay.py, and guest_notifications.cpp the
    # notification helper's, by android/helpers/build-helper.py (checked in)
    set_source_files_properties(android/guest_adb.cpp PROPERTIES OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/android/overlays/latinime_haptics_apk.inc")
    set_source_files_properties(android/guest_notifications.cpp PROPERTIES OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/android/helpers/notification_helper_apk.inc")
    target_include_directories(van_runtime_android PRIVATE "${PROJECT_SOURCE_DIR}/gfx/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(van_runtime_android PUBLIC van_runtime van::services ${CMAKE_DL_LIBS})
    # zlib (an APK's baseline profile and its .dm: android/apk_profile.h):
    # the platform's, as the images library takes it
    if(APPLE)
        target_link_libraries(van_runtime_android PUBLIC z)
    else()
        if(VAN_ZLIB_ROOT)
            set(ZLIB_ROOT "${VAN_ZLIB_ROOT}")
        endif()
        find_package(ZLIB REQUIRED)
        target_link_libraries(van_runtime_android PUBLIC ZLIB::ZLIB)
    endif()
    van_target_defaults(van_runtime_android NO_EXCEPTIONS)
    target_compile_options(van_runtime_android PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

    # van-apk-dm (hosts): the .dm the runtime's install makes of an APK's
    # baseline profile, for a guest's API level (README.md, The guest's files)
    if(NOT VAN_PLATFORM MATCHES "^ios")
        add_executable(van-apk-dm src/van_apk_dm_main.cpp)
        target_include_directories(van-apk-dm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/android")
        target_link_libraries(van-apk-dm PRIVATE van_runtime_android)
        van_target_defaults(van-apk-dm)
    endif()
endif()

add_library(van_runtime_test_extension STATIC tests/extension/test_extension.cpp)
target_link_libraries(van_runtime_test_extension PUBLIC van_runtime)
van_target_defaults(van_runtime_test_extension NO_EXCEPTIONS)
target_compile_options(van_runtime_test_extension PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

# The slirp network (README.md, The slirp network): libslirp from the tree
# third_party/libslirp/fetch.sh extracted (the pin of source.env; its
# default destination is the default here), built with the GLib shim of
# src/slirp_glib/, the upstream warning flags (meson's warning_level 1) and
# its assert()s, and the backend on it. Without the tree neither is built.
file(STRINGS "${PROJECT_SOURCE_DIR}/third_party/libslirp/source.env" slirp_pin REGEX "^LIBSLIRP_[A-Z0-9_]+=")
foreach(line IN LISTS slirp_pin)
    string(REGEX MATCH "^(LIBSLIRP_[A-Z0-9_]+)=\"?([^\"]*)\"?$" _ "${line}")
    set(${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
endforeach()
set(slirp_default "${PROJECT_SOURCE_DIR}/.build/third_party/libslirp/${LIBSLIRP_TOP}")
if(NOT EXISTS "${slirp_default}")
    set(slirp_default "")
endif()
set(VAN_LIBSLIRP_SOURCE "${slirp_default}" CACHE PATH
    "The libslirp tree of third_party/libslirp/fetch.sh (empty: no slirp network)")
if(VAN_LIBSLIRP_SOURCE)
    set(slirp_src "${VAN_LIBSLIRP_SOURCE}/src")
    set(slirp_pin_file "${VAN_LIBSLIRP_SOURCE}/.van-pin")
    set(slirp_want "LIBSLIRP_VERSION=${LIBSLIRP_VERSION}\nLIBSLIRP_ARCHIVE_SHA256=${LIBSLIRP_ARCHIVE_SHA256}\n")
    if(EXISTS "${slirp_pin_file}")
        file(READ "${slirp_pin_file}" slirp_have)
    else()
        set(slirp_have "")
    endif()
    if(NOT slirp_have STREQUAL slirp_want)
        message(FATAL_ERROR "VAN_LIBSLIRP_SOURCE ${VAN_LIBSLIRP_SOURCE} is not libslirp ${LIBSLIRP_VERSION} "
            "of third_party/libslirp/source.env: run third_party/libslirp/fetch.sh")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/third_party/libslirp/source.env" "${slirp_pin_file}")

    # libslirp's public header and its version header, alone in one directory
    set(slirp_include "${CMAKE_CURRENT_BINARY_DIR}/slirp/include")
    string(REPLACE "." ";" slirp_v "${LIBSLIRP_VERSION}")
    list(GET slirp_v 0 SLIRP_MAJOR_VERSION)
    list(GET slirp_v 1 SLIRP_MINOR_VERSION)
    list(GET slirp_v 2 SLIRP_MICRO_VERSION)
    set(SLIRP_VERSION_STRING "\"${LIBSLIRP_VERSION}\"")
    configure_file("${slirp_src}/libslirp-version.h.in" "${slirp_include}/libslirp-version.h" @ONLY)
    configure_file("${slirp_src}/libslirp.h" "${slirp_include}/libslirp.h" COPYONLY)

    # The GLib shim (first-party)
    add_library(van_slirp_glib STATIC src/slirp_glib/glib.c)
    target_include_directories(van_slirp_glib PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/slirp_glib")
    van_target_defaults(van_slirp_glib)

    # libslirp's sources, as its meson.build lists them
    set(slirp_sources)
    foreach(f arp_table bootp cksum dhcpv6 dnssearch if ip6_icmp ip6_input ip6_output ip_icmp ip_input
            ip_output mbuf misc ncsi ndp_table sbuf slirp socket state stream tcp_input tcp_output tcp_subr
            tcp_timer tftp udp udp6 util version vmstate)
        list(APPEND slirp_sources "${slirp_src}/${f}.c")
    endforeach()
    add_library(van_slirp STATIC ${slirp_sources})
    target_include_directories(van_slirp PUBLIC "${slirp_include}"
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/slirp_glib" "${slirp_src}")
    target_compile_definitions(van_slirp PRIVATE "G_LOG_DOMAIN=\"Slirp\"" BUILDING_LIBSLIRP)
    # its assert()s stay in every build type, as meson builds it (b_ndebug=false)
    target_compile_options(van_slirp PRIVATE -Wall -Wmissing-prototypes -Wstrict-prototypes
        -Wredundant-decls -Wundef -Wwrite-strings -fno-omit-frame-pointer -UNDEBUG)
    if(VAN_PLATFORM STREQUAL "linux")
        target_compile_options(van_slirp PRIVATE -ffixed-x18)
    endif()
    if(VAN_SANITIZE)
        # all but the alignment check: libslirp's TCP reassembly queue
        # (tcpip.h, tcpiphdr2qlink) overlays a struct qlink 4 bytes off its
        # alignment in every mbuf, by design; plain loads and stores, which
        # arm64 allows unaligned
        target_compile_options(van_slirp PRIVATE -fsanitize=address,undefined -fno-sanitize=alignment
            -fno-sanitize-recover=all ${VAN_ASAN_COMPILE_OPTIONS})
    endif()
    target_link_libraries(van_slirp PRIVATE van_slirp_glib)
    if(APPLE)
        # res_ninit() and res_getservers() for the host's nameservers
        target_link_libraries(van_slirp PUBLIC resolv)
    endif()

    find_package(Threads REQUIRED)
    add_library(van_runtime_net_slirp STATIC src/net_slirp.cpp)
    target_link_libraries(van_runtime_net_slirp PUBLIC van_runtime PRIVATE van_slirp Threads::Threads)
    van_target_defaults(van_runtime_net_slirp NO_EXCEPTIONS)
    target_compile_options(van_runtime_net_slirp PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)
endif()

# The freestanding kernel (README.md, "The freestanding kernel")
add_library(van_kernel_image STATIC src/kernel_image.cpp)
target_include_directories(van_kernel_image PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
van_target_defaults(van_kernel_image NO_EXCEPTIONS)

# van_kernel_package(<target> <image> [FRAMEWORK <Name>]): a dylib that
# carries the kernel ELF <image> in its 16 KiB-aligned section
# __TEXT,__van_kernel (Darwin hosts; README.md, Kernel packages). The
# linker signs it (ad hoc), an application signs it again with its own
# identity; the image is a dependency of the build. On iOS, FRAMEWORK makes
# it <Name>.framework (cmake/VanFramework.cmake), as an application embeds
# it.
include(VanFramework)
function(van_kernel_package target image)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "FRAMEWORK" "")
    set(VAN_PACKAGE_IMAGE "${image}")
    set(asm "${CMAKE_CURRENT_BINARY_DIR}/${target}.S")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/kernel_package.S.in" "${asm}" @ONLY)
    set_source_files_properties("${asm}" PROPERTIES OBJECT_DEPENDS "${image}")
    add_library(${target} SHARED "${asm}")
    set_target_properties(${target} PROPERTIES LINKER_LANGUAGE C)
    if(arg_FRAMEWORK)
        van_apple_framework(${target} NAME ${arg_FRAMEWORK})
    endif()
endfunction()

set(VAN_KERNEL_IMAGE "" CACHE FILEPATH
    "A freestanding kernel image (ELF) to package as libvan_kernel.dylib (macOS) or VanKernel.framework (iOS)")
if(VAN_PLATFORM MATCHES "^(macos|ios|ios-simulator)$" AND VAN_KERNEL_IMAGE)
    if(NOT EXISTS "${VAN_KERNEL_IMAGE}")
        message(FATAL_ERROR "VAN_KERNEL_IMAGE ${VAN_KERNEL_IMAGE} does not exist")
    endif()
    van_kernel_package(van_kernel_package "${VAN_KERNEL_IMAGE}" FRAMEWORK VanKernel)
    if(VAN_PLATFORM STREQUAL "macos")
        set_target_properties(van_kernel_package PROPERTIES OUTPUT_NAME van_kernel)
    endif()
endif()

# The Darwin host also on iOS devices and in the iOS Simulator (a macOS
# process: macOS's window placement, memory and code signing; docs/
# architecture.md, Darwin host on iOS); the launchers that need fork() and
# exec() (van-kernel, van-run) only on Linux and macOS.
if(TARGET van_engine AND VAN_PLATFORM MATCHES "^(linux|macos|ios|ios-simulator)$")
    find_package(Threads REQUIRED)
    if(VAN_PLATFORM STREQUAL "linux")
        set(kernel_host_platform src/kernel_host_linux.cpp)
    else()
        set(kernel_host_platform src/kernel_host_darwin.cpp)
    endif()
    set(van_kernel_launchers ON)
    if(VAN_PLATFORM MATCHES "^ios")
        set(van_kernel_launchers OFF)
    endif()
    add_library(van_kernel_host STATIC src/kernel_host.cpp ${kernel_host_platform} src/call_on_stack.S)
    target_link_libraries(van_kernel_host PUBLIC van_kernel_image van_runtime van_engine van_hotset Threads::Threads
        ${CMAKE_DL_LIBS})
    # the Mac and Linux units tier (engine_units; development and measurement, never iOS)
    if(VAN_PLATFORM MATCHES "^(linux|macos)$" AND TARGET van_codegen)
        target_sources(van_kernel_host PRIVATE src/units_tier.cpp)
        target_link_libraries(van_kernel_host PUBLIC van_codegen)
        target_compile_definitions(van_kernel_host PRIVATE VAN_UNITS_TIER=1)
    endif()
    van_target_defaults(van_kernel_host NO_EXCEPTIONS)
    target_compile_options(van_kernel_host PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)


    # the in-process guest's native-code pipeline (README.md, Native code):
    # the profile of the kernel host's samples, units from van_codegen, packs
    # from van_pack, their store, signature and loading; for libvan_vm (and
    # its tests on every host: Linux makes packs but loads none)
    if(TARGET van_codegen AND TARGET van_pack)
        add_library(van_runtime_native STATIC src/native_code.cpp src/native_packs.cpp src/native_profile.cpp
            src/native_store.cpp)
        target_link_libraries(van_runtime_native PUBLIC van_runtime van_engine van_codegen van_pack
            Threads::Threads ${CMAKE_DL_LIBS})
        van_target_defaults(van_runtime_native NO_EXCEPTIONS)
        # NativeCode's type information where its key function is: libvan_vm
        # and the tests (with RTTI) reference it under UBSan's vptr checks
        target_compile_options(van_runtime_native PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)
    endif()
endif()
if(TARGET van_kernel_host AND van_kernel_launchers)
    # The launcher; an extension is linked whole (its van_runtime_extensions()
    # replaces the runtime's weak one)
    add_executable(van-kernel src/van_kernel_main.cpp)
    target_link_libraries(van-kernel PRIVATE van_kernel_host)
    if(TARGET van_runtime_android)
        target_link_libraries(van-kernel PRIVATE
            "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    endif()
    if(TARGET van_runtime_net_slirp)
        target_link_libraries(van-kernel PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_net_slirp>")
    endif()
    van_target_defaults(van-kernel)

    # van-run: an instance (boot.json) booted in a child process, with its
    # logs, timeout and reboots (README.md, Running Android with van-run)
    add_executable(van-run src/van_run_main.cpp)
    target_link_libraries(van-run PRIVATE van_kernel_host van_runtime_instance)
    if(TARGET van_runtime_android)
        target_link_libraries(van-run PRIVATE
            "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    endif()
    if(TARGET van_runtime_net_slirp)
        target_link_libraries(van-run PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_net_slirp>")
    endif()
    van_target_defaults(van-run)

    # van-run-bridges: van-run with a synthetic host for the guest's
    # peripherals (tests/bridges/test_host.cpp: a camera, sensors, a fix,
    # battery steps, audio, vibration), the launcher of the bridges boot test (a test
    # target)
    if(TARGET van_runtime_android)
        add_executable(van-run-bridges src/van_run_main.cpp tests/bridges/test_host.cpp)
        target_include_directories(van-run-bridges PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/android" "${PROJECT_SOURCE_DIR}/gfx/include")
        target_link_libraries(van-run-bridges PRIVATE van_kernel_host van_runtime_instance
            "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
        if(TARGET van_runtime_net_slirp)
            target_link_libraries(van-run-bridges PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_net_slirp>")
        endif()
        van_target_defaults(van-run-bridges)
    endif()

    add_executable(van-kernel-test src/van_kernel_main.cpp)
    target_link_libraries(van-kernel-test PRIVATE van_kernel_host
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_test_extension>")
    van_target_defaults(van-kernel-test)
endif()
if(TARGET van_kernel_host)
    # libvan_vm: the in-process guest of an application (include/van/vm.h;
    # README.md, The in-process guest), exporting only van_vm_* and pack's
    # van_pack_*; macOS (libvan_vm.dylib), iOS and the iOS Simulator
    # (VanVM.framework)
    if(TARGET van_runtime_android AND VAN_PLATFORM MATCHES "^(macos|ios|ios-simulator)$")
        add_library(van_vm SHARED src/vm.cpp src/vm_files.cpp)
        target_include_directories(van_vm PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
            PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/android" "${PROJECT_SOURCE_DIR}/gfx/include")
        target_link_libraries(van_vm PRIVATE van_kernel_host van_runtime_instance van_runtime_adb_network
            van_runtime_native "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
        # the network of van_vm_host.network (the Wi-Fi's uplink); without
        # libslirp the build refuses it
        if(TARGET van_runtime_net_slirp)
            target_link_libraries(van_vm PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_net_slirp>")
            target_compile_definitions(van_vm PRIVATE VAN_VM_SLIRP=1)
        endif()
        target_link_options(van_vm PRIVATE
            "LINKER:-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/src/van_vm.exp")
        # pack's C API (pack/include/van/pack.h) for the application's
        # native-code packs: the probe today, the signing callback's packs next
        if(TARGET van_pack)
            target_link_libraries(van_vm PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_pack>")
            target_link_options(van_vm PRIVATE "LINKER:-exported_symbol,_van_pack_*")
        endif()
        set_target_properties(van_vm PROPERTIES
            CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
            INSTALL_NAME_DIR "@rpath"
            LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/van_vm.exp")
        van_target_defaults(van_vm NO_EXCEPTIONS)
        target_compile_options(van_vm PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)
        van_apple_framework(van_vm NAME VanVM)
    endif()
endif()

# The kernel host's checks on an iOS device (a test target; tools/spikes/
# ios-host-check runs them in the VanHostCheck application):
# runtime-kernel-host-darwin's (van_host_check_darwin()) and
# runtime-kernel-host-darwin-image's in each mode (van_host_check_image()),
# the same sources as the macOS tests, in VanHostCheck.framework, with the
# packages they run (VanKernelTestText.framework of tests/kernel_host/
# make_text.py and VanKernelTestImage.framework of VAN_KERNEL_TEST_IMAGE,
# the stand-in image built on Linux).
if(TARGET van_kernel_host AND VAN_PLATFORM STREQUAL "ios")
    set(text_bin "${CMAKE_CURRENT_BINARY_DIR}/kernel_host_text.bin")
    add_custom_command(OUTPUT "${text_bin}"
        COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel_host/make_text.py"
            "${text_bin}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel_host/make_text.py"
        COMMENT "the stand-in text of the Darwin host test")
    van_kernel_package(van_kernel_test_text_package "${text_bin}" FRAMEWORK VanKernelTestText)
    add_library(van_host_check SHARED tests/host_check/host_check.cpp tests/test_kernel_host_darwin.cpp
        tests/test_kernel_host.cpp)
    target_include_directories(van_host_check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
        PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_check")
    # the tests' main() functions as named entry points
    set_source_files_properties(tests/test_kernel_host_darwin.cpp PROPERTIES
        COMPILE_DEFINITIONS "VAN_TEST_MAIN=van_host_check_darwin_main")
    set_source_files_properties(tests/test_kernel_host.cpp PROPERTIES
        COMPILE_DEFINITIONS "VAN_TEST_MAIN=van_host_check_image_main")
    target_link_libraries(van_host_check PRIVATE van_kernel_host)
    van_target_defaults(van_host_check)
    van_apple_framework(van_host_check NAME VanHostCheck)
    add_dependencies(van_host_check van_kernel_test_text_package)
    set(VAN_KERNEL_TEST_IMAGE "" CACHE FILEPATH
        "The stand-in kernel image (van_kernel_test_image of a Linux build) for VanHostCheck")
    if(VAN_KERNEL_TEST_IMAGE AND EXISTS "${VAN_KERNEL_TEST_IMAGE}")
        van_kernel_package(van_kernel_test_image_package "${VAN_KERNEL_TEST_IMAGE}" FRAMEWORK VanKernelTestImage)
        add_dependencies(van_host_check van_kernel_test_image_package)
    endif()
endif()

# The Darwin platform of the host piece by piece (src/kernel_host_platform.h):
# a kernel package of two pages of instructions (tests/kernel_host/
# make_text.py) aliased and run, the window, RAM and its views, the kqueue
# timer, the idle wait, the fault frame. Not with the sanitizers (raw
# signal handling and register assembly).
if(TARGET van_kernel_host AND VAN_PLATFORM STREQUAL "macos" AND NOT VAN_SANITIZE)
    set(text_bin "${CMAKE_CURRENT_BINARY_DIR}/kernel_host_text.bin")
    add_custom_command(OUTPUT "${text_bin}"
        COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel_host/make_text.py"
            "${text_bin}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel_host/make_text.py"
        COMMENT "the stand-in text of the Darwin host test")
    van_kernel_package(van_kernel_test_text_package "${text_bin}")

    add_executable(van-runtime-test-kernel-host-darwin tests/test_kernel_host_darwin.cpp)
    target_link_libraries(van-runtime-test-kernel-host-darwin PRIVATE van_kernel_host)
    target_include_directories(van-runtime-test-kernel-host-darwin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    van_target_defaults(van-runtime-test-kernel-host-darwin)
    add_dependencies(van-runtime-test-kernel-host-darwin van_kernel_test_text_package)
    van_add_test(NAME runtime-kernel-host-darwin SUITE unit
        COMMAND van-runtime-test-kernel-host-darwin "$<TARGET_FILE:van_kernel_test_text_package>")

    # The whole host on the stand-in image of runtime-kernel-host
    # (tests/kernel_host/), built on Linux (GNU ld) and packaged here:
    # VAN_KERNEL_TEST_IMAGE names the van_kernel_test_image file of a Linux
    # build. 16 KiB host pages: the 4 KiB requests are refused.
    set(VAN_KERNEL_TEST_IMAGE "" CACHE FILEPATH
        "The stand-in kernel image (van_kernel_test_image of a Linux build) for runtime-kernel-host-darwin-image")
    if(VAN_KERNEL_TEST_IMAGE AND EXISTS "${VAN_KERNEL_TEST_IMAGE}")
        van_kernel_package(van_kernel_test_image_package "${VAN_KERNEL_TEST_IMAGE}")
        add_executable(van-runtime-test-kernel-host tests/test_kernel_host.cpp)
        target_link_libraries(van-runtime-test-kernel-host PRIVATE van_kernel_host)
        van_target_defaults(van-runtime-test-kernel-host)
        add_dependencies(van-runtime-test-kernel-host van_kernel_test_image_package)
        van_add_test(NAME runtime-kernel-host-darwin-image SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-stall SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 stall
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-smp SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 smp
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-release SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 release
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-stop SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 stop
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-stuck SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 stuck
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-fatal SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 fatal
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-pause SUITE integration TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 pause
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-pause-stuck SUITE integration TIMEOUT 60
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 pause-stuck
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        van_add_test(NAME runtime-kernel-host-darwin-image-pause-end SUITE integration TIMEOUT 60
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image_package>" 0 pause-end
            REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        # The in-process guest (van/vm.h) on the same image
        # (tests/vm/test_vm_image.cpp): the boot thread's fault signals, the
        # kernel's log of a vCPU that never left, a panic that fails the run
        # and a start after it
        if(TARGET van_vm)
            add_executable(van-runtime-test-vm-image tests/vm/test_vm_image.cpp)
            target_link_libraries(van-runtime-test-vm-image PRIVATE van_vm)
            van_target_defaults(van-runtime-test-vm-image)
            add_dependencies(van-runtime-test-vm-image van_kernel_test_image_package)
            van_add_test(NAME runtime-vm-darwin-image-mask SUITE integration TIMEOUT 120
                COMMAND van-runtime-test-vm-image "$<TARGET_FILE:van_kernel_test_image_package>" mask
                REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
            van_add_test(NAME runtime-vm-darwin-image-stuck SUITE integration TIMEOUT 120
                COMMAND van-runtime-test-vm-image "$<TARGET_FILE:van_kernel_test_image_package>" stuck
                REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
            van_add_test(NAME runtime-vm-darwin-image-fatal SUITE integration TIMEOUT 120
                COMMAND van-runtime-test-vm-image "$<TARGET_FILE:van_kernel_test_image_package>" fatal
                REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
            van_add_test(NAME runtime-vm-darwin-image-pause SUITE integration TIMEOUT 120
                COMMAND van-runtime-test-vm-image "$<TARGET_FILE:van_kernel_test_image_package>" pause
                REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
            van_add_test(NAME runtime-vm-darwin-image-pause-stuck SUITE integration TIMEOUT 60
                COMMAND van-runtime-test-vm-image "$<TARGET_FILE:van_kernel_test_image_package>" pause-stuck
                REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
            van_add_test(NAME runtime-vm-darwin-image-pause-end SUITE integration TIMEOUT 60
                COMMAND van-runtime-test-vm-image "$<TARGET_FILE:van_kernel_test_image_package>" pause-end
                REQUIRES "${VAN_KERNEL_TEST_IMAGE}")
        endif()
    endif()
endif()

if(TARGET van_engine AND VAN_PLATFORM STREQUAL "linux")
    # The kernel refusing bridge tables it cannot use, on the real image (a
    # test target: kernel/scripts/build.sh --test-extension builds it beside
    # the launcher, kernel/tests/run-boot-test.sh --freestanding runs it)
    add_executable(van-kernel-table-test tests/test_kernel_table.cpp)
    target_link_libraries(van-kernel-table-test PRIVATE van_kernel_image)
    target_include_directories(van-kernel-table-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    van_target_defaults(van-kernel-table-test)

    # The host with a stand-in image in the kernel's format (tests/kernel_host/,
    # freestanding, linked like the kernel): loading, the window, the host-page
    # rules at the system's page size and at 16 KiB, the timer, the fault hook.
    # Not with the sanitizers (the image has no runtime for them).
    if(VAN_HOST_RUNNABLE AND NOT VAN_SANITIZE)
        add_executable(van_kernel_test_image tests/kernel_host/image.c)
        target_include_directories(van_kernel_test_image PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_compile_options(van_kernel_test_image PRIVATE
            -Wall -Wextra -Werror -ffixed-x18 -fno-omit-frame-pointer -ffreestanding -fno-builtin
            -fPIE -fno-stack-protector -mgeneral-regs-only -mno-outline-atomics
            -mbranch-protection=none -fno-asynchronous-unwind-tables -fno-unwind-tables)
        set(image_lds "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel_host/image.lds")
        # freestanding even in a ThreadSanitizer build of the host
        # (CMAKE_EXE_LINKER_FLAGS=-fsanitize=thread)
        target_link_options(van_kernel_test_image PRIVATE -fno-sanitize=all
            -nostdlib -pie -Wl,--no-dynamic-linker -Wl,-z,text -Wl,-z,norelro
            -Wl,-z,max-page-size=0x4000 -Wl,-z,noexecstack -Wl,--no-undefined
            -Wl,--build-id=none "-Wl,-T,${image_lds}")
        set_target_properties(van_kernel_test_image PROPERTIES LINK_DEPENDS "${image_lds}")

        add_executable(van-runtime-test-kernel-host tests/test_kernel_host.cpp)
        target_link_libraries(van-runtime-test-kernel-host PRIVATE van_kernel_host)
        target_include_directories(van-runtime-test-kernel-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        van_target_defaults(van-runtime-test-kernel-host)
        add_dependencies(van-runtime-test-kernel-host van_kernel_test_image)
        van_add_test(NAME runtime-kernel-host SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 0)
        van_add_test(NAME runtime-kernel-host-16k SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384)
        van_add_test(NAME runtime-kernel-host-stall SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 0 stall)
        van_add_test(NAME runtime-kernel-host-smp SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 smp)
        van_add_test(NAME runtime-kernel-host-release SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 0 release)
        van_add_test(NAME runtime-kernel-host-stop SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 stop)
        van_add_test(NAME runtime-kernel-host-stuck SUITE unit TIMEOUT 120
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 stuck)
        van_add_test(NAME runtime-kernel-host-fatal SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 fatal)
        van_add_test(NAME runtime-kernel-host-pause SUITE unit
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 pause)
        van_add_test(NAME runtime-kernel-host-pause-stuck SUITE unit TIMEOUT 60
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 pause-stuck)
        van_add_test(NAME runtime-kernel-host-pause-end SUITE unit TIMEOUT 60
            COMMAND van-runtime-test-kernel-host "$<TARGET_FILE:van_kernel_test_image>" 16384 pause-end)
    endif()
endif()

if(NOT VAN_HOST_RUNNABLE)
    return()
endif()

add_executable(van-runtime-test-config tests/test_config.cpp)
target_link_libraries(van-runtime-test-config PRIVATE van_runtime_instance)
target_include_directories(van-runtime-test-config PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(TARGET van_images)
    target_link_libraries(van-runtime-test-config PRIVATE van_images)
    target_compile_definitions(van-runtime-test-config PRIVATE VAN_RUNTIME_TEST_IMAGES=1)
else()
    target_compile_definitions(van-runtime-test-config PRIVATE VAN_RUNTIME_TEST_IMAGES=0)
endif()
van_target_defaults(van-runtime-test-config)
van_add_test(NAME runtime-config SUITE unit COMMAND van-runtime-test-config)

# The host's lifecycle without a kernel: the guest's clock across
# suspensions, the vCPU hints' scheduling classes, the default vCPUs, the
# working set
if(TARGET van_kernel_host)
    add_executable(van-runtime-test-host-lifecycle tests/test_host_lifecycle.cpp)
    target_link_libraries(van-runtime-test-host-lifecycle PRIVATE van_kernel_host)
    target_include_directories(van-runtime-test-host-lifecycle PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    van_target_defaults(van-runtime-test-host-lifecycle)
    van_add_test(NAME runtime-host-lifecycle SUITE unit COMMAND van-runtime-test-host-lifecycle)
endif()

add_executable(van-runtime-test-kernel-image tests/test_kernel_image.cpp)
target_link_libraries(van-runtime-test-kernel-image PRIVATE van_kernel_image)
target_include_directories(van-runtime-test-kernel-image PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
van_target_defaults(van-runtime-test-kernel-image)
van_add_test(NAME runtime-kernel-image SUITE unit COMMAND van-runtime-test-kernel-image)

# The in-process guest's input mapping (src/vm_input.h)
add_executable(van-runtime-test-vm-input tests/test_vm_input.cpp)
target_link_libraries(van-runtime-test-vm-input PRIVATE van_runtime)
target_include_directories(van-runtime-test-vm-input PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
van_target_defaults(van-runtime-test-vm-input)
van_add_test(NAME runtime-vm-input SUITE unit COMMAND van-runtime-test-vm-input)

# adb on the network (src/adb_network.h): adb's messages and keys, the
# handshake, and the listener with fake computers (keys of Security.framework)
# in front of a fake adbd; with Android's platform tools' adb (VAN_ADB, found
# in the SDK by default) also that adb against it (integration)
if(TARGET van_runtime_adb_network)
    find_package(Threads REQUIRED)
    add_executable(van-runtime-test-adb-network tests/test_adb_network.cpp)
    target_link_libraries(van-runtime-test-adb-network PRIVATE van_runtime_adb_network Threads::Threads)
    target_include_directories(van-runtime-test-adb-network PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    van_target_defaults(van-runtime-test-adb-network)
    van_add_test(NAME runtime-adb-network SUITE unit COMMAND van-runtime-test-adb-network)

    find_program(VAN_ADB adb HINTS "$ENV{ANDROID_HOME}/platform-tools" "$ENV{ANDROID_SDK_ROOT}/platform-tools"
        "$ENV{HOME}/Library/Android/sdk/platform-tools")
    if(VAN_ADB)
        add_executable(van-runtime-test-adb-network-adb tests/test_adb_network_adb.cpp)
        target_link_libraries(van-runtime-test-adb-network-adb PRIVATE van_runtime_adb_network Threads::Threads)
        target_include_directories(van-runtime-test-adb-network-adb PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        van_target_defaults(van-runtime-test-adb-network-adb)
        van_add_test(NAME runtime-adb-network-adb SUITE integration TIMEOUT 300
            COMMAND van-runtime-test-adb-network-adb "${VAN_ADB}")
    endif()
endif()

# The in-process guest's host peripherals (src/vm_host.h): van_vm_host by
# its size and version, the battery, a camera's latest frame
# the native-code pipeline without a kernel (README.md, Native code): every
# host the profile, the pack directory and the fingerprint; macOS on arm64
# the whole path on an engine of its own (packs made, signed, loaded, run)
if(TARGET van_runtime_native)
    add_executable(van-runtime-test-native tests/test_native.cpp)
    target_link_libraries(van-runtime-test-native PRIVATE van_runtime_native)
    target_include_directories(van-runtime-test-native PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(van-runtime-test-native PRIVATE VAN_PACK_DATA_DIR="${PROJECT_SOURCE_DIR}/pack/data")
    if(APPLE)
        target_link_libraries(van-runtime-test-native PRIVATE "-framework Security" "-framework CoreFoundation")
    endif()
    van_target_defaults(van-runtime-test-native)
    van_add_test(NAME runtime-native SUITE unit COMMAND van-runtime-test-native)
endif()

add_executable(van-runtime-test-vm-host tests/test_vm_host.cpp)
target_link_libraries(van-runtime-test-vm-host PRIVATE van_runtime)
target_include_directories(van-runtime-test-vm-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
van_target_defaults(van-runtime-test-vm-host)
van_add_test(NAME runtime-vm-host SUITE unit COMMAND van-runtime-test-vm-host)

# How the in-process guest's boot thread ends a run (src/vm_run_end.h): a
# halt, a reboot, a lost GPU context, a stop meanwhile, a stuck vCPU
add_executable(van-runtime-test-vm-run-end tests/vm/test_vm_run_end.cpp)
target_include_directories(van-runtime-test-vm-run-end PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
van_target_defaults(van-runtime-test-vm-run-end)
van_add_test(NAME runtime-vm-run-end SUITE unit COMMAND van-runtime-test-vm-run-end)

# The host's side of the guest's sound (src/host_audio.h): the SPSC rings
# and their streams, from threads (also under ThreadSanitizer)
add_executable(van-runtime-test-audio-ring tests/test_audio_ring.cpp)
target_link_libraries(van-runtime-test-audio-ring PRIVATE van_runtime)
target_include_directories(van-runtime-test-audio-ring PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
van_target_defaults(van-runtime-test-audio-ring)
van_add_test(NAME runtime-audio-ring SUITE unit COMMAND van-runtime-test-audio-ring)

# The slirp network without a guest: a stand-in guest's frames through the
# backend (DHCP, DNS, ICMP, UDP and TCP to listeners on the host's
# loopback), offline; and the option through Runtime::create(). The
# library is linked whole, as in van-run (its van_runtime_net_backends()
# replaces the runtime's weak one).
if(TARGET van_runtime_net_slirp)
    add_executable(van-runtime-test-net-slirp tests/test_net_slirp.cpp)
    target_link_libraries(van-runtime-test-net-slirp PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_net_slirp>" Threads::Threads)
    target_include_directories(van-runtime-test-net-slirp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/devices/tests/support")
    van_target_defaults(van-runtime-test-net-slirp)
    van_add_test(NAME runtime-net-slirp SUITE unit COMMAND van-runtime-test-net-slirp)
endif()
# third_party/libslirp/fetch.sh: the pin's format, a wrong archive refused,
# the cache's archive (when there) extracted for the pin
van_add_python_test(NAME runtime-slirp-fetch SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_slirp_fetch.py")

add_executable(van-runtime-test-runtime tests/test_runtime.cpp)
target_link_libraries(van-runtime-test-runtime PRIVATE van_runtime)
# the console guest of the devices' tests drives the console sinks
target_include_directories(van-runtime-test-runtime PRIVATE "${PROJECT_SOURCE_DIR}/devices/tests/support")
van_target_defaults(van-runtime-test-runtime)
van_add_test(NAME runtime-board SUITE unit COMMAND van-runtime-test-runtime)

# The console ports' model endpoints (src/port_models.h: the modem, the UWB
# controller) driven by the devices' console guest
add_executable(van-runtime-test-port-models tests/test_port_models.cpp)
target_link_libraries(van-runtime-test-port-models PRIVATE van_runtime)
target_include_directories(van-runtime-test-port-models PRIVATE "${PROJECT_SOURCE_DIR}/devices/tests/support")
van_target_defaults(van-runtime-test-port-models)
van_add_test(NAME runtime-port-models SUITE unit COMMAND van-runtime-test-port-models)

# The Android extension without a kernel, with a stand-in renderer
# (tests/android/fake_gfx.cpp, loaded with dlopen()): renderer threads and
# the DMA hook's bounds; an embedder's host peripherals through the guest's
# pipes (services/tests/support/fake_pipe.h). The extension is linked
# whole, as in the kernel's bundle (its van_runtime_extensions() replaces
# the runtime's weak one).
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
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/android"
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/services/tests/support")
    target_compile_definitions(van-runtime-test-android PRIVATE
        "VAN_TEST_FAKE_GFX=\"$<TARGET_FILE:van_runtime_test_fake_gfx>\"")
    add_dependencies(van-runtime-test-android van_runtime_test_fake_gfx)
    van_target_defaults(van-runtime-test-android)
    van_add_test(NAME runtime-android SUITE unit COMMAND van-runtime-test-android)

    # The process's renderer across runs (tests/test_android_renderer.cpp,
    # a process of its own): each run's display given to it, the checks of
    # renderer_serves()
    add_executable(van-runtime-test-android-renderer tests/test_android_renderer.cpp)
    target_link_libraries(van-runtime-test-android-renderer PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    target_include_directories(van-runtime-test-android-renderer PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/android")
    target_compile_definitions(van-runtime-test-android-renderer PRIVATE
        "VAN_TEST_FAKE_GFX=\"$<TARGET_FILE:van_runtime_test_fake_gfx>\"")
    add_dependencies(van-runtime-test-android-renderer van_runtime_test_fake_gfx)
    van_target_defaults(van-runtime-test-android-renderer)
    van_add_test(NAME runtime-android-renderer SUITE unit COMMAND van-runtime-test-android-renderer)

    # The renderer's GPU gate through the extension (tests/test_android_gpu.cpp,
    # a process of its own each): a pause before the renderer, its bound and
    # reason, a lost GPU context to the embedder; a renderer without the gate
    add_executable(van-runtime-test-android-gpu tests/test_android_gpu.cpp)
    target_link_libraries(van-runtime-test-android-gpu PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    target_include_directories(van-runtime-test-android-gpu PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/android")
    target_compile_definitions(van-runtime-test-android-gpu PRIVATE
        "VAN_TEST_FAKE_GFX=\"$<TARGET_FILE:van_runtime_test_fake_gfx>\"")
    add_dependencies(van-runtime-test-android-gpu van_runtime_test_fake_gfx)
    van_target_defaults(van-runtime-test-android-gpu)
    van_add_test(NAME runtime-android-gpu SUITE unit
        COMMAND van-runtime-test-android-gpu gpu_gate_through_the_extension)
    van_add_test(NAME runtime-android-gpu-none SUITE unit COMMAND van-runtime-test-android-gpu gpu_without_a_gate)

    # The renderer's Vulkan for the guest's Vulkan driver
    # (tests/test_android_vulkan.cpp, a process of its own each): a guest with
    # a driver gets a renderer with Vulkan, or its run does not start
    add_executable(van-runtime-test-android-vulkan tests/test_android_vulkan.cpp)
    target_link_libraries(van-runtime-test-android-vulkan PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    target_include_directories(van-runtime-test-android-vulkan PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/android")
    target_compile_definitions(van-runtime-test-android-vulkan PRIVATE
        "VAN_TEST_FAKE_GFX=\"$<TARGET_FILE:van_runtime_test_fake_gfx>\"")
    add_dependencies(van-runtime-test-android-vulkan van_runtime_test_fake_gfx)
    van_target_defaults(van-runtime-test-android-vulkan)
    van_add_test(NAME runtime-android-vulkan SUITE unit COMMAND van-runtime-test-android-vulkan vulkan_with)
    van_add_test(NAME runtime-android-vulkan-refused SUITE unit
        COMMAND van-runtime-test-android-vulkan vulkan_refused)

    # The host video decoders (android/host_codecs.h, a process of its own):
    # the plan from the boot properties, the media sub-device served on the
    # board's goldfish_address_space, pictures to the renderer on a host
    # thread, the pause and the report
    add_executable(van-runtime-test-android-host-codecs tests/test_android_host_codecs.cpp)
    target_link_libraries(van-runtime-test-android-host-codecs PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS})
    target_include_directories(van-runtime-test-android-host-codecs PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/android")
    target_compile_definitions(van-runtime-test-android-host-codecs PRIVATE
        "VAN_TEST_FAKE_GFX=\"$<TARGET_FILE:van_runtime_test_fake_gfx>\"")
    add_dependencies(van-runtime-test-android-host-codecs van_runtime_test_fake_gfx)
    van_target_defaults(van-runtime-test-android-host-codecs)
    van_add_test(NAME runtime-android-host-codecs SUITE unit COMMAND van-runtime-test-android-host-codecs)

    # The Android extension's adb client of the guest's adbd
    # (android/guest_adb.h): its messages, and a shell command over a
    # guest's vsock driver (devices/tests/support) with a scripted adbd
    add_executable(van-runtime-test-guest-adb tests/test_guest_adb.cpp)
    target_link_libraries(van-runtime-test-guest-adb PRIVATE van_runtime_android Threads::Threads)
    target_include_directories(van-runtime-test-guest-adb PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android" "${PROJECT_SOURCE_DIR}/devices/tests/support")
    van_target_defaults(van-runtime-test-guest-adb)
    van_add_test(NAME runtime-guest-adb SUITE unit COMMAND van-runtime-test-guest-adb)

    # The guest's fingerprint requests from its HAL's and its power
    # service's log lines (android/fingerprint_requests.h), on the lines
    # of a boot of the API 37 image
    add_executable(van-runtime-test-fingerprint-requests tests/test_fingerprint_requests.cpp)
    target_link_libraries(van-runtime-test-fingerprint-requests PRIVATE van_runtime_android)
    target_include_directories(van-runtime-test-fingerprint-requests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android")
    van_target_defaults(van-runtime-test-fingerprint-requests)
    van_add_test(NAME runtime-fingerprint-requests SUITE unit COMMAND van-runtime-test-fingerprint-requests)

    # Telecom's lines of its ring's vibration (android/ring_vibration.h), on
    # the lines of the API 37 image, and the silence per API level
    add_executable(van-runtime-test-ring-vibration tests/test_ring_vibration.cpp)
    target_link_libraries(van-runtime-test-ring-vibration PRIVATE van_runtime_android)
    target_include_directories(van-runtime-test-ring-vibration PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android")
    van_target_defaults(van-runtime-test-ring-vibration)
    van_add_test(NAME runtime-ring-vibration SUITE unit COMMAND van-runtime-test-ring-vibration)

    # The guest's files through its adbd (android/guest_files.h): the sync
    # protocol's records, paths and the tools' output, and the operations
    # over a guest's vsock driver with a fake adbd (sync: and shell:)
    add_executable(van-runtime-test-guest-files tests/test_guest_files.cpp)
    target_link_libraries(van-runtime-test-guest-files PRIVATE van_runtime_android Threads::Threads)
    target_include_directories(van-runtime-test-guest-files PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android" "${PROJECT_SOURCE_DIR}/devices/tests/support")
    van_target_defaults(van-runtime-test-guest-files)
    van_add_test(NAME runtime-guest-files SUITE unit COMMAND van-runtime-test-guest-files)

    # An APK's baseline profile as its install's .dm (android/apk_profile.h):
    # zip archives, ART's profile versions 010 and 015 against layouts
    # written out by hand, the checks against the APK's dex files
    add_executable(van-runtime-test-apk-profile tests/test_apk_profile.cpp)
    target_link_libraries(van-runtime-test-apk-profile PRIVATE van_runtime_android)
    target_include_directories(van-runtime-test-apk-profile PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android")
    van_target_defaults(van-runtime-test-apk-profile)
    van_add_test(NAME runtime-apk-profile SUITE unit COMMAND van-runtime-test-apk-profile)

    # The guest's keyboard (android/guest_keyboard.h): its decision on the
    # setting's value and writer, the commands and their read-back, and the
    # worker with a scripted shell (retries, coalesced changes, a stop in
    # the middle of a write)
    add_executable(van-runtime-test-guest-keyboard tests/test_guest_keyboard.cpp)
    target_link_libraries(van-runtime-test-guest-keyboard PRIVATE van_runtime_android Threads::Threads)
    target_include_directories(van-runtime-test-guest-keyboard PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android")
    van_target_defaults(van-runtime-test-guest-keyboard)
    van_add_test(NAME runtime-guest-keyboard SUITE unit COMMAND van-runtime-test-guest-keyboard)

    # The userdata filesystem's grow (android/userdata_grow.h): the record,
    # the commands and the decisions on the API 37 image's answers
    add_executable(van-runtime-test-userdata-grow tests/test_userdata_grow.cpp)
    target_link_libraries(van-runtime-test-userdata-grow PRIVATE van_runtime_android)
    target_include_directories(van-runtime-test-userdata-grow PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    van_target_defaults(van-runtime-test-userdata-grow)
    van_add_test(NAME runtime-userdata-grow SUITE unit COMMAND van-runtime-test-userdata-grow)

    # The guest's notifications (android/guest_notifications.h): the
    # channel's frames, the helper's messages, its install, allow and
    # removal against a model of the guest's packages and listeners, the
    # worker with a scripted shell and channel; and the adb service stream
    # (guest_service_stream()) over a guest's vsock driver
    add_executable(van-runtime-test-guest-notifications tests/test_guest_notifications.cpp)
    target_link_libraries(van-runtime-test-guest-notifications PRIVATE van_runtime_android Threads::Threads)
    target_include_directories(van-runtime-test-guest-notifications PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/android" "${PROJECT_SOURCE_DIR}/devices/tests/support")
    van_target_defaults(van-runtime-test-guest-notifications)
    van_add_test(NAME runtime-guest-notifications SUITE unit COMMAND van-runtime-test-guest-notifications)

    # Its inits that fail after and before they made the run's keyboard
    # worker: no keyboard change reaches a failed init's worker (a process
    # of its own: the test fills the pipe registry)
    add_executable(van-runtime-test-android-init tests/test_android_init.cpp)
    target_link_libraries(van-runtime-test-android-init PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,van_runtime_android>" ${CMAKE_DL_LIBS} Threads::Threads)
    target_include_directories(van-runtime-test-android-init PRIVATE
        "${PROJECT_SOURCE_DIR}/gfx/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/android")
    van_target_defaults(van-runtime-test-android-init)
    van_add_test(NAME runtime-android-init SUITE unit COMMAND van-runtime-test-android-init)
endif()

# The Android launcher (scripts/run-android.sh) with a stand-in kernel:
# --stdin, and the kernel stopped when the script is.
van_add_python_test(NAME runtime-scripts SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_run_android.py")

# The Android boot test's script (tests/android-boot-test.sh, --kernel
# --launcher) with a stand-in launcher, vanimg and adbd: an unresponsive
# guest, the host page passed on, a kernel process left behind stopped.
van_add_python_test(NAME runtime-boot-test-script SUITE tooling TIMEOUT 300 SKIP_RETURN_CODE 77
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_android_boot_script.py")

# The boot test's log checks after --suspend (tests/suspension-check.py) on
# synthetic logs: only the lines since the stop count, an ANR fails only
# when it is the system process's.
van_add_python_test(NAME runtime-suspension-check SUITE tooling TIMEOUT 60
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_suspension_check.py")

# the plan of the older levels' boot tests (tests/tier-images.cmake): one
# image per level, 33 and 34 only with the guest Vulkan probe
van_add_test(NAME runtime-tier-images SUITE tooling TIMEOUT 60
    COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tier_images.cmake")
# runtime-vm-darwin's checks (tests/vm/vm-test.py) on a stand-in probe and
# guest: the frame windows (a static screen, the display off), the search
# field's text from the window hierarchy, the retry after a recreated
# search activity, the waits' end when the probe ended, the WebView page's
# verdict (runtime-vm-darwin-webview).
van_add_python_test(NAME runtime-vm-test-script SUITE tooling TIMEOUT 60
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vm_test_script.py")

# The keyboard haptics overlay's embedded APK (android/overlays/): the
# generator's output of the current sources, its v2 signature with AOSP's
# test key shared, the names guest_adb.h uses
van_add_python_test(NAME runtime-haptics-overlay SUITE tooling TIMEOUT 60
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_haptics_overlay.py")

# The notification helper's embedded APK (android/helpers/): the
# generator's output of the current sources, its v2 signature with AOSP's
# test key testkey, no permission requested and no launcher activity, its
# two labels, the names guest_notifications.h uses
van_add_python_test(NAME runtime-notification-helper SUITE tooling TIMEOUT 60
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_notification_helper.py")

# The helper's image rules (ImageRules.java: sizes, bound, id, the ids sent
# against the host's cache, the icons drawn) and its writer's queue
# (Outbox.java: bounds of count and bytes) on a host's JVM; skipped without a JDK
van_add_python_test(NAME runtime-notification-images SUITE tooling TIMEOUT 120
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_notification_images.py" SKIP_RETURN_CODE 77)

# The helper's API levels (build-helper.py's api_problems(): each API above
# its minimum, 28, behind an SDK_INT check) on its sources and on probes that
# fail it; skipped without a JDK or the Android SDK's platform 36 or later
van_add_python_test(NAME runtime-notification-helper-api SUITE tooling TIMEOUT 300
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_notification_helper_api.py" SKIP_RETURN_CODE 77)

# The bridges boot test's checks (tests/bridges/bridges-check.py) on
# synthetic captures of the guest's tools, each also failing
van_add_python_test(NAME runtime-bridges-check SUITE tooling TIMEOUT 120
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bridges_check.py")
# The bridges boot test's BLE probe (tests/bridges/bleprobe): the generated
# APK of its sources, whole and signed
van_add_python_test(NAME runtime-bleprobe SUITE tooling TIMEOUT 60
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bleprobe.py")
# The bridges boot test's conversation poster (tests/bridges/poster): the
# generated APK of its sources, whole, stored and signed
van_add_python_test(NAME runtime-poster SUITE tooling TIMEOUT 60
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_poster.py")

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
    # the freestanding kernel, loaded by the runtime's launcher with 16 KiB
    # host pages
    van_add_test(NAME runtime-board-boot-freestanding SUITE integration TIMEOUT 1800
        COMMAND bash "${PROJECT_SOURCE_DIR}/kernel/tests/run-boot-test.sh"
            --work "${VAN_KERNEL_WORK}" --refresh --runs 3 --suite board --freestanding
            --host-page 16384
            --scratch "${CMAKE_BINARY_DIR}/test-scratch/runtime-board-boot-freestanding"
        REQUIRES "${VAN_KERNEL_WORK}"
        RESOURCE_LOCK van-kernel-work)
    # on 4 vCPUs (SMP), with spaces in the path of every file of a run (the
    # option file on the kernel's command line, the disk, the console file),
    # the goldfish pipe's misc device under the name API 28-33 open and the
    # release suffix of API 33 and 34 (kernel/README.md)
    van_add_test(NAME runtime-board-boot-freestanding-smp SUITE integration TIMEOUT 1800
        COMMAND bash "${PROJECT_SOURCE_DIR}/kernel/tests/run-boot-test.sh"
            --work "${VAN_KERNEL_WORK}" --refresh --runs 3 --suite board --freestanding
            --host-page 16384 --vcpus 4
            --append "goldfish_pipe_dprctd.device_name=goldfish_pipe uts_release_suffix=-mainline"
            --scratch "${CMAKE_BINARY_DIR}/test-scratch/runtime-board-boot-freestanding-smp/with spaces"
        REQUIRES "${VAN_KERNEL_WORK}"
        RESOURCE_LOCK van-kernel-work)
endif()

# The Android boot test (tests/android-boot-test.sh; runtime/README.md,
# Running Android): an installed stock image (VAN_ANDROID_IMAGE, a vanimg
# store directory such as <store>/android-37.0_default_arm64-v8a-r6) to
# sys.boot_completed with the renderer and SELinux enforcing, in engine and
# ptrace mode; the kernel is built from the series in VAN_KERNEL_WORK.
set(VAN_ANDROID_IMAGE "" CACHE PATH "An installed image (vanimg install) for the Android boot test")
# The webview stage's guest probe (tests/guest/vkprobe.c built with the
# NDK); without it the stage skips the probe and says so.
set(VAN_TEST_VKPROBE "" CACHE FILEPATH "A guest build of runtime/tests/guest/vkprobe.c for the Android boot test")
set(vkprobe_args)
if(VAN_TEST_VKPROBE)
    set(vkprobe_args --vkprobe "${VAN_TEST_VKPROBE}")
endif()
set(VAN_TEST_GPUPROBE "" CACHE FILEPATH
    "A guest build of runtime/tests/guest/gpuprobe.c for the Android boot test's --vulkan")
# On macOS: the freestanding image of VAN_KERNEL_IMAGE (common, android,
# board and freestanding fragments, built on the build server), packaged,
# booted by van-run with the renderer on ANGLE Metal; one at a time with
# the Mac's other GPU cases (van-mac-gpu, as runtime-vm-darwin's).
if(VAN_PLATFORM STREQUAL "macos" AND TARGET van_kernel_package AND TARGET van-run AND TARGET vanimg
   AND TARGET van_gfx AND TARGET van_runtime_android AND VAN_ANDROID_IMAGE)
    # with VAN_TEST_GPUPROBE also a video of the guest's software decoder
    # drawn by the emulation GLES as a SurfaceTexture's, every frame as sent
    set(gpuprobe_args)
    if(VAN_TEST_GPUPROBE)
        set(gpuprobe_args --gpuprobe "${VAN_TEST_GPUPROBE}")
    endif()
    van_add_test(NAME runtime-android-boot-darwin SUITE integration TIMEOUT 3600
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
            --kernel "$<TARGET_FILE:van_kernel_package>" --launcher "$<TARGET_FILE:van-run>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --selinux enforcing --timeout 2400 ${vkprobe_args} ${gpuprobe_args}
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # on 4 vCPUs (SMP)
    van_add_test(NAME runtime-android-boot-darwin-smp SUITE integration TIMEOUT 3600
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
            --kernel "$<TARGET_FILE:van_kernel_package>" --launcher "$<TARGET_FILE:van-run>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --selinux enforcing --timeout 2400 --vcpus 4 ${vkprobe_args}
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # The same boot on 4 vCPUs (van-run's default on a Mac), then the kernel
    # process stopped for 10 minutes (an application in the background): no
    # watchdog reset, no ANR of the system process, the guest's clocks as
    # after a suspend to RAM
    # The same boot with the vulkan launch option (runtime/README.md,
    # Vulkan) and the host's video decoders: the renderer's Vulkan on the
    # prefix's MoltenVK, the guest's ANGLE on it; the GPU probe's OpenGL ES
    # 3.1 and Vulkan, a video of each decoder drawn as a SurfaceTexture's
    if(EXISTS "${VAN_GFXSTREAM_PREFIX}/lib/libMoltenVK.dylib" AND VAN_TEST_GPUPROBE)
        van_add_test(NAME runtime-android-boot-darwin-vulkan SUITE integration TIMEOUT 3600
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
                --kernel "$<TARGET_FILE:van_kernel_package>" --launcher "$<TARGET_FILE:van-run>"
                --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                --selinux enforcing --timeout 2400 --vcpus 4 --vulkan --gpuprobe "${VAN_TEST_GPUPROBE}"
            REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json" "${VAN_TEST_GPUPROBE}"
            RESOURCE_LOCK van-mac-gpu)
    else()
        message(STATUS "runtime-android-boot-darwin-vulkan: skipped, needs a gfxstream prefix with MoltenVK "
                       "and VAN_TEST_GPUPROBE")
    endif()
    van_add_test(NAME runtime-android-suspend-darwin SUITE integration TIMEOUT 3600
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
            --kernel "$<TARGET_FILE:van_kernel_package>" --launcher "$<TARGET_FILE:van-run>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --selinux enforcing --timeout 3200 --suspend 600 --vcpus 4 ${vkprobe_args}
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
endif()
# The in-process guest (include/van/vm.h): the same image booted inside
# van-vm-probe through the C API with a headless present sink, the guest's
# input, clipboard, frames, an in-process reboot, a stop and a start again
# (tests/vm/vm-test.py)
if(TARGET van_vm)
    add_executable(van-vm-probe tests/vm/vm_probe.cpp)
    target_link_libraries(van-vm-probe PRIVATE van_vm "-framework IOSurface" "-framework CoreFoundation")
    van_target_defaults(van-vm-probe)
    # adb on the network through libvan_vm's C API without a run
    # (tests/vm/test_vm_adb_network.cpp)
    add_executable(van-runtime-test-vm-adb-network tests/vm/test_vm_adb_network.cpp)
    target_link_libraries(van-runtime-test-vm-adb-network PRIVATE van_vm)
    van_target_defaults(van-runtime-test-vm-adb-network)
    van_add_test(NAME runtime-vm-adb-network SUITE unit COMMAND van-runtime-test-vm-adb-network)
endif()
if(TARGET van_vm AND TARGET van_kernel_package AND TARGET vanimg AND TARGET van_gfx AND VAN_ANDROID_IMAGE)
    # Each renders on the Mac's GPU for minutes: one at a time and never
    # beside another case of van-mac-gpu (a GPU hang of another process
    # discards the guest's command buffers: the run ends FAILED)
    van_add_python_test(NAME runtime-vm-darwin SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # start, stop, start with another display in one process: the renderer
    # of the first run takes each run's display
    van_add_python_test(NAME runtime-vm-darwin-display SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --display-change
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # the guest's files (van_vm_files_*, van_vm_install_apk) against the
    # guest's own tools
    van_add_python_test(NAME runtime-vm-darwin-files SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --files
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # an install with the .dm of an APK's baseline profile
    # (android/apk_profile.h): an APK built by the Android Gradle plugin
    # with assets/dexopt/baseline.prof, whose licence allows the test's use
    set(VAN_TEST_PROFILE_APK "" CACHE FILEPATH
        "An APK with a baseline profile for runtime-vm-darwin-files-profile")
    if(VAN_TEST_PROFILE_APK)
        van_add_python_test(NAME runtime-vm-darwin-files-profile SUITE integration TIMEOUT 3600
            SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
            ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
                --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                --profile-apk "${VAN_TEST_PROFILE_APK}"
            REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json" "${VAN_TEST_PROFILE_APK}"
            RESOURCE_LOCK van-mac-gpu)
    else()
        message(STATUS "runtime-vm-darwin-files-profile: skipped, VAN_TEST_PROFILE_APK is not set")
    endif()
    # the userdata disk grown by vanimg grow between two starts: the
    # runtime grows /data online after the boot, the data kept
    van_add_python_test(NAME runtime-vm-darwin-grow SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --grow
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # a booted guest paused for 30 s (van_vm_pause()): no CPU time, no
    # engine run, its clocks as after a suspend to RAM
    van_add_python_test(NAME runtime-vm-darwin-pause SUITE integration TIMEOUT 1800
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --pause 30
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # simulated incoming calls answered, rejected, silenced and unanswered:
    # the host's vibration follows Telecom's ring and ends with it
    van_add_python_test(NAME runtime-vm-darwin-ring SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --ring
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # the renderer's GPU gate across 10 background stays with Metal
    # refusing the process's command buffers as iOS does (gfx/tests/
    # metal_refuse.mm), then a lost GPU context failing the run
    if(TARGET van-gfx-test-metal-refuse)
        van_add_python_test(NAME runtime-vm-darwin-gpu SUITE integration TIMEOUT 3600
            SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
            ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
                --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                --gpu-cycles 10 --metal-refuse "$<TARGET_FILE:van-gfx-test-metal-refuse>"
            REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
            RESOURCE_LOCK van-mac-gpu)
    endif()
    # a cold snapshot of the instance's storage (vanimg snapshot) refused
    # while the guest runs, taken, and restored after a change
    van_add_python_test(NAME runtime-vm-darwin-snapshots SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --snapshots
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # WebGPU in the guest's web views on ANGLE Metal's ES 3.0: a page's
    # adapter answered with the runtime's WebView command-line file
    # (ext.android.webview_webgpu=off), the file kept at the next start,
    # removed with =on (and the page ends the app again: WebView's abort,
    # its process gone), the user's hand-written line kept with either value
    van_add_python_test(NAME runtime-vm-darwin-webview SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --webview
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
    # native code (README.md, Native code): the running guest profiled, a
    # pack of its hot pages generated, signed ad hoc, loaded and its units
    # entered with the guest healthy; the next start registers it again,
    # the next launch (a new process) loads it from disk; off and forget
    van_add_python_test(NAME runtime-vm-darwin-native SUITE integration TIMEOUT 3600
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/vm-test.py"
        ARGS --probe "$<TARGET_FILE:van-vm-probe>" --kernel "$<TARGET_FILE:van_kernel_package>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --native
        REQUIRES "${VAN_KERNEL_IMAGE}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-mac-gpu)
endif()
if(VAN_KERNEL_WORK AND VAN_ANDROID_IMAGE AND TARGET vanimg AND TARGET van_gfx
   AND TARGET van_runtime_android AND VAN_PLATFORM STREQUAL "linux"
   AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    foreach(mode engine ptrace freestanding freestanding-smp)
        if(mode STREQUAL "freestanding")
            set(boot_mode --mode engine --freestanding --host-page 16384)
        elseif(mode STREQUAL "freestanding-smp")
            set(boot_mode --mode engine --freestanding --host-page 16384 --vcpus 4)
        else()
            set(boot_mode --mode ${mode})
        endif()
        van_add_test(NAME runtime-android-boot-${mode} SUITE integration TIMEOUT 3600
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
                --work "${VAN_KERNEL_WORK}" --image "${VAN_ANDROID_IMAGE}"
                --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                ${boot_mode} --selinux enforcing --timeout 2400 ${vkprobe_args}
            REQUIRES "${VAN_KERNEL_WORK}" "${VAN_ANDROID_IMAGE}/manifest.json"
            RESOURCE_LOCK van-kernel-work)
    endforeach()
endif()
# The same boot test of the older supported levels (images/README.md,
# Support: API 33-36): VAN_ANDROID_TIER_IMAGES lists installed images of
# them (vanimg store directories, android-<level>_<tag>_arm64-v8a-r<n>; one
# per level, tests/tier-images.cmake: a second one of a level is left out,
# and API 33 and 34, whose vendor names its own Vulkan driver, without
# VAN_TEST_VKPROBE); each gets runtime-android-boot-api<level> (the
# freestanding kernel of VAN_KERNEL_WORK, an aarch64 Linux host) and
# runtime-android-boot-darwin-api<level> (VAN_KERNEL_IMAGE's package,
# macOS), on 4 vCPUs with SELinux enforcing, as API 37.0's -smp tests.
set(VAN_ANDROID_TIER_IMAGES "" CACHE STRING
    "Installed images of the older supported levels for their boot tests (a list, one per level)")
include("${CMAKE_CURRENT_SOURCE_DIR}/tests/tier-images.cmake")
van_tier_image_plan(tier IMAGES "${VAN_ANDROID_TIER_IMAGES}" VKPROBE "${VAN_TEST_VKPROBE}")
foreach(line IN LISTS tier_SKIPPED)
    message(STATUS "${line}")
endforeach()
foreach(tier_level IN LISTS tier_LEVELS)
    set(tier_image "${tier_IMAGE_${tier_level}}")
    if(VAN_KERNEL_WORK AND TARGET vanimg AND TARGET van_gfx AND TARGET van_runtime_android
       AND VAN_PLATFORM STREQUAL "linux" AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        van_add_test(NAME runtime-android-boot-api${tier_level} SUITE integration TIMEOUT 3600
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
                --work "${VAN_KERNEL_WORK}" --image "${tier_image}"
                --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                --mode engine --freestanding --host-page 16384 --vcpus 4 --selinux enforcing --timeout 2400
                ${vkprobe_args}
            REQUIRES "${VAN_KERNEL_WORK}" "${tier_image}/manifest.json"
            RESOURCE_LOCK van-kernel-work)
    endif()
    if(VAN_PLATFORM STREQUAL "macos" AND TARGET van_kernel_package AND TARGET van-run AND TARGET vanimg
       AND TARGET van_gfx AND TARGET van_runtime_android)
        van_add_test(NAME runtime-android-boot-darwin-api${tier_level} SUITE integration TIMEOUT 3600
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-boot-test.sh"
                --kernel "$<TARGET_FILE:van_kernel_package>" --launcher "$<TARGET_FILE:van-run>"
                --image "${tier_image}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
                --selinux enforcing --timeout 2400 --vcpus 4 ${vkprobe_args}
            REQUIRES "${VAN_KERNEL_IMAGE}" "${tier_image}/manifest.json"
            RESOURCE_LOCK van-mac-gpu)
    endif()
endforeach()
# The bridges boot test (tests/android-bridges-test.sh; README.md, Host
# bridges): the freestanding kernel of VAN_KERNEL_WORK on 4 vCPUs in an
# iPhone's low window, SELinux enforcing, the app's defaults, booted by
# van-run-bridges (the synthetic host of tests/bridges/test_host.cpp): the
# camera, the sensors, the fix, the battery, the guest's health, every
# enable off at the run's end
if(VAN_KERNEL_WORK AND VAN_ANDROID_IMAGE AND TARGET vanimg AND TARGET van_gfx AND TARGET van-run-bridges
   AND VAN_PLATFORM STREQUAL "linux" AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    van_add_test(NAME runtime-android-bridges-freestanding-smp SUITE integration TIMEOUT 3600
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/android-bridges-test.sh"
            --work "${VAN_KERNEL_WORK}" --launcher "$<TARGET_FILE:van-run-bridges>"
            --image "${VAN_ANDROID_IMAGE}" --vanimg "$<TARGET_FILE:vanimg>" --gfx "$<TARGET_FILE:van_gfx>"
            --vcpus 4 --low-window --selinux enforcing --timeout 2400
        REQUIRES "${VAN_KERNEL_WORK}" "${VAN_ANDROID_IMAGE}/manifest.json"
        RESOURCE_LOCK van-kernel-work)
endif()
