// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/blk.h"

#include <algorithm>
#include <cinttypes>
#include <cstring>

#include "van/devices/log.h"
#include "van/devices/virtio/split_queue.h"

namespace van::devices::virtio {
namespace {

constexpr uint32_t kOutHeaderSize = 16;  // struct virtio_blk_outhdr
constexpr uint32_t kRangeSize = 16;      // struct virtio_blk_discard_write_zeroes

template <typename T>
void put(std::vector<uint8_t>& v, uint32_t offset, T value)
{
    std::memcpy(v.data() + offset, &value, sizeof(T));
}

}  // namespace

VirtioBlk::VirtioBlk(BlockBackend& backend, VirtioBlkConfig config)
    : backend_(backend),
      config_(std::move(config)),
      read_only_(config_.read_only || backend.read_only()),
      config_space_(blk::kConfigSize, 0)
{
    if (config_.queue_size == 0) config_.queue_size = 256;
    if (config_.num_queues == 0) config_.num_queues = 1;
    if (config_.seg_max == 0) config_.seg_max = std::max<uint32_t>(config_.queue_size, 3) - 2;
    if (config_.blk_size < kSectorSize || (config_.blk_size & (config_.blk_size - 1))) {
        config_.blk_size = kSectorSize;
    }
    if (read_only_) {
        config_.discard = false;
        config_.write_zeroes = false;
    }

    using namespace blk;
    put<uint64_t>(config_space_, kConfigCapacity, capacity_sectors());
    put<uint32_t>(config_space_, kConfigSizeMax, config_.size_max);
    put<uint32_t>(config_space_, kConfigSegMax, config_.seg_max);
    put<uint32_t>(config_space_, kConfigBlkSize, config_.blk_size);
    config_space_[kConfigPhysicalBlockExp] = config_.physical_block_exp;
    config_space_[kConfigAlignmentOffset] = 0;
    put<uint16_t>(config_space_, kConfigMinIoSize, config_.min_io_size);
    put<uint32_t>(config_space_, kConfigOptIoSize, config_.opt_io_size);
    config_space_[kConfigWce] = config_.flush ? 1 : 0;
    put<uint16_t>(config_space_, kConfigNumQueues, config_.num_queues);
    put<uint32_t>(config_space_, kConfigMaxDiscardSectors, config_.max_discard_sectors);
    put<uint32_t>(config_space_, kConfigMaxDiscardSeg, config_.max_discard_seg);
    put<uint32_t>(config_space_, kConfigDiscardSectorAlignment, config_.blk_size / kSectorSize);
    put<uint32_t>(config_space_, kConfigMaxWriteZeroesSectors, config_.max_write_zeroes_sectors);
    put<uint32_t>(config_space_, kConfigMaxWriteZeroesSeg, config_.max_write_zeroes_seg);
    config_space_[kConfigWriteZeroesMayUnmap] = 1;
}

uint64_t VirtioBlk::device_features() const
{
    using namespace blk;
    uint64_t f = feature_bit(kFeatureSegMax) | feature_bit(kFeatureBlkSize);
    if (config_.size_max) f |= feature_bit(kFeatureSizeMax);
    if (read_only_) f |= feature_bit(kFeatureRo);
    if (config_.flush) f |= feature_bit(kFeatureFlush);
    if (config_.physical_block_exp || config_.min_io_size || config_.opt_io_size) {
        f |= feature_bit(kFeatureTopology);
    }
    if (config_.num_queues > 1) f |= feature_bit(kFeatureMq);
    if (config_.discard) f |= feature_bit(kFeatureDiscard);
    if (config_.write_zeroes) f |= feature_bit(kFeatureWriteZeroes);
    return f;
}

void VirtioBlk::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    std::memcpy(dst, config_space_.data() + offset, len);
}

void VirtioBlk::queue_notify(VirtioTransport& transport, unsigned index)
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
        uint8_t header[kOutHeaderSize];
        if (chain.read(memory, 0, header, sizeof(header)) != sizeof(header) ||
            chain.writable_bytes < 1) {
            transport.device_error("virtio-blk request without header or status byte");
            return;
        }
        uint32_t type;
        uint64_t sector;
        std::memcpy(&type, header, 4);
        std::memcpy(&sector, header + 8, 8);
        uint32_t written = 0;
        const uint8_t status = handle(memory, chain, type, sector, written);
        if (chain.write(memory, chain.writable_bytes - 1, &status, 1) != 1) {
            transport.device_error("virtio-blk status byte not writable");
            return;
        }
        q->push(chain.head, written + 1);
        completed_++;
        transport.notify_used(index);
    }
}

