# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 28, Android 9 (kernel 4.4 era). The kernel mounts system (vda1) as root
# itself: no initrd. vendor is mounted early from the device-tree fstab.
# /data uses FDE (dm-crypt, key on vdd). Binder misc devices, no binderfs.
# The SELinux policy lacks permissions newer kernels check: permissive.
include = era-cmdline.inc

[profile]
id = api28
api = 28
android = 9
tier = 3
# User builds cannot boot permissive.
tags = default google_apis

[boot]
initrd = none
root = /dev/vda1
dt_fstab = vendor
selinux = permissive

[kernel]
features += binder_devices devicetree_fstab dm_crypt goldfish_events

[transport]
binder = devices

[props]
boot_devices =
hardware.vulkan =
vbmeta.digest =
vbmeta.hash_alg =
vbmeta.size =

# /proc/device-tree/firmware/android/fstab/vendor
[dt_fstab]
vendor.compatible = android,vendor
vendor.dev = /dev/block/platform/${mmio.vde}.virtio_mmio/by-name/vendor
vendor.type = ext4
vendor.mnt_flags = ro
vendor.fsmgr_flags = wait

[archive]
system = gpt-system
userdata = seed
vendor = image
metadata = raw
