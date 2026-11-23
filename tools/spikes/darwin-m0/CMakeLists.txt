# SPDX-License-Identifier: GPL-2.0-or-later
#
# Spike M0 (P1/P2): Darwin host facts for the freestanding kernel. A
# standalone project that uses the repository's compiler policy and test
# registry:
#
#   cmake -S tools/spikes/darwin-m0 -B .build/spike-m0 -G Ninja \
#         -DM0_KIMAGE_DIR=<dir with kimage-fixed.elf and kimage-pie.elf>
#   cmake --build .build/spike-m0 && ctest --test-dir .build/spike-m0
#
# The images come from kimage/build.sh on the build server (README.md).
cmake_minimum_required(VERSION 3.27)
project(VanSpikeDarwinM0 LANGUAGES C CXX ASM)

get_filename_component(VAN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
list(APPEND CMAKE_MODULE_PATH "${VAN_ROOT}/cmake")
include(VanPlatform)
include(VanCompiler)
include(VanTesting)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
enable_testing()

if(NOT APPLE)
    message(FATAL_ERROR "darwin-m0 builds on Darwin only (kimage/build.sh is the Linux part)")
endif()

set(M0_KIMAGE_DIR "" CACHE PATH "Directory with kimage-fixed.elf and kimage-pie.elf")
set(M0_BIG_MIB "16;256;1024" CACHE STRING "Sizes of the large-section probes (MiB)")
set(M0_ENGINE ON CACHE BOOL "Build the engine probe (links van_engine from engine/)")

# The images as __TEXT sections.
set(M0_INCBIN_FIXED "")
set(M0_INCBIN_PIE "")
set(M0_HAVE_IMAGES OFF)
if(M0_KIMAGE_DIR AND EXISTS "${M0_KIMAGE_DIR}/kimage-fixed.elf" AND EXISTS "${M0_KIMAGE_DIR}/kimage-pie.elf")
    set(M0_INCBIN_FIXED "\t.incbin \"${M0_KIMAGE_DIR}/kimage-fixed.elf\"")
    set(M0_INCBIN_PIE "\t.incbin \"${M0_KIMAGE_DIR}/kimage-pie.elf\"")
    set(M0_HAVE_IMAGES ON)
endif()
configure_file(host/embed.S.in "${CMAKE_CURRENT_BINARY_DIR}/embed.S" @ONLY)
if(M0_HAVE_IMAGES)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/embed.S" PROPERTIES
        OBJECT_DEPENDS "${M0_KIMAGE_DIR}/kimage-fixed.elf;${M0_KIMAGE_DIR}/kimage-pie.elf")
endif()

add_library(m0_common STATIC host/m0_util.c)
target_include_directories(m0_common PUBLIC host)
van_target_defaults(m0_common)
target_compile_options(m0_common PRIVATE -O2)

# The reference workload, natively.
add_library(m0_workref OBJECT kimage/work.c)
target_compile_definitions(m0_workref PRIVATE M0_WORK_NAME=m0_work_ref)
van_target_defaults(m0_workref)
target_compile_options(m0_workref PRIVATE -O2)

set(M0_SOURCES host/m0_main.c host/m0_elf.c host/m0_image.c host/m0_window.c host/m0_pages.c
    host/m0_faults.c host/m0_fault.S host/m0_x18.c host/m0_x18.S host/m0_mem.c host/m0_files.c
    "${CMAKE_CURRENT_BINARY_DIR}/embed.S" $<TARGET_OBJECTS:m0_workref>)

foreach(name m0 m0_hardened m0_enforced)
    add_executable(${name} ${M0_SOURCES})
    target_link_libraries(${name} PRIVATE m0_common)
    van_target_defaults(${name})
    target_compile_options(${name} PRIVATE $<$<COMPILE_LANGUAGE:C>:-O2>)
endforeach()
# The same program under the hardened runtime (ad-hoc signature), and with
# iOS's enforcement as well: CS_HARD (no invalid page is mapped executable)
# and CS_KILL (executing one kills the process).
add_custom_command(TARGET m0_hardened POST_BUILD
    COMMAND codesign -f -s - --options runtime "$<TARGET_FILE:m0_hardened>"
    COMMENT "Signing m0_hardened with the hardened runtime" VERBATIM)
add_custom_command(TARGET m0_enforced POST_BUILD
    COMMAND codesign -f -s - --options runtime,hard,kill "$<TARGET_FILE:m0_enforced>"
    COMMENT "Signing m0_enforced with runtime, hard and kill" VERBATIM)

# The images in a dylib, the way a runtime framework would carry them.
add_library(m0_kimage SHARED "${CMAKE_CURRENT_BINARY_DIR}/embed.S")
set_target_properties(m0_kimage PROPERTIES LINKER_LANGUAGE C)

