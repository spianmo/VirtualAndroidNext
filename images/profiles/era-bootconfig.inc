# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 31-37: androidboot.* in bootconfig appended to the initrd, pipe services
# over virtio-vsock (CID 77, host port 5000), adbd on vsock and tcp 5555,
# virtio-serial consoles (hvc0, hvc1 logcat) and named ports.
include = common.inc

[boot]
props = bootconfig
# First-stage init treats a failed module load as fatal; the overlay is the
# fallback for the kernel's module sink.
modules_overlay = lib/modules/modules.load

[kernel]
cmdline = 8250.nr_uarts=1 printk.devkmsg=on loop.max_part=7
features = ashmem selinux ext4 dm_linear dm_verity dm_default_key loop fuse fscrypt fsverity unicode quota binderfs bootconfig module_sink vsock virtio_console virtio_input dma_heap userfaultfd cgroup1_cpuset cgroup2_freezer goldfish_battery goldfish_sync goldfish_address_space

[transport]
pipe = vsock
adb = vsock
binder = binderfs

[props]
boot_devices = ${mmio.vda}.virtio_mmio
dalvik.vm.heapsize = ${dalvik_heap}
debug.hwui.renderer = skiagl
hardware = ranchu
hardware.gltransport = pipe
hardware.vulkan = ${vulkan?}
logcat = *:V
opengles.version = ${opengles_version}
qemu = 1
qemu.adb.pubkey = ${adb_pubkey?}
qemu.avd_name = ${avd_name}
qemu.camera_hq_edge_processing = 0
qemu.camera_protocol_ver = 1
qemu.cpuvulkan.version = ${cpuvulkan_version}
qemu.gltransport.drawFlushInterval = 800
qemu.gltransport.name = pipe
qemu.hwcodec.avcdec = 2
qemu.hwcodec.hevcdec = 2
qemu.hwcodec.vpxdec = 2
qemu.settings.system.screen_off_timeout = 2147483647
qemu.skin = ${skin}
qemu.virtiowifi = ${virtiowifi}
qemu.vsync = 60
serialno = ${serial}
vbmeta.digest = ${vbmeta.digest}
vbmeta.hash_alg = ${vbmeta.hash_alg}
vbmeta.size = ${vbmeta.size}
veritymode = enforcing
first_stage_console = ${first_stage_console?}

[archive]
system = gpt-super
vendor = image
metadata = gpt-metadata
