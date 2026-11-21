// SPDX-License-Identifier: GPL-2.0-or-later
//
// ELF parsing and checking of the freestanding kernel image (kernel_image.h).
#include "kernel_image.h"

#include <algorithm>
#include <iterator>
#include <cstdio>
#include <cstring>

#include "van/kernel_bridge.h"

namespace van::runtime::kernel {
namespace {

constexpr uint16_t kEtDyn = 3;
constexpr uint16_t kEmAarch64 = 183;
constexpr uint32_t kPtLoad = 1, kPtDynamic = 2, kPtInterp = 3, kPtNote = 4;
constexpr uint32_t kPfX = 1, kPfW = 2;
constexpr int64_t kDtNull = 0, kDtNeeded = 1, kDtRela = 7, kDtRelasz = 8, kDtRelaent = 9;
constexpr int64_t kDtTextrel = 22, kDtJmprel = 23, kDtFlags = 30, kDtRelr = 36;
constexpr uint64_t kDfTextrel = 4;

// The dynamic tags the loader accepts: the relocations it applies
// (DT_RELA), and tags that ask nothing of a loader without symbols to
// bind (hash and symbol tables, DT_DEBUG, flags). Any other tag (DT_REL,
// Android's packed relocations, initializers, ...) asks for something the
// loader does not do.
struct DynTag {
    int64_t tag;
    const char* name;
};
constexpr DynTag kDtAccepted[] = {
    {0, "DT_NULL"},         {4, "DT_HASH"},          {5, "DT_STRTAB"},
    {6, "DT_SYMTAB"},       {7, "DT_RELA"},          {8, "DT_RELASZ"},
    {9, "DT_RELAENT"},      {10, "DT_STRSZ"},        {11, "DT_SYMENT"},
    {14, "DT_SONAME"},      {21, "DT_DEBUG"},        {24, "DT_BIND_NOW"},
    {30, "DT_FLAGS"},       {0x6ffffef5, "DT_GNU_HASH"}, {0x6ffffff0, "DT_VERSYM"},
    {0x6ffffff9, "DT_RELACOUNT"}, {0x6ffffffb, "DT_FLAGS_1"}, {0x6ffffffc, "DT_VERDEF"},
    {0x6ffffffd, "DT_VERDEFNUM"},
};
// Names of refused tags, for the reason
constexpr DynTag kDtRefused[] = {
    {2, "DT_PLTRELSZ"},       {3, "DT_PLTGOT"},          {12, "DT_INIT"},
    {13, "DT_FINI"},          {17, "DT_REL"},            {18, "DT_RELSZ"},
    {19, "DT_RELENT"},        {20, "DT_PLTREL"},         {25, "DT_INIT_ARRAY"},
    {26, "DT_FINI_ARRAY"},    {27, "DT_INIT_ARRAYSZ"},   {28, "DT_FINI_ARRAYSZ"},
    {32, "DT_PREINIT_ARRAY"}, {33, "DT_PREINIT_ARRAYSZ"}, {35, "DT_RELRSZ"},
    {37, "DT_RELRENT"},       {0x6000000f, "DT_ANDROID_REL"}, {0x60000010, "DT_ANDROID_RELSZ"},
    {0x60000011, "DT_ANDROID_RELA"}, {0x60000012, "DT_ANDROID_RELASZ"},
    {0x6fffe000, "DT_ANDROID_RELR"}, {0x6fffe001, "DT_ANDROID_RELRSZ"},
    {0x6fffe003, "DT_ANDROID_RELRENT"}, {0x6ffffffa, "DT_RELCOUNT"},
    {0x6ffffffe, "DT_VERNEED"},     {0x6fffffff, "DT_VERNEEDNUM"},
};
constexpr uint32_t kRNone = 0, kRRelative = 1027;

template <typename T>
bool read(const uint8_t* data, size_t size, uint64_t offset, T& out)
{
    if (offset > size || size - offset < sizeof(T)) return false;
    std::memcpy(&out, data + offset, sizeof(T));
    return true;
}

bool fail(std::string* why, const std::string& what)
{
    if (why) *why = what;
    return false;
}

std::string hex(uint64_t v)
{
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

const Segment* segment_at(const Image& image, uint64_t vaddr)
{
    for (const Segment& s : image.segments)
        if (vaddr >= s.vaddr && vaddr - s.vaddr < s.memsz) return &s;
    return nullptr;
}

}  // namespace

bool parse_image(const uint8_t* data, size_t size, uint64_t host_page, Image& out, std::string* why)
{
    out = Image{};
    if (host_page < 4096 || (host_page & (host_page - 1)))
        return fail(why, "the host page size is not a power of two of at least 4 KiB");
    if (size < 64 || std::memcmp(data, "\177ELF", 4) != 0 || data[4] != 2 || data[5] != 1)
        return fail(why, "not an ELF64 little-endian file");
    uint16_t type = 0, machine = 0, phentsize = 0, phnum = 0;
    uint64_t phoff = 0;
    read(data, size, 16, type);
    read(data, size, 18, machine);
    read(data, size, 24, out.entry);
    read(data, size, 32, phoff);
    read(data, size, 54, phentsize);
    read(data, size, 56, phnum);
    if (machine != kEmAarch64) return fail(why, "not an aarch64 image");
    if (type != kEtDyn) return fail(why, "not a position-independent image (ET_DYN)");
    if (phentsize < 56 || phnum == 0 || phoff > size || (size - phoff) / phentsize < phnum)
        return fail(why, "program headers outside the file");

    uint64_t dyn_off = 0, dyn_size = 0;
    bool have_dyn = false;
    std::vector<std::pair<uint64_t, uint64_t>> notes;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint64_t ph = phoff + static_cast<uint64_t>(i) * phentsize;
        uint32_t p_type = 0, p_flags = 0;
        uint64_t p_offset = 0, p_vaddr = 0, p_filesz = 0, p_memsz = 0;
        read(data, size, ph, p_type);
        read(data, size, ph + 4, p_flags);
        read(data, size, ph + 8, p_offset);
        read(data, size, ph + 16, p_vaddr);
        read(data, size, ph + 32, p_filesz);
        read(data, size, ph + 40, p_memsz);
        if (p_type == kPtInterp) return fail(why, "the image asks for a dynamic linker (PT_INTERP)");
        if (p_offset > size || size - p_offset < p_filesz) return fail(why, "a segment lies outside the file");
        if (p_type == kPtDynamic) {
            have_dyn = true;
            dyn_off = p_offset;
            dyn_size = p_filesz;
        } else if (p_type == kPtNote) {
            notes.emplace_back(p_offset, p_filesz);
        } else if (p_type == kPtLoad && p_memsz) {
            if (p_filesz > p_memsz) return fail(why, "a segment's file size exceeds its memory size");
            if (p_vaddr + p_memsz < p_vaddr) return fail(why, "a segment wraps around");
            Segment s;
            s.vaddr = p_vaddr;
            s.offset = p_offset;
            s.filesz = p_filesz;
            s.memsz = p_memsz;
            s.writable = p_flags & kPfW;
            s.executable = p_flags & kPfX;
            if (s.writable && s.executable)
                return fail(why, "the segment at " + hex(s.vaddr) + " is writable and executable");
            out.segments.push_back(s);
        }
    }

