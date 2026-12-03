// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native-code packs, format 2: build and read back (hot parts together, the
// branches between a unit's parts linked again), every refusal of the
// writer and the reader, the header comparison, the certificate field, the C
// API, and (on arm64 Darwin) a signed pack loaded with dlopen, read where
// dyld put it and its code run across the parts.
#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>

#include "check.h"
#include "macho.h"
#include "native.h"
#include "sign.h"
#include "van/pack.h"

using namespace van::pack;

namespace {

// A synthetic unit's storage, linked as one piece (the cold part right after
// the hot part, as van_codegen makes it; the reader and writer run no code)
struct TestUnit {
    std::vector<std::uint32_t> code, cold;
    std::vector<std::int32_t> entries = std::vector<std::int32_t>(native::PAGE_WORDS, 0);
    std::vector<std::uint32_t> links, exits;   // pairs
    std::vector<std::uint32_t> relocs;
    std::uint32_t nics = 0;
    std::uint64_t index = 0;
    std::array<std::uint8_t, 16> digest{};

    native::Unit view() const
    {
        native::Unit u;
        u.index = index;
        u.digest = digest;
        u.code = reinterpret_cast<const std::uint8_t *>(code.data());
        u.code_size = std::uint32_t(code.size() * 4);
        u.nlinks = std::uint32_t(links.size() / 2);
        u.nics = nics;
        u.nexits = std::uint32_t(exits.size() / 2);
        u.entries = reinterpret_cast<const std::uint8_t *>(entries.data());
        u.links = links.empty() ? nullptr : reinterpret_cast<const std::uint8_t *>(links.data());
        u.exits = exits.empty() ? nullptr : reinterpret_cast<const std::uint8_t *>(exits.data());
        u.cold = cold.empty() ? nullptr : reinterpret_cast<const std::uint8_t *>(cold.data());
        u.cold_size = std::uint32_t(cold.size() * 4);
        u.nrelocs = std::uint32_t(relocs.size());
        u.relocs = relocs.empty() ? nullptr : reinterpret_cast<const std::uint8_t *>(relocs.data());
        u.cold_delta = std::int64_t(u.code_size);
        return u;
    }
};

// B (or BL) from word `from` to word `to`, counted from the hot part's start
std::uint32_t branch(std::int64_t from, std::int64_t to, bool link = false)
{
    return (link ? 0x94000000u : 0x14000000u) | (std::uint32_t(to - from) & 0x3ffffffu);
}

TestUnit make_unit(std::uint64_t seed, std::size_t words)
{
    std::mt19937_64 rng(seed);
    TestUnit t;
    t.index = rng();
    for (auto &d : t.digest)
        d = std::uint8_t(rng());
    t.code.resize(words);
    for (auto &w : t.code)
        w = 0xd503201f;   // NOP
    t.code.back() = 0xd65f03c0;   // RET
    // a cold part of half as many words: a B from the hot part to its third
    // word and a BL from its last word back to the hot part's second
    t.cold.assign(words / 2 + 3, 0xd503201f);
    const std::int64_t nh = std::int64_t(words);
    t.code[words - 2] = branch(nh - 2, nh + 2);
    t.cold.back() = branch(nh + std::int64_t(t.cold.size()) - 1, 1, true);
    t.relocs = {std::uint32_t(words - 2), std::uint32_t(words + t.cold.size() - 1)};
    for (std::size_t i = 0; i < 8; i++)
        t.entries[rng() % native::PAGE_WORDS] = std::int32_t(1 + rng() % (words - 1));
    t.entries[rng() % native::PAGE_WORDS] = std::int32_t(words + 1);   // a cold entry
    t.exits = {0x1000, native::EXIT_BLOCK, 0x40, native::EXIT_STEP, std::uint32_t(-8), native::EXIT_BLOCK};
    t.links = {0x1000, 0, std::uint32_t(-8), 2};
    t.nics = 3;
    return t;
}

native::Info make_info()
{
    native::Info i;
    i.unit_abi = 1;
    i.map = 0;
    i.map_hash = 0xada92d78cd646462ull;
    i.profile_hash = 0x90d284147276adacull;
    i.hwcap = 0x32bfff;
    i.midr = 0xf0010;
    i.ctr = 0x8444c004;
    i.dczid = 4;
    i.created = 1798000000;
    i.sequence = 3;
    i.generator = "codegen 1 test";
    i.fingerprint = "Test/test_image/test:17/TEST.1/1:userdebug/test-keys";
    return i;
}

Bytes build_pack(const std::vector<TestUnit> &units, macho::Platform platform = macho::Platform::macOS,
                 const native::Info &info = make_info())
{
    std::vector<native::Unit> views;
    for (const TestUnit &t : units)
        views.push_back(t.view());
    Bytes out;
    std::string error;
    CHECK_OK(native::build(platform, "@rpath/pack-0003.dylib", info, views, out, error), error);
    return out;
}

// a's words where b's would be with b's cold part placed where a's is: the
// relocations' displacements and the cold entries moved by the distance
bool same_unit(const native::Unit &a, const TestUnit &t)
{
    const native::Unit b = t.view();
    if (a.index != b.index || a.digest != b.digest || a.code_size != b.code_size || a.cold_size != b.cold_size ||
        a.nlinks != b.nlinks || a.nics != b.nics || a.nexits != b.nexits || a.nrelocs != b.nrelocs ||
        std::memcmp(a.relocs, b.relocs, 4 * a.nrelocs) != 0 ||
        (a.nlinks && std::memcmp(a.links, b.links, 8 * a.nlinks) != 0) ||
        (a.nexits && std::memcmp(a.exits, b.exits, 8 * a.nexits) != 0))
        return false;
    const std::int64_t moved = (a.cold_delta - b.cold_delta) / 4;
    for (std::size_t i = 0; i < native::PAGE_WORDS; i++) {
        const std::int32_t e = t.entries[i];
        const std::int64_t want = e && std::uint32_t(e) >= t.code.size() ? e + moved : e;
        if (std::int32_t(get_le32(a.entries + 4 * i)) != want)
            return false;
    }
    const std::uint32_t nh = b.code_size / 4;
    for (std::uint32_t k = 0; k < nh + b.cold_size / 4; k++) {
        const bool rel = std::find(t.relocs.begin(), t.relocs.end(), k) != t.relocs.end();
        std::uint32_t want = k < nh ? t.code[k] : t.cold[k - nh];
        if (rel)
            want = (want & 0xfc000000u) | ((want + std::uint32_t(k < nh ? moved : -moved)) & 0x3ffffffu);
        const std::uint32_t got = k < nh ? get_le32(a.code + 4 * k) : get_le32(a.cold + 4 * (k - nh));
        if (got != want)
            return false;
    }
    return true;
}

std::vector<TestUnit> three_units()
{
    return {make_unit(1, 64), make_unit(2, 300), make_unit(3, 17)};
}

// the header's offset in a pack file
std::uint64_t header_at(const Bytes &file)
{
    macho::Image img;
    std::string error;
    CHECK_OK(macho::parse(file, img, error), error);
    const auto at = macho::lookup_export(file, img, native::EXPORT);
    CHECK(at.has_value());
    return *at;
}

void expect_refused(const Bytes &file, const char *what)
{
    native::Info info;
    std::string error;
    if (native::read_file(file, info, nullptr, error))
        pt::fail(__FILE__, __LINE__, std::string("a pack with ") + what + " was read");
    CHECK(!error.empty());
}

} // namespace

