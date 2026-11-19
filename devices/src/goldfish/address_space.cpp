// SPDX-License-Identifier: GPL-2.0-or-later
//
// goldfish_address_space: register and ping logic ported from the previous
// VirtualAndroid project's hw/android/goldfish_address_space.c.
#include "van/devices/goldfish/address_space.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

#include "van/devices/log.h"

namespace van::devices::goldfish {
namespace {

void set_low(uint64_t& r, uint64_t v) { r = (r & ~uint64_t{0xffffffff}) | static_cast<uint32_t>(v); }
void set_high(uint64_t& r, uint64_t v)
{
    r = (r & uint64_t{0xffffffff}) | (uint64_t{static_cast<uint32_t>(v)} << 32);
}

bool read_ping(const GuestMemory& memory, uint64_t gpa, PingInfo& info)
{
    uint8_t b[kPingInfoSize];
    if (!memory.read(gpa, b, sizeof(b))) return false;
    std::memcpy(&info.offset, b, 8);
    std::memcpy(&info.size, b + 8, 8);
    std::memcpy(&info.metadata, b + 16, 8);
    std::memcpy(&info.version, b + 24, 4);
    std::memcpy(&info.wait_fd, b + 28, 4);
    std::memcpy(&info.wait_flags, b + 32, 4);
    std::memcpy(&info.direction, b + 36, 4);
    std::memcpy(&info.data_size, b + 40, 8);
    return true;
}

// Writes back everything up to data_size, as the emulator does.
bool write_ping(const GuestMemory& memory, uint64_t gpa, const PingInfo& info)
{
    uint8_t b[40];
    std::memcpy(b, &info.offset, 8);
    std::memcpy(b + 8, &info.size, 8);
    std::memcpy(b + 16, &info.metadata, 8);
    std::memcpy(b + 24, &info.version, 4);
    std::memcpy(b + 28, &info.wait_fd, 4);
    std::memcpy(b + 32, &info.wait_flags, 4);
    std::memcpy(b + 36, &info.direction, 4);
    return memory.write(gpa, b, sizeof(b));
}

}  // namespace

void* AnonymousAddressSpaceMemory::map(uint64_t, uint64_t size)
{
    void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

void AnonymousAddressSpaceMemory::unmap(uint64_t, uint64_t size, void* host) { ::munmap(host, size); }

uint64_t AnonymousAddressSpaceMemory::alignment() const
{
    const long page = ::sysconf(_SC_PAGESIZE);
    return std::max<uint64_t>(page > 0 ? static_cast<uint64_t>(page) : 4096, 4096);
}

GoldfishAddressSpace::GoldfishAddressSpace(const GuestMemory& memory, AddressSpaceMemory& host_memory,
                                           Options options)
    : memory_(memory), host_memory_(host_memory), options_(options)
{
}

GoldfishAddressSpace::~GoldfishAddressSpace()
{
    std::lock_guard lock(mutex_);
    reset_locked();
}

uint64_t GoldfishAddressSpace::align_up(uint64_t value) const
{
    const uint64_t a = std::max<uint64_t>(host_memory_.alignment(), 1);
    if (value > UINT64_MAX - (a - 1)) return 0;
    return (value + a - 1) / a * a;
}

// ---- address ranges (ALLOCATE_BLOCK) ----

bool GoldfishAddressSpace::alloc_range_locked(uint64_t size, uint64_t& offset)
{
    uint64_t pos = 0;
    for (const auto& [start, len] : ranges_) {
        if (start - pos >= size) break;
        pos = start + len;
    }
    if (pos > options_.area_size || size > options_.area_size - pos) return false;
    ranges_.emplace(pos, size);
    offset = pos;
    return true;
}

// ---- host memory blocks ----

bool GoldfishAddressSpace::add_block_locked(uint32_t handle, uint64_t offset, uint64_t size)
{
    const uint64_t a = std::max<uint64_t>(host_memory_.alignment(), 1);
    if (!size || offset % a || size % a || offset >= options_.area_size ||
        size > options_.area_size - offset) {
        return false;
    }
    // Inside one range the guest allocated, and not over another block.
    auto r = ranges_.upper_bound(offset);
    if (r == ranges_.begin()) return false;
    --r;
    if (offset - r->first >= r->second || size > r->second - (offset - r->first)) return false;
    auto next = blocks_.lower_bound(offset);
    if (next != blocks_.end() && next->first < offset + size) return false;
    if (next != blocks_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second.size > offset) return false;
    }
    void* host = host_memory_.map(offset, size);
    if (!host) return false;
    blocks_.emplace(offset, Block{size, handle, host});
    return true;
}

void GoldfishAddressSpace::free_block_locked(std::map<uint64_t, Block>::iterator it)
{
    host_memory_.unmap(it->first, it->second.size, it->second.host);
    blocks_.erase(it);
}

void GoldfishAddressSpace::free_blocks_locked(bool by_handle, uint32_t handle, uint64_t start, uint64_t end)
{
    for (auto it = blocks_.begin(); it != blocks_.end();) {
        auto cur = it++;
        const bool hit = by_handle ? cur->second.handle == handle
                                   : (cur->first < end && start < cur->first + cur->second.size);
        if (hit) free_block_locked(cur);
    }
}

void* GoldfishAddressSpace::host_address(uint64_t gpa) const
{
    if (gpa < options_.area_base) return nullptr;
    const uint64_t off = gpa - options_.area_base;
    std::lock_guard lock(mutex_);
    auto it = blocks_.upper_bound(off);
    if (it == blocks_.begin()) return nullptr;
    --it;
    if (off - it->first >= it->second.size) return nullptr;
    return static_cast<uint8_t*>(it->second.host) + (off - it->first);
}

// ---- contexts and pings ----

uint64_t GoldfishAddressSpace::hma_locked(uint32_t handle, const PingInfo& info)
{
    const uint64_t base = options_.area_base;
    switch (info.metadata) {
    case hma_cmd::kAllocate:
        if (info.offset >= base && add_block_locked(handle, info.offset - base, align_up(info.size))) {
            return 0;
        }
        break;
    case hma_cmd::kUnallocate:
        if (info.offset >= base) {
            auto it = blocks_.find(info.offset - base);
            if (it != blocks_.end()) {
                free_block_locked(it);
                return 0;
            }
        }
        break;
    default:
        break;
    }
    log(LogLevel::GuestError, "goldfish_address_space",
        "host memory command %" PRIu64 " at 0x%" PRIx64 "+0x%" PRIx64 " failed", info.metadata,
        info.offset, info.size);
    return ~uint64_t{0};
}

void GoldfishAddressSpace::ping_locked(uint32_t handle)
{
    auto ctx = contexts_.find(handle);
    if (ctx == contexts_.end() || !ctx->second.ping_info_addr) {
        log(LogLevel::GuestError, "goldfish_address_space", "ping on bad handle %u", handle);
        return;
    }
    PingInfo info;
    if (!read_ping(memory_, ctx->second.ping_info_addr, info)) {
        log(LogLevel::GuestError, "goldfish_address_space", "ping info page unmapped");
        return;
    }
    if (ctx->second.type == as_type::kNone) {
        // The first ping selects the sub-device.
        if (info.metadata == static_cast<uint64_t>(as_type::kHostMemoryAllocator)) {
            ctx->second.type = as_type::kHostMemoryAllocator;
            info.metadata = 0;
        } else {
            log(LogLevel::Info, "goldfish_address_space", "sub-device type %" PRId64 " not provided",
                static_cast<int64_t>(info.metadata));
            info.metadata = ~uint64_t{0};
        }
    } else {
        info.metadata = hma_locked(handle, info);
    }
    write_ping(memory_, ctx->second.ping_info_addr, info);
}

uint32_t GoldfishAddressSpace::run_command_locked(uint32_t cmd)
{
    switch (cmd) {
    case as_cmd::kAllocateBlock: {
        const uint64_t size = align_up(block_size_);
        uint64_t offset = 0;
        if (!size || !alloc_range_locked(size, offset)) return ENOMEM;
        block_offset_ = offset;
        block_size_ = size;
        return 0;
    }
    case as_cmd::kDeallocateBlock: {
        auto it = ranges_.find(block_offset_);
        if (it == ranges_.end()) return EINVAL;
        free_blocks_locked(false, 0, it->first, it->first + it->second);
        ranges_.erase(it);
        return 0;
    }
    case as_cmd::kGenHandle:
        if (contexts_.size() >= options_.max_handles) {
            handle_ = kAddressSpaceInvalidHandle;
            return ENOMEM;
        }
        do {
            handle_ = next_handle_++;
            if (next_handle_ == kAddressSpaceInvalidHandle) next_handle_ = 0;
        } while (handle_ == kAddressSpaceInvalidHandle || contexts_.count(handle_));
        contexts_.emplace(handle_, Context{});
        return 0;
    case as_cmd::kDestroyHandle:
        free_blocks_locked(true, handle_, 0, 0);
        contexts_.erase(handle_);
        return 0;
    case as_cmd::kTellPingInfoAddr: {
        auto it = contexts_.find(handle_);
        if (it == contexts_.end()) return EINVAL;
        it->second.ping_info_addr = ping_info_addr_;  // the driver reads it back to verify
        return 0;
    }
    default:
        log(LogLevel::GuestError, "goldfish_address_space", "unknown command %u", cmd);
        return EINVAL;
    }
}

uint64_t GoldfishAddressSpace::mmio_read(uint64_t offset, unsigned size)
{
    using namespace as_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_address_space", "read 0x%" PRIx64 " size %u", offset, size);
        return 0;
    }
    std::lock_guard lock(mutex_);
    switch (offset) {
    case kStatus:
        return status_;
    case kGuestPageSize:
        return guest_page_size_;
    case kBlockSizeLow:
        return static_cast<uint32_t>(block_size_);
    case kBlockSizeHigh:
        return static_cast<uint32_t>(block_size_ >> 32);
    case kBlockOffsetLow:
        return static_cast<uint32_t>(block_offset_);
    case kBlockOffsetHigh:
        return static_cast<uint32_t>(block_offset_ >> 32);
    case kPingInfoAddrLow:
        return static_cast<uint32_t>(ping_info_addr_);
    case kPingInfoAddrHigh:
        return static_cast<uint32_t>(ping_info_addr_ >> 32);
    case kHandle:
        return handle_;
    case kPhysStartLow:
        return static_cast<uint32_t>(phys_start_);
    case kPhysStartHigh:
        return static_cast<uint32_t>(phys_start_ >> 32);
    default:
        log(LogLevel::GuestError, "goldfish_address_space", "read of register 0x%" PRIx64, offset);
        return 0;
    }
}

