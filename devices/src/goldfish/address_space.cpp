// SPDX-License-Identifier: GPL-2.0-or-later
//
// goldfish_address_space: register and ping logic ported from the previous
// VirtualAndroid project's hw/android/goldfish_address_space.c; the
// shared-slots sub-device follows the emulator's protocol
// (address_space_shared_slots_host_memory_allocator.cpp) with its own
// allocator; the media sub-device follows its block layout
// (address_space_host_media.cpp) and hands each request to the host.
#include "van/devices/goldfish/address_space.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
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

void AddressSpaceMemory::discard(uint64_t, uint64_t size, void* host) { std::memset(host, 0, size); }

bool AddressSpaceMemory::map_external(uint64_t, void*, uint64_t) { return false; }

void AddressSpaceMemory::unmap_external(uint64_t, uint64_t, void*) {}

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
    std::unique_lock lock(mutex_);
    reset_locked();
    run_closes(lock);
}

uint64_t GoldfishAddressSpace::align_up(uint64_t value) const
{
    const uint64_t a = std::max<uint64_t>(host_memory_.alignment(), 1);
    if (value > UINT64_MAX - (a - 1)) return 0;
    return (value + a - 1) / a * a;
}

// ---- address ranges (ALLOCATE_BLOCK) ----

bool GoldfishAddressSpace::alloc_range_locked(uint64_t size, bool host, uint64_t& offset)
{
    uint64_t pos = 0;
    for (const auto& [start, range] : ranges_) {
        if (start - pos >= size) break;
        pos = start + range.size;
    }
    if (pos > options_.area_size || size > options_.area_size - pos) return false;
    ranges_.emplace(pos, Range{size, host});
    offset = pos;
    return true;
}

// ---- host memory blocks ----

// Inside one range the guest allocated, and not over host memory.
bool GoldfishAddressSpace::fits_guest_range_locked(uint64_t offset, uint64_t size) const
{
    auto r = ranges_.upper_bound(offset);
    if (r == ranges_.begin()) return false;
    --r;
    if (r->second.host || offset - r->first >= r->second.size || size > r->second.size - (offset - r->first)) {
        return false;
    }
    auto next = blocks_.lower_bound(offset);
    if (next != blocks_.end() && next->first < offset + size) return false;
    if (next != blocks_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second.size > offset) return false;
    }
    return true;
}

bool GoldfishAddressSpace::add_block_locked(uint32_t handle, uint64_t offset, uint64_t size, Kind kind)
{
    const uint64_t a = std::max<uint64_t>(host_memory_.alignment(), 1);
    if (!size || offset % a || size % a || offset >= options_.area_size ||
        size > options_.area_size - offset || !fits_guest_range_locked(offset, size)) {
        return false;
    }
    void* host = host_memory_.map(offset, size);
    if (!host) return false;
    Block b;
    b.size = size;
    b.handle = handle;
    b.host = host;
    b.kind = kind;
    blocks_.emplace(offset, std::move(b));
    return true;
}

void GoldfishAddressSpace::free_block_locked(std::map<uint64_t, Block>::iterator it)
{
    const Block& b = it->second;
    if (b.kind == Kind::External) {
        host_memory_.unmap_external(it->first, b.size, b.host);
    } else {
        host_memory_.unmap(it->first, b.size, b.host);
    }
    if (b.kind == Kind::Shared) ranges_.erase(it->first);  // the device's own range
    blocks_.erase(it);
}

// By handle: its allocator blocks. By range: what lies in a guest range
// (allocator blocks, media blocks, renderer memory); shared blocks never do.
// A media block goes through its release (a ping may still use it).
void GoldfishAddressSpace::free_blocks_locked(bool by_handle, uint32_t handle, uint64_t start, uint64_t end)
{
    for (auto it = blocks_.begin(); it != blocks_.end();) {
        auto cur = it++;
        const Block& b = cur->second;
        const bool hit = by_handle ? b.kind == Kind::Allocator && b.handle == handle
                                   : b.kind != Kind::Shared && cur->first < end && start < cur->first + b.size;
        if (!hit) continue;
        if (b.kind == Kind::Media) {
            release_media_locked(b.client);  // may free cur; `it` stays valid
        } else {
            free_block_locked(cur);
        }
    }
}

