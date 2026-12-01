# SPDX-License-Identifier: GPL-2.0-or-later
#
# Native-unit generator (region ABI, engine/README.md "Native units").
#
#   van_codegen   static library (public header include/van/codegen.h): descent,
#                 the x18-refusing A64 encoder, lowering per instruction class,
#                 unit tables; uses the engine's decoder and van_unit_abi.h.
#                 jit_memory.cc (executable arenas) and tier.cc (units from a page set,
#                 registered at engine creation) only on the Mac and Linux.
#   van_unit_pages  the page set of a hot set from a guest root (Mac and Linux)
#   tests/        unit and tooling tests

set(VAN_CODEGEN_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/a64enc.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/codegen.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/descent.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lower_atomic.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lower_branch.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lower_fp.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lower_int.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lower_mem.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lower_sys.cc")
# The MAP_JIT/mmap loader is development and measurement code: never iOS.
if(VAN_PLATFORM STREQUAL "macos" OR VAN_PLATFORM STREQUAL "linux")
    list(APPEND VAN_CODEGEN_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/jit_memory.cc"
                                    "${CMAKE_CURRENT_SOURCE_DIR}/src/tier.cc")
endif()

add_library(van_codegen STATIC ${VAN_CODEGEN_SOURCES})
add_dependencies(van_codegen van_engine_generated)
target_include_directories(van_codegen
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${PROJECT_SOURCE_DIR}/engine/src" "${VAN_ENGINE_GEN}")
target_link_libraries(van_codegen PUBLIC van_engine)
van_target_defaults(van_codegen NO_EXCEPTIONS)

# van_unit_pages: the page set of a hot set from a guest root (the Mac tier's input).
if(VAN_PLATFORM STREQUAL "macos" OR VAN_PLATFORM STREQUAL "linux")
    add_executable(van_unit_pages "${CMAKE_CURRENT_SOURCE_DIR}/tools/unit_pages.cc")
    target_link_libraries(van_unit_pages PRIVATE van_codegen)
    van_target_defaults(van_unit_pages)
endif()

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()
