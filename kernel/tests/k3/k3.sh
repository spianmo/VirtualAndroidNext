# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Android suite's part of the boot test's /init (busybox sh): installed
# as /etc/k3.sh by make-test-rootfs.sh --suite android and sourced by
# kernel/tests/init.sh after its own steps, with its mark, fail and check
# functions. It checks the Android kernel features of android.fragment with
# the programs of kernel/tests/k3/, then the image's bionic programs in
# /android on them. With binder.misc_devices=1 on the kernel command line
# the binder misc devices must exist, without it they must not; with
# binder.pending_frozen=0 a oneway transaction to a frozen process
# completes with BR_TRANSACTION_COMPLETE, without it with
# BR_TRANSACTION_PENDING_FROZEN.

check mount-cgroup2 mount -t cgroup2 none /sys/fs/cgroup
mkdir -p /dev/binderfs
check mount-binderfs mount -t binder binder /dev/binderfs -o stats=global

# The Android options of the running kernel (CONFIG_IKCONFIG_PROC)
k3_config_ok() {
	for o in ANDROID_BINDER_IPC ANDROID_BINDERFS ASHMEM BPF_JIT BPF_JIT_FACADE MODULES \
		 VAN_MODULE_SINK UML_ARM64_TAGGED_ADDR_ABI DM_DEFAULT_KEY DM_BOW DM_USER \
		 BT BT_BREDR BT_LE BT_HCIVHCI MAC80211_HWSIM \
		 NETFILTER_XT_MATCH_QUOTA2 NETFILTER_XT_MATCH_QUOTA2_LOG FS_VERITY_BUILTIN_SIGNATURES; do
		zcat /proc/config.gz | grep -qx "CONFIG_$o=y" ||
			{ echo "config: CONFIG_$o is not y"; return 1; }
	done
	# BPF_JIT_ALWAYS_ON is not even offered with the JIT facade
	! zcat /proc/config.gz | grep -q '^CONFIG_BPF_JIT_ALWAYS_ON=y'
}
check config k3_config_ok

if grep -q 'binder.misc_devices=1' /proc/cmdline; then k3_misc=--misc; else k3_misc=--no-misc; fi
# binder.pending_frozen=0 (Android 13's profile): a oneway call to a frozen
# process completes as before Linux 6.7
if grep -q 'binder.pending_frozen=0' /proc/cmdline; then k3_frozen=--no-pending-frozen; else k3_frozen=--pending-frozen; fi
check binder /bin/k3binder --binderfs /dev/binderfs $k3_misc $k3_frozen
check ashmem /bin/k3ashmem
check bpf /bin/k3bpf --cgroup2 /sys/fs/cgroup
# the objects netbpfload loads on this kernel, in its order, then the
# variants it loads on kernels up to 6.6.117
check bpf-android /bin/k3bpf --android --netbpfload /android/bpf \
	/android/bpf/dscpPolicy.o /android/bpf/netd.o
check module /bin/k3module
check tagged /bin/k3tagged
check dm /bin/k3dm
check misc /bin/k3misc --cgroup2 /sys/fs/cgroup

# vm.mmap_rnd_compat_bits beside vm.mmap_rnd_bits: Android 9 to 13's init
# reads it, writes 16 and reads it back (SetMmapRndBits), and reboots when
# it is missing; 11..16 is its range
k3_mmap_rnd_ok() {
	r=0
	f=/proc/sys/vm/mmap_rnd_compat_bits
	[ -r /proc/sys/vm/mmap_rnd_bits ] || { echo "mmap_rnd: no /proc/sys/vm/mmap_rnd_bits"; r=1; }
	old=$(cat $f) || { echo "mmap_rnd: no $f"; return 1; }
	{ echo 16 > $f; } 2>/dev/null && [ "$(cat $f)" = 16 ] || { echo "mmap_rnd: 16 not taken"; r=1; }
	! { echo 17 > $f; } 2>/dev/null || { echo "mmap_rnd: 17 taken"; r=1; }
	! { echo 10 > $f; } 2>/dev/null || { echo "mmap_rnd: 10 taken"; r=1; }
	echo "$old" > $f
	return $r
}
check mmap-rnd k3_mmap_rnd_ok

