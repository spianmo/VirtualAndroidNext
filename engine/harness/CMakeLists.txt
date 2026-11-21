# SPDX-License-Identifier: GPL-2.0-or-later
#
# van-user: a Linux aarch64 user-mode harness that runs real AArch64 Linux
# programs (static, or dynamic through their PT_INTERP) on the engine, with a
# minimal system call layer. Linux only (the engine's parent adds this
# directory only there).
#
#   van_user_core   the harness without main(), for the unit tests
#   van-user        the command
#   tests/          unit, integration and perf tests

add_library(van_user_core STATIC
    src/guest_mem.cc
    src/loader.cc
    src/paths.cc
    src/process.cc
    src/signals.cc
    src/syscalls.cc)
target_include_directories(van_user_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(van_user_core PUBLIC van_engine van_hotset)
van_target_defaults(van_user_core)

add_executable(van-user src/main.cc)
target_link_libraries(van-user PRIVATE van_user_core)
van_target_defaults(van-user)

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()
