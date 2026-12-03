// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native-code packs, format 2 (native.h; README.md, "Native-code packs").
#include "native.h"

#include <algorithm>
#include <cstring>
#include <numeric>

namespace van::pack::native {

namespace {

constexpr std::size_t ENTRIES_SIZE = PAGE_WORDS * 4;

std::int64_t sext26(std::uint32_t w) { return std::int64_t(std::int32_t(w << 6) >> 6); }
bool is_b_or_bl(std::uint32_t w) { return (w & 0x7c000000u) == 0x14000000u; }

// [off, off + len) inside [lo, hi), without overflow
bool inside(std::uint64_t off, std::uint64_t len, std::uint64_t lo, std::uint64_t hi)
{
    return off >= lo && off <= hi && len <= hi - off;
}

bool printable(const std::string &s)
{
    return std::all_of(s.begin(), s.end(), [](char c) { return c >= 0x20 && c < 0x7f; });
}

// a NUL-terminated printable string in a fixed field
bool field_string(const std::uint8_t *p, std::size_t size, std::string &out)
{
    const auto *end = static_cast<const std::uint8_t *>(std::memchr(p, 0, size));
    if (!end)
        return false;
    out.assign(reinterpret_cast<const char *>(p), std::size_t(end - p));
    // NUL padded: one encoding per string
    for (const std::uint8_t *q = end; q < p + size; q++)
        if (*q)
            return false;
    return printable(out);
}

bool less(const Unit &a, const Unit &b)
{
    if (a.index != b.index)
        return a.index < b.index;
    return a.digest < b.digest;
}

std::size_t tables_size(const Unit &u)
{
    return ENTRIES_SIZE + 8 * std::size_t(u.nlinks) + 8 * std::size_t(u.nexits) + 4 * std::size_t(u.nrelocs);
}

// Where entry e of u starts: in the hot part (0) or the cold part (1) at *off
// bytes; -1 outside both.
int entry_part(const Unit &u, std::int32_t e, std::uint64_t *off)
{
    const std::int64_t at = 4 * std::int64_t(e);
    if (e > 0 && std::uint64_t(at) < u.code_size) {
        *off = std::uint64_t(at);
        return 0;
    }
    const std::int64_t c = at - u.cold_delta;
    if (u.cold_size && c >= 0 && std::uint64_t(c) < u.cold_size) {
        *off = std::uint64_t(c);
        return 1;
    }
    return -1;
}

std::uint32_t word_of(const Unit &u, std::uint32_t k)
{
    const std::uint32_t nh = u.code_size / 4;
    return k < nh ? get_le32(u.code + 4 * std::size_t(k)) : get_le32(u.cold + 4 * std::size_t(k - nh));
}

} // namespace

bool check_unit(const Unit &u, std::string &error)
{
    if (!u.code || !u.code_size || u.code_size % 4 || u.code_size > MAX_CODE) {
        error = "a unit's code is empty, not whole words or larger than 256 KiB";
        return false;
    }
    if (u.cold_size % 4 || u.cold_size > MAX_CODE || (!u.cold) != (u.cold_size == 0) || u.cold_delta % 4 ||
        (u.cold_size && u.cold_delta < std::int64_t(u.code_size) && u.cold_delta + std::int64_t(u.cold_size) > 0)) {
        error = "a unit's cold code is not whole words, larger than 256 KiB or linked over its hot code";
        return false;
    }
    if (u.nrelocs > MAX_RELOCS || (u.nrelocs && !u.relocs)) {
        error = "a unit has too many relocations";
        return false;
    }
    if (u.nlinks > MAX_SLOTS || u.nics > MAX_SLOTS || u.nexits > MAX_SLOTS) {
        error = "a unit has more than 4096 links, inline caches or exits";
        return false;
    }
    if (!u.entries || (u.nlinks && !u.links) || (u.nexits && !u.exits)) {
        error = "a unit's tables are missing";
        return false;
    }
    bool any = false;
    for (std::size_t i = 0; i < PAGE_WORDS; i++) {
        const std::int32_t e = std::int32_t(get_le32(u.entries + 4 * i));
        if (!e)
            continue;
        std::uint64_t off = 0;
        if (entry_part(u, e, &off) < 0) {
            error = "a unit's entry lies outside its code";
            return false;
        }
        any = true;
    }
    // each relocation: a B or BL whose target lies in the other part
    const std::uint32_t nh = u.code_size / 4, words = nh + u.cold_size / 4;
    for (std::uint32_t k = 0, last = 0; k < u.nrelocs; k++) {
        const std::uint32_t r = get_le32(u.relocs + 4 * std::size_t(k));
        if (r >= words || (k && r <= last) || !is_b_or_bl(word_of(u, r))) {
            error = "a unit's relocation names no branch of its code";
            return false;
        }
        last = r;
        const std::int64_t from = r < nh ? std::int64_t(r) : u.cold_delta / 4 + std::int64_t(r - nh);
        const std::int64_t to = 4 * (from + sext26(word_of(u, r)));
        const bool to_cold = to - u.cold_delta >= 0 && to - u.cold_delta < std::int64_t(u.cold_size);
        const bool to_hot = to >= 0 && to < std::int64_t(u.code_size);
        if (r < nh ? !to_cold : !to_hot) {
            error = "a unit's relocation does not lead into its other part";
            return false;
        }
    }
    if (!any) {
        error = "a unit has no entry";
        return false;
    }
    for (std::uint32_t k = 0; k < u.nexits; k++) {
        const std::uint32_t target = get_le32(u.exits + 8 * k), mode = get_le32(u.exits + 8 * k + 4);
        if (mode > EXIT_BLOCK || target % 4) {
            error = "a unit's exit has an unknown mode or an unaligned target";
            return false;
        }
    }
    for (std::uint32_t k = 0; k < u.nlinks; k++) {
        const std::uint32_t target = get_le32(u.links + 8 * k), exit = get_le32(u.links + 8 * k + 4);
        if (exit >= u.nexits || get_le32(u.exits + 8 * exit + 4) != EXIT_BLOCK ||
            get_le32(u.exits + 8 * exit) != target) {
            error = "a unit's link names no exit of mode BLOCK with its target";
            return false;
        }
    }
    return true;
}

bool build(macho::Platform platform, const std::string &install_name, const Info &info,
           const std::vector<Unit> &units, Bytes &out, std::string &error)
{
    if (units.empty() || units.size() > MAX_UNITS) {
        error = "pack: no units, or more than 2^20";
        return false;
    }
    if (info.generator.size() >= GENERATOR_SIZE || info.fingerprint.size() >= FINGERPRINT_SIZE ||
        !printable(info.generator) || !printable(info.fingerprint)) {
        error = "pack: the generator or the fingerprint is too long or not printable ASCII";
        return false;
    }
    for (const Unit &u : units)
        if (!check_unit(u, error)) {
            error = "pack: " + error;
            return false;
        }
    std::vector<std::size_t> order(units.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return less(units[a], units[b]); });
    for (std::size_t k = 1; k < order.size(); k++)
        if (!less(units[order[k - 1]], units[order[k]])) {
            error = "pack: two units with the same index and digest";
            return false;
        }

