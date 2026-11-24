# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 33, Android 13. As 31/32: bootconfig; the graphics pipes on
# /dev/goldfish_pipe, the other services on vsock with /dev/goldfish_pipe as
# their fallback.
include = era-bootconfig.inc

[profile]
id = api33
api = 33
android = 13
tier = 1

[kernel]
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
