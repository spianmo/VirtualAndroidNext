// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test-only builders: a zip writer (stored, deflate, forced zip64), a GPT disk
// image writer and synthetic stock-image archives of every layout.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace vt {

struct ZipMember {
    std::string name;
    std::string data;
    bool deflate = true;
    std::uint32_t unix_mode = 0100644;
};

struct ZipOptions {
    bool zip64 = false;          // zip64 extra fields and end records for every entry
    std::string comment;
};

void write_zip(const std::filesystem::path &file, const std::vector<ZipMember> &members,
               const ZipOptions &opt = {});

// A disk image with a GPT naming the partitions; each partition has `blocks`
// 512-byte sectors; `ext4_partition` puts the ext4 magic in that partition.
std::string gpt_image(const std::vector<std::pair<std::string, std::uint32_t>> &partitions,
                      int ext4_partition = -1);
std::string bare_ext4_image(std::size_t size);

enum class Layout { Api37, Api33, Api30, Api29, Api28, Api24, Api37Ps16k };

// Members of a synthetic archive (prefix "arm64-v8a/").
std::vector<ZipMember> stock_image(Layout layout);

// gzip of a newc archive holding `init` (the ramdisk's first archive).
std::string fake_ramdisk_gzip();
// LZ4 legacy frame (stored literals only) of the same archive.
std::string fake_ramdisk_lz4();

} // namespace vt
