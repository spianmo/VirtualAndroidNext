# SPDX-License-Identifier: GPL-2.0-or-later
#
# images: catalog of stock Android emulator system images, per-API profiles,
# installer and boot-input generator.
#
#   van_images   C++20 library with a C API (include/van/images.h); macOS,
#                Linux and iOS; no networking (callers download)
#   vanimg       command-line tool (hosts only; downloads with curl)
#
# zlib comes from the platform (macOS/iOS SDK, Linux zlib1g-dev). Point
# VAN_ZLIB_ROOT at an unpacked zlib1g-dev (apt-get download + dpkg -x) when the
# headers are not installed.

# On Apple platforms the SDK's libz is used directly: its headers are in the
# sysroot, and an explicit -isystem to them breaks libc++'s include order.
set(VAN_ZLIB_ROOT "" CACHE PATH "Prefix of a zlib installation (empty: system)")
add_library(van_images_zlib INTERFACE)
if(APPLE)
    target_link_libraries(van_images_zlib INTERFACE z)
else()
    if(VAN_ZLIB_ROOT)
        set(ZLIB_ROOT "${VAN_ZLIB_ROOT}")
    endif()
    find_package(ZLIB REQUIRED)
    target_link_libraries(van_images_zlib INTERFACE ZLIB::ZLIB)
endif()

add_library(van_images STATIC
    src/bootconfig.cpp
    src/bootjson.cpp
    src/capi.cpp
    src/catalog.cpp
    src/cpio.cpp
    src/ext4.cpp
    src/fileio.cpp
    src/gpt.cpp
    src/hash.cpp
    src/install.cpp
    src/json.cpp
    src/manifest.cpp
    src/prepare.cpp
    src/profile.cpp
    src/props.cpp
    src/snapshot.cpp
    src/store.cpp
    src/userdata.cpp
    src/versions.cpp
    src/xml.cpp
    src/zip.cpp
)
target_include_directories(van_images
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(van_images PRIVATE van_images_zlib)
van_target_defaults(van_images)

# Profiles ship as data next to the library (the app bundles the directory).
set(VAN_IMAGES_PROFILES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/profiles")

if(NOT VAN_HOST_RUNNABLE)
    return()
endif()

add_executable(vanimg tools/vanimg.cpp)
target_link_libraries(vanimg PRIVATE van_images)
target_include_directories(vanimg PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(vanimg PRIVATE
    VAN_IMAGES_DEFAULT_PROFILES="${VAN_IMAGES_PROFILES_DIR}")
van_target_defaults(vanimg)

add_subdirectory(tests)
