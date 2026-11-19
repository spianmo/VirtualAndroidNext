// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include "van/devices/log.h"
#include "van/devices/virtio/blk.h"

#ifndef IOV_MAX
#define IOV_MAX 1024
#endif

namespace van::devices::virtio {
namespace {

bool in_bounds(uint64_t offset, uint64_t len, uint64_t size)
{
    return offset <= size && len <= size - offset;
}

uint64_t total(std::span<const HostRange> buffers)
{
    uint64_t n = 0;
    for (const HostRange& b : buffers) n += b.size;
    return n;
}

// preadv/pwritev over all buffers, resuming after short transfers.
bool transfer(int fd, uint64_t offset, std::span<const HostRange> buffers, bool write)
{
    std::vector<iovec> iov;
    iov.reserve(std::min<size_t>(buffers.size(), IOV_MAX));
    size_t index = 0;
    size_t skip = 0;  // bytes of buffers[index] already done
    while (index < buffers.size()) {
        iov.clear();
        for (size_t i = index; i < buffers.size() && iov.size() < IOV_MAX; i++) {
            const size_t s = i == index ? skip : 0;
            iov.push_back(iovec{buffers[i].data + s, buffers[i].size - s});
        }
        const ssize_t n = write ? ::pwritev(fd, iov.data(), static_cast<int>(iov.size()),
                                            static_cast<off_t>(offset))
                                : ::preadv(fd, iov.data(), static_cast<int>(iov.size()),
                                           static_cast<off_t>(offset));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            // End of file while reading: the rest reads as zeroes.
            if (write) return false;
            for (size_t i = index; i < buffers.size(); i++) {
                const size_t s = i == index ? skip : 0;
                std::memset(buffers[i].data + s, 0, buffers[i].size - s);
            }
            return true;
        }
        offset += static_cast<uint64_t>(n);
        size_t left = static_cast<size_t>(n);
        while (left && index < buffers.size()) {
            const size_t avail = buffers[index].size - skip;
            if (left >= avail) {
                left -= avail;
                index++;
                skip = 0;
            } else {
                skip += left;
                left = 0;
            }
        }
        while (index < buffers.size() && buffers[index].size == skip) {
            index++;
            skip = 0;
        }
    }
    return true;
}

}  // namespace

std::unique_ptr<FileBlockBackend> FileBlockBackend::open(const std::string& path, bool read_only,
                                                         std::string* error)
{
    const int fd = ::open(path.c_str(), (read_only ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (fd < 0) {
        if (error) *error = path + ": " + std::strerror(errno);
        return nullptr;
    }
    const off_t end = ::lseek(fd, 0, SEEK_END);
    if (end < 0) {
        if (error) *error = path + ": cannot determine the size: " + std::strerror(errno);
        ::close(fd);
        return nullptr;
    }
    return std::unique_ptr<FileBlockBackend>(
        new FileBlockBackend(fd, static_cast<uint64_t>(end), read_only));
}

FileBlockBackend::~FileBlockBackend()
{
    if (fd_ >= 0) ::close(fd_);
}

bool FileBlockBackend::read(uint64_t offset, std::span<const HostRange> buffers)
{
    if (!in_bounds(offset, total(buffers), size_)) return false;
    return transfer(fd_, offset, buffers, false);
}

bool FileBlockBackend::write(uint64_t offset, std::span<const HostRange> buffers)
{
    if (read_only_ || !in_bounds(offset, total(buffers), size_)) return false;
    return transfer(fd_, offset, buffers, true);
}

bool FileBlockBackend::flush()
{
    if (read_only_) return true;
#if defined(__APPLE__)
    if (::fcntl(fd_, F_FULLFSYNC) == 0) return true;
    return ::fsync(fd_) == 0;
#else
    return ::fdatasync(fd_) == 0;
#endif
}

bool FileBlockBackend::write_zero_bytes(uint64_t offset, uint64_t len)
{
    static const uint8_t zero[64 * 1024] = {};
    while (len) {
        const size_t n = static_cast<size_t>(std::min<uint64_t>(len, sizeof(zero)));
        const HostRange r{const_cast<uint8_t*>(zero), n};
        if (!transfer(fd_, offset, std::span<const HostRange>(&r, 1), true)) return false;
        offset += n;
        len -= n;
    }
    return true;
}

bool FileBlockBackend::punch_hole(uint64_t offset, uint64_t len)
{
#if defined(__APPLE__)
    // F_PUNCHHOLE wants file-system-block alignment; zero the unaligned edges.
    struct stat st;
    const uint64_t block = (::fstat(fd_, &st) == 0 && st.st_blksize > 0) ? uint64_t(st.st_blksize) : 4096;
    const uint64_t start = (offset + block - 1) / block * block;
    const uint64_t end = (offset + len) / block * block;
    if (start >= end) return write_zero_bytes(offset, len);
    fpunchhole_t hole{};
    hole.fp_offset = static_cast<off_t>(start);
    hole.fp_length = static_cast<off_t>(end - start);
    if (::fcntl(fd_, F_PUNCHHOLE, &hole) != 0) return write_zero_bytes(offset, len);
    return write_zero_bytes(offset, start - offset) && write_zero_bytes(end, offset + len - end);
#else
    if (::fallocate(fd_, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                    static_cast<off_t>(len)) == 0) {
        return true;
    }
    return write_zero_bytes(offset, len);
#endif
}

bool FileBlockBackend::discard(uint64_t offset, uint64_t len)
{
    if (read_only_ || !in_bounds(offset, len, size_)) return false;
    return len == 0 || punch_hole(offset, len);
}

bool FileBlockBackend::write_zeroes(uint64_t offset, uint64_t len, bool may_unmap)
{
    if (read_only_ || !in_bounds(offset, len, size_)) return false;
    if (len == 0) return true;
    if (may_unmap) return punch_hole(offset, len);
#if !defined(__APPLE__)
    if (::fallocate(fd_, FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                    static_cast<off_t>(len)) == 0) {
        return true;
    }
#endif
    return write_zero_bytes(offset, len);
}

bool MemoryBlockBackend::read(uint64_t offset, std::span<const HostRange> buffers)
{
    if (!in_bounds(offset, total(buffers), data_.size())) return false;
    for (const HostRange& b : buffers) {
        std::memcpy(b.data, data_.data() + offset, b.size);
        offset += b.size;
    }
    return true;
}

bool MemoryBlockBackend::write(uint64_t offset, std::span<const HostRange> buffers)
{
    if (read_only_ || !in_bounds(offset, total(buffers), data_.size())) return false;
    for (const HostRange& b : buffers) {
        std::memcpy(data_.data() + offset, b.data, b.size);
        offset += b.size;
    }
    return true;
}

bool MemoryBlockBackend::discard(uint64_t offset, uint64_t len)
{
    return write_zeroes(offset, len, true);
}

bool MemoryBlockBackend::write_zeroes(uint64_t offset, uint64_t len, bool)
{
    if (read_only_ || !in_bounds(offset, len, data_.size())) return false;
    std::memset(data_.data() + offset, 0, static_cast<size_t>(len));
    return true;
}

}  // namespace van::devices::virtio