    macho::DylibSpec spec;
    spec.platform = platform;
    spec.min_os = platform == macho::Platform::iOS ? macho::version(17, 4) : macho::version(14, 0);
    spec.sdk = macho::version(26, 1);
    spec.install_name = install_name;
    spec.exports = {{EXPORT, true, 0}};
    // the code in segments of units in the given order: their hot parts, then
    // their cold parts, the branches between a unit's parts linked again
    std::vector<std::uint64_t> code_at(units.size()), cold_at(units.size());
    for (std::size_t first = 0; first < units.size();) {
        std::size_t end = first;
        std::uint64_t bytes = 0;
        while (end < units.size()) {
            const std::uint64_t n = align_up(units[end].code_size, 16) + align_up(units[end].cold_size, 16);
            if (end > first && bytes + n > SEGMENT)
                break;
            bytes += n;
            end++;
        }
        for (std::size_t k = first; k < end; k++) {
            pad_to(spec.text, 16);
            code_at[k] = spec.text.size();
            put_bytes(spec.text, units[k].code, units[k].code_size);
        }
        for (std::size_t k = first; k < end; k++) {
            pad_to(spec.text, 16);
            cold_at[k] = units[k].cold_size ? spec.text.size() : 0;
            if (units[k].cold_size)
                put_bytes(spec.text, units[k].cold, units[k].cold_size);
        }
        first = end;
    }
    pad_to(spec.text, 16);
    std::vector<std::int64_t> moved(units.size(), 0);  // words the cold part moved by, against the hot part
    for (std::size_t k = 0; k < units.size(); k++) {
        const Unit &u = units[k];
        if (!u.cold_size)
            continue;
        const std::int64_t delta = std::int64_t(cold_at[k]) - std::int64_t(code_at[k]);
        moved[k] = (delta - u.cold_delta) / 4;
        const std::uint32_t nh = u.code_size / 4;
        for (std::uint32_t j = 0; j < u.nrelocs; j++) {
            const std::uint32_t r = get_le32(u.relocs + 4 * std::size_t(j));
            const std::uint64_t at = r < nh ? code_at[k] + 4 * std::uint64_t(r) : cold_at[k] + 4 * std::uint64_t(r - nh);
            const std::uint32_t w = get_le32(spec.text.data() + at);
            const std::int64_t d = sext26(w) + (r < nh ? moved[k] : -moved[k]);
            if (d < -(std::int64_t(1) << 25) || d >= (std::int64_t(1) << 25)) {
                error = "pack: a branch between a unit's parts does not reach";
                return false;
            }
            set_le32(spec.text.data() + at, (w & 0xfc000000u) | (std::uint32_t(d) & 0x3ffffffu));
        }
    }
    std::size_t tables = 0;
    for (const Unit &u : units)
        tables += align_up(tables_size(u), 8);
    const std::size_t records = HEADER_SIZE + RECORD_SIZE * units.size();
    spec.rodata.assign(records + tables, 0);

