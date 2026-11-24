// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android extension's Bluetooth (runtime/README.md, Bluetooth): the
// controller of devices/ (van/devices/bluetooth/hci_controller.h) as the
// endpoint of the console port "bluetooth", which the guest's
// bt_vhci_forwarder joins to /dev/vhci.
#pragma once

#include "van/runtime/runtime.h"

namespace van::runtime::android {

// From the extension's init: the controller on the run's port "bluetooth",
// its timers on the runtime's device loop. Logs where it went, or why the
// port has none (no such port below API 31, an option file sink for it).
void add_bluetooth(Runtime& rt);

}  // namespace van::runtime::android
