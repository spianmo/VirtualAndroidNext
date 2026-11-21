#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Spike M0 on iOS: build the two probe apps for an iPhone and, with
# --device, install and run them there.
#
#   tools/spikes/darwin-m0/ios/build.sh --kimage-dir <dir> --out <dir>
#       [--device <devicectl id>] [--args '<probe arguments>']
#
# Without a team in app/Config/Signing.local.xcconfig the apps are built
# unsigned (a compile and link check only). With --device each app is
# installed and launched with --console; its output goes to
# <out>/<app>.log (the app also writes Documents/m0.log). Every step is
# bounded; device identifiers are never written to the logs by this script.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
spike=$(cd "$here/.." && pwd)
root=$(cd "$spike/../../.." && pwd)
kimage=
out=
device=
args=
while [ $# -gt 0 ]; do
	case "$1" in
	--kimage-dir) kimage=$2; shift 2 ;;
	--out) out=$2; shift 2 ;;
	--device) device=$2; shift 2 ;;
	--args) args=$2; shift 2 ;;
	*) echo "build.sh: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$kimage" ] && [ -n "$out" ] || { echo "build.sh: --kimage-dir and --out are required" >&2; exit 2; }
kimage=$(cd "$kimage" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
to="$root/tools/dev/timeout"

sed -e "s|@M0_INCBIN_FIXED@|	.incbin \"$kimage/kimage-fixed.elf\"|" \
	-e "s|@M0_INCBIN_PIE@|	.incbin \"$kimage/kimage-pie.elf\"|" \
	"$spike/host/embed.S.in" > "$out/embed.S"
M0_BUILD_DIR=$out M0_SPIKE_DIR=$spike "$to" 120 xcodegen generate --spec "$here/project.yml" \
	--project "$out" --quiet </dev/null

signed=no
if [ -f "$root/app/Config/Signing.local.xcconfig" ] &&
	grep -Eq '^[[:space:]]*DEVELOPMENT_TEAM[[:space:]]*=[[:space:]]*[A-Z0-9]{10}' "$root/app/Config/Signing.local.xcconfig"; then
	signed=yes
fi
for app in M0Spike M0SpikeEVA; do
	set -- -project "$out/M0Spike.xcodeproj" -scheme "$app" -configuration Release -sdk iphoneos \
		-destination 'generic/platform=iOS' -derivedDataPath "$out/dd-$app"
	if [ "$signed" = yes ]; then
		set -- "$@" -allowProvisioningUpdates
	else
		set -- "$@" CODE_SIGNING_ALLOWED=NO
	fi
	if ! "$to" 900 xcodebuild "$@" build </dev/null > "$out/$app.build.log" 2>&1; then
		echo "build.sh: $app failed to build, see $out/$app.build.log" >&2
		tail -20 "$out/$app.build.log" >&2
		exit 1
	fi
	bundle="$out/dd-$app/Build/Products/Release-iphoneos/$app.app"
	echo "build.sh: built $bundle (signed: $signed)"
	[ -n "$device" ] || continue
	if [ "$signed" != yes ]; then
		echo "build.sh: no signing team configured; not installing" >&2
		exit 1
	fi
	"$to" 60 codesign --verify --deep --strict "$bundle" </dev/null
	"$to" 300 xcrun devicectl device install app --device "$device" "$bundle" </dev/null > "$out/$app.install.log" 2>&1
	bid=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$bundle/Info.plist")
	# shellcheck disable=SC2086
	"$to" 600 xcrun devicectl device process launch --device "$device" --console --terminate-existing \
		"$bid" -- $args </dev/null > "$out/$app.log" 2>&1 || true
	grep -E '^m0\.' "$out/$app.log" | grep -E 'FAIL|exit\.|error' || true
done
