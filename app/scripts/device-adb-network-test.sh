#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# ADB over the network on the connected iPhone with this Mac as the
# computer on the network (README.md, The guest on the iPhone):
# Tests/UI/GuestAdbNetworkDeviceUITests.swift does the iPhone's side (the
# Developer section, the approval prompt, Deny, Always allow, Revoke,
# Disconnect; in English, then in Simplified Chinese) and says where it is
# on standard output ("ADBNET <step>"); this script answers each step with
# Google's adb (Android's platform tools), each adb on a private server
# port: two new keys of its own (each in a temporary HOME, as adb keeps
# them in ~/.android) and this Mac's own key (~/.android/adbkey, which the
# device must already trust). It checks what adb sees: the first new key
# unauthorized after the Deny, the trusted key in without a question
# (`getprop ro.build.version.sdk`), the second key in after Always allow,
# out after Revoke and asked again, then in once after the app's start in
# Chinese and out after Disconnect; and that the prompt showed each key's
# own fingerprint. The iPhone and this Mac must be on the same Wi-Fi; the
# image must be in the app's store, the switch's state is put back.
#
#   app/scripts/device-adb-network-test.sh build <output dir>    the app and its UI tests (no device)
#   app/scripts/device-adb-network-test.sh run <output dir> [--adb <adb>] [--via <host:port>]
#
# --via: adb connects there instead of the listener's address, a relay on
# this Mac to it (macOS's local network privacy can keep a downloaded adb
# off the LAN: its connect then fails with "No route to host").
#
#   <output dir>/result.xcresult, attachments/   the result bundle and its screenshots
#   <output dir>/xcodebuild.log                  (device identifiers replaced)
#   <output dir>/steps.log                       each step and what adb said
#
# Debug, signed with the team of Config/Signing.local.xcconfig, the guest's
# frameworks of scripts/build-core.sh --runtime. Every step is bounded
# (the whole run VAN_XCODEBUILD_TIMEOUT, default 3600 s; each wait for the
# test's next step 600 s at most).
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/app"
timeout="$root/tools/dev/timeout"
usage="usage: $0 build|run <output dir> [--adb <adb>] [--via <host:port>]"
[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
phase=$1 out=$2
shift 2
adb= via=
while [ $# -gt 0 ]; do
    case "$1" in
        --adb) adb=$2; shift 2 ;;
        --via) via=$2; shift 2 ;;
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
dd="$derived/device-adb-network-test"
mkdir -p "$out"
out=$(cd "$out" && pwd)

case "$phase" in
build)
    [ -d "$core/ios-device-frameworks/VanVM.framework" ] ||
        { echo "device-adb-network-test: run scripts/build-core.sh --runtime --gfx-prefix ... first ($core)" >&2; exit 2; }
    "$timeout" 120 xcodegen generate --spec "$app/project.yml" --project "$app" </dev/null >"$out/xcodegen.log" 2>&1 ||
        { cat "$out/xcodegen.log" >&2; exit 1; }
    rm -rf "$dd"
    "$timeout" 2400 xcodebuild -project "$app/VirtualAndroidNext.xcodeproj" -scheme VirtualAndroidNext \
        -configuration Debug -destination 'generic/platform=iOS' -derivedDataPath "$dd" -allowProvisioningUpdates \
        VAN_CORE_DIR="$core" build-for-testing </dev/null >"$out/build.log" 2>&1 || {
        grep -E 'error:' "$out/build.log" | sed -E 's/[A-Z0-9]{10}\./<team>./g' >&2 || tail -20 "$out/build.log" >&2
        echo "device-adb-network-test: the build failed ($out/build.log)" >&2
        exit 1
    }
    echo "device-adb-network-test: built ($dd)"
    exit 0
    ;;
run) ;;
*) echo "$usage" >&2; exit 2 ;;
esac

