// SPDX-License-Identifier: GPL-2.0-or-later
#include "zip.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include <zlib.h>

#include "van/images/hash.hpp"

namespace van::images::zip {

namespace {

constexpr std::uint32_t kEocdSig = 0x06054b50;
constexpr std::uint32_t kZip64LocatorSig = 0x07064b50;
constexpr std::uint32_t kZip64EocdSig = 0x06064b50;
constexpr std::uint32_t kCentralSig = 0x02014b50;
constexpr std::uint32_t kLocalSig = 0x04034b50;
constexpr std::size_t kChunk = 1 << 20;

std::uint16_t le16(const unsigned char *p) { return std::uint16_t(p[0] | (p[1] << 8)); }
std::uint32_t le32(const unsigned char *p)
{
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}
std::uint64_t le64(const unsigned char *p) { return le32(p) | (std::uint64_t(le32(p + 4)) << 32); }

} // namespace

std::string safe_relative_path(std::string_view name)
{
    if (name.empty() || name.size() > 1024 || name.front() == '/')
        return {};
    if (name.find('\\') != std::string_view::npos || name.find('\0') != std::string_view::npos ||
        name.find(':') != std::string_view::npos)
        return {};
    std::string out;
    std::size_t start = 0;
    while (start <= name.size()) {
        auto slash = name.find('/', start);
        std::string_view seg = name.substr(start, slash == std::string_view::npos ? std::string_view::npos
                                                                                  : slash - start);
        if (seg == "..")
            return {};
        if (!seg.empty() && seg != ".") {
            if (!out.empty())
                out.push_back('/');
            out.append(seg);
        }
        if (slash == std::string_view::npos)
            break;
        start = slash + 1;
    }
    return out;
}

Reader::Reader(const std::filesystem::path &file) : file_(file, io::File::Mode::Read)
{
    size_ = file_.size();
    read_central_directory();
}

void Reader::read_central_directory()
{
    const std::string where = file_.path().string();
    if (size_ < 22)
        throw Error(where + ": not a zip file (too small)");
    std::size_t tail = std::size_t(std::min<std::uint64_t>(size_, 22 + 65535 + 20));
    std::vector<unsigned char> buf(tail);
    file_.read_at(size_ - tail, buf.data(), tail);
    std::size_t eocd = std::string::npos;
    for (std::size_t i = tail - 22 + 1; i-- > 0;) {
        if (le32(&buf[i]) == kEocdSig && i + 22 + le16(&buf[i + 20]) == tail) {
            eocd = i;
            break;
        }
    }
    if (eocd == std::string::npos)
        throw Error(where + ": not a zip file (no end of central directory)");
    const unsigned char *e = &buf[eocd];
    if (le16(e + 4) != 0 || le16(e + 6) != 0)
        throw Error(where + ": multi-disk zip files are not supported");
    std::uint64_t count = le16(e + 10);
    std::uint64_t cd_size = le32(e + 12);
    std::uint64_t cd_offset = le32(e + 16);
    std::uint64_t eocd_pos = size_ - tail + eocd;

    if (eocd >= 20 && le32(&buf[eocd - 20]) == kZip64LocatorSig) {
        std::uint64_t z64 = le64(&buf[eocd - 20 + 8]);
        unsigned char r[56];
        if (z64 + 56 > size_)
            throw Error(where + ": bad zip64 end of central directory offset");
        file_.read_at(z64, r, sizeof r);
        if (le32(r) != kZip64EocdSig)
            throw Error(where + ": bad zip64 end of central directory");
        count = le64(r + 32);
        cd_size = le64(r + 40);
        cd_offset = le64(r + 48);
        eocd_pos = z64;
    } else if (count == 0xFFFF || cd_size == 0xFFFFFFFFu || cd_offset == 0xFFFFFFFFu) {
        throw Error(where + ": zip64 values without a zip64 locator");
    }
    if (cd_offset > eocd_pos || cd_size > eocd_pos - cd_offset)
        throw Error(where + ": central directory out of range");
    if (cd_size > (256ull << 20))
        throw Error(where + ": central directory too large");

    std::vector<unsigned char> cd(static_cast<std::size_t>(cd_size));
    if (cd_size)
        file_.read_at(cd_offset, cd.data(), cd.size());
    std::size_t p = 0;
    entries_.reserve(std::size_t(std::min<std::uint64_t>(count, 1 << 20)));
    for (std::uint64_t i = 0; i < count; i++) {
        if (p + 46 > cd.size() || le32(&cd[p]) != kCentralSig)
            throw Error(where + ": corrupt central directory entry " + std::to_string(i));
        const unsigned char *h = &cd[p];
        Entry en;
        en.flags = le16(h + 8);
        en.method = le16(h + 10);
        en.crc32 = le32(h + 16);
        en.compressed_size = le32(h + 20);
        en.size = le32(h + 24);
        std::size_t name_len = le16(h + 28), extra_len = le16(h + 30), comment_len = le16(h + 32);
        std::uint32_t disk = le16(h + 34);
        en.external_attr = le32(h + 38);
        en.local_offset = le32(h + 42);
        if (p + 46 + name_len + extra_len + comment_len > cd.size())
            throw Error(where + ": truncated central directory entry");
        en.name.assign(reinterpret_cast<const char *>(h + 46), name_len);
        const unsigned char *x = h + 46 + name_len;
        for (std::size_t q = 0; q + 4 <= extra_len;) {
            std::uint16_t id = le16(x + q), len = le16(x + q + 2);
            if (q + 4 + len > extra_len)
                break;
            if (id == 0x0001) {
                const unsigned char *z = x + q + 4;
                std::size_t zl = len, zp = 0;
                auto take = [&](std::uint64_t &field) {
                    if (zp + 8 > zl)
                        throw Error(where + ": short zip64 extra field");
                    field = le64(z + zp);
                    zp += 8;
                };
                if (en.size == 0xFFFFFFFFu)
                    take(en.size);
                if (en.compressed_size == 0xFFFFFFFFu)
                    take(en.compressed_size);
                if (en.local_offset == 0xFFFFFFFFu)
                    take(en.local_offset);
                if (disk == 0xFFFF && zp + 4 <= zl)
                    disk = le32(z + zp);
            }
            q += 4 + len;
        }
        if (disk != 0)
            throw Error(where + ": entry on another disk");
        if (en.flags & 1)
            throw Error(where + ": encrypted entry " + en.name);
        if (en.local_offset >= cd_offset)
            throw Error(where + ": entry " + en.name + " starts outside the data area");
        entries_.push_back(std::move(en));
        p += 46 + name_len + extra_len + comment_len;
    }
}

const Entry *Reader::find(std::string_view name) const
{
    for (const auto &e : entries_)
        if (e.name == name)
            return &e;
    return nullptr;
}

std::uint64_t Reader::data_offset(const Entry &e) const
{
    unsigned char h[30];
    file_.read_at(e.local_offset, h, sizeof h);
    if (le32(h) != kLocalSig)
        throw Error(file_.path().string() + ": bad local header for " + e.name);
    std::uint64_t off = e.local_offset + 30 + le16(h + 26) + le16(h + 28);
    if (off > size_ || e.compressed_size > size_ - off)
        throw Error(file_.path().string() + ": data of " + e.name + " out of range");
    return off;
}

void Reader::extract(const Entry &e, const Sink &sink, const Progress &progress,
                     std::string_view stage, std::uint64_t done_before, std::uint64_t total) const
{
    const std::string what = file_.path().string() + ": " + e.name;
    std::uint64_t off = data_offset(e);
    std::vector<unsigned char> in(kChunk);
    std::uint32_t crc = 0;
    std::uint64_t produced = 0;
    if (e.method == 0) {
        if (e.compressed_size != e.size)
            throw Error(what + ": stored entry with different sizes");
        for (std::uint64_t done = 0; done < e.size;) {
            std::size_t n = std::size_t(std::min<std::uint64_t>(kChunk, e.size - done));
            file_.read_at(off + done, in.data(), n);
            crc = crc32_ieee(crc, in.data(), n);
            sink(in.data(), n);
            done += n;
            produced = done;
            report(progress, stage, done_before + done, total);
        }
    } else if (e.method == 8) {
        z_stream z;
        std::memset(&z, 0, sizeof z);
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
            throw Error("zlib inflateInit2 failed");
        struct Guard {
            z_stream *z;
            ~Guard() { inflateEnd(z); }
        } guard{&z};
        std::vector<unsigned char> out(kChunk);
        std::uint64_t consumed = 0;
        int rc = Z_OK;
        while (rc != Z_STREAM_END) {
            // Once every input byte is handed over, inflate is still called
            // (with no input) until it ends the stream: it may hold output
            // that did not fit into the previous output chunk.
            if (z.avail_in == 0 && consumed < e.compressed_size) {
                std::size_t n = std::size_t(std::min<std::uint64_t>(kChunk, e.compressed_size - consumed));
                file_.read_at(off + consumed, in.data(), n);
                consumed += n;
                z.next_in = in.data();
                z.avail_in = uInt(n);
                report(progress, stage, done_before + consumed, total);
            }
            z.next_out = out.data();
            z.avail_out = uInt(out.size());
            rc = inflate(&z, Z_NO_FLUSH);
            const bool input_done = z.avail_in == 0 && consumed >= e.compressed_size;
            if (rc == Z_BUF_ERROR && input_done)   // no progress possible: needs more input
                throw Error(what + ": truncated deflate stream");
            if (rc != Z_OK && rc != Z_STREAM_END)
                throw Error(what + ": inflate failed (" + std::to_string(rc) + ")");
            std::size_t n = out.size() - z.avail_out;
            if (n) {
                produced += n;
                if (produced > e.size)
                    throw Error(what + ": more data than the declared size");
                crc = crc32_ieee(crc, out.data(), n);
                sink(out.data(), n);
            }
            // Output space left over with all input consumed and no stream
            // end: inflate holds nothing more, the stream is cut short.
            if (rc == Z_OK && input_done && z.avail_out != 0)
                throw Error(what + ": truncated deflate stream");
        }
    } else {
        throw Error(what + ": unsupported compression method " + std::to_string(e.method));
    }
    if (produced != e.size)
        throw Error(what + ": size mismatch (" + std::to_string(produced) + " of " +
                    std::to_string(e.size) + ")");
    if (crc != e.crc32)
        throw Error(what + ": CRC-32 mismatch");
}

std::string Reader::read(const Entry &e, std::uint64_t max_size) const
{
    if (e.size > max_size)
        throw Error(e.name + " is too large to read into memory");
    std::string s;
    s.reserve(std::size_t(e.size));
    extract(e, [&](const unsigned char *d, std::size_t n) { s.append(reinterpret_cast<const char *>(d), n); });
    return s;
}

} // namespace van::images::zip
