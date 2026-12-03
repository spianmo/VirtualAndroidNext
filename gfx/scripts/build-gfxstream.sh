#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Fetches the pinned gfxstream (gfx/source.env), applies gfx/patches/*.patch
# (in name order), builds its host renderer library and installs what
# libvan_gfx needs into a private prefix:
#
#   <prefix>/lib/libgfxstream_backend.so (Linux), .dylib (macOS, iOS)
#   <prefix>/lib/libGLESv2.dylib       ANGLE (with its EGL) beside it
#                                      (Apple hosts, --angle)
#   <prefix>/include/render-utils/, <prefix>/include/gfxstream/host/
#                                      the RenderLib API headers
#   <prefix>/share/gfxstream/          LICENSE, third_party/<name>/LICENSE*,
#                                      source.env, build.env, patches/
#   <prefix>/share/angle/              ANGLE's LICENSE, third_party/ (the
#                                      notices of code it compiles in) and
#                                      build.env (--angle)
#   <prefix>/lib/libMoltenVK.dylib     MoltenVK beside it (Apple hosts, --moltenvk)
#   <prefix>/share/moltenvk/           MoltenVK's LICENSE, third_party/ and
#                                      build.env (--moltenvk)
#
# usage: build-gfxstream.sh --work <dir> [--prefix <dir>] [--jobs <n>]
#            [--archive <file>] [--cc <cc>] [--cxx <c++>]
#            [--build-type Release|RelWithDebInfo|Debug] [--angle <ANGLE prefix>]
#            [--moltenvk <MoltenVK prefix>] [--sdk macosx|iphoneos|iphonesimulator]
#        build-gfxstream.sh --check-pin
#
# Layout of <work>: dl/ (the archive), src-<commit>-p<patches>/ (extracted
# and patched once per patch set), build-<build type>-p<patches>/ (CMake,
# incremental; build-<build type>-<sdk>-p<patches>/ for iOS); the prefix
# defaults to <work>/prefix (<work>/prefix-<sdk> for iOS). <patches> is the patch
# set's id (gfx_patch_id below, also in build.env as GFXSTREAM_PATCHES;
# gfx/CMakeLists.txt builds libvan_gfx only on a prefix with the same id).
# Linux aarch64 and macOS arm64. On macOS gfx/patches/apple/*.patch follow
# (in name order, part of the patch set's id there), and --angle names the
# prefix of gfx/scripts/build-angle.sh, whose libraries are installed beside
# the renderer (it loads them from its own directory). --sdk iphoneos or
# iphonesimulator (on macOS) cross-compiles for iOS arm64 (deployment target
# 17.4, as the application) with CMake's iOS support and Apple's clang,
# with gfx/patches/ios/*.patch after the Apple ones (part of the id); --angle
# then names ANGLE built for the same SDK (build-angle.sh --sdk). --moltenvk
# names the prefix of gfx/scripts/build-moltenvk.sh for the same SDK, whose
# library is installed beside the renderer (the renderer's Vulkan). Ninja runs with
# --jobs (default: the CPU count), at most 16 (the shared build server's
# limit). The download, the configure and the build are bounded by
# VAN_GFX_FETCH_TIMEOUT (default 600 s), VAN_GFX_CONFIGURE_TIMEOUT (default
# 600 s) and VAN_GFX_BUILD_TIMEOUT (default 3600 s).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
gfx=$(cd "$here/.." && pwd)
# shellcheck source=../source.env
. "$gfx/source.env"

die() {
	echo "build-gfxstream: $*" >&2
	exit 1
}

check_pin() {
	echo "$GFXSTREAM_COMMIT" | grep -Eq '^[0-9a-f]{40}$' ||
		die "GFXSTREAM_COMMIT is not a full commit id"
	echo "$GFXSTREAM_ARCHIVE_SHA256" | grep -Eq '^[0-9a-f]{64}$' ||
		die "GFXSTREAM_ARCHIVE_SHA256 is not a SHA-256 digest"
	case "$GFXSTREAM_ARCHIVE_URL" in
	https://*"$GFXSTREAM_COMMIT"*) ;;
	*) die "GFXSTREAM_ARCHIVE_URL must be https and name the commit" ;;
	esac
	echo "$GFXSTREAM_COMMIT_DATE" | grep -Eq '^[0-9]{4}-[0-9]{2}-[0-9]{2}$' ||
		die "GFXSTREAM_COMMIT_DATE is not YYYY-MM-DD"
}

sha256_of() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d' ' -f1
	else
		shasum -a 256 "$1" | cut -d' ' -f1
	fi
}