TEST(native, build_and_read)
{
    const auto units = three_units();
    for (auto platform : {macho::Platform::iOS, macho::Platform::macOS}) {
        const Bytes file = build_pack(units, platform);
        native::Info info;
        std::vector<native::Unit> read;
        std::string error;
        CHECK_OK(native::read_file(file, info, &read, error), error);
        const native::Info want = make_info();
        CHECK_EQ(info.format, native::FORMAT);
        CHECK_EQ(info.units, 3u);
        CHECK_EQ(info.unit_abi, want.unit_abi);
        CHECK_EQ(info.map_hash, want.map_hash);
        CHECK_EQ(info.profile_hash, want.profile_hash);
        CHECK_EQ(info.hwcap, want.hwcap);
        CHECK_EQ(info.ctr, want.ctr);
        CHECK_EQ(info.dczid, want.dczid);
        CHECK_EQ(info.created, want.created);
        CHECK_EQ(info.sequence, want.sequence);
        CHECK_EQ(info.generator, want.generator);
        CHECK_EQ(info.fingerprint, want.fingerprint);
        CHECK(info.certificate == want.certificate);
        CHECK_EQ(info.code_bytes, std::uint64_t(4 * (64 + 300 + 17 + 35 + 153 + 11)));
        CHECK_EQ(read.size(), std::size_t(3));
        CHECK(native::compare(info, want) == native::Mismatch::None);
        // sorted by index and digest; each unit's bytes as given; code 16-byte aligned in __text
        macho::Image img;
        CHECK_OK(macho::parse(file, img, error), error);
        CHECK_EQ(img.platform, std::uint32_t(platform));
        for (std::size_t k = 0; k < read.size(); k++) {
            if (k)
                CHECK(read[k - 1].index < read[k].index);
            bool found = false;
            for (const TestUnit &t : units)
                found = found || same_unit(read[k], t);
            CHECK(found);
            CHECK_EQ((read[k].code - file.data()) % 16, 0);
            CHECK_EQ((read[k].cold - file.data()) % 16, 0);
            // every hot part before every cold part, in the order given
            for (const native::Unit &o : read)
                CHECK(read[k].code < o.cold);
        }
        for (std::size_t k = 0; k + 1 < read.size(); k++)
            for (std::size_t j = 0; j < read.size(); j++)
                if (read[j].index == units[0].index && read[k].index == units[1].index)
                    CHECK(read[j].code < read[k].code && read[j].cold < read[k].cold);
        // no guest byte, no fixup: the dylib imports nothing
        CHECK(img.dylibs.size() <= 1);
    }
}

