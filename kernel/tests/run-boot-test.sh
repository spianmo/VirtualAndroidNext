#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The boot test: boot the UML/arm64 kernel (userspace on the A64 engine by
# default, or the ptrace or seccomp mode of skas) with the test rootfs
# (kernel/tests/init.sh as /init) and require every marker, in order, then
# a clean power-off with exit status 0, within a time limit. Runs on an
# aarch64 Linux host.
#
#   run-boot-test.sh --work <dir> [--refresh] [--rebuild] [--freestanding]
#                    [--suite common|android|board] [--android-sysroot <dir>] [options]
#   run-boot-test.sh --kernel <linux> --rootfs <image> [--android]
#                    [--launcher <van-kernel>] [--suite common|android|board] [options]
#   options: [--runs N] [--timeout S] [--mem SIZE]
#            [--mode ptrace|seccomp|engine] [--append "<kernel arguments>"]
#            [--host-page N] [--vcpus N] [--low-window] [--scratch <dir>]
#
# Suites: common (the default) is the K1 boot test on the kernel of
# common.fragment. android runs it on the kernel of common.fragment and
# android.fragment and adds the Android kernel features (kernel/tests/k3/:
# binder, ashmem, BPF, the module sink, tagged addresses, dm targets and
# more) and the image's bionic programs on them; it needs an Android root.
# board runs it on the kernel of common.fragment, android.fragment and
# board.fragment with the device runtime and its test extension linked in
# (build.sh --test-extension): the kernel boots from the runtime's device
# tree (vanrt=, an option file per run) with its root on virtio-blk vda and
# its console on virtio-console hvc0, and kernel/tests/k4/ checks the
# board's devices through their stock drivers, the adb forward (a host TCP
# port to the guest's vsock port 5555, connected from here) and the kernel
# log.
#
# With --work, the inputs are made there from the tracked files on every
# run: <work>/kernel-src (prepare-source.sh, when missing), the kernel
# <work>/kernel-build/<suite>/linux (build.sh with the suite's fragments;
# an incremental make) and the rootfs: <work>/kernel-build/k1-rootfs.img
# (make-test-rootfs.sh), <work>/kernel-build/k1-rootfs-android.img with
# --android-sysroot (the Android programs of that root under /android), or
# <work>/kernel-build/android-rootfs.img for the android suite (which needs
# --android-sysroot), <work>/kernel-build/board-rootfs.img for the board
# suite. build.sh refuses a kernel-src that is not the series;
# --refresh recreates it instead (deleting it), --rebuild builds the kernel
# from scratch. Use a work directory of its own, not one holding a
# kernel-src with work in progress. --android (with --kernel/--rootfs) says
# the rootfs has /android, so its markers are required too; --suite android
# with --kernel/--rootfs implies it.
#
# --freestanding boots the freestanding kernel (kernel/config/
# freestanding.fragment, userspace on the engine only): one image of
# common.fragment, android.fragment, board.fragment and
# freestanding.fragment, <work>/kernel-build/freestanding/linux, for every
# suite, run by the runtime's launcher that build.sh --test-extension makes
# beside it (van-kernel; --launcher names one with --kernel). It has no
# host-file disks or consoles, so every suite boots as the board suite does
# (the rootfs on vda, the console on hvc0, vanrt= an option file per run;
# the runtime's test extension and adb forward in the board suite only).
# --host-page (default 16384) is the launcher's: the bridge refuses
# mappings that are not in whole pages of that size, as an Apple host does.
# Before the boots the launcher's van-kernel-table-test (built beside it)
# must find every unusable bridge table refused; every boot runs the
# kernel's host-page emulation self-test (host_page_selftest), which must
# pass (with a host page of 4 KiB it is skipped), in the common suite on
# several vCPUs also its SMP part (host_page_smp_selftest) and the
# deadline of a TLB flush's wait for user accesses (uaccess_wait_selftest),
# and its interrupt polling self-test (irq_poll_selftest: cond_resched() lets a
# sleeping task run),
# which must pass, and passes only if the
# host refused no window call and the kernel made at most
# WINDOW_CALL_LIMIT of them (maps and unmaps). --low-window has the
# launcher place the window below 2^39 as on an iPhone (the kernel's user
# address space ending at it), which every run's host report must show.
#
# Each run boots a fresh copy of the rootfs with umlmode=<mode> and the
# --append arguments; all scratch files (disk copy, umid directory, TMPDIR)
# stay below <scratch> (default <work>/kernel-build/boot-test or
# boot-test-android, or a directory next to the rootfs). Exit status 0 only
# if every run passed.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)
# shellcheck source=../source.env
. "$kroot/source.env"

