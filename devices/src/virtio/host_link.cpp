// SPDX-License-Identifier: GPL-2.0-or-later
#include <chrono>
#include <cstdlib>
#include <thread>

#include "van/devices/log.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

void VirtioHostLink::bind(VirtioHost* host)
{
    host_.store(host, std::memory_order_seq_cst);
    if (host) return;
    // Calls that saw the old host finish under its lock; later ones see
    // nullptr. Detaching is rare: poll rather than slow down run().
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (users_.load(std::memory_order_seq_cst) != 0) {
        if (std::chrono::steady_clock::now() > deadline) {
            log(LogLevel::Error, "virtio", "host calls still running 10 s into detaching the transport");
            std::abort();
        }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
}

}  // namespace van::devices::virtio
