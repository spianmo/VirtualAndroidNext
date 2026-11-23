# SPDX-License-Identifier: GPL-2.0-or-later
#
# gfx-prefix-check (cmake -P): cmake/VanGfxPrefix.cmake's check of a
# gfxstream prefix against the checkout's patch sets, on prefixes made up
# in SCRATCH from the checkout's gfx/patches (PATCH_DIR): a prefix with the
# ids the build scripts record passes on Linux, macOS and iOS (with the
# iOS patches after the Apple ones; a macOS prefix fails there); on macOS one
# without ANGLE, without ANGLE's notices, with a stale ANGLE patch id or
# with no ANGLE patch id fails, and so does a stale gfxstream id; a prefix
# built for another SDK (GFXSTREAM_SDK, ANGLE_SDK) fails (iphoneos for ios,
# iphonesimulator for ios-simulator, macosx or none recorded for macos,
# linux or none for linux); the ids match what build-gfxstream.sh and
# build-angle.sh compute (sha256 of the patches' sha256 lines, the first 12
# hex digits).
#
#   cmake -DPATCH_DIR=<gfx/patches> -DSCRATCH=<dir> -P test_prefix_check.cmake
cmake_minimum_required(VERSION 3.27)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/VanGfxPrefix.cmake")

set(failures 0)
# check(<what> <condition...>): the condition as if() takes it
macro(check what)
    if(${ARGN})
        message(STATUS "ok: ${what}")
    else()
        message(STATUS "FAIL: ${what}")
        math(EXPR failures "${failures} + 1")
    endif()
endmacro()

# The ids, computed as the shell scripts do
function(shell_id out)
    if(NOT ARGN)
        set(${out} none PARENT_SCOPE)
        return()
    endif()
    set(text "")
    foreach(p IN LISTS ARGN)
        file(SHA256 "${p}" s)
        string(APPEND text "${s}\n")
    endforeach()
    file(WRITE "${SCRATCH}/ids.txt" "${text}")
    file(SHA256 "${SCRATCH}/ids.txt" s)
    string(SUBSTRING "${s}" 0 12 s)
    set(${out} "${s}" PARENT_SCOPE)
endfunction()

file(GLOB base LIST_DIRECTORIES false "${PATCH_DIR}/*.patch")
list(SORT base)
file(GLOB apple LIST_DIRECTORIES false "${PATCH_DIR}/apple/*.patch")
list(SORT apple)
file(GLOB angle LIST_DIRECTORIES false "${PATCH_DIR}/angle/*.patch")
list(SORT angle)
file(GLOB ios LIST_DIRECTORIES false "${PATCH_DIR}/ios/*.patch")
list(SORT ios)
shell_id(linux_id ${base})
shell_id(macos_id ${base} ${apple})
shell_id(ios_id ${base} ${apple} ${ios})
shell_id(angle_id ${angle})
van_gfx_patch_id(got ${angle})
check("the ANGLE id is the shell scripts' (${angle_id})" got STREQUAL angle_id)
van_gfx_patch_id(got)
check("no patches: none" got STREQUAL "none")

# A prefix: gfxstream's id, and with ANGLE its id and notices; SDK (the
# GFXSTREAM_SDK and ANGLE_SDK recorded, none without it) and ANGLE_SDK (only
# ANGLE's, when it differs)
function(make_prefix dir gfx_id)
    cmake_parse_arguments(A "NO_ANGLE;NO_NOTICES" "ANGLE_ID;SDK;ANGLE_SDK" "" ${ARGN})
    file(REMOVE_RECURSE "${dir}")
    set(env "GFXSTREAM_COMMIT=x\nGFXSTREAM_PATCHES=${gfx_id}\nBUILD_TYPE=Release\n")
    if(DEFINED A_SDK)
        string(APPEND env "GFXSTREAM_SDK=${A_SDK}\n")
    endif()
    file(WRITE "${dir}/share/gfxstream/build.env" "${env}")
    if(NOT DEFINED A_ANGLE_SDK AND DEFINED A_SDK)
        set(A_ANGLE_SDK "${A_SDK}")
    endif()
    if(NOT A_NO_ANGLE)
        file(WRITE "${dir}/lib/libGLESv2.dylib" "")
        set(env "ANGLE_COMMIT=x\n")
        if(DEFINED A_ANGLE_ID)
            string(APPEND env "ANGLE_PATCHES=${A_ANGLE_ID}\n")
        endif()
        if(DEFINED A_ANGLE_SDK)
            string(APPEND env "ANGLE_SDK=${A_ANGLE_SDK}\n")
        endif()
        file(WRITE "${dir}/share/angle/build.env" "${env}")
        if(NOT A_NO_NOTICES)
            file(WRITE "${dir}/share/angle/third_party/xxhash/LICENSE" "")
        endif()
    endif()
