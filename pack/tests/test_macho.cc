// SPDX-License-Identifier: GPL-2.0-or-later
//
// The dylib writer's structure, the export trie, the probe's code (run in
// this process on an arm64 host).
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>

#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

#include "check.h"
#include "macho.h"
#include "probe.h"

using namespace van::pack;

namespace {

Bytes probe_image(macho::Platform platform, std::uint64_t seed, std::size_t text_size, macho::DylibLayout *layout = nullptr)
{
    ProbeSpec spec;
    spec.platform = platform;
    spec.seed = seed;
    spec.text_size = text_size;
    spec.install_name = "@rpath/libprobe.dylib";
    Bytes out;
    std::string error;
    CHECK_OK(macho::write_dylib(probe_dylib(spec), out, layout, error), error);
    return out;
}

} // namespace

TEST(macho, dylib_structure)
{
    for (auto platform : {macho::Platform::iOS, macho::Platform::macOS}) {
        macho::DylibLayout layout;
        Bytes image = probe_image(platform, 7, 20000, &layout);
        macho::Image info;
        std::string error;
        CHECK_OK(macho::parse(image, info, error), error);
        CHECK_EQ(info.filetype, macho::FILE_DYLIB);
        CHECK_EQ(info.flags, std::uint32_t(0x00100085));
        CHECK_EQ(info.platform, std::uint32_t(platform));
        CHECK_EQ(info.install_name, std::string("@rpath/libprobe.dylib"));
        CHECK_EQ(info.dylibs.size(), std::size_t(1));
        CHECK_EQ(info.dylibs[0], std::string("/usr/lib/libSystem.B.dylib"));
        CHECK_EQ(info.code_signature_command, std::size_t(0));
        CHECK_EQ(info.segments.size(), std::size_t(2));
        const macho::Segment *text = info.segment("__TEXT");
        const macho::Segment *le = info.segment("__LINKEDIT");
        CHECK(text && le);
        CHECK_EQ(text->fileoff, std::uint64_t(0));
        CHECK_EQ(text->vmaddr, std::uint64_t(0));
        CHECK_EQ(text->initprot, macho::SEG_READ | macho::SEG_EXECUTE);
        CHECK_EQ(text->vmsize % macho::SEGMENT_ALIGN, std::uint64_t(0));
        CHECK_EQ(text->filesize, text->vmsize);
        CHECK_EQ(text->nsects, std::uint32_t(2));
        CHECK_EQ(le->fileoff % macho::SEGMENT_ALIGN, std::uint64_t(0));
        CHECK_EQ(le->vmaddr, text->vmsize);
        CHECK_EQ(le->initprot, macho::SEG_READ);
        CHECK_EQ(le->vmsize % macho::SEGMENT_ALIGN, std::uint64_t(0));
        CHECK_EQ((le->fileoff + le->filesize) % 16, std::uint64_t(0));
        CHECK_EQ(le->fileoff + le->filesize, std::uint64_t(image.size()));
        // room for LC_CODE_SIGNATURE before the first section
        CHECK(32 + info.sizeofcmds + 16 <= info.first_section_offset);
        CHECK_EQ(info.first_section_offset, std::size_t(layout.text_addr));
        // the probe's code is 20000 bytes rounded up to 4 KiB
        CHECK_EQ(layout.const_addr, layout.text_addr + 5 * 4096);
        CHECK(info.uuid != (std::array<std::uint8_t, 16>{}));
        // exports
        CHECK_EQ(macho::lookup_export(image, info, "_van_pack_probe").value_or(0), layout.text_addr);
        CHECK_EQ(macho::lookup_export(image, info, "_van_pack_probe_table").value_or(0), layout.const_addr);
        CHECK(!macho::lookup_export(image, info, "_van_pack_prob").has_value());
        CHECK(!macho::lookup_export(image, info, "_van_pack_probe_tablex").has_value());
        CHECK(!macho::lookup_export(image, info, "").has_value());
    }
}

TEST(macho, writer_rejects)
{
    macho::DylibSpec d;
    Bytes out;
    std::string error;
    CHECK(!macho::write_dylib(d, out, nullptr, error));
    d.text.assign(8, 0);
    CHECK(!macho::write_dylib(d, out, nullptr, error));   // no install name
    d.install_name = "x";
    d.exports = {{"_f", false, 8}};
    CHECK(!macho::write_dylib(d, out, nullptr, error));   // outside __text
    d.exports = {{"_f", false, 4}};
    CHECK_OK(macho::write_dylib(d, out, nullptr, error), error);
    macho::Image info;
    CHECK_OK(macho::parse(out, info, error), error);
    CHECK_EQ(info.segment("__TEXT")->nsects, std::uint32_t(1));
    d.link_libsystem = false;
    CHECK_OK(macho::write_dylib(d, out, nullptr, error), error);
    CHECK_OK(macho::parse(out, info, error), error);
    CHECK(info.dylibs.empty());
}

