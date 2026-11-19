// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/rng.h"

#include <algorithm>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif

#include "van/devices/virtio/split_queue.h"

namespace van::devices::virtio {

bool SystemEntropySource::fill(uint8_t* data, size_t len)
{
    while (len) {
        const size_t n = std::min<size_t>(len, 256);  // getentropy() limit
        if (::getentropy(data, n) != 0) return false;
        data += n;
        len -= n;
    }
    return true;
}

VirtioRng::VirtioRng(EntropySource* source) : source_(source ? source : &system_) {}

void VirtioRng::queue_notify(VirtioTransport& transport, unsigned index)
{
    const GuestMemory& memory = transport.memory();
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
        ranges_.clear();
        uint32_t written = 0;
        if (chain.host_ranges(memory, true, 0, chain.writable_bytes, ranges_)) {
            bool ok = true;
            for (const HostRange& r : ranges_) {
                ok = ok && source_->fill(r.data, r.size);
            }
            if (ok) written = static_cast<uint32_t>(chain.writable_bytes);
        }
        q->push(chain.head, written);
        transport.notify_used(index);
    }
}

}  // namespace van::devices::virtio
