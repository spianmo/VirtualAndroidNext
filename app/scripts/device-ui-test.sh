#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The guest's UI test on the connected iPhone (Tests/UI/GuestUITests.swift;
# README.md, The guest on the iPhone): builds the app (Debug: the test
# sets the guest's adb port with a launch argument, which Release builds
# ignore; signed with the team of Config/Signing.local.xcconfig, the
# guest's frameworks of scripts/build-core.sh --runtime) and its UI-test
# runner in a fresh derived-data directory, runs GuestUITests on the device
# with TEST_RUNNER_VAN_UI_GUEST=1 in its environment, HomeUITests (the
# Device tab with the image in English and Chinese) and LibraryUITests
# on the synthetic repository of images/fixtures, which it first copies
# into the app's temporary directory (tmp/uitest-repository of its data
# container: the app cannot read the runner's bundle on an iPhone;
# TEST_RUNNER_VAN_UI_REPOSITORY names it), and exports the screenshots
# they attached; --pinyin (the iPhone's current keyboard is
# Apple's Pinyin: XCUITest does not reach a keyboard extension's keys) also
# checks a composition typed on it. A run whose result bundle
# does not show GuestUITests passed (not skipped) with its screenshots and
# each HomeUITests and LibraryUITests test passed fails
# (scripts/check-ui-results.py):
#
#   app/scripts/device-ui-test.sh <output dir> [--adb-port N] [--pinyin]
#
#   <output dir>/result.xcresult   the result bundle
#   <output dir>/attachments/      the device screenshots (launcher, after the tap)
#   <output dir>/xcodebuild.log    the build and test log (device identifiers replaced)
#
# The image must be in the app's store (scripts/push-image.sh), the
# iPhone unlocked and its current keyboard one of Apple's (XCUITest types
# nothing on a keyboard extension). Installing the test build keeps the app's data. Every
# step is bounded (the test: VAN_XCODEBUILD_TIMEOUT, default 3600 s).
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/app"
timeout="$root/tools/dev/timeout"
usage="usage: $0 <output dir> [--adb-port N] [--pinyin]"
[ $# -ge 1 ] || { echo "$usage" >&2; exit 2; }
out=$1
shift
port= pinyin=0
while [ $# -gt 0 ]; do
    case "$1" in
        --adb-port) port=$2; shift 2 ;;
        --pinyin) pinyin=1; shift ;;
        *) echo "$usage" >&2; exit 2 ;;
    esac
done
if [ -n "${VAN_APP_BUILD_DIR:-}" ]; then
    mkdir -p "$VAN_APP_BUILD_DIR"
    base=$(cd "$VAN_APP_BUILD_DIR" && pwd)
    core="$base/core" derived="$base/derived"
else
    core="$root/.build/app-core" derived="$root/.build/app-derived"
fi
[ -d "$core/ios-device-frameworks/VanVM.framework" ] || { echo "device-ui-test: run scripts/build-core.sh --runtime --gfx-prefix ... first ($core)" >&2; exit 2; }
mkdir -p "$out"
out=$(cd "$out" && pwd)
rm -rf "$out/result.xcresult" "$out/attachments"
"$timeout" 120 xcodegen generate --spec "$app/project.yml" --project "$app" </dev/null >"$out/xcodegen.log" 2>&1 ||
    { cat "$out/xcodegen.log" >&2; exit 1; }
dd="$derived/device-ui-test"
rm -rf "$dd"
set -- -project "$app/VirtualAndroidNext.xcodeproj" -scheme VirtualAndroidNext -configuration Debug \
    -derivedDataPath "$dd" -allowProvisioningUpdates -resultBundlePath "$out/result.xcresult" \
    -only-testing:VirtualAndroidNextUITests/GuestUITests -only-testing:VirtualAndroidNextUITests/LibraryUITests \
    -only-testing:VirtualAndroidNextUITests/HomeUITests \
    VAN_CORE_DIR="$core"
# the library's repository where the app reads it (the app is installed:
# the image is in its store)
bid=$(sed -n 's/^[[:space:]]*VAN_BUNDLE_ID[[:space:]]*=[[:space:]]*\([^[:space:]]*\).*/\1/p' \
    "$app/Config/Signing.local.xcconfig" 2>/dev/null | tail -1)
[ -n "$bid" ] || { echo "device-ui-test: no VAN_BUNDLE_ID in app/Config/Signing.local.xcconfig" >&2; exit 2; }
"$root/tools/dev/ios-device" push --timeout 300 "$bid" "$root/images/fixtures/repository" tmp/uitest-repository \
    >"$out/push-repository.log" 2>&1 || { cat "$out/push-repository.log" >&2; exit 1; }
# TEST_RUNNER_<name> in xcodebuild's environment is <name> in the runner's
export TEST_RUNNER_VAN_UI_GUEST=1 TEST_RUNNER_VAN_UI_EXPECT_GUEST=1 TEST_RUNNER_VAN_UI_REPOSITORY=uitest-repository
[ -z "$port" ] || export TEST_RUNNER_VAN_UI_ADB_PORT="$port"
[ "$pinyin" = 0 ] || export TEST_RUNNER_VAN_UI_PINYIN=1
rc=0
"$root/tools/dev/ios-device" xcodebuild "$@" test >"$out/xcodebuild.log" 2>&1 || rc=$?
grep -E "Test Case|error:|Executed|Test skipped" "$out/xcodebuild.log" | sed -E 's/[A-Z0-9]{10}\./<team>./g' || true
if [ -d "$out/result.xcresult" ]; then
    mkdir -p "$out/attachments"
    "$timeout" 300 xcrun xcresulttool export attachments --path "$out/result.xcresult" \
        --output-path "$out/attachments" </dev/null >/dev/null 2>&1 || echo "device-ui-test: no attachments exported" >&2
fi
# xcodebuild counts a skipped test as passed
if [ "$rc" = 0 ]; then
    guest_test='GuestUITests/testBootShowsTheLauncherAndATapOpensPhone()'
    set -- --passed "$guest_test"
    for t in testAndroid17IsPreselectedAndTheLicenceIsShownBeforeDownload testRestrictedLicenceCarriesAWarning; do
        set -- "$@" --passed "LibraryUITests/$t()"
    done
    for t in testWithoutAnImageStartIsDisabled testDeviceTab; do
        set -- "$@" --passed "HomeUITests/$t()"
    done
    for a in launcher "opened again" "after the tap on Phone" "typed into the dialer's search" \
        "back from the background"; do
        set -- "$@" --attached "$guest_test=$a"
    done
    [ "$pinyin" = 0 ] || set -- "$@" --attached "$guest_test=composing" \
        --attached "$guest_test=composition committed" --not-noted "$guest_test=no composition checked"
    "$timeout" 600 python3 -I -B "$app/scripts/check-ui-results.py" --result "$out/result.xcresult" "$@" \
        </dev/null || rc=1
fi
echo "device-ui-test: exit $rc ($out)"
exit "$rc"
