# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 29, Android 10. First-stage init mounts system and vendor from super
# (dynamic partitions in system.img); the ramdisk is one gzip cpio without
# modules. Plain /data. Binder misc devices (init never mounts binderfs).
# Permissive SELinux.
include = era-cmdline.inc

[profile]
id = api29
api = 29
android = 10
# Not supported (tier 0): the reason the library gives.
tier = 0
note = Android 10's SELinux policy cannot run enforcing on this kernel
tags = default google_apis

[boot]
selinux = permissive
# No debug ramdisk: first-stage init sets INIT_FORCE_DEBUGGABLE only when it
# also copies /userdebug_plat_sepolicy.cil, which second-stage init then
# compiles instead of the image's platform policy; prepare provides none.
debug_ramdisk = none

[kernel]
# /dev/binder, /dev/hwbinder, /dev/vndbinder beside binderfs.
cmdline += binder.misc_devices=1
features += binder_devices virtio_input goldfish_address_space

[transport]
binder = devices

[archive]
system = gpt-super
userdata = seed
vendor = image
metadata = raw