    // where __text and __const go (they depend on the sizes only)
    macho::DylibLayout layout;
    Bytes scratch;
    if (!macho::write_dylib(spec, scratch, &layout, error))
        return false;
    const std::uint64_t header_at = layout.const_addr;
    const std::uint64_t tables_at = header_at + records;

    std::uint8_t *h = spec.rodata.data();
    std::memcpy(h, MAGIC, sizeof(MAGIC));
    set_le32(h + H_FORMAT, FORMAT);
    set_le32(h + H_HEADER_SIZE, HEADER_SIZE);
    set_le32(h + H_UNIT_ABI, info.unit_abi);
    set_le32(h + H_MAP, info.map);
    set_le64(h + H_MAP_HASH, info.map_hash);
    set_le64(h + H_PROFILE_HASH, info.profile_hash);
    set_le64(h + H_HWCAP, info.hwcap);
    set_le64(h + H_HWCAP2, info.hwcap2);
    set_le64(h + H_MIDR, info.midr);
    set_le64(h + H_CTR, info.ctr);
    set_le64(h + H_DCZID, info.dczid);
    set_le64(h + H_CREATED, std::uint64_t(info.created));
    set_le64(h + H_SEQUENCE, info.sequence);
    set_le64(h + H_HEADER_OFFSET, header_at);
    set_le64(h + H_IMAGE_SIZE, layout.text_segment_size);
    set_le32(h + H_UNITS, std::uint32_t(units.size()));
    set_le32(h + H_FLAGS, 0);
    set_le64(h + H_RECORDS, header_at + HEADER_SIZE);
    set_le64(h + H_CODE, layout.text_addr);
    set_le64(h + H_CODE_SIZE, spec.text.size());
    set_le64(h + H_TABLES, tables_at);
    set_le64(h + H_TABLES_SIZE, tables);
    std::memcpy(h + H_CERTIFICATE, info.certificate.data(), 32);
    std::memcpy(h + H_GENERATOR, info.generator.data(), info.generator.size());
    std::memcpy(h + H_FINGERPRINT, info.fingerprint.data(), info.fingerprint.size());

