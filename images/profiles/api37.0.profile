# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 37.0, Android 17: the default image. /data adds checkpoint=block
# (dm-bow); cgroup v1 memory is optional; gralloc defaults to ranchu (the
# host-composer path; minigbm needs virtio-gpu). libqemupipe opens the
# graphics pipes only on /dev/goldfish_pipe_dprctd and every other service
# only on vsock: no fallback either way.
include = era-bootconfig.inc

[profile]
id = api37.0
api = 37.0
android = 17
tier = 1

[kernel]
features += erofs_lz4 bpf_jit_sysctl bpf_jited_len dm_bow virtio_snd

[devices]
# the sound card, as the stock emulator's board has it from 33 on (VirtioSndCard)
sound = 1
# hvc2 "uwb" (UWB HAL) from 36 on
console_ports = hvc hvc hvc:uwb port:bluetooth
# the radio HAL's "modem" (android.hardware.radio-service.ranchu, 36 on) on
# a second virtio-serial device, port 1 (vport9p1), as the stock board's
console2 = 1
console2_ports = - port:modem

# The image's c2.goldfish H.264 and HEVC decoders on the host's decoders
# (android.hardware.media.c2-service-goldfish registers a family when its
# ro.boot.qemu.hwcodec.<family> is 2); VP8/VP9 (vpxdec) stay the guest's.
[options]
host_codecs = props:qemu.hwcodec.avcdec=2 props:qemu.hwcodec.hevcdec=2

[transport]
pipe_device = goldfish_pipe_dprctd
services_fallback = none

[defaults]
ram_mib = 4096
dalvik_heap = 576m

[archive]
userdata = empty_data_disk
