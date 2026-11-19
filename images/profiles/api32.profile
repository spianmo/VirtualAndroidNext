# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 32, Android 12L. First bootconfig release; pipe clients try vsock
# first and fall back to /dev/goldfish_pipe.
include = era-bootconfig.inc

[profile]
id = api32
api = 32
android = 12L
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