    std::size_t t = records;
    for (std::size_t n = 0; n < order.size(); n++) {
        const Unit &u = units[order[n]];
        std::uint8_t *r = h + HEADER_SIZE + RECORD_SIZE * n;
        set_le64(r + R_INDEX, u.index);
        std::memcpy(r + R_DIGEST, u.digest.data(), 16);
        set_le64(r + R_CODE, layout.text_addr + code_at[order[n]]);
        set_le32(r + R_CODE_SIZE, u.code_size);
        set_le32(r + R_NLINKS, u.nlinks);
        set_le32(r + R_NICS, u.nics);
        set_le32(r + R_NEXITS, u.nexits);
        set_le64(r + R_COLD, u.cold_size ? layout.text_addr + cold_at[order[n]] : 0);
        set_le32(r + R_COLD_SIZE, u.cold_size);
        set_le32(r + R_NRELOCS, u.nrelocs);
        set_le64(r + R_ENTRIES, header_at + t);
        for (std::size_t i = 0; i < PAGE_WORDS; i++) {
            // a cold entry moves with the cold part
            std::int32_t e = std::int32_t(get_le32(u.entries + 4 * i));
            std::uint64_t off = 0;
            if (e && entry_part(u, e, &off) == 1)
                e = std::int32_t(e + moved[order[n]]);
            set_le32(h + t + 4 * i, std::uint32_t(e));
        }
        t += ENTRIES_SIZE;
        set_le64(r + R_TABLES, header_at + t);
        if (u.nlinks)
            std::memcpy(h + t, u.links, 8 * std::size_t(u.nlinks));
        t += 8 * std::size_t(u.nlinks);
        if (u.nexits)
            std::memcpy(h + t, u.exits, 8 * std::size_t(u.nexits));
        t += 8 * std::size_t(u.nexits);
        if (u.nrelocs)
            std::memcpy(h + t, u.relocs, 4 * std::size_t(u.nrelocs));
        t += 4 * std::size_t(u.nrelocs);
        t = align_up(t, 8);
    }
    macho::DylibLayout final_layout;
    if (!macho::write_dylib(spec, out, &final_layout, error))
        return false;
    if (final_layout.const_addr != layout.const_addr || final_layout.text_addr != layout.text_addr) {
        error = "pack: the dylib's layout moved";
        return false;
    }
    return true;
}

bool read_header(const std::uint8_t *h, std::uint64_t header_offset, std::uint64_t size, Info &info,
                 std::string &error)
{
    info = Info{};
    if (!h || header_offset % 8 || !inside(header_offset, HEADER_SIZE, 0, size)) {
        error = "pack: no room for the header";
        return false;
    }
    if (std::memcmp(h, MAGIC, sizeof(MAGIC)) != 0) {
        error = "pack: not a native-code pack (magic)";
        return false;
    }
    info.format = get_le32(h + H_FORMAT);
    if (info.format != FORMAT || get_le32(h + H_HEADER_SIZE) != HEADER_SIZE || get_le32(h + H_FLAGS) != 0) {
        error = "pack: format " + std::to_string(info.format) + ", this reader knows " + std::to_string(FORMAT);
        return false;
    }
    info.unit_abi = get_le32(h + H_UNIT_ABI);
    info.map = get_le32(h + H_MAP);
    info.map_hash = get_le64(h + H_MAP_HASH);
    info.profile_hash = get_le64(h + H_PROFILE_HASH);
    info.hwcap = get_le64(h + H_HWCAP);
    info.hwcap2 = get_le64(h + H_HWCAP2);
    info.midr = get_le64(h + H_MIDR);
    info.ctr = get_le64(h + H_CTR);
    info.dczid = get_le64(h + H_DCZID);
    info.created = std::int64_t(get_le64(h + H_CREATED));
    info.sequence = get_le64(h + H_SEQUENCE);
    info.units = get_le32(h + H_UNITS);
    std::memcpy(info.certificate.data(), h + H_CERTIFICATE, 32);
    if (!field_string(h + H_GENERATOR, GENERATOR_SIZE, info.generator) ||
        !field_string(h + H_FINGERPRINT, FINGERPRINT_SIZE, info.fingerprint)) {
        error = "pack: the generator or fingerprint field is not a printable string";
        return false;
    }
    const std::uint64_t image = get_le64(h + H_IMAGE_SIZE);
    if (get_le64(h + H_HEADER_OFFSET) != header_offset || image > size || !inside(header_offset, HEADER_SIZE, 0, image)) {
        error = "pack: the header is not where it says or the image is shorter than it says";
        return false;
    }
    if (!info.units || info.units > MAX_UNITS || get_le64(h + H_RECORDS) != header_offset + HEADER_SIZE ||
        !inside(header_offset + HEADER_SIZE, std::uint64_t(info.units) * RECORD_SIZE, 0, image)) {
        error = "pack: the unit records do not fit";
        return false;
    }
    return true;
}

