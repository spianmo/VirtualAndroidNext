// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-apk-profile: an APK's baseline profile as the .dm of its install
// (android/apk_profile.h), without a guest. Zip archives: zlib's CRC-32 of
// the check string, a one-entry archive's records byte for byte (APPNOTE's
// local header, central header and end record), read back, deflated and
// stored entries read whole and as a prefix, a ZIP64 directory, damaged
// archives refused. ART's profile 010 (androidx ProfileTranscoder's layout,
// written out here by hand): hot methods with inline caches (classes,
// missing types, megamorphic), classes, the startup and post-startup
// bitmaps; refusals (another version, a method past its dex file's ids, a
// method twice, a truncated or trailing body). Written back as 010 (the
// same body) and as 015 (AOSP profile_compilation_info.cc's layout, read
// here by hand: the header, the section table with absolute offsets, the
// dex files section uncompressed, classes and methods deflated, a
// method's flags with only the bitmap planes it uses). The .dm of a
// synthetic APK: the profile matched to classes.dex and classes2.dex by
// CRC-32 and method ids, their type ids from the dex headers, the keys
// base.apk and base.apk!classes2.dex, 010 for API 28-30, 015 from 31, none
// before 28; none without a profile, for one that matches no dex file,
// one naming a class past the dex file's types, a damaged one; a profile
// dex file that matches none of the APK's left out.
#include <zlib.h>

#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "apk_profile.h"
#include "check.h"

namespace pr = van::runtime::android::profile;

