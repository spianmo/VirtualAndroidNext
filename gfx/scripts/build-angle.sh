#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds ANGLE with its Metal backend for an Apple host (gfx/README.md,
# Apple hosts): WebKit's ANGLE subset at the revision of gfx/angle.env,
# patched with gfx/patches/angle/*.patch (in name order), built with
# xcodebuild as libEGL.dylib and libGLESv2.dylib, installed into a private
# prefix:
#
#   <prefix>/lib/libEGL.dylib, <prefix>/lib/libGLESv2.dylib
#   <prefix>/include/angle/            ANGLE's public headers
#   <prefix>/share/angle/              LICENSE, angle.env, build.env, patches/
#
# usage: build-angle.sh --work <dir> [--prefix <dir>] [--source <WebKit checkout>]
#            [--sdk macosx|iphoneos|iphonesimulator]
#        build-angle.sh --check-pin
#
# --source takes an existing WebKit checkout at the pinned revision (with
# Source/ThirdParty/ANGLE and Configurations) instead of fetching one; its
# revision is checked when it is a git checkout, and a checkout whose
# files differ from the revision is refused. ANGLE is built with its
# share-group locks (ANGLE_ENABLE_SHARE_CONTEXT_LOCK, ANGLE_ENABLE_CONTEXT_MUTEX),
# which WebKit leaves off (WebKit serializes GL itself) and gfxstream needs
# (many render threads, one share group). The fetch and the build are
# bounded by VAN_GFX_FETCH_TIMEOUT (default 900 s) and VAN_GFX_BUILD_TIMEOUT
# (default 3600 s). Needs Xcode with its Metal toolchain
# (xcodebuild -downloadComponent MetalToolchain).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
gfx=$(cd "$here/.." && pwd)
root=$(cd "$gfx/.." && pwd)
# shellcheck source=../angle.env
. "$gfx/angle.env"

die() {
	echo "build-angle: $*" >&2
	exit 1
}

check_pin() {
	echo "$ANGLE_COMMIT" | grep -Eq '^[0-9a-f]{40}$' || die "ANGLE_COMMIT is not a full commit id"
	case "$ANGLE_REPO" in https://*) ;; *) die "ANGLE_REPO must be https" ;; esac
}

# A bounded command: timeout(1), or the repository's portable one on macOS
bounded() {
	if command -v timeout >/dev/null 2>&1; then timeout "$@"; else "$root/tools/dev/timeout" "$@"; fi
}

sha256_of() { shasum -a 256 "$1" | cut -d' ' -f1; }

