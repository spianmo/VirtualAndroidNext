#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The app's build and test entry point (macOS with Xcode and xcodegen):
#
#   1. scripts/build-core.sh       VanImages.xcframework (CMake presets)
#   2. xcodegen generate           VirtualAndroidNext.xcodeproj
#   3. model tests on macOS        scheme VirtualAndroidNextMacTests
#   4. app builds                  iOS Simulator (app, unit and UI test
#                                  bundles) and iOS device (unsigned); the
#                                  keys the compiler extracted from the
#                                  Simulator build are in the String Catalog
#                                  (scripts/check-localization.py)
#   5. Simulator tests             scheme VirtualAndroidNext: unit tests and
#                                  UI tests on an iPhone Simulator
#
# Options: --no-simulator runs steps 1-4, --simulator-only steps 1, 2 and 5.
# The Simulator is VAN_SIMULATOR (a UDID or a device name); else, for the
# guest's tests, one of their own named "VirtualAndroidNext guest" (created
# at the first run, of the device type and runtime of the first available
# iPhone of the newest iOS runtime); else that first iPhone. Build trees
# and logs go below VAN_APP_BUILD_DIR (core/, derived/) when it is set,
# else to .build/app-core and .build/app-derived. The UI tests expect the
# guest's frameworks when the core has them for the Simulator
# (build-core.sh --runtime --gfx-prefix-simulator, run before); with them
# and VAN_UI_GUEST_IMAGE (an installed image directory, as vanimg install
# makes it) step 5 also boots the guest (GuestUITests, GuestBridgesUITests,
# GuestFilesUITests, GuestKeyboardUITests):
# the Simulator booted, its keyboards set for the composition (Pinyin first
# and current, English, emoji; QuickPath's introduction marked as shown,
# which would cover the keys; the Simulator booted again when they
# changed), the app installed, its location, microphone and motion
# permissions granted (simctl privacy; the Simulator's camera is the app's
# synthetic one, which needs none), the Simulator's location set to
# 51.477928, -0.001545 (simctl location; cleared at the end), the image
# cloned into its store, the guest's adb forward on
# 127.0.0.1:VAN_UI_ADB_PORT (default 15571) of the Mac; the result bundle
# must then show each of them passed (not skipped) with their screenshots
# and the compositions checked, and HomeUITests' two tests passed (the
# Device tab in English and Chinese, without the image and with it)
# (scripts/check-ui-results.py), and the guest's own Simulator is shut
# down at the end when this run booted it. Step 5 runs while this user's
# other runs of it wait (an flock(2) on
# $TMPDIR/VirtualAndroidNext-simulator.lock, up to VAN_SIMULATOR_LOCK_WAIT
# seconds, default 3600). The result bundle and its attachments
# (screenshots) go to <derived>/logs/simulator-tests.xcresult and
# simulator-attachments/.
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
    # the Simulator build's keys alone (the device build's, of an earlier
    # run, would hide a stale entry)
    run localization 300 python3 -I -B "$app/scripts/check-localization.py" --source "$root" \
        --stringsdata "$derived/obj/VirtualAndroidNext.build/Debug-iphonesimulator"
    run build-device 1800 xcodebuild -project "$project" -sdk iphoneos -configuration Release \
        -target VirtualAndroidNext SYMROOT="$derived/sym" OBJROOT="$derived/obj" VAN_CORE_DIR="$core" \
        CODE_SIGNING_ALLOWED=NO build
fi

if [ "$with_simulator" = 0 ]; then
    echo "== Simulator tests not run (--no-simulator)"
    exit 0
fi

# One Simulator step at a time for this user: checkouts and sessions share
# the guest's Simulator, which a run shuts down, installs into and tests
# on. A helper process holds the lock while this script runs (it ends with
# it); the wait is bounded.
lock_file="${TMPDIR:-/tmp}/VirtualAndroidNext-simulator.lock"
lock_state="$logs/simulator-lock.state"
rm -f "$lock_state"
python3 -I -c '
import fcntl, os, sys, time
path, wait, parent, state = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
def say(text):
    with open(state + ".tmp", "w") as out:
        out.write(text + "\n")
    os.replace(state + ".tmp", state)
f = open(path, "a+")
deadline = time.monotonic() + wait
while True:
    try:
        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        break
    except BlockingIOError:
        if time.monotonic() >= deadline or os.getppid() != parent:
            f.seek(0)
            say("busy " + (f.read().strip() or "a run"))
            sys.exit(1)
        time.sleep(2)
f.seek(0)
f.truncate()
f.write("pid %d\n" % parent)
f.flush()
say("locked")
while os.getppid() == parent:
    time.sleep(1)
