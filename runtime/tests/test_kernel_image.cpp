// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-kernel-image: the freestanding kernel's image format
// (src/kernel_image.h) on synthetic ELF files built here: what the loader
// accepts and refuses (the rules of kernel/README.md, "The freestanding
// image") and the placement of the writable part with its relocations.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "check.h"
#include "kernel_image.h"
#include "van/kernel_bridge.h"

namespace {

using van::runtime::kernel::Image;
using van::runtime::kernel::parse_image;
using van::runtime::kernel::place_writable;

constexpr uint64_t kPage = 0x4000;

struct Phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, filesz, memsz;
};

struct Dyn {
    int64_t tag;
    uint64_t val;
};

struct Rela {
    uint64_t offset;
    uint32_t type;
    int64_t addend;
};

// An image: text at 0 (R-X, one host page with the headers and the note),
// data at 0x4000 (RW-, one page in the file, two in memory) holding the
// dynamic section and the relocations at its start
struct Builder {
    uint16_t type = 3, machine = 183;
    uint64_t entry = 0x1000;
    std::vector<Phdr> phdrs;
    std::vector<Dyn> dyn;
    std::vector<Rela> relas;
    bool note = true;
    uint32_t note_abi = static_cast<uint32_t>(VAN_BRIDGE_ABI_VERSION);
    const char* note_name = VAN_BRIDGE_NOTE_NAME;
    bool interp = false;

    Builder()
    {
        phdrs.push_back({1, 5, 0, 0, 0x2000, 0x2000});
        phdrs.push_back({1, 6, 0x4000, 0x4000, 0x4000, 0x8000});
    }

    std::vector<uint8_t> build() const
    {
        std::vector<uint8_t> f(0x8000, 0);
        auto put = [&](uint64_t off, const void* p, size_t n) { std::memcpy(f.data() + off, p, n); };
        put(0, "\177ELF\2\1\1", 7);
        put(16, &type, 2);
        put(18, &machine, 2);
        put(24, &entry, 8);
        const uint64_t phoff = 64;
        put(32, &phoff, 8);
        const uint16_t phentsize = 56;
        std::vector<Phdr> all = phdrs;
        // PT_DYNAMIC at 0x4000, the relocations at 0x4100, the note at 0x200
        const uint64_t dyn_off = 0x4000, rela_off = 0x4100;
        std::vector<Dyn> d = dyn;
        if (!relas.empty()) {
            d.insert(d.begin(), {{7, rela_off}, {8, relas.size() * 24}, {9, 24}});
        }
        d.push_back({0, 0});
        all.push_back({2, 6, dyn_off, dyn_off, d.size() * 16, d.size() * 16});
        if (note) all.push_back({4, 4, 0x200, 0x200, 0x30, 0x30});
        if (interp) all.push_back({3, 4, 0x300, 0x300, 0x10, 0x10});
        const uint16_t phnum = static_cast<uint16_t>(all.size());
        put(54, &phentsize, 2);
        put(56, &phnum, 2);
        for (size_t i = 0; i < all.size(); i++) {
            const uint64_t o = phoff + i * phentsize;
            put(o, &all[i].type, 4);
            put(o + 4, &all[i].flags, 4);
            put(o + 8, &all[i].offset, 8);
            put(o + 16, &all[i].vaddr, 8);
            put(o + 24, &all[i].vaddr, 8);
            put(o + 32, &all[i].filesz, 8);
            put(o + 40, &all[i].memsz, 8);
        }
        for (size_t i = 0; i < d.size(); i++) {
            put(dyn_off + i * 16, &d[i].tag, 8);
            put(dyn_off + i * 16 + 8, &d[i].val, 8);
        }
        for (size_t i = 0; i < relas.size(); i++) {
            const uint64_t info = relas[i].type;
            put(rela_off + i * 24, &relas[i].offset, 8);
            put(rela_off + i * 24 + 8, &info, 8);
            put(rela_off + i * 24 + 16, &relas[i].addend, 8);
        }
        if (note) {
            const uint32_t namesz = static_cast<uint32_t>(std::strlen(note_name) + 1), descsz = 4, ntype = 1;
            put(0x200, &namesz, 4);
            put(0x204, &descsz, 4);
            put(0x208, &ntype, 4);
            put(0x20c, note_name, namesz);
            put(0x20c + ((namesz + 3) & ~3u), &note_abi, 4);
        }
        // a data word the relocations do not touch, and code bytes
        const uint64_t marker = 0x1122334455667788ull;
        put(0x7000, &marker, 8);
        put(0x1000, "\xc0\x03\x5f\xd6", 4);
        return f;
    }
};

