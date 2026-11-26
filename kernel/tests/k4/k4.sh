# SPDX-License-Identifier: GPL-2.0-or-later
#
# The board suite's part of the boot test's /init (busybox sh): installed as
# /etc/k4.sh by make-test-rootfs.sh --suite board and sourced by
# kernel/tests/init.sh after its own steps, with its mark, fail and check
# functions. The kernel booted from the host runtime's device tree with its
# root on virtio-blk vda and its console on virtio-console hvc0; this checks
# that, then the board's devices through their stock drivers
# (kernel/tests/k4/k4test.c, against the runtime's test extension), and
# that the kernel log has no warning. k4battery= and k4adb= on the kernel
# command line (run-boot-test.sh), which reach init's environment, give the
# battery capacity the option file sets and the guest vsock port the host
# forwards a TCP port to; k1mode= names the userspace mode; k4words= is one
# argument with a space, which must stay one word.

# Root on vda, the console on hvc0, the devices of the stock layout
k4_board_ok() {
	r=0
	vda=$(cat /sys/block/vda/dev)
	root=$(awk '$5 == "/" { print $3 }' /proc/self/mountinfo | head -n 1)
	[ "$root" = "$vda" ] || { echo "board: / is $root, vda is $vda"; r=1; }
	[ -e /sys/devices/platform/a003600.virtio_mmio/virtio2/block/vda ] ||
		{ echo "board: vda is not virtio2 at a003600"; r=1; }
	[ -e /sys/devices/platform/a003c00.virtio_mmio/virtio5/block/vdd ] ||
		{ echo "board: vdd is not virtio5 at a003c00"; r=1; }
	head -n 1 /proc/consoles | grep -q '^hvc0 ' ||
		{ echo "board: the console is not hvc0:"; cat /proc/consoles; r=1; }
	# the pipe's misc device: goldfish_pipe_dprctd, or the name of
	# goldfish_pipe_dprctd.device_name= on the command line (older images'
	# goldfish_pipe), a read-only parameter
	want=goldfish_pipe_dprctd
	for w in $(cat /proc/cmdline); do
		case $w in goldfish_pipe_dprctd.device_name=*) want=${w#*=} ;; esac
	done
	param=/sys/module/goldfish_pipe_dprctd/parameters/device_name
	pipe=$(cat $param 2>/dev/null)
	[ "$pipe" = "$want" ] || { echo "board: the pipe's device_name is '$pipe', not '$want'"; r=1; }
	[ "$(stat -c %a $param 2>/dev/null)" = 444 ] || { echo "board: $param is not read-only"; r=1; }
	[ "$want" = goldfish_pipe_dprctd ] || [ ! -e /dev/goldfish_pipe_dprctd ] ||
		{ echo "board: /dev/goldfish_pipe_dprctd beside /dev/$want"; r=1; }
	for d in $want goldfish_sync goldfish_address_space rtc0 vsock; do
		[ -c /dev/$d ] || { echo "board: no /dev/$d"; r=1; }
	done
	for p in a040000.goldfish_battery a060000.goldfish_pipe a070000.goldfish_sync \
		 a080000.goldfish_address_space 9010000.pl031; do
		[ -e /sys/bus/platform/devices/$p/driver ] || [ -e /sys/bus/amba/devices/$p/driver ] ||
			{ echo "board: $p has no driver"; r=1; }
	done
	grep -q 'van-intc' /proc/interrupts || { echo "board: no van-intc interrupts"; r=1; }
	return $r
}
check board k4_board_ok

# The drivers of the image's peripheral modules, built in, before the board
# has their devices: /dev/vhci (bt_vhci_forwarder), the ALSA core without a
# card, virtio-snd's and mac80211_hwsim's virtio drivers, and no hwsim radio
# (mac80211_hwsim.radios=0, as the profiles pass)
k4_peripherals_ok() {
	r=0
	[ -c /dev/vhci ] || { echo "peripherals: no /dev/vhci"; r=1; }
	[ -d /sys/class/sound ] || { echo "peripherals: no /sys/class/sound"; r=1; }
	grep -q 'no soundcards' /proc/asound/cards ||
		{ echo "peripherals: /proc/asound/cards:"; cat /proc/asound/cards; r=1; }
	for d in virtio_snd mac80211_hwsim; do
		[ -d /sys/bus/virtio/drivers/$d ] || { echo "peripherals: no virtio driver $d"; r=1; }
	done
	[ -z "$(ls /sys/class/ieee80211 2>/dev/null)" ] ||
		{ echo "peripherals: radios $(ls /sys/class/ieee80211 | tr '\n' ' ')"; r=1; }
	return $r
}
check k4-peripherals k4_peripherals_ok

# An argument with whitespace is one word of the kernel's command line
# (quoted there) and reaches init's environment whole
k4_cmdline_ok() {
	r=0
	[ "${k4words:-}" = "two words" ] || { echo "cmdline: k4words is '${k4words:-}'"; r=1; }
	grep -q 'k4words="two words"' /proc/cmdline || { echo "cmdline: $(cat /proc/cmdline)"; r=1; }
	return $r
}
check k4-cmdline k4_cmdline_ok
cat /proc/interrupts
head -n 40 /proc/iomem

check k4-pipe /bin/k4test pipe
check k4-sync /bin/k4test sync
# A page of device memory the host took back faults (SIGBUS) in every mode
check k4-aspace /bin/k4test aspace --unbacked sigbus
# Shared slots (gralloc with the renderer's shared-slots allocator) and the
# renderer's own memory, without copies
check k4-aspace-shared /bin/k4test aspace-shared
check k4-aspace-renderer /bin/k4test aspace-renderer "${k1mode:-engine}"
check k4-vsock /bin/k4test vsock
check k4-input /bin/k4test input
check k4-battery /bin/k4test battery "${k4battery:-100}"
check k4-rtc /bin/k4test rtc
# The named console ports' host ends, on both consoles
check k4-ports /bin/k4test ports
if [ -n "${k4adb:-}" ]; then
	check k4-adb /bin/k4test adb-listen "$k4adb" 60
fi

# The kernel log: no warning, bug, oops or panic
dmesg >/tmp/dmesg.txt
k4_dmesg_ok() {
	! grep -q 'WARNING:\|BUG:\|Oops\|Kernel panic\|Call trace' /tmp/dmesg.txt
}
if k4_dmesg_ok; then
	mark k4-dmesg
else
	fail k4-dmesg
	grep -B 2 -A 20 'WARNING:\|BUG:\|Oops\|Kernel panic\|Call trace' /tmp/dmesg.txt | head -n 80
fi
