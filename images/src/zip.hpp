// SPDX-License-Identifier: GPL-2.0-or-later
//
// Zip reader: end of central directory (with zip64), central directory
// entries, stored and deflate (zlib raw inflate) members, CRC-32 checked.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fileio.hpp"
#include "van/images/common.hpp"

namespace van::images::zip {

struct Entry {
    std::string name;                 // as stored ('/' separated)
    std::uint16_t method = 0;         // 0 stored, 8 deflate
    std::uint16_t flags = 0;
    std::uint32_t crc32 = 0;
    std::uint64_t compressed_size = 0;
    std::uint64_t size = 0;           // uncompressed
    std::uint64_t local_offset = 0;   // local file header
    std::uint32_t external_attr = 0;
    bool is_dir() const { return !name.empty() && name.back() == '/'; }
};

// Receives uncompressed data in order.
using Sink = std::function<void(const unsigned char *data, std::size_t len)>;

class Reader {
public:
    explicit Reader(const std::filesystem::path &file);

    const std::vector<Entry> &entries() const { return entries_; }
    const Entry *find(std::string_view name) const;
    std::uint64_t file_size() const { return size_; }

    // Streams one entry through `sink`, checking sizes and CRC-32. `progress`
    // gets the compressed bytes read (done_before + n of total).
    void extract(const Entry &e, const Sink &sink, const Progress &progress = {},
                 std::string_view stage = "extract", std::uint64_t done_before = 0,
                 std::uint64_t total = 0) const;
    std::string read(const Entry &e, std::uint64_t max_size = 64ull << 20) const;

private:
    std::uint64_t data_offset(const Entry &e) const;
    void read_central_directory();

    io::File file_;
    std::uint64_t size_ = 0;
    std::vector<Entry> entries_;
};

// A safe relative output path for an entry name, or empty when the name is
// absolute, contains "..", a backslash, a NUL or is otherwise unsafe.
std::string safe_relative_path(std::string_view name);

} // namespace van::images::zip
