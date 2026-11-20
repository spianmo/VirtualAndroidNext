// SPDX-License-Identifier: GPL-2.0-or-later
//
// The driver side of virtio-mmio and split virtqueues, following what Linux's
// drivers/virtio/virtio_mmio.c and virtio_ring.c do: probe, reset, feature
// negotiation, queue setup, available-ring publication with or without event
// index, kicks, used-ring reaping and interrupt acknowledgement.
#pragma once

#include <cstdint>
#include <algorithm>
#include <map>
#include <memory>
#include <vector>

#include "fake_guest.h"
#include "van/devices/mmio.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/split_queue.h"

namespace van_test {

namespace vd = van::devices::virtio;

struct Buf {
    uint64_t gpa;
    uint32_t len;
    bool writable;
};

class DriverQueue {
public:
    DriverQueue(FakeGuest& guest, uint16_t size, bool event_idx)
        : guest_(guest), size_(size), event_idx_(event_idx)
    {
        desc = guest.alloc(16 * uint64_t{size}, 16);
        avail = guest.alloc(6 + 2 * uint64_t{size}, 2);
        used = guest.alloc(6 + 8 * uint64_t{size}, 4);
        for (uint16_t i = 0; i < size; i++) free_.push_back(static_cast<uint16_t>(size - 1 - i));
        // Interrupt for every used buffer, as virtqueue_enable_cb does.
        set_used_event(0);
    }

    uint16_t size() const { return size_; }

    // Builds a chain (or one indirect descriptor pointing at a table) and
    // returns its head. Does not publish it.
    uint16_t add(const std::vector<Buf>& bufs, bool indirect = false)
    {
        if (indirect) {
            const uint64_t table = guest_.alloc(16 * bufs.size(), 16);
            for (size_t i = 0; i < bufs.size(); i++) {
                write_desc(table, static_cast<uint16_t>(i), bufs[i], i + 1 < bufs.size(), static_cast<uint16_t>(i + 1));
            }
            const uint16_t head = take();
            const uint64_t d = desc + 16 * uint64_t{head};
            guest_.put<uint64_t>(d, table);
            guest_.put<uint32_t>(d + 8, static_cast<uint32_t>(16 * bufs.size()));
            guest_.put<uint16_t>(d + 12, vd::kDescFlagIndirect);
            guest_.put<uint16_t>(d + 14, 0);
            chains_[head] = 1;
            return head;
        }
        std::vector<uint16_t> ids;
        for (size_t i = 0; i < bufs.size(); i++) ids.push_back(take());
        for (size_t i = 0; i < bufs.size(); i++) {
            const bool next = i + 1 < bufs.size();
            write_desc(desc, ids[i], bufs[i], next, next ? ids[i + 1] : 0);
        }
        chains_[ids[0]] = static_cast<uint16_t>(ids.size());
        chain_ids_[ids[0]] = ids;
        return ids[0];
    }

    // Puts `head` into the available ring; returns the old avail index.
    uint16_t publish(uint16_t head)
    {
        const uint16_t old = avail_idx_;
        guest_.put<uint16_t>(avail + 4 + 2 * uint64_t{static_cast<uint16_t>(avail_idx_ % size_)}, head);
        avail_idx_++;
        __atomic_store_n(reinterpret_cast<uint16_t*>(guest_.host(avail + 2)), avail_idx_, __ATOMIC_SEQ_CST);
        return old;
    }

    // virtqueue_kick_prepare(): should the driver notify the device?
    bool needs_kick(uint16_t old_idx)
    {
        // Sequentially consistent after publish()'s index store (virtio_mb).
        if (event_idx_) {
            const uint16_t event = load_index(used + 4 + 8 * uint64_t{size_});
            return vd::vring_need_event(event, avail_idx_, old_idx);
        }
        return (load_index(used) & vd::kUsedFlagNoNotify) == 0;
    }

