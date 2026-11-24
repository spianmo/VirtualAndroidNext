# SPDX-License-Identifier: GPL-2.0-or-later
#
# API 36, Android 16 (also used for 36.1). netbpfload rejects BPF programs
# that report no JIT length. RAM as 35 (the stock emulator's value for 36 was
# not measured). Pipe transport as 37.0: no fallback either way.
include = era-bootconfig.inc

[profile]
id = api36
api = 36
android = 16
tier = 1

[kernel]
features += erofs_lz4 bpf_jit_sysctl bpf_jited_len cgroup1_memory virtio_snd

[devices]
# the sound card, as the stock emulator's board has it from 33 on (VirtioSndCard)
sound = 1
# hvc2 "uwb" (UWB HAL) from 36 on
console_ports = hvc hvc hvc:uwb port:bluetooth
# the radio HAL's "modem" (android.hardware.radio-service.ranchu, 36 on) on
# a second virtio-serial device, port 1 (vport9p1), as the stock board's
console2 = 1
console2_ports = - port:modem

[transport]
pipe_device = goldfish_pipe_dprctd
services_fallback = none

[defaults]
ram_mib = 2560
dalvik_heap = 576m

[archive]
userdata = empty_data_disk