' "$lock_file" "${VAN_SIMULATOR_LOCK_WAIT:-3600}" "$$" "$lock_state" </dev/null >/dev/null 2>&1 &
lock_pid=$!
trap 'kill "$lock_pid" 2>/dev/null || true' EXIT
waited=0
while :; do
    if [ -f "$lock_state" ]; then
        read -r lock_what lock_rest <"$lock_state"
        [ "$lock_what" = locked ] && break
        echo "$0: the Simulator step of another run ($lock_rest) still holds $lock_file" >&2
        exit 1
    fi
    kill -0 "$lock_pid" 2>/dev/null || { echo "$0: the Simulator lock failed ($lock_file)" >&2; exit 1; }
    [ "$waited" != 5 ] || echo "== waiting for another run's Simulator step ($lock_file)"
    sleep 1
    waited=$((waited + 1))
done

# The Simulator's UDID: VAN_SIMULATOR (a UDID or a name); else the guest's
# tests' own Simulator, created when it is missing; else the first
# available iPhone of the newest iOS runtime
image=${VAN_UI_GUEST_IMAGE:-}
location_set=0
guest_simulator="VirtualAndroidNext guest"
want=${VAN_SIMULATOR:-}
create=0
if [ -z "$want" ] && [ -n "$image" ]; then
    want=$guest_simulator
    create=1