namespace {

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
uint16_t get16(const std::string& s, size_t at)
{
    return static_cast<uint16_t>(static_cast<uint8_t>(s[at]) | static_cast<uint8_t>(s[at + 1]) << 8);
}
uint32_t get32(const std::string& s, size_t at) { return get16(s, at) | uint32_t{get16(s, at + 2)} << 16; }

std::string zlib_deflate(const std::string& in)
{
    uLongf len = compressBound(static_cast<uLong>(in.size()));
    std::string out(len, '\0');
    compress2(reinterpret_cast<Bytef*>(out.data()), &len, reinterpret_cast<const Bytef*>(in.data()),
              static_cast<uLong>(in.size()), 6);
    out.resize(len);
    return out;
}

std::string zlib_inflate(const std::string& in, size_t size)
{
    std::string out(size, '\0');
    uLongf len = static_cast<uLongf>(size);
    if (uncompress(reinterpret_cast<Bytef*>(out.data()), &len, reinterpret_cast<const Bytef*>(in.data()),
                   static_cast<uLong>(in.size())) != Z_OK)
        return "<bad>";
    out.resize(len);
    return out;
}

// Raw deflate (a zip entry's method 8)
std::string raw_deflate(const std::string& in)
{
    z_stream z{};
    deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
    std::string out(deflateBound(&z, static_cast<uLong>(in.size())), '\0');
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

// A zip archive of the given entries (stored or deflated), written here by
// hand after PKWARE's APPNOTE
struct In {
    std::string name, data;
    bool deflated = false;
};
std::string make_zip(const std::vector<In>& entries)
{
    std::string z, dir;
    for (const In& e : entries) {
        const std::string body = e.deflated ? raw_deflate(e.data) : e.data;
        const uint32_t crc = pr::crc32(e.data);
        const auto at = static_cast<uint32_t>(z.size());
        put32(z, 0x04034b50);
        put16(z, 20);
        put16(z, 0);
        put16(z, e.deflated ? 8 : 0);
        put32(z, 0);
        put32(z, crc);
        put32(z, static_cast<uint32_t>(body.size()));
        put32(z, static_cast<uint32_t>(e.data.size()));
        put16(z, static_cast<uint16_t>(e.name.size()));
        put16(z, 3);  // an extra field of 3 bytes (an alignment's padding)
        z += e.name;
        z += std::string(3, '\0');
        z += body;
        put32(dir, 0x02014b50);
        put16(dir, 20);
        put16(dir, 20);
        put16(dir, 0);
        put16(dir, e.deflated ? 8 : 0);
        put32(dir, 0);
        put32(dir, crc);
        put32(dir, static_cast<uint32_t>(body.size()));
        put32(dir, static_cast<uint32_t>(e.data.size()));
        put16(dir, static_cast<uint16_t>(e.name.size()));
        put16(dir, 0);
        put16(dir, 0);
        put16(dir, 0);
        put16(dir, 0);
        put32(dir, 0);
        put32(dir, at);
        dir += e.name;
    }
    const auto dir_at = static_cast<uint32_t>(z.size());
    z += dir;
    put32(z, 0x06054b50);
    put16(z, 0);
    put16(z, 0);
    put16(z, static_cast<uint16_t>(entries.size()));
    put16(z, static_cast<uint16_t>(entries.size()));
    put32(z, static_cast<uint32_t>(dir.size()));
    put32(z, dir_at);
    put16(z, 0);
    return z;
}

pr::Reader reader(const std::string& file)
{
    return [&file](uint64_t offset, void* buf, size_t len) {
        if (offset > file.size() || len > file.size() - offset) return false;
        std::memcpy(buf, file.data() + offset, len);
        return true;
    };
}

// A dex file's first 0x70 bytes with its type and method ids (and filler
// code after them)
std::string dex(uint32_t type_ids, uint32_t method_ids, size_t filler = 4096)
{
    std::string d("dex\n039\0", 8);
    d.resize(0x70, '\0');
    for (int i = 0; i < 4; i++) {
        d[0x40 + i] = static_cast<char>((type_ids >> (8 * i)) & 0xff);
        d[0x58 + i] = static_cast<char>((method_ids >> (8 * i)) & 0xff);
    }
    for (size_t i = 0; i < filler; i++) d.push_back(static_cast<char>((i * 7) & 0xff));
    return d;
}

// ---- ART's profile 010, written out by hand ----

struct PDex {
    std::string key;
    uint32_t checksum, methods;
    std::vector<uint16_t> hot;  // method indexes, ascending
    std::string caches;         // each hot method's inline cache bytes (count + entries), by index
    std::map<uint16_t, std::string> cache;
    std::vector<uint16_t> classes;
    std::vector<uint16_t> startup, post;
};

std::string p_body(const std::vector<PDex>& dexes)
{
    std::string body;
    std::vector<std::string> regions;
    for (const PDex& d : dexes) {
        std::string r;
        uint16_t last = 0;
        for (uint16_t m : d.hot) {
            put16(r, static_cast<uint16_t>(m - last));
            last = m;
            const auto c = d.cache.find(m);
            if (c == d.cache.end()) {
                put16(r, 0);
            } else {
                r += c->second;
            }
        }
        regions.push_back(r);
        put16(body, static_cast<uint16_t>(d.key.size()));
        put16(body, static_cast<uint16_t>(d.classes.size()));
        put32(body, static_cast<uint32_t>(r.size()));
        put32(body, d.checksum);
        put32(body, d.methods);
        body += d.key;
    }
    for (size_t i = 0; i < dexes.size(); i++) {
        const PDex& d = dexes[i];
        body += regions[i];
        uint16_t last = 0;
        for (uint16_t t : d.classes) {
            put16(body, static_cast<uint16_t>(t - last));
            last = t;
        }
        std::string bits((d.methods * 2 + 7) / 8, '\0');
        for (uint16_t m : d.startup) bits[m / 8] = static_cast<char>(bits[m / 8] | (1 << (m % 8)));
        for (uint16_t m : d.post) {
            const size_t at = d.methods + m;
            bits[at / 8] = static_cast<char>(bits[at / 8] | (1 << (at % 8)));
        }
        body += bits;
    }
    return body;
}

std::string p_file(const std::string& body, const char* version = "010", size_t dexes = 1)
{
    const std::string z = zlib_deflate(body);
    std::string f("pro\0", 4);
    f.append(version, 3);
    f.push_back('\0');
    put8(f, static_cast<uint8_t>(dexes));
    put32(f, static_cast<uint32_t>(body.size()));
    put32(f, static_cast<uint32_t>(z.size()));
    return f + z;
}

PDex sample(const std::string& key, uint32_t checksum, uint32_t methods)
{
    PDex d{key, checksum, methods, {}, {}, {}, {}, {}, {}};
    d.hot = {3, 4, 40};
    d.classes = {1, 2, 9};
    d.startup = {3, 4, 5};
    d.post = {4, 40};
    return d;
}

}  // namespace

TEST(crc_and_one_entry_zip)
{
    CHECK(pr::crc32("123456789") == 0xCBF43926u);
    const std::string data = "profile bytes";
    const std::string z = pr::zip_one("primary.prof", data);
    // the local header (30 bytes, the name, the data), the central header
    // (46 bytes, the name), the end record (22 bytes)
    REQUIRE(z.size() == 30 + 12 + data.size() + 46 + 12 + 22);
    CHECK(get32(z, 0) == 0x04034b50);
    CHECK(get16(z, 8) == 0);  // stored
    CHECK(get32(z, 14) == pr::crc32(data));
    CHECK(get32(z, 18) == data.size() && get32(z, 22) == data.size());
    CHECK(get16(z, 26) == 12 && get16(z, 28) == 0);
    CHECK(z.compare(30, 12, "primary.prof") == 0);
    CHECK(z.compare(42, data.size(), data) == 0);
    const size_t c = 42 + data.size();
    CHECK(get32(z, c) == 0x02014b50);
    CHECK(get16(z, c + 10) == 0);
    CHECK(get32(z, c + 16) == pr::crc32(data));
    CHECK(get32(z, c + 42) == 0);  // the local header's offset
    const size_t e = c + 46 + 12;
    CHECK(get32(z, e) == 0x06054b50);
    CHECK(get16(z, e + 8) == 1 && get16(z, e + 10) == 1);
    CHECK(get32(z, e + 12) == 46 + 12 && get32(z, e + 16) == c);

    std::vector<pr::ZipEntry> entries;
    std::string why, out;
    REQUIRE(pr::zip_directory(reader(z), z.size(), &entries, &why));
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].name == "primary.prof" && entries[0].method == 0 && entries[0].size == data.size());
    REQUIRE(pr::zip_read(reader(z), z.size(), entries[0], SIZE_MAX, &out, &why));
    CHECK(out == data);
}