// ---- media blocks ----

// A client's media block is released: it leaves its handle (a new handle
// of that number gets a block and a client of its own), is freed now
// unless a ping uses it (then by the last one), and its close() queued.
void GoldfishAddressSpace::release_media_locked(uint64_t client)
{
    auto it = media_.find(client);
    if (it == media_.end()) return;
    auto id = media_ids_.find(it->second.handle);
    if (id != media_ids_.end() && id->second == client) media_ids_.erase(id);
    if (it->second.dead) return;  // its last ping frees it
    it->second.dead = true;
    if (!it->second.busy) finish_media_locked(it);
}

void GoldfishAddressSpace::release_handle_media_locked(uint32_t handle)
{
    auto id = media_ids_.find(handle);
    if (id != media_ids_.end()) release_media_locked(id->second);
}

void GoldfishAddressSpace::finish_media_locked(std::map<uint64_t, Media>::iterator it)
{
    auto b = blocks_.find(it->second.offset);
    if (b != blocks_.end() && b->second.kind == Kind::Media) {
        auto r = ranges_.find(b->first);
        if (r != ranges_.end() && r->second.host) ranges_.erase(r);  // its hold since a reset
        free_block_locked(b);
    }
    if (media_host_) pending_close_.push_back(it->first);
    media_.erase(it);
}

// The selecting ping: the block at the guest range's start, a new client.
bool GoldfishAddressSpace::select_media_locked(uint32_t handle, const PingInfo& info)
{
    const uint64_t base = options_.area_base;
    if (!media_host_ || info.offset < base) return false;
    const uint64_t offset = info.offset - base;
    if (!add_block_locked(handle, offset, align_up(kMediaBlockSize), Kind::Media)) return false;
    const uint64_t id = next_media_id_++;
    blocks_[offset].client = id;
    media_[id] = Media{offset, handle, 0, false};
    media_ids_[handle] = id;
    return true;
}

// A request: the host serves it with the lock released; the block stays
// until the last ping of it returns.
void GoldfishAddressSpace::media_ping_locked(uint32_t handle, uint64_t metadata, std::unique_lock<std::mutex>& lock)
{
    auto id = media_ids_.find(handle);
    auto it = id == media_ids_.end() ? media_.end() : media_.find(id->second);
    if (it == media_.end() || it->second.dead || !media_host_) {
        log(LogLevel::GuestError, "goldfish_address_space", "media request on handle %u without its block", handle);
        return;
    }
    auto b = blocks_.find(it->second.offset);
    if (b == blocks_.end()) return;
    uint8_t* block = static_cast<uint8_t*>(b->second.host);
    const uint64_t size = b->second.size;
    const uint64_t client = it->first;
    AddressSpaceMediaHost* host = media_host_;
    it->second.busy++;
    media_calls_++;
    lock.unlock();
    host->ping(client, metadata, block, size);
    lock.lock();
    media_calls_--;
    it = media_.find(client);  // the map may have changed meanwhile; the client's entry stays while busy
    if (it != media_.end() && --it->second.busy == 0 && it->second.dead) finish_media_locked(it);
    media_idle_.notify_all();
}

void GoldfishAddressSpace::run_closes(std::unique_lock<std::mutex>& lock)
{
    while (!pending_close_.empty() && media_host_) {
        std::vector<uint64_t> closes;
        closes.swap(pending_close_);
        AddressSpaceMediaHost* host = media_host_;
        media_calls_++;
        lock.unlock();
        for (uint64_t c : closes) host->close(c);
        lock.lock();
        media_calls_--;
        media_idle_.notify_all();
    }
    pending_close_.clear();
}

