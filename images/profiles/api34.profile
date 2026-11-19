# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 34, Android 14. The pipe fallback device is /dev/goldfish_pipe_dprctd;
# system_dlkm is EROFS (lz4); bpfloader writes the BPF JIT sysctls.
include = era-bootconfig.inc

[profile]
id = api34
api = 34
android = 14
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
userdata = seed
