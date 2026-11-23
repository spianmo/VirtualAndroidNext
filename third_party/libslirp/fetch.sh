#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Fetches the pinned libslirp (source.env beside this script), checks the
# archive's SHA-256 and extracts it once into an ignored cache, where
# runtime/CMakeLists.txt finds it (VAN_LIBSLIRP_SOURCE; the default is this
# script's default destination):
#
#   <dest>/dl/<archive>            the download
#   <dest>/<LIBSLIRP_TOP>/          the tree, with .van-pin (the pin it was
#                                   extracted for: version and digest)
#
# usage: fetch.sh [--dest <dir>] [--archive <file>]
#        fetch.sh --check-pin
#
# --dest defaults to <repository>/.build/third_party/libslirp. --archive
# takes the archive from a file instead of the network (checked the same
# way). A tree already extracted for this pin is kept. The download is
# bounded by VAN_THIRD_PARTY_FETCH_TIMEOUT (default 300 s). The last line
# printed is "libslirp: <tree>".
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
# shellcheck source=source.env
. "$here/source.env"

die() {
	echo "fetch libslirp: $*" >&2
	exit 1
}

check_pin() {
	echo "$LIBSLIRP_VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' ||
		die "LIBSLIRP_VERSION is not a release version"
	echo "$LIBSLIRP_ARCHIVE_SHA256" | grep -Eq '^[0-9a-f]{64}$' ||
		die "LIBSLIRP_ARCHIVE_SHA256 is not a SHA-256 digest"
	case "$LIBSLIRP_ARCHIVE_URL" in
	https://*"/v$LIBSLIRP_VERSION/"*) ;;
	*) die "LIBSLIRP_ARCHIVE_URL must be https and name the tag v$LIBSLIRP_VERSION" ;;
	esac
	[ "$LIBSLIRP_TOP" = "libslirp-v$LIBSLIRP_VERSION" ] ||
		die "LIBSLIRP_TOP must be libslirp-v$LIBSLIRP_VERSION"
}

sha256_of() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d' ' -f1
	else
		shasum -a 256 "$1" | cut -d' ' -f1
	fi
}

bounded() {
	# GNU timeout, or the repository's own on macOS
	if command -v timeout >/dev/null 2>&1; then
		timeout "$@"
	else
		"$root/tools/dev/timeout" "$@"
	fi
}

dest=$root/.build/third_party/libslirp
archive=
while [ $# -gt 0 ]; do
	case "$1" in
	--dest) [ $# -ge 2 ] || die "--dest needs a directory"; dest=$2; shift 2 ;;
	--archive) [ $# -ge 2 ] || die "--archive needs a file"; archive=$2; shift 2 ;;
	--check-pin) check_pin; echo "libslirp pin: $LIBSLIRP_VERSION $LIBSLIRP_ARCHIVE_SHA256"; exit 0 ;;
	*) die "unknown argument $1" ;;
	esac
done
check_pin

pin_text="LIBSLIRP_VERSION=$LIBSLIRP_VERSION
LIBSLIRP_ARCHIVE_SHA256=$LIBSLIRP_ARCHIVE_SHA256"
tree=$dest/$LIBSLIRP_TOP
if [ -f "$tree/.van-pin" ] && [ "$(cat "$tree/.van-pin")" = "$pin_text" ]; then
	echo "libslirp: $tree"
	exit 0
fi

mkdir -p "$dest/dl"
file=$dest/dl/$LIBSLIRP_TOP.tar.gz
if [ -n "$archive" ]; then
	[ -f "$archive" ] || die "$archive does not exist"
	cp "$archive" "$file.part"
else
	t=${VAN_THIRD_PARTY_FETCH_TIMEOUT:-300}
	echo "fetching $LIBSLIRP_ARCHIVE_URL" >&2
	bounded "$t" curl -fsSL --max-time "$t" -o "$file.part" "$LIBSLIRP_ARCHIVE_URL" </dev/null ||
		{ rm -f "$file.part"; die "download failed"; }
fi
got=$(sha256_of "$file.part")
if [ "$got" != "$LIBSLIRP_ARCHIVE_SHA256" ]; then
	rm -f "$file.part"
	die "the archive's SHA-256 is $got, the pin's $LIBSLIRP_ARCHIVE_SHA256"
fi
mv "$file.part" "$file"

tmp=$dest/.extract.$$
rm -rf "$tmp"
mkdir -p "$tmp"
trap 'rm -rf "$tmp"' EXIT
tar -xzf "$file" -C "$tmp" --no-same-owner </dev/null || die "cannot extract $file"
[ -f "$tmp/$LIBSLIRP_TOP/src/libslirp.h" ] || die "$file has no $LIBSLIRP_TOP/src/libslirp.h"
grep -q "version : '$LIBSLIRP_VERSION'" "$tmp/$LIBSLIRP_TOP/meson.build" ||
	die "$file is not libslirp $LIBSLIRP_VERSION"
printf '%s\n' "$pin_text" >"$tmp/$LIBSLIRP_TOP/.van-pin"
rm -rf "$tree"
mv "$tmp/$LIBSLIRP_TOP" "$tree"
echo "libslirp: $tree"
