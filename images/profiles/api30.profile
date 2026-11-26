# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 30, Android 11. Properties still on the command line; goldfish and
# virtio drivers are modules in the ramdisk (overlay). FBE with metadata
# encryption (dm-default-key) on /data, /metadata on the vdd GPT. binderfs.
include = era-cmdline.inc

[profile]
id = api30
api = 30
android = 11
# Not supported (tier 0): the reason the library gives.
tier = 0
note = Android 11 needs the ION allocator and adb over the goldfish pipe, which the kernel and the runtime do not have

[boot]
modules_overlay = lib/modules/modules.load
# No debug ramdisk: first-stage init sets INIT_FORCE_DEBUGGABLE only when it
# also copies /userdebug_plat_sepolicy.cil, which second-stage init then
# compiles instead of the image's platform policy; prepare provides none.
debug_ramdisk = none

[kernel]
cmdline = 8250.nr_uarts=1 printk.devkmsg=on loop.max_part=7 mac80211_hwsim.radios=0
features += binderfs module_sink virtio_input goldfish_address_space dm_verity dm_default_key fscrypt fsverity unicode quota

[transport]
binder = binderfs

[cmdline_props]
qemu.camera_protocol_ver = 1

[archive]
system = gpt-super
userdata = seed
vendor = image
metadata = gpt-metadata
