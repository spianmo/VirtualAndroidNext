# SPDX-License-Identifier: GPL-2.0-or-later
#
# Native-unit generator (region ABI, engine/README.md "Native units").
#
#   van_codegen   static library (public header include/van/codegen.h); uses the
#                 engine's internals and the generated van_unit_abi.h
#   tests/        unit tests

add_library(van_codegen STATIC "${CMAKE_CURRENT_SOURCE_DIR}/src/codegen.cc")
add_dependencies(van_codegen van_engine_generated)
target_include_directories(van_codegen
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${PROJECT_SOURCE_DIR}/engine/src" "${VAN_ENGINE_GEN}")
target_link_libraries(van_codegen PUBLIC van_engine)
van_target_defaults(van_codegen NO_EXCEPTIONS)

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()
