# SPDX-License-Identifier: GPL-2.0-or-later
#
# The plan of the older supported levels' boot tests (runtime/CMakeLists.txt,
# VAN_ANDROID_TIER_IMAGES; docs/testing.md):
#
#   van_tier_image_plan(<out> IMAGES <installed image dirs...> [VKPROBE <path>])
#
# sets <out>_LEVELS (the levels whose tests are registered, in the list's
# order), <out>_IMAGE_<level> (each one's image) and <out>_SKIPPED (a line
# for each image left out). An entry that names no store directory
# android-<level>_... stops the configuration. One image per level, as the
# tests are named by it (runtime-android-boot-api<level>): a second image
# of a level is left out. API 33 and 34, whose vendor names its own Vulkan
# driver (ranchu, which the boot test's webview stage requires to answer
# the guest probe), are left out without VKPROBE (an existing file).
function(van_tier_image_plan out)
    cmake_parse_arguments(P "" "VKPROBE" "IMAGES" ${ARGN})
    set(levels)
    set(skipped)
    foreach(image IN LISTS P_IMAGES)
        get_filename_component(dir "${image}" NAME)
        if(NOT dir MATCHES "^android-([0-9]+(\\.[0-9]+)?)_")
            message(FATAL_ERROR "VAN_ANDROID_TIER_IMAGES: ${image} is not a store directory android-<level>_...")
        endif()
        set(level "${CMAKE_MATCH_1}")
        if(level IN_LIST levels)
            list(APPEND skipped "runtime-android-boot-api${level}: ${image} left out, a second image of API ${level} (one per level)")
            continue()
        endif()
        if(level MATCHES "^3[34]$" AND (NOT P_VKPROBE OR NOT EXISTS "${P_VKPROBE}"))
            list(APPEND skipped "runtime-android-boot-api${level}: skipped, API ${level}'s vendor names its own Vulkan driver, which needs VAN_TEST_VKPROBE")
            continue()
        endif()
        list(APPEND levels "${level}")
        set(${out}_IMAGE_${level} "${image}" PARENT_SCOPE)
    endforeach()
    set(${out}_LEVELS "${levels}" PARENT_SCOPE)
    set(${out}_SKIPPED "${skipped}" PARENT_SCOPE)
endfunction()
