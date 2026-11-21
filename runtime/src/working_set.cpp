// SPDX-License-Identifier: GPL-2.0-or-later
#include "working_set.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <climits>
#include <cstdio>

namespace van::runtime {

namespace {

bool fail(std::string* error, std::string what)
{
    if (error) *error = std::move(what);
    return false;
}

void add_range(std::vector<ByteRange>& out, uint64_t offset, uint64_t length)
{
    if (!length) return;
    if (!out.empty() && out.back().offset + out.back().length == offset) {
        out.back().length += length;
        return;
    }
    out.push_back(ByteRange{offset, length});
}

bool parse_u64(std::string_view s, uint64_t& out)
{
    if (s.empty()) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

// The next space-separated word of s (s advances past it)
std::string_view word(std::string_view& s)
{
    const size_t start = s.find_first_not_of(' ');
    if (start == std::string_view::npos) {
        s = {};
        return {};
    }
    s.remove_prefix(start);
    const size_t end = std::min(s.find(' '), s.size());
    const std::string_view w = s.substr(0, end);
    s.remove_prefix(end);
    return w;
}

// Ranges sorted, inside size, not touching
bool ranges_ok(const std::vector<ByteRange>& r, uint64_t size)
{
    uint64_t end = 0;
    for (size_t i = 0; i < r.size(); i++) {
        if (!r[i].length || r[i].offset > size || size - r[i].offset < r[i].length) return false;
        if (i && r[i].offset <= end) return false;
        end = r[i].offset + r[i].length;
    }
    return true;
}

}  // namespace

uint64_t WorkingSetData::ram_bytes() const
{
    uint64_t n = 0;
    for (const auto& r : ram) n += r.length;
    return n;
}

uint64_t WorkingSetData::disk_bytes() const
{
    uint64_t n = 0;
    for (const auto& d : disks)
        for (const auto& r : d.ranges) n += r.length;
    return n;
}

std::string format_working_set(const WorkingSetData& data)
{
    std::string out = "van-working-set 1\n";
    char line[128];
    std::snprintf(line, sizeof(line), "ram %llu %llu\n", static_cast<unsigned long long>(data.ram_size),
                  static_cast<unsigned long long>(data.ram_page));
    out += line;
    for (const auto& r : data.ram) {
        std::snprintf(line, sizeof(line), "ram-range %llu %llu\n", static_cast<unsigned long long>(r.offset),
                      static_cast<unsigned long long>(r.length));
        out += line;
    }
    for (const auto& d : data.disks) {
        std::snprintf(line, sizeof(line), "disk %u %llu %llu ", d.slot, static_cast<unsigned long long>(d.size),
                      static_cast<unsigned long long>(d.mtime_ns));
        out += line;
        out += d.path;
        out += '\n';
        for (const auto& r : d.ranges) {
            std::snprintf(line, sizeof(line), "range %llu %llu\n", static_cast<unsigned long long>(r.offset),
                          static_cast<unsigned long long>(r.length));
            out += line;
        }
    }
    return out;
}

bool parse_working_set(std::string_view text, WorkingSetData& out, std::string* error)
{
    WorkingSetData d;
    bool header = false, ram = false;
    unsigned lineno = 0;
    while (!text.empty()) {
        const size_t nl = text.find('\n');
        if (nl == std::string_view::npos) return fail(error, "working set: the last line has no end");
        std::string_view line = text.substr(0, nl);
        text.remove_prefix(nl + 1);
        lineno++;
        const auto bad = [&](const char* what) {
            return fail(error, "working set: line " + std::to_string(lineno) + ": " + what);
        };
        const std::string_view key = word(line);
        if (!header) {
            if (key != "van-working-set" || word(line) != "1" || !word(line).empty())
                return bad("not a working set of format 1");
            header = true;
            continue;
        }
        if (key == "ram") {
            if (ram || !parse_u64(word(line), d.ram_size) || !parse_u64(word(line), d.ram_page) || !d.ram_page ||
                !word(line).empty())
                return bad("bad ram line");
            ram = true;
        } else if (key == "ram-range" || key == "range") {
            ByteRange r;
            if (!parse_u64(word(line), r.offset) || !parse_u64(word(line), r.length) || !word(line).empty())
                return bad("bad range");
            if (key == "ram-range") {
                if (!ram || !d.disks.empty()) return bad("a RAM range out of place");
                d.ram.push_back(r);
            } else {
                if (d.disks.empty()) return bad("a disk range before any disk");
                d.disks.back().ranges.push_back(r);
            }
        } else if (key == "disk") {
            WorkingSetDisk disk;
            uint64_t slot = 0;
            if (!parse_u64(word(line), slot) || slot > 31 || !parse_u64(word(line), disk.size) ||
                !parse_u64(word(line), disk.mtime_ns))
                return bad("bad disk line");
            const size_t start = line.find_first_not_of(' ');
            if (start == std::string_view::npos) return bad("a disk without a path");
            disk.slot = static_cast<unsigned>(slot);
            disk.path = std::string(line.substr(start));
            d.disks.push_back(std::move(disk));
        } else {
            return bad("unknown record");
        }
    }
    if (!header || !ram) return fail(error, "working set: no header or no ram line");
    if (!ranges_ok(d.ram, d.ram_size)) return fail(error, "working set: bad RAM ranges");
    for (const auto& disk : d.disks)
        if (!ranges_ok(disk.ranges, disk.size)) return fail(error, "working set: bad ranges of " + disk.path);
    out = std::move(d);
    return true;
}

GranuleTrace::GranuleTrace(uint64_t size)
    : size_(size), words_(static_cast<size_t>((size + kGranule * 64 - 1) / (kGranule * 64)))
{
    bits_ = std::make_unique<std::atomic<uint64_t>[]>(words_ ? words_ : 1);
    for (size_t i = 0; i < (words_ ? words_ : 1); i++) bits_[i].store(0, std::memory_order_relaxed);
}

void GranuleTrace::mark(uint64_t offset, uint64_t length)
{
    if (!length || offset >= size_) return;
    const uint64_t last = std::min(offset + length - 1, size_ - 1) / kGranule;
    for (uint64_t g = offset / kGranule; g <= last; g++) {
        const uint64_t bit = 1ull << (g % 64);
        std::atomic<uint64_t>& w = bits_[g / 64];
        if (!(w.load(std::memory_order_relaxed) & bit)) w.fetch_or(bit, std::memory_order_relaxed);
    }
}

std::vector<ByteRange> GranuleTrace::ranges() const
{
    std::vector<ByteRange> out;
    for (size_t i = 0; i < words_; i++) {
        const uint64_t w = bits_[i].load(std::memory_order_relaxed);
        if (!w) continue;
        for (unsigned b = 0; b < 64; b++) {
            if (!(w & (1ull << b))) continue;
            const uint64_t off = (static_cast<uint64_t>(i) * 64 + b) * kGranule;
            if (off >= size_) break;
            add_range(out, off, std::min(kGranule, size_ - off));
        }
    }
    return out;
}

std::vector<ByteRange> resident_ranges(const void* base, uint64_t size, uint64_t page)
{
    std::vector<ByteRange> out;
    const uint64_t pages = size / page;
    constexpr uint64_t kChunk = 1u << 16;  // pages per mincore() call
#ifdef __APPLE__
    std::vector<char> vec(static_cast<size_t>(std::min(pages, kChunk)));
#else
    std::vector<unsigned char> vec(static_cast<size_t>(std::min(pages, kChunk)));
#endif
    for (uint64_t first = 0; first < pages; first += kChunk) {
        const uint64_t n = std::min(kChunk, pages - first);
        auto* at = static_cast<char*>(const_cast<void*>(base)) + first * page;
        if (mincore(at, static_cast<size_t>(n * page), vec.data()) != 0)
            return {};
        for (uint64_t i = 0; i < n; i++)
            if (vec[static_cast<size_t>(i)] & 1) add_range(out, (first + i) * page, page);
    }
    return out;
}

void read_ahead(int fd, uint64_t offset, uint64_t length)
{
#ifdef F_RDADVISE
    // ra_count is an int: at most 1 GiB a call
    while (length) {
        const uint64_t n = std::min<uint64_t>(length, 1u << 30);
        struct radvisory ra{};
        ra.ra_offset = static_cast<off_t>(offset);
        ra.ra_count = static_cast<int>(n);
        fcntl(fd, F_RDADVISE, &ra);
        offset += n;
        length -= n;
    }
#else
    posix_fadvise(fd, static_cast<off_t>(offset), static_cast<off_t>(length), POSIX_FADV_WILLNEED);
#endif
}

uint64_t file_mtime_ns(int fd)
{
    struct stat st{};
    if (fstat(fd, &st) != 0) return 0;
#ifdef __APPLE__
    return static_cast<uint64_t>(st.st_mtimespec.tv_sec) * 1000000000ull +
           static_cast<uint64_t>(st.st_mtimespec.tv_nsec);
#else
    return static_cast<uint64_t>(st.st_mtim.tv_sec) * 1000000000ull + static_cast<uint64_t>(st.st_mtim.tv_nsec);
#endif
}

}  // namespace van::runtime