    // Next used element, if any; recycles its descriptors.
    bool get_used(uint32_t& id, uint32_t& len)
    {
        const uint16_t used_idx = load_index(used + 2);
        if (used_idx == last_used_) return false;
        const uint64_t e = used + 4 + 8 * uint64_t{static_cast<uint16_t>(last_used_ % size_)};
        id = guest_.get<uint32_t>(e);
        len = guest_.get<uint32_t>(e + 4);
        last_used_++;
        if (event_idx_) set_used_event(last_used_);
        recycle(static_cast<uint16_t>(id));
        return true;
    }

    // Ring indices and flags are shared with the device while it runs on
    // another thread: atomic, as the device side reads them.
    void set_used_event(uint16_t v) { store_index(avail + 4 + 2 * uint64_t{size_}, v); }
    void set_avail_flags(uint16_t f) { store_index(avail, f); }
    void write_raw_desc(uint16_t i, uint64_t addr, uint32_t len, uint16_t flags, uint16_t next)
    {
        const uint64_t d = desc + 16 * uint64_t{i};
        guest_.put<uint64_t>(d, addr);
        guest_.put<uint32_t>(d + 8, len);
        guest_.put<uint16_t>(d + 12, flags);
        guest_.put<uint16_t>(d + 14, next);
    }
    size_t free_count() const { return free_.size(); }

    // Republishes descriptor `head` without bookkeeping (long ring tests).
    void republish_raw(uint16_t head) { publish(head); }
    bool reap_raw(uint32_t& id, uint32_t& len)
    {
        const uint16_t used_idx = load_index(used + 2);
        if (used_idx == last_used_) return false;
        const uint64_t e = used + 4 + 8 * uint64_t{static_cast<uint16_t>(last_used_ % size_)};
        id = guest_.get<uint32_t>(e);
        len = guest_.get<uint32_t>(e + 4);
        last_used_++;
        return true;
    }

    uint64_t desc = 0;
    uint64_t avail = 0;
    uint64_t used = 0;

private:
    uint16_t load_index(uint64_t gpa) const
    {
        return __atomic_load_n(reinterpret_cast<const uint16_t*>(guest_.host(gpa)), __ATOMIC_SEQ_CST);
    }
    void store_index(uint64_t gpa, uint16_t v)
    {
        __atomic_store_n(reinterpret_cast<uint16_t*>(guest_.host(gpa)), v, __ATOMIC_SEQ_CST);
    }
    uint16_t take()
    {
        const uint16_t id = free_.back();
        free_.pop_back();
        return id;
    }
    void recycle(uint16_t head)
    {
        auto it = chain_ids_.find(head);
        if (it != chain_ids_.end()) {
            for (uint16_t i : it->second) free_.push_back(i);
            chain_ids_.erase(it);
        } else {
            free_.push_back(head);
        }
        chains_.erase(head);
    }
    void write_desc(uint64_t table, uint16_t i, const Buf& b, bool next, uint16_t next_id)
    {
        const uint64_t d = table + 16 * uint64_t{i};
        guest_.put<uint64_t>(d, b.gpa);
        guest_.put<uint32_t>(d + 8, b.len);
        guest_.put<uint16_t>(d + 12, static_cast<uint16_t>((next ? vd::kDescFlagNext : 0) |
                                                          (b.writable ? vd::kDescFlagWrite : 0)));
        guest_.put<uint16_t>(d + 14, next_id);
    }

    FakeGuest& guest_;
    uint16_t size_;
    bool event_idx_;
    uint16_t avail_idx_ = 0;
    uint16_t last_used_ = 0;
    std::vector<uint16_t> free_;
    std::map<uint16_t, uint16_t> chains_;
    std::map<uint16_t, std::vector<uint16_t>> chain_ids_;
};

class VirtioDriver {
public:
    VirtioDriver(van::devices::MmioDevice& dev, FakeGuest& guest) : dev_(dev), guest_(guest) {}