usage="usage: run-boot-test.sh --work <dir> [--refresh] [--rebuild] [--freestanding] [--android-sysroot <dir>]
       | --kernel <linux> --rootfs <image> [--android] [--launcher <van-kernel>]
       [--suite common|android|board] [--runs N] [--timeout S] [--mem SIZE]
       [--mode ptrace|seccomp|engine] [--append \"<kernel arguments>\"] [--host-page N] [--vcpus N]
       [--low-window] [--scratch <dir>]"
work= kernel= rootfs= scratch= runs=1 timeout_s= mem= rebuild=0 refresh=0 mode=engine
android_sysroot= android=0 suite=common append= freestanding=0 launcher= host_page=16384 vcpus=
low_window=
while [ $# -gt 0 ]; do
	case $1 in
	--work) work=$2; shift 2 ;;
	--kernel) kernel=$2; shift 2 ;;
	--rootfs) rootfs=$2; shift 2 ;;
	--scratch) scratch=$2; shift 2 ;;
	--runs) runs=$2; shift 2 ;;
	--timeout) timeout_s=$2; shift 2 ;;
	--mem) mem=$2; shift 2 ;;
	--rebuild) rebuild=1; shift ;;
	--refresh) refresh=1; shift ;;
	--mode) mode=$2; shift 2 ;;
	--android-sysroot) android_sysroot=$2; android=1; shift 2 ;;
	--android) android=1; shift ;;
	--suite) suite=$2; shift 2 ;;
	--append) append=$2; shift 2 ;;
	--freestanding) freestanding=1; shift ;;
	--launcher) launcher=$2; freestanding=1; shift 2 ;;
	--host-page) host_page=$2; shift 2 ;;
	--vcpus) vcpus=$2; shift 2 ;;
	--low-window) low_window=--low-window; shift ;;
	-h|--help) echo "$usage"; exit 0 ;;
	*) echo "run-boot-test: unknown argument $1" >&2; echo "$usage" >&2; exit 2 ;;
	esac
done
case $suite in
common) timeout_s=${timeout_s:-180} mem=${mem:-256M} ;;
android) timeout_s=${timeout_s:-600} mem=${mem:-512M} android=1 ;;
board) timeout_s=${timeout_s:-300} mem=${mem:-256M} ;;
*) echo "run-boot-test: --suite is common, android or board" >&2; exit 2 ;;
esac
positive() { case $1 in ''|*[!0-9]*) return 1 ;; esac; [ "$1" -ge 1 ]; }
positive "$runs" || { echo "run-boot-test: --runs takes a number of at least 1" >&2; exit 2; }
positive "$timeout_s" || { echo "run-boot-test: --timeout takes a number of seconds of at least 1" >&2; exit 2; }
case $mode in
ptrace) mode_banner='Checking syscall emulation for ptrace...OK' ;;
seccomp) mode_banner='Checking that seccomp filters can be installed...OK' ;;
engine) mode_banner='Starting the A64 userspace engine...OK' ;;
*) echo "run-boot-test: --mode is ptrace, seccomp or engine" >&2; exit 2 ;;
esac
if [ -n "$work" ] && { [ -n "$kernel" ] || [ -n "$rootfs" ]; }; then
	echo "run-boot-test: --work makes the kernel and the rootfs; do not combine it with --kernel or --rootfs" >&2
	exit 2
fi
if [ -z "$work" ] && { [ $((rebuild + refresh)) -ne 0 ] || [ -n "$android_sysroot" ]; }; then
	echo "run-boot-test: --rebuild, --refresh and --android-sysroot need --work" >&2
	exit 2
fi
if [ -n "$work" ] && [ "$suite" = android ] && [ -z "$android_sysroot" ]; then
	echo "run-boot-test: --suite android needs --android-sysroot <dir>" >&2
	exit 2
