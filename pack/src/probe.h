// SPDX-License-Identifier: GPL-2.0-or-later
//
// The probe image: a dylib whose code a device can run to show that packs
// load (the writer, the signer and the system's checks of both). It exports
//
//   uint64_t van_pack_probe(uint64_t x)   (__text)
//   const uint64_t van_pack_probe_table[] (__const: magic, seed, a, b)
//
// van_pack_probe reads a and b from the table, computes mix(x * a + b) and adds
// one in every further 4 KiB of its code, which it runs through to the end:
// a call executes code on every page, so every page's hash is checked.
#pragma once

#include <cstdint>

#include "macho.h"

namespace van::pack {

constexpr std::uint64_t PROBE_MAGIC = 0x65626f72706b6376;   // "vckprobe"
constexpr std::size_t PROBE_TABLE_WORDS = 4;

struct ProbeSpec {
    macho::Platform platform = macho::Platform::iOS;
    std::uint64_t seed = 0;
    std::size_t text_size = 0;   // the code's size, rounded up to 4 KiB (at least 4 KiB)
    std::string install_name;
};

macho::DylibSpec probe_dylib(const ProbeSpec &spec);
std::uint64_t probe_expected(std::uint64_t seed, std::size_t text_size, std::uint64_t x);
void probe_table(std::uint64_t seed, std::uint64_t out[PROBE_TABLE_WORDS]);

} // namespace van::pack