endfunction()

set(p "${SCRATCH}/prefix")
make_prefix("${p}" "${linux_id}" NO_ANGLE SDK linux)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM linux PATCH_DIR "${PATCH_DIR}")
check("Linux: the checkout's gfxstream id passes" ok)
make_prefix("${p}" "${linux_id}" NO_ANGLE)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM linux PATCH_DIR "${PATCH_DIR}")
check("Linux: a prefix without a recorded SDK passes" ok)

make_prefix("${p}" "${macos_id}" ANGLE_ID "${angle_id}" SDK macosx)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: the checkout's gfxstream and ANGLE ids pass" ok)
make_prefix("${p}" "${macos_id}" ANGLE_ID "${angle_id}")
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: a prefix without a recorded SDK passes" ok)
make_prefix("${p}" "${macos_id}" ANGLE_ID "${angle_id}" SDK macosx ANGLE_SDK iphoneos)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: ANGLE built for iphoneos fails" NOT ok AND why MATCHES "ANGLE for 'iphoneos'")

make_prefix("${p}" "${macos_id}" ANGLE_ID "000000000000")
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: a stale ANGLE patch id fails" NOT ok AND why MATCHES "ANGLE patches '000000000000'")

make_prefix("${p}" "${macos_id}")
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: an ANGLE without a recorded patch id fails" NOT ok)

make_prefix("${p}" "${macos_id}" ANGLE_ID "${angle_id}" NO_NOTICES)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: an ANGLE without its notices fails" NOT ok)

make_prefix("${p}" "${macos_id}" NO_ANGLE)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: a prefix without ANGLE fails" NOT ok)

make_prefix("${p}" "${linux_id}" ANGLE_ID "${angle_id}")
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
if(apple)
    check("macOS: a gfxstream id without the Apple patches fails" NOT ok)
endif()

# iOS: the Apple patches and then the iOS ones, with ANGLE as on macOS; the
# device and the Simulator share the patch set, so only the SDK tells their
# prefixes apart
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}" SDK iphoneos)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios PATCH_DIR "${PATCH_DIR}")
check("iOS: the checkout's gfxstream (with the iOS patches) and ANGLE ids pass" ok)
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}" SDK iphonesimulator)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios-simulator PATCH_DIR "${PATCH_DIR}")
check("iOS Simulator: an iphonesimulator prefix passes" ok)
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}" SDK iphonesimulator)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios PATCH_DIR "${PATCH_DIR}")
check("iOS: an iphonesimulator prefix fails" NOT ok AND why MATCHES "gfxstream for 'iphonesimulator'")
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}" SDK iphoneos)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios-simulator PATCH_DIR "${PATCH_DIR}")
check("iOS Simulator: an iphoneos prefix fails" NOT ok AND why MATCHES "gfxstream for 'iphoneos'")
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}" SDK iphoneos ANGLE_SDK iphonesimulator)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios PATCH_DIR "${PATCH_DIR}")
check("iOS: gfxstream for iphoneos with ANGLE for iphonesimulator fails" NOT ok AND why MATCHES "ANGLE for 'iphonesimulator'")
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}")
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios PATCH_DIR "${PATCH_DIR}")
check("iOS: a prefix without a recorded SDK fails" NOT ok AND why MATCHES "gfxstream for 'none'")
make_prefix("${p}" "${macos_id}" ANGLE_ID "${angle_id}" SDK iphoneos)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios PATCH_DIR "${PATCH_DIR}")
if(ios)
    check("iOS: a macOS prefix (no iOS patches) fails" NOT ok)
endif()
make_prefix("${p}" "${ios_id}" ANGLE_ID "${angle_id}" NO_ANGLE SDK iphoneos)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM ios PATCH_DIR "${PATCH_DIR}")
check("iOS: a prefix without ANGLE fails" NOT ok)
make_prefix("${p}" "${macos_id}" ANGLE_ID "${angle_id}" SDK iphoneos)
van_gfx_check_prefix(ok why PREFIX "${p}" PLATFORM macos PATCH_DIR "${PATCH_DIR}")
check("macOS: an iphoneos prefix fails" NOT ok)

file(REMOVE_RECURSE "${p}")
if(failures)
    message(FATAL_ERROR "${failures} check(s) failed")
endif()
message(STATUS "prefix checks ok")
