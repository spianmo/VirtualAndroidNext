// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/net_placeholder.h"

#include <cstring>

#include "van/devices/virtio/split_queue.h"

namespace van::devices::virtio {

uint64_t VirtioNetPlaceholder::device_features() const
{
    return feature_bit(net::kFeatureMac) | feature_bit(net::kFeatureStatus);
}

void VirtioNetPlaceholder::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    uint8_t space[net::kConfigSize] = {};
    std::memcpy(space, config_.mac.data(), 6);
    const uint16_t status = config_.link_up ? net::kStatusLinkUp : 0;
    std::memcpy(space + 6, &status, 2);
    const uint16_t pairs = 1;
    std::memcpy(space + 8, &pairs, 2);
    std::memcpy(dst, space + offset, len);
}

void VirtioNetPlaceholder::queue_notify(VirtioTransport& transport, unsigned index)
{
    if (index != 1) {
        return;  // receive buffers stay with the device: nothing ever arrives
    }
    DescriptorChain chain;
    for (;;) {
        SplitVirtqueue* q = transport.queue(index);
        if (!q) return;
        const SplitVirtqueue::Pop result = q->pop(chain);
        if (result == SplitVirtqueue::Pop::Empty) break;
        if (result == SplitVirtqueue::Pop::Error) {
            transport.device_error(q->error().c_str());
            return;
        }
        dropped_++;
        q->push(chain.head, 0);
        transport.notify_used(index);
    }
}

}  // namespace van::devices::virtio