TEST(native, signed_pack_reads)
{
    Bytes file = build_pack(three_units());
    sign::Options o;
    o.identifier = "pack-0003";
    std::string error;
    CHECK_OK(sign::sign_macho(file, o, nullptr, error), error);
    native::Info info;
    std::vector<native::Unit> read;
    CHECK_OK(native::read_file(file, info, &read, error), error);
    CHECK_EQ(read.size(), std::size_t(3));
}

TEST(native, build_refuses)
{
    native::Info info = make_info();
    std::string error;
    Bytes out;
    CHECK(!native::build(macho::Platform::iOS, "x", info, {}, out, error));

    const auto refused = [&](TestUnit t, const char *what) {
        std::vector<native::Unit> v = {t.view()};
        std::string why;
        Bytes o;
        if (native::build(macho::Platform::iOS, "x", make_info(), v, o, why))
            pt::fail(__FILE__, __LINE__, std::string("built a unit with ") + what);
    };
    TestUnit t = make_unit(5, 32);
    {
        TestUnit u = t;
        u.entries[7] = 32 + 19;   // past the cold part's 19 words after the hot part's 32
        refused(u, "an entry outside its code");
        u.entries[7] = -1;
        refused(u, "an entry before its code");
        u.entries[7] = 32 + 18;   // the cold part's last word
        std::vector<native::Unit> v = {u.view()};
        std::string why;
        Bytes o;
        CHECK_OK(native::build(macho::Platform::iOS, "x", make_info(), v, o, why), why);
    }
    {
        TestUnit u = t;
        u.relocs[0] = 3;   // a NOP
        refused(u, "a relocation of no branch");
        u.relocs = {30, 30};
        refused(u, "relocations not increasing");
        u.relocs = {30, 32 + 19};
        refused(u, "a relocation past the code");
    }
    {
        TestUnit u = t;
        u.code[5] = branch(5, 9);   // inside the hot part
        u.relocs = {5, 30, 50};
        refused(u, "a relocation to its own part");
    }
    {
        TestUnit u = t;
        u.cold.push_back(0);
        u.cold.resize(native::MAX_CODE / 4 + 1, 0xd503201f);
        refused(u, "cold code over 256 KiB");
    }
    {
        TestUnit u = t;
        std::fill(u.entries.begin(), u.entries.end(), 0);
        refused(u, "no entry");
    }
    {
        TestUnit u = t;
        u.links[1] = 1;   // exit 1 is a STEP exit
        refused(u, "a link to a STEP exit");
    }
    {
        // link 0's exit made a STEP exit with the link's target: only the
        // mode rule refuses it
        TestUnit u = t;
        u.exits[1] = native::EXIT_STEP;
        refused(u, "a link to an exit of mode STEP with its target");
    }
    {
        TestUnit u = t;
        u.links[0] = 0x2000;   // its exit's target is 0x1000
        refused(u, "a link whose target differs from its exit's");
    }
    {
        TestUnit u = t;
        u.links[1] = 3;
        refused(u, "a link to a missing exit");
    }
    {
        TestUnit u = t;
        u.exits[1] = 2;
        refused(u, "an exit of an unknown mode");
    }
    {
        TestUnit u = t;
        u.exits[2] = 0x42;
        refused(u, "an unaligned exit target");
    }
    {
        TestUnit u = t;
        u.nics = native::MAX_SLOTS + 1;
        refused(u, "too many inline caches");
    }
    {
        TestUnit u = t;
        u.code.resize(native::MAX_CODE / 4 + 1, 0xd503201f);
        refused(u, "code over 256 KiB");
    }
    {
        // two units with one index and digest
        std::vector<native::Unit> v = {t.view(), t.view()};
        CHECK(!native::build(macho::Platform::iOS, "x", info, v, out, error));
    }
    {
        native::Info bad = info;
        bad.generator = std::string(64, 'g');
        std::vector<native::Unit> v = {t.view()};
        CHECK(!native::build(macho::Platform::iOS, "x", bad, v, out, error));
        bad = info;
        bad.fingerprint = "tab\tinside";
        CHECK(!native::build(macho::Platform::iOS, "x", bad, v, out, error));
    }
}

