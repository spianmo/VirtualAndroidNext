// SPDX-License-Identifier: GPL-2.0-or-later
//
// An APK's baseline profile as the dex metadata of its install
// (apk_profile.h).
#include "apk_profile.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>

namespace van::runtime::android::profile {

namespace {

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p)
{
    return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
}
uint64_t le64(const uint8_t* p) { return uint64_t{le32(p)} | uint64_t{le32(p + 4)} << 32; }

void put8(std::string& s, uint8_t v) { s.push_back(static_cast<char>(v)); }
void put16(std::string& s, uint16_t v)
{
    put8(s, static_cast<uint8_t>(v));
    put8(s, static_cast<uint8_t>(v >> 8));
}
void put32(std::string& s, uint32_t v)
{
    put16(s, static_cast<uint16_t>(v));
    put16(s, static_cast<uint16_t>(v >> 16));
}

bool fail(const std::string& reason, std::string* why)
{
    if (why) *why = reason;
    return false;
}

// A bounded reader of bytes in memory
class Cursor {
public:
    explicit Cursor(std::string_view s) : s_(s) {}
    size_t left() const { return s_.size() - at_; }
    size_t at() const { return at_; }
    bool u8(uint8_t* v)
    {
        if (left() < 1) return false;
        *v = static_cast<uint8_t>(s_[at_++]);
        return true;
    }
    bool u16(uint16_t* v)
    {
        if (left() < 2) return false;
        *v = le16(reinterpret_cast<const uint8_t*>(s_.data() + at_));
        at_ += 2;
        return true;
    }
    bool u32(uint32_t* v)
    {
        if (left() < 4) return false;
        *v = le32(reinterpret_cast<const uint8_t*>(s_.data() + at_));
        at_ += 4;
        return true;
    }
    bool bytes(size_t n, std::string_view* out)
    {
        if (left() < n) return false;
        *out = s_.substr(at_, n);
        at_ += n;
        return true;
    }

private:
    std::string_view s_;
    size_t at_ = 0;
};

// zlib's format (RFC 1950), as ART's profiles have it
std::string deflate_zlib(std::string_view data)
{
    uLongf len = compressBound(static_cast<uLong>(data.size()));
    std::string out(len, '\0');
    const int rc = compress2(reinterpret_cast<Bytef*>(out.data()), &len, reinterpret_cast<const Bytef*>(data.data()),
                             static_cast<uLong>(data.size()), Z_BEST_COMPRESSION);
    if (rc != Z_OK) return {};
    out.resize(len);
    return out;
}

bool inflate_zlib(std::string_view in, size_t size, std::string* out)
{
    out->assign(size, '\0');
    uLongf len = static_cast<uLongf>(size);
    const int rc = uncompress(reinterpret_cast<Bytef*>(out->data()), &len, reinterpret_cast<const Bytef*>(in.data()),
                              static_cast<uLong>(in.size()));
    return rc == Z_OK && len == size;
}

constexpr size_t kMaxProfileBytes = 64u << 20;  // a profile's body, inflated
constexpr uint32_t kMaxMethodIds = 1u << 16;     // method indexes are 16 bits in both versions
constexpr uint8_t kMissingTypes = 6;              // an inline cache's encodings without classes
constexpr uint8_t kMegamorphic = 7;

}  // namespace

// ---- zip ----

uint32_t crc32(std::string_view data)
{
    uLong c = ::crc32(0L, Z_NULL, 0);
    size_t at = 0;
    while (at < data.size()) {
        const size_t n = std::min<size_t>(data.size() - at, 1u << 30);
        c = ::crc32(c, reinterpret_cast<const Bytef*>(data.data() + at), static_cast<uInt>(n));
        at += n;
    }
    return static_cast<uint32_t>(c);
}

