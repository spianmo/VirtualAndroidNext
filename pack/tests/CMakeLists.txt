# SPDX-License-Identifier: GPL-2.0-or-later
#
# pack tests.
#   unit     van_pack_unit_tests, one test per group (Linux and Darwin; the
#            seckey group, Security.framework, on Darwin)
#   tooling  pack-cms-openssl: the CMS of an identity signature verified by
#            openssl cms -verify, with a throwaway CA and leaf made at test
#            time (skipped without an openssl that has cms);
#            pack-codesign-equal (Darwin): ad hoc signatures equal byte for
#            byte to codesign -s -'s for the same unsigned dylibs;
#            pack-load-darwin (Darwin): codesign -dvvv/-v and dlopen in a test
#            process of ad hoc and test-identity signed probe dylibs

add_executable(van_pack_unit_tests
    check_main.cc
    testutil.cc
    test_basics.cc
    test_cert.cc
    test_macho.cc
    test_sign.cc)
target_link_libraries(van_pack_unit_tests PRIVATE van_pack)
target_include_directories(van_pack_unit_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
if(APPLE)
    target_link_libraries(van_pack_unit_tests PRIVATE "-framework Security" "-framework CoreFoundation")
endif()
van_target_defaults(van_pack_unit_tests)

set(groups sha256 der base64 plist x509 profile macho trie probe sign cms capi)
if(APPLE)
    list(APPEND groups seckey)
endif()
foreach(group IN LISTS groups)
    van_add_test(NAME pack-unit-${group} SUITE unit COMMAND van_pack_unit_tests ${group})
endforeach()

find_program(VAN_PACK_OPENSSL openssl)
if(VAN_PACK_OPENSSL)
    van_add_python_test(NAME pack-cms-openssl SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/cms_openssl.py"
        ARGS --van-pack "$<TARGET_FILE:van-pack>" --openssl "${VAN_PACK_OPENSSL}"
        SKIP_RETURN_CODE 77)
else()
    message(STATUS "pack-cms-openssl: skipped, no openssl")
endif()

if(APPLE)
    van_add_python_test(NAME pack-codesign-equal SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/codesign_equal.py"
        ARGS --van-pack "$<TARGET_FILE:van-pack>"
        SKIP_RETURN_CODE 77)
    van_add_python_test(NAME pack-load-darwin SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/load_darwin.py"
        ARGS --van-pack "$<TARGET_FILE:van-pack>" --openssl "${VAN_PACK_OPENSSL}"
        SKIP_RETURN_CODE 77)
endif()
