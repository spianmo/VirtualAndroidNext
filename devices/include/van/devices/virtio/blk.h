// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-blk (virtio 1.x, section 5.2) over a BlockBackend. Sectors are 512
// bytes on the wire whatever blk_size says, as the specification requires.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "van/devices/guest_memory.h"
#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

inline constexpr uint64_t kSectorSize = 512;

namespace blk {
inline constexpr unsigned kFeatureSizeMax = 1;
inline constexpr unsigned kFeatureSegMax = 2;
inline constexpr unsigned kFeatureGeometry = 4;
inline constexpr unsigned kFeatureRo = 5;
inline constexpr unsigned kFeatureBlkSize = 6;
inline constexpr unsigned kFeatureFlush = 9;
inline constexpr unsigned kFeatureTopology = 10;
inline constexpr unsigned kFeatureConfigWce = 11;
inline constexpr unsigned kFeatureMq = 12;
inline constexpr unsigned kFeatureDiscard = 13;
inline constexpr unsigned kFeatureWriteZeroes = 14;

inline constexpr uint32_t kTypeIn = 0;
inline constexpr uint32_t kTypeOut = 1;
inline constexpr uint32_t kTypeFlush = 4;
inline constexpr uint32_t kTypeGetId = 8;
inline constexpr uint32_t kTypeGetLifetime = 10;
inline constexpr uint32_t kTypeDiscard = 11;
inline constexpr uint32_t kTypeWriteZeroes = 13;

inline constexpr uint8_t kStatusOk = 0;
inline constexpr uint8_t kStatusIoErr = 1;
inline constexpr uint8_t kStatusUnsupported = 2;

inline constexpr uint32_t kWriteZeroesFlagUnmap = 1;
inline constexpr size_t kIdBytes = 20;

// struct virtio_blk_config offsets.
inline constexpr uint32_t kConfigCapacity = 0;
inline constexpr uint32_t kConfigSizeMax = 8;
inline constexpr uint32_t kConfigSegMax = 12;
inline constexpr uint32_t kConfigBlkSize = 20;
inline constexpr uint32_t kConfigPhysicalBlockExp = 24;
inline constexpr uint32_t kConfigAlignmentOffset = 25;
inline constexpr uint32_t kConfigMinIoSize = 26;
inline constexpr uint32_t kConfigOptIoSize = 28;
inline constexpr uint32_t kConfigWce = 32;
inline constexpr uint32_t kConfigNumQueues = 34;
inline constexpr uint32_t kConfigMaxDiscardSectors = 36;
inline constexpr uint32_t kConfigMaxDiscardSeg = 40;
inline constexpr uint32_t kConfigDiscardSectorAlignment = 44;
inline constexpr uint32_t kConfigMaxWriteZeroesSectors = 48;
inline constexpr uint32_t kConfigMaxWriteZeroesSeg = 52;
inline constexpr uint32_t kConfigWriteZeroesMayUnmap = 56;
inline constexpr uint32_t kConfigSize = 96;  // up to and including the zoned block
}  // namespace blk

// Storage behind a virtio-blk device. Offsets and lengths are in bytes.
// Calls come from one thread at a time per device (the transport lock).
class BlockBackend {
public:
    virtual ~BlockBackend() = default;
    virtual uint64_t size_bytes() const = 0;
    virtual bool read_only() const = 0;
    virtual bool read(uint64_t offset, std::span<const HostRange> buffers) = 0;
    virtual bool write(uint64_t offset, std::span<const HostRange> buffers) = 0;
    virtual bool flush() = 0;
    // Deallocates; the range reads as zeroes afterwards.
    virtual bool discard(uint64_t offset, uint64_t len) = 0;
    // Zeroes the range, deallocating it when may_unmap and supported.
    virtual bool write_zeroes(uint64_t offset, uint64_t len, bool may_unmap) = 0;
};

// A host file (or block device) opened with pread/pwrite.
class FileBlockBackend final : public BlockBackend {
public:
    // Opens `path`; nullptr on failure with the reason in `error`.
    static std::unique_ptr<FileBlockBackend> open(const std::string& path, bool read_only,
                                                  std::string* error = nullptr);
    ~FileBlockBackend() override;