[ -n "$adb" ] || adb=$(command -v adb || echo "$HOME/Library/Android/sdk/platform-tools/adb")
[ -x "$adb" ] || { echo "device-adb-network-test: no adb ($adb): pass --adb" >&2; exit 2; }
xctestrun=$(ls "$dd"/Build/Products/*.xctestrun 2>/dev/null | head -1)
[ -n "$xctestrun" ] || { echo "device-adb-network-test: run the build phase first ($dd)" >&2; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/adbnet-device.XXXXXX")
steps="$out/steps.log"
log="$out/xcodebuild.log"
: >"$steps"
rm -rf "$out/result.xcresult" "$out/attachments"
failures=0
say() { echo "$*" | tee -a "$steps"; }
check() {  # check <what> <command...>: the command's success is the check
    local what=$1
    shift
    if "$@"; then say "ok: $what"; else say "FAIL: $what"; failures=$((failures + 1)); fi
}

# each key's adb: its own server port and HOME (a new key made at its first start)
ports=(5161 5162 5163)
adbk() {  # adbk <a|b|mac> <adb arguments...>
    local who=$1 port
    shift
    case "$who" in
        a) port=${ports[0]} ;;
        b) port=${ports[1]} ;;
        mac) port=${ports[2]} ;;
    esac
    if [ "$who" = mac ]; then
        env -u ADB_VENDOR_KEYS -u ANDROID_USER_HOME -u ANDROID_ADB_SERVER_PORT \
            "$timeout" 60 "$adb" -P "$port" "$@" </dev/null 2>&1
    else
        mkdir -p "$work/$who/.android"
        env -u ADB_VENDOR_KEYS -u ANDROID_ADB_SERVER_PORT HOME="$work/$who" ANDROID_USER_HOME="$work/$who/.android" \
            "$timeout" 60 "$adb" -P "$port" "$@" </dev/null 2>&1
    fi
}
stop_servers() {
    for w in a b mac; do adbk "$w" kill-server >/dev/null 2>&1 || true; done
}
# Android's fingerprint (MD5 of the key's record) of a key's adbkey.pub
fingerprint() {
    python3 -I -c 'import base64,hashlib,sys
d=hashlib.md5(base64.b64decode(open(sys.argv[1]).read().split()[0])).hexdigest().upper()
print(":".join(d[i:i+2] for i in range(0,32,2)))' "$1"
}
cleanup() {
    stop_servers
    [ -z "${xcpid:-}" ] || kill "$xcpid" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT

# the test's step line, waited for (bounded); its words after the step
deadline_for() { echo $(($(date +%s) + $1)); }
wait_step() {  # wait_step <step> [seconds]
    local step=$1 end
    end=$(deadline_for "${2:-600}")
    while [ "$(date +%s)" -lt "$end" ]; do
        # the runner's line, wherever xcodebuild's output puts it
        if line=$(grep -a -m1 -o "ADBNET $step\( [^ ]*\)\{0,1\}[[:space:]]*$" "$log" 2>/dev/null); then
            echo "${line#ADBNET "$step"}" | tr -d '[:space:]'
            return 0
        fi
        kill -0 "$xcpid" 2>/dev/null || { say "FAIL: the test ended before $step"; return 1; }
        sleep 1
    done
    say "FAIL: no $step within ${2:-600} s"
    return 1
}
until_time() { while [ "$(date +%s)" -lt "$1" ]; do sleep 1; done; }

stop_servers
for w in a b; do adbk "$w" start-server >/dev/null; done
adbk mac start-server >/dev/null
fa=$(fingerprint "$work/a/.android/adbkey.pub")
fb=$(fingerprint "$work/b/.android/adbkey.pub")
fm=$(fingerprint "$HOME/.android/adbkey.pub" 2>/dev/null || echo none)
say "keys: a $fa, b $fb, this Mac's $fm"

# TEST_RUNNER_<name> in xcodebuild's environment is <name> in the runner's
TEST_RUNNER_VAN_UI_ADB_DEVICE=1 "$root/tools/dev/ios-device" xcodebuild -xctestrun "$xctestrun" \
    -only-testing:VirtualAndroidNextUITests/GuestAdbNetworkDeviceUITests -resultBundlePath "$out/result.xcresult" \
    test-without-building >"$log.raw" 2>&1 &
xcpid=$!
# the log as it grows, its device identifiers replaced
( while kill -0 "$xcpid" 2>/dev/null; do
      sed -E 's/[A-Z0-9]{10}\./<team>./g' "$log.raw" >"$log.tmp" && mv "$log.tmp" "$log"
      sleep 1
  done ) &

run_steps() {
    local target answer sdk t
    say "switch: $(wait_step switch 1500)"
    target=$(wait_step address) || return 1
    say "the listener: $target${via:+ (through $via)}"
    [ -z "$via" ] || target=$via
    # 2. a new key: the prompt shows its fingerprint; denied: unauthorized
    say "a: $(adbk a connect "$target")"
    answer=$(wait_step prompt) || return 1
    check "the prompt showed the new key's fingerprint ($answer)" [ "$answer" = "$fa" ]
    wait_step denied >/dev/null || return 1
    local denied
    denied=$(date +%s)
    sleep 3
    t=$(adbk a devices)
    say "a after Deny: $(echo "$t" | grep "$target" || echo none)"
    check "denied: adb shows it unauthorized" grep -q "$target[[:space:]]*unauthorized" <<<"$t"
    adbk a kill-server >/dev/null || true
    # 3. this Mac's trusted key, once its address may connect again
    until_time $((denied + 65))
    say "mac: $(adbk mac connect "$target")"
    adbk mac -s "$target" wait-for-device >/dev/null || true
    sdk=$(adbk mac -s "$target" shell getprop ro.build.version.sdk | tr -d '\r')
    say "mac: getprop ro.build.version.sdk = $sdk"
    check "the trusted key: in without a question, adbd answers" [ -n "$sdk" ]
    wait_step trusted-in >/dev/null || return 1
    adbk mac disconnect "$target" >/dev/null || true
    adbk mac kill-server >/dev/null || true
    wait_step trusted-out >/dev/null || return 1
    # 4. the second key: allowed always, then revoked
    say "b: $(adbk b connect "$target")"
    answer=$(wait_step prompt-b) || return 1
    check "the prompt showed the second key's fingerprint ($answer)" [ "$answer" = "$fb" ]
    wait_step allowed-b >/dev/null || return 1
    adbk b -s "$target" wait-for-device >/dev/null || true
    sdk=$(adbk b -s "$target" shell getprop ro.build.version.sdk | tr -d '\r')
    say "b: getprop ro.build.version.sdk = $sdk"
    check "allowed always: adbd answers" [ -n "$sdk" ]
    wait_step revoked-b >/dev/null || return 1
    sleep 3
    t=$(adbk b devices)
    say "b after Revoke: $(echo "$t" | grep "$target" || echo none)"
    check "revoked: no longer a device" bash -c '! grep -q "'"$target"'[[:space:]]*device$" <<<"$0"' "$t"
    # 5. asked again (a new server: no reconnection of the old one's)
    adbk b kill-server >/dev/null || true
    adbk b start-server >/dev/null
    say "b: $(adbk b connect "$target")"
    wait_step asked-again-b >/dev/null || return 1
    say "ok: asked again after Revoke"
    wait_step denied-b >/dev/null || return 1
    denied=$(date +%s)
    adbk b kill-server >/dev/null || true
    # 6. in Chinese: allowed once, then disconnected in the app
    wait_step zh-ready 1200 >/dev/null || return 1
    until_time $((denied + 65))
    adbk b start-server >/dev/null
    say "b: $(adbk b connect "$target")"
    wait_step allowed-once-b >/dev/null || return 1
    adbk b -s "$target" wait-for-device >/dev/null || true
    sdk=$(adbk b -s "$target" shell getprop ro.build.version.sdk | tr -d '\r')
    say "b (zh-Hans, once): getprop ro.build.version.sdk = $sdk"
    check "allowed once: adbd answers" [ -n "$sdk" ]
    wait_step disconnected-b >/dev/null || return 1
    sleep 2
    t=$(adbk b devices)
    say "b after Disconnect: $(echo "$t" | grep "$target" || echo none)"
    check "disconnected: no longer a device" bash -c '! grep -q "'"$target"'[[:space:]]*device$" <<<"$0"' "$t"
    adbk b kill-server >/dev/null || true
    wait_step done >/dev/null || return 1
}
run_steps || failures=$((failures + 1))
stop_servers
rc=0
wait "$xcpid" || rc=$?
xcpid=
sed -E 's/[A-Z0-9]{10}\./<team>./g' "$log.raw" >"$log"
rm -f "$log.raw"
grep -E "Test Case|error:|Executed|Test skipped" "$log" || true
if [ -d "$out/result.xcresult" ]; then
    mkdir -p "$out/attachments"
    "$timeout" 300 xcrun xcresulttool export attachments --path "$out/result.xcresult" \
        --output-path "$out/attachments" </dev/null >/dev/null 2>&1 || echo "device-adb-network-test: no attachments exported" >&2
fi
[ "$rc" = 0 ] || failures=$((failures + 1))
# xcodebuild counts a skipped test as passed
[ "$rc" != 0 ] || "$timeout" 600 python3 -I -B "$app/scripts/check-ui-results.py" --result "$out/result.xcresult" \
    --passed 'GuestAdbNetworkDeviceUITests/testAComputerOnTheNetwork()' </dev/null || failures=$((failures + 1))
say "device-adb-network-test: $failures failures ($out)"
[ "$failures" = 0 ]
