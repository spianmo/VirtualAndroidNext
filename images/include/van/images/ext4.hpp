// SPDX-License-Identifier: GPL-2.0-or-later
//
// mkfs for an empty ext4 file system in a sparse file: what the host gives
// the guest as /data (and as the cache disk). Feature set: has_journal
// ext_attr dir_index filetype extent 64bit flex_bg sparse_super large_file
// huge_file dir_nlink extra_isize metadata_csum; 4 KiB blocks; an empty jbd2
// journal; root directory and lost+found.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

#include "van/images/common.hpp"

namespace van::images {

struct Ext4Options {
    std::uint64_t size_bytes = 0;        // file size; the fs uses whole 4 KiB blocks
    std::uint32_t inode_size = 256;      // 256 or larger power of two up to 4096
    std::uint32_t bytes_per_inode = 16384;
    std::uint32_t reserved_percent = 5;  // reserved blocks for root
    std::uint32_t journal_blocks = 0;    // 0: mke2fs's default for the size
    std::string label;                   // volume name, at most 16 bytes
    // Deterministic output: fixed UUID, hash seed and time stamps.
    bool deterministic = false;
    std::array<std::uint8_t, 16> uuid{}; // used when deterministic
    std::uint32_t timestamp = 0;         // used when deterministic
};

struct Ext4Info {
    std::uint64_t blocks = 0;
    std::uint32_t block_size = 4096;
    std::uint32_t groups = 0;
    std::uint32_t inodes = 0;
    std::uint32_t inodes_per_group = 0;
    std::uint32_t journal_blocks = 0;
    std::uint64_t free_blocks = 0;
    std::uint32_t free_inodes = 0;
};

inline constexpr std::uint64_t kExt4MinSize = 16ull << 20;
// The block map lives in memory (1 bit per block): 32 MiB at this size.
inline constexpr std::uint64_t kExt4MaxSize = 1ull << 40;

// Creates (truncating) `file` as a sparse file of opts.size_bytes and writes
// the file system. Throws Error on invalid options or I/O failure.
Ext4Info make_ext4(const std::filesystem::path &file, const Ext4Options &opts,
                   const Progress &progress = {});

} // namespace van::images
