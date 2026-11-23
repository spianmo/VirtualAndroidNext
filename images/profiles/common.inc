# SPDX-License-Identifier: GPL-2.0-or-later
#
# Contract shared by every API level: the ranchu board, the disk order, the
# graphics pipe transport and the defaults. Included by the era files; not a
# profile.

[profile]
abi = arm64-v8a
page_size = 4096
# Phone images only; wear, tv, automotive, desktop and XR have no profile.
tags = default google_apis google_apis_playstore aosp_atd google_atd

[board]
# /firmware/android/hardware in the device tree.
hardware = ranchu
# virtio-mmio transport of disk slot n (vda..vde, virtio2..6):
# disk_mmio_base + n * disk_mmio_stride, fixed by the vendor fstab and SELinux
# genfscon. Profiles name the addresses as ${mmio.vda} .. ${mmio.vde}.
disk_mmio_base = 0xa003600
disk_mmio_stride = 0x200

[disks]
vda = system
vdb = cache
vdc = userdata
vdd = metadata
vde = vendor

# Device switches of the ranchu board (1 present, 0 absent). The disks are
# always present.
[devices]
# virtio-rng a003200, virtio-net a003400
rng = 1
net = 1
# goldfish_battery a040000, goldfish_sync a070000, pl031 9010000
battery = 1
sync = 1
rtc = 1
# goldfish_pipe a060000: the graphics pipes on every API level
pipe = 1
address_space = 1
# virtio devices after a003e00 (virtio7+): vsock, console (ports below),
# touchscreens virtio_input_multi_touch_1..N, keyboard
vsock = 0
console = 0
console_ports =
touchscreens = 1
keyboard = 1
# goldfish_events a050000 (keypad and touch before virtio-input)
goldfish_events = 0

[boot]
initrd = ramdisk
dt_fstab = none
selinux = enforcing
# First-stage init copies /adb_debug.prop to /debug_ramdisk when
# /force_debuggable exists (Android 12L+ needs no other file); second-stage
# init loads it on an unlocked device (androidboot.verifiedbootstate other
# than green).
debug_ramdisk = force_debuggable

[defaults]
# Values a profile or the user may change; referenced as ${name}.
userdata_mib = 6144
cache_mib = 66
# 720x1280 at xhdpi (360 dp wide): smaller frames for the interpreter; the
# stock emulator uses 1080x2340 at 440.
lcd_density = 320
skin = 720x1280
vsync = 60
# gfxstream over ANGLE reports OpenGL ES 3.0.
opengles_version = 196608
# The guest's Vulkan HAL (vulkan.ranchu) only with a host renderer that has
# Vulkan, as the stock emulator does: van_gfx has it off, and the guest
# driver would wait forever for the host's first answer.
vulkan =
# Filter of the logcat stream on hvc1 (or the logcat pipe); the stock *:V
# costs guest CPU.
logcat = *:I
wifi = 0
first_stage_console =

[transport]
# The graphics pipe services reach the host only through the goldfish pipe
# device (libqemupipe: strcmp against these names, then open the device).
graphics = goldfish_pipe
graphics_services = opengles GLProcessPipe refcount
vsock_guest_cid = 77
vsock_host_cid = 2
vsock_pipe_port = 5000
# Clients probe this port; the host must refuse it.
vsock_refused_port = 5001
adb_port = 5555

# Properties the host serves through the qemud "boot-properties" service
# (qemu-props), every API level.
[qemud_props]
ro.opengles.version = ${opengles_version}
dalvik.vm.heapsize = ${dalvik_heap}
qemu.sf.lcd_density = ${lcd_density}
# 0: no hardware navigation keys, Android draws its navigation bar.
qemu.hw.mainkeys = 0
qemu.sf.fake_camera = none
qemu.timezone = ${timezone?}
