#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The app's build and test entry point (macOS with Xcode and xcodegen):
#
#   1. scripts/build-core.sh       VanImages.xcframework (CMake presets)
#   2. xcodegen generate           VirtualAndroidNext.xcodeproj
#   3. model tests on macOS        scheme VirtualAndroidNextMacTests
#   4. app builds                  iOS Simulator (app, unit and UI test
#                                  bundles) and iOS device (unsigned)
#   5. Simulator tests             scheme VirtualAndroidNext: unit tests and
#                                  UI tests on an iPhone Simulator
#
# Options: --no-simulator runs steps 1-4, --simulator-only steps 1, 2 and 5.
# The Simulator is VAN_SIMULATOR (a UDID or a device name), else the first
# available iPhone. Build trees and logs go below VAN_APP_BUILD_DIR (core/,
# derived/) when it is set, else to .build/app-core and .build/app-derived.
# The UI tests expect the guest's frameworks when the core has them for the
# Simulator (build-core.sh --runtime --gfx-prefix-simulator, run before);
# with them and VAN_UI_GUEST_IMAGE (an installed image directory, as
# vanimg install makes it) step 5 also boots the guest (GuestUITests): the
# Simulator booted, the app installed, the image cloned into its store,
# the guest's adb forward on 127.0.0.1:VAN_UI_ADB_PORT (default 15571) of
# the Mac. The result bundle and its attachments (screenshots) go to
# <derived>/logs/simulator-tests.xcresult and simulator-attachments/.
# Exit status: 0 all steps passed, 1 a step failed, 2 no iPhone Simulator is
# available for step 5.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/app"
if [ -n "${VAN_APP_BUILD_DIR:-}" ]; then
    mkdir -p "$VAN_APP_BUILD_DIR"
    VAN_APP_BUILD_DIR=$(cd "$VAN_APP_BUILD_DIR" && pwd)
    export VAN_APP_BUILD_DIR
    core="$VAN_APP_BUILD_DIR/core"
    derived="$VAN_APP_BUILD_DIR/derived"
else
    core="$root/.build/app-core"
    derived="$root/.build/app-derived"
fi
logs="$derived/logs"
timeout="$root/tools/dev/timeout"
with_builds=1
with_simulator=1
for arg in "$@"; do
    case "$arg" in
        --no-simulator) with_simulator=0 ;;
        --simulator-only) with_builds=0 ;;
        *) echo "usage: $0 [--no-simulator | --simulator-only]" >&2; exit 1 ;;
    esac
done
if [ "$with_builds" = 0 ] && [ "$with_simulator" = 0 ]; then
    echo "$0: --no-simulator and --simulator-only exclude each other" >&2
    exit 1
fi
mkdir -p "$logs"

# run <name> <seconds> <command...>: the output goes to <logs>/<name>.log.
run() {
    local name=$1 limit=$2
    shift 2
    echo "== $name"
    if ! "$timeout" "$limit" "$@" </dev/null >"$logs/$name.log" 2>&1; then
        tail -n 60 "$logs/$name.log" >&2
        echo "FAILED: $name (log: $logs/$name.log)" >&2
        exit 1
    fi
    # Warnings fail the build (Swift and C warnings are errors; this catches
    # the rest, e.g. linker warnings).
    if grep -E "^(ld: )?warning: |: warning: " "$logs/$name.log" | grep -v "appintentsmetadataprocessor" >&2; then
        echo "FAILED: $name has warnings (log: $logs/$name.log)" >&2
        exit 1
    fi
    grep -E "Executed [0-9]+ tests?|\*\* (BUILD|TEST) " "$logs/$name.log" | tail -n 3 || true
}

"$app/scripts/build-core.sh"
run xcodegen 120 xcodegen generate --spec "$app/project.yml" --project "$app"

# The generated project does not depend on the build directory; every
# xcodebuild names the native libraries of this run.
project="$app/VirtualAndroidNext.xcodeproj"
if [ "$with_builds" = 1 ]; then
    run model-tests-macos 1200 xcodebuild -project "$project" -scheme VirtualAndroidNextMacTests \
        -destination "platform=macOS,arch=arm64" -derivedDataPath "$derived/mac" VAN_CORE_DIR="$core" test
    run build-simulator 1800 xcodebuild -project "$project" -sdk iphonesimulator -configuration Debug \
        -target VirtualAndroidNext -target VirtualAndroidNextTests -target VirtualAndroidNextUITests \
        SYMROOT="$derived/sym" OBJROOT="$derived/obj" VAN_CORE_DIR="$core" build
    run build-device 1800 xcodebuild -project "$project" -sdk iphoneos -configuration Release \
        -target VirtualAndroidNext SYMROOT="$derived/sym" OBJROOT="$derived/obj" VAN_CORE_DIR="$core" \
        CODE_SIGNING_ALLOWED=NO build