TEST(zip_entries_stored_and_deflated)
{
    std::string big;
    for (int i = 0; i < 300000; i++) big += static_cast<char>("abcdefgh"[i % 8] + (i / 4096) % 3);
    const std::string z = make_zip({{"a.txt", "hello", false}, {"big.bin", big, true}, {"empty", "", true}});
    std::vector<pr::ZipEntry> entries;
    std::string why, out;
    REQUIRE(pr::zip_directory(reader(z), z.size(), &entries, &why));
    REQUIRE(entries.size() == 3);
    REQUIRE(pr::zip_read(reader(z), z.size(), entries[0], SIZE_MAX, &out, &why));
    CHECK(out == "hello");
    REQUIRE(pr::zip_read(reader(z), z.size(), entries[1], SIZE_MAX, &out, &why));
    CHECK(out == big);
    // a prefix of a deflated entry (a dex file's header)
    REQUIRE(pr::zip_read(reader(z), z.size(), entries[1], 0x70, &out, &why));
    CHECK(out == big.substr(0, 0x70));
    REQUIRE(pr::zip_read(reader(z), z.size(), entries[2], SIZE_MAX, &out, &why));
    CHECK(out.empty());
    // damaged: no end record, a directory outside the file, a cut entry
    CHECK(!pr::zip_directory(reader(z), 21, &entries, &why));
    std::string bad = z;
    bad.resize(bad.size() - 22);
    CHECK(!pr::zip_directory(reader(bad), bad.size(), &entries, &why) && why == "not a zip archive");
    bad = z;
    bad[bad.size() - 6] = '\x7f';  // the directory's offset
    CHECK(!pr::zip_directory(reader(bad), bad.size(), &entries, &why));
    REQUIRE(pr::zip_directory(reader(z), z.size(), &entries, &why));
    bad = z.substr(0, 200);
    CHECK(!pr::zip_read(reader(bad), bad.size(), entries[1], SIZE_MAX, &out, &why));
    pr::ZipEntry other = entries[0];
    other.method = 12;
    CHECK(!pr::zip_read(reader(z), z.size(), other, SIZE_MAX, &out, &why) && why.find("method 12") != std::string::npos);
}