# xt_quota2 (netd's alert quotas on Android 13): the match of IPv4 and IPv6
# tables and its counters' directory
k3_quota2_ok() {
	r=0
	[ -d /proc/net/xt_quota ] || { echo "quota2: no /proc/net/xt_quota"; r=1; }
	for t in ip_tables_matches ip6_tables_matches; do
		grep -qx quota2 /proc/net/$t || { echo "quota2: not in /proc/net/$t"; r=1; }
	done
	return $r
}
check quota2 k3_quota2_ok

# the .fs-verity keyring (FS_VERITY_BUILTIN_SIGNATURES), where Android 13's
# odsign adds its key, and fs.verity.require_signatures off
k3_fsverity_ok() {
	r=0
	grep -q ' keyring *\.fs-verity: ' /proc/keys || { echo "fsverity: no .fs-verity keyring"; cat /proc/keys; r=1; }
	[ "$(cat /proc/sys/fs/verity/require_signatures 2>/dev/null)" = 0 ] ||
		{ echo "fsverity: require_signatures is not 0"; r=1; }
	return $r
}
check fsverity-keyring k3_fsverity_ok

# The image's toybox and mksh (bionic, through its linker64) in a chroot to
# /android, on binderfs, ashmem and the rest of the Android kernel
k3_android_ok() {
	a=/android
	mount -t proc proc $a/proc && mount -t sysfs sysfs $a/sys && mount -t tmpfs tmpfs $a/tmp &&
		mount -o rbind /dev $a/dev || return 1
	rm -rf /tmp/k3-android.err && mkdir /tmp/k3-android.err || return 1
	# each program's standard error in a file of its own: the two sides of a
	# pipeline run at once on several CPUs, and linker64 writes a line in
	# more than one write
	k3_run() {
		env -i PATH=/system/bin TZ=UTC ANDROID_ROOT=/system \
			LD_LIBRARY_PATH=/apex/com.android.runtime/lib64/bionic:/system/lib64:/apex/com.android.runtime/lib64 \
			chroot $a "$@" 2>"$(mktemp /tmp/k3-android.err/XXXXXX)"
	}
	r=0
	out=$(k3_run /system/bin/toybox uname -m)
	[ "$out" = aarch64 ] || { echo "toybox uname: '$out'"; r=1; }
	out=$(k3_run /system/bin/toybox ls /dev/binderfs | tr '\n' ' ')
	echo "android: toybox ls /dev/binderfs: $out"
	case "$out" in *binder-control*hwbinder*vndbinder*) ;; *) r=1 ;; esac
	out=$(k3_run /system/bin/toybox cat /proc/version)
	case "$out" in "Linux version 6.18.64"*) ;; *) echo "toybox cat /proc/version: '$out'"; r=1 ;; esac
	out=$(k3_run /system/bin/toybox id -u)
	[ "$out" = 0 ] || { echo "toybox id: '$out'"; r=1; }
	out=$(k3_run /system/bin/toybox seq 1 20000 | k3_run /system/bin/toybox md5sum)
	[ "$out" = "$(seq 1 20000 | md5sum)" ] || { echo "toybox seq|md5sum: '$out'"; r=1; }
	out=$(k3_run /system/bin/sh -c 'x=0; i=0; while [ $i -lt 50 ]; do x=$((x + i)); i=$((i + 1)); done; echo $x')
	[ "$out" = 1225 ] || { echo "mksh loop: '$out'"; r=1; }
	out=$(k3_run /system/bin/sh -c '/system/bin/toybox echo forked-$((6 * 7))')
	[ "$out" = forked-42 ] || { echo "mksh fork+exec toybox: '$out'"; r=1; }
	out=$(k3_run /system/bin/toybox stat -c %F /dev/ashmem)
	[ "$out" = "character device" ] || { echo "toybox stat /dev/ashmem: '$out'"; r=1; }
	# linker64 has no /linkerconfig/ld.config.txt here and says so; nothing
	# else may reach stderr
	if cat /tmp/k3-android.err/* | grep -v 'failed to find generated linker configuration' |
	   grep -q .; then
		echo "android stderr:"
		cat /tmp/k3-android.err/*
		r=1
	fi
	umount -l $a/dev
	umount $a/tmp $a/sys $a/proc
	return $r
}
check android-bionic k3_android_ok