TEST(native, read_refuses)
{
    const Bytes good = build_pack(three_units());
    const std::uint64_t h = header_at(good);
    const auto patched = [&](std::size_t at, std::uint64_t value, int bytes) {
        Bytes f = good;
        for (int i = 0; i < bytes; i++)
            f[at + i] = std::uint8_t(value >> (8 * i));
        return f;
    };
    const std::uint64_t records = h + native::HEADER_SIZE;
    const std::uint64_t code = get_le64(good.data() + h + native::H_CODE);
    const std::uint64_t code_size = get_le64(good.data() + h + native::H_CODE_SIZE);
    const std::uint64_t tables = get_le64(good.data() + h + native::H_TABLES);
    const std::uint64_t tables_size = get_le64(good.data() + h + native::H_TABLES_SIZE);
    const std::uint64_t image = get_le64(good.data() + h + native::H_IMAGE_SIZE);

    expect_refused(patched(h, 0, 1), "another magic");
    expect_refused(patched(h + native::H_FORMAT, 1, 4), "format 1");
    expect_refused(patched(h + native::H_FORMAT, 3, 4), "format 3");
    expect_refused(patched(h + native::H_HEADER_SIZE, 256, 4), "another header size");
    expect_refused(patched(h + native::H_FLAGS, 1, 4), "flags");
    expect_refused(patched(h + native::H_HEADER_OFFSET, h + 16, 8), "a header offset of another place");
    expect_refused(patched(h + native::H_IMAGE_SIZE, image + 0x4000, 8), "an image longer than __TEXT");
    expect_refused(patched(h + native::H_UNITS, 0, 4), "no units");
    expect_refused(patched(h + native::H_UNITS, 1000, 4), "more records than fit");
    expect_refused(patched(h + native::H_RECORDS, records + 64, 8), "records elsewhere");
    expect_refused(patched(h + native::H_CODE, code + 4, 8), "an unaligned code area");
    expect_refused(patched(h + native::H_CODE_SIZE, image, 8), "a code area past the image");
    expect_refused(patched(h + native::H_TABLES_SIZE, tables_size + image, 8), "tables past the image");
    expect_refused(patched(h + native::H_GENERATOR + 63, 'x', 1), "a byte after the generator's NUL");
    {
        Bytes f = good;
        std::memset(f.data() + h + native::H_GENERATOR, 'g', native::GENERATOR_SIZE);
        expect_refused(f, "an unterminated generator");
    }
    {
        Bytes f = good;
        std::memset(f.data() + h + native::H_FINGERPRINT, 'f', native::FINGERPRINT_SIZE);
        expect_refused(f, "an unterminated fingerprint");
    }
    expect_refused(patched(h + native::H_FINGERPRINT, 0x07, 1), "a control character in the fingerprint");
    // records
    const std::size_t r0 = records, r1 = records + native::RECORD_SIZE;
    expect_refused(patched(r0 + native::R_CODE, code + code_size, 8), "a unit's code past the code area");
    expect_refused(patched(r0 + native::R_CODE, code + 2, 8), "a unit's code not at a word");
    expect_refused(patched(r0 + native::R_CODE_SIZE, 0, 4), "an empty unit");
    expect_refused(patched(r0 + native::R_CODE_SIZE, 6, 4), "a unit of half a word");
    expect_refused(patched(r0 + native::R_ENTRIES, tables + tables_size - 8, 8), "entries past the tables");
    expect_refused(patched(r0 + native::R_ENTRIES, code, 8), "entries in the code");
    expect_refused(patched(r0 + native::R_TABLES, tables + tables_size, 8), "links past the tables");
    expect_refused(patched(r0 + native::R_NLINKS, native::MAX_SLOTS + 1, 4), "too many links");
    expect_refused(patched(r0 + native::R_NICS, native::MAX_SLOTS + 1, 4), "too many inline caches");
    expect_refused(patched(r0 + native::R_NEXITS, 0, 4), "links without exits");
    expect_refused(patched(r0 + native::R_COLD, code + code_size, 8), "a unit's cold code past the code area");
    expect_refused(patched(r0 + native::R_COLD, 0, 8), "cold code of a size at no place");
    expect_refused(patched(r0 + native::R_COLD_SIZE, 0, 4), "cold code at a place of no size");
    expect_refused(patched(r0 + native::R_COLD_SIZE, 6, 4), "cold code of half a word");
    expect_refused(patched(r0 + native::R_NRELOCS, native::MAX_RELOCS + 1, 4), "too many relocations");
    expect_refused(patched(r0 + native::R_NRELOCS, 3, 4), "a relocation of another word");
    expect_refused(patched(r0 + native::R_RESERVED + 7, 1, 1), "a reserved byte");
    {
        // the first two records swapped: not sorted
        Bytes f = good;
        std::swap_ranges(f.begin() + long(r0), f.begin() + long(r1), f.begin() + long(r1));
        expect_refused(f, "unsorted records");
    }
    {
        // an entry beyond its unit's code
        Bytes f = good;
        const std::uint64_t e = get_le64(f.data() + r0 + native::R_ENTRIES);
        const std::uint32_t size = get_le32(f.data() + r0 + native::R_CODE_SIZE);
        set_le32(f.data() + e, size / 4);   // where the cold part would be as one piece, not in the pack
        expect_refused(f, "an entry beyond its code");
    }
    {
        // a link's exit changed to a STEP exit
        Bytes f = good;
        const std::uint64_t t = get_le64(f.data() + r0 + native::R_TABLES);
        set_le32(f.data() + t + 4, 1);
        expect_refused(f, "a link to a STEP exit");
    }
    {
        // the first link's exit (its target unchanged) made a STEP exit
        Bytes f = good;
        const std::uint64_t t = get_le64(f.data() + r0 + native::R_TABLES);
        const std::uint32_t nlinks = get_le32(f.data() + r0 + native::R_NLINKS);
        const std::uint32_t exit = get_le32(f.data() + t + 4);
        CHECK_EQ(get_le32(f.data() + t + 8 * nlinks + 8 * exit), get_le32(f.data() + t));
        set_le32(f.data() + t + 8 * nlinks + 8 * exit + 4, native::EXIT_STEP);
        expect_refused(f, "a link to an exit of mode STEP with its target");
    }
    // a cut file and another file
    expect_refused(Bytes(good.begin(), good.begin() + long(h) + 100), "a cut header");
    expect_refused(Bytes(64, 0), "no Mach-O");
    // the good one still reads
    native::Info info;
    std::string error;
    CHECK_OK(native::read_file(good, info, nullptr, error), error);
}

