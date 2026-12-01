# SPDX-License-Identifier: GPL-2.0-or-later
#
# First-party build graph. Each component owns its directory and its targets;
# this file only composes them. The kernel keeps Kbuild (kernel/), and the iOS
# application keeps its Xcode project (app/).
cmake_minimum_required(VERSION 3.27)

project(VirtualAndroidNext
    VERSION 0.1.0
    DESCRIPTION "Android on iOS: a native User-Mode Linux kernel and an A64 userspace engine"
    LANGUAGES C CXX ASM)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(VanPlatform)
include(VanCompiler)
include(VanTesting)

find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)

enable_testing()

# Components, in dependency order. A component that has no CMakeLists.txt yet
# is skipped, so the tree builds at every milestone.
set(VAN_COMPONENTS
    engine     # A64 userspace execution engine (gadget interpreter, soft MMU)
    images     # stock emulator image catalog, profiles, installer, boot inputs
    devices    # host device models of the ranchu board
    pack       # native-code packs: Mach-O dylib writer, code signature
    services   # AndroidPipe services (qemud, misc, clipboard, ...)
    gfx        # host renderer (gfxstream) behind the graphics pipes
    runtime    # kernel loader and host bridge
    app        # iOS app: registers scripts/test.sh with CTest (macOS)
    tools      # developer tools that CMake builds
    tests      # repository-wide checks
)
# VAN_ENABLE limits the build to some components (a semicolon list), so work on
# one component is not blocked by another one's unfinished state.
set(VAN_ENABLE "" CACHE STRING "Components to build (empty: all)")
foreach(component IN LISTS VAN_COMPONENTS)
    if(VAN_ENABLE AND NOT component IN_LIST VAN_ENABLE)
        continue()
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${component}/CMakeLists.txt")
        add_subdirectory(${component})
    endif()
endforeach()
