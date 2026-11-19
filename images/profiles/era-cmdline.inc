# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 28-30: boot properties on the kernel command line. init exports every
# command-line key as ro.kernel.<key> when "qemu" is present; the qemu.* keys
# below are read that way.
include = common.inc

[boot]
props = cmdline

[kernel]
cmdline = printk.devkmsg=on loop.max_part=7
features = ashmem selinux ext4 dm_linear loop fuse cgroup1_memory cgroup1_cpuset goldfish_battery goldfish_sync goldfish_pipe

[transport]
pipe = goldfish_pipe
pipe_device = goldfish_pipe
adb = qemud

# Plain key=value words before the androidboot.* ones.
[cmdline_props]
qemu = 1
android.qemud = 1
qemu.avd_name = ${avd_name}
qemu.camera_hq_edge_processing = 0
qemu.dalvik.vm.heapsize = ${dalvik_heap}
qemu.encrypt = 1
qemu.gles = 1
qemu.gltransport = pipe
qemu.gltransport.drawFlushInterval = 800
qemu.opengles.version = ${opengles_version}
qemu.settings.system.screen_off_timeout = 2147483647
qemu.skin = ${skin}
qemu.uirenderer = skiagl
qemu.vsync = 60
qemu.wifi = ${wifi}

# androidboot.<key> = value
[props]
hardware = ranchu
serialno = ${serial}
boot_devices = ${mmio.vda}.virtio_mmio
hardware.vulkan = ${vulkan?}
vbmeta.digest = ${vbmeta.digest}
vbmeta.hash_alg = ${vbmeta.hash_alg}
vbmeta.size = ${vbmeta.size}
first_stage_console = ${first_stage_console?}

[qemud_props]
qemu.cmdline = androidboot.logcat=*:V androidboot.consolepipe=qemu_pipe,pipe:logcat
qemu.logcat = start

[defaults]
ram_mib = 2048
dalvik_heap = 512m
