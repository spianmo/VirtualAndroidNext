#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# /init of the K1 boot test rootfs (busybox sh). Prints one
# "K1-MARKER: <name>" line per passed step, "K1-MARKER: FAIL <name>" for a
# failed one, then powers off. kernel/tests/run-boot-test.sh checks the
# markers.
export PATH=/bin

failed=0
mark() { echo "K1-MARKER: $1"; }
fail() { echo "K1-MARKER: FAIL $1"; failed=1; }
check() {
	name=$1
	shift
	if "$@"; then mark "$name"; else fail "$name"; fi
}

mark init-start
check mount-proc mount -t proc proc /proc
check mount-sys mount -t sysfs sysfs /sys
check mount-tmp mount -t tmpfs tmpfs /tmp
# devtmpfs is mounted on /dev by the kernel (CONFIG_DEVTMPFS_MOUNT)
check dev-nodes test -c /dev/null -a -c /dev/console

uname -a
check uname [ "$(uname -m)" = aarch64 ]

cat /proc/cpuinfo
check cpuinfo grep -q '^Features.*: fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid asimdrdm jscvt lrcpc sha3 asimddp sha512$' /proc/cpuinfo

ls /
check ls-root [ -n "$(ls / | grep '^init$')" ]

# fork/exec: 300 external commands and pipelines
i=0
while [ $i -lt 300 ]; do
	/bin/true || break
	i=$((i + 1))
done
check fork-exec-loop [ $i -eq 300 ]
check pipeline-sort [ "$(seq 1 20000 | sort -rn | head -n 1)" = 20000 ]
check pipeline-md5 [ "$(seq 1 10000 | md5sum)" = "72d4ff27a28afbc066d5804999d5a504  -" ]

# signals: a trap on the shell itself, and a killed child
got=0
trap 'got=1' USR1
kill -USR1 $$
check signal-trap [ $got -eq 1 ]
trap - USR1
sleep 30 &
child=$!
kill -TERM $child
wait $child
status=$?
check signal-kill-child [ $status -eq 143 ]

# pipes: 1 MiB through a pipe, and a FIFO between two processes
check pipe-throughput [ "$(dd if=/dev/zero bs=4096 count=256 2>/dev/null | wc -c)" -eq 1048576 ]
mkfifo /tmp/fifo
(echo through-fifo > /tmp/fifo) &
check pipe-fifo [ "$(cat /tmp/fifo)" = through-fifo ]
wait

# floating point in awk, and the root filesystem read/write
check awk-fp [ "$(awk 'BEGIN { x = 1.5; for (i = 0; i < 10; i++) x *= 1.5; printf "%.4f", x }')" = 86.4976 ]
echo k1-rootfs-write > /k1-write-test && sync
check rootfs-write [ "$(cat /k1-write-test)" = k1-rootfs-write ]
rm -f /k1-write-test

# user-ABI checks (registers, signal frames, faults, restarts, threads, ptrace)
check k1test /bin/k1test --expect-hwcap 0x32bfff

if [ $failed -eq 0 ]; then mark all-passed; else echo "K1-MARKER: SOME-FAILED"; fi
mark poweroff
sync
poweroff -f