bool zip_directory(const Reader& read, uint64_t file_size, std::vector<ZipEntry>* out, std::string* why)
{
    out->clear();
    if (file_size < 22) return fail("not a zip archive", why);
    // the end of central directory record, within the last 64 KiB + 22
    const uint64_t tail = std::min<uint64_t>(file_size, 65557);
    std::string end(tail, '\0');
    if (!read(file_size - tail, end.data(), end.size())) return fail("cannot read the archive", why);
    const auto* e = reinterpret_cast<const uint8_t*>(end.data());
    size_t eocd = SIZE_MAX;
    for (size_t at = end.size() - 22 + 1; at-- > 0;) {
        if (le32(e + at) == 0x06054b50) {
            eocd = at;
            break;
        }
    }
    if (eocd == SIZE_MAX) return fail("not a zip archive", why);
    uint64_t count = le16(e + eocd + 10);
    uint64_t dir_size = le32(e + eocd + 12);
    uint64_t dir_offset = le32(e + eocd + 16);
    if ((count == 0xffff || dir_size == 0xffffffff || dir_offset == 0xffffffff) && eocd >= 20 &&
        le32(e + eocd - 20) == 0x07064b50) {
        // ZIP64: the locator names the 64-bit record
        const uint64_t at = le64(e + eocd - 12);
        uint8_t rec[56];
        if (file_size < sizeof(rec) || at > file_size - sizeof(rec) || !read(at, rec, sizeof(rec)) ||
            le32(rec) != 0x06064b50)
            return fail("a damaged ZIP64 record", why);
        count = le64(rec + 32);
        dir_size = le64(rec + 40);
        dir_offset = le64(rec + 48);
    }
    if (dir_offset > file_size || dir_size > file_size - dir_offset || dir_size > (256u << 20))
        return fail("the central directory points outside the archive", why);
    std::string dir(dir_size, '\0');
    if (!read(dir_offset, dir.data(), dir.size())) return fail("cannot read the central directory", why);
    const auto* d = reinterpret_cast<const uint8_t*>(dir.data());
    size_t at = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (at + 46 > dir.size() || le32(d + at) != 0x02014b50) return fail("a damaged central directory", why);
        ZipEntry z;
        z.method = le16(d + at + 10);
        z.crc = le32(d + at + 16);
        z.compressed = le32(d + at + 20);
        z.size = le32(d + at + 24);
        const size_t name_len = le16(d + at + 28), extra_len = le16(d + at + 30), comment_len = le16(d + at + 32);
        z.header = le32(d + at + 42);
        if (at + 46 + name_len + extra_len + comment_len > dir.size()) return fail("a damaged central directory", why);
        z.name.assign(dir.data() + at + 46, name_len);
        // the ZIP64 extra field: the values whose 32-bit fields are all ones, in order
        size_t x = at + 46 + name_len;
        const size_t x_end = x + extra_len;
        while (x + 4 <= x_end) {
            const uint16_t tag = le16(d + x), len = le16(d + x + 2);
            if (x + 4 + len > x_end) break;
            if (tag == 1) {
                size_t v = x + 4;
                const size_t v_end = v + len;
                auto take = [&](uint64_t* field) {
                    if (*field != 0xffffffff) return;
                    if (v + 8 <= v_end) {
                        *field = le64(d + v);
                        v += 8;
                    }
                };
                take(&z.size);
                take(&z.compressed);
                take(&z.header);
            }
            x += 4 + len;
        }
        if (z.header > file_size) return fail("an entry points outside the archive", why);
        out->push_back(std::move(z));
        at += 46 + name_len + extra_len + comment_len;
    }
    return true;
}