TEST(macho, parse_rejects)
{
    std::string error;
    macho::Image info;
    CHECK(!macho::parse(Bytes(16, 0), info, error));
    Bytes image = probe_image(macho::Platform::iOS, 1, 4096);
    Bytes bad = image;
    bad[4] = 7;   // x86-64
    CHECK(!macho::parse(bad, info, error));
    bad = image;
    set_le32(bad.data() + 20, 0x7fffffff);   // load commands past the end
    CHECK(!macho::parse(bad, info, error));
    bad = image;
    set_le32(bad.data() + 32 + 4, 7);        // a load command size not a multiple of 8
    CHECK(!macho::parse(bad, info, error));
    Bytes cut(image.begin(), image.end() - 32);
    CHECK(!macho::parse(cut, info, error));  // __LINKEDIT past the end
}

TEST(trie, shared_prefixes)
{
    std::vector<std::pair<std::string, std::uint64_t>> syms = {
        {"_a", 0x10}, {"_ab", 0x20}, {"_abc", 0x30}, {"_abd", 0x40}, {"_b", 0x50},
        {"_van_pack_probe", 0x4000}, {"_van_pack_probe_table", 0x9000}, {"_van_pack_x", 0x123456789},
    };
    for (int i = 0; i < 200; i++)
        syms.emplace_back("_unit_" + std::to_string(i * 37), 0x100000 + std::uint64_t(i) * 64);
    Bytes trie = macho::export_trie(syms);
    CHECK_EQ(trie.size() % 8, std::size_t(0));
    // look the names up through an image that carries only the trie
    Bytes image = trie;
    macho::Image info;
    info.exports_offset = 0;
    info.exports_size = std::uint32_t(trie.size());
    for (const auto &[name, addr] : syms)
        CHECK_EQ(macho::lookup_export(image, info, name).value_or(0), addr);
    for (const char *missing : {"_", "_abe", "_van", "_van_pack_probe_", "_unit_1", "_c"})
        CHECK(!macho::lookup_export(image, info, missing).has_value());
    // one name: the root's single edge, then the terminal node
    Bytes one = macho::export_trie({{"_f", 0x4000}});
    CHECK_EQ(to_hex(one), std::string("0001" "5f6600" "06" "040080800100" "00000000"));
}

TEST(probe, code_never_names_x18)
{
    for (std::size_t size : {std::size_t(4096), std::size_t(4 << 20)}) {
        macho::DylibSpec d = probe_dylib({macho::Platform::iOS, 3, size, "p"});
        for (std::size_t off = 0; off + 4 <= d.text.size(); off += 4) {
            std::uint32_t insn = get_le32(d.text.data() + off);
            if (insn == 0 || (insn & 0xfc000000u) == 0x14000000u || insn == 0xd65f03c0u)
                continue;   // UDF filler, B, RET
            bool adrp = (insn & 0x9f000000u) == 0x90000000u;
            CHECK((insn & 0x1f) != 18);
            if (!adrp) {
                CHECK(((insn >> 5) & 0x1f) != 18);
                CHECK(((insn >> 10) & 0x1f) != 18);
                CHECK(((insn >> 16) & 0x1f) != 18);
            }
        }
    }
}

TEST(probe, expected_values)
{
    std::uint64_t t[PROBE_TABLE_WORDS];
    probe_table(5, t);
    CHECK_EQ(t[0], PROBE_MAGIC);
    CHECK_EQ(t[1], std::uint64_t(5));
    CHECK_EQ(t[2] & 1, std::uint64_t(1));
    std::uint64_t base = probe_expected(5, 4096, 9);
    CHECK_EQ(probe_expected(5, 1, 9), base);
    CHECK_EQ(probe_expected(5, 0, 9), base);
    CHECK_EQ(probe_expected(5, 8192, 9), base + 1);
    CHECK_EQ(probe_expected(5, 4 << 20, 9), base + 1023);
    CHECK(probe_expected(6, 4096, 9) != base);
}

#if defined(__aarch64__) || defined(__arm64__)
TEST(probe, runs_on_this_host)
{
    for (std::size_t size : {std::size_t(4096), std::size_t(20000), std::size_t(4 << 20)}) {
        macho::DylibLayout layout;
        Bytes image = probe_image(macho::Platform::macOS, 11 + size, size, &layout);
        const std::size_t len = layout.text_segment_size;
#if defined(__APPLE__)
        void *m = mmap(nullptr, len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        CHECK(m != MAP_FAILED);
        pthread_jit_write_protect_np(0);
        std::memcpy(m, image.data(), len);
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(m, len);
#else
        void *m = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(m != MAP_FAILED);
        std::memcpy(m, image.data(), len);
        __builtin___clear_cache(static_cast<char *>(m), static_cast<char *>(m) + len);
        CHECK(mprotect(m, len, PROT_READ | PROT_EXEC) == 0);
#endif
        auto fn = reinterpret_cast<std::uint64_t (*)(std::uint64_t)>(static_cast<std::uint8_t *>(m) + layout.text_addr);
        for (std::uint64_t x : {std::uint64_t(0), std::uint64_t(1), std::uint64_t(0xfedcba9876543210ull)})
            CHECK_EQ(fn(x), probe_expected(11 + size, size, x));
        munmap(m, len);
    }
}
#endif
