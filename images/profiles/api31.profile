# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 31, Android 12. First bootconfig release; pipe clients try vsock
# first and fall back to /dev/goldfish_pipe.
include = era-bootconfig.inc

[profile]
id = api31
api = 31
android = 12
tier = 2

[kernel]
features += goldfish_pipe cgroup1_memory

[transport]
pipe_device = goldfish_pipe

[defaults]
ram_mib = 2048
dalvik_heap = 512m
cpuvulkan_version = 4202496

[archive]
userdata = seed