TEST(native, compare_order)
{
    const native::Info base = make_info();
    CHECK(native::compare(base, base) == native::Mismatch::None);
    native::Info x = base;
    x.format = 1;
    CHECK(native::compare(x, base) == native::Mismatch::Format);
    x = base;
    x.unit_abi = 2;
    x.fingerprint = "other";
    CHECK(native::compare(x, base) == native::Mismatch::UnitAbi);   // the first difference
    x = base;
    x.map = 1;
    CHECK(native::compare(x, base) == native::Mismatch::Map);
    x = base;
    x.map_hash ^= 1;
    CHECK(native::compare(x, base) == native::Mismatch::Map);
    for (std::uint64_t native::Info::*f : {&native::Info::profile_hash, &native::Info::hwcap, &native::Info::hwcap2,
                                           &native::Info::midr, &native::Info::ctr, &native::Info::dczid}) {
        x = base;
        x.*f ^= 2;
        CHECK(native::compare(x, base) == native::Mismatch::Profile);
    }
    x = base;
    x.fingerprint += "x";
    CHECK(native::compare(x, base) == native::Mismatch::Fingerprint);
    x = base;
    x.generator = "codegen 2";
    CHECK(native::compare(x, base) == native::Mismatch::Generator);
    x = base;
    x.certificate[31] = 1;
    CHECK(native::compare(x, base) == native::Mismatch::Certificate);
    // what does not count: the sequence, the time, the counts
    x = base;
    x.sequence = 99;
    x.created = 1;
    x.units = 7;
    CHECK(native::compare(x, base) == native::Mismatch::None);
    CHECK(std::string(native::mismatch_text(native::Mismatch::Certificate)) == "another signing certificate");
}

