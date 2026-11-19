// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-rng (virtio 1.x, section 5.4): fills every device-writable buffer
// with bytes from an EntropySource.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

class EntropySource {
public:
    virtual ~EntropySource() = default;
    // Fills [data, data + len); false on failure.
    virtual bool fill(uint8_t* data, size_t len) = 0;
};

// The host's random source (getentropy()).
class SystemEntropySource final : public EntropySource {
public:
    bool fill(uint8_t* data, size_t len) override;
};

class VirtioRng final : public VirtioDevice {
public:
    // `source` must outlive the device; null uses an internal
    // SystemEntropySource.
    explicit VirtioRng(EntropySource* source = nullptr);

    uint32_t device_id() const override { return kDeviceIdEntropy; }
    uint64_t device_features() const override { return 0; }
    unsigned num_queues() const override { return 1; }
    void queue_notify(VirtioTransport& transport, unsigned index) override;

private:
    SystemEntropySource system_;
    EntropySource* source_;
    std::vector<HostRange> ranges_;
};

}  // namespace van::devices::virtio
