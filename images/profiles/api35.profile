# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 35, Android 15. As 34; the archive ships data/empty_data_disk instead of
# a userdata seed and kernel_cmdline.txt (8250.nr_uarts=1).
include = era-bootconfig.inc

[profile]
id = api35
api = 35
android = 15
tier = 1

[kernel]
features += goldfish_pipe erofs_lz4 bpf_jit_sysctl cgroup1_memory

[transport]
pipe_device = goldfish_pipe_dprctd

[defaults]
ram_mib = 2560
dalvik_heap = 576m
cpuvulkan_version = 4206592

[archive]
userdata = empty_data_disk