TEST(native, certificate_field)
{
    Bytes file = build_pack(three_units());
    std::array<std::uint8_t, 32> sha{};
    for (std::size_t i = 0; i < sha.size(); i++)
        sha[i] = std::uint8_t(0xa0 + i);
    std::string error;
    CHECK_OK(native::set_certificate(file, sha, error), error);
    native::Info info;
    CHECK_OK(native::read_file(file, info, nullptr, error), error);
    CHECK(info.certificate == sha);
    // signed afterwards, it still reads
    sign::Options o;
    o.identifier = "pack";
    CHECK_OK(sign::sign_macho(file, o, nullptr, error), error);
    CHECK_OK(native::read_file(file, info, nullptr, error), error);
    CHECK(info.certificate == sha);
    Bytes junk(100, 0);
    CHECK(!native::set_certificate(junk, sha, error));
}

TEST(native, header_alone)
{
    Bytes file = build_pack(three_units());
    sign::Options o;
    o.identifier = "pack";
    std::string error;
    CHECK_OK(sign::sign_macho(file, o, nullptr, error), error);
    std::uint64_t at = 0;
    CHECK_OK(native::header_offset(file.data(), 4096, at, error), error);
    CHECK_EQ(at, header_at(file));
    native::Info info;
    CHECK_OK(native::read_header(file.data() + at, at, file.size(), info, error), error);
    CHECK_EQ(info.units, 3u);
    CHECK(native::compare(info, make_info()) == native::Mismatch::None);
    // the head too short for the load commands, another file, a header elsewhere or damaged
    CHECK(!native::header_offset(file.data(), 64, at, error));
    const Bytes junk(4096, 0);
    CHECK(!native::header_offset(junk.data(), junk.size(), at, error));
    CHECK(!native::read_header(file.data() + at + 8, at + 8, file.size(), info, error));
    Bytes bad = file;
    bad[at + native::H_FORMAT] = 9;
    CHECK(!native::read_header(bad.data() + at, at, bad.size(), info, error));
    CHECK(!native::read_header(file.data() + at, at, at + 100, info, error));
    // the C API
    van_pack_native_info c;
    char err[128];
    std::uint64_t coff = 0;
    CHECK_EQ(van_pack_native_header_offset(file.data(), 4096, &coff, err, sizeof(err)), 0);
    CHECK_EQ(coff, at);
    CHECK_EQ(van_pack_native_read_header(file.data() + at, at, file.size(), &c, err, sizeof(err)), 0);
    CHECK_EQ(c.units, 3u);
    CHECK(van_pack_native_read_header(bad.data() + at, at, bad.size(), &c, err, sizeof(err)) != 0);
}