fi
# prints the UDID, or "create <device type> <runtime>" of the first iPhone
pick=$("$timeout" 120 xcrun simctl list devices available --json </dev/null | python3 -I -c '
import json, sys
want, create = sys.argv[1], sys.argv[2] == "1"
devices = json.load(sys.stdin)["devices"]
runtimes = [r for r in sorted(devices, reverse=True) if "iOS" in r]
def first(match):
    for runtime in runtimes:
        for d in devices[runtime]:
            if d.get("isAvailable") and match(d):
                return runtime, d
    return None
found = first(lambda d: want in (d["udid"], d["name"])) if want else None
if found:
    print(found[1]["udid"])
elif not want or create:
    iphone = first(lambda d: d["name"].startswith("iPhone"))
    if iphone:
        print(("create %s %s" % (iphone[1]["deviceTypeIdentifier"], iphone[0])) if create else iphone[1]["udid"])
' "$want" "$create")
simulator=$pick
own=$create
if [ "${pick%% *}" = create ]; then
    read -r _ device_type runtime <<<"$pick"
    echo "== Simulator \"$guest_simulator\" created ($device_type, $runtime)"
    simulator=$("$timeout" 300 xcrun simctl create "$guest_simulator" "$device_type" "$runtime" </dev/null)
fi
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

if [ -n "$image" ]; then
    [ "$guest" = 1 ] || {
        echo "$0: VAN_UI_GUEST_IMAGE needs the Simulator's guest in the core" >&2
        echo "(scripts/build-core.sh --runtime --kernel <ELF> --gfx-prefix-simulator <prefix>)" >&2
        exit 1
    }
    [ -f "$image/manifest.json" ] || { echo "$0: $image is not an installed image" >&2; exit 1; }
    image=$(cd "$image" && pwd)
    # the Simulator booted (an error when it runs already), the app
    # installed (its data is kept), the image in the app's store; the
    # guest's own Simulator shut down at the end when this run booted it
    if [ "$own" = 1 ] && "$timeout" 120 xcrun simctl list devices booted </dev/null | grep -F "($simulator)" >/dev/null; then
        own=0
    fi
    "$timeout" 300 xcrun simctl boot "$simulator" </dev/null >/dev/null 2>&1 || true
    run simulator-boot 600 xcrun simctl bootstatus "$simulator" -b
    # the keyboards of the composition test (GuestUITests): Pinyin first
    # and current, QuickPath's introduction shown; set once, then the
    # Simulator booted again for them
    pinyin='zh_Hans-Pinyin@sw=Pinyin-Simplified'
    sim_defaults() { "$timeout" 60 xcrun simctl spawn "$simulator" defaults "$@" </dev/null; }
    keyboards_set() {
        sim_defaults read com.apple.keyboard.preferences KeyboardsCurrentAndNext 2>/dev/null |
            sed -n 2p | grep -F "$pinyin;" >/dev/null &&
            [ "$(sim_defaults read com.apple.keyboard.preferences DidShowContinuousPathIntroduction 2>/dev/null)" = 1 ] &&
            sim_defaults read -g AppleKeyboards 2>/dev/null | grep -F "$pinyin;" >/dev/null
    }
    if ! keyboards_set; then
        echo "== Simulator keyboards: Pinyin first"
        sim_defaults write -g AppleKeyboards -array "$pinyin;hw=Automatic" 'en_US@sw=QWERTY;hw=Automatic' \
            'emoji@sw=Emoji'
        sim_defaults write -g ApplePasscodeKeyboards -array "$pinyin" en_US emoji
        sim_defaults write -g AppleKeyboardsExpanded -int 1
        sim_defaults write com.apple.keyboard.preferences KeyboardsCurrentAndNext -array "$pinyin;hw=Automatic" \
            "$pinyin;hw=Automatic"
        sim_defaults write com.apple.keyboard.preferences DidShowContinuousPathIntroduction -bool true
        run simulator-shutdown 300 xcrun simctl shutdown "$simulator"
        "$timeout" 300 xcrun simctl boot "$simulator" </dev/null >/dev/null 2>&1 || true
        run simulator-boot-keyboards 600 xcrun simctl bootstatus "$simulator" -b
        keyboards_set || { echo "$0: the Simulator's keyboards were not set" >&2; exit 1; }
    fi
    app_bundle="$derived/sim/Build/Products/Debug-iphonesimulator/VirtualAndroidNext.app"
    run simulator-install 600 xcrun simctl install "$simulator" "$app_bundle"
    bundle_id=$(/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$app_bundle/Info.plist")
    # the host bridges' permissions (asked before the guest's boot
    # otherwise) and the location the guest's GPS gets
    for service in location microphone motion; do
        "$timeout" 60 xcrun simctl privacy "$simulator" grant "$service" "$bundle_id" </dev/null >/dev/null 2>&1 ||
            echo "test.sh: simctl privacy grant $service failed (the test allows the prompt)" >&2
    done
    latitude=51.477928 longitude=-0.001545
    "$timeout" 60 xcrun simctl location "$simulator" set "$latitude,$longitude" </dev/null
    location_set=1
    data=$("$timeout" 60 xcrun simctl get_app_container "$simulator" "$bundle_id" data </dev/null)
    store="$data/Library/Application Support/VirtualAndroidNext/images"
    name=$(basename "$image")
    if [ ! -f "$store/$name/manifest.json" ]; then
        echo "== image $name into the app's store"
        mkdir -p "$store"
        rm -rf "${store:?}/$name.partial"
        # a clone where the volume has them (APFS), else a copy
        "$timeout" 1800 cp -cR "$image" "$store/$name.partial" </dev/null 2>/dev/null || {
            rm -rf "${store:?}/$name.partial"
            "$timeout" 1800 cp -R "$image" "$store/$name.partial" </dev/null
        }
        mv "$store/$name.partial" "$store/$name"
    fi
    export TEST_RUNNER_VAN_UI_GUEST=1 TEST_RUNNER_VAN_UI_ADB_PORT=${VAN_UI_ADB_PORT:-15571} \
        TEST_RUNNER_VAN_UI_PINYIN=1 TEST_RUNNER_VAN_UI_LATITUDE=$latitude TEST_RUNNER_VAN_UI_LONGITUDE=$longitude
else
    own=0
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
# xcodebuild counts a skipped test as passed: the guest's test ran and
# checked what it checks
if [ "$rc" = 0 ] && [ -n "$image" ]; then
    guest_test='GuestUITests/testBootShowsTheLauncherAndATapOpensPhone()'
    bridges_test='GuestBridgesUITests/testBridgesReachTheGuest()'
    keyboard_test='GuestKeyboardUITests/testAndroidKeyboardByDefaultThenIOSAndBack()'
    # the Device tab's tests with the image (HomeUITests) ran too
    set -- --passed 'HomeUITests/testDeviceTab()' --passed 'HomeUITests/testWithoutAnImageStartIsDisabled()'
    for a in launcher "full screen" "panel open" "panel collapsed" "opened again" "after the tap on Phone" \
        settings "keyboard up" "typed into the dialer's search" composing "composition committed" recents \
        "navigation bar" volume \
        statistics "stats overlay" landscape "back from the background"; do
        set -- "$@" --attached "$guest_test=$a"
    done
    for a in "camera preview" "camera preview (guest)" landscape licences; do
        set -- "$@" --attached "$bridges_test=$a"
    done
    files_test='GuestFilesUITests/testBrowseImportRenameDeleteAndInstall()'
    for a in "settings sheet" "document picker (Install APK…)" "browser root" "more menu" "document picker (Import)" \
        folder "install result" "install result (sheet)"; do
        set -- "$@" --attached "$files_test=$a"
    done
    files_dark='GuestFilesUITests/testSheetAndBrowserDarkAtAnAccessibilitySize()'
    for a in "settings sheet (dark, AX)" "browser root (dark, AX)" "folder (dark, AX)"; do
        set -- "$@" --attached "$files_dark=$a"
    done
    for a in "keyboard by default" "Android keyboard" "typed on the Android keyboard" "both keyboards" \
        "composition with the Android keyboard" "keyboard in the settings" "iOS keyboard again" \
        "Android keyboard again"; do
        set -- "$@" --attached "$keyboard_test=$a"
    done
    echo "== simulator-results"
    "$timeout" 600 python3 -I -B "$app/scripts/check-ui-results.py" --result "$result" --passed "$guest_test" \
        --passed "$bridges_test" --passed "$files_test" --passed "$files_dark" --passed "$keyboard_test" "$@" \
        --not-noted "$guest_test=no composition checked" --not-noted "$keyboard_test=no composition checked" \
        </dev/null || rc=1
fi
if [ "$location_set" = 1 ]; then
    "$timeout" 60 xcrun simctl location "$simulator" clear </dev/null >/dev/null 2>&1 || true
fi
if [ "$own" = 1 ]; then
    echo "== Simulator \"$guest_simulator\" shut down"
    "$timeout" 300 xcrun simctl shutdown "$simulator" </dev/null >/dev/null 2>&1 || true
fi
[ "$rc" = 0 ] || exit "$rc"
echo "== all app checks passed"