uint8_t VirtioBlk::handle(const GuestMemory& memory, const DescriptorChain& chain, uint32_t type,
                          uint64_t sector, uint32_t& written)
{
    using namespace blk;
    const uint64_t capacity = capacity_sectors();
    switch (type) {
    case kTypeIn: {
        const uint64_t len = chain.writable_bytes - 1;
        if (len % kSectorSize || sector > capacity || len / kSectorSize > capacity - sector) {
            return kStatusIoErr;
        }
        ranges_.clear();
        if (!chain.host_ranges(memory, true, 0, len, ranges_)) return kStatusIoErr;
        if (!backend_.read(sector * kSectorSize, ranges_)) return kStatusIoErr;
        written = static_cast<uint32_t>(len);
        return kStatusOk;
    }
    case kTypeOut: {
        const uint64_t len = chain.readable_bytes - kOutHeaderSize;
        if (read_only_) return kStatusIoErr;
        if (len % kSectorSize || sector > capacity || len / kSectorSize > capacity - sector) {
            return kStatusIoErr;
        }
        ranges_.clear();
        if (!chain.host_ranges(memory, false, kOutHeaderSize, len, ranges_)) return kStatusIoErr;
        return backend_.write(sector * kSectorSize, ranges_) ? kStatusOk : kStatusIoErr;
    }
    case kTypeFlush:
        return backend_.flush() ? kStatusOk : kStatusIoErr;
    case kTypeGetId: {
        uint8_t id[kIdBytes] = {};
        std::memcpy(id, config_.serial.data(), std::min(config_.serial.size(), kIdBytes));
        const size_t n = std::min<uint64_t>(kIdBytes, chain.writable_bytes - 1);
        written = static_cast<uint32_t>(chain.write(memory, 0, id, n));
        return written == n ? kStatusOk : kStatusIoErr;
    }
    case kTypeDiscard:
        if (!config_.discard) return kStatusUnsupported;
        return discard_or_zero(memory, chain, false);
    case kTypeWriteZeroes:
        if (!config_.write_zeroes) return kStatusUnsupported;
        return discard_or_zero(memory, chain, true);
    default:
        return kStatusUnsupported;
    }
}

uint8_t VirtioBlk::discard_or_zero(const GuestMemory& memory, const DescriptorChain& chain, bool zero)
{
    using namespace blk;
    if (read_only_) return kStatusIoErr;
    const uint64_t payload = chain.readable_bytes - kOutHeaderSize;
    const uint32_t max_seg = zero ? config_.max_write_zeroes_seg : config_.max_discard_seg;
    const uint32_t max_sectors = zero ? config_.max_write_zeroes_sectors : config_.max_discard_sectors;
    if (payload == 0 || payload % kRangeSize || payload / kRangeSize > max_seg) {
        return kStatusUnsupported;
    }
    const uint64_t capacity = capacity_sectors();
    for (uint64_t off = kOutHeaderSize; off < chain.readable_bytes; off += kRangeSize) {
        uint8_t range[kRangeSize];
        if (chain.read(memory, off, range, sizeof(range)) != sizeof(range)) return kStatusIoErr;
        uint64_t sector;
        uint32_t num;
        uint32_t flags;
        std::memcpy(&sector, range, 8);
        std::memcpy(&num, range + 8, 4);
        std::memcpy(&flags, range + 12, 4);
        if ((flags & ~(zero ? kWriteZeroesFlagUnmap : 0u)) != 0) return kStatusUnsupported;
        if (num > max_sectors || sector > capacity || num > capacity - sector) return kStatusIoErr;
        const bool ok = zero ? backend_.write_zeroes(sector * kSectorSize, uint64_t{num} * kSectorSize,
                                                     (flags & kWriteZeroesFlagUnmap) != 0)
                             : backend_.discard(sector * kSectorSize, uint64_t{num} * kSectorSize);
        if (!ok) return kStatusIoErr;
    }
    return kStatusOk;
}

}  // namespace van::devices::virtio
