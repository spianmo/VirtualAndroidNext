# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 29, Android 10. First-stage init mounts system and vendor from super
# (dynamic partitions in system.img); the ramdisk is one gzip cpio without
# modules. Plain /data. Binder misc devices. Permissive SELinux.
include = era-cmdline.inc

[profile]
id = api29
api = 29
android = 10
tier = 3
tags = default google_apis

[boot]
selinux = permissive

[kernel]
features += binder_devices virtio_input goldfish_address_space

[transport]
binder = devices

[archive]
system = gpt-super
userdata = seed
vendor = image
metadata = raw
