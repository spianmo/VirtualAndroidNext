# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 31-37: androidboot.* in bootconfig appended to the initrd, the
# non-graphics pipe services over virtio-vsock (CID 77, host port 5000), adbd
# on vsock 5555, virtio-serial consoles (hvc0, hvc1 logcat) and named ports,
# and the Wi-Fi of virtio mac80211_hwsim (init.ranchu.rc's ranchu-net makes
# the radio when qemu.virtiowifi=1, as every image of these levels has it).
include = common.inc

[boot]
props = bootconfig
# First-stage init treats a failed module load as fatal; the overlay is the
# fallback for the kernel's module sink.
modules_overlay = lib/modules/modules.load

[kernel]
# cgroup_disable=pressure: the stock kernels' built-in command line.
# mac80211_hwsim.radios=0: the built-in hwsim makes no radio of its own, as
# the stock emulator passes it (kernel/config/android.fragment).
cmdline = cgroup_disable=pressure 8250.nr_uarts=1 loop.max_part=7 printk.devkmsg=on mac80211_hwsim.radios=0
features = ashmem selinux ext4 dm_linear dm_verity dm_default_key loop fuse fscrypt fsverity unicode quota binderfs bootconfig module_sink vsock virtio_console virtio_input dma_heap userfaultfd cgroup1_cpuset cgroup2_freezer goldfish_battery goldfish_sync goldfish_address_space goldfish_pipe mac80211_hwsim

[devices]
vsock = 1
console = 1
# hvc0 kernel console, hvc1 logcat, the "bluetooth" port (bt_vhci_forwarder)
console_ports = hvc hvc port:bluetooth
# virtio mac80211_hwsim with the host's access point (qemu.virtiowifi)
wifi = 1

[transport]
services = vsock
adb = vsock
binder = binderfs

# The B1 set (research R1) and the Wi-Fi: the stock emulator's keys without
# host codecs, CPU Vulkan, the AVD name and the camera HAL tuning, which the
# host does not provide.
[props]
boot_devices = ${mmio.vda}.virtio_mmio
dalvik.vm.heapsize = ${dalvik_heap}
debug.hwui.renderer = skiagl
hardware = ranchu
hardware.gltransport = pipe
hardware.vulkan = ${vulkan?}
logcat = ${logcat}
opengles.version = ${opengles_version}
qemu = 1
qemu.adb.pubkey = ${adb_pubkey?}
qemu.camera_protocol_ver = 1
qemu.gltransport.drawFlushInterval = 800
qemu.gltransport.name = pipe
qemu.settings.system.screen_off_timeout = 2147483647
qemu.skin = ${skin}
qemu.virtiowifi = 1
qemu.vsync = ${vsync}
serialno = ${serial}
vbmeta.digest = ${vbmeta.digest}
vbmeta.hash_alg = ${vbmeta.hash_alg}
vbmeta.size = ${vbmeta.size}
veritymode = enforcing
first_stage_console = ${first_stage_console?}

# Effects of the launch options (PrepareSettings).
[options]
# init.ranchu.rc: debug.sf.nobootanimation from ro.boot.debug.sf.nobootanimation
no_boot_animation = props:debug.sf.nobootanimation=1

[archive]
system = gpt-super
vendor = image
metadata = gpt-metadata