void GoldfishAddressSpace::mmio_write(uint64_t offset, unsigned size, uint64_t value)
{
    using namespace as_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_address_space", "write 0x%" PRIx64 " size %u", offset, size);
        return;
    }
    std::lock_guard lock(mutex_);
    switch (offset) {
    case kCommand:
        status_ = run_command_locked(static_cast<uint32_t>(value));
        break;
    case kGuestPageSize:
        guest_page_size_ = static_cast<uint32_t>(value);
        break;
    case kBlockSizeLow:
        set_low(block_size_, value);
        break;
    case kBlockSizeHigh:
        set_high(block_size_, value);
        break;
    case kBlockOffsetLow:
        set_low(block_offset_, value);
        break;
    case kBlockOffsetHigh:
        set_high(block_offset_, value);
        break;
    case kPing:
    case kPingWithData:
        ping_locked(static_cast<uint32_t>(value));
        break;
    case kPingInfoAddrLow:
        set_low(ping_info_addr_, value);
        break;
    case kPingInfoAddrHigh:
        set_high(ping_info_addr_, value);
        break;
    case kHandle:
        handle_ = static_cast<uint32_t>(value);
        break;
    case kPhysStartLow:
        set_low(phys_start_, value);
        break;
    case kPhysStartHigh:
        set_high(phys_start_, value);
        if (phys_start_ != options_.area_base) {
            log(LogLevel::Warning, "goldfish_address_space",
                "guest area base 0x%" PRIx64 " differs from the board's 0x%" PRIx64, phys_start_,
                options_.area_base);
        }
        break;
    default:
        log(LogLevel::GuestError, "goldfish_address_space", "write of register 0x%" PRIx64, offset);
        break;
    }
}

void GoldfishAddressSpace::reset_locked()
{
    while (!blocks_.empty()) free_block_locked(blocks_.begin());
    ranges_.clear();
    contexts_.clear();
    status_ = 0;
    guest_page_size_ = 0;
    block_size_ = 0;
    block_offset_ = 0;
    ping_info_addr_ = 0;
    handle_ = 0;
    phys_start_ = 0;
    next_handle_ = 0;
}

void GoldfishAddressSpace::reset()
{
    std::lock_guard lock(mutex_);
    reset_locked();
}

size_t GoldfishAddressSpace::handle_count() const
{
    std::lock_guard lock(mutex_);
    return contexts_.size();
}

size_t GoldfishAddressSpace::block_count() const
{
    std::lock_guard lock(mutex_);
    return blocks_.size();
}

size_t GoldfishAddressSpace::range_count() const
{
    std::lock_guard lock(mutex_);
    return ranges_.size();
}

}  // namespace van::devices::goldfish
