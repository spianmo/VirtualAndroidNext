#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Spike M0 on iOS: build the probe apps for an iPhone and, with --run,
# install and run them on the connected one (tools/dev/ios-device).
#
#   tools/spikes/darwin-m0/ios/build.sh --kimage-dir <dir> --out <dir>
#       [--apps '<app> ...'] [--run] [--plan '<step> ...'] [--no-get-task-allow]
#       [--big-mib '<MiB> ...']
#
# Apps: M0Spike M0SpikeEVA M0SpikeMem M0SpikeFull (project.yml; default all).
# Without a team in app/Config/Signing.local.xcconfig the apps are built
# unsigned (a compile and link check only). Each app is built in a fresh
# derived-data directory and must pass `codesign --verify --deep --strict`.
#
# --big-mib picks the large sections M0Spike embeds (16, 256, 1024; default
# all; the app reports the others as skipped): the 1024 MiB one needs about
# 5 GB of free disk to build.
#
# --no-get-task-allow signs the app again after the build, with the same
# certificate and its entitlements less get-task-allow (which development
# signing takes from the profile), as a distribution build is signed; the
# app can then not be debugged. Each app's get-task-allow is reported.
#
# --run installs each app and runs the steps of --plan, one launch each, in
# order (default: all mem1 mem2 controls blocked detached):
#
#   all       every probe (m0_main.c), with --console    -> Documents/m0.log
#   mem1      mem --views 1 until the system ends it    -> mem1.sync.log
#   mem2      mem --views 2                              -> mem2.sync.log
#   files     files: a 4 GiB read-only disk file mapped as the host's
#             files area and read twice (may be killed) -> files.sync.log
#   controls  image --variant pie --controls (may be killed) -> controls.log
#   blocked   faults --blocked (a thread that hangs)     -> blocked.log
#   detached  faults, launched without --console         -> detached.log
#
# and copies the app's Documents into <out>/results/<app>/ (the console
# output of each launch goes to <out>/results/<app>/<step>.console). The app
# is uninstalled before it is installed, so its data container (Documents)
# holds only this run's logs; the copy (tools/dev/ios-device pull-logs)
# requires every step's log written during the run (<out>/results/<app>/
# logs.txt: fresh, missing or stale; a stale log, or one no step names, is
# moved to <out>/results/<app>/stale/), else the script exits 1. Every step is
# bounded; device identifiers are never written by this script.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
spike=$(cd "$here/.." && pwd)
root=$(cd "$spike/../../.." && pwd)
kimage=
out=
apps="M0Spike M0SpikeEVA M0SpikeMem M0SpikeFull"
run=no
gta=yes
big="16 256 1024"
plan="all mem1 mem2 controls blocked detached"
while [ $# -gt 0 ]; do
	case "$1" in
	--kimage-dir) kimage=$2; shift 2 ;;
	--out) out=$2; shift 2 ;;
	--apps) apps=$2; shift 2 ;;
	--run) run=yes; shift ;;
	--plan) plan=$2; shift 2 ;;
	--no-get-task-allow) gta=no; shift ;;
	--big-mib) big=$2; shift 2 ;;
	*) echo "build.sh: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$kimage" ] && [ -n "$out" ] || { echo "build.sh: --kimage-dir and --out are required" >&2; exit 2; }
