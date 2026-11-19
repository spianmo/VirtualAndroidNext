# SPDX-License-Identifier: GPL-2.0-or-later
#
# Contract shared by every API level: the ranchu board, the disk order and the
# defaults the stock emulator uses. Included by the era files; not a profile.

[profile]
abi = arm64-v8a
page_size = 4096
# Phone images only; wear, tv, automotive, desktop and XR have no profile.
tags = default google_apis google_apis_playstore aosp_atd google_atd

[board]
# /firmware/android/hardware in the device tree.
hardware = ranchu
# virtio-mmio transport of disk slot n (vda..vde, virtio2..6):
# disk_mmio_base + n * disk_mmio_stride, fixed by the vendor fstab and SELinux
# genfscon. Profiles name the addresses as ${mmio.vda} .. ${mmio.vde}.
disk_mmio_base = 0xa003600
disk_mmio_stride = 0x200

[disks]
vda = system
vdb = cache
vdc = userdata
vdd = metadata
vde = vendor

[boot]
initrd = ramdisk
dt_fstab = none
selinux = enforcing

[defaults]
# Values a profile or the user may change; referenced as ${name}.
userdata_mib = 6144
cache_mib = 66
lcd_density = 440
skin = 1080x2340
# gfxstream over ANGLE reports OpenGL ES 3.0.
opengles_version = 196608
vulkan = ranchu
# 0: no virtio-wifi device (mac80211_hwsim over virtio is not modelled).
virtiowifi = 0
wifi = 0
first_stage_console =

[transport]
vsock_guest_cid = 77
vsock_host_cid = 2
vsock_pipe_port = 5000
# Clients probe this port; the host must refuse it.
vsock_refused_port = 5001
adb_port = 5555

# Properties the host serves through the qemud "boot-properties" service
# (qemu-props), every API level.
[qemud_props]
ro.opengles.version = ${opengles_version}
dalvik.vm.heapsize = ${dalvik_heap}
qemu.sf.lcd_density = ${lcd_density}
# 0: no hardware navigation keys, Android draws its navigation bar.
qemu.hw.mainkeys = 0
qemu.sf.fake_camera = none
qemu.timezone = ${timezone?}
