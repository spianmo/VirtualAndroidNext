// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/guest_memory.h"

#include <algorithm>
#include <mutex>

namespace van::devices {

bool GuestMemory::add_region(uint64_t gpa, uint64_t size, void* host, Access access,
                             std::string name)
{
    if (size == 0 || host == nullptr || gpa + size < gpa || gpa + size == 0) {
        // gpa + size == 0 would make the end unrepresentable; refuse it too.
        return false;
    }
    std::unique_lock lock(mutex_);
    auto it = std::lower_bound(regions_.begin(), regions_.end(), gpa,
                               [](const Region& r, uint64_t g) { return r.gpa < g; });
    if (it != regions_.end() && it->gpa < gpa + size) {
        return false;
    }
    if (it != regions_.begin() && (it - 1)->gpa + (it - 1)->size > gpa) {
        return false;
    }
    regions_.insert(it, Region{gpa, size, static_cast<uint8_t*>(host), access, std::move(name)});
    return true;
}

bool GuestMemory::remove_region(uint64_t gpa)
{
    std::unique_lock lock(mutex_);
    auto it = std::find_if(regions_.begin(), regions_.end(),
                           [gpa](const Region& r) { return r.gpa == gpa; });
    if (it == regions_.end()) {
        return false;
    }
    regions_.erase(it);
    return true;
}

std::vector<GuestMemory::Region> GuestMemory::regions() const
{
    std::shared_lock lock(mutex_);
    return regions_;
}

long GuestMemory::find_locked(uint64_t gpa) const
{
    auto it = std::upper_bound(regions_.begin(), regions_.end(), gpa,
                               [](uint64_t g, const Region& r) { return g < r.gpa; });
    if (it == regions_.begin()) {
        return -1;
    }
    --it;
    if (gpa - it->gpa >= it->size) {
        return -1;
    }
    return it - regions_.begin();
}

uint8_t* GuestMemory::host_pointer(uint64_t gpa, uint64_t len, bool for_write) const
{
    std::shared_lock lock(mutex_);
    long i = find_locked(gpa);
    if (i < 0) {
        return nullptr;
    }
    const Region& r = regions_[static_cast<size_t>(i)];
    if (for_write && r.access != Access::ReadWrite) {
        return nullptr;
    }
    const uint64_t off = gpa - r.gpa;
    if (len > r.size - off) {
        return nullptr;
    }
    return r.host + off;
}

template <typename Fn>
bool GuestMemory::for_each_chunk(uint64_t gpa, uint64_t len, bool for_write, Fn&& fn) const
{
    if (gpa + len < gpa) {
        return false;
    }
    std::shared_lock lock(mutex_);
    // First pass: validate the whole range, so nothing is touched on failure.
    uint64_t cur = gpa;
    uint64_t left = len;
    long i = left ? find_locked(cur) : 0;
    while (left) {
        if (i < 0 || static_cast<size_t>(i) >= regions_.size()) {
            return false;
        }
        const Region& r = regions_[static_cast<size_t>(i)];
        if (cur < r.gpa || cur - r.gpa >= r.size || (for_write && r.access != Access::ReadWrite)) {
            return false;
        }
        const uint64_t n = std::min<uint64_t>(left, r.size - (cur - r.gpa));
        cur += n;
        left -= n;
        i++;
    }
    cur = gpa;
    left = len;
    i = left ? find_locked(cur) : 0;
    while (left) {
        const Region& r = regions_[static_cast<size_t>(i)];
        const uint64_t off = cur - r.gpa;
        const uint64_t n = std::min<uint64_t>(left, r.size - off);
        fn(r.host + off, static_cast<size_t>(n));
        cur += n;
        left -= n;
        i++;
    }
    return true;
}

bool GuestMemory::host_ranges(uint64_t gpa, uint64_t len, bool for_write,
                              std::vector<HostRange>& out) const
{
    const size_t before = out.size();
    bool ok = for_each_chunk(gpa, len, for_write,
                             [&out](uint8_t* p, size_t n) { out.push_back(HostRange{p, n}); });
    if (!ok) {
        out.resize(before);
    }
    return ok;
}

size_t GuestMemory::host_buffers(const uint64_t* gpas, const uint32_t* sizes, size_t count, bool for_write,
                                 std::vector<HostRange>& out) const
{
    const size_t before = out.size();
    std::shared_lock lock(mutex_);
    long i = -1;
    for (size_t k = 0; k < count; k++) {
        const uint64_t gpa = gpas[k];
        const uint64_t len = sizes[k];
        // the previous buffer's region first: a transfer's pages are mostly in RAM
        if (i < 0 || gpa < regions_[static_cast<size_t>(i)].gpa ||
            gpa - regions_[static_cast<size_t>(i)].gpa >= regions_[static_cast<size_t>(i)].size) {
            i = find_locked(gpa);
        }
        if (len == 0 || i < 0) {
            out.resize(before);
            return k;
        }
        const Region& r = regions_[static_cast<size_t>(i)];
        const uint64_t off = gpa - r.gpa;
        if ((for_write && r.access != Access::ReadWrite) || len > r.size - off) {
            out.resize(before);
            return k;
        }
        uint8_t* p = r.host + off;
        if (out.size() > before && out.back().data + out.back().size == p) {
            out.back().size += static_cast<size_t>(len);
        } else {
            out.push_back(HostRange{p, static_cast<size_t>(len)});
        }
    }
    return count;
}

bool GuestMemory::read(uint64_t gpa, void* dst, size_t len) const
{
    auto* d = static_cast<uint8_t*>(dst);
    return for_each_chunk(gpa, len, false, [&d](uint8_t* p, size_t n) {
        std::memcpy(d, p, n);
        d += n;
    });
}

bool GuestMemory::write(uint64_t gpa, const void* src, size_t len) const
{
    const auto* s = static_cast<const uint8_t*>(src);
    return for_each_chunk(gpa, len, true, [&s](uint8_t* p, size_t n) {
        std::memcpy(p, s, n);
        s += n;
    });
}

bool GuestMemory::fill(uint64_t gpa, uint8_t byte, size_t len) const
{
    return for_each_chunk(gpa, len, true, [byte](uint8_t* p, size_t n) { std::memset(p, byte, n); });
}

}  // namespace van::devices
