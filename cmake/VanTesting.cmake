# SPDX-License-Identifier: GPL-2.0-or-later
#
# CTest is the test registry, and these helpers are the only way to register a
# test (`repository-cmake-tests` rejects raw add_test). Every test has exactly
# one primary suite and a hard timeout:
#
#   unit         first-party code in-process; the command is a built target,
#                never a script; default timeout 120 s
#   tooling      scripts, generators, repository checks; default 300 s
#   integration  whole components, real images, the build server; default
#                1800 s; registered only when its inputs exist
#
# Each test gets a private scratch directory in VAN_TEST_SCRATCH.

set(VAN_TEST_SUITES unit tooling integration)

# van_add_test(NAME <name> SUITE <suite> COMMAND <cmd...>
#              [TIMEOUT <s>] [LABELS <l...>] [ENVIRONMENT <k=v...>]
#              [WORKING_DIRECTORY <dir>] [REQUIRES <path...>]
#              [SKIP_RETURN_CODE <n>] [RESOURCE_LOCK <name...>])
#
# REQUIRES skips the test at configure time when an input is absent.
# SKIP_RETURN_CODE reports the test as skipped when it exits with <n>, for an
# input that is only known at run time (a network service, an Xcode platform).
# RESOURCE_LOCK keeps tests that share a work directory from running together.
function(van_add_test)
    cmake_parse_arguments(T "" "NAME;SUITE;TIMEOUT;WORKING_DIRECTORY;SKIP_RETURN_CODE"
        "COMMAND;LABELS;ENVIRONMENT;REQUIRES;RESOURCE_LOCK" ${ARGN})
    if(T_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "van_add_test: unexpected arguments ${T_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT T_NAME OR NOT T_COMMAND)
        message(FATAL_ERROR "van_add_test: NAME and COMMAND are required")
    endif()
    if(NOT T_SUITE IN_LIST VAN_TEST_SUITES)
        message(FATAL_ERROR
            "van_add_test(${T_NAME}): SUITE must be one of ${VAN_TEST_SUITES}")
    endif()
    if(NOT VAN_HOST_RUNNABLE)
        return()
    endif()
    foreach(required IN LISTS T_REQUIRES)
        if(NOT EXISTS "${required}")
            message(STATUS "van_add_test(${T_NAME}): skipped, ${required} is missing")
            return()
        endif()
    endforeach()

    list(GET T_COMMAND 0 first)
    if(T_SUITE STREQUAL "unit" AND NOT TARGET "${first}")
        message(FATAL_ERROR
            "van_add_test(${T_NAME}): a unit test runs a built target, not '${first}'")
    endif()

    if(NOT T_TIMEOUT)
        if(T_SUITE STREQUAL "unit")
            set(T_TIMEOUT 120)
        elseif(T_SUITE STREQUAL "tooling")
            set(T_TIMEOUT 300)
        else()
            set(T_TIMEOUT 1800)
        endif()
    endif()
    if(NOT T_WORKING_DIRECTORY)
        set(T_WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    endif()

    set(scratch "${CMAKE_BINARY_DIR}/test-scratch/${T_NAME}")
    file(MAKE_DIRECTORY "${scratch}")

    add_test(NAME ${T_NAME} COMMAND ${T_COMMAND}
        WORKING_DIRECTORY "${T_WORKING_DIRECTORY}")
    set_tests_properties(${T_NAME} PROPERTIES
        LABELS "${T_SUITE};${T_LABELS}"
        TIMEOUT ${T_TIMEOUT}
        ENVIRONMENT "VAN_TEST_SCRATCH=${scratch};VAN_SOURCE_DIR=${PROJECT_SOURCE_DIR};${T_ENVIRONMENT}")
    if(DEFINED T_SKIP_RETURN_CODE)
        set_tests_properties(${T_NAME} PROPERTIES SKIP_RETURN_CODE ${T_SKIP_RETURN_CODE})
    endif()
    if(T_RESOURCE_LOCK)
        set_tests_properties(${T_NAME} PROPERTIES RESOURCE_LOCK "${T_RESOURCE_LOCK}")
    endif()
endfunction()

# van_add_python_test(NAME <name> SUITE <tooling|integration> SCRIPT <file>
#                     [ARGS <a...>] [TIMEOUT <s>] [LABELS ...] [REQUIRES ...]
#                     [SKIP_RETURN_CODE <n>] [RESOURCE_LOCK <name...>])
function(van_add_python_test)
    cmake_parse_arguments(T "" "NAME;SUITE;SCRIPT;TIMEOUT;SKIP_RETURN_CODE"
        "ARGS;LABELS;ENVIRONMENT;REQUIRES;RESOURCE_LOCK" ${ARGN})
    if(T_SUITE STREQUAL "unit")
        message(FATAL_ERROR "van_add_python_test(${T_NAME}): scripts are not unit tests")
    endif()
    set(extra)
    if(T_TIMEOUT)
        list(APPEND extra TIMEOUT ${T_TIMEOUT})
    endif()
    if(DEFINED T_SKIP_RETURN_CODE)
        list(APPEND extra SKIP_RETURN_CODE ${T_SKIP_RETURN_CODE})
    endif()
    if(T_RESOURCE_LOCK)
        list(APPEND extra RESOURCE_LOCK ${T_RESOURCE_LOCK})
    endif()
    van_add_test(NAME ${T_NAME} SUITE ${T_SUITE}
        COMMAND ${Python3_EXECUTABLE} -I -B "${T_SCRIPT}" ${T_ARGS}
        LABELS ${T_LABELS} ENVIRONMENT ${T_ENVIRONMENT} REQUIRES ${T_REQUIRES}
        ${extra})
endfunction()
