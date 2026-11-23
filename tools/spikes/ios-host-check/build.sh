#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# VanHostCheck: build the kernel host's checks for an iPhone and, with
# --run, install them on the connected one (tools/dev/ios-device) and run
# them there (README.md).
#
#   tools/spikes/ios-host-check/build.sh --build <iOS CMake build> --out <dir>
#       [--apps '<app> ...'] [--run] [--plan '<step> ...'] [--no-get-task-allow]
#       [--bundle-id <id>]
#
# <iOS CMake build>: a build tree of the ios-device preset configured with
# -DVAN_KERNEL_TEST_IMAGE=<the stand-in image of a Linux build> and
# -DVAN_KERNEL_IMAGE=<the freestanding kernel ELF>; this script builds its
# frameworks (van_host_check and the packages) and stages them in
# <out>/frameworks. Apps: VanHostCheck VanHostCheckFull (project.yml;
# default both). Each app is built in a fresh derived-data directory and
# must pass `codesign --verify --deep --strict`; an app whose entitlements
# the team's profiles lack fails to build, the others still run.
#
# --no-get-task-allow signs the app again after the build, with the same
# certificate and its entitlements less get-task-allow (which development
# signing takes from the profile), as a distribution build is signed; the
# app can then not be debugged. Each app's get-task-allow is reported.
#
# --bundle-id gives the one app of --apps that bundle id instead of
# project.yml's: one the team already has a profile with the app's
# entitlements for, where Xcode cannot make one (no account signed in, or
# the Mac locked).
#
# --run installs each app and runs the steps of --plan, one launch each
# (default: darwin image smp release stop kernel):
#
#   darwin    runtime-kernel-host-darwin's checks
#   image     runtime-kernel-host-darwin-image (the default checks)
#   smp release stop
#             its smp, release and stop modes
#   kernel    VanKernel.framework (the freestanding Android kernel) on 4
#             vCPUs with mem=512M console=hvc0, stopped after 60 s: without
#             disks it panics at mounting root
#
# then copies the app's Documents (<check>.log each) into
# <out>/results/<app>/ and lists each step as pass or FAIL in
# <out>/results/<app>/steps.txt: a check passes with its report's
# "host-check: exit 0", the kernel step when its console shows Linux's
# banner, every vCPU brought up and the panic at mounting root (the
# bridge's fatal end then ends the process); a step that did not pass
# makes the script exit 1. The app is uninstalled before it is installed, so
# its data container (Documents) holds only this run's logs; the copy
# (tools/dev/ios-device pull-logs) requires every step's log written during
# the run (<out>/results/<app>/logs.txt: fresh, missing or stale; a stale
# log, or one no step names, is moved to <out>/results/<app>/stale/), else
# the script exits 1. Every step is bounded; device identifiers are never
# written by this script.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
build=
out=
apps="VanHostCheck VanHostCheckFull"
run=no
gta=yes
plan="darwin image smp release stop kernel"
bundle_id=
while [ $# -gt 0 ]; do
	case "$1" in
	--build) build=$2; shift 2 ;;
	--out) out=$2; shift 2 ;;
	--apps) apps=$2; shift 2 ;;
	--run) run=yes; shift ;;
	--plan) plan=$2; shift 2 ;;
	--no-get-task-allow) gta=no; shift ;;
	--bundle-id) bundle_id=$2; shift 2 ;;
	*) echo "build.sh: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$build" ] && [ -n "$out" ] || { echo "build.sh: --build and --out are required" >&2; exit 2; }
if [ -n "$bundle_id" ]; then
	# shellcheck disable=SC2086
	set -- $apps
	[ $# -eq 1 ] || { echo "build.sh: --bundle-id needs exactly one app in --apps" >&2; exit 2; }
	case "$bundle_id" in *[!A-Za-z0-9.-]* | '') echo "build.sh: --bundle-id takes a bundle id" >&2; exit 2 ;; esac