bool GoldfishAddressSpace::set_media_host(AddressSpaceMediaHost* host)
{
    std::unique_lock lock(mutex_);
    if (host == media_host_) return true;
    media_host_ = host;
    pending_close_.clear();
    if (!media_idle_.wait_for(lock, std::chrono::seconds(2), [&] { return media_calls_ == 0; })) {
        log(LogLevel::Warning, "goldfish_address_space", "the media host still runs %u calls", media_calls_);
        return false;
    }
    return true;
}

// ---- shared slots ----

uint64_t GoldfishAddressSpace::guest_page_locked() const
{
    const uint64_t p = guest_page_size_;
    return p >= 4096 && (p & (p - 1)) == 0 ? p : 4096;
}

// Best fit inside the first shared block with room, else a new shared block.
// The slot reads as zero; size becomes whole guest pages.
bool GoldfishAddressSpace::alloc_slot_locked(uint32_t handle, uint64_t& size, uint64_t& offset)
{
    const uint64_t page = guest_page_locked();
    if (!size || size > options_.area_size) return false;
    size = (size + page - 1) / page * page;
    for (auto& [base, b] : blocks_) {
        if (b.kind != Kind::Shared) continue;
        auto best = b.free.end();
        for (auto f = b.free.begin(); f != b.free.end(); ++f) {
            if (f->second >= size && (best == b.free.end() || f->second < best->second)) best = f;
        }
        if (best == b.free.end()) continue;
        offset = best->first;
        const uint64_t left = best->second - size;
        b.free.erase(best);
        if (left) b.free.emplace(offset + size, left);
        slots_.emplace(offset, Slot{size, handle, base});
        // Whatever a stale mapping of a freed slot wrote there.
        host_memory_.discard(offset, size, static_cast<uint8_t*>(b.host) + (offset - base));
        return true;
    }
    const uint64_t want = align_up(std::max(size, options_.shared_block_size));
    uint64_t base = 0;
    if (!want || !alloc_range_locked(want, true, base)) return false;
    void* host = host_memory_.map(base, want);
    if (!host) {
        ranges_.erase(base);
        return false;
    }
    Block b;
    b.size = want;
    b.handle = kAddressSpaceInvalidHandle;
    b.host = host;
    b.kind = Kind::Shared;
    if (want > size) b.free.emplace(base + size, want - size);
    blocks_.emplace(base, std::move(b));
    slots_.emplace(base, Slot{size, handle, base});
    offset = base;
    return true;
}

// Back into its block's free list (merged with its neighbours), its pages
// to the system.
void GoldfishAddressSpace::release_slot_locked(std::map<uint64_t, Slot>::iterator it)
{
    const uint64_t off = it->first, size = it->second.size;
    auto b = blocks_.find(it->second.block);
    slots_.erase(it);
    if (b == blocks_.end()) return;
    host_memory_.discard(off, size, static_cast<uint8_t*>(b->second.host) + (off - b->first));
    auto& free = b->second.free;
    auto cur = free.emplace(off, size).first;
    auto next = std::next(cur);
    if (next != free.end() && cur->first + cur->second == next->first) {
        cur->second += next->second;
        free.erase(next);
    }
    if (cur != free.begin()) {
        auto prev = std::prev(cur);
        if (prev->first + prev->second == cur->first) {
            prev->second += cur->second;
            free.erase(cur);
        }
    }
}

bool GoldfishAddressSpace::free_slot_locked(uint32_t handle, uint64_t offset)
{
    auto it = slots_.find(offset);
    if (it == slots_.end() || it->second.handle != handle) return false;
    release_slot_locked(it);
    free_empty_shared_blocks_locked(1);
    return true;
}

// Shared blocks without slots beyond the first `keep` go (the emulator
// keeps one).
void GoldfishAddressSpace::free_empty_shared_blocks_locked(size_t keep)
{
    size_t kept = 0;
    for (auto it = blocks_.begin(); it != blocks_.end();) {
        auto cur = it++;
        const Block& b = cur->second;
        if (b.kind != Kind::Shared || b.free.size() != 1 || b.free.begin()->first != cur->first ||
            b.free.begin()->second != b.size) {
            continue;
        }
        if (kept < keep) {
            kept++;
            continue;
        }
        free_block_locked(cur);
    }
}