fi
fs_label=
if [ -n "$vcpus" ]; then
	positive "$vcpus" && [ "$vcpus" -le 8 ] ||
		{ echo "run-boot-test: --vcpus takes 1 to 8 (the freestanding kernel's NR_CPUS)" >&2; exit 2; }
	[ "$freestanding" -eq 1 ] ||
		{ echo "run-boot-test: --vcpus needs the freestanding kernel" >&2; exit 2; }
fi
if [ "$freestanding" -eq 1 ]; then
	[ "$mode" = engine ] ||
		{ echo "run-boot-test: the freestanding kernel runs userspace on the engine only" >&2; exit 2; }
	positive "$host_page" ||
		{ echo "run-boot-test: --host-page takes a number of bytes" >&2; exit 2; }
	if [ -z "$work" ] && [ -z "$launcher" ]; then
		echo "run-boot-test: --freestanding with --kernel needs --launcher <van-kernel>" >&2
		exit 2
	fi
	fs_label=", freestanding, host page $host_page${vcpus:+, $vcpus vCPUs}${low_window:+, window below 2^39}"
elif [ -n "$low_window" ]; then
	echo "run-boot-test: --low-window needs the freestanding kernel" >&2
	exit 2
fi
# The freestanding kernel's window calls per boot (maps and unmaps): its
# page-table sync calls the host only for host pages that changed (about
# 5000 in the android suite, a dozen in the others)
WINDOW_CALL_LIMIT=10000

# The markers init.sh prints, in order.
MARKERS="init-start mount-proc mount-sys mount-tmp dev-nodes uname cpuinfo
ls-root fork-exec-loop pipeline-sort pipeline-md5 signal-trap
signal-kill-child pipe-throughput pipe-fifo awk-fp rootfs-write k1test
k2test timeout-busyloop smptest busybox-applets"
# ... when the rootfs has the Android programs (/android)
ANDROID_MARKERS="android-toybox-uname android-toybox-ls android-toybox-sha256sum
android-mksh"
[ "$android" -eq 0 ] || MARKERS="$MARKERS $ANDROID_MARKERS"
# ... in the android suite (tests/k3/k3.sh)
SUITE_MARKERS="mount-cgroup2 mount-binderfs config binder ashmem bpf bpf-android module
tagged dm misc mmap-rnd quota2 fsverity-keyring android-bionic"
[ "$suite" != android ] || MARKERS="$MARKERS $SUITE_MARKERS"
# ... in the board suite (tests/k4/k4.sh)
BOARD_MARKERS="board k4-peripherals k4-cmdline k4-pipe k4-sync k4-aspace k4-aspace-shared k4-aspace-renderer
k4-vsock k4-input k4-battery k4-rtc k4-ports k4-adb k4-dmesg"
[ "$suite" != board ] || MARKERS="$MARKERS $BOARD_MARKERS"
# ... in a freestanding boot with several vCPUs (k1vcpus=)
[ "${vcpus:-1}" -le 1 ] || MARKERS=${MARKERS/smptest/smptest cpu-hotplug suspend}
MARKERS="$MARKERS all-passed poweroff"
# the kernel's SMP self-tests in the common suite (the others make more
# window calls of their own)
smp_selftest=
if [ "$suite" = common ]; then
	smp_selftest="host_page_smp_selftest uaccess_wait_selftest"
fi