angle_patches() {
	for f in "$gfx"/patches/angle/*.patch; do
		[ -f "$f" ] && echo "$f"
	done | LC_ALL=C sort
}
angle_patch_id() {
	if [ -z "$(angle_patches)" ]; then
		echo none
		return
	fi
	ids=$(mktemp)
	angle_patches | while IFS= read -r f; do sha256_of "$f"; done >"$ids"
	sha256_of "$ids" | cut -c1-12
	rm -f "$ids"
}

work= prefix= source= sdk=macosx
while [ $# -gt 0 ]; do
	case "$1" in
	--check-pin)
		check_pin
		echo "pin ok: ANGLE (WebKit) $ANGLE_COMMIT"
		exit 0
		;;
	--work) work=$2; shift 2 ;;
	--prefix) prefix=$2; shift 2 ;;
	--source) source=$2; shift 2 ;;
	--sdk) sdk=$2; shift 2 ;;
	-h | --help) sed -n '3,27p' "$0"; exit 0 ;;
	*) die "unknown argument $1 (see --help)" ;;
	esac
done
[ -n "$work" ] || die "--work <dir> is required"
check_pin
[ "$(uname -s)" = Darwin ] || die "ANGLE's Metal backend builds on macOS only"
case "$sdk" in macosx | iphoneos | iphonesimulator) ;; *) die "bad --sdk $sdk" ;; esac
for tool in xcodebuild git rsync patch shasum; do
	command -v "$tool" >/dev/null 2>&1 || die "$tool not found"
done
fetch_timeout=${VAN_GFX_FETCH_TIMEOUT:-900}
build_timeout=${VAN_GFX_BUILD_TIMEOUT:-3600}

mkdir -p "$work"
work=$(cd "$work" && pwd)
[ -n "$prefix" ] || prefix="$work/prefix-$sdk"
case "$prefix" in /*) ;; *) prefix="$(pwd)/$prefix" ;; esac
short=$(echo "$ANGLE_COMMIT" | cut -c1-12)
patch_id=$(angle_patch_id)

# ---- the source: fetched (sparse, shallow) or copied, then patched ----------------
checkout="$work/webkit-$short"
if [ -z "$source" ] && [ ! -d "$checkout/Source/ThirdParty/ANGLE" ]; then
	rm -rf "$checkout"
	git init -q "$checkout"
	git -C "$checkout" remote add origin "$ANGLE_REPO"
	git -C "$checkout" config core.sparseCheckout true
	printf '/Source/ThirdParty/ANGLE/\n/Configurations/\n/Tools/ccache/\n' >"$checkout/.git/info/sparse-checkout"
	bounded "$fetch_timeout" git -C "$checkout" fetch -q --depth 1 --filter=blob:none origin "$ANGLE_COMMIT" \
		</dev/null || die "fetch failed: $ANGLE_REPO $ANGLE_COMMIT"
	bounded "$fetch_timeout" git -C "$checkout" checkout -q FETCH_HEAD </dev/null || die "checkout failed"
fi
[ -n "$source" ] || source=$checkout
[ -d "$source/Source/ThirdParty/ANGLE" ] && [ -d "$source/Configurations" ] ||
	die "$source is not a WebKit checkout with Source/ThirdParty/ANGLE and Configurations"
if [ -e "$source/.git" ]; then
	rev=$(git -C "$source" rev-parse HEAD </dev/null)
	[ "$rev" = "$ANGLE_COMMIT" ] || die "$source is at $rev, expected $ANGLE_COMMIT"
	[ -z "$(git -C "$source" status --porcelain -- Source/ThirdParty/ANGLE </dev/null)" ] ||
		die "$source has local changes in Source/ThirdParty/ANGLE"
fi
src="$work/src-$short-p$patch_id"
if [ ! -f "$src/.van-extracted" ]; then
	rm -rf "$src" "$src.tmp"
	mkdir -p "$src.tmp/Source/ThirdParty" "$src.tmp/Tools"
	rsync -a --exclude '.git' "$source/Source/ThirdParty/ANGLE" "$src.tmp/Source/ThirdParty/"
	rsync -a "$source/Configurations" "$src.tmp/"
	[ ! -d "$source/Tools/ccache" ] || rsync -a "$source/Tools/ccache" "$src.tmp/Tools/"
	angle_patches | while IFS= read -r p; do
		patch -d "$src.tmp" -p1 --forward --batch --silent <"$p" ||
			die "$(basename "$p") does not apply to ANGLE $short"
	done
	echo "$ANGLE_COMMIT $patch_id" >"$src.tmp/.van-extracted"
	mv "$src.tmp" "$src"
fi

# ---- build --------------------------------------------------------------------------
build="$work/build-$sdk-p$patch_id"
rm -rf "$build"
mkdir -p "$build"
echo "building ANGLE $short for $sdk (patches $patch_id)"
# xcodebuild in a clean environment: WebKit's configurations read many
# variables, and a developer's environment changes the result. The
# deployment targets stay below macOS 14 and iOS 17, from which WebKit's
# configurations define _LIBCPP_ENABLE_ASSERTIONS, which Xcode 26's libc++
# refuses.
(cd "$src/Source/ThirdParty/ANGLE" &&
	bounded "$build_timeout" env -i PATH="/usr/bin:/bin:/usr/sbin:/sbin" HOME="$HOME" \
		xcodebuild archive -archivePath "$build/ANGLE" -scheme ANGLE -sdk "$sdk" -arch arm64 \
		-configuration Release -derivedDataPath "$build/dd" \
		WEBCORE_LIBRARY_DIR=/usr/local/lib NORMAL_UMBRELLA_FRAMEWORKS_DIR="" \
		CODE_SIGNING_ALLOWED=NO GCC_TREAT_WARNINGS_AS_ERRORS=NO \
		DEBUG_DEFINES="NDEBUG ANGLE_ENABLE_SHARE_CONTEXT_LOCK=1 ANGLE_ENABLE_CONTEXT_MUTEX=1" \
		IPHONEOS_DEPLOYMENT_TARGET=15.0 MACOSX_DEPLOYMENT_TARGET=13.0 </dev/null) \
	>"$work/build-$sdk.log" 2>&1 ||
	{ tail -30 "$work/build-$sdk.log" >&2; die "build failed ($work/build-$sdk.log)"; }
lib="$build/ANGLE.xcarchive/Products/usr/local/lib"
for f in libEGL.dylib libGLESv2.dylib; do
	[ -f "$lib/$f" ] || die "$lib/$f was not built"
done

# ---- install into the prefix ---------------------------------------------------------
stage="$prefix.tmp"
rm -rf "$stage"
mkdir -p "$stage/lib" "$stage/include" "$stage/share/angle/patches"
cp "$lib/libEGL.dylib" "$lib/libGLESv2.dylib" "$stage/lib/"
cp -R "$src/Source/ThirdParty/ANGLE/include" "$stage/include/angle"
cp "$src/Source/ThirdParty/ANGLE/LICENSE" "$stage/share/angle/LICENSE"
cp "$gfx/angle.env" "$stage/share/angle/angle.env"
angle_patches | while IFS= read -r p; do cp "$p" "$stage/share/angle/patches/"; done
{
	echo "ANGLE_COMMIT=$ANGLE_COMMIT"
	echo "ANGLE_PATCHES=$patch_id"
	echo "ANGLE_SDK=$sdk"
} >"$stage/share/angle/build.env"
rm -rf "$prefix"
mv "$stage" "$prefix"
rm -rf "$build/dd"
echo "build-angle: $prefix"