bool accepts(const Builder& b, Image& image, std::string* why = nullptr)
{
    const std::vector<uint8_t> f = b.build();
    std::string reason;
    const bool ok = parse_image(f.data(), f.size(), kPage, image, &reason);
    if (why) *why = reason;
    return ok;
}

bool refuses(const Builder& b, const char* reason)
{
    Image image;
    std::string why;
    if (accepts(b, image, &why)) {
        std::fprintf(stderr, "  accepted, expected a refusal with \"%s\"\n", reason);
        return false;
    }
    if (why.find(reason) == std::string::npos) {
        std::fprintf(stderr, "  refused with \"%s\", expected \"%s\"\n", why.c_str(), reason);
        return false;
    }
    return true;
}

}  // namespace

TEST(accepts_the_layout)
{
    Builder b;
    b.relas = {{0x5000, 1027, 0x1000}, {0x5008, 1027, 0x4000}, {0, 0, 0}};
    Image image;
    std::string why;
    REQUIRE(accepts(b, image, &why));
    CHECK_EQ(image.entry, 0x1000u);
    CHECK_EQ(image.text_end, 0x4000u);
    CHECK_EQ(image.mem_start, 0x4000u);
    CHECK_EQ(image.image_end, 0xc000u);
    CHECK_EQ(image.bridge_abi, VAN_BRIDGE_ABI_VERSION);
    // R_AARCH64_NONE entries are skipped
    CHECK_EQ(image.relocations.size(), 2u);
}

TEST(places_and_relocates)
{
    Builder b;
    b.relas = {{0x5000, 1027, 0x1000}, {0x9ff8, 1027, 0x4000}};
    const std::vector<uint8_t> f = b.build();
    Image image;
    REQUIRE(parse_image(f.data(), f.size(), kPage, image, nullptr));
    // a window whose RAM reads as zero; the text is not written
    std::vector<uint8_t> window(0xc000 + 64, 0);
    uint8_t* base = window.data();
    // the relocated words are absolute, so the base may be any address
    place_writable(image, f.data(), base);
    uint64_t v = 0;
    std::memcpy(&v, base + 0x5000, 8);
    CHECK_EQ(v, reinterpret_cast<uint64_t>(base) + 0x1000);
    std::memcpy(&v, base + 0x9ff8, 8);  // in the zero-filled part (BSS)
    CHECK_EQ(v, reinterpret_cast<uint64_t>(base) + 0x4000);
    std::memcpy(&v, base + 0x7000, 8);
    CHECK_EQ(v, 0x1122334455667788ull);
    CHECK_EQ(base[0x1000], 0);  // the text is the caller's to map
}

TEST(refuses_other_files)
{
    Builder b;
    b.machine = 62;
    CHECK(refuses(b, "not an aarch64 image"));
    Builder c;
    c.type = 2;
    CHECK(refuses(c, "not a position-independent image"));
    Builder d;
    d.interp = true;
    CHECK(refuses(d, "PT_INTERP"));
    std::vector<uint8_t> junk(100, 0);
    Image image;
    std::string why;
    CHECK(!parse_image(junk.data(), junk.size(), kPage, image, &why));
    CHECK(why.find("not an ELF64") != std::string::npos);
}

TEST(refuses_writable_code_and_bad_layouts)
{
    Builder wx;
    wx.phdrs[1].flags = 7;
    CHECK(refuses(wx, "writable and executable"));
    Builder two;
    two.phdrs.push_back({1, 5, 0x0, 0x0, 0x2000, 0x2000});
    CHECK(refuses(two, "2 executable segments"));
    Builder off;
    off.phdrs[0].offset = 0x1000;
    off.phdrs[0].vaddr = 0x1000;
    CHECK(refuses(off, "does not start at file offset 0"));
    Builder entry;
    entry.entry = 0x6000;
    CHECK(refuses(entry, "entry point lies outside"));
    // a writable segment off the 16 KiB host page (fine for 4 KiB pages)
    Builder w;
    w.phdrs[1].vaddr = 0x5000;
    w.phdrs[1].offset = 0x5000;
    w.phdrs[1].filesz = 0x3000;
    CHECK(refuses(w, "is not on a host page"));
    // a read-only segment reaching the first writable host page
    Builder ro;
    ro.phdrs.push_back({1, 4, 0x2000, 0x2000, 0x2800, 0x2800});
    CHECK(refuses(ro, "reaches the first writable host page"));
    Builder tail;
    tail.phdrs[0].memsz = 0x3000;
    CHECK(refuses(tail, "zero-filled tail"));
    Builder mod;
    mod.phdrs.push_back({1, 4, 0x2000, 0x2400, 0x100, 0x100});
    CHECK(refuses(mod, "not at its address"));
}

