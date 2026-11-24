// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth controller on the console port "bluetooth" (bluetooth.h).
#include "bluetooth.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "van/devices/bluetooth/hci_controller.h"
#include "van/runtime/port_endpoint.h"

namespace van::runtime::android {
namespace {

namespace bt = van::devices::bluetooth;
using van::devices::virtio::ConsolePort;

class BluetoothEndpoint final : public PortEndpoint {
public:
    explicit BluetoothEndpoint(Runtime& rt) : rt_(rt), hci_(&rt.loop()) {}

    void attached(ConsolePort& port) override
    {
        hci_.set_output([&port](const uint8_t* data, size_t len) { return port.write(data, len); });
    }
    size_t on_data(ConsolePort&, const uint8_t* data, size_t len) override
    {
        hci_.receive(data, len);
        return len;
    }
    void on_guest_open(ConsolePort&, bool open) override
    {
        hci_.transport_open(open);
        rt_.log("android: bluetooth: the guest %s the port", open ? "opened" : "closed");
    }
    void on_writable(ConsolePort&) override { hci_.writable(); }
    // after the board's workers: no callback comes, no timer runs
    void stop() override
    {
        hci_.stop();
        const bt::HciController::Stats s = hci_.stats();
        char unknown[48] = "";
        if (s.unknown) {
            std::snprintf(unknown, sizeof(unknown), ", the last 0x%04x", static_cast<unsigned>(s.last_unknown));
        }
        rt_.log("android: bluetooth: %llu commands (%llu unknown%s), %llu resets, %llu inquiries (%llu ended), "
                "%llu pages, %llu events (%llu dropped), %llu data packets dropped",
                static_cast<unsigned long long>(s.commands), static_cast<unsigned long long>(s.unknown), unknown,
                static_cast<unsigned long long>(s.resets), static_cast<unsigned long long>(s.inquiries),
                static_cast<unsigned long long>(s.inquiries_done), static_cast<unsigned long long>(s.pages),
                static_cast<unsigned long long>(s.events), static_cast<unsigned long long>(s.dropped_events),
                static_cast<unsigned long long>(s.data_packets));
    }

private:
    Runtime& rt_;
    bt::HciController hci_;
};

}  // namespace

void add_bluetooth(Runtime& rt)
{
    std::string why;
    if (rt.add_port_endpoint("bluetooth", std::make_shared<BluetoothEndpoint>(rt), &why)) {
        rt.log("android: bluetooth: controller on console port bluetooth (Bluetooth 4.2, no radio)");
    } else {
        rt.log("android: bluetooth: no controller: %s", why.c_str());
    }
}

}  // namespace van::runtime::android
