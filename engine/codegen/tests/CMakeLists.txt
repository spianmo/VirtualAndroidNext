# SPDX-License-Identifier: GPL-2.0-or-later
#
# van_codegen tests:
#   codegen-unit   the generator's view of the region ABI (version, register map), the
#                  encoder (encodings against the engine's decoder, x18 refused),
#                  descent and lowering against expected instruction lists, the lint
#                  over every generated unit (unit)
#   codegen-diff   generated units (both maps) on a stand-in region runtime against the
#                  gadgets, over engine-native-diff's classes (unit)

add_executable(codegen_unit_tests test_codegen.cc test_encoder.cc test_lowering.cc)
target_link_libraries(codegen_unit_tests PRIVATE van_codegen van_engine_internal)
target_include_directories(codegen_unit_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
van_target_defaults(codegen_unit_tests)
van_add_test(NAME codegen-unit SUITE unit COMMAND codegen_unit_tests)

if(VAN_PLATFORM STREQUAL "macos" OR VAN_PLATFORM STREQUAL "linux")
    add_executable(codegen_unit_diff unit_diff.cc standin.cc)
    target_link_libraries(codegen_unit_diff PRIVATE van_codegen van_engine_internal)
    target_include_directories(codegen_unit_diff PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../src" "${PROJECT_SOURCE_DIR}/engine/tests")
    van_target_defaults(codegen_unit_diff)
    van_add_test(NAME codegen-diff SUITE unit TIMEOUT 900
        COMMAND codegen_unit_diff --cases 200 --seed 1)

    # Units registered with the engine against its gadgets.
    add_executable(engine_unit_diff engine_unit_diff.cc)
    target_link_libraries(engine_unit_diff PRIVATE van_codegen van_engine_internal)
    target_include_directories(engine_unit_diff PRIVATE "${PROJECT_SOURCE_DIR}/engine/tests")
    van_target_defaults(engine_unit_diff)
    van_add_test(NAME engine-unit-diff SUITE unit TIMEOUT 900
        COMMAND engine_unit_diff --cases 150 --seed 1)

    # The hot set's pages from a guest root (an API image's files), both maps,
    # against the gadgets; needs both cache paths (the build server has them).
    add_executable(codegen_hotset_diff hotset_diff.cc standin.cc)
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
