# SPDX-License-Identifier: GPL-2.0-or-later
#
# pack tests.
#   unit     van_pack_unit_tests, one test per group (Linux and Darwin; the
#            seckey group, Security.framework, on Darwin)
#   tooling  pack-cms-openssl: the CMS of an identity signature verified by
#            openssl cms -verify, with a throwaway CA and leaf made at test
#            time (skipped without an OpenSSL);
#            pack-codesign-equal (Darwin): ad hoc signatures equal byte for
#            byte to codesign -s -'s for the same unsigned dylibs, the
#            designated requirement through csreq -t;
#            pack-load-darwin (Darwin): codesign -v and dlopen in a test
#            process of ad hoc signed probe dylibs;
#            pack-load-darwin-identity (Darwin): the same of test-identity
#            signed ones (skipped without an OpenSSL)

add_executable(van_pack_unit_tests
    check_main.cc
    testutil.cc
    test_basics.cc
    test_cert.cc
    test_macho.cc
    test_native.cc
    test_sign.cc)
target_link_libraries(van_pack_unit_tests PRIVATE van_pack)
target_include_directories(van_pack_unit_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
if(APPLE)
    target_link_libraries(van_pack_unit_tests PRIVATE "-framework Security" "-framework CoreFoundation")
endif()
van_target_defaults(van_pack_unit_tests)

set(groups sha256 der base64 plist x509 profile macho trie probe sign cms capi native)
if(APPLE)
    list(APPEND groups seckey)
endif()
foreach(group IN LISTS groups)
    van_add_test(NAME pack-unit-${group} SUITE unit COMMAND van_pack_unit_tests ${group})
endforeach()

# an OpenSSL, not LibreSSL (macOS's /usr/bin/openssl, which has no cms): the
# first on PATH, then Homebrew's openssl@3
function(van_pack_openssl_validator result candidate)
    execute_process(COMMAND "${candidate}" version INPUT_FILE /dev/null OUTPUT_VARIABLE out ERROR_QUIET
        RESULT_VARIABLE rc TIMEOUT 20)
    if(NOT rc EQUAL 0 OR NOT out MATCHES "^OpenSSL ")
        set(${result} FALSE PARENT_SCOPE)
    endif()
endfunction()
find_program(VAN_PACK_OPENSSL openssl
    PATHS /opt/homebrew/opt/openssl@3/bin /usr/local/opt/openssl@3/bin
    VALIDATOR van_pack_openssl_validator)
set(van_pack_openssl_args "")   # no --openssl: the tests that need it skip
if(VAN_PACK_OPENSSL)
    set(van_pack_openssl_args --openssl "${VAN_PACK_OPENSSL}")
else()
    message(STATUS "pack: no OpenSSL (LibreSSL is not enough): pack-cms-openssl and pack-load-darwin-identity skip")
endif()

van_add_python_test(NAME pack-cms-openssl SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/cms_openssl.py"
    ARGS --van-pack "$<TARGET_FILE:van-pack>" ${van_pack_openssl_args}
    SKIP_RETURN_CODE 77)

if(APPLE)
    van_add_python_test(NAME pack-codesign-equal SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/codesign_equal.py"
        ARGS --van-pack "$<TARGET_FILE:van-pack>"
        SKIP_RETURN_CODE 77)
    van_add_python_test(NAME pack-load-darwin SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/load_darwin.py"
        ARGS --van-pack "$<TARGET_FILE:van-pack>" --cases adhoc
        SKIP_RETURN_CODE 77)
    van_add_python_test(NAME pack-load-darwin-identity SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/load_darwin.py"
        ARGS --van-pack "$<TARGET_FILE:van-pack>" --cases identity ${van_pack_openssl_args}
        SKIP_RETURN_CODE 77)
endif()
