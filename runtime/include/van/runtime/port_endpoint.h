// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's host end of a named console port (runtime/README.md,
// Console ports).
#pragma once

#include "van/devices/virtio/console.h"

namespace van::runtime {

// A model such as an HCI controller on "bluetooth", added by name with
// Runtime::add_port_endpoint() in place of the port's default sink. Its
// handler callbacks run under the console's transport lock and must not
// block (devices' ConsolePortHandler). attached() hands it the port, which
// it may write to from any thread until stop() returns; Runtime::stop()
// calls stop() after the extensions' stop and the board's workers (no
// handler callback comes after it) and before the board goes.
class PortEndpoint : public devices::virtio::ConsolePortHandler {
public:
    virtual void attached(devices::virtio::ConsolePort& port) { (void)port; }
    virtual void stop() {}
};

}  // namespace van::runtime
