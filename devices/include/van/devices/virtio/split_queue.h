// SPDX-License-Identifier: GPL-2.0-or-later
//
// Device side of a split virtqueue (virtio 1.x, section 2.7): descriptor
// chains with indirect tables, the used ring, and notification suppression
// with or without VIRTIO_F_RING_EVENT_IDX.
//
// Not thread-safe: the transport serializes access.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "van/devices/guest_memory.h"

namespace van::devices::virtio {

inline constexpr uint16_t kDescFlagNext = 1;
inline constexpr uint16_t kDescFlagWrite = 2;
inline constexpr uint16_t kDescFlagIndirect = 4;
inline constexpr uint16_t kAvailFlagNoInterrupt = 1;
inline constexpr uint16_t kUsedFlagNoNotify = 1;

// vring_need_event(): should the other side be notified, given its event
// index and the index moving from old_idx to new_idx.
constexpr bool vring_need_event(uint16_t event_idx, uint16_t new_idx, uint16_t old_idx)
{
    return static_cast<uint16_t>(new_idx - event_idx - 1) < static_cast<uint16_t>(new_idx - old_idx);
}

struct VirtqSegment {
    uint64_t gpa = 0;
    uint32_t len = 0;
    bool writable = false;
};

// One available buffer: device-readable segments first, then device-writable
// ones. Offsets in the helpers count bytes within the readable or the
// writable part.
class DescriptorChain {
public:
    uint16_t head = 0;
    std::vector<VirtqSegment> segments;
    uint64_t readable_bytes = 0;
    uint64_t writable_bytes = 0;

    void clear();
    // Bytes copied; short only if the chain is shorter or memory is unmapped.
    size_t read(const GuestMemory& memory, uint64_t offset, void* dst, size_t len) const;
    size_t write(const GuestMemory& memory, uint64_t offset, const void* src, size_t len) const;
    // Host ranges for [offset, offset + len) of the readable or writable part.
    bool host_ranges(const GuestMemory& memory, bool writable, uint64_t offset, uint64_t len,
                     std::vector<HostRange>& out) const;
};

class SplitVirtqueue {
public:
    enum class Pop { Chain, Empty, Error };

    // Rings at the given guest-physical addresses; each ring must lie in one
    // guest memory region with natural alignment (check valid()).
    SplitVirtqueue(const GuestMemory& memory, uint16_t size, uint64_t desc_gpa, uint64_t avail_gpa,
                   uint64_t used_gpa, uint64_t features);

    bool valid() const { return valid_; }
    const std::string& error() const { return error_; }
    uint16_t size() const { return size_; }
    bool event_idx() const { return event_idx_; }
    uint16_t last_avail_idx() const { return last_avail_; }
    uint16_t used_idx() const { return used_idx_; }
    // The driver's available index (buffers it has made available so far)
    uint16_t avail_idx() const;

    // Takes the next available chain. Empty also re-arms driver
    // notifications (avail_event) and re-checks, so no kick is missed.
    // Error describes a malformed chain or ring; the device must stop using
    // the queue (DEVICE_NEEDS_RESET).
    Pop pop(DescriptorChain& chain);

    // Returns a chain to the driver; `written` is the number of bytes the
    // device wrote into its writable part.
    void push(uint16_t head, uint32_t written);

    // After push(): true if the driver wants an interrupt for the buffers
    // used since the last call.
    bool should_interrupt();

private:
    bool walk(uint16_t head, DescriptorChain& chain);
    bool fail(std::string why);

    const GuestMemory& memory_;
    uint16_t size_;
    bool event_idx_;
    bool indirect_;
    bool valid_ = false;
    std::string error_;
    uint8_t* desc_ = nullptr;
    uint8_t* avail_ = nullptr;
    uint8_t* used_ = nullptr;
    uint16_t last_avail_ = 0;
    uint16_t used_idx_ = 0;
    uint16_t signalled_used_ = 0;
    bool signalled_used_valid_ = false;
};

}  // namespace van::devices::virtio
