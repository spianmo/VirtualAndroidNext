# SPDX-License-Identifier: GPL-2.0-or-later
#
# Host renderer behind the graphics pipes (gfx/README.md). The services half
# (waker, GLProcessPipe, refcount, PNG) builds and is unit tested on every
# host; libvan_gfx needs the gfxstream prefix that scripts/build-gfxstream.sh
# makes (Linux, and macOS with ANGLE) and is skipped without it.

find_package(Threads REQUIRED)

set(VAN_GFXSTREAM_PREFIX "" CACHE PATH
    "gfxstream prefix made by gfx/scripts/build-gfxstream.sh (empty: no renderer)")
set(VAN_GFX_EGL_VENDOR "" CACHE FILEPATH
    "glvnd EGL vendor file for the gfx integration tests (empty: Mesa's, if installed)")
if(VAN_PLATFORM MATCHES "^(macos|ios)")
    set(van_gfx_default_renderer "ANGLE")
else()
    set(van_gfx_default_renderer "llvmpipe")
endif()
set(VAN_GFX_EXPECT_RENDERER "${van_gfx_default_renderer}" CACHE STRING
    "Substring the gfx protocol test expects in GL_RENDERER")

# The AndroidPipe ABI is devices' C header; libvan_gfx links nothing of
# devices (the runtime passes the functions in VanGfxConfig).
add_library(van_gfx_services OBJECT
    src/waker.cpp
    src/process_pipe.cpp
    src/png.cpp
)
target_include_directories(van_gfx_services
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/devices/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(van_gfx_services PUBLIC Threads::Threads)
set_target_properties(van_gfx_services PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
van_target_defaults(van_gfx_services)

# The prefix must carry gfx/patches (libvan_gfx relies on them), and on
# macOS ANGLE with gfx/patches/angle and its notices: cmake/VanGfxPrefix.cmake
# compares the ids the build scripts record in the prefix's build.env files.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VanGfxPrefix.cmake")
# (a patch added, removed or changed, or a rebuilt prefix, configures again)
file(GLOB van_gfx_patches LIST_DIRECTORIES false CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/patches/*.patch" "${CMAKE_CURRENT_SOURCE_DIR}/patches/apple/*.patch"
    "${CMAKE_CURRENT_SOURCE_DIR}/patches/angle/*.patch" "${CMAKE_CURRENT_SOURCE_DIR}/patches/ios/*.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${van_gfx_patches})
if(VAN_GFXSTREAM_PREFIX)
    foreach(f share/gfxstream/build.env share/angle/build.env share/moltenvk/build.env)
        if(EXISTS "${VAN_GFXSTREAM_PREFIX}/${f}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VAN_GFXSTREAM_PREFIX}/${f}")
        endif()
    endforeach()
endif()

if(VAN_PLATFORM MATCHES "^(macos|ios)")
    set(van_gfx_backend "${VAN_GFXSTREAM_PREFIX}/lib/libgfxstream_backend.dylib")
else()
    set(van_gfx_backend "${VAN_GFXSTREAM_PREFIX}/lib/libgfxstream_backend.so")
endif()
set(van_gfx_host OFF)
if(VAN_PLATFORM MATCHES "^(linux|macos|ios|ios-simulator)$" AND VAN_GFXSTREAM_PREFIX
   AND EXISTS "${van_gfx_backend}")
    set(van_gfx_host ON)
endif()
set(van_gfx_prefix_ok FALSE)
if(van_gfx_host)
    van_gfx_check_prefix(van_gfx_prefix_ok van_gfx_prefix_why PREFIX "${VAN_GFXSTREAM_PREFIX}"
        PLATFORM "${VAN_PLATFORM}" PATCH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/patches")
endif()
if(van_gfx_host AND NOT van_gfx_prefix_ok)
    message(WARNING "gfx: libvan_gfx skipped: ${van_gfx_prefix_why}")
elseif(van_gfx_host AND EXISTS "${VAN_GFXSTREAM_PREFIX}/include/render-utils/RenderLib.h")
    add_library(van_gfxstream SHARED IMPORTED)
    set_target_properties(van_gfxstream PROPERTIES IMPORTED_LOCATION "${van_gfx_backend}")
    target_include_directories(van_gfxstream SYSTEM INTERFACE "${VAN_GFXSTREAM_PREFIX}/include")

    # libvan_gfx.so: loaded by the runtime with dlopen(); exports only
    # van_gfx_*; finds libgfxstream_backend.so through its RUNPATH.
    add_library(van_gfx SHARED
        src/api.cpp
        src/renderer.cpp
        src/opengles_pipe.cpp
    )
    target_include_directories(van_gfx PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(van_gfx PRIVATE van_gfx_services van_gfxstream Threads::Threads)
    set_target_properties(van_gfx PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
        BUILD_RPATH "${VAN_GFXSTREAM_PREFIX}/lib"
        INSTALL_RPATH "${VAN_GFXSTREAM_PREFIX}/lib"
        LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/van_gfx.map")
    if(VAN_PLATFORM MATCHES "^(macos|ios)")
        # the surface present path (gfx/patches/apple/0002-post-texture-hook.patch)
        target_sources(van_gfx PRIVATE src/present_surface.cpp src/gpu_probe.cpp)
        target_link_libraries(van_gfx PRIVATE "-framework IOSurface" "-framework CoreFoundation")
        # Mach-O: the exported symbols list (two-level namespace: undefined
        # symbols fail the link already)
        target_link_options(van_gfx PRIVATE
            "LINKER:-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/src/van_gfx.exp")
        set_property(TARGET van_gfx APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/van_gfx.exp")
    else()
        target_link_options(van_gfx PRIVATE
            "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/van_gfx.map")
        # A sanitizer runtime comes with the executable (clang links it only
        # there), so in sanitized builds (VAN_SANITIZE, or -fsanitize= in the
        # flags) its symbols stay undefined in the library.
        if(NOT VAN_SANITIZE AND NOT "${CMAKE_CXX_FLAGS} ${CMAKE_SHARED_LINKER_FLAGS}" MATCHES "-fsanitize=")
            target_link_options(van_gfx PRIVATE "LINKER:--no-undefined")
        endif()
    endif()
    van_target_defaults(van_gfx)
    van_gfx_build_env(van_gfx_ids "${VAN_GFXSTREAM_PREFIX}/share/gfxstream/build.env" GFXSTREAM_PATCHES)
    if(VAN_PLATFORM MATCHES "^(macos|ios)")
        van_gfx_build_env(van_gfx_angle_ids "${VAN_GFXSTREAM_PREFIX}/share/angle/build.env" ANGLE_PATCHES)
        string(APPEND van_gfx_ids ", ANGLE patches ${van_gfx_angle_ids}")
        if(EXISTS "${VAN_GFXSTREAM_PREFIX}/lib/libMoltenVK.dylib")
            van_gfx_build_env(van_gfx_mvk "${VAN_GFXSTREAM_PREFIX}/share/moltenvk/build.env" MOLTENVK_VERSION)
            string(APPEND van_gfx_ids ", MoltenVK ${van_gfx_mvk}")
        else()
            string(APPEND van_gfx_ids ", no MoltenVK: no Vulkan")
        endif()
    endif()
    message(STATUS "gfx: libvan_gfx with gfxstream from ${VAN_GFXSTREAM_PREFIX} (patches ${van_gfx_ids})")
else()
    message(STATUS "gfx: libvan_gfx skipped (needs VAN_GFXSTREAM_PREFIX from "
                   "gfx/scripts/build-gfxstream.sh)")
endif()

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()
