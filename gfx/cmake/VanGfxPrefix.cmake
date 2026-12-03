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

# van_gfx_sdk_matches(<out> <platform> <recorded SDK>): whether a prefix
# whose build.env records <recorded SDK> (GFXSTREAM_SDK or ANGLE_SDK; empty
# when none is recorded) was built for <platform>: ios needs iphoneos,
# ios-simulator iphonesimulator (the two share a patch set), macos macosx
# and linux linux, or for these two none recorded (prefixes from before the
# key). <out> is TRUE or FALSE.
function(van_gfx_sdk_matches out platform have)
    # regular expressions only: a quoted name compared with STREQUAL would
    # be read as a variable where CMP0054 is OLD (a -P script without
    # cmake_minimum_required), and the caller's scope has one named ios
    set(want "^${platform}$")
    if(platform MATCHES "^ios$")
        set(want "^iphoneos$")
    elseif(platform MATCHES "^ios-simulator$")
        set(want "^iphonesimulator$")
    elseif(platform MATCHES "^macos$")
        set(want "^(macosx)?$")
    elseif(platform MATCHES "^linux$")
        set(want "^(linux)?$")
    endif()
    if(have MATCHES "${want}")
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

# van_gfx_check_prefix(<ok> <reason> PREFIX <dir>
#                      PLATFORM <linux|macos|ios|ios-simulator>
#                      PATCH_DIR <gfx/patches>): whether a gfxstream prefix
# matches the checkout: GFXSTREAM_SDK of <prefix>/share/gfxstream/build.env
# names the platform's SDK (van_gfx_sdk_matches), GFXSTREAM_PATCHES is the
# id of <patches>/*.patch (on Apple platforms followed by
# <patches>/apple/*.patch, on iOS then by <patches>/ios/*.patch), and on
# Apple platforms the prefix has ANGLE (lib/libGLESv2.dylib,
# share/angle/third_party/) whose ANGLE_SDK (share/angle/build.env) names
# the platform's SDK too and whose ANGLE_PATCHES is the id of
# <patches>/angle/*.patch; a prefix with MoltenVK (lib/libMoltenVK.dylib:
# the renderer's Vulkan, optional) has its notices (share/moltenvk/
# third_party/) and MOLTENVK_SDK (share/moltenvk/build.env) names the
# platform's SDK. <ok> is TRUE or FALSE; <reason> says what differs.
function(van_gfx_check_prefix ok reason)
    cmake_parse_arguments(A "" "PREFIX;PLATFORM;PATCH_DIR" "" ${ARGN})
    set(sdk_name "${A_PLATFORM}")
    if(A_PLATFORM MATCHES "^ios$")
        set(sdk_name iphoneos)
    elseif(A_PLATFORM MATCHES "^ios-simulator$")
        set(sdk_name iphonesimulator)
    elseif(A_PLATFORM MATCHES "^macos$")
        set(sdk_name macosx)
    endif()
    van_gfx_build_env(have "${A_PREFIX}/share/gfxstream/build.env" GFXSTREAM_SDK)
    van_gfx_sdk_matches(match "${A_PLATFORM}" "${have}")
    if(NOT match)
        if(have STREQUAL "")
            set(have none)
        endif()
        set(${ok} FALSE PARENT_SCOPE)
        set(${reason} "${A_PREFIX} is gfxstream for '${have}', not ${sdk_name}; build one with gfx/scripts/build-gfxstream.sh --sdk ${sdk_name}" PARENT_SCOPE)
        return()
    endif()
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
        van_gfx_build_env(have "${A_PREFIX}/share/angle/build.env" ANGLE_SDK)
        van_gfx_sdk_matches(match "${A_PLATFORM}" "${have}")
        if(NOT match)
            if(have STREQUAL "")
                set(have none)
            endif()
            set(${ok} FALSE PARENT_SCOPE)
            set(${reason} "${A_PREFIX} has ANGLE for '${have}', not ${sdk_name}; rebuild ANGLE with gfx/scripts/build-angle.sh --sdk ${sdk_name}, then the prefix with build-gfxstream.sh --angle" PARENT_SCOPE)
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
        if(EXISTS "${A_PREFIX}/lib/libMoltenVK.dylib")
            if(NOT IS_DIRECTORY "${A_PREFIX}/share/moltenvk/third_party")
                set(${ok} FALSE PARENT_SCOPE)
                set(${reason} "${A_PREFIX} has MoltenVK without its notices (build it with gfx/scripts/build-gfxstream.sh --moltenvk <gfx/scripts/build-moltenvk.sh prefix>)" PARENT_SCOPE)
                return()
            endif()
            van_gfx_build_env(have "${A_PREFIX}/share/moltenvk/build.env" MOLTENVK_SDK)
            # recorded since the first build: none recorded does not match
            if(have STREQUAL "")
                set(have none)
            endif()
            van_gfx_sdk_matches(match "${A_PLATFORM}" "${have}")
            if(NOT match)
                set(${ok} FALSE PARENT_SCOPE)
                set(${reason} "${A_PREFIX} has MoltenVK for '${have}', not ${sdk_name}; rebuild MoltenVK with gfx/scripts/build-moltenvk.sh --sdk ${sdk_name}, then the prefix with build-gfxstream.sh --moltenvk" PARENT_SCOPE)
                return()
            endif()
        endif()
    endif()
    set(${ok} TRUE PARENT_SCOPE)
    set(${reason} "" PARENT_SCOPE)
endfunction()
