#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds MoltenVK (Vulkan on Metal) for the renderer's Vulkan on an Apple
# host (gfx/README.md, Vulkan): KhronosGroup/MoltenVK at the commit of
# gfx/moltenvk.env with its dependencies (fetchDependencies: the revisions
# its ExternalRevisions/ names), built with its Makefile and the settings of
# MOLTENVK_SETTINGS (Metal's private API on), installed into a private
# prefix:
#
#   <prefix>/lib/libMoltenVK.dylib     arm64, install name @rpath/libMoltenVK.dylib
#   <prefix>/share/moltenvk/           LICENSE, third_party/<name>/ (the notices
#                                      of MOLTENVK_NOTICES), moltenvk.env, build.env
#
# usage: build-moltenvk.sh --work <dir> [--prefix <dir>] [--sdk macosx|iphoneos|iphonesimulator]
#        build-moltenvk.sh --check-pin
#
# The prefix defaults to <work>/prefix-<sdk>. A checkout at another commit
# is refused; the static libraries the build links (External/build) must be
# those of MOLTENVK_EXTERNAL_LIBS, each with its notice, and the library
# must contain Metal's private API (the selector setProvokingVertexMode:).
# The dependencies' clones are kept in <work>/external-<commit> for the
# next SDK. The fetch (MoltenVK, each of at most 3 fetchDependencies runs)
# is bounded by VAN_GFX_FETCH_TIMEOUT (default 1800 s), each build by
# VAN_GFX_BUILD_TIMEOUT (default 3600 s). Needs Xcode (make, xcodebuild).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
gfx=$(cd "$here/.." && pwd)
root=$(cd "$gfx/.." && pwd)
# shellcheck source=../moltenvk.env
. "$gfx/moltenvk.env"

die() {
	echo "build-moltenvk: $*" >&2
	exit 1
}

check_pin() {
	echo "$MOLTENVK_COMMIT" | grep -Eq '^[0-9a-f]{40}$' || die "MOLTENVK_COMMIT is not a full commit id"
	case "$MOLTENVK_REPO" in https://*) ;; *) die "MOLTENVK_REPO must be https" ;; esac
	[ -n "$MOLTENVK_NOTICES" ] || die "MOLTENVK_NOTICES is empty"
	case " $MOLTENVK_SETTINGS " in *" MVK_USE_METAL_PRIVATE_API=1 "*) ;;
	*) die "MOLTENVK_SETTINGS must turn on MVK_USE_METAL_PRIVATE_API" ;; esac
}

# A bounded command: timeout(1), or the repository's portable one on macOS
bounded() {
	if command -v timeout >/dev/null 2>&1; then timeout "$@"; else "$root/tools/dev/timeout" "$@"; fi
}

work= prefix= sdk=macosx
while [ $# -gt 0 ]; do
	case "$1" in
	--check-pin)
		check_pin
		echo "pin ok: MoltenVK $MOLTENVK_VERSION ($MOLTENVK_COMMIT)"
		exit 0
		;;
	--work) work=$2; shift 2 ;;
	--prefix) prefix=$2; shift 2 ;;
	--sdk) sdk=$2; shift 2 ;;
	-h | --help) sed -n '3,25p' "$0"; exit 0 ;;
	*) die "unknown argument $1 (see --help)" ;;
	esac
done
[ -n "$work" ] || die "--work <dir> is required"
check_pin
[ "$(uname -s)" = Darwin ] || die "MoltenVK builds on macOS only"
case "$sdk" in
macosx) target=macos deps=--macos ;;
iphoneos) target=ios deps=--ios ;;
iphonesimulator) target=iossim deps=--iossim ;;
*) die "bad --sdk $sdk" ;;
esac
for tool in make xcodebuild git rsync lipo install_name_tool codesign strings; do
	command -v "$tool" >/dev/null 2>&1 || die "$tool not found"
done
fetch_timeout=${VAN_GFX_FETCH_TIMEOUT:-1800}
build_timeout=${VAN_GFX_BUILD_TIMEOUT:-3600}

