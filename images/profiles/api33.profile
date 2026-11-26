# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 33, Android 13. As 31/32: bootconfig; the graphics pipes on
# /dev/goldfish_pipe (the kernel's pipe driver under that name: prepare passes
# goldfish_pipe_dprctd.device_name=goldfish_pipe), the other services on vsock
# with /dev/goldfish_pipe as their fallback.
include = era-bootconfig.inc

[profile]
id = api33
api = 33
android = 13
tier = 1

[kernel]
# The release ends in -mainline (kernel/README.md): this level's libvintf
# then skips its kernel requirements, which list no 6.18, instead of
# failing them (system_server's "internal problem with your device" dialog
# at every boot).
cmdline += uts_release_suffix=-mainline
# Android 13's libbinder knows no BR_TRANSACTION_PENDING_FROZEN (Linux 6.7
# on) and fails a oneway call that reaches a frozen process, which ends
# system_server once its app freezer froze an app (kernel/README.md): the
# return as before 6.7
cmdline += binder.pending_frozen=0
features += cgroup1_memory virtio_snd

[devices]
# the sound card, as the stock emulator's board has it from 33 on (VirtioSndCard)
sound = 1

[transport]
pipe_device = goldfish_pipe
services_fallback = goldfish_pipe

[defaults]
ram_mib = 2048
dalvik_heap = 512m

[archive]
userdata = seed

# Effects of the launch options: the boot animation stays. Without it the
# image's ranchu composer@2.4 HAL dereferences a null buffer at the first frame
# SurfaceFlinger presents and crashes.
[options]
no_boot_animation = none