if [ -n "$work" ]; then
	mkdir -p "$work"
	work=$(cd "$work" && pwd)
	ksrc=$work/kernel-src
	want_tree=$(sed -n 's/^# Final tree: //p' "$kroot/patches/series.tsv")
	if [ -d "$ksrc/.git" ] && [ "$refresh" -eq 1 ]; then
		tree=$(timeout 300 git -C "$ksrc" rev-parse 'HEAD^{tree}' </dev/null || true)
		dirty=$(timeout 300 git -C "$ksrc" status --porcelain </dev/null || echo unknown)
		if [ "$tree" != "$want_tree" ] || [ -n "$dirty" ]; then
			echo "run-boot-test: $ksrc is not the series; recreating it"
			"$kroot/scripts/prepare-source.sh" --work "$work" --force
		fi
	elif [ ! -d "$ksrc/.git" ]; then
		"$kroot/scripts/prepare-source.sh" --work "$work"
	fi
	if [ "$freestanding" -eq 1 ]; then
		# one image (and its launcher) for every suite
		kbuild=$work/kernel-build/freestanding
		fragments=(--fragment "$kroot/config/common.fragment" --fragment "$kroot/config/android.fragment"
			   --fragment "$kroot/config/board.fragment" --fragment "$kroot/config/freestanding.fragment"
			   --test-extension)
		launcher=$kbuild/van-kernel
	else
		kbuild=$work/kernel-build/$suite
		fragments=(--fragment "$kroot/config/common.fragment")
		[ "$suite" = common ] || fragments+=(--fragment "$kroot/config/android.fragment")
		[ "$suite" != board ] || fragments+=(--fragment "$kroot/config/board.fragment" --test-extension)
	fi
	kernel=$kbuild/linux
	[ "$rebuild" -eq 0 ] || rm -rf "$kbuild"
	"$kroot/scripts/build.sh" --src "$ksrc" --out "$kbuild" "${fragments[@]}"
	if [ "$suite" = board ]; then
		rootfs=$work/kernel-build/board-rootfs.img
		"$kroot/scripts/make-test-rootfs.sh" --out "$rootfs" \
			--work "$work/kernel-build/board-rootfs.work" --suite board
	elif [ "$suite" = android ]; then
		rootfs=$work/kernel-build/android-rootfs.img
		"$kroot/scripts/make-test-rootfs.sh" --out "$rootfs" \
			--work "$work/kernel-build/android-rootfs.work" \
			--android-sysroot "$android_sysroot" --suite android
	elif [ -n "$android_sysroot" ]; then
		rootfs=$work/kernel-build/k1-rootfs-android.img
		"$kroot/scripts/make-test-rootfs.sh" --out "$rootfs" \
			--work "$work/kernel-build/k1-rootfs-android.work" \
			--android-sysroot "$android_sysroot"
	else
		rootfs=$work/kernel-build/k1-rootfs.img
		"$kroot/scripts/make-test-rootfs.sh" --out "$rootfs" \
			--work "$work/kernel-build/k1-rootfs.work"
	fi
	if [ "$freestanding" -eq 1 ]; then
		scratch=${scratch:-$work/kernel-build/boot-test-freestanding-$suite}
	elif [ "$suite" = common ]; then
		scratch=${scratch:-$work/kernel-build/boot-test}
	else
		scratch=${scratch:-$work/kernel-build/boot-test-$suite}
	fi
fi
[ -n "$kernel" ] && [ -n "$rootfs" ] || { echo "$usage" >&2; exit 2; }
if [ "$freestanding" -eq 1 ]; then
	# the image is not executable itself: its launcher is
	[ -f "$kernel" ] || { echo "run-boot-test: no kernel at $kernel" >&2; exit 2; }
	[ -x "$launcher" ] || { echo "run-boot-test: no launcher at $launcher" >&2; exit 2; }
	launcher=$(cd "$(dirname "$launcher")" && pwd)/$(basename "$launcher")
else
	[ -x "$kernel" ] || { echo "run-boot-test: no kernel at $kernel" >&2; exit 2; }
fi
[ -f "$rootfs" ] || { echo "run-boot-test: no rootfs at $rootfs" >&2; exit 2; }
kernel=$(cd "$(dirname "$kernel")" && pwd)/$(basename "$kernel")
scratch=${scratch:-$(cd "$(dirname "$rootfs")" && pwd)/boot-test}
mkdir -p "$scratch"
scratch=$(cd "$scratch" && pwd)

# The banner build.sh gives the kernel: the pinned version without a local
# suffix, and no site values.
banner="Linux version $KERNEL_VERSION (kernel@virtualandroidnext) ("

