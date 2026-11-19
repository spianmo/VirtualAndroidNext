# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 36, Android 16 (also used for 36.1). netbpfload rejects BPF programs
# that report no JIT length. RAM and Vulkan defaults as 35 (the stock
# emulator's values for 36 were not measured).
include = era-bootconfig.inc

[profile]
id = api36
api = 36
android = 16
tier = 1

[kernel]
features += goldfish_pipe erofs_lz4 bpf_jit_sysctl bpf_jited_len cgroup1_memory

[transport]
pipe_device = goldfish_pipe_dprctd

[defaults]
ram_mib = 2560
dalvik_heap = 576m
cpuvulkan_version = 4206592

[archive]
userdata = empty_data_disk