bool zip_read(const Reader& read, uint64_t file_size, const ZipEntry& entry, size_t limit, std::string* out,
              std::string* why)
{
    out->clear();
    uint8_t h[30];
    if (entry.header > file_size || file_size - entry.header < sizeof(h) || !read(entry.header, h, sizeof(h)) ||
        le32(h) != 0x04034b50)
        return fail("a damaged entry " + entry.name, why);
    const uint64_t data = entry.header + 30 + le16(h + 26) + le16(h + 28);
    if (data > file_size || entry.compressed > file_size - data) return fail("a damaged entry " + entry.name, why);
    const size_t want = static_cast<size_t>(std::min<uint64_t>(entry.size, limit));
    if (entry.method == 0) {
        out->assign(want, '\0');
        if (want && !read(data, out->data(), want)) return fail("cannot read " + entry.name, why);
        return true;
    }
    if (entry.method != 8) return fail(entry.name + " is compressed with method " + std::to_string(entry.method), why);
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK) return fail("zlib", why);
    out->assign(want, '\0');
    std::string chunk(64u << 10, '\0');
    uint64_t in_at = 0;
    size_t got = 0;
    while (got < want) {
        if (z.avail_in == 0) {
            if (in_at >= entry.compressed) break;
            const size_t n = static_cast<size_t>(std::min<uint64_t>(chunk.size(), entry.compressed - in_at));
            if (!read(data + in_at, chunk.data(), n)) {
                inflateEnd(&z);
                return fail("cannot read " + entry.name, why);
            }
            in_at += n;
            z.next_in = reinterpret_cast<Bytef*>(chunk.data());
            z.avail_in = static_cast<uInt>(n);
        }
        z.next_out = reinterpret_cast<Bytef*>(out->data() + got);
        z.avail_out = static_cast<uInt>(std::min<size_t>(want - got, 1u << 30));
        const int rc = inflate(&z, Z_NO_FLUSH);
        got = static_cast<size_t>(z.total_out);
        // Z_BUF_ERROR: no progress without more input (read next) or room
        if (rc == Z_STREAM_END || (rc != Z_OK && rc != Z_BUF_ERROR)) break;
    }
    inflateEnd(&z);
    if (got != want) return fail("a damaged entry " + entry.name, why);
    return true;
}

std::string zip_one(std::string_view name, std::string_view data)
{
    const uint32_t crc = crc32(data);
    const auto size = static_cast<uint32_t>(data.size());
    const auto name_len = static_cast<uint16_t>(name.size());
    std::string z;
    // the local header (stored, no data descriptor; DOS time 0, date 1980-01-01)
    put32(z, 0x04034b50);
    put16(z, 10);  // version needed: stored
    put16(z, 0);   // flags
    put16(z, 0);   // method
    put16(z, 0);
    put16(z, 0x21);
    put32(z, crc);
    put32(z, size);
    put32(z, size);
    put16(z, name_len);
    put16(z, 0);
    z.append(name);
    z.append(data);
    const auto dir_at = static_cast<uint32_t>(z.size());
    put32(z, 0x02014b50);
    put16(z, 0x031e);  // made by: Unix, 3.0
    put16(z, 10);
    put16(z, 0);
    put16(z, 0);
    put16(z, 0);
    put16(z, 0x21);
    put32(z, crc);
    put32(z, size);
    put32(z, size);
    put16(z, name_len);
    put16(z, 0);  // extra
    put16(z, 0);  // comment
    put16(z, 0);  // disk
    put16(z, 0);  // internal attributes
    put32(z, 0100644u << 16);  // external: a regular file, 0644
    put32(z, 0);               // the local header's offset
    z.append(name);
    const auto dir_size = static_cast<uint32_t>(z.size() - dir_at);
    put32(z, 0x06054b50);
    put16(z, 0);
    put16(z, 0);
    put16(z, 1);
    put16(z, 1);
    put32(z, dir_size);
    put32(z, dir_at);
    put16(z, 0);
    return z;
}

// ---- profiles ----

int version_for_api(int api)
{
    if (api >= 31) return kVersionS;
    if (api >= 28) return kVersionP;
    return 0;
}