fi

if [ "$with_simulator" = 0 ]; then
    echo "== Simulator tests not run (--no-simulator)"
    exit 0
fi

# The Simulator's UDID: VAN_SIMULATOR (a UDID or a name), else the first
# available iPhone of the newest iOS runtime
simulator=$("$timeout" 120 xcrun simctl list devices available --json </dev/null | python3 -I -c '
import json, sys
want = sys.argv[1]
devices = json.load(sys.stdin)["devices"]
for runtime in sorted(devices, reverse=True):
    if "iOS" not in runtime:
        continue
    for d in devices[runtime]:
        if not d.get("isAvailable"):
            continue
        if want in (d["udid"], d["name"]) or (not want and d["name"].startswith("iPhone")):
            print(d["udid"])
            sys.exit(0)
' "${VAN_SIMULATOR:-}")
if [ -z "$simulator" ]; then
    echo "No iPhone Simulator is available${VAN_SIMULATOR:+ named $VAN_SIMULATOR}. Install the iOS platform" >&2
    echo "(Xcode > Settings > Components, or 'xcodebuild -downloadPlatform iOS', several GB) and run again," >&2
    echo "or pass --no-simulator." >&2
    exit 2
fi
destination="platform=iOS Simulator,id=$simulator"
# what the UI tests expect of the Device tab (LibraryUITests)
guest=0
[ ! -d "$core/ios-simulator-frameworks/VanVM.framework" ] || guest=1
export TEST_RUNNER_VAN_UI_EXPECT_GUEST=$guest
run simulator-build 2400 xcodebuild -project "$project" -scheme VirtualAndroidNext \
    -destination "$destination" -derivedDataPath "$derived/sim" VAN_CORE_DIR="$core" build-for-testing

image=${VAN_UI_GUEST_IMAGE:-}
if [ -n "$image" ]; then
    [ "$guest" = 1 ] || {
        echo "$0: VAN_UI_GUEST_IMAGE needs the Simulator's guest in the core" >&2
        echo "(scripts/build-core.sh --runtime --kernel <ELF> --gfx-prefix-simulator <prefix>)" >&2
        exit 1
    }
    [ -f "$image/manifest.json" ] || { echo "$0: $image is not an installed image" >&2; exit 1; }
    image=$(cd "$image" && pwd)
    # the Simulator booted (an error when it runs already), the app
    # installed (its data is kept), the image in the app's store
    "$timeout" 300 xcrun simctl boot "$simulator" </dev/null >/dev/null 2>&1 || true
    run simulator-boot 600 xcrun simctl bootstatus "$simulator" -b
    app_bundle="$derived/sim/Build/Products/Debug-iphonesimulator/VirtualAndroidNext.app"
    run simulator-install 600 xcrun simctl install "$simulator" "$app_bundle"
    bundle_id=$(/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$app_bundle/Info.plist")
    data=$("$timeout" 60 xcrun simctl get_app_container "$simulator" "$bundle_id" data </dev/null)
    store="$data/Library/Application Support/VirtualAndroidNext/images"
    name=$(basename "$image")
    if [ ! -f "$store/$name/manifest.json" ]; then
        echo "== image $name into the app's store"
        mkdir -p "$store"
        rm -rf "${store:?}/$name.partial"
        # a clone where the volume has them (APFS), else a copy
        cp -cR "$image" "$store/$name.partial" 2>/dev/null || {
            rm -rf "${store:?}/$name.partial"
            cp -R "$image" "$store/$name.partial"
        }
        mv "$store/$name.partial" "$store/$name"
    fi
    export TEST_RUNNER_VAN_UI_GUEST=1 TEST_RUNNER_VAN_UI_ADB_PORT=${VAN_UI_ADB_PORT:-15571}
else
    echo "== GuestUITests skipped (no VAN_UI_GUEST_IMAGE)"
fi
result="$logs/simulator-tests.xcresult"
rm -rf "${result:?}" "${logs:?}/simulator-attachments"
rc=0
(run simulator-tests 3600 xcodebuild -project "$project" -scheme VirtualAndroidNext \
    -destination "$destination" -derivedDataPath "$derived/sim" -resultBundlePath "$result" \
    VAN_CORE_DIR="$core" test-without-building) || rc=$?
if [ -d "$result" ]; then
    mkdir -p "$logs/simulator-attachments"
    "$timeout" 300 xcrun xcresulttool export attachments --path "$result" \
        --output-path "$logs/simulator-attachments" </dev/null >/dev/null 2>&1 ||
        echo "test.sh: no attachments exported" >&2
fi
[ "$rc" = 0 ] || exit "$rc"
echo "== all app checks passed"