TEST(native, read_loaded_layout)
{
    // __TEXT starts the file at address 0, so a file's bytes are its image's
    // __TEXT as dyld maps it
    const Bytes file = build_pack(three_units());
    const std::uint64_t h = header_at(file);
    native::Info info;
    std::vector<native::Unit> units;
    std::string error;
    CHECK_OK(native::read_loaded(file.data(), file.data() + h, info, &units, error), error);
    CHECK_EQ(units.size(), std::size_t(3));
    CHECK(!native::read_loaded(file.data(), file.data() + h + 8, info, &units, error));
    CHECK(!native::read_loaded(file.data() + 8, file.data() + h, info, &units, error));
}

TEST(native, c_api)
{
    const auto units = three_units();
    std::vector<van_pack_unit> in(units.size());
    for (std::size_t k = 0; k < units.size(); k++) {
        const native::Unit u = units[k].view();
        van_pack_unit &c = in[k];
        std::memset(&c, 0, sizeof(c));
        c.index = u.index;
        std::memcpy(c.digest, u.digest.data(), 16);
        c.code = u.code;
        c.code_size = u.code_size;
        c.nlinks = u.nlinks;
        c.nics = u.nics;
        c.nexits = u.nexits;
        c.entries = units[k].entries.data();
        c.links = units[k].links.data();
        c.exits = units[k].exits.data();
        c.cold = u.cold;
        c.cold_size = u.cold_size;
        c.nrelocs = u.nrelocs;
        c.relocs = units[k].relocs.data();
        c.cold_delta = u.cold_delta;
    }
    van_pack_native_info info;
    std::memset(&info, 0, sizeof(info));
    info.format = VAN_PACK_FORMAT_VERSION;
    info.unit_abi = 1;
    info.map_hash = 7;
    info.profile_hash = 9;
    std::snprintf(info.generator, sizeof(info.generator), "gen");
    std::snprintf(info.fingerprint, sizeof(info.fingerprint), "fp");
    van_pack_bytes out{};
    char error[256] = {};
    CHECK_EQ(van_pack_native_build(VAN_PACK_PLATFORM_IOS, "@rpath/p.dylib", &info, in.data(), in.size(), &out, error,
                                   sizeof(error)),
             0);
    van_pack_native_info got;
    size_t count = 0;
    std::vector<van_pack_unit> back(8);
    CHECK_EQ(van_pack_native_read_file(out.data, out.size, &got, back.data(), back.size(), &count, error, sizeof(error)),
             0);
    CHECK_EQ(count, size_t(3));
    CHECK_EQ(got.units, 3u);
    CHECK_EQ(std::string(got.generator), std::string("gen"));
    CHECK_EQ(van_pack_native_compare(&got, &info), VAN_PACK_NATIVE_SAME);
    // the views point into the caller's bytes
    for (size_t k = 0; k < count; k++) {
        const auto *p = static_cast<const std::uint8_t *>(back[k].code);
        CHECK(p >= out.data && p < out.data + out.size);
        CHECK(reinterpret_cast<const std::uint8_t *>(back[k].entries) > out.data);
        CHECK_EQ(back[k].cold_delta, std::int64_t(static_cast<const std::uint8_t *>(back[k].cold) - p));
    }
    // a pack's units built again as they were read (a merge): the same units
    {
        van_pack_bytes again{};
        CHECK_EQ(van_pack_native_build(VAN_PACK_PLATFORM_IOS, "@rpath/q.dylib", &info, back.data(), count, &again,
                                       error, sizeof(error)),
                 0);
        native::Info ri;
        std::vector<native::Unit> rv;
        std::string why;
        CHECK_OK(native::read_file(Bytes(again.data, again.data + again.size), ri, &rv, why), why);
        CHECK_EQ(rv.size(), units.size());
        van_pack_bytes_free(&again);
    }
    std::uint8_t sha[32];
    std::memset(sha, 0x5a, sizeof(sha));
    CHECK_EQ(van_pack_native_set_certificate(&out, sha, error, sizeof(error)), 0);
    CHECK_EQ(van_pack_native_read_file(out.data, out.size, &got, nullptr, 0, &count, error, sizeof(error)), 0);
    CHECK_EQ(van_pack_native_compare(&got, &info), VAN_PACK_NATIVE_OTHER_CERTIFICATE);
    CHECK_EQ(std::string(van_pack_native_compare_text(VAN_PACK_NATIVE_OTHER_CERTIFICATE)),
             std::string("another signing certificate"));
    info.fingerprint[0] = 'g';
    CHECK_EQ(van_pack_native_compare(&got, &info), VAN_PACK_NATIVE_OTHER_FINGERPRINT);
    // refusals return nonzero with a message
    out.data[0] ^= 1;
    CHECK(van_pack_native_read_file(out.data, out.size, &got, nullptr, 0, &count, error, sizeof(error)) != 0);
    CHECK(error[0] != 0);
    van_pack_bytes_free(&out);
    in[0].code_size = 6;
    CHECK(van_pack_native_build(VAN_PACK_PLATFORM_IOS, "x", &info, in.data(), in.size(), &out, error, sizeof(error)) !=
          0);
}