# The patch set's id: the first 12 hex digits of the SHA-256 of the lines
# "<SHA-256 of the patch>" of gfx/patches/*.patch in name order, then on
# macOS of gfx/patches/apple/*.patch in name order, for an iOS SDK then of
# gfx/patches/ios/*.patch in name order ("none" without
# patches).
gfx_patches() {
	for f in "$gfx"/patches/*.patch; do
		[ -f "$f" ] && echo "$f"
	done | LC_ALL=C sort
	if [ "$(uname -s)" = Darwin ]; then
		for f in "$gfx"/patches/apple/*.patch; do
			[ -f "$f" ] && echo "$f"
		done | LC_ALL=C sort
	fi
	if [ "${ios:-no}" = yes ]; then
		for f in "$gfx"/patches/ios/*.patch; do
			[ -f "$f" ] && echo "$f"
		done | LC_ALL=C sort
	fi
}
# A bounded command: timeout(1), or the repository's portable one on macOS
bounded() {
	if command -v timeout >/dev/null 2>&1; then timeout "$@"; else "$gfx/../tools/dev/timeout" "$@"; fi
}
gfx_patch_id() {
	if [ -z "$(gfx_patches)" ]; then
		echo none
		return
	fi
	ids=$(mktemp)
	gfx_patches | while IFS= read -r f; do sha256_of "$f"; done >"$ids"
	sha256_of "$ids" | cut -c1-12
	rm -f "$ids"
}

work= prefix= jobs= archive= cc= cxx= build_type=Release angle= moltenvk= sdk=
while [ $# -gt 0 ]; do
	case "$1" in
	--check-pin)
		check_pin
		echo "pin ok: gfxstream $GFXSTREAM_COMMIT ($GFXSTREAM_COMMIT_DATE)"
		exit 0
		;;
	--work) work=$2; shift 2 ;;
	--prefix) prefix=$2; shift 2 ;;
	--jobs) jobs=$2; shift 2 ;;
	--archive) archive=$2; shift 2 ;;
	--cc) cc=$2; shift 2 ;;
	--cxx) cxx=$2; shift 2 ;;
	--build-type) build_type=$2; shift 2 ;;
	--angle) angle=$2; shift 2 ;;
	--moltenvk) moltenvk=$2; shift 2 ;;
	--sdk) sdk=$2; shift 2 ;;
	-h | --help) sed -n '3,48p' "$0"; exit 0 ;;
	*) die "unknown argument $1 (see --help)" ;;
	esac
done
[ -n "$work" ] || die "--work <dir> is required"
check_pin
case "$(uname -s)" in
Linux) libname=libgfxstream_backend.so ;;
Darwin) libname=libgfxstream_backend.dylib ;;
*) die "only Linux and macOS hosts are supported" ;;
esac
case "$sdk" in
'') ;;
macosx | iphoneos | iphonesimulator)
	[ "$(uname -s)" = Darwin ] || die "--sdk is for macOS hosts"
	;;
*) die "bad --sdk $sdk" ;;
esac
# the iOS SDKs cross-compile: their own build tree and prefix
sdk_name=$sdk
[ -n "$sdk_name" ] || { [ "$(uname -s)" = Darwin ] && sdk_name=macosx || sdk_name=linux; }
ios=no
case "$sdk" in iphoneos | iphonesimulator) ios=yes ;; esac
if [ -n "$angle" ]; then
	[ "$(uname -s)" = Darwin ] || die "--angle is for macOS"
	[ -f "$angle/lib/libGLESv2.dylib" ] && [ -d "$angle/share/angle/third_party" ] ||
		die "$angle has no lib/libGLESv2.dylib or share/angle/third_party (gfx/scripts/build-angle.sh)"
	angle=$(cd "$angle" && pwd)
	# ANGLE for the same SDK (a macOS prefix may predate ANGLE_SDK)
	angle_sdk=$(sed -n 's/^ANGLE_SDK=//p' "$angle/share/angle/build.env" 2>/dev/null)
	if [ "$angle_sdk" != "$sdk_name" ] && { [ -n "$angle_sdk" ] || [ "$ios" = yes ]; }; then
		die "$angle is ANGLE for '${angle_sdk:-macosx}', not $sdk_name (build-angle.sh --sdk $sdk_name)"
	fi
fi
if [ -n "$moltenvk" ]; then
	[ "$(uname -s)" = Darwin ] || die "--moltenvk is for macOS"
	[ -f "$moltenvk/lib/libMoltenVK.dylib" ] && [ -d "$moltenvk/share/moltenvk/third_party" ] ||
		die "$moltenvk has no lib/libMoltenVK.dylib or share/moltenvk/third_party (gfx/scripts/build-moltenvk.sh)"
	moltenvk=$(cd "$moltenvk" && pwd)
	moltenvk_sdk=$(sed -n 's/^MOLTENVK_SDK=//p' "$moltenvk/share/moltenvk/build.env" 2>/dev/null)
	[ "$moltenvk_sdk" = "$sdk_name" ] ||
		die "$moltenvk is MoltenVK for '${moltenvk_sdk:-?}', not $sdk_name (build-moltenvk.sh --sdk $sdk_name)"
fi
case "$build_type" in Release | RelWithDebInfo | Debug) ;; *) die "bad --build-type $build_type" ;; esac
for tool in cmake ninja curl tar gzip patch; do
	command -v "$tool" >/dev/null 2>&1 || die "$tool not found"
done
if [ -z "$cc" ]; then
	if command -v clang >/dev/null 2>&1; then cc=clang; else cc=cc; fi
fi
if [ -z "$cxx" ]; then
	if command -v clang++ >/dev/null 2>&1; then cxx=clang++; else cxx=c++; fi
fi
[ -n "$jobs" ] || jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
case "$jobs" in '' | *[!0-9]* | 0*) die "--jobs must be a positive integer, not '$jobs'" ;; esac
[ "$jobs" -le 16 ] || jobs=16
fetch_timeout=${VAN_GFX_FETCH_TIMEOUT:-600}
configure_timeout=${VAN_GFX_CONFIGURE_TIMEOUT:-600}
build_timeout=${VAN_GFX_BUILD_TIMEOUT:-3600}

mkdir -p "$work"
work=$(cd "$work" && pwd)
if [ -z "$prefix" ]; then
	if [ "$ios" = yes ]; then prefix="$work/prefix-$sdk"; else prefix="$work/prefix"; fi
fi
case "$prefix" in /*) ;; *) prefix="$(pwd)/$prefix" ;; esac
short=$(echo "$GFXSTREAM_COMMIT" | cut -c1-12)
t0=$(date +%s)

# ---- fetch and verify --------------------------------------------------------
if [ -z "$archive" ]; then
	mkdir -p "$work/dl"
	archive="$work/dl/gfxstream-$short.tar.gz"
	if [ ! -f "$archive" ] || [ "$(sha256_of "$archive")" != "$GFXSTREAM_ARCHIVE_SHA256" ]; then
		echo "fetching gfxstream $GFXSTREAM_COMMIT"
		rm -f "$archive.part"
		bounded "$fetch_timeout" curl -fsSL --retry 3 --connect-timeout 30 \
			-o "$archive.part" "$GFXSTREAM_ARCHIVE_URL" ||
			die "download failed: $GFXSTREAM_ARCHIVE_URL"
		mv "$archive.part" "$archive"
	fi
fi
[ -f "$archive" ] || die "archive $archive not found"
digest=$(sha256_of "$archive")
[ "$digest" = "$GFXSTREAM_ARCHIVE_SHA256" ] ||
	die "archive digest $digest, expected $GFXSTREAM_ARCHIVE_SHA256"
if command -v git >/dev/null 2>&1; then
	recorded=$(gzip -dc "$archive" | git get-tar-commit-id 2>/dev/null || true)
	[ -z "$recorded" ] || [ "$recorded" = "$GFXSTREAM_COMMIT" ] ||
		die "archive records commit $recorded, expected $GFXSTREAM_COMMIT"
fi
t1=$(date +%s)

# ---- extract and patch (once per patch set, into a fresh directory) -------------
patch_id=$(gfx_patch_id)
src="$work/src-$short-p$patch_id"
if [ ! -f "$src/.van-extracted" ]; then
	rm -rf "$src" "$src.tmp"
	mkdir -p "$src.tmp"
	tar -xzf "$archive" -C "$src.tmp" --strip-components=1
	[ -f "$src.tmp/host/include/render-utils/RenderLib.h" ] ||
		die "archive has no host/include/render-utils/RenderLib.h"
	gfx_patches >"$src.tmp.list"
	while IFS= read -r p; do
		patch -d "$src.tmp" -p1 --forward --batch --silent --no-backup-if-mismatch <"$p" ||
			die "$(basename "$p") does not apply to gfxstream $short"
	done <"$src.tmp.list"
	rm -f "$src.tmp.list"
	echo "$GFXSTREAM_COMMIT $patch_id" >"$src.tmp/.van-extracted"
	mv "$src.tmp" "$src"
fi

# ---- configure and build ---------------------------------------------------------
tag=
[ "$ios" = no ] || tag="-$sdk"
if [ "$ios" = yes ]; then
	build="$work/build-$build_type-$sdk-p$patch_id"
else
	build="$work/build-$build_type-p$patch_id"
fi
# On Linux the standalone build uses the X11/xcb headers gfxstream bundles;
# no system X11 development packages are needed. The Vulkan decoder is
# always built at this revision; van_gfx keeps it off at run time.
if [ "$(uname -s)" = Linux ]; then
	set -- "-DCMAKE_C_FLAGS=-I$src/third_party/x11/include" \
		"-DCMAKE_CXX_FLAGS=-I$src/third_party/xcb/include -I$src/third_party/x11/include"
elif [ "$ios" = yes ]; then
	# Apple's clang for the iOS SDK (not a clang on PATH)
	cc=$(xcrun --sdk "$sdk" --find clang)
	cxx=$(xcrun --sdk "$sdk" --find clang++)
	set -- -DCMAKE_SYSTEM_NAME=iOS "-DCMAKE_OSX_SYSROOT=$sdk" -DCMAKE_OSX_ARCHITECTURES=arm64 \
		-DCMAKE_OSX_DEPLOYMENT_TARGET=17.4 -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER
else
	set --
fi
bounded "$configure_timeout" cmake -S "$src" -B "$build" -G Ninja -Wno-dev \
	-DCMAKE_BUILD_TYPE="$build_type" \
	-DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx" "$@" \
	>"$work/configure-$build_type$tag.log" 2>&1 ||
	{ tail -20 "$work/configure-$build_type$tag.log" >&2; die "configure failed ($work/configure-$build_type$tag.log)"; }
t2=$(date +%s)
bounded "$build_timeout" ninja -C "$build" -j "$jobs" gfxstream_backend \
	>"$work/build-$build_type$tag.log" 2>&1 ||
	{ tail -30 "$work/build-$build_type$tag.log" >&2; die "build failed ($work/build-$build_type$tag.log)"; }
t3=$(date +%s)
lib="$build/$libname"
[ -f "$lib" ] || die "$lib was not built"

# ---- install into the prefix -------------------------------------------------------
stage="$prefix.tmp"
rm -rf "$stage"
mkdir -p "$stage/lib" "$stage/include" "$stage/share/gfxstream/third_party"
cp "$lib" "$stage/lib/"
cp -R "$src/host/include/." "$stage/include/"
cp -R "$src/host/features/include/." "$stage/include/"
cp "$src/LICENSE" "$stage/share/gfxstream/LICENSE"
for dir in "$src"/third_party/*/; do
	name=$(basename "$dir")
	for f in "$dir"LICENSE* "$dir"COPYING*; do
		[ -f "$f" ] || continue
		mkdir -p "$stage/share/gfxstream/third_party/$name"
		cp "$f" "$stage/share/gfxstream/third_party/$name/"
	done
done
cp "$gfx/source.env" "$stage/share/gfxstream/source.env"
if [ -n "$angle" ]; then
	cp "$angle/lib/libGLESv2.dylib" "$stage/lib/"
	mkdir -p "$stage/share/angle"
	cp "$angle/share/angle/LICENSE" "$angle/share/angle/build.env" "$stage/share/angle/"
	cp -R "$angle/share/angle/third_party" "$stage/share/angle/"
fi
if [ -n "$moltenvk" ]; then
	cp "$moltenvk/lib/libMoltenVK.dylib" "$stage/lib/"
	mkdir -p "$stage/share/moltenvk"
	cp "$moltenvk/share/moltenvk/LICENSE" "$moltenvk/share/moltenvk/build.env" "$stage/share/moltenvk/"
	cp -R "$moltenvk/share/moltenvk/third_party" "$stage/share/moltenvk/"
fi
mkdir -p "$stage/share/gfxstream/patches"
gfx_patches | while IFS= read -r p; do cp "$p" "$stage/share/gfxstream/patches/"; done
{
	echo "GFXSTREAM_COMMIT=$GFXSTREAM_COMMIT"
	echo "GFXSTREAM_ARCHIVE_SHA256=$digest"
	echo "GFXSTREAM_PATCHES=$patch_id"
	echo "BUILD_TYPE=$build_type"
	echo "GFXSTREAM_SDK=$sdk_name"
	echo "CC=\"$($cc --version | head -1)\""
	echo "CXX=\"$($cxx --version | head -1)\""
	echo "BUILT_UTC=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} >"$stage/share/gfxstream/build.env"
rm -rf "$prefix"
mv "$stage" "$prefix"
t4=$(date +%s)

echo "gfxstream $short, patches $patch_id ($build_type, $cc): $prefix"
echo "  fetch+verify $((t1 - t0)) s, configure $((t2 - t1)) s, build $((t3 - t2)) s, install $((t4 - t3)) s"