bool read(const std::uint8_t *base, std::size_t size, std::uint64_t header_offset, Info &info,
          std::vector<Unit> *units, std::string &error)
{
    if (units)
        units->clear();
    if (!base || !read_header(base + std::min<std::uint64_t>(header_offset, size), header_offset, size, info, error))
        return false;
    const std::uint8_t *h = base + header_offset;
    const std::uint64_t image = get_le64(h + H_IMAGE_SIZE);
    const std::uint64_t records = get_le64(h + H_RECORDS), code = get_le64(h + H_CODE),
                        code_size = get_le64(h + H_CODE_SIZE), tables = get_le64(h + H_TABLES),
                        tables_size = get_le64(h + H_TABLES_SIZE);
    if (code % 16 || !inside(code, code_size, 0, image) || tables % 8 || !inside(tables, tables_size, 0, image)) {
        error = "pack: the code or the tables do not fit";
        return false;
    }
    std::vector<Unit> view;
    view.reserve(info.units);
    for (std::uint32_t n = 0; n < info.units; n++) {
        const std::uint8_t *r = base + records + RECORD_SIZE * n;
        Unit u;
        u.index = get_le64(r + R_INDEX);
        std::memcpy(u.digest.data(), r + R_DIGEST, 16);
        const std::uint64_t c = get_le64(r + R_CODE), e = get_le64(r + R_ENTRIES), t = get_le64(r + R_TABLES),
                            cold = get_le64(r + R_COLD);
        u.code_size = get_le32(r + R_CODE_SIZE);
        u.nlinks = get_le32(r + R_NLINKS);
        u.nics = get_le32(r + R_NICS);
        u.nexits = get_le32(r + R_NEXITS);
        u.cold_size = get_le32(r + R_COLD_SIZE);
        u.nrelocs = get_le32(r + R_NRELOCS);
        bool zero = true;
        for (std::size_t k = R_RESERVED; k < RECORD_SIZE; k++)
            zero = zero && r[k] == 0;
        if (c % 4 || !inside(c, u.code_size, code, code + code_size) || cold % 4 || (!cold) != (u.cold_size == 0) ||
            (cold && !inside(cold, u.cold_size, code, code + code_size)) || !zero) {
            error = "pack: unit " + std::to_string(n) + "'s code lies outside the code";
            return false;
        }
        if (u.nlinks > MAX_SLOTS || u.nexits > MAX_SLOTS || u.nrelocs > MAX_RELOCS || e % 4 ||
            !inside(e, ENTRIES_SIZE, tables, tables + tables_size) || t % 4 ||
            !inside(t, 8 * std::uint64_t(u.nlinks) + 8 * std::uint64_t(u.nexits) + 4 * std::uint64_t(u.nrelocs), tables,
                    tables + tables_size)) {
            error = "pack: unit " + std::to_string(n) + "'s tables lie outside the tables";
            return false;
        }
        u.code = base + c;
        u.entries = base + e;
        u.links = u.nlinks ? base + t : nullptr;
        u.exits = u.nexits ? base + t + 8 * std::uint64_t(u.nlinks) : nullptr;
        u.relocs = u.nrelocs ? base + t + 8 * std::uint64_t(u.nlinks) + 8 * std::uint64_t(u.nexits) : nullptr;
        u.cold = cold ? base + cold : nullptr;
        u.cold_delta = cold ? std::int64_t(cold) - std::int64_t(c) : 0;
        if (!check_unit(u, error)) {
            error = "pack: unit " + std::to_string(n) + ": " + error;
            return false;
        }
        if (!view.empty() && !less(view.back(), u)) {
            error = "pack: the units are not sorted by index and digest";
            return false;
        }
        info.code_bytes += std::uint64_t(u.code_size) + u.cold_size;
        view.push_back(u);
    }
    if (units)
        *units = std::move(view);
    return true;
}