# Check one boot log: markers in order, no failure, clean power-off.
check_log() {
	local log=$1 pos=0 m line
	if grep -q 'K1-MARKER: FAIL' "$log"; then
		grep 'K1-MARKER: FAIL\|K1TEST .* FAIL\|K2TEST .* FAIL\|K3TEST .* FAIL\|K3BPF .*FAIL' "$log" >&2
		return 1
	fi
	for m in $MARKERS; do
		line=$(grep -n -x "K1-MARKER: $m" "$log" | head -n 1 | cut -d: -f1)
		if [ -z "$line" ]; then
			echo "run-boot-test: marker '$m' missing" >&2
			return 1
		fi
		if [ "$line" -le "$pos" ]; then
			echo "run-boot-test: marker '$m' out of order" >&2
			return 1
		fi
		pos=$line
	done
	# The board's console (virtio) is shut down before the kernel's last
	# message; the runtime reports its clean stop instead.
	if [ "$suite" = board ] || [ "$freestanding" -eq 1 ]; then
		grep -q '^van-rt: stopped$' "$log" ||
			{ echo "run-boot-test: the runtime did not stop cleanly" >&2; return 1; }
	else
		grep -q 'reboot: Power down$' "$log" ||
			{ echo "run-boot-test: no clean power-off" >&2; return 1; }
	fi
	grep -qF "$mode_banner" "$log" ||
		{ echo "run-boot-test: the kernel did not use $mode mode" >&2; return 1; }
	grep -qF "$banner" "$log" ||
		{ echo "run-boot-test: no banner '$banner...': $(grep -m1 -o 'Linux version .*' "$log")" >&2; return 1; }
	if [ "$freestanding" -eq 1 ]; then
		local selftest='host page emulation self-test: [0-9]* checks ok'
		# with 4 KiB host pages every present entry is mapped: nothing to emulate
		[ "$host_page" -gt 4096 ] ||
			selftest="host page emulation self-test: skipped, the host's pages are the kernel's"
		grep -q "$selftest" "$log" || {
			grep 'host page emulation self-test' "$log" >&2 ||
				echo "run-boot-test: the host-page emulation self-test did not run" >&2
			return 1
		}
		if [ -n "$smp_selftest" ] && [ "${vcpus:-1}" -gt 1 ] && [ "$host_page" -gt 4096 ]; then
			grep -q 'host page emulation SMP self-test: [0-9]* CPUs, [0-9]* rounds each: ok' "$log" || {
				grep 'host page emulation SMP self-test' "$log" >&2 ||
					echo "run-boot-test: the host-page emulation SMP self-test did not run" >&2
				return 1
			}
		fi
		if [ -n "$smp_selftest" ] && [ "${vcpus:-1}" -gt 1 ]; then
			grep -q 'user access wait self-test: ok' "$log" || {
				grep 'user access wait self-test' "$log" >&2 ||
					echo "run-boot-test: the user access wait self-test did not run" >&2
				return 1
			}
		fi
		grep -q 'interrupt polling self-test: ok' "$log" || {
			grep 'interrupt polling self-test' "$log" >&2 ||
				echo "run-boot-test: the interrupt polling self-test did not run" >&2
			return 1
		}
		if [ -n "$low_window" ]; then
			local top
			top=$(sed -n "s/^van-kernel: window at 0x[0-9a-f]*, [0-9]* MiB; the kernel's user address space ends at 0x\([0-9a-f]*\)$/\1/p" "$log" | head -n 1)
			[ -n "$top" ] && [ $((0x$top)) -lt $((1 << 39)) ] || {
				echo "run-boot-test: no window below 2^39 (--low-window)${top:+: the user address space ends at 0x$top}" >&2
				return 1
			}
		fi
		local calls
		calls=$(sed -n 's/^van-kernel: window calls: \([0-9]*\) map, \([0-9]*\) unmap, [0-9]* protect, [0-9]* discard; \([0-9]*\) refused$/\1 \2 \3/p' "$log")
		[ -n "$calls" ] || { echo "run-boot-test: the launcher reported no window calls" >&2; return 1; }
		# shellcheck disable=SC2086
		set -- $calls
		if [ "$3" -ne 0 ] || grep -q '^van-kernel: refused ' "$log"; then
			grep '^van-kernel: refused ' "$log" >&2 || true
			echo "run-boot-test: the host refused $3 window calls" >&2
			return 1
		fi
		[ $(($1 + $2)) -le "$WINDOW_CALL_LIMIT" ] || {
			echo "run-boot-test: $1 maps and $2 unmaps, more than $WINDOW_CALL_LIMIT window calls" >&2
			return 1
		}
		# every vCPU came up, and every carrier returned
		local n=${vcpus:-1}
		grep -q "^van-kernel: vCPUs: $n of $n started;" "$log" || {
			grep '^van-kernel: vCPUs: ' "$log" >&2 ||
				echo "run-boot-test: the launcher reported no vCPUs" >&2
			return 1
		}
		# (an SMP kernel; a uniprocessor one runs without --vcpus)
		[ -z "$vcpus" ] || grep -q "smp: Brought up 1 node, $n CPUs\?$" "$log" || {
			grep 'smp: Brought up' "$log" >&2 ||
				echo "run-boot-test: the kernel did not report its CPUs" >&2
			return 1
		}
		! grep -q '^van-kernel: vCPU [0-9]* did not return\|^van-kernel: stall: ' "$log" || {
			grep -m 5 '^van-kernel: vCPU [0-9]* did not return\|^van-kernel: stall: ' "$log" >&2
			return 1
		}
	fi
	if grep -q 'Kernel panic\|Oops\|BUG:\|WARNING:' "$log"; then
		grep -m 5 'Kernel panic\|Oops\|BUG:\|WARNING:' "$log" >&2
		echo "run-boot-test: kernel panic, oops, BUG or WARNING" >&2
		return 1
	fi
	return 0
}

