// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/runtime/device_memory.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace van::runtime {

DeviceMemory::DeviceMemory(uint64_t area_base, uint64_t area_size) : area_base_(area_base), area_size_(area_size)
{
    const long page = sysconf(_SC_PAGESIZE);
    if (page > 0) page_size_ = static_cast<uint64_t>(page);
}

DeviceMemory::~DeviceMemory()
{
    if (arena_) ::munmap(arena_, area_size_);
    if (fd_ >= 0) ::close(fd_);
    if (fault_fd_ >= 0) ::close(fault_fd_);
}

bool DeviceMemory::init(std::string* error)
{
    if (arena_) return true;
#if defined(__linux__)
    fd_ = ::memfd_create("van-device-memory", MFD_CLOEXEC);
    if (fd_ < 0) {
        if (error) *error = std::string("memfd_create: ") + std::strerror(errno);
        return false;
    }
    if (::ftruncate(fd_, static_cast<off_t>(area_size_)) != 0) {
        if (error) *error = std::string("ftruncate of the device-memory arena: ") + std::strerror(errno);
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    // The backing of pages no block backs: an empty file that can never
    // grow, so every access through a mapping of it is SIGBUS.
    fault_fd_ = ::memfd_create("van-device-memory-unbacked", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fault_fd_ < 0) {
        if (error) *error = std::string("memfd_create: ") + std::strerror(errno);
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    ::fcntl(fault_fd_, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
    void* p = ::mmap(nullptr, area_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
#else
    void* p = ::mmap(nullptr, area_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
#endif
    if (p == MAP_FAILED) {
        if (error) *error = std::string("mmap of the device-memory arena: ") + std::strerror(errno);
        if (fd_ >= 0) ::close(fd_);
        if (fault_fd_ >= 0) ::close(fault_fd_);
        fd_ = -1;
        fault_fd_ = -1;
        return false;
    }
    arena_ = static_cast<uint8_t*>(p);
    return true;
}

bool DeviceMemory::overlaps_locked(uint64_t gpa, uint64_t size) const
{
    auto it = blocks_.lower_bound(gpa);
    if (it != blocks_.end() && it->first < gpa + size) return true;
    if (it != blocks_.begin()) {
        --it;
        if (it->first + it->second.size > gpa) return true;
    }
    return false;
}

void* DeviceMemory::map(uint64_t offset, uint64_t size)
{
    if (!arena_ || size == 0 || offset % page_size_ || size % page_size_ || offset > area_size_ ||
        size > area_size_ - offset) {
        return nullptr;
    }
    const uint64_t gpa = area_base_ + offset;
    std::lock_guard lock(mutex_);
    if (overlaps_locked(gpa, size)) return nullptr;
    // A block reads as zero when it is mapped, whatever reached the arena
    // since the last block there was unmapped (a host process may still
    // map the file there).
    release(offset, size);
    Block b;
    b.size = size;
    b.host = arena_ + offset;
    b.fd = fd_;
    b.fd_offset = offset;
    b.prot = kProtRead | kProtWrite;
    blocks_.emplace(gpa, b);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    return b.host;
}

void DeviceMemory::release(uint64_t offset, uint64_t size)
{
    // The pages go back to the system and read as zero through every
    // mapping of the arena: never another block's data or freed host
    // memory.
#if defined(__linux__)
    if (::fallocate(fd_, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                    static_cast<off_t>(size)) != 0) {
        std::memset(arena_ + offset, 0, size);
    }
#else
    if (::mmap(arena_ + offset, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) ==
        MAP_FAILED) {
        std::memset(arena_ + offset, 0, size);
    }
#endif
}

void DeviceMemory::discard(uint64_t offset, uint64_t size, void* host)
{
    if (!arena_ || size == 0 || offset > area_size_ || size > area_size_ - offset ||
        static_cast<uint8_t*>(host) != arena_ + offset) {
        if (host && size) std::memset(host, 0, size);
        return;
    }
#if defined(__linux__)
    // Any range: whole pages go back to the system, partial ones read zero.
    if (::fallocate(fd_, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                    static_cast<off_t>(size)) == 0) {
        return;
    }
#endif
    std::memset(arena_ + offset, 0, size);
}

bool DeviceMemory::map_external(uint64_t offset, void* host, uint64_t size)
{
    return offset <= area_size_ && add_external(area_base_ + offset, host, size, kProtRead | kProtWrite);
}

void DeviceMemory::unmap_external(uint64_t offset, uint64_t size, void* host)
{
    (void)size;
    (void)host;
    remove_external(area_base_ + offset);
}

void DeviceMemory::unmap(uint64_t offset, uint64_t size, void* host)
{
    (void)host;
    const uint64_t gpa = area_base_ + offset;
    {
        std::lock_guard lock(mutex_);
        auto it = blocks_.find(gpa);
        if (it == blocks_.end() || it->second.external) return;
        size = it->second.size;
        blocks_.erase(it);
        generation_.fetch_add(1, std::memory_order_acq_rel);
    }
    release(offset, size);
}

bool DeviceMemory::add_external(uint64_t gpa, void* host, uint64_t size, uint32_t prot)
{
    if (!host || size == 0 || gpa % page_size_ || size % page_size_ ||
        reinterpret_cast<uintptr_t>(host) % page_size_ || gpa < area_base_ || gpa - area_base_ > area_size_ ||
        size > area_size_ - (gpa - area_base_)) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (overlaps_locked(gpa, size)) return false;
    Block b;
    b.size = size;
    b.host = static_cast<uint8_t*>(host);
    // No file: a host process that maps it gets the fault backing (SIGBUS).
    b.fd = fault_fd_;
    b.fd_offset = gpa - area_base_;
    b.prot = prot & (kProtRead | kProtWrite | kProtExec);
    b.external = true;
    blocks_.emplace(gpa, b);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool DeviceMemory::remove_external(uint64_t gpa)
{
    uint64_t gen;
    {
        std::lock_guard lock(mutex_);
        auto it = blocks_.find(gpa);
        if (it == blocks_.end() || !it->second.external) return false;
        blocks_.erase(it);
        gen = generation_.fetch_add(1, std::memory_order_seq_cst) + 1;
    }
    // A run that started before the removal may hold the memory in its TLB
    // until it ends; the next one sees `gen` and drops the TLB. (A run that
    // has not stored its generation yet is waited for too.)
    run_waiters_.fetch_add(1, std::memory_order_seq_cst);
    {
        std::unique_lock lock(run_mu_);
        const bool done = run_cv_.wait_for(lock, kRunWait, [&] { return runs_saw(gen); });
        if (!done) {
            std::fprintf(stderr, "van-rt: device memory: an engine run outlived %lld ms after a removal\n",
                         static_cast<long long>(kRunWait.count()));
        }
    }
    run_waiters_.fetch_sub(1, std::memory_order_seq_cst);
    return true;
}

bool DeviceMemory::runs_saw(uint64_t gen) const
{
    for (const RunSlot& r : runs_)
        if (r.in_run.load(std::memory_order_seq_cst) && r.generation.load(std::memory_order_seq_cst) < gen)
            return false;
    return true;
}

uint64_t DeviceMemory::enter_run(unsigned cpu)
{
    RunSlot& r = runs_[cpu % kRunSlots];
    r.generation.store(0, std::memory_order_seq_cst);
    r.in_run.store(true, std::memory_order_seq_cst);
    const uint64_t gen = generation_.load(std::memory_order_seq_cst);
    r.generation.store(gen, std::memory_order_seq_cst);
    return gen;
}

void DeviceMemory::leave_run(unsigned cpu)
{
    runs_[cpu % kRunSlots].in_run.store(false, std::memory_order_seq_cst);
    if (run_waiters_.load(std::memory_order_seq_cst)) {
        std::lock_guard lock(run_mu_);
        run_cv_.notify_all();
    }
}

bool DeviceMemory::lookup(uint64_t phys, Info& out) const
{
    if (phys < area_base_ || phys - area_base_ >= area_size_) return false;
    std::lock_guard lock(mutex_);
    auto it = blocks_.upper_bound(phys);
    const bool in_block = it != blocks_.begin() && phys - std::prev(it)->first < std::prev(it)->second.size;
    if (!in_block) {
        // No host memory: the fault backing (consecutive pages at
        // consecutive offsets, so a host process maps a range at once).
        const uint64_t page = (phys - area_base_) & ~uint64_t{4095};
        out.host = nullptr;
        out.size = 4096;
        out.fd = fault_fd_;
        out.fd_offset = fault_fd_ < 0 ? 0 : page;
        out.prot = 0;
        return true;
    }
    --it;
    const uint64_t delta = phys - it->first;
    // Guest pages (4 KiB): the kernel maps device memory page by page.
    const uint64_t page = delta & ~uint64_t{4095};
    out.host = it->second.host + page;
    out.size = it->second.size - page;
    out.fd = it->second.fd;
    out.fd_offset = it->second.fd < 0 ? 0 : it->second.fd_offset + page;
    out.prot = it->second.prot;
    return true;
}

size_t DeviceMemory::block_count() const
{
    std::lock_guard lock(mutex_);
    return blocks_.size();
}

}  // namespace van::runtime