bool header_offset(const std::uint8_t *head, std::size_t len, std::uint64_t &offset, std::string &error)
{
    if (len < 32 || get_le32(head) != macho::HEADER_MAGIC_64 || get_le32(head + 4) != macho::CPU_ARM64 ||
        get_le32(head + 12) != macho::FILE_DYLIB) {
        error = "pack: not an arm64 dylib";
        return false;
    }
    const std::uint32_t ncmds = get_le32(head + 16), sizeofcmds = get_le32(head + 20);
    if (std::size_t(sizeofcmds) > len - 32) {
        error = "pack: the load commands do not fit";
        return false;
    }
    std::size_t off = 32;
    for (std::uint32_t i = 0; i < ncmds; i++) {
        if (off + 8 > 32 + std::size_t(sizeofcmds)) {
            error = "pack: load commands cut short";
            return false;
        }
        const std::uint32_t cmd = get_le32(head + off), cmdsize = get_le32(head + off + 4);
        if (cmdsize < 8 || cmdsize % 8 || off + cmdsize > 32 + std::size_t(sizeofcmds)) {
            error = "pack: a malformed load command";
            return false;
        }
        if (cmd == macho::CMD_SEGMENT_64 && cmdsize >= 72 &&
            std::memcmp(head + off + 8, "__TEXT\0\0\0\0\0\0\0\0\0\0", 16) == 0) {
            if (get_le64(head + off + 24) != 0 || get_le64(head + off + 40) != 0) {
                error = "pack: __TEXT does not start the file";
                return false;
            }
            const std::uint32_t nsects = get_le32(head + off + 64);
            if (72 + std::uint64_t(nsects) * 80 > cmdsize) {
                error = "pack: a malformed __TEXT";
                return false;
            }
            for (std::uint32_t k = 0; k < nsects; k++) {
                const std::uint8_t *sect = head + off + 72 + 80 * k;
                if (std::memcmp(sect, "__const\0\0\0\0\0\0\0\0\0", 16) == 0) {
                    offset = get_le32(sect + 48);
                    return true;
                }
            }
        }
        off += cmdsize;
    }
    error = "pack: no __TEXT,__const";
    return false;
}

bool read_file(const Bytes &file, Info &info, std::vector<Unit> *units, std::string &error)
{
    macho::Image img;
    if (!macho::parse(file, img, error)) {
        error = "pack: " + error;
        return false;
    }
    const macho::Segment *text = img.segment("__TEXT");
    if (img.filetype != macho::FILE_DYLIB || !text || text->vmaddr != 0 || text->fileoff != 0 ||
        text->filesize > file.size()) {
        error = "pack: not a dylib whose __TEXT starts its file";
        return false;
    }
    const auto at = macho::lookup_export(file, img, EXPORT);
    if (!at) {
        error = "pack: no _van_native_pack export";
        return false;
    }
    return read(file.data(), std::size_t(std::min(text->filesize, text->vmsize)), *at, info, units, error);
}

