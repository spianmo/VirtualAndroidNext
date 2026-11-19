#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Create the ext4 rootfs image of the K1 boot test on an aarch64 Linux host:
# a static busybox with its applet links, /bin/k1test (kernel/tests/k1test.c,
# built static with the host compiler) and kernel/tests/init.sh as /init.
#
#   make-test-rootfs.sh --out <image> [--work <dir>] [--busybox <file>]
#                       [--size-mb N]
#
# Without --busybox, the busybox-static package that kernel/tests/rootfs.env
# pins (version and sha256) is fetched with "apt-get download" into
# <work>/dl, checked, and unpacked with dpkg -x (no root needed). The image
# is checked with e2fsck -fn.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)
# shellcheck source=../tests/rootfs.env
. "$kroot/tests/rootfs.env"

out= work= busybox= size_mb=64
while [ $# -gt 0 ]; do
	case $1 in
	--out) out=$2; shift 2 ;;
	--work) work=$2; shift 2 ;;
	--busybox) busybox=$2; shift 2 ;;
	--size-mb) size_mb=$2; shift 2 ;;
	*) echo "make-test-rootfs: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$out" ] || { echo "usage: make-test-rootfs.sh --out <image> [--work <dir>] [--busybox <file>] [--size-mb N]" >&2; exit 2; }
[ "$(uname -m)" = aarch64 ] || { echo "make-test-rootfs: needs an aarch64 Linux host" >&2; exit 2; }
mkdir -p "$(dirname "$out")"
out=$(cd "$(dirname "$out")" && pwd)/$(basename "$out")
work=${work:-$out.work}
mkdir -p "$work"
work=$(cd "$work" && pwd)

if [ -z "$busybox" ]; then
	mkdir -p "$work/dl"
	# apt names the file with the epoch colon escaped
	deb=$work/dl/${BUSYBOX_DEB_PACKAGE}_$(printf '%s' "$BUSYBOX_DEB_VERSION" | sed 's/:/%3a/')_arm64.deb
	if [ ! -f "$deb" ]; then
		(cd "$work/dl" && timeout 300 apt-get download \
			"$BUSYBOX_DEB_PACKAGE=$BUSYBOX_DEB_VERSION" </dev/null) ||
			{ echo "make-test-rootfs: cannot download $BUSYBOX_DEB_PACKAGE=$BUSYBOX_DEB_VERSION (pass --busybox)" >&2; exit 1; }
	fi
	if ! echo "$BUSYBOX_DEB_SHA256  $deb" | sha256sum -c --quiet - >/dev/null 2>&1; then
		echo "make-test-rootfs: $deb does not match BUSYBOX_DEB_SHA256; removed" >&2
		rm -f "$deb"
		exit 1
	fi
	rm -rf "$work/busybox-pkg"
	timeout 300 dpkg -x "$deb" "$work/busybox-pkg" </dev/null
	busybox=$(find "$work/busybox-pkg" -type f -name busybox | head -n 1)
	[ -n "$busybox" ] || { echo "make-test-rootfs: no busybox in $deb" >&2; exit 1; }
	echo "make-test-rootfs: busybox from $(basename "$deb")"
fi

# A static AArch64 executable: no program interpreter.
readelf -h "$busybox" | grep -q 'Machine:.*AArch64' ||
	{ echo "make-test-rootfs: $busybox is not an AArch64 ELF" >&2; exit 1; }
if readelf -l "$busybox" | grep -q INTERP; then
	echo "make-test-rootfs: $busybox is not static" >&2
	exit 1
fi

root=$work/root
rm -rf "$root"
mkdir -p "$root"/bin "$root"/dev "$root"/proc "$root"/sys "$root"/tmp \
	"$root"/mnt "$root"/root "$root"/etc
install -m 0755 "$busybox" "$root/bin/busybox"
for applet in $("$root/bin/busybox" --list); do
	[ "$applet" = busybox ] || ln -sf busybox "$root/bin/$applet"
done

timeout 300 ${CC:-gcc} -static -O2 -Wall -Wextra -Werror -pthread \
	-o "$root/bin/k1test" "$kroot/tests/k1test.c" </dev/null
install -m 0755 "$kroot/tests/init.sh" "$root/init"
echo "root:x:0:0:root:/root:/bin/sh" > "$root/etc/passwd"
echo "root:x:0:" > "$root/etc/group"

rm -f "$out"
timeout 300 mke2fs -q -F -t ext4 -L k1root -d "$root" "$out" "${size_mb}M" </dev/null
timeout 300 e2fsck -fn "$out" >/dev/null </dev/null
echo "make-test-rootfs: $out"
