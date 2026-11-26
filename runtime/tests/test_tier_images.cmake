# SPDX-License-Identifier: GPL-2.0-or-later
#
# runtime-tier-images (tooling, cmake -P): the plan of the older levels'
# boot tests (tier-images.cmake): one image per level, a second one of a
# level left out with its line, API 33 and 34 left out without the guest
# Vulkan probe (or with one that is not there) and kept with it, the other
# levels kept either way.
cmake_minimum_required(VERSION 3.27)
include("${CMAKE_CURRENT_LIST_DIR}/tier-images.cmake")

set(failures 0)
macro(expect what got want)
    if(NOT "${got}" STREQUAL "${want}")
        message("FAIL ${what}: '${got}', not '${want}'")
        math(EXPR failures "${failures} + 1")
    else()
        message("ok   ${what}")
    endif()
endmacro()

set(s /store)
van_tier_image_plan(a IMAGES "${s}/android-36_default_arm64-v8a-r2;${s}/android-34_default_arm64-v8a-r4;${s}/android-34_google_apis_arm64-v8a-r9;${s}/android-33_default_arm64-v8a-r2;${s}/android-35_default_arm64-v8a-r2"
    VKPROBE "${CMAKE_CURRENT_LIST_FILE}")
expect("with the probe: the levels" "${a_LEVELS}" "36;34;33;35")
expect("the first image of 34" "${a_IMAGE_34}" "${s}/android-34_default_arm64-v8a-r4")
list(LENGTH a_SKIPPED n)
expect("a second image of 34 left out" "${n}" "1")
expect("its line names it" "${a_SKIPPED}"
    "runtime-android-boot-api34: ${s}/android-34_google_apis_arm64-v8a-r9 left out, a second image of API 34 (one per level)")

van_tier_image_plan(b IMAGES "${s}/android-33_default_arm64-v8a-r2;${s}/android-34_default_arm64-v8a-r4;${s}/android-36_default_arm64-v8a-r2")
expect("without the probe: 33 and 34 left out" "${b_LEVELS}" "36")
list(LENGTH b_SKIPPED n)
expect("two lines" "${n}" "2")
string(FIND "${b_SKIPPED}" "API 33's vendor names its own Vulkan driver, which needs VAN_TEST_VKPROBE" at33)
string(FIND "${b_SKIPPED}" "API 34's vendor names its own Vulkan driver" at34)
if(at33 LESS 0 OR at34 LESS 0)
    expect("the lines name the probe" "${b_SKIPPED}" "...needs VAN_TEST_VKPROBE")
endif()

van_tier_image_plan(d IMAGES "${s}/android-33_default_arm64-v8a-r2" VKPROBE /nonexistent/vkprobe)
expect("a probe that is not there: 33 left out" "${d_LEVELS}" "")
van_tier_image_plan(c IMAGES "")
expect("an empty list" "${c_LEVELS}" "")

if(failures GREATER 0)
    message(FATAL_ERROR "${failures} failures")
endif()
message("0 failures")