    uint64_t size_bytes() const override { return size_; }
    bool read_only() const override { return read_only_; }
    bool read(uint64_t offset, std::span<const HostRange> buffers) override;
    bool write(uint64_t offset, std::span<const HostRange> buffers) override;
    bool flush() override;
    bool discard(uint64_t offset, uint64_t len) override;
    bool write_zeroes(uint64_t offset, uint64_t len, bool may_unmap) override;
    // The open file (for a mapping of a read-only disk); the backend keeps it
    int fd() const { return fd_; }

private:
    FileBlockBackend(int fd, uint64_t size, bool read_only)
        : fd_(fd), size_(size), read_only_(read_only) {}
    bool punch_hole(uint64_t offset, uint64_t len);
    bool write_zero_bytes(uint64_t offset, uint64_t len);

    int fd_;
    uint64_t size_;
    bool read_only_;
};

// A disk in host memory (small placeholder disks, tests).
class MemoryBlockBackend final : public BlockBackend {
public:
    explicit MemoryBlockBackend(uint64_t size, bool read_only = false)
        : data_(size), read_only_(read_only) {}

    std::vector<uint8_t>& data() { return data_; }
    uint64_t size_bytes() const override { return data_.size(); }
    bool read_only() const override { return read_only_; }
    bool read(uint64_t offset, std::span<const HostRange> buffers) override;
    bool write(uint64_t offset, std::span<const HostRange> buffers) override;
    bool flush() override { return true; }
    bool discard(uint64_t offset, uint64_t len) override;
    bool write_zeroes(uint64_t offset, uint64_t len, bool may_unmap) override;

private:
    std::vector<uint8_t> data_;
    bool read_only_;
};

struct VirtioBlkConfig {
    bool read_only = false;          // also forced by a read-only backend
    std::string serial;              // VIRTIO_BLK_T_GET_ID, at most 20 bytes used
    uint16_t queue_size = 256;
    uint16_t num_queues = 1;         // > 1 offers VIRTIO_BLK_F_MQ
    uint32_t seg_max = 0;            // 0: queue_size - 2
    uint32_t size_max = 0;           // 0: not offered
    uint32_t blk_size = 512;         // logical block size reported to the guest
    uint8_t physical_block_exp = 0;  // topology (offered when non-zero)
    uint16_t min_io_size = 0;
    uint32_t opt_io_size = 0;
    bool flush = true;               // VIRTIO_BLK_F_FLUSH (volatile write cache)
    bool discard = true;
    bool write_zeroes = true;
    uint32_t max_discard_sectors = 0x3fffff;
    uint32_t max_discard_seg = 1;
    uint32_t max_write_zeroes_sectors = 0x3fffff;
    uint32_t max_write_zeroes_seg = 1;
};

class VirtioBlk final : public VirtioDevice {
public:
    // `backend` must outlive the device.
    VirtioBlk(BlockBackend& backend, VirtioBlkConfig config);

    uint32_t device_id() const override { return kDeviceIdBlock; }
    uint64_t device_features() const override;
    unsigned num_queues() const override { return config_.num_queues; }
    uint16_t queue_max_size(unsigned) const override { return config_.queue_size; }
    uint32_t config_size() const override { return blk::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;

    bool read_only() const { return read_only_; }
    uint64_t capacity_sectors() const { return backend_.size_bytes() / kSectorSize; }
    // Requests completed since construction (diagnostics).
    uint64_t completed_requests() const { return completed_; }

private:
    uint8_t handle(const GuestMemory& memory, const DescriptorChain& chain, uint32_t type,
                   uint64_t sector, uint32_t& written);
    uint8_t discard_or_zero(const GuestMemory& memory, const DescriptorChain& chain, bool zero);

    BlockBackend& backend_;
    VirtioBlkConfig config_;
    bool read_only_;
    std::vector<uint8_t> config_space_;
    std::vector<HostRange> ranges_;
    uint64_t completed_ = 0;
};

}  // namespace van::devices::virtio
