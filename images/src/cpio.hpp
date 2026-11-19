// SPDX-License-Identifier: GPL-2.0-or-later
//
// newc ("070701") cpio writer and lister, as the kernel's initramfs unpacker
// reads it: 110-byte ASCII headers, names and data padded to 4 bytes, a
// TRAILER!!! entry.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace van::images::cpio {

struct Entry {
    std::string name;          // relative, no leading '/'
    std::uint32_t mode = 0;    // including the file type bits (0100644, 040755)
    std::string data;          // regular files
    std::uint32_t mtime = 0;
    std::uint32_t ino = 0;     // 0: assigned
};

// One archive ending in TRAILER!!!. Its length is a multiple of 4.
std::string write_newc(const std::vector<Entry> &entries);

// Parses consecutive uncompressed newc archives (zero padding between them is
// skipped). Throws Error on malformed input.
std::vector<Entry> read_newc(std::string_view data);

} // namespace van::images::cpio
