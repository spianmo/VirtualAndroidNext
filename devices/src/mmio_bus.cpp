// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/mmio.h"

#include <algorithm>
#include <cinttypes>

#include "van/devices/log.h"

namespace van::devices {
namespace {

bool valid_size(unsigned size)
{
    return size == 1 || size == 2 || size == 4 || size == 8;
}

thread_local unsigned t_dispatch_depth = 0;

struct DispatchScope {
    DispatchScope() { t_dispatch_depth++; }
    ~DispatchScope() { t_dispatch_depth--; }
};

}  // namespace

bool in_mmio_dispatch() { return t_dispatch_depth != 0; }

bool MmioBus::add(uint64_t base, uint64_t size, MmioDevice& device, std::string_view name)
{
    if (sealed_ || size == 0 || base + size < base) {
        return false;
    }
    auto it = std::lower_bound(regions_.begin(), regions_.end(), base,
                               [](const MmioRegion& r, uint64_t b) { return r.base < b; });
    if (it != regions_.end() && it->base < base + size) {
        return false;
    }
    if (it != regions_.begin()) {
        const MmioRegion& prev = *(it - 1);
        if (prev.base + prev.size > base) {
            return false;
        }
    }
    regions_.insert(it, MmioRegion{base, size, &device, std::string(name)});
    return true;
}

const MmioRegion* MmioBus::find(uint64_t phys) const
{
    auto it = std::upper_bound(regions_.begin(), regions_.end(), phys,
                               [](uint64_t p, const MmioRegion& r) { return p < r.base; });
    if (it == regions_.begin()) {
        return nullptr;
    }
    const MmioRegion& r = *(it - 1);
    return phys - r.base < r.size ? &r : nullptr;
}

std::optional<MmioHandle> MmioBus::map(uint64_t phys, uint64_t size) const
{
    const MmioRegion* r = find(phys);
    if (!r || size == 0 || size > r->size - (phys - r->base)) {
        return std::nullopt;
    }
    return MmioHandle{static_cast<uint32_t>(r - regions_.data()), phys - r->base};
}

bool MmioBus::access_ok(const MmioRegion& region, uint64_t offset, unsigned size) const
{
    return valid_size(size) && offset < region.size && size <= region.size - offset;
}

uint64_t MmioBus::read(MmioHandle handle, uint64_t offset, unsigned size) const
{
    if (handle.region >= regions_.size() || !valid_size(size)) {
        return valid_size(size) ? mmio_size_mask(size) : ~uint64_t{0};
    }
    const MmioRegion& r = regions_[handle.region];
    const uint64_t off = handle.offset + offset;
    if (off < handle.offset || !access_ok(r, off, size)) {
        log(LogLevel::GuestError, "mmio", "bad read %s+0x%" PRIx64 " size %u", r.name.c_str(), off,
            size);
        return mmio_size_mask(size);
    }
    DispatchScope scope;
    return r.device->mmio_read(off, size) & mmio_size_mask(size);
}

void MmioBus::write(MmioHandle handle, uint64_t offset, unsigned size, uint64_t value) const
{
    if (handle.region >= regions_.size()) {
        return;
    }
    const MmioRegion& r = regions_[handle.region];
    const uint64_t off = handle.offset + offset;
    if (off < handle.offset || !access_ok(r, off, size)) {
        log(LogLevel::GuestError, "mmio", "bad write %s+0x%" PRIx64 " size %u", r.name.c_str(), off,
            size);
        return;
    }
    DispatchScope scope;
    r.device->mmio_write(off, size, value & mmio_size_mask(size));
}

std::optional<uint64_t> MmioBus::read_phys(uint64_t phys, unsigned size) const
{
    auto handle = map(phys, valid_size(size) ? size : 1);
    if (!handle || !valid_size(size)) {
        return std::nullopt;
    }
    return read(*handle, 0, size);
}

bool MmioBus::write_phys(uint64_t phys, unsigned size, uint64_t value) const
{
    auto handle = map(phys, valid_size(size) ? size : 1);
    if (!handle || !valid_size(size)) {
        return false;
    }
    write(*handle, 0, size, value);
    return true;
}

}  // namespace van::devices