kimage=$(cd "$kimage" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
to="$root/tools/dev/timeout"
dev="$root/tools/dev/ios-device"

sed -e "s|@M0_INCBIN_FIXED@|	.incbin \"$kimage/kimage-fixed.elf\"|" \
	-e "s|@M0_INCBIN_PIE@|	.incbin \"$kimage/kimage-pie.elf\"|" \
	"$spike/host/embed.S.in" > "$out/embed.S"
for mib in 16 256 1024; do
	sed -e "s|@M0_BIG_MIB@|$mib|" -e "s|@M0_BIG_SEG@|__TEXT|" \
		-e "s|@M0_BIG_WORDS@|$((mib * 1024 * 1024 / 4 - 2))|" \
		"$spike/host/bigtext.S.in" > "$out/bigtext_$mib.S.tmp"
	# unchanged files keep their time stamps (no reassembly of 1 GiB)
	if cmp -s "$out/bigtext_$mib.S.tmp" "$out/bigtext_$mib.S"; then
		rm -f "$out/bigtext_$mib.S.tmp"
	else
		mv "$out/bigtext_$mib.S.tmp" "$out/bigtext_$mib.S"
	fi
done
# the project, without the large sections --big-mib leaves out (M0Spike's
# dependency on them removed, so their targets are not built; the variant
# spec sits beside project.yml for its relative paths, and is removed)
for mib in $big; do
	case "$mib" in 16 | 256 | 1024) ;; *) echo "build.sh: --big-mib takes 16, 256 and 1024" >&2; exit 2 ;; esac
done
spec="$here/.project-big.yml"
cp "$here/project.yml" "$spec"
for mib in 16 256 1024; do
	case " $big " in *" $mib "*) continue ;; esac
	sed "/- target: M0Big$mib\$/,+2d" "$spec" >"$spec.tmp"
	mv "$spec.tmp" "$spec"
done
rc=0
M0_BUILD_DIR=$out M0_SPIKE_DIR=$spike "$to" 120 xcodegen generate --spec "$spec" \
	--project "$out" --quiet </dev/null || rc=$?
rm -f "$spec"
[ "$rc" -eq 0 ] || exit "$rc"

signed=no
if [ -f "$root/app/Config/Signing.local.xcconfig" ] &&
	grep -Eq '^[[:space:]]*DEVELOPMENT_TEAM[[:space:]]*=[[:space:]]*[A-Z0-9]{10}' "$root/app/Config/Signing.local.xcconfig"; then
	signed=yes
fi
[ "$run" = no ] || [ "$signed" = yes ] || { echo "build.sh: --run needs a signing team" >&2; exit 1; }

# one launch of a plan step; never fails the script (a step may end in a kill)
step() {
	app=$1 bid=$2 name=$3
	res="$out/results/$app"
	mkdir -p "$res"
	case "$name" in
	all) set -- --console --timeout 1200 "$bid" ;;
	mem1) set -- --console --timeout 900 "$bid" -- --log-name mem1 mem --views 1 ;;
	mem2) set -- --console --timeout 900 "$bid" -- --log-name mem2 mem --views 2 ;;
	files) set -- --console --timeout 900 "$bid" -- --log-name files files ;;
	controls) set -- --console --timeout 300 "$bid" -- --log-name controls image --variant pie --controls ;;
	blocked) set -- --console --timeout 120 "$bid" -- --log-name blocked faults --blocked --iters 1000 ;;
	detached) set -- --timeout 120 "$bid" -- --log-name detached faults ;;
	*) echo "build.sh: unknown plan step $name" >&2; return 0 ;;
	esac
	echo "build.sh: $app: $name"
	rc=0
	"$dev" launch "$@" >"$res/$name.console" 2>&1 || rc=$?
	echo "launch exit $rc" >>"$res/$name.console"
	# a detached launch returns at once: give it time to finish
	[ "$name" != detached ] || sleep 30
}

# the logs a plan step writes in Documents
step_logs() {
	case "$1" in
	all) echo m0.log ;;
	mem1 | mem2 | files) echo "$1.log $1.sync.log" ;;
	controls | blocked | detached) echo "$1.log" ;;
	esac
}

