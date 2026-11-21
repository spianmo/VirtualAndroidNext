// SPDX-License-Identifier: GPL-2.0-or-later
//
// The boot's working set (runtime/README.md, Working set): the parts of the
// read-only disks' files and of RAM the boot touched, recorded when the
// guest reports its boot completed and read ahead on the next launch.
//
// The file is text, one record per line:
//
//   van-working-set 1
//   ram <size> <page>                  RAM's size and the host page
//   ram-range <offset> <length>        resident RAM (host pages), ...
//   disk <slot> <size> <mtime_ns> <path>   a read-only disk, its identity
//   range <offset> <length>            parts of it read (granules), ...
//
// Ranges are sorted and do not touch; a disk's ranges follow its line.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace van::runtime {

struct ByteRange {
    uint64_t offset = 0;
    uint64_t length = 0;
};

struct WorkingSetDisk {
    unsigned slot = 0;  // vda = 0
    uint64_t size = 0;
    uint64_t mtime_ns = 0;
    std::string path;
    std::vector<ByteRange> ranges;
};

struct WorkingSetData {
    uint64_t ram_size = 0;
    uint64_t ram_page = 0;
    std::vector<ByteRange> ram;
    std::vector<WorkingSetDisk> disks;

    uint64_t ram_bytes() const;
    uint64_t disk_bytes() const;
};

std::string format_working_set(const WorkingSetData& data);
// false with the reason for text that is not a working set of this format
bool parse_working_set(std::string_view text, WorkingSetData& out, std::string* error);

// Which granules of a file were touched (any thread, lock-free)
class GranuleTrace {
public:
    static constexpr uint64_t kGranule = 16384;
    explicit GranuleTrace(uint64_t size);
    void mark(uint64_t offset, uint64_t length);
    // The marked granules as merged ranges, clipped to the size
    std::vector<ByteRange> ranges() const;

private:
    uint64_t size_;
    std::unique_ptr<std::atomic<uint64_t>[]> bits_;
    size_t words_;
};

// The resident host pages of [base, base + size) as ranges of offsets
// (mincore()); empty when it fails
std::vector<ByteRange> resident_ranges(const void* base, uint64_t size, uint64_t page);

// Read ahead [offset, offset + length) of an open file into the host's
// file cache, without waiting (Darwin F_RDADVISE, Linux POSIX_FADV_WILLNEED)
void read_ahead(int fd, uint64_t offset, uint64_t length);

// A file's modification time in ns, or 0
uint64_t file_mtime_ns(int fd);

}  // namespace van::runtime