# The board suite's adb forward from the host side: once the guest listens
# on vsock port 5555 and the runtime has logged the port it forwards from
# ("van-rt: adb: listening on 127.0.0.1:<port> -> guest vsock port 5555"),
# send "ping" through it and expect "pong" (all bounded). It gives up when
# the stop file appears (the kernel has exited).
adb_client() {
	local console=$1 out=$2 limit=$3 stop=$4 port= i reply
	: >"$out"
	for i in $(seq 1 $((limit * 10))); do
		[ -n "$port" ] ||
			port=$(sed -n 's/^van-rt: adb: listening on 127\.0\.0\.1:\([0-9][0-9]*\) -> guest vsock port .*/\1/p' \
				"$console" 2>/dev/null | head -n 1)
		if [ -n "$port" ] && grep -q '^K4TEST adb-listening' "$console" 2>/dev/null; then
			if reply=$(timeout 20 bash -c "exec 3<>/dev/tcp/127.0.0.1/$port; printf 'ping\\n' >&3; head -c 5 <&3" 2>&1); then
				echo "adb: reply '$reply'" >"$out"
			else
				echo "adb: no reply: $reply" >"$out"
			fi
			return 0
		fi
		if [ -e "$stop" ]; then
			if [ -n "$port" ]; then
				echo "adb: the kernel exited before the guest listened" >"$out"
			else
				echo "adb: the kernel exited before the runtime named its port" >"$out"
			fi
			return 0
		fi
		sleep 0.1
	done
	echo "adb: the guest never listened" >"$out"
}
adb_ok() {
	[ "$suite" = board ] || return 0
	grep -qx "adb: reply 'pong'" "$1" && return 0
	echo "run-boot-test: adb forward: $(cat "$1")" >&2
	return 1
}

failures=0
if [ "$freestanding" -eq 1 ]; then
	table_test=$(dirname "$launcher")/van-kernel-table-test
	if [ -x "$table_test" ]; then
		echo "run-boot-test: $table_test $kernel"
		timeout 300 "$table_test" "$kernel" </dev/null 2>&1 ||
			{ echo "run-boot-test: the kernel did not refuse every unusable bridge table" >&2; exit 1; }
	elif [ -n "$work" ]; then
		echo "run-boot-test: no $table_test (build.sh --test-extension makes it)" >&2
		exit 2
	else
		echo "run-boot-test: no van-kernel-table-test beside the launcher: the bridge table refusals are not checked"
	fi
fi
for run in $(seq 1 "$runs"); do
	dir=$scratch/run$run
	rm -rf "$dir"
	mkdir -p "$dir/uml" "$dir/tmp"
	cp --sparse=always "$rootfs" "$dir/disk.img"
	log=$dir/console.log
	# k1mode= (and the board suite's k4*=) reach /init's environment
	if [ "$suite" = board ]; then
		# The runtime's option file: the disk on vda, the stock board's
		# second console with its "modem" port, hvc0 to stdout, hvc1
		# (logcat) to a file, the test extension's services, the adb
		# forward on a free port
		cat >"$dir/vanrt.conf" <<EOF
