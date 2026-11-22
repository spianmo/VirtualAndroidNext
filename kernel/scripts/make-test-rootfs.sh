#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Create the ext4 rootfs image of the K1 boot test on an aarch64 Linux host:
# a static busybox with its applet links, /bin/k1test, /bin/k2test and
# /bin/smptest (kernel/tests/k1test.c, k2test.c and smptest.c, built static with the host
# compiler), kernel/tests/init.sh as /init, and the busybox applet cases
# (kernel/tests/applets.sh) with their output on this host.
#
#   make-test-rootfs.sh --out <image> [--work <dir>] [--busybox <file>]
#                       [--size-mb N] [--android-sysroot <dir>]
#                       [--suite common|android|board]
#
# Without --busybox, the busybox-static package that kernel/tests/rootfs.env
# pins (version and sha256) is fetched with "apt-get download" into
# <work>/dl, checked, and unpacked with dpkg -x (no root needed). The image
# is checked with e2fsck -fn.
#
# --android-sysroot <dir> (an Android root made by
# engine/harness/tools/make_android_sysroot.py) adds the image's toybox and
# mksh (/system/bin/sh) with linker64 and the libraries they need under
# /android (scripts/android-subset.py), and their output on this host,
# through the image's own linker64, in /etc/android/ (default size 160 MB).
#
# --suite android (needs --android-sysroot) also builds the Android suite's
# tests (kernel/tests/k3/*.c, static) into /bin, installs
# kernel/tests/k3/k3.sh as /etc/k3.sh (init.sh sources it) and copies the
# tethering APEX's BPF objects to /android/bpf (default size 384 MB).
#
# --suite board builds the board suite's device checks
# (kernel/tests/k4/k4test.c, static) into /bin and installs
# kernel/tests/k4/k4.sh as /etc/k4.sh (init.sh sources it).
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)
# shellcheck source=../tests/rootfs.env
. "$kroot/tests/rootfs.env"

out= work= busybox= size_mb= android_sysroot= suite=common
while [ $# -gt 0 ]; do
	case $1 in
	--out) out=$2; shift 2 ;;
	--work) work=$2; shift 2 ;;
	--busybox) busybox=$2; shift 2 ;;
	--size-mb) size_mb=$2; shift 2 ;;
	--android-sysroot) android_sysroot=$2; shift 2 ;;
	--suite) suite=$2; shift 2 ;;
	*) echo "make-test-rootfs: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$out" ] || { echo "usage: make-test-rootfs.sh --out <image> [--work <dir>] [--busybox <file>] [--size-mb N] [--android-sysroot <dir>] [--suite common|android|board]" >&2; exit 2; }
case $suite in
common|board) ;;
android)
	[ -n "$android_sysroot" ] ||
		{ echo "make-test-rootfs: --suite android needs --android-sysroot" >&2; exit 2; }
	size_mb=${size_mb:-384} ;;
*) echo "make-test-rootfs: --suite is common, android or board" >&2; exit 2 ;;
esac
if [ -n "$android_sysroot" ]; then
	[ -d "$android_sysroot/system/bin" ] ||
		{ echo "make-test-rootfs: $android_sysroot is not an Android root" >&2; exit 2; }
	android_sysroot=$(cd "$android_sysroot" && pwd)
	size_mb=${size_mb:-160}
fi
size_mb=${size_mb:-64}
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

for t in k1test k2test smptest; do
	timeout 300 ${CC:-gcc} -static -O2 -Wall -Wextra -Werror -pthread \
		-o "$root/bin/$t" "$kroot/tests/$t.c" </dev/null
done
install -m 0755 "$kroot/tests/init.sh" "$root/init"

# The applet cases and their output with this busybox on this host
install -m 0644 "$kroot/tests/applets.sh" "$root/etc/applets.sh"
rm -rf "$work/applets"
mkdir -p "$work/applets"
timeout 300 "$root/bin/busybox" sh "$kroot/tests/applets.sh" "$root/bin/busybox" \
	"$work/applets" >"$root/etc/applets.expected" 2>&1 </dev/null ||
	{ echo "make-test-rootfs: the applet cases fail natively" >&2; exit 1; }
if [ -n "$android_sysroot" ]; then
	a=$root/android
	timeout 300 python3 -I -B "$here/android-subset.py" --root "$android_sysroot" \
		--out "$a" system/bin/toybox system/bin/sh </dev/null
	mkdir -p "$a/dev" "$a/proc" "$a/sys" "$a/tmp" "$root/etc/android"
	# The guest's /init runs the same commands in a chroot to /android.
	libs="$a/apex/com.android.runtime/lib64/bionic:$a/system/lib64:$a/apex/com.android.runtime/lib64"
	toybox() {
		(cd "$a" && timeout 120 env -i PATH=/system/bin TZ=UTC LD_LIBRARY_PATH="$libs" \
			"$a/apex/com.android.runtime/bin/linker64" "$a/system/bin/toybox" "$@" \
			</dev/null 2>/dev/null)
	}
	toybox ls -l system/bin | grep -v '^total' >"$root/etc/android/ls.expected"
	toybox sha256sum system/bin/toybox system/bin/sh \
		apex/com.android.runtime/lib64/bionic/libc.so >"$root/etc/android/sha256sum.expected"
	for f in ls sha256sum; do
		[ -s "$root/etc/android/$f.expected" ] ||
			{ echo "make-test-rootfs: toybox $f gave no output natively" >&2; exit 1; }
	done
fi

if [ "$suite" = android ]; then
	k3=$kroot/tests/k3
	for t in k3binder k3ashmem k3module k3tagged k3dm k3misc; do
		timeout 300 ${CC:-gcc} -static -O2 -Wall -Wextra -Werror -pthread \
			-o "$root/bin/$t" "$k3/$t.c" </dev/null
	done
	timeout 300 ${CC:-gcc} -static -O2 -Wall -Wextra -Werror -pthread \
		-o "$root/bin/k3bpf" "$k3/k3bpf.c" "$k3/k3bpf_android.c" </dev/null
	install -m 0644 "$k3/k3.sh" "$root/etc/k3.sh"
	# the BPF programs the tethering module's netbpfload loads
	bpf=$android_sysroot/apex/com.android.tethering/etc/bpf/mainline
	mkdir -p "$root/android/bpf"
	for o in netd.o netd@funcs.o offload.o clatd.o dscpPolicy.o dscpPolicy@funcs.o test.o; do
		[ -f "$bpf/$o" ] || { echo "make-test-rootfs: no $bpf/$o" >&2; exit 1; }
		install -m 0644 "$bpf/$o" "$root/android/bpf/$o"
	done
fi

if [ "$suite" = board ]; then
	timeout 300 ${CC:-gcc} -static -O2 -Wall -Wextra -Werror \
		-o "$root/bin/k4test" "$kroot/tests/k4/k4test.c" </dev/null
	install -m 0644 "$kroot/tests/k4/k4.sh" "$root/etc/k4.sh"
fi

echo "root:x:0:0:root:/root:/bin/sh" > "$root/etc/passwd"
echo "root:x:0:" > "$root/etc/group"

rm -f "$out"
timeout 300 mke2fs -q -F -t ext4 -L k1root -d "$root" "$out" "${size_mb}M" </dev/null
timeout 300 e2fsck -fn "$out" >/dev/null </dev/null
echo "make-test-rootfs: $out"