bool parse(std::string_view bytes, Profile* out, std::string* why)
{
    out->dexes.clear();
    if (bytes.size() < 8 || bytes.substr(0, 4) != std::string_view("pro\0", 4)) return fail("not an ART profile", why);
    const std::string_view version = bytes.substr(4, 4);
    if (version != std::string_view("010\0", 4)) {
        const std::string v(version.substr(0, version.find('\0')));
        return fail("profile version " + v + " (the APK's baseline profile is 010)", why);
    }
    Cursor head(bytes.substr(8));
    uint8_t count = 0;
    uint32_t inflated = 0, compressed = 0;
    std::string_view zipped;
    if (!head.u8(&count) || !head.u32(&inflated) || !head.u32(&compressed) || !head.bytes(compressed, &zipped))
        return fail("a truncated profile", why);
    if (head.left() != 0) return fail("data after the profile's end", why);
    if (inflated > kMaxProfileBytes) return fail("a profile over 64 MiB", why);
    std::string body;
    if (!inflate_zlib(zipped, inflated, &body)) return fail("the profile's data does not inflate", why);
    Cursor c(body);
    struct Line {
        uint16_t classes = 0;
        uint32_t hot_bytes = 0;
    };
    std::vector<Line> lines(count);
    out->dexes.resize(count);
    for (unsigned i = 0; i < count; i++) {
        DexProfile& d = out->dexes[i];
        uint16_t key_size = 0;
        std::string_view key;
        if (!c.u16(&key_size) || !c.u16(&lines[i].classes) || !c.u32(&lines[i].hot_bytes) || !c.u32(&d.checksum) ||
            !c.u32(&d.method_ids) || !c.bytes(key_size, &key))
            return fail("a truncated profile header", why);
        if (d.method_ids > kMaxMethodIds) return fail("a dex file with more than 65536 methods", why);
        d.key.assign(key);
        d.flags.assign(d.method_ids, 0);
    }
    for (unsigned i = 0; i < count; i++) {
        DexProfile& d = out->dexes[i];
        // the hot methods, each with its inline caches (dropped: their
        // classes are not carried over, as ProfileInstaller drops them)
        if (lines[i].hot_bytes > c.left()) return fail("a truncated method region", why);
        const size_t end = c.at() + lines[i].hot_bytes;
        uint32_t last = 0;
        bool first = true;
        while (c.at() < end) {
            uint16_t diff = 0, caches = 0;
            if (!c.u16(&diff) || !c.u16(&caches)) return fail("a truncated method", why);
            if (!first && diff == 0) return fail("a method listed twice", why);
            const uint32_t index = last + diff;
            if (index >= d.method_ids) return fail("a method index past its dex file's", why);
            d.flags[index] |= kHot;
            last = index;
            first = false;
            for (unsigned k = 0; k < caches; k++) {
                uint16_t pc = 0;
                uint8_t map = 0;
                if (!c.u16(&pc) || !c.u8(&map)) return fail("a truncated inline cache", why);
                if (map == kMissingTypes || map == kMegamorphic) continue;
                for (unsigned m = 0; m < map; m++) {
                    uint8_t dex = 0, classes = 0;
                    std::string_view skipped;
                    if (!c.u8(&dex) || !c.u8(&classes) || !c.bytes(size_t{classes} * 2, &skipped))
                        return fail("a truncated inline cache", why);
                }
            }
        }
        if (c.at() != end) return fail("a method region of the wrong size", why);
        uint32_t type = 0;
        for (unsigned k = 0; k < lines[i].classes; k++) {
            uint16_t diff = 0;
            if (!c.u16(&diff)) return fail("a truncated class list", why);
            if (k && diff == 0) return fail("a class listed twice", why);
            type += diff;
            if (type > 0xffff) return fail("a class index over 16 bits", why);
            d.classes.push_back(static_cast<uint16_t>(type));
        }
        // the startup methods' bits, then the post-startup ones'
        std::string_view bitmap;
        if (!c.bytes((size_t{d.method_ids} * 2 + 7) / 8, &bitmap)) return fail("a truncated method bitmap", why);
        const auto* b = reinterpret_cast<const uint8_t*>(bitmap.data());
        auto bit = [b](size_t n) { return (b[n / 8] >> (n % 8)) & 1u; };
        for (uint32_t m = 0; m < d.method_ids; m++) {
            if (bit(m)) d.flags[m] |= kStartup;
            if (bit(size_t{d.method_ids} + m)) d.flags[m] |= kPostStartup;
        }
    }
    if (c.left() != 0) return fail("data after the profile's dex files", why);
    return true;
}