format = 1
api_level = 37
devices = rng net battery sync pipe address_space rtc vsock console console2 touchscreen keyboard
console2_ports = - port:modem
disk.vda = $dir/disk.img
console.hvc0 = stdout
console.hvc1 = file:$dir/hvc1.txt
log = stderr
battery.capacity = 77
adb.forward = 127.0.0.1:0
extensions = test
EOF
		if [ "$freestanding" -eq 1 ]; then
			# shellcheck disable=SC2206
			cmd=("$launcher" --host-page "$host_page" ${vcpus:+--vcpus "$vcpus"} $low_window "$kernel" "umlmode=$mode"
			     "mem=$mem" "vanrt=$dir/vanrt.conf" root=/dev/vda rw init=/init console=hvc0
			     "k1mode=$mode" "k1vcpus=${vcpus:-1}" k4battery=77 k4adb=5555 "k4words=two words"
			     mac80211_hwsim.radios=0 host_page_selftest irq_poll_selftest $append)
		else
			# shellcheck disable=SC2206
			cmd=("$kernel" "umlmode=$mode" "mem=$mem" "vanrt=$dir/vanrt.conf" root=/dev/vda rw
			     init=/init "uml_dir=$dir/uml" con0=null con=null stderr=1 console=stderr
			     console=hvc0 "k1mode=$mode" k4battery=77 k4adb=5555 "k4words=two words"
			     mac80211_hwsim.radios=0 $append)
		fi
	elif [ "$freestanding" -eq 1 ]; then
		# The board without the test services: the disk on vda, the
		# console on hvc0
		cat >"$dir/vanrt.conf" <<EOF
format = 1
api_level = 37
disk.vda = $dir/disk.img
console.hvc0 = stdout
log = stderr
EOF
		# shellcheck disable=SC2206
		cmd=("$launcher" --host-page "$host_page" ${vcpus:+--vcpus "$vcpus"} $low_window "$kernel" "umlmode=$mode"
		     "mem=$mem" "vanrt=$dir/vanrt.conf" root=/dev/vda rw init=/init console=hvc0
		     "k1mode=$mode" "k1vcpus=${vcpus:-1}" host_page_selftest $smp_selftest
		     irq_poll_selftest $append)
	else
		# shellcheck disable=SC2206
		cmd=("$kernel" "umlmode=$mode" "mem=$mem" "ubd0=$dir/disk.img" root=/dev/ubda rw
		     init=/init "uml_dir=$dir/uml" con0=null,fd:1 con=null "k1mode=$mode" $append)
	fi
	echo "run-boot-test: run $run/$runs: timeout ${timeout_s}s: ${cmd[*]}"
	start=$(date +%s%N)
	set +e
	rm -f "$dir/kernel-exited"
	[ "$suite" != board ] || adb_client "$dir/console.raw" "$dir/adb.txt" "$timeout_s" "$dir/kernel-exited" &
	(ulimit -c 0; TMPDIR=$dir/tmp exec timeout -k 10 "$timeout_s" "${cmd[@]}" \
		</dev/null >"$dir/console.raw" 2>&1)
	rc=$?
	# the adb client stops within 0.1 s (or its 20 s connection timeout)
	touch "$dir/kernel-exited"
	wait
	set -e
	elapsed_ms=$((($(date +%s%N) - start) / 1000000))
	# The console turns "\n" into "\r\n".
	tr -d '\r' <"$dir/console.raw" >"$log"
	rm -f "$dir/console.raw"
	if [ "$rc" -eq 0 ] && check_log "$log" && adb_ok "$dir/adb.txt"; then
		checks=
		[ "$suite" != android ] || checks=", $(grep -c '^K3TEST .* ok$' "$log") android checks ok"
		[ "$suite" != board ] || checks=", $(grep -c '^K4TEST .* ok$' "$log") board checks ok"
		echo "run-boot-test: run $run ($suite suite, $mode$fs_label${append:+, $append}): PASS in ${elapsed_ms} ms, $(grep -c '^K1-MARKER: ' "$log") markers$checks"
		rm -f "$dir/disk.img"
	else
		echo "run-boot-test: run $run: FAIL (exit $rc) after ${elapsed_ms} ms; log $log" >&2
		tail -n 60 "$log" >&2
		failures=$((failures + 1))
	fi
done

grep '^K1-MARKER: \|^K1TEST \|^K2TEST \|^SMPTEST \|^K1-TIME: \|^K3TEST .* all ok$\|^K3BPF .*: .*chosen programs\|^K3BPF android\|^K4TEST ' \
	"$scratch/run$runs/console.log" || true
if [ "$failures" -ne 0 ]; then
	echo "run-boot-test: $failures of $runs runs failed" >&2
	exit 1
fi
echo "run-boot-test: all $runs runs passed ($suite suite, $mode mode$fs_label${append:+, $append})"