TEST(zip64_directory)
{
    // one stored entry whose central header has all-ones sizes and offset
    // and a ZIP64 extra field with the three, then the ZIP64 end record,
    // its locator and an end record with all-ones fields
    const std::string data = "zip64 data";
    std::string z;
    put32(z, 0x04034b50);
    put16(z, 45);
    put16(z, 0);
    put16(z, 0);
    put32(z, 0);
    put32(z, pr::crc32(data));
    put32(z, static_cast<uint32_t>(data.size()));
    put32(z, static_cast<uint32_t>(data.size()));
    put16(z, 1);
    put16(z, 0);
    z += "x" + data;
    const auto dir_at = static_cast<uint32_t>(z.size());
    std::string dir;
    put32(dir, 0x02014b50);
    put16(dir, 45);
    put16(dir, 45);
    put16(dir, 0);
    put16(dir, 0);
    put32(dir, 0);
    put32(dir, pr::crc32(data));
    put32(dir, 0xffffffff);
    put32(dir, 0xffffffff);
    put16(dir, 1);
    put16(dir, 28);
    put16(dir, 0);
    put16(dir, 0);
    put16(dir, 0);
    put32(dir, 0);
    put32(dir, 0xffffffff);
    dir += "x";
    put16(dir, 1);
    put16(dir, 24);
    for (uint64_t v : {uint64_t{data.size()}, uint64_t{data.size()}, uint64_t{0}}) {
        put32(dir, static_cast<uint32_t>(v));
        put32(dir, 0);
    }
    z += dir;
    const auto rec_at = static_cast<uint32_t>(z.size());
    put32(z, 0x06064b50);
    put32(z, 44);
    put32(z, 0);
    put16(z, 45);
    put16(z, 45);
    put32(z, 0);
    put32(z, 0);
    for (uint64_t v : {uint64_t{1}, uint64_t{1}, uint64_t{dir.size()}, uint64_t{dir_at}}) {
        put32(z, static_cast<uint32_t>(v));
        put32(z, 0);
    }
    put32(z, 0x07064b50);
    put32(z, 0);
    put32(z, rec_at);
    put32(z, 0);
    put32(z, 1);
    put32(z, 0x06054b50);
    put16(z, 0);
    put16(z, 0);
    put16(z, 0xffff);
    put16(z, 0xffff);
    put32(z, 0xffffffff);
    put32(z, 0xffffffff);
    put16(z, 0);
    std::vector<pr::ZipEntry> entries;
    std::string why, out;
    REQUIRE(pr::zip_directory(reader(z), z.size(), &entries, &why));
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].size == data.size() && entries[0].compressed == data.size() && entries[0].header == 0);
    REQUIRE(pr::zip_read(reader(z), z.size(), entries[0], SIZE_MAX, &out, &why));
    CHECK(out == data);
}

TEST(profile_010_read)
{
    PDex a = sample("classes.dex", 0x11223344, 50);
    // method 4: two inline caches: one with classes of two dex files, one
    // with missing types; method 40: a megamorphic one
    std::string c4;
    put16(c4, 2);
    put16(c4, 7);   // dex pc
    put8(c4, 2);    // two dex files
    put8(c4, 0);    // profile index
    put8(c4, 2);    // two classes
    put16(c4, 1);
    put16(c4, 3);
    put8(c4, 1);
    put8(c4, 1);
    put16(c4, 5);
    put16(c4, 9);
    put8(c4, 6);  // missing types
    a.cache[4] = c4;
    std::string c40;
    put16(c40, 1);
    put16(c40, 2);
    put8(c40, 7);  // megamorphic
    a.cache[40] = c40;
    PDex b = sample("classes2.dex", 0x55667788, 9);
    b.hot = {0, 8};
    b.classes = {};
    b.startup = {};
    b.post = {0};
    pr::Profile p;
    std::string why;
    REQUIRE(pr::parse(p_file(p_body({a, b}), "010", 2), &p, &why));
    REQUIRE(p.dexes.size() == 2);
    const pr::DexProfile& d = p.dexes[0];
    CHECK(d.key == "classes.dex" && d.checksum == 0x11223344 && d.method_ids == 50 && d.type_ids == 0);
    CHECK((d.classes == std::vector<uint16_t>{1, 2, 9}));
    REQUIRE(d.flags.size() == 50);
    CHECK(d.flags[3] == (pr::kHot | pr::kStartup));
    CHECK(d.flags[4] == (pr::kHot | pr::kStartup | pr::kPostStartup));
    CHECK(d.flags[5] == pr::kStartup);
    CHECK(d.flags[40] == (pr::kHot | pr::kPostStartup));
    CHECK(d.flags[0] == 0 && d.flags[49] == 0);
    CHECK(p.dexes[1].flags[0] == (pr::kHot | pr::kPostStartup) && p.dexes[1].flags[8] == pr::kHot);

    // refusals
    CHECK(!pr::parse(p_file(p_body({a}), "015"), &p, &why) && why.find("version 015") != std::string::npos);
    CHECK(!pr::parse("pro", &p, &why));
    CHECK(!pr::parse(std::string("prx\0" "010\0", 8), &p, &why));
    PDex past = sample("classes.dex", 1, 40);  // method 40 is past 40 ids
    CHECK(!pr::parse(p_file(p_body({past})), &p, &why) && why.find("past") != std::string::npos);
    PDex twice = sample("classes.dex", 1, 50);
    twice.hot = {3, 3};
    CHECK(!pr::parse(p_file(p_body({twice})), &p, &why) && why.find("twice") != std::string::npos);
    PDex many = sample("classes.dex", 1, 70000);
    CHECK(!pr::parse(p_file(p_body({many})), &p, &why));
    std::string trailing = p_file(p_body({a}));
    trailing += "x";
    CHECK(!pr::parse(trailing, &p, &why));
    // a body one byte short: its bitmap is cut
    std::string body = p_body({sample("classes.dex", 1, 50)});
    body.pop_back();
    CHECK(!pr::parse(p_file(body), &p, &why));
}

