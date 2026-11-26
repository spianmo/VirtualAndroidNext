# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 32, Android 12L. As 31: the graphics pipes use /dev/goldfish_pipe
# only, the other services try vsock first and fall back to
# /dev/goldfish_pipe.
include = era-bootconfig.inc

[profile]
id = api32
api = 32
android = 12L
# Not supported (tier 0): the reason the library gives.
tier = 0
note = Android 12 and 12L run corrupted on more than one vCPU (ART and system_server crash); not supported until that is fixed

[kernel]
# cgroup.memory=nokmem: the stock kernel's built-in command line.
cmdline += cgroup.memory=nokmem
features += cgroup1_memory

[transport]
pipe_device = goldfish_pipe
services_fallback = goldfish_pipe

[defaults]
ram_mib = 2048
dalvik_heap = 512m

[archive]
userdata = seed
