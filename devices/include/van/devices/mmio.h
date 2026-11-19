// SPDX-License-Identifier: GPL-2.0-or-later
//
// The MMIO-call bus. The UML kernel reaches device registers through
// lib/logic_iomem.c: ioremap() asks the host to map a physical window and
// every readl()/writel() becomes a call into the model that owns it. This
// header is the host side of that contract (devices/README.md).
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace van::devices {

// A device register window. Offsets are relative to the window base. The bus
// guarantees size is 1, 2, 4 or 8 and that [offset, offset + size) lies in
// the registered window; values are little-endian in the low `size` bytes.
// Handlers run on the calling vCPU thread; each model serializes itself.
class MmioDevice {
public:
    virtual ~MmioDevice() = default;
    virtual uint64_t mmio_read(uint64_t offset, unsigned size) = 0;
    virtual void mmio_write(uint64_t offset, unsigned size, uint64_t value) = 0;
};

struct MmioRegion {
    uint64_t base = 0;
    uint64_t size = 0;
    MmioDevice* device = nullptr;
    std::string name;
};

// Result of map(): a region index plus the offset of the mapped window
// inside that region (a driver may ioremap part of a device window).
struct MmioHandle {
    uint32_t region = UINT32_MAX;
    uint64_t offset = 0;
};

class MmioBus {
public:
    // Registers `device` at [base, base + size). Fails (returns false) on a
    // zero size, an address overflow, an overlap with another region, or
    // after seal().
    bool add(uint64_t base, uint64_t size, MmioDevice& device, std::string_view name);

    // Ends registration. Dispatch is lock-free afterwards, so the vCPUs may
    // only start once the bus is sealed.
    void seal() { sealed_ = true; }
    bool sealed() const { return sealed_; }

    // logic_iomem map(): a handle when [phys, phys + size) lies inside one
    // registered region, otherwise nothing (ioremap() then fails).
    std::optional<MmioHandle> map(uint64_t phys, uint64_t size) const;

    // Accesses through a handle. An invalid handle, an access size other than
    // 1/2/4/8 or an access past the region end reads as all ones (of `size`
    // bytes) and drops writes.
    uint64_t read(MmioHandle handle, uint64_t offset, unsigned size) const;
    void write(MmioHandle handle, uint64_t offset, unsigned size, uint64_t value) const;

    // Accesses by guest-physical address (tests, debugging, early probes).
    std::optional<uint64_t> read_phys(uint64_t phys, unsigned size) const;
    bool write_phys(uint64_t phys, unsigned size, uint64_t value) const;

    const MmioRegion* find(uint64_t phys) const;
    std::span<const MmioRegion> regions() const { return regions_; }

private:
    bool access_ok(const MmioRegion& region, uint64_t offset, unsigned size) const;

    std::vector<MmioRegion> regions_;  // sorted by base
    bool sealed_ = false;
};

// True while the calling thread is inside an MmioBus::read()/write() dispatch
// (a vCPU running a device handler). Host APIs that block for the guest use it
// to refuse being called from there.
bool in_mmio_dispatch();

// Mask of the low `size` bytes (size 1..8).
constexpr uint64_t mmio_size_mask(unsigned size)
{
    return size >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * size)) - 1;
}

}  // namespace van::devices
