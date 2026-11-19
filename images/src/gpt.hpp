// SPDX-License-Identifier: GPL-2.0-or-later
//
// Just enough GPT to tell the archive layouts apart: partition names and
// extents of a disk image, and whether a file is a bare ext4 file system.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace van::images::gpt {

struct Partition {
    std::string name;            // UTF-16 name, ASCII only
    std::uint64_t first_lba = 0;
    std::uint64_t last_lba = 0;
};

struct Table {
    bool present = false;
    std::uint32_t sector_size = 512;
    std::vector<Partition> partitions;
};

Table read(const std::filesystem::path &image);
bool is_ext4(const std::filesystem::path &image, std::uint64_t offset = 0);

} // namespace van::images::gpt