# Large sections: in a dylib that holds nothing else, and in an own segment
# of the executable (m0_bigtext.c says why not in the executable's __TEXT).
add_executable(m0_big host/m0_bigtext.c)
target_link_libraries(m0_big PRIVATE m0_common)
van_target_defaults(m0_big)
foreach(mib IN LISTS M0_BIG_MIB)
    math(EXPR words "${mib} * 1024 * 1024 / 4 - 2")
    set(M0_BIG_WORDS ${words})
    set(M0_BIG_SEG __TEXT)
    configure_file(host/bigtext.S.in "${CMAKE_CURRENT_BINARY_DIR}/bigtext_${mib}.S" @ONLY)
    set(M0_BIG_SEG __VAN_KTEXT)
    configure_file(host/bigtext.S.in "${CMAKE_CURRENT_BINARY_DIR}/bigseg_${mib}.S" @ONLY)
    add_library(m0_bigsec_${mib} SHARED "${CMAKE_CURRENT_BINARY_DIR}/bigtext_${mib}.S")
    set_target_properties(m0_bigsec_${mib} PROPERTIES LINKER_LANGUAGE C)
    add_executable(m0_bigseg_${mib} host/m0_bigtext.c "${CMAKE_CURRENT_BINARY_DIR}/bigseg_${mib}.S")
    target_compile_definitions(m0_bigseg_${mib} PRIVATE M0_BIGSEG=1)
    target_link_options(m0_bigseg_${mib} PRIVATE -Wl,-segprot,__VAN_KTEXT,rx,rx)
    target_link_libraries(m0_bigseg_${mib} PRIVATE m0_common)
    van_target_defaults(m0_bigseg_${mib})
    add_dependencies(m0_big m0_bigsec_${mib})
    van_add_test(NAME spike-m0-bigtext-dylib-${mib} SUITE unit TIMEOUT 300
        COMMAND m0_big --dylib "$<TARGET_FILE:m0_bigsec_${mib}>")
    van_add_test(NAME spike-m0-bigtext-segment-${mib} SUITE unit TIMEOUT 300 COMMAND m0_bigseg_${mib})
    van_add_test(NAME spike-m0-bigtext-dylib-${mib}-cs-enforce SUITE unit TIMEOUT 300
        COMMAND m0_big --dylib "$<TARGET_FILE:m0_bigsec_${mib}>" --cs-enforce)
    van_add_test(NAME spike-m0-bigtext-segment-${mib}-cs-enforce SUITE unit TIMEOUT 300
        COMMAND m0_bigseg_${mib} --cs-enforce)
endforeach()

if(M0_ENGINE)
    # The engine without its own tests and tools' tests.
    set(_runnable ${VAN_HOST_RUNNABLE})
    set(VAN_HOST_RUNNABLE OFF)
    add_subdirectory("${VAN_ROOT}/engine" "${CMAKE_CURRENT_BINARY_DIR}/engine" EXCLUDE_FROM_ALL)
    set(VAN_HOST_RUNNABLE ${_runnable})
    add_executable(m0_engine host/m0_engine.c)
    target_link_libraries(m0_engine PRIVATE m0_common van_engine)
    van_target_defaults(m0_engine)
    van_add_test(NAME spike-m0-engine-4k-on-16k SUITE unit COMMAND m0_engine)
endif()

van_add_test(NAME spike-m0-window SUITE unit COMMAND m0 window --max-entry-gib 64 TIMEOUT 300)
van_add_test(NAME spike-m0-pages SUITE unit COMMAND m0 pages)
van_add_test(NAME spike-m0-mem SUITE unit COMMAND m0 mem --views 2 --max-mib 512)
van_add_test(NAME spike-m0-faults SUITE unit COMMAND m0 faults)
van_add_test(NAME spike-m0-faults-hardened SUITE unit COMMAND m0_hardened faults)
van_add_test(NAME spike-m0-faults-enforced SUITE unit COMMAND m0_enforced faults)
van_add_test(NAME spike-m0-x18 SUITE unit COMMAND m0 preg --iters 300000000)
van_add_python_test(NAME spike-m0-x18-codegen SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_x18_codegen.py"
    ARGS --source "${CMAKE_CURRENT_SOURCE_DIR}/kimage/work.c")

if(M0_HAVE_IMAGES)
    set(_k "${M0_KIMAGE_DIR}/kimage-pie.elf")
    foreach(variant pie fixed)
        van_add_test(NAME spike-m0-image-${variant} SUITE integration TIMEOUT 120 REQUIRES "${_k}"
            COMMAND m0 image --variant ${variant} --controls)
        van_add_test(NAME spike-m0-image-${variant}-hardened SUITE integration TIMEOUT 120 REQUIRES "${_k}"
            COMMAND m0_hardened image --variant ${variant} --controls)
        van_add_test(NAME spike-m0-image-${variant}-enforced SUITE integration TIMEOUT 120 REQUIRES "${_k}"
            COMMAND m0_enforced image --variant ${variant} --controls)
        van_add_test(NAME spike-m0-image-${variant}-dylib SUITE integration TIMEOUT 120 REQUIRES "${_k}"
            COMMAND m0 image --variant ${variant} --source dylib --dylib "$<TARGET_FILE:m0_kimage>")
    endforeach()
    # Page-level code-signing enforcement as on iOS: the alias runs, the
    # negative controls are killed.
    foreach(variant pie fixed)
        van_add_test(NAME spike-m0-image-${variant}-cs-enforce SUITE integration TIMEOUT 120 REQUIRES "${_k}"
            COMMAND m0_enforced image --variant ${variant} --controls --cs-enforce)
        van_add_test(NAME spike-m0-image-${variant}-dylib-cs-enforce SUITE integration TIMEOUT 120
            REQUIRES "${_k}" COMMAND m0 image --variant ${variant} --source dylib
            --dylib "$<TARGET_FILE:m0_kimage>" --cs-enforce)
    endforeach()
    van_add_test(NAME spike-m0-image-noise SUITE integration TIMEOUT 300 REQUIRES "${_k}"
        COMMAND m0 image --variant pie --noise --cs-enforce --work-iters 200000000)
endif()
