# SPDX-License-Identifier: GPL-2.0-or-later
#
# Compiler policy for first-party targets. Call van_target_defaults() on every
# first-party library and executable.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(VAN_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

# Compile options of every target built with -fsanitize=address. GCC before 15
# never gives a frame of ASan's fake stack back (GCC commit aac7bb773f7d), so
# after some thousand calls every instrumented call scans a whole size class
# (repository-asan-fake-stack); its builds go without the use-after-return
# check, which that leak ends anyway.
set(VAN_ASAN_COMPILE_OPTIONS
    $<$<AND:$<COMPILE_LANG_AND_ID:C,GNU>,$<VERSION_LESS:$<C_COMPILER_VERSION>,15>>:--param=asan-use-after-return=0>
    $<$<AND:$<COMPILE_LANG_AND_ID:CXX,GNU>,$<VERSION_LESS:$<CXX_COMPILER_VERSION>,15>>:--param=asan-use-after-return=0>)

# van_target_defaults(<target> [NO_EXCEPTIONS])
#
# - C++20, warning-clean under -Wall -Wextra -Werror.
# - x18 is never allocated: Darwin reserves it and clears it when it interrupts
#   a thread, so Linux builds reserve it too and the same code is tested.
# - NO_EXCEPTIONS: -fno-exceptions -fno-rtti, for code that runs on the guest's
#   hot path or inside the kernel's host bridge.
function(van_target_defaults target)
    cmake_parse_arguments(D "NO_EXCEPTIONS" "" "" ${ARGN})
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wall -Wextra -Werror>
        $<$<COMPILE_LANGUAGE:C,CXX>:-fno-omit-frame-pointer>)
    if(VAN_PLATFORM STREQUAL "linux")
        target_compile_options(${target} PRIVATE
            $<$<COMPILE_LANGUAGE:C,CXX>:-ffixed-x18>)
    endif()
    if(D_NO_EXCEPTIONS)
        target_compile_options(${target} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
    endif()
    if(VAN_SANITIZE)
        target_compile_options(${target} PRIVATE
            $<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=address,undefined -fno-sanitize-recover=all>
            ${VAN_ASAN_COMPILE_OPTIONS})
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()
