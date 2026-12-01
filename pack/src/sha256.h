// SPDX-License-Identifier: GPL-2.0-or-later
//
// SHA-256 (FIPS 180-4). The block function uses the A64 SHA-256 instructions
// where the compiler targets them (every Apple arm64 CPU), else portable C++;
// both are always compiled where the instructions exist, so the tests check
// one against the other.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "bytes.h"

namespace van::pack {

using Digest = std::array<std::uint8_t, 32>;

class Sha256 {
public:
    Sha256();
    void update(const void *data, std::size_t len);
    void update(const Bytes &b) { update(b.data(), b.size()); }
    Digest finish();

    static Digest of(const void *data, std::size_t len);
    static Digest of(const Bytes &b) { return of(b.data(), b.size()); }

    // whether the A64 SHA-256 instructions are compiled in (tests)
    static bool has_hardware();
    // the portable block function only (tests)
    static Digest of_portable(const void *data, std::size_t len);

private:
    void blocks(const std::uint8_t *p, std::size_t n);
    std::uint32_t h_[8];
    std::uint8_t buf_[64];
    std::size_t used_ = 0;
    std::uint64_t total_ = 0;
    bool portable_ = false;
};

} // namespace van::pack