namespace {

// The hot methods: (index diff, no inline caches) each
std::string hot_methods(const DexProfile& d)
{
    std::string s;
    uint32_t last = 0;
    for (uint32_t m = 0; m < d.flags.size(); m++) {
        if (!(d.flags[m] & kHot)) continue;
        put16(s, static_cast<uint16_t>(m - last));
        put16(s, 0);
        last = m;
    }
    return s;
}

void put_classes(std::string& s, const DexProfile& d)
{
    uint16_t last = 0;
    for (uint16_t t : d.classes) {
        put16(s, static_cast<uint16_t>(t - last));
        last = t;
    }
}

// The bitmaps of the flags in `flags` (startup first), each method_ids bits,
// back to back, the last byte's spare bits clear
std::string bitmaps(const DexProfile& d, uint8_t flags)
{
    const size_t n = d.flags.size();
    const size_t planes = ((flags & kStartup) ? 1u : 0u) + ((flags & kPostStartup) ? 1u : 0u);
    std::string s((n * planes + 7) / 8, '\0');
    size_t plane = 0;
    for (uint8_t f : {kStartup, kPostStartup}) {
        if (!(flags & f)) continue;
        for (size_t m = 0; m < n; m++) {
            if (!(d.flags[m] & f)) continue;
            const size_t at = plane * n + m;
            s[at / 8] = static_cast<char>(static_cast<uint8_t>(s[at / 8]) | (1u << (at % 8)));
        }
        plane++;
    }
    return s;
}

std::string write_p(const Profile& p)
{
    std::string body;
    std::vector<std::string> hot(p.dexes.size());
    for (size_t i = 0; i < p.dexes.size(); i++) {
        const DexProfile& d = p.dexes[i];
        hot[i] = hot_methods(d);
        put16(body, static_cast<uint16_t>(d.key.size()));
        put16(body, static_cast<uint16_t>(d.classes.size()));
        put32(body, static_cast<uint32_t>(hot[i].size()));
        put32(body, d.checksum);
        put32(body, d.method_ids);
        body.append(d.key);
    }
    for (size_t i = 0; i < p.dexes.size(); i++) {
        body.append(hot[i]);
        put_classes(body, p.dexes[i]);
        body.append(bitmaps(p.dexes[i], kStartup | kPostStartup));
    }
    const std::string zipped = deflate_zlib(body);
    std::string out("pro\0" "010\0", 8);
    put8(out, static_cast<uint8_t>(p.dexes.size()));
    put32(out, static_cast<uint32_t>(body.size()));
    put32(out, static_cast<uint32_t>(zipped.size()));
    out.append(zipped);
    return out;
}

std::string write_s(const Profile& p)
{
    // the dex files (uncompressed), the classes and the methods (zlib)
    std::string dex_files, classes, methods;
    put16(dex_files, static_cast<uint16_t>(p.dexes.size()));
    for (size_t i = 0; i < p.dexes.size(); i++) {
        const DexProfile& d = p.dexes[i];
        put32(dex_files, d.checksum);
        put32(dex_files, d.type_ids);
        put32(dex_files, d.method_ids);
        put16(dex_files, static_cast<uint16_t>(d.key.size()));
        dex_files.append(d.key);
        if (!d.classes.empty()) {
            put16(classes, static_cast<uint16_t>(i));
            put16(classes, static_cast<uint16_t>(d.classes.size()));
            put_classes(classes, d);
        }
        uint8_t used = 0;
        for (uint8_t f : d.flags) used |= f;
        if (!used) continue;
        const uint8_t planes = used & (kStartup | kPostStartup);
        const std::string bits = bitmaps(d, planes);
        const std::string hot = hot_methods(d);
        put16(methods, static_cast<uint16_t>(i));
        put32(methods, static_cast<uint32_t>(2 + bits.size() + hot.size()));
        put16(methods, used);
        methods.append(bits);
        methods.append(hot);
    }
    struct Section {
        uint32_t type;
        std::string data;
        uint32_t inflated;
    };
    std::vector<Section> sections;
    sections.push_back({0, dex_files, 0});
    if (!classes.empty()) sections.push_back({2, deflate_zlib(classes), static_cast<uint32_t>(classes.size())});
    if (!methods.empty()) sections.push_back({3, deflate_zlib(methods), static_cast<uint32_t>(methods.size())});
    std::string out("pro\0" "015\0", 8);
    put32(out, static_cast<uint32_t>(sections.size()));
    auto offset = static_cast<uint32_t>(12 + 16 * sections.size());
    for (const Section& s : sections) {
        put32(out, s.type);
        put32(out, offset);
        put32(out, static_cast<uint32_t>(s.data.size()));
        put32(out, s.inflated);
        offset += static_cast<uint32_t>(s.data.size());
    }
    for (const Section& s : sections) out.append(s.data);
    return out;
}

// "classes.dex" and "classesN.dex" (N from 2) at the archive's root
bool dex_entry(const std::string& name)
{
    if (name == "classes.dex") return true;
    if (name.size() < 12 || name.rfind("classes", 0) != 0 || name.compare(name.size() - 4, 4, ".dex") != 0)
        return false;
    const std::string n = name.substr(7, name.size() - 11);
    return !n.empty() && n[0] != '0' && std::all_of(n.begin(), n.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
}

}  // namespace

std::string write(const Profile& profile, int version)
{
    return version == kVersionS ? write_s(profile) : write_p(profile);
}

DexMetadata make_dm(const Reader& read, uint64_t size, int api)
{
    DexMetadata r;
    r.version = version_for_api(api);
    if (!r.version) {
        r.reason = "API " + std::to_string(api) + " installs no dex metadata";
        return r;
    }
    std::vector<ZipEntry> entries;
    std::string why;
    if (!zip_directory(read, size, &entries, &why)) {
        r.reason = "the APK cannot be read: " + why;
        return r;
    }
    const auto baseline =
        std::find_if(entries.begin(), entries.end(), [](const ZipEntry& e) { return e.name == kBaselineEntry; });
    if (baseline == entries.end()) {
        r.reason = "no baseline profile";
        return r;
    }
    if (baseline->size > (16u << 20)) {
        r.reason = "its baseline profile is over 16 MiB";
        return r;
    }
    std::string bytes;
    Profile in;
    if (!zip_read(read, size, *baseline, SIZE_MAX, &bytes, &why) || !parse(bytes, &in, &why)) {
        r.reason = "its baseline profile cannot be read: " + why;
        return r;
    }
    // the APK's dex files: the entry's CRC-32, the header's type and method ids
    struct Dex {
        std::string name;
        uint32_t checksum, type_ids, method_ids;
        bool used = false;
    };
    std::vector<Dex> dexes;
    for (const ZipEntry& e : entries) {
        if (!dex_entry(e.name)) continue;
        std::string h;
        if (!zip_read(read, size, e, 0x70, &h, &why) || h.size() < 0x70 || h.compare(0, 4, "dex\n") != 0) continue;
        const auto* p = reinterpret_cast<const uint8_t*>(h.data());
        dexes.push_back({e.name, e.crc, le32(p + 0x40), le32(p + 0x58)});
    }
    Profile out;
    for (DexProfile& d : in.dexes) {
        unsigned used = 0;
        for (uint8_t f : d.flags) used |= f;
        if (!used && d.classes.empty()) continue;
        // matched as ART's profman matches a profile's dex files: by checksum and method ids
        const auto dex = std::find_if(dexes.begin(), dexes.end(), [&](const Dex& x) {
            return !x.used && x.checksum == d.checksum && x.method_ids == d.method_ids;
        });
        if (dex == dexes.end()) continue;
        if (dex->type_ids > 0x10000 ||
            (!d.classes.empty() && d.classes.back() >= dex->type_ids)) {
            r.reason = "its baseline profile names classes " + dex->name + " does not have";
            return r;
        }
        dex->used = true;
        d.type_ids = dex->type_ids;
        d.key = dex->name == "classes.dex" ? "base.apk" : "base.apk!" + dex->name;
        out.dexes.push_back(std::move(d));
    }
    if (out.dexes.empty()) {
        r.reason = "its baseline profile matches none of its dex files";
        return r;
    }
    // ART's order: the APK's dex files in theirs
    std::sort(out.dexes.begin(), out.dexes.end(), [&](const DexProfile& a, const DexProfile& b) {
        auto at = [&](const DexProfile& d) {
            return std::find_if(dexes.begin(), dexes.end(), [&](const Dex& x) { return x.checksum == d.checksum; }) -
                   dexes.begin();
        };
        return at(a) < at(b);
    });
    for (const DexProfile& d : out.dexes) {
        r.dexes++;
        r.classes += static_cast<unsigned>(d.classes.size());
        for (uint8_t f : d.flags) {
            if (f & kHot) r.hot++;
            if (f & kStartup) r.startup++;
            if (f & kPostStartup) r.post_startup++;
        }
    }
    r.dm = zip_one(kDmEntry, write(out, r.version));
    return r;
}

}  // namespace van::runtime::android::profile