TEST(profile_010_written_back)
{
    PDex a = sample("base.apk", 0xabcdef01, 50);
    PDex b = sample("base.apk!classes2.dex", 0x01020304, 41);
    pr::Profile p;
    std::string why;
    REQUIRE(pr::parse(p_file(p_body({a, b}), "010", 2), &p, &why));
    const std::string w = pr::write(p, pr::kVersionP);
    REQUIRE(w.size() > 17);
    CHECK(w.compare(0, 8, std::string("pro\0" "010\0", 8)) == 0);
    CHECK(static_cast<uint8_t>(w[8]) == 2);
    const uint32_t inflated = get32(w, 9), compressed = get32(w, 13);
    REQUIRE(17 + compressed == w.size());
    // the same body as written by hand (inline caches gone: none here)
    CHECK(zlib_inflate(w.substr(17), inflated) == p_body({a, b}));
    pr::Profile again;
    REQUIRE(pr::parse(w, &again, &why));
    REQUIRE(again.dexes.size() == 2);
    CHECK(again.dexes[0].flags == p.dexes[0].flags && again.dexes[1].classes == p.dexes[1].classes);
}

TEST(profile_015_written)
{
    PDex a = sample("classes.dex", 0xabcdef01, 50);
    PDex b = sample("classes2.dex", 0x01020304, 20);
    b.hot = {};
    b.post = {};
    b.startup = {7};  // startup only: one bitmap plane, no hot methods
    PDex c = sample("classes3.dex", 0x0a0b0c0d, 12);
    c.hot = {};
    c.post = {};
    c.startup = {};
    c.classes = {4};  // classes only
    pr::Profile p;
    std::string why;
    REQUIRE(pr::parse(p_file(p_body({a, b, c}), "010", 3), &p, &why));
    p.dexes[0].type_ids = 30;
    p.dexes[0].key = "base.apk";
    p.dexes[1].type_ids = 10;
    p.dexes[1].key = "base.apk!classes2.dex";
    p.dexes[2].type_ids = 5;
    p.dexes[2].key = "base.apk!classes3.dex";
    const std::string w = pr::write(p, pr::kVersionS);
    // header: magic, version, the number of sections; the section table
    CHECK(w.compare(0, 8, std::string("pro\0" "015\0", 8)) == 0);
    REQUIRE(get32(w, 8) == 3);
    struct Sec {
        uint32_t type, offset, size, inflated;
    };
    std::vector<Sec> s;
    for (size_t i = 0; i < 3; i++)
        s.push_back({get32(w, 12 + 16 * i), get32(w, 16 + 16 * i), get32(w, 20 + 16 * i), get32(w, 24 + 16 * i)});
    CHECK(s[0].type == 0 && s[1].type == 2 && s[2].type == 3);
    CHECK(s[0].offset == 12 + 16 * 3 && s[0].inflated == 0);
    CHECK(s[1].offset == s[0].offset + s[0].size && s[2].offset == s[1].offset + s[1].size);
    CHECK(s[2].offset + s[2].size == w.size());
    // the dex files: their number, then checksum, type ids, method ids, the key
    std::string dexes;
    put16(dexes, 3);
    for (const auto& [ck, t, m, k] : {std::tuple<uint32_t, uint32_t, uint32_t, std::string>{0xabcdef01, 30, 50, "base.apk"},
                                      {0x01020304, 10, 20, "base.apk!classes2.dex"},
                                      {0x0a0b0c0d, 5, 12, "base.apk!classes3.dex"}}) {
        put32(dexes, ck);
        put32(dexes, t);
        put32(dexes, m);
        put16(dexes, static_cast<uint16_t>(k.size()));
        dexes += k;
    }
    CHECK(w.substr(s[0].offset, s[0].size) == dexes);
    // the classes: (profile index, count, type index diffs) of the dex files with classes
    std::string classes;
    put16(classes, 0);
    put16(classes, 3);
    put16(classes, 1);
    put16(classes, 1);
    put16(classes, 7);
    put16(classes, 1);
    put16(classes, 3);
    put16(classes, 1);
    put16(classes, 1);
    put16(classes, 7);
    put16(classes, 2);
    put16(classes, 1);
    put16(classes, 4);
    CHECK(zlib_inflate(w.substr(s[1].offset, s[1].size), s[1].inflated) == classes);
    // the methods: (profile index, the following size, the flags used, the
    // bitmap planes of startup then post-startup, the hot methods' (index
    // diff, no inline caches)) of the dex files with methods
    std::string methods;
    put16(methods, 0);
    std::string bits(13, '\0');  // 100 bits: 50 startup, 50 post-startup
    for (int m : {3, 4, 5}) bits[m / 8] = static_cast<char>(bits[m / 8] | (1 << (m % 8)));
    for (int m : {4, 40}) bits[(50 + m) / 8] = static_cast<char>(bits[(50 + m) / 8] | (1 << ((50 + m) % 8)));
    put32(methods, static_cast<uint32_t>(2 + bits.size() + 12));
    put16(methods, pr::kHot | pr::kStartup | pr::kPostStartup);
    methods += bits;
    for (uint16_t d : {3, 1, 36}) {
        put16(methods, d);
        put16(methods, 0);
    }
    put16(methods, 1);
    put32(methods, 2 + 3);  // flags and one plane of 20 bits
    put16(methods, pr::kStartup);
    put8(methods, 0x80);  // method 7
    put8(methods, 0);
    put8(methods, 0);
    CHECK(zlib_inflate(w.substr(s[2].offset, s[2].size), s[2].inflated) == methods);
}