// The loader maps the file's [0, text_end) in one piece at the window's
// base: what lies there in the file is what the image sees there
TEST(refuses_layouts_the_loader_would_map_wrongly)
{
    // a read-only segment whose bytes are elsewhere in the file (same
    // offset modulo the host page)
    Builder ro;
    ro.phdrs.push_back({1, 4, 0x6000, 0x2000, 0x100, 0x100});
    CHECK(refuses(ro, "lies at file offset 0x6000, not at its address"));
    // a writable segment whose bytes lie in the read-only part of the file
    Builder w;
    w.phdrs[1].vaddr = 0x8000;
    w.phdrs[1].offset = 0x4000;
    CHECK(refuses(w, "inside the read-only part of the file"));
    // a file that ends before the read-only part does
    Builder bss;
    bss.phdrs[1].vaddr = 0x10000;
    bss.phdrs[1].offset = 0x8000;
    bss.phdrs[1].filesz = 0;
    CHECK(refuses(bss, "the file ends inside the image's read-only part"));
}

TEST(refuses_relocations_it_cannot_apply)
{
    Builder abs;
    abs.relas = {{0x5000, 257, 0}};  // R_AARCH64_ABS64
    CHECK(refuses(abs, "relocation type 257"));
    Builder text;
    text.relas = {{0x1000, 1027, 0}};
    CHECK(refuses(text, "outside a writable segment"));
    Builder odd;
    odd.relas = {{0x5004, 1027, 0}};
    CHECK(refuses(odd, "outside a writable segment"));
    Builder textrel;
    textrel.dyn = {{22, 0}};
    CHECK(refuses(textrel, "DT_TEXTREL"));
    Builder flags;
    flags.dyn = {{30, 4}};
    CHECK(refuses(flags, "DT_TEXTREL"));
    Builder relr;
    relr.dyn = {{36, 0x5000}};
    CHECK(refuses(relr, "DT_RELR"));
    Builder plt;
    plt.dyn = {{23, 0x5000}};
    CHECK(refuses(plt, "DT_JMPREL"));
    Builder needed;
    needed.dyn = {{1, 0}};
    CHECK(refuses(needed, "DT_NEEDED"));
}

// Relocation tables other than DT_RELA (and initializers) would be ignored:
// the image would run unrelocated
TEST(refuses_dynamic_tags_it_does_not_apply)
{
    Builder rel;
    rel.dyn = {{17, 0x5000}, {18, 16}, {19, 16}};
    CHECK(refuses(rel, "DT_REL asks for something the loader does not do"));
    Builder android;
    android.dyn = {{0x60000011, 0x5000}, {0x60000012, 16}};
    CHECK(refuses(android, "DT_ANDROID_RELA"));
    Builder relr;
    relr.dyn = {{0x6fffe000, 0x5000}};
    CHECK(refuses(relr, "DT_ANDROID_RELR"));
    Builder init;
    init.dyn = {{25, 0x5000}, {27, 8}};
    CHECK(refuses(init, "DT_INIT_ARRAY"));
    Builder unknown;
    unknown.dyn = {{0x70000001, 0}};
    CHECK(refuses(unknown, "the dynamic tag 0x70000001"));
    // what the kernel's image has: hash and symbol tables, DT_DEBUG, flags
    Builder kernel;
    kernel.relas = {{0x5000, 1027, 0x1000}};
    kernel.dyn = {{4, 0x4400}, {0x6ffffef5, 0x4500}, {5, 0x4600}, {6, 0x4700}, {10, 1}, {11, 24},
                  {21, 0}, {0x6ffffffb, 0x8000000}, {0x6ffffff9, 1}};
    Image image;
    std::string why;
    CHECK(accepts(kernel, image, &why));
    CHECK_EQ(image.relocations.size(), 1u);
}

TEST(needs_the_bridge_note)
{
    Builder none;
    none.note = false;
    CHECK(refuses(none, "no bridge ABI note"));
    Builder other;
    other.note_name = "GNU";
    CHECK(refuses(other, "no bridge ABI note"));
    Builder version;
    version.note_abi = 99;
    Image image;
    REQUIRE(accepts(version, image));
    CHECK_EQ(image.bridge_abi, 99u);  // the host compares it with its own
}

TEST(host_page_rules)
{
    // a 4 KiB host accepts a writable segment on a 4 KiB page
    Builder w;
    w.phdrs[1].vaddr = 0x5000;
    w.phdrs[1].offset = 0x5000;
    w.phdrs[1].filesz = 0x3000;
    w.phdrs[1].memsz = 0x3000;
    const std::vector<uint8_t> f = w.build();
    Image image;
    std::string why;
    CHECK(parse_image(f.data(), f.size(), 0x1000, image, &why));
    CHECK_EQ(image.mem_start, 0x5000u);
    CHECK(!parse_image(f.data(), f.size(), 0x3000, image, &why));
    CHECK(why.find("power of two") != std::string::npos);
}
