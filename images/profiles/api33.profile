# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 33, Android 13. As 31/32: bootconfig, vsock first, /dev/goldfish_pipe
# fallback.
include = era-bootconfig.inc

[profile]
id = api33
api = 33
android = 13
tier = 1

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
