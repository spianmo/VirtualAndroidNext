# SPDX-License-Identifier: GPL-2.0-or-later
#
# Supported products: macOS arm64, Linux aarch64 (development and differential
# testing), iOS device and iOS Simulator (arm64). Anything else is refused at
# configure time instead of building something untested.

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(VAN_PLATFORM macos)
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(VAN_PLATFORM ios-simulator)
    else()
        set(VAN_PLATFORM ios)
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(VAN_PLATFORM linux)
else()
    message(FATAL_ERROR "Unsupported system ${CMAKE_SYSTEM_NAME}")
endif()

set(_van_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(CMAKE_OSX_ARCHITECTURES)
    set(_van_arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
if(NOT _van_arch MATCHES "^(arm64|aarch64)$")
    message(FATAL_ERROR
        "VirtualAndroidNext builds only for arm64/aarch64 hosts (got ${_van_arch})")
endif()

# True when this build can run what it builds (tests, tools).
if(VAN_PLATFORM STREQUAL "macos" OR VAN_PLATFORM STREQUAL "linux")
    set(VAN_HOST_RUNNABLE ON)
else()
    set(VAN_HOST_RUNNABLE OFF)
endif()

message(STATUS "VirtualAndroidNext platform: ${VAN_PLATFORM}")
