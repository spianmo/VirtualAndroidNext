// SPDX-License-Identifier: GPL-2.0-or-later
#include "fileio.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "van/images/hash.hpp"

namespace van::images::io {

namespace fs = std::filesystem;

namespace {

[[noreturn]] void sys_fail(const std::string &what, const fs::path &p)
{
    const int e = errno;
    throw SysError(what + " " + p.string() + ": " + std::strerror(e), e);
}

constexpr std::size_t kBlock = 4096;

} // namespace

bool all_zero(const void *p, std::size_t n)
{
    const auto *b = static_cast<const unsigned char *>(p);
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        std::uint64_t w;
        std::memcpy(&w, b + i, 8);
        if (w)
            return false;
    }
    for (; i < n; i++)
        if (b[i])
            return false;
    return true;
}

File::File(const fs::path &p, Mode m) : path_(p)
{
    int flags = O_CLOEXEC;
    switch (m) {
    case Mode::Read: flags |= O_RDONLY; break;
    case Mode::Create: flags |= O_RDWR | O_CREAT | O_TRUNC; break;
    case Mode::ReadWrite: flags |= O_RDWR; break;
    }
    do {
        fd_ = ::open(p.c_str(), flags, 0644);
    } while (fd_ < 0 && errno == EINTR);
    if (fd_ < 0)
        sys_fail("cannot open", p);
}

File::~File()
{
    if (fd_ >= 0)
        ::close(fd_);
}

File::File(File &&o) noexcept : fd_(o.fd_), path_(std::move(o.path_)) { o.fd_ = -1; }

File &File::operator=(File &&o) noexcept
{
    if (this != &o) {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = o.fd_;
        path_ = std::move(o.path_);
        o.fd_ = -1;
    }
    return *this;
}

std::uint64_t File::size() const
{
    struct stat st;
    if (::fstat(fd_, &st) != 0)
        sys_fail("cannot stat", path_);
    return std::uint64_t(st.st_size);
}

std::size_t File::read_some(std::uint64_t off, void *buf, std::size_t len) const
{
    auto *p = static_cast<char *>(buf);
    std::size_t done = 0;
    while (done < len) {
        ssize_t n = ::pread(fd_, p + done, len - done, off_t(off + done));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            sys_fail("cannot read", path_);
        }
        if (n == 0)
            break;
        done += std::size_t(n);
    }
    return done;
}

void File::read_at(std::uint64_t off, void *buf, std::size_t len) const
{
    if (read_some(off, buf, len) != len)
        throw Error("unexpected end of file in " + path_.string() + " at offset " +
                    std::to_string(off));
}

void File::write_at(std::uint64_t off, const void *buf, std::size_t len)
{
    const auto *p = static_cast<const char *>(buf);
    std::size_t done = 0;
    while (done < len) {
        ssize_t n = ::pwrite(fd_, p + done, len - done, off_t(off + done));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            sys_fail("cannot write", path_);
        }
        done += std::size_t(n);
    }
}

void File::write_sparse_at(std::uint64_t off, const void *buf, std::size_t len)
{
    const auto *p = static_cast<const unsigned char *>(buf);
    std::size_t i = 0;
    // Leading partial block up to the next 4 KiB boundary of the file offset.
    std::size_t head = std::size_t((kBlock - (off % kBlock)) % kBlock);
    if (head) {
        std::size_t n = std::min(head, len);
        if (!all_zero(p, n))
            write_at(off, p, n);
        i = n;
    }
    while (i < len) {
        std::size_t run_start = i;
        // Group consecutive non-zero blocks into one write.
        while (i < len) {
            std::size_t n = std::min(kBlock, len - i);
            if (all_zero(p + i, n))
                break;
            i += n;
        }
        if (i > run_start)
            write_at(off + run_start, p + run_start, i - run_start);
        while (i < len) {
            std::size_t n = std::min(kBlock, len - i);
            if (!all_zero(p + i, n))
                break;
            i += n;
        }
    }
}

void File::truncate(std::uint64_t size)
{
    if (::ftruncate(fd_, off_t(size)) != 0)
        sys_fail("cannot resize", path_);
}

void File::sync()
{
    if (::fsync(fd_) != 0)
        sys_fail("cannot sync", path_);
}

void File::close()
{
    if (fd_ >= 0) {
        int r = ::close(fd_);
        fd_ = -1;
        if (r != 0 && errno != EINTR)
            sys_fail("cannot close", path_);
    }
}

std::string read_file(const fs::path &p, std::uint64_t max_size)
{
    File f(p, File::Mode::Read);
    std::uint64_t n = f.size();
    if (n > max_size)
        throw Error(p.string() + " is larger than " + std::to_string(max_size) + " bytes");
    std::string s(std::size_t(n), '\0');
    if (n)
        f.read_at(0, s.data(), s.size());
    return s;
}

void write_file_atomic(const fs::path &p, std::string_view data)
{
    fs::path tmp = p;
    tmp += ".tmp";
    {
        File f(tmp, File::Mode::Create);
        if (!data.empty())
            f.write_at(0, data.data(), data.size());
        f.sync();
        f.close();
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec)
        throw SysError("cannot rename " + tmp.string() + ": " + ec.message(), ec.value());
}

std::uint32_t copy_file_sparse(const fs::path &from, const fs::path &to, const Progress &progress,
                               std::string_view stage, std::uint64_t done_before,
                               std::uint64_t total)
{
    File in(from, File::Mode::Read);
    std::uint64_t size = in.size();
    File out(to, File::Mode::Create);
    std::vector<unsigned char> buf(1 << 20);
    std::uint32_t crc = 0;
    for (std::uint64_t off = 0; off < size;) {
        std::size_t n = std::size_t(std::min<std::uint64_t>(buf.size(), size - off));
        in.read_at(off, buf.data(), n);
        crc = crc32_ieee(crc, buf.data(), n);
        out.write_sparse_at(off, buf.data(), n);
        off += n;
        report(progress, stage, done_before + off, total ? total : size);
    }
    out.truncate(size);
    out.close();
    return crc;
}

} // namespace van::images::io
