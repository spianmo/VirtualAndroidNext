# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 31, Android 12. First bootconfig release; the graphics pipes use
# /dev/goldfish_pipe only, the other services try vsock first and fall back
# to /dev/goldfish_pipe.
include = era-bootconfig.inc

[profile]
id = api31
api = 31
android = 12
tier = 2

[boot]
# No debug ramdisk: first-stage init sets INIT_FORCE_DEBUGGABLE only when it
# also copies /userdebug_plat_sepolicy.cil, which second-stage init then
# compiles instead of the image's platform policy; prepare provides none.
debug_ramdisk = none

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