bool GoldfishAddressSpace::map_user_memory(uint64_t gpa, void* host, uint64_t size)
{
    const uint64_t a = std::max<uint64_t>(host_memory_.alignment(), 1);
    if (!host || gpa < options_.area_base) return false;
    const uint64_t offset = gpa - options_.area_base;
    if (!size || offset % a || size % a || reinterpret_cast<uintptr_t>(host) % a ||
        offset >= options_.area_size || size > options_.area_size - offset) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!fits_guest_range_locked(offset, size) || !host_memory_.map_external(offset, host, size)) {
        log(LogLevel::Warning, "goldfish_address_space",
            "renderer memory at 0x%" PRIx64 "+0x%" PRIx64 " refused", gpa, size);
        return false;
    }
    Block b;
    b.size = size;
    b.handle = kAddressSpaceInvalidHandle;
    b.host = host;
    b.kind = Kind::External;
    blocks_.emplace(offset, std::move(b));
    return true;
}

bool GoldfishAddressSpace::unmap_user_memory(uint64_t gpa)
{
    if (gpa < options_.area_base) return false;
    std::lock_guard lock(mutex_);
    auto it = blocks_.find(gpa - options_.area_base);
    if (it == blocks_.end() || it->second.kind != Kind::External) return false;
    free_block_locked(it);
    return true;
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

void* GoldfishAddressSpace::host_range(uint64_t gpa, uint64_t size) const
{
    if (!size || gpa < options_.area_base) return nullptr;
    const uint64_t off = gpa - options_.area_base;
    std::lock_guard lock(mutex_);
    auto it = blocks_.upper_bound(off);
    if (it == blocks_.begin()) return nullptr;
    --it;
    const Block& b = it->second;
    // The allocation: the block, or in a shared block the slot.
    uint64_t start = it->first, len = b.size;
    if (b.kind == Kind::Shared) {
        auto s = slots_.upper_bound(off);
        if (s == slots_.begin()) return nullptr;
        --s;
        if (s->second.block != it->first) return nullptr;
        start = s->first;
        len = s->second.size;
    }
    if (off - start >= len || size > len - (off - start)) return nullptr;
    return static_cast<uint8_t*>(b.host) + (off - it->first);
}

// ---- contexts and pings ----

uint64_t GoldfishAddressSpace::hma_locked(uint32_t handle, const PingInfo& info)
{
    const uint64_t base = options_.area_base;
    switch (info.metadata) {
    case hma_cmd::kAllocate:
        if (info.offset >= base &&
            add_block_locked(handle, info.offset - base, align_up(info.size), Kind::Allocator)) {
            return 0;
        }
        break;
    case hma_cmd::kUnallocate:
        if (info.offset >= base) {
            auto it = blocks_.find(info.offset - base);
            if (it != blocks_.end() && it->second.kind == Kind::Allocator) {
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

// Allocate answers in offset (relative to the area: the guest claims and
// maps it) and size (whole guest pages).
uint64_t GoldfishAddressSpace::shared_slots_locked(uint32_t handle, PingInfo& info)
{
    const uint64_t base = options_.area_base;
    switch (info.metadata) {
    case hma_cmd::kAllocate: {
        uint64_t offset = 0, size = info.size;
        if (alloc_slot_locked(handle, size, offset)) {
            info.offset = offset;
            info.size = size;
            return 0;
        }
        break;
    }
    case hma_cmd::kUnallocate:
        if (info.offset >= base && free_slot_locked(handle, info.offset - base)) return 0;
        break;
    case hma_cmd::kCheckIfSharedSlotsSupported:
        return 0;
    default:
        break;
    }
    log(LogLevel::GuestError, "goldfish_address_space",
        "shared slots command %" PRIu64 " at 0x%" PRIx64 "+0x%" PRIx64 " failed", info.metadata,
        info.offset, info.size);
    return ~uint64_t{0};
}

void GoldfishAddressSpace::ping_locked(uint32_t handle, std::unique_lock<std::mutex>& lock)
{
    auto ctx = contexts_.find(handle);
    if (ctx == contexts_.end() || !ctx->second.ping_info_addr) {
        log(LogLevel::GuestError, "goldfish_address_space", "ping on bad handle %u", handle);
        return;
    }
    const uint64_t ping_addr = ctx->second.ping_info_addr;
    PingInfo info;
    if (!read_ping(memory_, ping_addr, info)) {
        log(LogLevel::GuestError, "goldfish_address_space", "ping info page unmapped");
        return;
    }
    if (ctx->second.type == as_type::kNone) {
        // The first ping selects the sub-device.
        const auto type = static_cast<int64_t>(info.metadata);
        if (type == as_type::kHostMemoryAllocator || type == as_type::kSharedSlotsHostMemoryAllocator ||
            (type == as_type::kMedia && select_media_locked(handle, info))) {
            ctx->second.type = type;
            info.metadata = 0;
        } else {
            log(LogLevel::Info, "goldfish_address_space", "sub-device type %" PRId64 " not provided", type);
            info.metadata = ~uint64_t{0};
        }
    } else if (ctx->second.type == as_type::kMedia) {
        media_ping_locked(handle, info.metadata, lock);  // metadata goes back unchanged
    } else if (ctx->second.type == as_type::kSharedSlotsHostMemoryAllocator) {
        info.metadata = shared_slots_locked(handle, info);
    } else {
        info.metadata = hma_locked(handle, info);
    }
    write_ping(memory_, ping_addr, info);
}

uint32_t GoldfishAddressSpace::run_command_locked(uint32_t cmd)
{
    switch (cmd) {
    case as_cmd::kAllocateBlock: {
        const uint64_t size = align_up(block_size_);
        uint64_t offset = 0;
        if (!size || !alloc_range_locked(size, false, offset)) return ENOMEM;
        block_offset_ = offset;
        block_size_ = size;
        return 0;
    }
    case as_cmd::kDeallocateBlock: {
        auto it = ranges_.find(block_offset_);
        if (it == ranges_.end() || it->second.host) return EINVAL;
        free_blocks_locked(false, 0, it->first, it->first + it->second.size);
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
        release_handle_media_locked(handle_);
        for (auto it = slots_.begin(); it != slots_.end();) {
            auto cur = it++;
            if (cur->second.handle == handle_) release_slot_locked(cur);
        }
        free_empty_shared_blocks_locked(1);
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
    std::unique_lock lock(mutex_);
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
        ping_locked(static_cast<uint32_t>(value), lock);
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
    if (!pending_close_.empty()) run_closes(lock);
}

void GoldfishAddressSpace::reset_locked()
{
    slots_.clear();
    while (!media_ids_.empty()) release_handle_media_locked(media_ids_.begin()->first);
    // a media block a ping still uses stays until that ping returns
    for (auto it = blocks_.begin(); it != blocks_.end();) {
        auto cur = it++;
        if (cur->second.kind != Kind::Media) free_block_locked(cur);
    }
    ranges_.clear();
    // and keeps its area from the new guest's ranges until it goes
    for (const auto& [offset, b] : blocks_) ranges_.emplace(offset, Range{b.size, true});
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
    std::unique_lock lock(mutex_);
    reset_locked();
    run_closes(lock);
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

size_t GoldfishAddressSpace::shared_block_count() const
{
    std::lock_guard lock(mutex_);
    size_t n = 0;
    for (const auto& [offset, b] : blocks_) n += b.kind == Kind::Shared;
    return n;
}

size_t GoldfishAddressSpace::slot_count() const
{
    std::lock_guard lock(mutex_);
    return slots_.size();
}

size_t GoldfishAddressSpace::media_block_count() const
{
    std::lock_guard lock(mutex_);
    size_t n = 0;
    for (const auto& [offset, b] : blocks_) n += b.kind == Kind::Media;
    return n;
}

}  // namespace van::devices::goldfish
