# SPDX-License-Identifier: GPL-2.0-or-later
#
# van_gfx_patch_id(<out> <patch files...>): the id build-gfxstream.sh and
# build-angle.sh record for a patch set: the first 12 hex digits of the
# SHA-256 of the patches' SHA-256 lines ("<hex>\n", in the order given);
# "none" without patches.
function(van_gfx_patch_id out)
    set(id none)
    if(ARGN)
        set(ids "")
        foreach(patch IN LISTS ARGN)
            file(SHA256 "${patch}" sum)
            string(APPEND ids "${sum}\n")
        endforeach()
        string(SHA256 id "${ids}")
        string(SUBSTRING "${id}" 0 12 id)
    endif()
    set(${out} "${id}" PARENT_SCOPE)
endfunction()

# van_gfx_build_env(<out> <build.env> <key>): the value of <key>= in a
# build.env file, empty when the file or the key is missing
function(van_gfx_build_env out file key)
    set(value "")
    if(EXISTS "${file}")
        file(STRINGS "${file}" line REGEX "^${key}=")
        if(line)
            list(GET line 0 line)
            string(REGEX REPLACE "^${key}=" "" value "${line}")
        endif()
    endif()
    set(${out} "${value}" PARENT_SCOPE)
endfunction()

# van_gfx_check_prefix(<ok> <reason> PREFIX <dir>
#                      PLATFORM <linux|macos|ios|ios-simulator>
#                      PATCH_DIR <gfx/patches>): whether a gfxstream prefix
# matches the checkout: GFXSTREAM_PATCHES of <prefix>/share/gfxstream/
# build.env is the id of <patches>/*.patch (on Apple platforms followed by
# <patches>/apple/*.patch, on iOS then by <patches>/ios/*.patch), and on
# Apple platforms the prefix has ANGLE (lib/libGLESv2.dylib,
# share/angle/third_party/) whose ANGLE_PATCHES (share/angle/build.env) is
# the id of <patches>/angle/*.patch. <ok> is TRUE or FALSE; <reason> says
# what differs.
function(van_gfx_check_prefix ok reason)
    cmake_parse_arguments(A "" "PREFIX;PLATFORM;PATCH_DIR" "" ${ARGN})
    file(GLOB patches LIST_DIRECTORIES false "${A_PATCH_DIR}/*.patch")
    list(SORT patches)
    set(apple_platform FALSE)
    if(A_PLATFORM MATCHES "^(macos|ios|ios-simulator)$")
        set(apple_platform TRUE)
        file(GLOB apple LIST_DIRECTORIES false "${A_PATCH_DIR}/apple/*.patch")
        list(SORT apple)
        list(APPEND patches ${apple})
    endif()
    if(A_PLATFORM MATCHES "^ios")
        file(GLOB ios LIST_DIRECTORIES false "${A_PATCH_DIR}/ios/*.patch")
        list(SORT ios)
        list(APPEND patches ${ios})
    endif()
    van_gfx_patch_id(want ${patches})
    van_gfx_build_env(have "${A_PREFIX}/share/gfxstream/build.env" GFXSTREAM_PATCHES)
    if(NOT have STREQUAL want)
        set(${ok} FALSE PARENT_SCOPE)
        set(${reason} "${A_PREFIX} has gfxstream patches '${have}', gfx/patches are '${want}'; rebuild it with gfx/scripts/build-gfxstream.sh" PARENT_SCOPE)
        return()
    endif()
    if(apple_platform)
        if(NOT EXISTS "${A_PREFIX}/lib/libGLESv2.dylib" OR NOT IS_DIRECTORY "${A_PREFIX}/share/angle/third_party")
            set(${ok} FALSE PARENT_SCOPE)
            set(${reason} "${A_PREFIX} has no ANGLE with its notices (build it with gfx/scripts/build-gfxstream.sh --angle <gfx/scripts/build-angle.sh prefix>)" PARENT_SCOPE)
            return()
        endif()
        file(GLOB angle LIST_DIRECTORIES false "${A_PATCH_DIR}/angle/*.patch")
        list(SORT angle)
        van_gfx_patch_id(want ${angle})
        van_gfx_build_env(have "${A_PREFIX}/share/angle/build.env" ANGLE_PATCHES)
        if(NOT have STREQUAL want)
            set(${ok} FALSE PARENT_SCOPE)
            set(${reason} "${A_PREFIX} has ANGLE patches '${have}', gfx/patches/angle are '${want}'; rebuild ANGLE with gfx/scripts/build-angle.sh, then the prefix with build-gfxstream.sh --angle" PARENT_SCOPE)
            return()
        endif()
    endif()
    set(${ok} TRUE PARENT_SCOPE)
    set(${reason} "" PARENT_SCOPE)
endfunction()
