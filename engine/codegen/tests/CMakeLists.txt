# SPDX-License-Identifier: GPL-2.0-or-later
#
# van_codegen tests:
#   codegen-unit   the generator's view of the region ABI (version, register map), the
#                  encoder (encodings against the engine's decoder, x18 refused),
#                  descent and lowering against expected instruction lists, the lint
#                  over every generated unit (unit)
#   codegen-diff   generated units (both maps) on a stand-in region runtime against the
#                  gadgets, over engine-native-diff's classes (unit)
#   codegen-tier   the units tier from a page-set file (unit)
#   engine-unit-diff  generated units registered with the engine against its gadgets (unit)
#   codegen-llvm   generated code through llvm-objdump and the assembler (tooling)
#   codegen-unit-pages  van_unit_pages on a synthetic guest root, with and without --copies (tooling)
#   codegen-hotset-diff  the pages of a hot set from a guest root (integration)

add_executable(codegen_unit_tests test_codegen.cc test_encoder.cc test_lowering.cc)
target_link_libraries(codegen_unit_tests PRIVATE van_codegen van_engine_internal)
target_include_directories(codegen_unit_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
van_target_defaults(codegen_unit_tests)
# Sanitized builds (VAN_SANITIZE, check-asan) run the generator and the
# engine 8-15x slower: on the build server under AddressSanitizer
# codegen-unit took 134 s, codegen-diff 1126 s and engine-unit-diff 1620 s
# alone, each with 0 mismatches, against 0.3, 66 and 235 s on an M2 Max.
if(VAN_SANITIZE)
    set(codegen_unit_timeout 600)
    set(codegen_diff_timeout 3000)
else()
    set(codegen_unit_timeout 120)
    set(codegen_diff_timeout 900)
endif()
van_add_test(NAME codegen-unit SUITE unit TIMEOUT ${codegen_unit_timeout} COMMAND codegen_unit_tests)

if(VAN_PLATFORM STREQUAL "macos" OR VAN_PLATFORM STREQUAL "linux")
    add_executable(codegen_unit_diff unit_diff.cc standin.cc)
    target_link_libraries(codegen_unit_diff PRIVATE van_codegen van_engine_internal)
    target_include_directories(codegen_unit_diff PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../src" "${PROJECT_SOURCE_DIR}/engine/tests")
    van_target_defaults(codegen_unit_diff)
    van_add_test(NAME codegen-diff SUITE unit TIMEOUT ${codegen_diff_timeout}
        COMMAND codegen_unit_diff --cases 200 --seed 1)

    # The units tier from a page-set file.
    add_executable(codegen_tier_test test_tier.cc)
    target_link_libraries(codegen_tier_test PRIVATE van_codegen)
    target_include_directories(codegen_tier_test PRIVATE "${PROJECT_SOURCE_DIR}/engine/tests")
    van_target_defaults(codegen_tier_test)
    van_add_test(NAME codegen-tier SUITE unit COMMAND codegen_tier_test)

    # Units registered with the engine against its gadgets.
    add_executable(engine_unit_diff engine_unit_diff.cc)
    target_link_libraries(engine_unit_diff PRIVATE van_codegen van_engine_internal)
    target_include_directories(engine_unit_diff PRIVATE "${PROJECT_SOURCE_DIR}/engine/tests")
    van_target_defaults(engine_unit_diff)
    van_add_test(NAME engine-unit-diff SUITE unit TIMEOUT ${codegen_diff_timeout}
        COMMAND engine_unit_diff --cases 150 --seed 1)

    # Generated code through LLVM's disassembler and assembler (an llvm-objdump:
    # Xcode's objdump is one).
    add_executable(codegen_unit_dump unit_dump.cc)
    target_link_libraries(codegen_unit_dump PRIVATE van_codegen van_engine_internal)
    van_target_defaults(codegen_unit_dump)
    find_program(VAN_CODEGEN_OBJDUMP NAMES llvm-objdump llvm-objdump-20 llvm-objdump-19 llvm-objdump-18)
    set(codegen_objdump "${VAN_CODEGEN_OBJDUMP}")
    if(NOT codegen_objdump AND CMAKE_OBJDUMP)
        execute_process(COMMAND "${CMAKE_OBJDUMP}" --version OUTPUT_VARIABLE objdump_version
                        ERROR_QUIET INPUT_FILE /dev/null)
        if(objdump_version MATCHES "LLVM")
            set(codegen_objdump "${CMAKE_OBJDUMP}")
        endif()
    endif()
    if(codegen_objdump)
        van_add_python_test(NAME codegen-llvm SUITE tooling TIMEOUT 600
            SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_units.py"
            ARGS --dump "$<TARGET_FILE:codegen_unit_dump>" --cc "${CMAKE_C_COMPILER}"
                 --objdump "${codegen_objdump}")
    else()
        message(STATUS "codegen-llvm: skipped, no llvm-objdump found")
    endif()

    # van_unit_pages on a synthetic guest root and hot set (--copies).
    van_add_python_test(NAME codegen-unit-pages SUITE tooling TIMEOUT 120
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_unit_pages.py"
        ARGS --tool "$<TARGET_FILE:van_unit_pages>")

    # The hot set's pages from a guest root (an API image's files), both maps,
    # against the gadgets; needs both cache paths (the build server has them).
    add_executable(codegen_hotset_diff hotset_diff.cc)
    target_link_libraries(codegen_hotset_diff PRIVATE van_codegen van_engine_internal)
    target_include_directories(codegen_hotset_diff PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
    van_target_defaults(codegen_hotset_diff)
    set(VAN_CODEGEN_HOTSET "" CACHE FILEPATH "hot-set file for codegen-hotset-diff")
    set(VAN_CODEGEN_ROOT "" CACHE PATH "guest root whose files the hot set's words match")
    if(VAN_CODEGEN_HOTSET AND VAN_CODEGEN_ROOT)
        van_add_test(NAME codegen-hotset-diff SUITE integration TIMEOUT 3600
            COMMAND codegen_hotset_diff --hotset "${VAN_CODEGEN_HOTSET}" --root "${VAN_CODEGEN_ROOT}")
    endif()
endif()