namespace {

// A synthetic APK: classes.dex (deflated) and classes2.dex (stored) with
// their headers' ids, the profile, and other entries
std::string apk(const std::string& prof, uint32_t* crc1, uint32_t* crc2, bool with_profile = true)
{
    const std::string d1 = dex(30, 50), d2 = dex(10, 41, 100);
    *crc1 = pr::crc32(d1);
    *crc2 = pr::crc32(d2);
    std::vector<In> e = {{"AndroidManifest.xml", "manifest", true}, {"classes.dex", d1, true},
                         {"classes2.dex", d2, false}, {"res/raw/classes3.dex", dex(1, 1), false}};
    if (with_profile) e.push_back({pr::kBaselineEntry, prof, false});
    e.push_back({"assets/dexopt/baseline.profm", "metadata", false});
    return make_zip(e);
}

pr::DexMetadata dm_of(const std::string& file, int api) { return pr::make_dm(reader(file), file.size(), api); }

// The .dm's one entry
std::string primary(const std::string& dm)
{
    std::vector<pr::ZipEntry> entries;
    std::string why, out;
    if (!pr::zip_directory(reader(dm), dm.size(), &entries, &why) || entries.size() != 1 ||
        entries[0].name != "primary.prof" || !pr::zip_read(reader(dm), dm.size(), entries[0], SIZE_MAX, &out, &why))
        return "<bad dm>";
    return out;
}

}  // namespace

