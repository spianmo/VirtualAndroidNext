# SPDX-License-Identifier: GPL-2.0-or-later
#
# Host renderer behind the graphics pipes (gfx/README.md). The services half
# (waker, GLProcessPipe, refcount, PNG) builds and is unit tested on every
# host; libvan_gfx needs the gfxstream prefix that scripts/build-gfxstream.sh
# makes (Linux for now) and is skipped without it.

find_package(Threads REQUIRED)

set(VAN_GFXSTREAM_PREFIX "" CACHE PATH
    "gfxstream prefix made by gfx/scripts/build-gfxstream.sh (empty: no renderer)")
set(VAN_GFX_EGL_VENDOR "" CACHE FILEPATH
    "glvnd EGL vendor file for the gfx integration tests (empty: Mesa's, if installed)")
set(VAN_GFX_EXPECT_RENDERER "llvmpipe" CACHE STRING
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

# The prefix must carry gfx/patches (libvan_gfx relies on them): the id the
# build script records (GFXSTREAM_PATCHES in build.env) is the first 12 hex
# digits of the SHA-256 of the patches' SHA-256 lines, in name order.
file(GLOB van_gfx_patches LIST_DIRECTORIES false CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/patches/*.patch")
list(SORT van_gfx_patches)
set(van_gfx_patch_id none)
if(van_gfx_patches)
    set(ids "")
    foreach(patch IN LISTS van_gfx_patches)
        file(SHA256 "${patch}" id)
        string(APPEND ids "${id}\n")
    endforeach()
    string(SHA256 van_gfx_patch_id "${ids}")
    string(SUBSTRING "${van_gfx_patch_id}" 0 12 van_gfx_patch_id)
endif()
set(van_gfx_prefix_patches "")
if(EXISTS "${VAN_GFXSTREAM_PREFIX}/share/gfxstream/build.env")
    file(STRINGS "${VAN_GFXSTREAM_PREFIX}/share/gfxstream/build.env" line REGEX "^GFXSTREAM_PATCHES=")
    string(REGEX REPLACE "^GFXSTREAM_PATCHES=" "" van_gfx_prefix_patches "${line}")
endif()

set(van_gfx_backend "${VAN_GFXSTREAM_PREFIX}/lib/libgfxstream_backend.so")
if(VAN_PLATFORM STREQUAL "linux" AND VAN_GFXSTREAM_PREFIX AND EXISTS "${van_gfx_backend}"
   AND NOT van_gfx_prefix_patches STREQUAL van_gfx_patch_id)
    message(WARNING "gfx: libvan_gfx skipped: ${VAN_GFXSTREAM_PREFIX} has gfxstream patches "
                    "'${van_gfx_prefix_patches}', gfx/patches are '${van_gfx_patch_id}'; rebuild "
                    "it with gfx/scripts/build-gfxstream.sh")
elseif(VAN_PLATFORM STREQUAL "linux" AND VAN_GFXSTREAM_PREFIX AND EXISTS "${van_gfx_backend}"
   AND EXISTS "${VAN_GFXSTREAM_PREFIX}/include/render-utils/RenderLib.h")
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
    target_link_options(van_gfx PRIVATE
        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/van_gfx.map")
    # A sanitizer runtime comes with the executable (clang links it only
    # there), so in sanitized builds (VAN_SANITIZE, or -fsanitize= in the
    # flags) its symbols stay undefined in the library.
    if(NOT VAN_SANITIZE AND NOT "${CMAKE_CXX_FLAGS} ${CMAKE_SHARED_LINKER_FLAGS}" MATCHES "-fsanitize=")
        target_link_options(van_gfx PRIVATE "LINKER:--no-undefined")
    endif()
    van_target_defaults(van_gfx)
    message(STATUS "gfx: libvan_gfx with gfxstream from ${VAN_GFXSTREAM_PREFIX} "
                   "(patches ${van_gfx_patch_id})")
else()
    message(STATUS "gfx: libvan_gfx skipped (needs Linux and VAN_GFXSTREAM_PREFIX from "
                   "gfx/scripts/build-gfxstream.sh)")
endif()

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()
