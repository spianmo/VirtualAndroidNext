// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android extension's Bluetooth (runtime/README.md, Bluetooth): the
// controller of devices/ (van/devices/bluetooth/hci_controller.h) as the
// endpoint of the console port "bluetooth", which the guest's
// bt_vhci_forwarder joins to /dev/vhci, and, where the host offers it
// (van_vm_host.bluetooth), the host's LE central behind it: the
// controller's calls go to the host's callbacks on the device models'
// event loop, the host's pushes (android_host.h, bluetooth_*()) to the
// run's controller through that loop.
#pragma once

#include "van/runtime/runtime.h"
#include "van/vm.h"

namespace van::runtime::android {

// From the extension's init: the controller on the run's port "bluetooth",
// its timers on the runtime's device loop; with `host` (the run's
// van_vm_host, checked; null: none) whose bluetooth is 1, the controller's
// LE central is the host's from now to the run's bluetooth_off(). Logs
// where it went, or why the port has none (no such port below API 31, an
// option file sink for it).
void add_bluetooth(Runtime& rt, const van_vm_host* host);

// The run's end (the extension's balanced off): the host's pushes reach it
// no more, and the host's scan and every peripheral still asked for are
// called off on this thread (bluetooth_scan(0, 0), bluetooth_connect(id,
// 0)); no callback reaches the host after it. Waits at most 2 s for a
// callback in progress: false (logged) when one did not return, its offs
// then not called. Idempotent; true without the host's Bluetooth.
bool bluetooth_off(Runtime& rt);

}  // namespace van::runtime::android
