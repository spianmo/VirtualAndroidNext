// SPDX-License-Identifier: GPL-2.0-or-later
//
// Fake guest RAM for device tests: one or more host buffers registered in a
// GuestMemory at chosen guest-physical addresses, plus a bump allocator.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "van/devices/guest_memory.h"

namespace van_test {

class FakeGuest {
public:
    static constexpr uint64_t kRamBase = 0x40000000;

    explicit FakeGuest(uint64_t size = 4 << 20, uint64_t base = kRamBase) { add_ram(base, size); }

    void add_ram(uint64_t base, uint64_t size)
    {
        auto buffer = std::make_unique<uint8_t[]>(size);
        std::memset(buffer.get(), 0, size);
        memory.add_region(base, size, buffer.get());
        if (banks_.empty()) next_ = base;
        banks_.push_back(Bank{base, size, std::move(buffer)});
    }

    // Allocates from the first bank.
    uint64_t alloc(uint64_t size, uint64_t align = 16)
    {
        next_ = (next_ + align - 1) / align * align;
        const uint64_t gpa = next_;
        next_ += size;
        return gpa;
    }

    uint8_t* host(uint64_t gpa) const { return bank_pointer(gpa, 0); }

    // Driver-side scalar accesses go straight to the bank (the device side
    // goes through `memory`); this keeps long ring tests fast under ASan.
    template <typename T>
    T get(uint64_t gpa) const
    {
        T v{};
        if (const uint8_t* p = bank_pointer(gpa, sizeof(T))) std::memcpy(&v, p, sizeof(T));
        return v;
    }
    template <typename T>
    void put(uint64_t gpa, T v)
    {
        if (uint8_t* p = bank_pointer(gpa, sizeof(T))) std::memcpy(p, &v, sizeof(T));
    }

    van::devices::GuestMemory memory;

private:
    uint8_t* bank_pointer(uint64_t gpa, uint64_t len) const
    {
        for (const Bank& b : banks_) {
            if (gpa >= b.base && gpa - b.base < b.size && len <= b.size - (gpa - b.base)) {
                return b.data.get() + (gpa - b.base);
            }
        }
        return nullptr;
    }

    struct Bank {
        uint64_t base;
        uint64_t size;
        std::unique_ptr<uint8_t[]> data;
    };
    std::vector<Bank> banks_;
    uint64_t next_ = 0;
};

}  // namespace van_test