bool read_loaded(const void *mach_header, const void *header, Info &info, std::vector<Unit> *units,
                 std::string &error)
{
    const auto *base = static_cast<const std::uint8_t *>(mach_header);
    const auto *at = static_cast<const std::uint8_t *>(header);
    if (!base || !at || at < base || get_le32(base) != macho::HEADER_MAGIC_64 ||
        get_le32(base + 4) != macho::CPU_ARM64 || get_le32(base + 12) != macho::FILE_DYLIB) {
        error = "pack: not a loaded arm64 dylib";
        return false;
    }
    const std::uint32_t ncmds = get_le32(base + 16), sizeofcmds = get_le32(base + 20);
    if (sizeofcmds > 0x10000) {
        error = "pack: load commands larger than 64 KiB";
        return false;
    }
    std::uint64_t vmsize = 0;
    std::size_t off = 32;
    for (std::uint32_t i = 0; i < ncmds; i++) {
        if (off + 8 > 32 + std::size_t(sizeofcmds)) {
            error = "pack: load commands cut short";
            return false;
        }
        const std::uint32_t cmd = get_le32(base + off), cmdsize = get_le32(base + off + 4);
        if (cmdsize < 8 || cmdsize % 8 || off + cmdsize > 32 + std::size_t(sizeofcmds)) {
            error = "pack: a malformed load command";
            return false;
        }
        if (cmd == macho::CMD_SEGMENT_64 && cmdsize >= 72 &&
            std::memcmp(base + off + 8, "__TEXT\0\0\0\0\0\0\0\0\0\0", 16) == 0) {
            if (get_le64(base + off + 24) != 0 || get_le64(base + off + 40) != 0) {
                error = "pack: __TEXT does not start the image";
                return false;
            }
            vmsize = get_le64(base + off + 32);
        }
        off += cmdsize;
    }
    if (!vmsize || std::uint64_t(at - base) >= vmsize) {
        error = "pack: the header lies outside __TEXT";
        return false;
    }
    return read(base, std::size_t(vmsize), std::uint64_t(at - base), info, units, error);
}

bool set_certificate(Bytes &file, const std::array<std::uint8_t, 32> &sha256, std::string &error)
{
    Info info;
    if (!read_file(file, info, nullptr, error))
        return false;
    macho::Image img;
    if (!macho::parse(file, img, error))
        return false;
    const auto at = macho::lookup_export(file, img, EXPORT);
    if (!at) {
        error = "pack: no _van_native_pack export";
        return false;
    }
    std::memcpy(file.data() + *at + H_CERTIFICATE, sha256.data(), 32);
    return true;
}

Mismatch compare(const Info &pack, const Info &expect)
{
    if (pack.format != expect.format)
        return Mismatch::Format;
    if (pack.unit_abi != expect.unit_abi)
        return Mismatch::UnitAbi;
    if (pack.map != expect.map || pack.map_hash != expect.map_hash)
        return Mismatch::Map;
    if (pack.profile_hash != expect.profile_hash || pack.hwcap != expect.hwcap || pack.hwcap2 != expect.hwcap2 ||
        pack.midr != expect.midr || pack.ctr != expect.ctr || pack.dczid != expect.dczid)
        return Mismatch::Profile;
    if (pack.fingerprint != expect.fingerprint)
        return Mismatch::Fingerprint;
    if (pack.generator != expect.generator)
        return Mismatch::Generator;
    if (pack.certificate != expect.certificate)
        return Mismatch::Certificate;
    return Mismatch::None;
}

const char *mismatch_text(Mismatch m)
{
    switch (m) {
    case Mismatch::None:
        return "matches";
    case Mismatch::Format:
        return "another pack format";
    case Mismatch::UnitAbi:
        return "another unit ABI version";
    case Mismatch::Map:
        return "another register map";
    case Mismatch::Profile:
        return "another CPU profile";
    case Mismatch::Fingerprint:
        return "another image (build fingerprint)";
    case Mismatch::Generator:
        return "another generator";
    case Mismatch::Certificate:
        return "another signing certificate";
    }
    return "unknown";
}

} // namespace van::pack::native