# resign_without_get_task_allow <app bundle> <work prefix>: the bundle's
# executable signed again with the certificate that signed it and its
# entitlements without get-task-allow (the nested frameworks keep their
# signatures, which the app's seal covers); nothing is printed of the
# certificate
resign_without_get_task_allow() {
	b=$1 w=$2
	rm -rf "$w.certs"
	mkdir -p "$w.certs"
	(cd "$w.certs" && "$to" 60 codesign -d --extract-certificates "$b" </dev/null >/dev/null 2>&1)
	[ -f "$w.certs/codesign0" ] || { echo "build.sh: $b: no signing certificate" >&2; exit 1; }
	identity=$(shasum -a 1 "$w.certs/codesign0" | cut -d' ' -f1)
	"$to" 60 codesign -d --entitlements :- "$b" </dev/null >"$w.resign.plist" 2>/dev/null
	/usr/libexec/PlistBuddy -c 'Delete :get-task-allow' "$w.resign.plist" >/dev/null 2>&1 || true
	"$to" 300 codesign --force --sign "$identity" --timestamp=none --generate-entitlement-der \
		--entitlements "$w.resign.plist" "$b" </dev/null >"$w.resign.log" 2>&1 ||
		{ echo "build.sh: $b: signing without get-task-allow failed ($w.resign.log)" >&2; exit 1; }
	rm -rf "$w.certs"
	echo "build.sh: $(basename "$b"): signed again without get-task-allow"
}

failed= stale=
for app in $apps; do
	dd="$out/dd-$app"
	rm -rf "$dd"
	set -- -project "$out/M0Spike.xcodeproj" -scheme "$app" -configuration Release -sdk iphoneos \
		-destination 'generic/platform=iOS' -derivedDataPath "$dd"
	if [ "$signed" = yes ]; then
		set -- "$@" -allowProvisioningUpdates
	else
		set -- "$@" CODE_SIGNING_ALLOWED=NO
	fi
	if ! "$to" 1800 xcodebuild "$@" build </dev/null > "$out/$app.build.log" 2>&1; then
		# an app whose entitlements the team's profiles lack fails here;
		# the others are still built and run
		echo "build.sh: $app failed to build, see $out/$app.build.log" >&2
		grep -E 'error:' "$out/$app.build.log" | sed -E 's/[A-Z0-9]{10}\./<team>./g' >&2 || true
		failed="$failed $app"
		continue
	fi
	bundle="$dd/Build/Products/Release-iphoneos/$app.app"
	echo "build.sh: built $bundle (signed: $signed)"
	[ "$signed" = yes ] || continue
	if [ "$gta" = no ]; then
		resign_without_get_task_allow "$bundle" "$out/$app"
	fi
	"$to" 300 codesign --verify --deep --strict "$bundle" </dev/null
	echo "build.sh: $app: codesign --verify --deep --strict passed"
	"$to" 60 codesign -d --entitlements :- "$bundle" </dev/null >"$out/$app.entitlements.plist" 2>/dev/null || true
	tv=$(plutil -extract get-task-allow raw -o - "$out/$app.entitlements.plist" 2>/dev/null) || tv=absent
	echo "build.sh: $app: get-task-allow $tv"
	[ "$gta" = yes ] || [ "$tv" != true ] || { echo "build.sh: $app is signed with get-task-allow" >&2; exit 1; }
	[ "$run" = yes ] || continue
	bid=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$bundle/Info.plist")
	# a fresh data container: Documents survives a reinstall
	"$dev" uninstall "$bid" > "$out/$app.uninstall.log" 2>&1 || {
		cat "$out/$app.uninstall.log" >&2
		exit 1
	}
	"$dev" install "$bundle" > "$out/$app.install.log" 2>&1 || {
		cat "$out/$app.install.log" >&2
		exit 1
	}
	rm -rf "$out/results/$app"
	started=$(date +%s)
	for s in $plan; do
		step "$app" "$bid" "$s"
	done
	logs=
	for s in $plan; do logs="$logs $(step_logs "$s")"; done
	# shellcheck disable=SC2086
	"$dev" pull-logs "$bid" "$out/results/$app" "$started" $logs >"$out/results/$app/pull.log" 2>&1 || {
		cat "$out/results/$app/pull.log" >&2
		stale="$stale $app"
	}
	grep -hE '^m0\..*(FAIL|exit\.)' "$out/results/$app/Documents/"*.log 2>/dev/null || true
done
[ -z "$failed" ] || { echo "build.sh: not built:$failed" >&2; exit 1; }
[ -z "$stale" ] || { echo "build.sh: steps without a fresh log:$stale" >&2; exit 1; }