    // The layout: one executable segment from 0, read-only parts below the
    // first writable host page, writable segments on host pages
    int executable = 0;
    for (const Segment& s : out.segments) {
        if (!s.executable) continue;
        executable++;
        if (s.vaddr != 0 || s.offset != 0)
            return fail(why, "the executable segment does not start at file offset 0 and address 0");
        if (out.entry < s.vaddr || out.entry - s.vaddr >= s.filesz)
            return fail(why, "the entry point lies outside the executable segment");
    }
    if (executable != 1) return fail(why, "the image has " + std::to_string(executable) + " executable segments");
    // The loader maps the file's [0, text_end) at the window's base in one
    // piece: a read-only segment's bytes must be at its address in the file,
    // and no writable segment's bytes may lie in that part of the file.
    uint64_t first_w = UINT64_MAX, ro_end = 0, end = 0;
    for (const Segment& s : out.segments) {
        end = std::max(end, s.vaddr + s.memsz);
        if (s.writable) {
            first_w = std::min(first_w, s.vaddr);
            if (s.vaddr % host_page || s.offset % host_page)
                return fail(why, "the writable segment at " + hex(s.vaddr) + " is not on a host page");
            continue;
        }
        if (s.vaddr != s.offset)
            return fail(why, "the read-only segment at " + hex(s.vaddr) + " lies at file offset " + hex(s.offset) +
                                 ", not at its address");
        if (s.filesz != s.memsz)
            return fail(why, "the read-only segment at " + hex(s.vaddr) + " has a zero-filled tail");
        ro_end = std::max(ro_end, align_up(s.vaddr + s.memsz, host_page));
    }
    if (first_w == UINT64_MAX) return fail(why, "the image has no writable segment");
    if (ro_end > first_w) return fail(why, "a read-only segment reaches the first writable host page");
    for (const Segment& s : out.segments)
        if (s.writable && s.filesz && s.offset < first_w)
            return fail(why, "the writable segment at " + hex(s.vaddr) + " lies at file offset " + hex(s.offset) +
                                 ", inside the read-only part of the file");
    if (first_w > size) return fail(why, "the file ends inside the image's read-only part");
    out.text_end = first_w;
    out.mem_start = first_w;
    out.image_end = align_up(end, host_page);

