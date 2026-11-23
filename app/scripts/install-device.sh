#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the app for an iPhone, signed with the team of
# Config/Signing.local.xcconfig, with the guest's frameworks of
# scripts/build-core.sh --runtime embedded (README.md, The guest's
# frameworks), verifies the signature and installs it on the connected
# iPhone (tools/dev/ios-device):
#
#   app/scripts/install-device.sh [--configuration Debug|Release] [--no-entitlements]
#       [--check-runtime] [--no-install]
#
# The build uses a fresh derived-data directory (<derived>/device-install;
# an incremental build can leave a bundle whose seal does not verify), and
# the bundle must pass `codesign --verify --deep --strict`, carry VanVM and
# VanKernel frameworks and the renderer's libraries, each signed by the
# app's team, and their notices in Acknowledgements (scripts/notices.py
# check). --no-entitlements builds without the kernel memory
# entitlements, for a team whose profiles lack them for the bundle id (the
# guest cannot run then), under the bundle id <VAN_BUNDLE_ID>.noentitlements. --check-runtime (with Debug) launches the app with
# -VANCheckEmbeddedRuntime YES: it loads each embedded framework and library
# on the device and exits 0 when all loaded. Every step is bounded; device
# identifiers and the team are never printed.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/app"
timeout="$root/tools/dev/timeout"
dev="$root/tools/dev/ios-device"
configuration=Release entitlements=yes check=no install=yes
while [ $# -gt 0 ]; do
    case "$1" in
        --configuration) configuration=$2; shift 2 ;;
        --no-entitlements) entitlements=no; shift ;;
        --check-runtime) check=yes; shift ;;
        --no-install) install=no; shift ;;
        *) echo "usage: $0 [--configuration Debug|Release] [--no-entitlements] [--check-runtime] [--no-install]" >&2; exit 2 ;;
    esac
done
[ "$check" = no ] || [ "$configuration" = Debug ] || { echo "install-device: --check-runtime needs --configuration Debug" >&2; exit 2; }
grep -Eq '^[[:space:]]*DEVELOPMENT_TEAM[[:space:]]*=[[:space:]]*[A-Z0-9]{10}' "$app/Config/Signing.local.xcconfig" 2>/dev/null ||
    { echo "install-device: no team in app/Config/Signing.local.xcconfig" >&2; exit 2; }
if [ -n "${VAN_APP_BUILD_DIR:-}" ]; then
    mkdir -p "$VAN_APP_BUILD_DIR"
    base=$(cd "$VAN_APP_BUILD_DIR" && pwd)
    core="$base/core" derived="$base/derived"
else
    core="$root/.build/app-core" derived="$root/.build/app-derived"
fi
[ -d "$core/ios-device-frameworks/VanVM.framework" ] && [ -d "$core/VanImages.xcframework" ] ||
    { echo "install-device: run scripts/build-core.sh --runtime --gfx-prefix ... first ($core)" >&2; exit 2; }
logs="$derived/logs"
mkdir -p "$logs"

# The project (generated, not tracked): with --no-entitlements from
# project.yml without the device entitlements (an empty
# CODE_SIGN_ENTITLEMENTS on the command line still makes Xcode ask the
# profile for the capabilities); generated as usual again at the end
project="$app"
rc=0
if [ "$entitlements" = no ]; then
    spec="$app/.project-no-entitlements.yml"
    sed '/CODE_SIGN_ENTITLEMENTS\[sdk=iphoneos\*\]/d' "$app/project.yml" >"$spec"
    trap '"$timeout" 120 xcodegen generate --spec "$app/project.yml" --project "$app" </dev/null >/dev/null 2>&1 || true' EXIT
    "$timeout" 120 xcodegen generate --spec "$spec" --project "$app" </dev/null >"$logs/device-xcodegen.log" 2>&1 || rc=$?
    rm -f "$spec"
else
    "$timeout" 120 xcodegen generate --spec "$app/project.yml" --project "$app" </dev/null >"$logs/device-xcodegen.log" 2>&1 || rc=$?
fi
[ "$rc" -eq 0 ] || { cat "$logs/device-xcodegen.log" >&2; exit 1; }
dd="$derived/device-install"
rm -rf "$dd"
set -- -project "$project/VirtualAndroidNext.xcodeproj" -scheme VirtualAndroidNext -configuration "$configuration" \
    -sdk iphoneos -destination 'generic/platform=iOS' -derivedDataPath "$dd" -allowProvisioningUpdates \
    VAN_CORE_DIR="$core"
# without the entitlements under a bundle id of its own
[ "$entitlements" = yes ] || set -- "$@" 'PRODUCT_BUNDLE_IDENTIFIER=$(VAN_BUNDLE_ID).noentitlements'
"$timeout" 1800 xcodebuild "$@" build </dev/null >"$logs/device-install.log" 2>&1 || {
    grep -E 'error:' "$logs/device-install.log" | sed -E 's/[A-Z0-9]{10}\./<team>./g' >&2 || tail -20 "$logs/device-install.log" >&2
    echo "install-device: the build failed ($logs/device-install.log)" >&2
    exit 1
}
bundle="$dd/Build/Products/$configuration-iphoneos/VirtualAndroidNext.app"
"$timeout" 300 codesign --verify --deep --strict "$bundle" </dev/null
echo "install-device: codesign --verify --deep --strict passed: $bundle"
team_of() { "$timeout" 60 codesign -dv "$1" 2>&1 </dev/null | sed -n 's/^TeamIdentifier=//p'; }
team=$(team_of "$bundle")
for item in VanVM.framework VanKernel.framework libvan_gfx.dylib libgfxstream_backend.dylib libGLESv2.dylib; do
    [ -e "$bundle/Frameworks/$item" ] || { echo "install-device: Frameworks/$item is missing" >&2; exit 1; }
    [ "$(team_of "$bundle/Frameworks/$item")" = "$team" ] ||
        { echo "install-device: Frameworks/$item is not signed by the app's team" >&2; exit 1; }
done
echo "install-device: the guest's frameworks are embedded and signed by the app's team"
"$timeout" 60 python3 -I -B "$app/scripts/notices.py" check "$bundle" </dev/null ||
    { echo "install-device: the embedded binaries' notices are incomplete" >&2; exit 1; }
[ "$install" = yes ] || exit 0
"$dev" install "$bundle" >"$logs/device-install.devicectl.log" 2>&1 || {
    cat "$logs/device-install.devicectl.log" >&2
    exit 1
}
echo "install-device: installed"
[ "$check" = yes ] || exit 0
bid=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$bundle/Info.plist")
rc=0
"$dev" launch --console --timeout 120 "$bid" -- -VANCheckEmbeddedRuntime YES >"$logs/device-check.log" 2>&1 || rc=$?
grep 'embedded-runtime:' "$logs/device-check.log" || true
[ "$rc" -eq 0 ] && grep -q 'embedded-runtime: exit 0' "$logs/device-check.log" ||
    { echo "install-device: the embedded runtime check failed ($logs/device-check.log)" >&2; exit 1; }
