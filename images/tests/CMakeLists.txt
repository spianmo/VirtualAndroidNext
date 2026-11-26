# SPDX-License-Identifier: GPL-2.0-or-later
#
# images tests.
#   unit         van_images_unit_tests, one test per group
#   tooling      profile validation, vanimg smoke test on the fixtures
#   integration  live catalog (Google's repository or a mirror); e2fsck/debugfs checks of the
#                ext4 writer; install + prepare of real images
#                (VAN_IMAGES_SAMPLES)

set(fixtures "${CMAKE_CURRENT_SOURCE_DIR}/../fixtures")
set(profiles "${CMAKE_CURRENT_SOURCE_DIR}/../profiles")

add_executable(van_images_unit_tests
    check_main.cpp
    testutil.cpp
    test_basics.cpp
    test_capi.cpp
    test_catalog.cpp
    test_install_prepare.cpp
    test_snapshot.cpp
    test_userdata.cpp
    test_zip_ext4.cpp)
target_link_libraries(van_images_unit_tests PRIVATE van_images van_images_zlib)
target_include_directories(van_images_unit_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
van_target_defaults(van_images_unit_tests)

foreach(group hash xml json props versions cpio bootconfig catalog profiles zip ext4
        install prepare store snapshot capi userdata)
    van_add_test(NAME images-unit-${group} SUITE unit
        COMMAND van_images_unit_tests --fixtures "${fixtures}" --profiles "${profiles}" ${group})
endforeach()

van_add_python_test(NAME images-profiles SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/check_profiles.py"
    ARGS --profiles "${profiles}" --vanimg "$<TARGET_FILE:vanimg>")
van_add_python_test(NAME images-cli-smoke SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tooling/cli_smoke.py"
    ARGS --vanimg "$<TARGET_FILE:vanimg>" --fixtures "${fixtures}" --profiles "${profiles}")

# The live catalog from Google's repository, or from a mirror with the same
# layout (-DVAN_IMAGES_MIRROR_URL=<base>, e.g. in CMakeUserPresets.json); the
# script exits 77 (skipped) when the repository is not reachable.
set(VAN_IMAGES_MIRROR_URL "" CACHE STRING
    "Repository mirror for the live catalog and real-image tests (empty: Google's repository)")
set(mirror_args)
if(VAN_IMAGES_MIRROR_URL)
    set(mirror_args --mirror "${VAN_IMAGES_MIRROR_URL}")
endif()
van_add_python_test(NAME images-live-catalog SUITE integration TIMEOUT 900
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/integration/live_catalog.py"
    ARGS --vanimg "$<TARGET_FILE:vanimg>" --profiles "${profiles}" ${mirror_args}
    SKIP_RETURN_CODE 77)

# ext4 writer against e2fsprogs (Linux build server; Homebrew on macOS).
find_program(VAN_E2FSCK e2fsck PATHS /usr/sbin /sbin /opt/homebrew/opt/e2fsprogs/sbin
    /usr/local/opt/e2fsprogs/sbin)
find_program(VAN_DEBUGFS debugfs PATHS /usr/sbin /sbin /opt/homebrew/opt/e2fsprogs/sbin
    /usr/local/opt/e2fsprogs/sbin)
find_program(VAN_MKE2FS mke2fs PATHS /usr/sbin /sbin /opt/homebrew/opt/e2fsprogs/sbin
    /usr/local/opt/e2fsprogs/sbin)
if(VAN_E2FSCK AND VAN_DEBUGFS AND VAN_MKE2FS)
    van_add_python_test(NAME images-ext4-e2fsprogs SUITE integration TIMEOUT 1200
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/integration/ext4_e2fsprogs.py"
        ARGS --vanimg "$<TARGET_FILE:vanimg>" --e2fsck "${VAN_E2FSCK}"
             --debugfs "${VAN_DEBUGFS}" --mke2fs "${VAN_MKE2FS}"
        REQUIRES "${VAN_E2FSCK}" "${VAN_DEBUGFS}" "${VAN_MKE2FS}")
else()
    message(STATUS "images: e2fsprogs not found; images-ext4-e2fsprogs is not registered")
endif()

# Real images: directories that hold SDK zips or unpacked <api>-default/
# trees, e.g. -DVAN_IMAGES_SAMPLES="<workdir>/images;<workdir>/dl".
set(VAN_IMAGES_SAMPLES "" CACHE STRING "Directories with stock image zips or unpacked images")
if(VAN_IMAGES_SAMPLES)
    set(sample_args)
    foreach(d IN LISTS VAN_IMAGES_SAMPLES)
        list(APPEND sample_args --samples "${d}")
    endforeach()
    set(e2fsck_arg)
    if(VAN_E2FSCK)
        set(e2fsck_arg --e2fsck "${VAN_E2FSCK}")
    endif()
    # Linux's tools/bootconfig (cc tools/bootconfig/main.c lib/bootconfig.c
    # -Itools/bootconfig/include), an independent parser of the trailer.
    set(VAN_BOOTCONFIG_TOOL "" CACHE FILEPATH "The kernel's bootconfig tool (optional)")
    if(VAN_BOOTCONFIG_TOOL)
        list(APPEND e2fsck_arg --bootconfig-tool "${VAN_BOOTCONFIG_TOOL}")
    endif()
    van_add_python_test(NAME images-real-install-prepare SUITE integration TIMEOUT 7200
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/integration/real_images.py"
        ARGS --vanimg "$<TARGET_FILE:vanimg>" --profiles "${profiles}" ${sample_args} ${e2fsck_arg}
             ${mirror_args}
        REQUIRES ${VAN_IMAGES_SAMPLES})
endif()
