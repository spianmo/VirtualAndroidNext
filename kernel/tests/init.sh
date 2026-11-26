#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# /init of the K1 boot test rootfs (busybox sh). Prints one
# "K1-MARKER: <name>" line per passed step, "K1-MARKER: FAIL <name>" for a
# failed one, and "K1-TIME: <name> <seconds>" for timed steps, then powers
# off. kernel/tests/run-boot-test.sh checks the markers. The Android suite's
# rootfs adds /etc/k3.sh (kernel/tests/k3/k3.sh), the board suite's
# /etc/k4.sh (kernel/tests/k4/k4.sh), sourced at the end.
export PATH=/bin

failed=0
mark() { echo "K1-MARKER: $1"; }
fail() { echo "K1-MARKER: FAIL $1"; failed=1; }
check() {
	name=$1
	shift
	if "$@"; then mark "$name"; else fail "$name"; fi
}
# Seconds since boot, with centiseconds
uptime_s() { cut -d' ' -f1 /proc/uptime; }
# Seconds between two uptime_s values
seconds() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.2f", b - a }'; }

mark init-start
check mount-proc mount -t proc proc /proc
check mount-sys mount -t sysfs sysfs /sys
check mount-tmp mount -t tmpfs tmpfs /tmp
# devtmpfs is mounted on /dev by the kernel (CONFIG_DEVTMPFS_MOUNT)
check dev-nodes test -c /dev/null -a -c /dev/console

uname -a
# aarch64; the release is the version (6.18.64) and the suffix of
# uts_release_suffix= on the command line (none without it), as
# /proc/sys/kernel/osrelease has it
k1_uname_ok() {
	[ "$(uname -m)" = aarch64 ] || { echo "uname: machine $(uname -m)"; return 1; }
	suffix=
	for w in $(cat /proc/cmdline); do
		case $w in uts_release_suffix=*) suffix=${w#*=} ;; esac
	done
	release=$(uname -r)
	[ "$(cat /proc/sys/kernel/osrelease)" = "$release" ] || { echo "uname: osrelease differs"; return 1; }
	version=${release%"$suffix"}
	[ "$version$suffix" = "$release" ] && echo "$version" | grep -qx '[0-9]*\.[0-9]*\.[0-9]*' ||
		{ echo "uname: release '$release' is not the version and '$suffix'"; return 1; }
}
check uname k1_uname_ok

cat /proc/cpuinfo
check cpuinfo grep -q '^Features.*: fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid asimdrdm jscvt lrcpc sha3 asimddp sha512$' /proc/cpuinfo

ls /
check ls-root [ -n "$(ls / | grep '^init$')" ]

# fork/exec: 300 external commands and pipelines
t0=$(uptime_s)
i=0
while [ $i -lt 300 ]; do
	/bin/true || break
	i=$((i + 1))
done
echo "K1-TIME: fork-exec-loop $(seconds "$t0" "$(uptime_s)")"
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
t0=$(uptime_s)
check k1test /bin/k1test --expect-hwcap 0x32bfff
echo "K1-TIME: k1test $(seconds "$t0" "$(uptime_s)")"

# execute permission, code invalidation, preemption, user time; the seccomp
# mode cannot single-step, and the ptrace and seccomp modes count every
# timer tick as system time (run-boot-test.sh names the mode in k1mode=,
# which the kernel passes to init's environment)
k2args=
[ "${k1mode:-}" = engine ] || k2args=--no-user-time
[ "${k1mode:-}" != seccomp ] || k2args="$k2args --no-singlestep"
# on the engine MRS of the ID registers reads the guest CPU profile
[ "${k1mode:-}" != engine ] ||
	k2args="--expect-midr 0x000f0010 --expect-isar0 0x0000100110212120 --expect-pfr0 0x0000000000110011"
t0=$(uptime_s)
check k2test /bin/k2test $k2args
echo "K1-TIME: k2test $(seconds "$t0" "$(uptime_s)")"

# a process spinning without system calls is preempted and killed on time
t0=$(uptime_s)
timeout 1 /bin/k2test --busyloop
status=$?
t=$(seconds "$t0" "$(uptime_s)")
echo "K1-TIME: timeout-busyloop $t"
busy_killed() { [ "$status" -eq 143 ] && awk -v t="$t" 'BEGIN { exit !(t >= 0.9 && t < 3) }'; }
check timeout-busyloop busy_killed