    uint32_t r(uint32_t off) { return static_cast<uint32_t>(dev_.mmio_read(off, 4)); }
    void w(uint32_t off, uint32_t v) { dev_.mmio_write(off, 4, v); }

    uint64_t device_features()
    {
        w(vd::mmio_reg::kDeviceFeaturesSel, 1);
        uint64_t f = uint64_t{r(vd::mmio_reg::kDeviceFeatures)} << 32;
        w(vd::mmio_reg::kDeviceFeaturesSel, 0);
        return f | r(vd::mmio_reg::kDeviceFeatures);
    }

    // virtio_mmio_probe() + virtio_dev_probe() + find_vqs(). Returns false
    // where Linux would give up.
    bool probe(uint64_t wanted, const std::vector<uint16_t>& queue_sizes)
    {
        using namespace vd::mmio_reg;
        if (r(kMagicValue) != vd::kMmioMagic || r(kVersion) != 2 || r(kDeviceId) == 0) return false;
        w(kStatus, 0);
        w(kStatus, vd::kStatusAcknowledge);
        w(kStatus, vd::kStatusAcknowledge | vd::kStatusDriver);
        features = device_features() & (wanted | vd::feature_bit(vd::kFeatureVersion1));
        w(kDriverFeaturesSel, 1);
        w(kDriverFeatures, static_cast<uint32_t>(features >> 32));
        w(kDriverFeaturesSel, 0);
        w(kDriverFeatures, static_cast<uint32_t>(features));
        w(kStatus, vd::kStatusAcknowledge | vd::kStatusDriver | vd::kStatusFeaturesOk);
        if (!(r(kStatus) & vd::kStatusFeaturesOk)) return false;
        const bool event_idx = features & vd::feature_bit(vd::kFeatureRingEventIdx);
        for (size_t i = 0; i < queue_sizes.size(); i++) {
            w(kQueueSel, static_cast<uint32_t>(i));
            if (r(kQueueReady) != 0) return false;
            const uint32_t max = r(kQueueNumMax);
            if (max == 0) return false;
            const uint16_t size = static_cast<uint16_t>(std::min<uint32_t>(queue_sizes[i], max));
            queues.push_back(std::make_unique<DriverQueue>(guest_, size, event_idx));
            DriverQueue& q = *queues.back();
            w(kQueueNum, size);
            w(kQueueDescLow, static_cast<uint32_t>(q.desc));
            w(kQueueDescHigh, static_cast<uint32_t>(q.desc >> 32));
            w(kQueueDriverLow, static_cast<uint32_t>(q.avail));
            w(kQueueDriverHigh, static_cast<uint32_t>(q.avail >> 32));
            w(kQueueDeviceLow, static_cast<uint32_t>(q.used));
            w(kQueueDeviceHigh, static_cast<uint32_t>(q.used >> 32));
            w(kQueueReady, 1);
            if (r(kQueueReady) != 1) return false;
        }
        w(kStatus, vd::kStatusAcknowledge | vd::kStatusDriver | vd::kStatusFeaturesOk | vd::kStatusDriverOk);
        return true;
    }

    // Adds, publishes and (if needed) kicks one request.
    uint16_t submit(unsigned queue, const std::vector<Buf>& bufs, bool indirect = false)
    {
        DriverQueue& q = *queues[queue];
        const uint16_t head = q.add(bufs, indirect);
        const uint16_t old = q.publish(head);
        if (q.needs_kick(old)) kick(queue);
        return head;
    }

    void kick(unsigned queue) { w(vd::mmio_reg::kQueueNotify, queue); }

    // vm_interrupt(): read and acknowledge.
    uint32_t interrupt()
    {
        const uint32_t s = r(vd::mmio_reg::kInterruptStatus);
        w(vd::mmio_reg::kInterruptAck, s);
        return s;
    }

    uint64_t features = 0;
    std::vector<std::unique_ptr<DriverQueue>> queues;

private:
    van::devices::MmioDevice& dev_;
    FakeGuest& guest_;
};

}  // namespace van_test
