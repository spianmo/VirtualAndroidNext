# SPDX-License-Identifier: GPL-2.0-or-later
#
# The app is built by Xcode through scripts/test.sh, not by CMake; this file
# only registers those checks with CTest, on macOS hosts with xcodebuild and
# xcodegen. Both tests share one build directory below this binary dir and
# never run at the same time.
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
# platform of Xcode is not installed.
van_add_test(NAME app-simulator-tests SUITE integration
    COMMAND "${van_app_test}" --simulator-only
    TIMEOUT 3600
    ENVIRONMENT "VAN_APP_BUILD_DIR=${van_app_build}"
    REQUIRES "${VAN_XCODEBUILD}" "${VAN_XCODEGEN}"
    RESOURCE_LOCK van-app-build
    SKIP_RETURN_CODE 2)
