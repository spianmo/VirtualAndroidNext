#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Android paused in the background on the connected iPhone (README.md, The
# guest on the iPhone, Background): builds the app (Debug, signed with the
# team of Config/Signing.local.xcconfig, the guest's frameworks of
# scripts/build-core.sh --runtime) and its UI-test runner for
# GuestPauseDeviceUITests alone in a fresh derived-data directory, runs it
# on the device with TEST_RUNNER_VAN_UI_PAUSE=1 (the app boots the Device
# tab's image with -VANAutoStart, the home button, VAN_UI_PAUSE_SECONDS in
# the background, default 60, back), then copies the app's session.log of
# that image and checks its lines: the app in the background, Android
# paused within 3.5 s of it, the process's CPU time over the pause in the
# background below 1% of a core, resumed on the return, no failure; it
# prints the busiest threads in the background (the resume's log line):
#
#   app/scripts/device-pause-test.sh <output dir> [--image <image directory name>]
#       [--build-only | --prebuilt]
#
#   <output dir>/result.xcresult   the result bundle
#   <output dir>/session.log       the app's session log after the test
#   <output dir>/xcodebuild.log    the build and test log (device identifiers replaced)
#
# The image (default android-37.0_default_arm64-v8a-r6) must be in the
# app's store and its device on the Device tab; the iPhone unlocked.
# Installing the test build keeps the app's data. Every step is bounded.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/app"
timeout="$root/tools/dev/timeout"
usage="usage: $0 <output dir> [--image <name>] [--build-only | --prebuilt]"
[ $# -ge 1 ] || { echo "$usage" >&2; exit 2; }
out=$1
shift
image=android-37.0_default_arm64-v8a-r6 phase=all
while [ $# -gt 0 ]; do
    case "$1" in
        --image) image=$2; shift 2 ;;
        --build-only) phase=build; shift ;;
        --prebuilt) phase=run; shift ;;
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
mkdir -p "$out"
out=$(cd "$out" && pwd)
rm -rf "$out/result.xcresult" "$out/session.log"
"$timeout" 120 xcodegen generate --spec "$app/project.yml" --project "$app" </dev/null >"$out/xcodegen.log" 2>&1 ||
    { cat "$out/xcodegen.log" >&2; exit 1; }
dd="$derived/device-pause-test"
[ "$phase" = run ] || rm -rf "$dd"
set -- -project "$app/VirtualAndroidNext.xcodeproj" -scheme VirtualAndroidNext -configuration Debug \
    -derivedDataPath "$dd" -allowProvisioningUpdates -resultBundlePath "$out/result.xcresult" \
    -only-testing:VirtualAndroidNextUITests/GuestPauseDeviceUITests VAN_CORE_DIR="$core"
if [ "$phase" = build ]; then
    rc=0
    "$timeout" 3600 xcodebuild "$@" -destination 'generic/platform=iOS' build-for-testing </dev/null \
        >"$out/xcodebuild-build.log" 2>&1 || rc=$?
    grep -E "error:|\*\* .*BUILD" "$out/xcodebuild-build.log" | sed -E 's/[A-Z0-9]{10}\./<team>./g' || true
    echo "device-pause-test: built for testing, exit $rc ($dd)"
    exit "$rc"
fi
action=test
if [ "$phase" = run ]; then
    ls "$dd"/Build/Products/*.xctestrun >/dev/null 2>&1 ||
        { echo "device-pause-test: no build for testing in $dd (run with --build-only first)" >&2; exit 2; }
    action=test-without-building
fi
bid=$(sed -n 's/^[[:space:]]*VAN_BUNDLE_ID[[:space:]]*=[[:space:]]*\([^[:space:]]*\).*/\1/p' \
    "$app/Config/Signing.local.xcconfig" 2>/dev/null | tail -1)
[ -n "$bid" ] || { echo "device-pause-test: no VAN_BUNDLE_ID in app/Config/Signing.local.xcconfig" >&2; exit 2; }
export TEST_RUNNER_VAN_UI_PAUSE=1
rc=0
VAN_XCODEBUILD_TIMEOUT=${VAN_XCODEBUILD_TIMEOUT:-1200} \
    "$root/tools/dev/ios-device" xcodebuild "$@" "$action" >"$out/xcodebuild.log" 2>&1 || rc=$?
grep -E "Test Case|error:|Executed|Test skipped|^PAUSE " "$out/xcodebuild.log" | sed -E 's/[A-Z0-9]{10}\./<team>./g' || true
"$root/tools/dev/ios-device" pull "$bid" "Documents/logs/$image/session.log" "$out" >"$out/pull.log" 2>&1 ||
    { cat "$out/pull.log" >&2; echo "device-pause-test: no session.log" >&2; exit 1; }
# the session log's pause and resume
"$timeout" 60 python3 -I -B - "$out/session.log" <<'EOF' || rc=1
import re, sys
from datetime import datetime
lines = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(line):
    return datetime.fromisoformat(line.split(" ", 1)[0])
bg = [l for l in lines if l.split(" ", 1)[-1] == "app background"]
paused = [l for l in lines if " pause: Android paused after " in l]
resumed = [l for l in lines if " resume: Android resumed in " in l]
busy = [l for l in lines if " resume: the busiest threads in the background: " in l]
bad = [l for l in lines if " pause: Android runs on" in l or "failed:" in l]
for l in bg[-1:] + paused[-1:] + resumed[-1:] + busy[-1:] + bad:
    print("device-pause-test: " + l)
ok = True
if not bg or not paused or not resumed:
    print("device-pause-test: no background, pause and resume in the session log"); ok = False
else:
    after = (at(paused[-1]) - at(bg[-1])).total_seconds()
    print(f"device-pause-test: paused {after:.1f} s after the app went to the background")
    if after > 3.5 or after < 0:
        ok = False
    m = re.search(r"over the pause ([0-9.]+) s \(([0-9.]+)% of a core\)", resumed[-1])
    if not m or float(m.group(2)) >= 1.0:
        print("device-pause-test: the process's CPU time over the pause is not below 1% of a core"); ok = False
if bad:
    ok = False
sys.exit(0 if ok else 1)
EOF
echo "device-pause-test: exit $rc ($out)"
exit "$rc"
