// SPDX-License-Identifier: GPL-2.0-or-later
//
// POSIX file helpers: positioned I/O, sparse writes (all-zero blocks become
// holes), whole-file read/write and an atomic replace. A failed system call
// throws SysError with its errno.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "van/images/common.hpp"

namespace van::images::io {

// A system call's failure: the message and its errno (code())
class SysError : public Error {
public:
    SysError(const std::string &message, int code) : Error(message), code_(code) {}
    int code() const { return code_; }

private:
    int code_;
};

class File {
public:
    enum class Mode { Read, Create /* truncate */, ReadWrite };

    File() = default;
    File(const std::filesystem::path &p, Mode m);
    ~File();
    File(File &&o) noexcept;
    File &operator=(File &&o) noexcept;
    File(const File &) = delete;
    File &operator=(const File &) = delete;

    bool is_open() const { return fd_ >= 0; }
    const std::filesystem::path &path() const { return path_; }
    std::uint64_t size() const;

    void read_at(std::uint64_t off, void *buf, std::size_t len) const;    // exact or throw
    std::size_t read_some(std::uint64_t off, void *buf, std::size_t len) const;
    void write_at(std::uint64_t off, const void *buf, std::size_t len);
    // Writes buf, leaving 4 KiB-aligned all-zero blocks as holes (the file must
    // already have them zero, i.e. be freshly created or truncated).
    void write_sparse_at(std::uint64_t off, const void *buf, std::size_t len);
    void truncate(std::uint64_t size);
    void sync();
    void close();

private:
    int fd_ = -1;
    std::filesystem::path path_;
};

std::string read_file(const std::filesystem::path &p, std::uint64_t max_size = 64ull << 20);
// Writes to "<p>.tmp" and renames over p.
void write_file_atomic(const std::filesystem::path &p, std::string_view data);

// Copies a file sparsely; returns the CRC-32 of the content.
std::uint32_t copy_file_sparse(const std::filesystem::path &from, const std::filesystem::path &to,
                               const Progress &progress, std::string_view stage,
                               std::uint64_t done_before = 0, std::uint64_t total = 0);

bool all_zero(const void *p, std::size_t n);

} // namespace van::images::io
