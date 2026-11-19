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

simulator=${VAN_SIMULATOR:-}
if [ -z "$simulator" ]; then
    simulator=$("$timeout" 120 xcrun simctl list devices available --json </dev/null | python3 -I -c '
import json, sys
devices = json.load(sys.stdin)["devices"]
for runtime in sorted(devices, reverse=True):
    if "iOS" not in runtime:
        continue
    for d in devices[runtime]:
        if d.get("isAvailable") and d["name"].startswith("iPhone"):
            print(d["udid"])
            sys.exit(0)
')
fi
if [ -z "$simulator" ]; then
    echo "No iPhone Simulator is available. Install the iOS platform (Xcode > Settings > Components," >&2
    echo "or 'xcodebuild -downloadPlatform iOS', several GB) and run again, or pass --no-simulator." >&2
    exit 2
fi
case "$simulator" in
    *-*-*-*-*) destination="platform=iOS Simulator,id=$simulator" ;;
    *) destination="platform=iOS Simulator,name=$simulator" ;;
esac
run simulator-tests 2400 xcodebuild -project "$project" -scheme VirtualAndroidNext \
    -destination "$destination" -derivedDataPath "$derived/sim" VAN_CORE_DIR="$core" test
echo "== all app checks passed"
