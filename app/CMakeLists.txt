# SPDX-License-Identifier: GPL-2.0-or-later
#
# The app is built by Xcode through scripts/test.sh and scripts/
# build-viewer.sh, not by CMake; this file only registers those checks with
# CTest, the Xcode ones on macOS hosts with xcodebuild and xcodegen. They
# share one build directory below this binary dir and never run at the same
# time.

# The app's list of the stock layout's keys is the virtio keyboard's
van_add_python_test(NAME app-key-table SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-key-table.py"
    ARGS --source "${PROJECT_SOURCE_DIR}")

# The notices of the device build's embedded binaries (scripts/notices.py)
van_add_python_test(NAME app-notices SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Scripts/test_notices.py"
    ARGS --source "${PROJECT_SOURCE_DIR}")

# The UI tests' result bundle beyond xcodebuild's exit status
# (scripts/check-ui-results.py: a skipped guest test fails)
van_add_python_test(NAME app-ui-results SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Scripts/test_ui_results.py"
    ARGS --source "${PROJECT_SOURCE_DIR}")

# The app's String Catalogs and Swift literals (scripts/check-localization.py)
van_add_python_test(NAME app-localization SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/Tests/Scripts/test_localization.py"
    ARGS --source "${PROJECT_SOURCE_DIR}"
    TIMEOUT 300)

if(NOT CMAKE_HOST_APPLE)
    return()
endif()

find_program(VAN_XCODEBUILD xcodebuild)
find_program(VAN_XCODEGEN xcodegen)
set(van_app_build "${CMAKE_CURRENT_BINARY_DIR}/xcode")
set(van_app_test "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test.sh")

# Native libraries, model tests on macOS, Simulator and device builds.
van_add_test(NAME app-build-and-model-tests SUITE integration
    COMMAND "${van_app_test}" --no-simulator
    TIMEOUT 3600
    ENVIRONMENT "VAN_APP_BUILD_DIR=${van_app_build}"
    REQUIRES "${VAN_XCODEBUILD}" "${VAN_XCODEGEN}"
    RESOURCE_LOCK van-app-build)
# Unit and UI tests on an iPhone Simulator; skipped (exit 2) when the iOS
# platform of Xcode is not installed. Without the guest (its core is built
# without --runtime) and on the first available iPhone, whatever the
# caller's environment names.
van_add_test(NAME app-simulator-tests SUITE integration
    COMMAND "${van_app_test}" --simulator-only
    TIMEOUT 3600
    ENVIRONMENT "VAN_APP_BUILD_DIR=${van_app_build}" "VAN_UI_GUEST_IMAGE=" "VAN_SIMULATOR="
    REQUIRES "${VAN_XCODEBUILD}" "${VAN_XCODEGEN}"
    RESOURCE_LOCK van-app-build
    SKIP_RETURN_CODE 2)
# The macOS viewer, from this build's in-process guest, kernel package and
# renderer (scripts/build-viewer.sh; build van_vm, van_kernel_package and
# van_gfx first)
if(TARGET van_vm AND TARGET van_kernel_package AND TARGET van_gfx)
    van_add_test(NAME app-viewer-build SUITE integration
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/build-viewer.sh" --build "${CMAKE_BINARY_DIR}"
        TIMEOUT 3600
        ENVIRONMENT "VAN_APP_BUILD_DIR=${van_app_build}"
        REQUIRES "${VAN_XCODEBUILD}" "${VAN_XCODEGEN}"
        RESOURCE_LOCK van-app-build)
endif()
