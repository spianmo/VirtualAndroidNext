// SPDX-License-Identifier: GPL-2.0-or-later
//
// A virtio-net device without a network: it exists so that the stock slot
// a003400 is virtio1 with a "net" child (the vendor genfscon labels
// a003400.virtio_mmio/virtio1/net) and the disks keep virtio2..6. The link is
// reported down by default, transmitted frames are dropped, nothing is ever
// received. A real network backend replaces it later.
#pragma once

#include <array>
#include <cstdint>

#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace net {
inline constexpr unsigned kFeatureMac = 5;
inline constexpr unsigned kFeatureStatus = 16;
inline constexpr uint16_t kStatusLinkUp = 1;
inline constexpr uint32_t kConfigSize = 10;  // mac[6], status, max_virtqueue_pairs
}  // namespace net

class VirtioNetPlaceholder final : public VirtioDevice {
public:
    struct Config {
        std::array<uint8_t, 6> mac{0x52, 0x54, 0x00, 0x12, 0x34, 0x56};  // the emulator's default
        bool link_up = false;
    };

    VirtioNetPlaceholder() : VirtioNetPlaceholder(Config{}) {}
    explicit VirtioNetPlaceholder(Config config) : config_(config) {}

    uint32_t device_id() const override { return kDeviceIdNet; }
    uint64_t device_features() const override;
    unsigned num_queues() const override { return 2; }  // receiveq1, transmitq1
    uint32_t config_size() const override { return net::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;

    uint64_t dropped_frames() const { return dropped_; }

private:
    Config config_;
    uint64_t dropped_ = 0;
};

}  // namespace van::devices::virtio