TEST(dm_of_an_apk)
{
    uint32_t c1 = 0, c2 = 0;
    apk("", &c1, &c2);
    // the profile lists classes2.dex first and with AGP's keys
    PDex b = sample("classes2.dex", c2, 41);
    PDex a = sample("classes.dex", c1, 50);
    const std::string prof = p_file(p_body({b, a}), "010", 2);
    const std::string file = apk(prof, &c1, &c2);

    const pr::DexMetadata s = dm_of(file, 37);
    REQUIRE(!s.dm.empty());
    CHECK(s.version == 15 && s.dexes == 2 && s.classes == 6 && s.hot == 6 && s.startup == 6 && s.post_startup == 4);
    const std::string w = primary(s.dm);
    REQUIRE(w.size() > 60);
    CHECK(w.compare(0, 8, std::string("pro\0" "015\0", 8)) == 0);
    // the dex files section: the APK's order, ART's keys, the headers' type ids
    const uint32_t off = get32(w, 16);
    CHECK(get16(w, off) == 2);
    CHECK(get32(w, off + 2) == c1 && get32(w, off + 6) == 30 && get32(w, off + 10) == 50);
    CHECK(get16(w, off + 14) == 8 && w.compare(off + 16, 8, "base.apk") == 0);
    const size_t second = off + 16 + 8;
    CHECK(get32(w, second) == c2 && get32(w, second + 4) == 10 && get32(w, second + 8) == 41);
    CHECK(get16(w, second + 12) == 21 && w.compare(second + 14, 21, "base.apk!classes2.dex") == 0);

    // API 28-30: version 010 with the same keys
    for (int api : {28, 30}) {
        const pr::DexMetadata p = dm_of(file, api);
        REQUIRE(!p.dm.empty());
        CHECK(p.version == 10);
        pr::Profile back;
        std::string why;
        REQUIRE(pr::parse(primary(p.dm), &back, &why));
        REQUIRE(back.dexes.size() == 2);
        CHECK(back.dexes[0].key == "base.apk" && back.dexes[1].key == "base.apk!classes2.dex");
        CHECK(back.dexes[0].checksum == c1 && back.dexes[1].checksum == c2);
    }
    CHECK(dm_of(file, 31).version == 15);
    const pr::DexMetadata old = dm_of(file, 27);
    CHECK(old.dm.empty() && old.reason.find("API 27") != std::string::npos);
}

TEST(dm_refusals)
{
    uint32_t c1 = 0, c2 = 0;
    apk("", &c1, &c2);
    auto with = [&](const std::vector<PDex>& dexes) {
        return dm_of(apk(p_file(p_body(dexes), "010", dexes.size()), &c1, &c2), 37);
    };
    // no profile
    pr::DexMetadata r = dm_of(apk("", &c1, &c2, false), 37);
    CHECK(r.dm.empty() && r.reason == "no baseline profile");
    // a profile of other code: another checksum, other method ids
    r = with({sample("classes.dex", c1 ^ 1, 50)});
    CHECK(r.dm.empty() && r.reason.find("matches none") != std::string::npos);
    r = with({sample("classes.dex", c1, 51)});
    CHECK(r.dm.empty() && r.reason.find("matches none") != std::string::npos);
    // one dex file of the profile matches: the other one is left out
    r = with({sample("classes.dex", c1, 50), sample("classes9.dex", 0x99, 60)});
    CHECK(!r.dm.empty() && r.dexes == 1);
    // a class past the dex file's 30 types
    PDex wide = sample("classes.dex", c1, 50);
    wide.classes = {1, 30};
    r = with({wide});
    CHECK(r.dm.empty() && r.reason.find("classes.dex does not have") != std::string::npos);
    // nothing in it
    PDex empty = sample("classes.dex", c1, 50);
    empty.hot = {};
    empty.startup = {};
    empty.post = {};
    empty.classes = {};
    r = with({empty});
    CHECK(r.dm.empty() && r.reason.find("matches none") != std::string::npos);
    // damaged, another version
    r = dm_of(apk("pro\0" "010\0garbage", &c1, &c2), 37);
    CHECK(r.dm.empty() && r.reason.find("cannot be read") != std::string::npos);
    r = dm_of(apk(p_file(p_body({sample("classes.dex", c1, 50)}), "015"), &c1, &c2), 37);
    CHECK(r.dm.empty() && r.reason.find("version 015") != std::string::npos);
    // not an APK
    const std::string text = "not a zip at all, just text that is long enough";
    r = pr::make_dm(reader(text), text.size(), 37);
    CHECK(r.dm.empty() && r.reason.find("cannot be read") != std::string::npos);
}
