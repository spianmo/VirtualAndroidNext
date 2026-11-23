# SPDX-License-Identifier: GPL-2.0-or-later
#
# iOS device or Simulator, arm64. Select with -DVAN_IOS_SDK=iphoneos|iphonesimulator
# (the presets do this).

set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "" FORCE)
# 17.4: the kernel host's idle wait (os_sync_wait_on_address)
set(CMAKE_OSX_DEPLOYMENT_TARGET 17.4 CACHE STRING "Minimum iOS version" FORCE)

if(NOT DEFINED VAN_IOS_SDK)
    set(VAN_IOS_SDK iphoneos)
endif()
if(NOT VAN_IOS_SDK MATCHES "^(iphoneos|iphonesimulator)$")
    message(FATAL_ERROR "VAN_IOS_SDK must be iphoneos or iphonesimulator")
endif()
set(CMAKE_OSX_SYSROOT ${VAN_IOS_SDK} CACHE STRING "" FORCE)

# Libraries only: try_compile must not need a signed bundle.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