# the threads of one process on every CPU at once (run-boot-test.sh names
# the CPUs of a freestanding boot in k1vcpus=)
t0=$(uptime_s)
check smptest timeout 280 /bin/smptest ${k1vcpus:+--expect-cpus "$k1vcpus"}
echo "K1-TIME: smptest $(seconds "$t0" "$(uptime_s)")"

# a freestanding boot with several vCPUs: a CPU taken down and up again
# (it then runs a task), and a suspend to RAM, which takes the secondary
# CPUs down and up
if [ "${k1vcpus:-1}" -gt 1 ]; then
	online() { grep -c '^processor' /proc/cpuinfo; }
	ran_on_cpu1() { [ "$(taskset -c 1 cat /proc/self/stat | awk '{ print $39 }')" = 1 ]; }
	cpu_hotplug() {
		echo 0 >/sys/devices/system/cpu/cpu1/online && [ "$(online)" -eq $((k1vcpus - 1)) ] &&
			! taskset -c 1 true 2>/dev/null &&
			echo 1 >/sys/devices/system/cpu/cpu1/online && [ "$(online)" -eq "$k1vcpus" ] &&
			ran_on_cpu1
	}
	check cpu-hotplug cpu_hotplug
	suspend_resume() {
		echo mem >/sys/power/state && [ "$(online)" -eq "$k1vcpus" ] && ran_on_cpu1
	}
	check suspend suspend_resume
fi

# busybox applets against their output on the build host
mkdir -p /tmp/applets
busybox sh /etc/applets.sh /bin/busybox /tmp/applets >/tmp/applets.out 2>&1
if cmp -s /etc/applets.expected /tmp/applets.out; then
	mark busybox-applets
else
	fail busybox-applets
	diff /etc/applets.expected /tmp/applets.out | head -n 40
fi

# The Android image's toybox and mksh, when the rootfs has them, against
# their output through linker64 on the build host
if [ -d /android/system/bin ]; then
	mount --bind /dev /android/dev
	mount -t proc proc /android/proc
	android() {
		env -i PATH=/system/bin TZ=UTC \
			LD_LIBRARY_PATH=/apex/com.android.runtime/lib64/bionic:/system/lib64:/apex/com.android.runtime/lib64 \
			chroot /android "$@"
	}
	android /system/bin/toybox uname -a 2>/dev/null
	check android-toybox-uname [ "$(android /system/bin/toybox uname -s -n -r -v -m 2>/dev/null)" = \
		"$(uname -s -n -r -v -m)" ]
	android /system/bin/toybox ls -l system/bin 2>/dev/null | grep -v '^total' >/tmp/android-ls.out
	if cmp -s /etc/android/ls.expected /tmp/android-ls.out; then
		mark android-toybox-ls
	else
		fail android-toybox-ls
		diff /etc/android/ls.expected /tmp/android-ls.out | head -n 20
	fi
	android /system/bin/toybox sha256sum system/bin/toybox system/bin/sh \
		apex/com.android.runtime/lib64/bionic/libc.so 2>/dev/null >/tmp/android-sha.out
	if cmp -s /etc/android/sha256sum.expected /tmp/android-sha.out; then
		mark android-toybox-sha256sum
	else
		fail android-toybox-sha256sum
		cat /tmp/android-sha.out
	fi
	want="$(printf '2000\n1999\n1998\n42\ngot 10\n/system/bin/toybox')"
	got="$(android /system/bin/sh -c 'seq 1 2000 | sort -rn | head -3; echo $((6 * 7)); x=$(seq 10 | tail -1); echo got $x; ls /system/bin/toybox' 2>/dev/null)"
	if [ "$got" = "$want" ]; then mark android-mksh; else fail android-mksh; echo "$got"; fi
	umount /android/proc
	umount /android/dev
fi

# The Android suite (make-test-rootfs.sh --suite android): the Android
# kernel features and the bionic programs on them
if [ -f /etc/k3.sh ]; then
	t0=$(uptime_s)
	. /etc/k3.sh
	echo "K1-TIME: android-suite $(seconds "$t0" "$(uptime_s)")"
fi

# The board suite (make-test-rootfs.sh --suite board): the devices of the
# host runtime's board through their stock drivers
if [ -f /etc/k4.sh ]; then
	t0=$(uptime_s)
	. /etc/k4.sh
	echo "K1-TIME: board-suite $(seconds "$t0" "$(uptime_s)")"
fi

echo "K1-TIME: boot-to-all-passed $(uptime_s)"
if [ $failed -eq 0 ]; then mark all-passed; else echo "K1-MARKER: SOME-FAILED"; fi
mark poweroff
sync
poweroff -f
