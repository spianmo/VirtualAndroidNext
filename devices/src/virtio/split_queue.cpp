// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/split_queue.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {
namespace {

// Ring layout (virtio 1.x, 2.7): descriptor {le64 addr; le32 len; le16 flags;
// le16 next}; avail {le16 flags; le16 idx; le16 ring[size]; le16 used_event};
// used {le16 flags; le16 idx; {le32 id; le32 len} ring[size]; le16 avail_event}.
constexpr uint64_t kDescSize = 16;

uint64_t desc_table_bytes(uint16_t size) { return kDescSize * size; }
uint64_t avail_bytes(uint16_t size) { return 6 + 2 * uint64_t{size}; }
uint64_t used_bytes(uint16_t size) { return 6 + 8 * uint64_t{size}; }

uint16_t load16(const uint8_t* p)
{
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

uint32_t load32(const uint8_t* p)
{
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

uint64_t load64(const uint8_t* p)
{
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

void store32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

// The ring indices are shared with the driver on another CPU. Every index
// access is sequentially consistent: a store followed by a load of another
// index is then ordered (STLR before LDAR on arm64), which is the device
// half of the driver's virtio_mb() pairs (avail_event vs. avail idx, used
// idx vs. used_event), without standalone fences (which ThreadSanitizer
// cannot model).
uint16_t load_index(const uint8_t* p)
{
    return __atomic_load_n(reinterpret_cast<const uint16_t*>(p), __ATOMIC_SEQ_CST);
}

void store_index(uint8_t* p, uint16_t v)
{
    __atomic_store_n(reinterpret_cast<uint16_t*>(p), v, __ATOMIC_SEQ_CST);
}

struct Desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

Desc read_desc(const uint8_t* table, uint32_t index)
{
    const uint8_t* p = table + kDescSize * index;
    return Desc{load64(p), load32(p + 8), load16(p + 12), load16(p + 14)};
}

}  // namespace

void DescriptorChain::clear()
{
    head = 0;
    segments.clear();
    readable_bytes = 0;
    writable_bytes = 0;
}

size_t DescriptorChain::read(const GuestMemory& memory, uint64_t offset, void* dst, size_t len) const
{
    auto* out = static_cast<uint8_t*>(dst);
    size_t done = 0;
    for (const VirtqSegment& s : segments) {
        if (s.writable || done == len) break;
        if (offset >= s.len) {
            offset -= s.len;
            continue;
        }
        const size_t n = std::min<uint64_t>(s.len - offset, len - done);
        if (!memory.read(s.gpa + offset, out + done, n)) break;
        done += n;
        offset = 0;
    }
    return done;
}

size_t DescriptorChain::write(const GuestMemory& memory, uint64_t offset, const void* src,
                              size_t len) const
{
    const auto* in = static_cast<const uint8_t*>(src);
    size_t done = 0;
    for (const VirtqSegment& s : segments) {
        if (!s.writable) continue;
        if (done == len) break;
        if (offset >= s.len) {
            offset -= s.len;
            continue;
        }
        const size_t n = std::min<uint64_t>(s.len - offset, len - done);
        if (!memory.write(s.gpa + offset, in + done, n)) break;
        done += n;
        offset = 0;
    }
    return done;
}

bool DescriptorChain::host_ranges(const GuestMemory& memory, bool writable, uint64_t offset,
                                  uint64_t len, std::vector<HostRange>& out) const
{
    const size_t before = out.size();
    uint64_t left = len;
    for (const VirtqSegment& s : segments) {
        if (s.writable != writable) continue;
        if (left == 0) break;
        if (offset >= s.len) {
            offset -= s.len;
            continue;
        }
        const uint64_t n = std::min<uint64_t>(s.len - offset, left);
        if (!memory.host_ranges(s.gpa + offset, n, writable, out)) {
            out.resize(before);
            return false;
        }
        left -= n;
        offset = 0;
    }
    if (left) {
        out.resize(before);
        return false;
    }
    return true;
}

SplitVirtqueue::SplitVirtqueue(const GuestMemory& memory, uint16_t size, uint64_t desc_gpa,
                               uint64_t avail_gpa, uint64_t used_gpa, uint64_t features)
    : memory_(memory),
      size_(size),
      event_idx_((features & feature_bit(kFeatureRingEventIdx)) != 0),
      indirect_((features & feature_bit(kFeatureRingIndirectDesc)) != 0)
{
    if (size == 0) {
        fail("queue size 0");
        return;
    }
    if (desc_gpa % 16 || avail_gpa % 2 || used_gpa % 4) {
        fail("misaligned ring");
        return;
    }
    desc_ = memory.host_pointer(desc_gpa, desc_table_bytes(size), false);
    avail_ = memory.host_pointer(avail_gpa, avail_bytes(size), false);
    used_ = memory.host_pointer(used_gpa, used_bytes(size), true);
    if (!desc_ || !avail_ || !used_) {
        fail("ring outside guest memory");
        return;
    }
    valid_ = true;
}

bool SplitVirtqueue::fail(std::string why)
{
    error_ = std::move(why);
    return false;
}

uint16_t SplitVirtqueue::avail_idx() const { return load_index(avail_ + 2); }

bool SplitVirtqueue::walk(uint16_t head, DescriptorChain& chain)
{
    chain.clear();
    chain.head = head;
    const uint8_t* table = desc_;
    uint32_t table_size = size_;
    uint32_t index = head;
    uint32_t visited = 0;
    bool in_indirect = false;
    for (;;) {
        if (index >= table_size) {
            return fail("descriptor index out of range");
        }
        if (++visited > table_size) {
            return fail("descriptor chain loops");
        }
        const Desc d = read_desc(table, index);
        if (d.flags & kDescFlagIndirect) {
            if (!indirect_) return fail("indirect descriptor not negotiated");
            if (in_indirect) return fail("nested indirect descriptor");
            if (d.flags & kDescFlagNext) return fail("indirect descriptor with NEXT");
            if (d.len == 0 || d.len % kDescSize || d.len / kDescSize > 0xffff) {
                return fail("bad indirect table length");
            }
            if (d.addr % 16) return fail("misaligned indirect table");
            const uint8_t* t = memory_.host_pointer(d.addr, d.len, false);
            if (!t) return fail("indirect table outside guest memory");
            table = t;
            table_size = d.len / kDescSize;
            index = 0;
            visited = 0;
            in_indirect = true;
            continue;
        }
        const bool writable = (d.flags & kDescFlagWrite) != 0;
        if (!writable && chain.writable_bytes) {
            return fail("readable descriptor after a writable one");
        }
        if (d.addr + d.len < d.addr) return fail("descriptor wraps the address space");
        if (d.len) {
            chain.segments.push_back(VirtqSegment{d.addr, d.len, writable});
            (writable ? chain.writable_bytes : chain.readable_bytes) += d.len;
        }
        if (!(d.flags & kDescFlagNext)) {
            return true;
        }
        index = d.next;
    }
}

SplitVirtqueue::Pop SplitVirtqueue::pop(DescriptorChain& chain)
{
    if (!valid_) return Pop::Error;
    uint16_t avail = avail_idx();
    if (avail == last_avail_) {
        if (event_idx_) {
            // Ask for a kick at the next buffer, then re-check: the driver
            // may have added one before it could see the new avail_event.
            store_index(used_ + 4 + 8 * uint64_t{size_}, last_avail_);
            avail = avail_idx();
        }
        if (avail == last_avail_) return Pop::Empty;
    }
    if (static_cast<uint16_t>(avail - last_avail_) > size_) {
        fail("available index ran ahead of the queue size");
        valid_ = false;
        return Pop::Error;
    }
    const uint16_t head = load16(avail_ + 4 + 2 * uint64_t{static_cast<uint16_t>(last_avail_ % size_)});
    if (!walk(head, chain)) {
        valid_ = false;
        return Pop::Error;
    }
    last_avail_++;
    if (event_idx_) {
        store_index(used_ + 4 + 8 * uint64_t{size_}, last_avail_);
    }
    return Pop::Chain;
}

void SplitVirtqueue::push(uint16_t head, uint32_t written)
{
    if (!valid_) return;
    uint8_t* elem = used_ + 4 + 8 * uint64_t{static_cast<uint16_t>(used_idx_ % size_)};
    store32(elem, head);
    store32(elem + 4, written);
    used_idx_++;
    store_index(used_ + 2, used_idx_);  // publishes the element written above
}

bool SplitVirtqueue::should_interrupt()
{
    if (!valid_) return false;
    // Ordered after push()'s used idx store (both sequentially consistent).
    if (!event_idx_) {
        return (load_index(avail_) & kAvailFlagNoInterrupt) == 0;
    }
    const uint16_t event = load_index(avail_ + 4 + 2 * uint64_t{size_});
    const bool had = signalled_used_valid_;
    const uint16_t old = signalled_used_;
    signalled_used_valid_ = true;
    signalled_used_ = used_idx_;
    return !had || vring_need_event(event, used_idx_, old);
}

}  // namespace van::devices::virtio
