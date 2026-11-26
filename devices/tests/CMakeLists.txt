# SPDX-License-Identifier: GPL-2.0-or-later
#
# Unit tests drive each model the way its Linux driver does, against fake
# guest memory. One executable per area.

set(VAN_DEVICES_TESTS
    mmio_bus
    irq
    guest_memory
    event_loop
    fdt
    split_queue
    virtio_mmio
    virtio_blk
    virtio_rng
    virtio_vsock
    vsock_pipe
    virtio_console
    virtio_input
    virtio_net
    virtio_snd
    virtio_hwsim
    battery
    sync
    pipe
    address_space
    pl031
    board
    teardown
    at_modem
    sim_card
    modem_calls
    uci_controller
    bt_hci
    bt_le
)
foreach(name IN LISTS VAN_DEVICES_TESTS)
    add_executable(van-devices-test-${name} test_${name}.cpp)
    target_include_directories(van-devices-test-${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
    target_link_libraries(van-devices-test-${name} PRIVATE van::devices)
    van_target_defaults(van-devices-test-${name})
    van_add_test(NAME devices-${name} SUITE unit COMMAND van-devices-test-${name})
endforeach()
# the API 37 guest's HCI traffic, which the Bluetooth controller's test replays
target_compile_definitions(van-devices-test-bt_hci PRIVATE
    VAN_BT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/data/bt-api37-enable.txt")

# The Bluetooth controller's command table against its generator and the
# input it names (tools/bt/README.md): VAN_BT_HCI_PDL is that
# hci_packets.pdl
set(VAN_BT_HCI_PDL "" CACHE FILEPATH "hci_packets.pdl of devices/src/bluetooth/hci_table.inc")
if(VAN_BT_HCI_PDL)
    van_add_python_test(NAME devices-bt-hci-table SUITE tooling
        SCRIPT "${PROJECT_SOURCE_DIR}/tools/bt/tests/test_hci_gen.py"
        ARGS --gen "${PROJECT_SOURCE_DIR}/tools/bt/hci_gen.py" --pdl "${VAN_BT_HCI_PDL}"
            --table "${PROJECT_SOURCE_DIR}/devices/src/bluetooth/hci_table.inc"
        REQUIRES "${VAN_BT_HCI_PDL}")
else()
    message(STATUS "devices-bt-hci-table: skipped, VAN_BT_HCI_PDL is not set")
endif()

# The board's DTB decompiled by dtc: node set, sysfs-relevant names, no dtc
# warnings. Registered when dtc is found (VAN_DTC overrides the search).
find_program(VAN_DTC NAMES dtc DOC "Device tree compiler used by devices-dtb-dtc")
if(VAN_DTC)
    van_add_python_test(NAME devices-dtb-dtc SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_dtb_dtc.py"
        ARGS --tool $<TARGET_FILE:van-devices-dtb> --dtc "${VAN_DTC}"
        REQUIRES "${VAN_DTC}")
else()
    message(STATUS "devices-dtb-dtc: skipped, dtc not found (set VAN_DTC)")
endif()

# The board against the stock images' vendor SELinux policy (genfscon sysfs
# paths). Needs unpacked images: VAN_DEVICES_STOCK_ROOT is a directory of
# <api>-default/ trees containing vendor/etc/selinux/vendor_sepolicy.cil.
set(VAN_DEVICES_STOCK_ROOT "" CACHE PATH "Unpacked stock images for devices-stock-genfscon")
if(VAN_DEVICES_STOCK_ROOT)
    van_add_python_test(NAME devices-stock-genfscon SUITE integration
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_stock_genfscon.py"
        ARGS --tool $<TARGET_FILE:van-devices-dtb> --root "${VAN_DEVICES_STOCK_ROOT}"
        REQUIRES "${VAN_DEVICES_STOCK_ROOT}")
else()
    message(STATUS "devices-stock-genfscon: skipped, VAN_DEVICES_STOCK_ROOT is not set")
endif()