#if defined(__APPLE__) && defined(__aarch64__)
// An ad hoc signed pack whose units' code is real (each unit returns its
// number): dlopen in this process (no hardened runtime), the header found
// with dlsym and dladdr, read where dyld put it, and every unit called.
TEST(native, loads_with_dlopen)
{
    std::vector<TestUnit> units;
    for (std::uint32_t k = 0; k < 4; k++) {
        TestUnit t = make_unit(100 + k, 4);
        // hot: b cold+1; nop; nop; nop. cold: nop; mov x0, #k+1; ret
        t.code = {branch(0, 5), 0xd503201f, 0xd503201f, 0xd503201f};
        t.cold = {0xd503201f, 0xd2800000u | (k + 1) << 5, 0xd65f03c0u};
        t.relocs = {0};
        std::fill(t.entries.begin(), t.entries.end(), 0);
        t.entries[k] = 2;   // any valid entry
        t.links.clear();
        t.exits.clear();
        t.nics = 0;
        units.push_back(t);
    }
    Bytes file = build_pack(units, macho::Platform::macOS);
    sign::Options o;
    o.identifier = "pack-dlopen-test";
    std::string error;
    CHECK_OK(sign::sign_macho(file, o, nullptr, error), error);
    char path[] = "/tmp/van-pack-native-XXXXXX";
    const int fd = mkstemp(path);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, file.data(), file.size()), ssize_t(file.size()));
    close(fd);
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    unlink(path);
    if (!h)
        pt::fail(__FILE__, __LINE__, std::string("dlopen: ") + dlerror());
    const void *header = dlsym(h, VAN_PACK_NATIVE_EXPORT);
    CHECK(header != nullptr);
    Dl_info dl{};
    CHECK(dladdr(header, &dl) != 0);
    native::Info info;
    std::vector<native::Unit> read;
    CHECK_OK(native::read_loaded(dl.dli_fbase, header, info, &read, error), error);
    CHECK_EQ(read.size(), units.size());
    for (const native::Unit &u : read) {
        CHECK(u.cold > u.code + u.code_size);   // apart: the hot parts first
        // the unit whose code returns k + 1 for each original, through its branch to the cold part
        using Fn = std::uint64_t (*)();
        const auto fn = reinterpret_cast<Fn>(reinterpret_cast<std::uintptr_t>(u.code));
        const std::uint64_t r = fn();
        bool found = false;
        for (std::uint32_t k = 0; k < units.size(); k++)
            found = found || (r == k + 1 && units[k].index == u.index);
        CHECK(found);
    }
    dlclose(h);
}
#endif