    // The dynamic section: RELATIVE relocations into writable segments only
    if (have_dyn) {
        uint64_t rela = 0, relasz = 0, relaent = 24;
        bool have_rela = false;
        for (uint64_t off = 0; off + 16 <= dyn_size; off += 16) {
            int64_t tag = 0;
            uint64_t val = 0;
            read(data, size, dyn_off + off, tag);
            read(data, size, dyn_off + off + 8, val);
            if (tag == kDtNull) break;
            if (tag == kDtNeeded) return fail(why, "the image needs a shared library (DT_NEEDED)");
            if (tag == kDtTextrel || (tag == kDtFlags && (val & kDfTextrel)))
                return fail(why, "the image has relocations in read-only sections (DT_TEXTREL)");
            if (tag == kDtRelr) return fail(why, "DT_RELR relocations are not supported");
            if (tag == kDtJmprel) return fail(why, "PLT relocations (DT_JMPREL) are not supported");
            if (std::none_of(std::begin(kDtAccepted), std::end(kDtAccepted),
                             [&](const DynTag& t) { return t.tag == tag; })) {
                const char* name = nullptr;
                for (const DynTag& t : kDtRefused)
                    if (t.tag == tag) name = t.name;
                return fail(why, std::string("the dynamic tag ") + (name ? name : hex(static_cast<uint64_t>(tag))) +
                                     " asks for something the loader does not do (it applies DT_RELA only)");
            }
            if (tag == kDtRela) {
                rela = val;
                have_rela = true;
            } else if (tag == kDtRelasz) {
                relasz = val;
            } else if (tag == kDtRelaent) {
                relaent = val;
            }
        }
        if (have_rela && relasz) {
            if (relaent != 24) return fail(why, "unexpected DT_RELAENT");
            const Segment* rs = segment_at(out, rela);
            if (!rs || rela - rs->vaddr > rs->filesz || rs->filesz - (rela - rs->vaddr) < relasz)
                return fail(why, "the relocations lie outside the file");
            const uint64_t base = rs->offset + (rela - rs->vaddr);
            for (uint64_t off = 0; off + 24 <= relasz; off += 24) {
                uint64_t r_offset = 0, r_info = 0;
                int64_t r_addend = 0;
                read(data, size, base + off, r_offset);
                read(data, size, base + off + 8, r_info);
                read(data, size, base + off + 16, r_addend);
                const uint32_t rtype = static_cast<uint32_t>(r_info);
                if (rtype == kRNone) continue;
                if (rtype != kRRelative)
                    return fail(why, "relocation type " + std::to_string(rtype) + " at " + hex(r_offset));
                const Segment* t = segment_at(out, r_offset);
                if (!t || !t->writable || r_offset % 8 || t->vaddr + t->memsz - r_offset < 8)
                    return fail(why, "a relocation at " + hex(r_offset) + " outside a writable segment");
                out.relocations.push_back({r_offset, r_addend});
            }
        }
    }

    // The bridge ABI note
    bool have_note = false;
    for (auto [off, len] : notes) {
        uint64_t p = off;
        while (p + 12 <= off + len) {
            uint32_t namesz = 0, descsz = 0, ntype = 0;
            read(data, size, p, namesz);
            read(data, size, p + 4, descsz);
            read(data, size, p + 8, ntype);
            const uint64_t name = p + 12, desc = name + align_up(namesz, 4);
            const uint64_t next = desc + align_up(descsz, 4);
            if (next > off + len) break;
            const char* want = VAN_BRIDGE_NOTE_NAME;
            if (ntype == VAN_BRIDGE_NOTE_ABI && descsz == 4 && namesz == std::strlen(want) + 1 &&
                std::memcmp(data + name, want, namesz) == 0) {
                uint32_t v = 0;
                read(data, size, desc, v);
                out.bridge_abi = v;
                have_note = true;
            }
            p = next;
        }
    }
    if (!have_note) return fail(why, "the image has no bridge ABI note (not a freestanding kernel)");
    return true;
}

void place_writable(const Image& image, const uint8_t* data, uint8_t* base)
{
    for (const Segment& s : image.segments)
        if (s.writable && s.filesz) std::memcpy(base + s.vaddr, data + s.offset, s.filesz);
    const uint64_t b = reinterpret_cast<uint64_t>(base);
    for (const Relocation& r : image.relocations) {
        const uint64_t v = b + static_cast<uint64_t>(r.addend);
        std::memcpy(base + r.offset, &v, sizeof(v));
    }
}

}  // namespace van::runtime::kernel
