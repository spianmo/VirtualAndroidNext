# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 37.0, Android 17: the default image. /data adds checkpoint=block
# (dm-bow); cgroup v1 memory is optional; gralloc is selectable (ranchu is the
# host-composer path, minigbm needs virtio-gpu).
include = era-bootconfig.inc

[profile]
id = api37.0
api = 37.0
android = 17
tier = 1

[kernel]
features += goldfish_pipe erofs_lz4 bpf_jit_sysctl bpf_jited_len dm_bow

[transport]
pipe_device = goldfish_pipe_dprctd

[props]
hardware.gralloc = ranchu

[defaults]
ram_mib = 4096
dalvik_heap = 576m
cpuvulkan_version = 4210688

[archive]
userdata = empty_data_disk
