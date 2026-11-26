# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 34, Android 14. The pipe device is /dev/goldfish_pipe_dprctd and the
# non-graphics services no longer fall back to it; system_dlkm is EROFS
# (lz4); bpfloader writes the BPF JIT sysctls.
include = era-bootconfig.inc

[profile]
id = api34
api = 34
android = 14
tier = 1

[kernel]
# The release ends in -mainline (kernel/README.md): this level's libvintf
# then skips its kernel requirements, which list no 6.18, instead of
# failing them (system_server's "internal problem with your device" dialog
# at every boot).
cmdline += uts_release_suffix=-mainline
features += erofs_lz4 bpf_jit_sysctl cgroup1_memory virtio_snd

[devices]
# the sound card, as the stock emulator's board has it from 33 on (VirtioSndCard)
sound = 1

[transport]
pipe_device = goldfish_pipe_dprctd
services_fallback = none

[defaults]
ram_mib = 2560
dalvik_heap = 576m

[archive]
userdata = seed

# Effects of the launch options: the boot animation stays. Without it the
# image's ranchu composer3 HAL dereferences a null buffer at the first frame
# SurfaceFlinger presents and crashes.
[options]
no_boot_animation = none