mkdir -p "$work"
work=$(cd "$work" && pwd -P)
[ -n "$prefix" ] || prefix="$work/prefix-$sdk"
case "$prefix" in /*) ;; *) prefix="$(pwd)/$prefix" ;; esac
short=$(echo "$MOLTENVK_COMMIT" | cut -c1-12)

# ---- the source: fetched (shallow) once, copied per SDK ----------------------------
checkout="$work/moltenvk-$short"
if [ ! -f "$checkout/fetchDependencies" ]; then
	rm -rf "$checkout"
	git init -q "$checkout"
	git -C "$checkout" remote add origin "$MOLTENVK_REPO"
	bounded "$fetch_timeout" git -C "$checkout" fetch -q --depth 1 origin "$MOLTENVK_COMMIT" \
		</dev/null || die "fetch failed: $MOLTENVK_REPO $MOLTENVK_COMMIT"
	bounded "$fetch_timeout" git -C "$checkout" checkout -q FETCH_HEAD </dev/null || die "checkout failed"
fi
rev=$(git -C "$checkout" rev-parse HEAD </dev/null)
[ "$rev" = "$MOLTENVK_COMMIT" ] || die "$checkout is at $rev, expected $MOLTENVK_COMMIT"
src="$work/src-$short-$sdk"
if [ "$(cat "$src/.van-built" 2>/dev/null)" != "$MOLTENVK_COMMIT $MOLTENVK_SETTINGS" ]; then
	rm -rf "$src"
	rsync -a --exclude '.git' "$checkout/" "$src/"
	# the dependencies' clones of an earlier SDK's build (fetchDependencies
	# checks out the pinned revision of a clone it finds, fetching what it
	# lacks); their builds are per SDK (External/build)
	cache="$work/external-$short"
	[ ! -d "$cache" ] || rsync -a "$cache/" "$src/External/"
	echo "fetching MoltenVK $short's dependencies for $sdk"
	# its clones and builds in a clean environment (as the build below);
	# a clone that fails (the network) is tried again, at most 3 times
	n=1
	until (cd "$src" && bounded "$fetch_timeout" env -i PATH="/usr/bin:/bin:/usr/sbin:/sbin" HOME="$HOME" \
		./fetchDependencies "$deps" </dev/null) >"$work/deps-$sdk.log" 2>&1; do
		[ "$n" -lt 3 ] || { tail -30 "$work/deps-$sdk.log" >&2; die "fetchDependencies failed ($work/deps-$sdk.log)"; }
		n=$((n + 1))
		echo "fetchDependencies failed, attempt $n of 3"
	done
	mkdir -p "$cache"
	rsync -a --delete --exclude '/build/' "$src/External/" "$cache/"

	# ---- build ----------------------------------------------------------------------
	echo "building MoltenVK $short for $sdk ($MOLTENVK_SETTINGS)"
	# shellcheck disable=SC2086 # the settings are words
	(cd "$src" && bounded "$build_timeout" env -i PATH="/usr/bin:/bin:/usr/sbin:/sbin" HOME="$HOME" \
		make "$target" $MOLTENVK_SETTINGS </dev/null) >"$work/build-$sdk.log" 2>&1 ||
		{ tail -30 "$work/build-$sdk.log" >&2; die "build failed ($work/build-$sdk.log)"; }
	echo "$MOLTENVK_COMMIT $MOLTENVK_SETTINGS" >"$src/.van-built"
fi

# ---- what the library links of others' code -------------------------------------------
libs=$(cd "$src/External/build/Release" 2>/dev/null && ls -d -- *.xcframework 2>/dev/null |
	sed 's/\.xcframework$//' | LC_ALL=C sort | tr '\n' ' ')
want=$(echo "$MOLTENVK_EXTERNAL_LIBS" | tr ' ' '\n' | grep . | LC_ALL=C sort | tr '\n' ' ')
[ -n "$libs" ] || die "fetchDependencies built no library ($src/External/build/Release)"
[ "$libs" = "$want" ] || die "the build links $libs, MOLTENVK_EXTERNAL_LIBS names $want"

dyn="$src/Package/Release/MoltenVK/dynamic"
case "$sdk" in
macosx) built="$dyn/dylib/macOS/libMoltenVK.dylib" ;;
iphoneos) built="$dyn/MoltenVK.xcframework/ios-arm64/MoltenVK.framework/MoltenVK" ;;
iphonesimulator)
	built=$(ls -d "$dyn"/MoltenVK.xcframework/ios-*simulator/MoltenVK.framework/MoltenVK 2>/dev/null | head -n 1)
	;;
esac
[ -n "$built" ] && [ -f "$built" ] || die "the build left no library for $sdk in $dyn"
strings "$built" | grep -q 'setProvokingVertexMode:' ||
	die "$built lacks Metal's private API (MVK_USE_METAL_PRIVATE_API)"

# ---- install into the prefix ---------------------------------------------------------
stage="$prefix.tmp"
rm -rf "$stage"
mkdir -p "$stage/lib" "$stage/share/moltenvk"
lib="$stage/lib/libMoltenVK.dylib"
if lipo "$built" -verify_arch arm64 x86_64 2>/dev/null; then
	lipo "$built" -thin arm64 -output "$lib"
else
	lipo "$built" -verify_arch arm64 || die "$built has no arm64 slice"
	cp "$built" "$lib"
fi
# (its warning that the signature goes: it is signed anew below)
install_name_tool -id @rpath/libMoltenVK.dylib "$lib" 2>/dev/null
# the changed library is signed anew (ad hoc; an application signs it again)
codesign --force --sign - "$lib" >/dev/null 2>&1 || die "codesign failed for $lib"
cp "$src/LICENSE" "$stage/share/moltenvk/LICENSE"
for notice in $MOLTENVK_NOTICES; do
	name=${notice%%=*} spec=${notice#*=}
	[ -f "$src/$spec" ] || die "no notice $spec in MoltenVK's tree"
	mkdir -p "$stage/share/moltenvk/third_party/$name"
	cp "$src/$spec" "$stage/share/moltenvk/third_party/$name/"
done
cp "$gfx/moltenvk.env" "$stage/share/moltenvk/moltenvk.env"
{
	echo "MOLTENVK_COMMIT=$MOLTENVK_COMMIT"
	echo "MOLTENVK_VERSION=$MOLTENVK_VERSION"
	echo "MOLTENVK_SETTINGS=\"$MOLTENVK_SETTINGS\""
	echo "MOLTENVK_SDK=$sdk"
} >"$stage/share/moltenvk/build.env"
rm -rf "$prefix"
mv "$stage" "$prefix"
echo "build-moltenvk: $prefix"
