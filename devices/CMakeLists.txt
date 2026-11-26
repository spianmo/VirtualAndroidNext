# SPDX-License-Identifier: GPL-2.0-or-later
#
# Host device models of the stock emulator's ranchu board (devices/README.md).

find_package(Threads REQUIRED)

add_library(van_devices STATIC
    src/log.cpp
    src/mmio_bus.cpp
    src/irq.cpp
    src/guest_memory.cpp
    src/clock.cpp
    src/event_loop.cpp
    src/fdt.cpp
    src/pl031.cpp
    src/bluetooth/att_server.cpp
    src/bluetooth/hci_controller.cpp
    src/bluetooth/le.cpp
    src/ranchu_board.cpp
    src/virtio/split_queue.cpp
    src/virtio/host_link.cpp
    src/virtio/mmio_transport.cpp
    src/virtio/block_backend.cpp
    src/virtio/blk.cpp
    src/virtio/rng.cpp
    src/virtio/net.cpp
    src/virtio/vsock.cpp
    src/virtio/vsock_pipe.cpp
    src/virtio/console.cpp
    src/virtio/input.cpp
    src/virtio/sound.cpp
    src/virtio/wifi_hwsim.cpp
    src/goldfish/battery.cpp
    src/goldfish/sync.cpp
    src/goldfish/pipe_core.cpp
    src/goldfish/pipe.cpp
    src/goldfish/address_space.cpp
    src/modem/at_modem.cpp
    src/modem/calls.cpp
    src/modem/sim_card.cpp
    src/uwb/uci_controller.cpp
)
add_library(van::devices ALIAS van_devices)
target_include_directories(van_devices PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(van_devices PUBLIC Threads::Threads)
# Device handlers run inside the kernel's MMIO-call bridge: no exceptions.
# RTTI stays on: the public API is polymorphic (MmioDevice, VirtioDevice,
# BlockBackend, ...), and consumers built with RTTI (the runtime, the tests,
# UBSan's vptr check) need the typeinfo of these classes to link.
van_target_defaults(van_devices NO_EXCEPTIONS)
target_compile_options(van_devices PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tools)
    add_subdirectory(tests)
endif()
