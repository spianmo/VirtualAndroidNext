# SPDX-License-Identifier: GPL-2.0-or-later
#
# A64 EL0 execution engine: gadget interpreter and software MMU.
#
#   van_engine        static library (public headers in include/van/)
#   codegen/          van_codegen, the native-unit generator (region ABI, engine/README.md)
#   tools/            van_hotset (hot-set files of the block profile) and van_hotset.py
#   tests/            unit, differential, tooling and perf tests
#   harness/          van-user, the Linux user-mode harness (Linux only)

set(VAN_ENGINE_GEN "${CMAKE_CURRENT_BINARY_DIR}/gen")

add_custom_command(
    OUTPUT "${VAN_ENGINE_GEN}/gadgets.S" "${VAN_ENGINE_GEN}/van_offsets.h"
           "${VAN_ENGINE_GEN}/van_unit_abi.h"
           "${VAN_ENGINE_GEN}/gadget_list.inc" "${VAN_ENGINE_GEN}/gadget_tables.inc"
           "${VAN_ENGINE_GEN}/fp_tables.inc"
    COMMAND ${Python3_EXECUTABLE} -I -B "${CMAKE_CURRENT_SOURCE_DIR}/gen/gen_gadgets.py"
            --out "${VAN_ENGINE_GEN}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gen/gen_gadgets.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/gen/a64_fpsimd.py"
    COMMENT "Generating the A64 gadget bank"
    VERBATIM)

add_custom_command(
    OUTPUT "${VAN_ENGINE_GEN}/decode_table.inc"
    COMMAND ${Python3_EXECUTABLE} -I -B "${CMAKE_CURRENT_SOURCE_DIR}/gen/gen_decode.py"
            --table "${CMAKE_CURRENT_SOURCE_DIR}/src/decode/a64.tbl"
            --out "${VAN_ENGINE_GEN}/decode_table.inc"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gen/gen_decode.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/gen/a64_fpsimd.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/decode/a64.tbl"
    COMMENT "Generating the A64 decode table"
    VERBATIM)

add_custom_target(van_engine_generated DEPENDS
    "${VAN_ENGINE_GEN}/gadgets.S" "${VAN_ENGINE_GEN}/van_offsets.h"
    "${VAN_ENGINE_GEN}/van_unit_abi.h" "${VAN_ENGINE_GEN}/gadget_list.inc" "${VAN_ENGINE_GEN}/gadget_tables.inc"
    "${VAN_ENGINE_GEN}/fp_tables.inc" "${VAN_ENGINE_GEN}/decode_table.inc")

# The bank is its own object library so tooling tests can disassemble it.
add_library(van_engine_gadgets OBJECT "${VAN_ENGINE_GEN}/gadgets.S")
add_dependencies(van_engine_gadgets van_engine_generated)

# Also compiled, with its test-only interleaving points, into the
# van_engine_hooked test library (tests/).
set(VAN_ENGINE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/codeid.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/decode.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/exec.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/profile.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/region.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/translate.cc")

add_library(van_engine STATIC ${VAN_ENGINE_SOURCES} $<TARGET_OBJECTS:van_engine_gadgets>)
add_dependencies(van_engine van_engine_generated)
target_include_directories(van_engine
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VAN_ENGINE_GEN}")
van_target_defaults(van_engine NO_EXCEPTIONS)

# Engine internals for tests (decoder table, gadget ids, private headers).
add_library(van_engine_internal INTERFACE)
target_include_directories(van_engine_internal INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VAN_ENGINE_GEN}")
target_link_libraries(van_engine_internal INTERFACE van_engine)

add_subdirectory(tools)
add_subdirectory(codegen)

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()

# van-user, the user-mode harness, needs a Linux aarch64 host.
if(VAN_PLATFORM STREQUAL "linux")
    add_subdirectory(harness)
endif()