fi
build=$(cd "$build" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
to="$root/tools/dev/timeout"
dev="$root/tools/dev/ios-device"

"$to" 1800 cmake --build "$build" --target van_host_check van_kernel_test_text_package \
	van_kernel_test_image_package van_kernel_package </dev/null >"$out/cmake-build.log" 2>&1 || {
	tail -20 "$out/cmake-build.log" >&2
	echo "build.sh: the frameworks failed to build (the build tree needs VAN_KERNEL_TEST_IMAGE and VAN_KERNEL_IMAGE)" >&2
	exit 1
}
fw="$out/frameworks"
rm -rf "$fw"
mkdir -p "$fw"
for f in VanHostCheck VanKernelTestText VanKernelTestImage VanKernel; do
	cp -R "$build/runtime/$f.framework" "$fw/"
done
# the spec beside the project (project.yml: xcodegen writes the framework
# dependencies' paths relative to the spec's directory, Xcode reads them
# relative to the project's), wherever <out> is
cp "$here/project.yml" "$out/project.yml"
VAN_ROOT=$root VAN_HOST_CHECK_FRAMEWORKS=$fw "$to" 120 xcodegen generate --spec "$out/project.yml" \
	--project "$out" --quiet </dev/null

signed=no
if [ -f "$root/app/Config/Signing.local.xcconfig" ] &&
	grep -Eq '^[[:space:]]*DEVELOPMENT_TEAM[[:space:]]*=[[:space:]]*[A-Z0-9]{10}' "$root/app/Config/Signing.local.xcconfig"; then
	signed=yes
fi
[ "$run" = no ] || [ "$signed" = yes ] || { echo "build.sh: --run needs a signing team" >&2; exit 1; }

step() {
	app=$1 bid=$2 name=$3
	res="$out/results/$app"
	mkdir -p "$res"
	case "$name" in
	darwin) set -- darwin ;;
	image) set -- image ;;
	smp | release | stop) set -- image "$name" ;;
	kernel) set -- kernel 60 4 mem=512M console=hvc0 ;;
	*) echo "build.sh: unknown plan step $name" >&2; return 0 ;;
	esac
	echo "build.sh: $app: $name"
	rc=0
	"$dev" launch --console --timeout 300 "$bid" -- "$@" >"$res/$name.console" 2>&1 || rc=$?
	echo "launch exit $rc" >>"$res/$name.console"
	grep -E 'host-check: exit|^ok$|FAIL' "$res/$name.console" || true
}

# pass or FAIL of a plan step, from its log in <dir>/Documents
step_result() {
	d=$1 name=$2
	log="$d/Documents/$(step_logs "$name")"
	[ -f "$log" ] || { echo FAIL; return; }
	case "$name" in
	kernel)
		if grep -q '^\[ *[0-9.]*\] Linux version ' "$log" &&
			grep -q 'smp: Brought up 1 node, 4 CPUs' "$log" &&
			grep -q 'Kernel panic - not syncing: VFS: Unable to mount root fs' "$log"; then
			echo pass
		else
			echo FAIL
		fi ;;
	*) if grep -q '^host-check: exit 0$' "$log"; then echo pass; else echo FAIL; fi ;;
	esac
}

# the log a plan step writes in Documents
step_logs() {
	case "$1" in
	darwin | image | kernel) echo "$1.log" ;;
	smp | release | stop) echo "image-$1.log" ;;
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

failed= stale= bad=
for app in $apps; do
	dd="$out/dd-$app"
	rm -rf "$dd"
	set -- -project "$out/VanHostCheck.xcodeproj" -scheme "$app" -configuration Release -sdk iphoneos \
		-destination 'generic/platform=iOS' -derivedDataPath "$dd"
	if [ "$signed" = yes ]; then
		set -- "$@" -allowProvisioningUpdates
	else
		set -- "$@" CODE_SIGNING_ALLOWED=NO
	fi
	[ -z "$bundle_id" ] || set -- "$@" "PRODUCT_BUNDLE_IDENTIFIER=$bundle_id"
	if ! "$to" 1800 xcodebuild "$@" build </dev/null >"$out/$app.build.log" 2>&1; then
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
	"$dev" uninstall "$bid" >"$out/$app.uninstall.log" 2>&1 || {
		cat "$out/$app.uninstall.log" >&2
		exit 1
	}
	"$dev" install "$bundle" >"$out/$app.install.log" 2>&1 || {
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
	: >"$out/results/$app/steps.txt"
	for s in $plan; do
		r=$(step_result "$out/results/$app" "$s")
		echo "$s $r" >>"$out/results/$app/steps.txt"
		echo "build.sh: $app: $s: $r"
		[ "$r" = pass ] || case " $bad " in *" $app "*) ;; *) bad="$bad $app" ;; esac
	done
done
[ -z "$failed" ] || { echo "build.sh: not built:$failed" >&2; exit 1; }
[ -z "$stale" ] || { echo "build.sh: steps without a fresh log:$stale" >&2; exit 1; }
[ -z "$bad" ] || { echo "build.sh: steps that did not pass:$bad" >&2; exit 1; }
