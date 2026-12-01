// SPDX-License-Identifier: GPL-2.0-or-later
//
// The image this writes, in file order (every segment 16 KiB aligned):
//
//   __TEXT     r-x  header, load commands, __text, __const
//   __LINKEDIT r--  chained fixups (a header and empty segment starts: no
//                   fixup), export trie, symbol table (the exports), strings
//
// Load commands: LC_SEGMENT_64 __TEXT and __LINKEDIT, LC_ID_DYLIB,
// LC_DYLD_CHAINED_FIXUPS, LC_DYLD_EXPORTS_TRIE, LC_SYMTAB, LC_DYSYMTAB,
// LC_UUID, LC_BUILD_VERSION, LC_LOAD_DYLIB libSystem (optional); the signer
// appends LC_CODE_SIGNATURE. The same shape as what Apple's linker emits for a
// dylib without fixups (observed with otool -l and dyld_info).
#include "macho.h"

#include <algorithm>
#include <cstring>

#include "sha256.h"

namespace van::pack::macho {

namespace {

void put_name16(Bytes &b, std::string_view name)
{
    char buf[16] = {};
    std::memcpy(buf, name.data(), std::min<std::size_t>(name.size(), 16));
    put_bytes(b, buf, 16);
}

struct TrieNode {
    std::vector<std::pair<std::string, std::size_t>> edges;
    bool terminal = false;
    std::uint64_t address = 0;
    std::uint64_t offset = 0;
};

std::size_t common_prefix(std::string_view a, std::string_view b)
{
    std::size_t n = 0;
    while (n < a.size() && n < b.size() && a[n] == b[n])
        n++;
    return n;
}

void trie_insert(std::vector<TrieNode> &nodes, std::string_view name, std::uint64_t address)
{
    std::size_t node = 0;
    std::string rest(name);
    while (true) {
        if (rest.empty()) {
            nodes[node].terminal = true;
            nodes[node].address = address;
            return;
        }
        bool moved = false;
        for (std::size_t e = 0; e < nodes[node].edges.size(); e++) {
            std::string label = nodes[node].edges[e].first;
            std::size_t child = nodes[node].edges[e].second;
            std::size_t c = common_prefix(label, rest);
            if (c == 0)
                continue;
            if (c == label.size()) {
                node = child;
                rest.erase(0, c);
                moved = true;
                break;
            }
            // split the edge at the common prefix
            std::size_t mid = nodes.size();
            nodes.push_back({});
            nodes[mid].edges.emplace_back(label.substr(c), child);
            nodes[node].edges[e] = {label.substr(0, c), mid};
            node = mid;
            rest.erase(0, c);
            moved = true;
            break;
        }
        if (moved)
            continue;
        std::size_t leaf = nodes.size();
        nodes.push_back({});
        nodes[leaf].terminal = true;
        nodes[leaf].address = address;
        nodes[node].edges.emplace_back(rest, leaf);
        return;
    }
}

void trie_order(const std::vector<TrieNode> &nodes, std::size_t n, std::vector<std::size_t> &order)
{
    order.push_back(n);
    for (const auto &[label, child] : nodes[n].edges)
        trie_order(nodes, child, order);
}

std::size_t terminal_info_size(const TrieNode &n)
{
    // flags (0: a regular symbol) and the address, both ULEB128
    return n.terminal ? uleb_size(0) + uleb_size(n.address) : 0;
}

} // namespace

Bytes export_trie(std::vector<std::pair<std::string, std::uint64_t>> symbols)
{
    std::sort(symbols.begin(), symbols.end());
    std::vector<TrieNode> nodes(1);
    for (const auto &[name, address] : symbols)
        trie_insert(nodes, name, address);
    std::vector<std::size_t> order;
    trie_order(nodes, 0, order);
    // the offsets' ULEB128 sizes change the nodes' sizes: settle them
    for (bool changed = true; changed;) {
        changed = false;
        std::uint64_t off = 0;
        for (std::size_t n : order) {
            if (nodes[n].offset != off) {
                nodes[n].offset = off;
                changed = true;
            }
            std::size_t info = terminal_info_size(nodes[n]);
            std::size_t size = uleb_size(info) + info + 1;
            for (const auto &[label, child] : nodes[n].edges)
                size += label.size() + 1 + uleb_size(nodes[child].offset);
            off += size;
        }
    }
    Bytes out;
    for (std::size_t n : order) {
        std::size_t info = terminal_info_size(nodes[n]);
        put_uleb(out, info);
        if (nodes[n].terminal) {
            put_uleb(out, 0);
            put_uleb(out, nodes[n].address);
        }
        out.push_back(std::uint8_t(nodes[n].edges.size()));
        for (const auto &[label, child] : nodes[n].edges) {
            put_cstr(out, label);
            put_uleb(out, nodes[child].offset);
        }
    }
    pad_to(out, 8);
    return out;
}

bool write_dylib(const DylibSpec &spec, Bytes &out, DylibLayout *layout, std::string &error)
{
    if (spec.text.empty()) {
        error = "dylib: no code";
        return false;
    }
    if (spec.install_name.empty()) {
        error = "dylib: no install name";
        return false;
    }
    if (spec.exports.size() > 255) {
        error = "dylib: too many exports";
        return false;
    }
    for (const Export &e : spec.exports) {
        if (e.name.empty() || e.offset >= (e.in_const ? spec.rodata.size() : spec.text.size())) {
            error = "dylib: export " + e.name + " is outside its section";
            return false;
        }
    }
    const bool has_const = !spec.rodata.empty();
    const std::uint32_t nsects = has_const ? 2 : 1;
    const std::string libsystem = "/usr/lib/libSystem.B.dylib";

    auto dylib_cmdsize = [](const std::string &name) { return std::uint32_t(align_up(24 + name.size() + 1, 8)); };
    std::uint32_t sizeofcmds = (72 + 80 * nsects) + 72 + dylib_cmdsize(spec.install_name) + 16 + 16 + 24 + 80 +
                               24 + 24 + (spec.link_libsystem ? dylib_cmdsize(libsystem) : 0);
    std::uint32_t ncmds = 9 + (spec.link_libsystem ? 1 : 0);

    // room after the load commands for LC_CODE_SIGNATURE, which the signer adds
    const std::uint64_t text_off = align_up(32 + sizeofcmds + 16, 16);
    const std::uint64_t const_off = align_up(text_off + spec.text.size(), 16);
    const std::uint64_t text_end = has_const ? const_off + spec.rodata.size() : text_off + spec.text.size();
    const std::uint64_t text_seg = align_up(text_end, SEGMENT_ALIGN);

    // __LINKEDIT's contents
    std::vector<Export> exports = spec.exports;
    std::sort(exports.begin(), exports.end(), [](const Export &a, const Export &b) { return a.name < b.name; });
    auto address = [&](const Export &e) { return (e.in_const ? const_off : text_off) + e.offset; };
    Bytes fixups;
    {
        // dyld_chained_fixups_header: version 0, starts at 0x20, no imports
        // (format 1) and no symbols; starts_in_image: one empty entry per segment
        const std::uint32_t starts = 0x20, imports = starts + 4 + 4 * 2;
        put_le32(fixups, 0);
        put_le32(fixups, starts);
        put_le32(fixups, imports);
        put_le32(fixups, imports);
        put_le32(fixups, 0);
        put_le32(fixups, 1);
        put_le32(fixups, 0);
        pad_to(fixups, starts);
        put_le32(fixups, 2);
        put_le32(fixups, 0);
        put_le32(fixups, 0);
        pad_to(fixups, 8);
    }
    std::vector<std::pair<std::string, std::uint64_t>> symbols;
    for (const Export &e : exports)
        symbols.emplace_back(e.name, address(e));
    Bytes trie = export_trie(symbols);
    Bytes strtab;
    strtab.push_back(' ');
    strtab.push_back(0);
    Bytes symtab;
    for (const Export &e : exports) {
        put_le32(symtab, std::uint32_t(strtab.size()));
        put_u8(symtab, SYM_SECT | SYM_EXT);
        put_u8(symtab, e.in_const ? 2 : 1);
        put_le16(symtab, 0);
        put_le64(symtab, address(e));
        put_cstr(strtab, e.name);
    }

    const std::uint64_t le_off = text_seg;
    const std::uint64_t fixups_off = le_off;
    const std::uint64_t trie_off = fixups_off + fixups.size();
    const std::uint64_t symtab_off = trie_off + trie.size();
    const std::uint64_t strtab_off = symtab_off + symtab.size();
    // __LINKEDIT ends 16-byte aligned: the signature starts there
    while ((strtab_off + strtab.size()) % 16)
        strtab.push_back(0);
    const std::uint64_t le_size = strtab_off + strtab.size() - le_off;
    if (le_off + le_size > 0xffffffffu) {
        error = "dylib: larger than 4 GiB";
        return false;
    }

    Bytes cmds;
    // __TEXT
    put_le32(cmds, CMD_SEGMENT_64);
    put_le32(cmds, 72 + 80 * nsects);
    put_name16(cmds, "__TEXT");
    put_le64(cmds, 0);
    put_le64(cmds, text_seg);
    put_le64(cmds, 0);
    put_le64(cmds, text_seg);
    put_le32(cmds, SEG_READ | SEG_EXECUTE);
    put_le32(cmds, SEG_READ | SEG_EXECUTE);
    put_le32(cmds, nsects);
    put_le32(cmds, 0);
    auto section = [&](std::string_view name, std::uint64_t off, std::uint64_t size, std::uint32_t align,
                       std::uint32_t flags) {
        put_name16(cmds, name);
        put_name16(cmds, "__TEXT");
        put_le64(cmds, off);
        put_le64(cmds, size);
        put_le32(cmds, std::uint32_t(off));
        put_le32(cmds, align);
        put_le32(cmds, 0);
        put_le32(cmds, 0);
        put_le32(cmds, flags);
        put_le32(cmds, 0);
        put_le32(cmds, 0);
        put_le32(cmds, 0);
    };
    section("__text", text_off, spec.text.size(), 4, SECT_PURE_INSTRUCTIONS | SECT_SOME_INSTRUCTIONS);
    if (has_const)
        section("__const", const_off, spec.rodata.size(), 4, 0);
    // __LINKEDIT
    put_le32(cmds, CMD_SEGMENT_64);
    put_le32(cmds, 72);
    put_name16(cmds, "__LINKEDIT");
    put_le64(cmds, text_seg);
    put_le64(cmds, align_up(le_size, SEGMENT_ALIGN));
    put_le64(cmds, le_off);
    put_le64(cmds, le_size);
    put_le32(cmds, SEG_READ);
    put_le32(cmds, SEG_READ);
    put_le32(cmds, 0);
    put_le32(cmds, 0);
    auto dylib = [&](std::uint32_t cmd, const std::string &name, std::uint32_t timestamp, std::uint32_t current,
                     std::uint32_t compat) {
        std::size_t start = cmds.size();
        put_le32(cmds, cmd);
        put_le32(cmds, dylib_cmdsize(name));
        put_le32(cmds, 24);
        put_le32(cmds, timestamp);
        put_le32(cmds, current);
        put_le32(cmds, compat);
        put_cstr(cmds, name);
        while (cmds.size() - start < dylib_cmdsize(name))
            cmds.push_back(0);
    };
    dylib(CMD_ID_DYLIB, spec.install_name, 1, version(1, 0), version(1, 0));
    put_le32(cmds, CMD_DYLD_CHAINED_FIXUPS);
    put_le32(cmds, 16);
    put_le32(cmds, std::uint32_t(fixups_off));
    put_le32(cmds, std::uint32_t(fixups.size()));
    put_le32(cmds, CMD_DYLD_EXPORTS_TRIE);
    put_le32(cmds, 16);
    put_le32(cmds, std::uint32_t(trie_off));
    put_le32(cmds, std::uint32_t(trie.size()));
    put_le32(cmds, CMD_SYMTAB);
    put_le32(cmds, 24);
    put_le32(cmds, std::uint32_t(symtab_off));
    put_le32(cmds, std::uint32_t(exports.size()));
    put_le32(cmds, std::uint32_t(strtab_off));
    put_le32(cmds, std::uint32_t(strtab.size()));
    put_le32(cmds, CMD_DYSYMTAB);
    put_le32(cmds, 80);
    // ilocalsym nlocalsym iextdefsym nextdefsym iundefsym nundefsym, then
    // the toc, module, reference, indirect and relocation tables (none)
    const std::uint32_t dys[18] = {0, 0, 0, std::uint32_t(exports.size()), std::uint32_t(exports.size()), 0};
    for (std::uint32_t v : dys)
        put_le32(cmds, v);
    // LC_UUID: a name-based UUID (RFC 9562 version 8) from the image's contents
    {
        Sha256 h;
        h.update(spec.text);
        h.update(spec.rodata);
        for (const Export &e : exports) {
            h.update(e.name.data(), e.name.size() + 1);
            std::uint8_t a[8];
            set_le64(a, address(e));
            h.update(a, 8);
        }
        h.update(spec.install_name.data(), spec.install_name.size());
        Digest d = h.finish();
        d[6] = std::uint8_t((d[6] & 0x0f) | 0x80);
        d[8] = std::uint8_t((d[8] & 0x3f) | 0x80);
        put_le32(cmds, CMD_UUID);
        put_le32(cmds, 24);
        put_bytes(cmds, d.data(), 16);
    }
    put_le32(cmds, CMD_BUILD_VERSION);
    put_le32(cmds, 24);
    put_le32(cmds, std::uint32_t(spec.platform));
    put_le32(cmds, spec.min_os);
    put_le32(cmds, spec.sdk);
    put_le32(cmds, 0);
    if (spec.link_libsystem)
        dylib(CMD_LOAD_DYLIB, libsystem, 2, version(1, 0), version(1, 0));
    if (cmds.size() != sizeofcmds) {
        error = "dylib: load command size mismatch";
        return false;
    }

    out.assign(le_off + le_size, 0);
    std::uint8_t *p = out.data();
    set_le32(p + 0, HEADER_MAGIC_64);
    set_le32(p + 4, CPU_ARM64);
    set_le32(p + 8, CPU_ARM64_ALL);
    set_le32(p + 12, FILE_DYLIB);
    set_le32(p + 16, ncmds);
    set_le32(p + 20, sizeofcmds);
    set_le32(p + 24, FLAG_NOUNDEFS | FLAG_DYLDLINK | FLAG_TWOLEVEL | FLAG_NO_REEXPORTED_DYLIBS);
    set_le32(p + 28, 0);
    std::memcpy(p + 32, cmds.data(), cmds.size());
    std::memcpy(p + text_off, spec.text.data(), spec.text.size());
    if (has_const)
        std::memcpy(p + const_off, spec.rodata.data(), spec.rodata.size());
    std::memcpy(p + fixups_off, fixups.data(), fixups.size());
    std::memcpy(p + trie_off, trie.data(), trie.size());
    if (!symtab.empty())
        std::memcpy(p + symtab_off, symtab.data(), symtab.size());
    std::memcpy(p + strtab_off, strtab.data(), strtab.size());
    if (layout) {
        layout->text_addr = text_off;
        layout->const_addr = has_const ? const_off : 0;
        layout->text_segment_size = text_seg;
    }
    return true;
}

// ---- reading ------------------------------------------------------------------------

const Segment *Image::segment(std::string_view name) const
{
    for (const Segment &s : segments)
        if (s.name == name)
            return &s;
    return nullptr;
}

bool parse(const Bytes &image, Image &out, std::string &error)
{
    out = Image{};
    if (image.size() < 32 || get_le32(image.data()) != HEADER_MAGIC_64) {
        error = "Mach-O: not a 64-bit image";
        return false;
    }
    const std::uint8_t *p = image.data();
    if (get_le32(p + 4) != CPU_ARM64) {
        error = "Mach-O: not arm64";
        return false;
    }
    out.filetype = get_le32(p + 12);
    out.ncmds = get_le32(p + 16);
    out.sizeofcmds = get_le32(p + 20);
    out.flags = get_le32(p + 24);
    if (32 + std::uint64_t(out.sizeofcmds) > image.size()) {
        error = "Mach-O: load commands past the end";
        return false;
    }
    out.first_section_offset = image.size();
    std::size_t off = 32;
    const std::size_t end = 32 + out.sizeofcmds;
    for (std::uint32_t i = 0; i < out.ncmds; i++) {
        if (off + 8 > end) {
            error = "Mach-O: truncated load command";
            return false;
        }
        std::uint32_t cmd = get_le32(p + off), size = get_le32(p + off + 4);
        if (size < 8 || size % 8 || off + size > end) {
            error = "Mach-O: malformed load command";
            return false;
        }
        const std::uint8_t *c = p + off;
        auto cstr_at = [&](std::uint32_t name_off) {
            if (name_off >= size)
                return std::string();
            const char *s = reinterpret_cast<const char *>(c + name_off);
            return std::string(s, strnlen(s, size - name_off));
        };
        switch (cmd) {
        case CMD_SEGMENT_64: {
            if (size < 72)
                return error = "Mach-O: short segment command", false;
            Segment s;
            s.name = std::string(reinterpret_cast<const char *>(c + 8), strnlen(reinterpret_cast<const char *>(c + 8), 16));
            s.vmaddr = get_le64(c + 24);
            s.vmsize = get_le64(c + 32);
            s.fileoff = get_le64(c + 40);
            s.filesize = get_le64(c + 48);
            s.maxprot = get_le32(c + 56);
            s.initprot = get_le32(c + 60);
            s.nsects = get_le32(c + 64);
            s.command_offset = off;
            if (72 + 80 * std::uint64_t(s.nsects) > size)
                return error = "Mach-O: sections past their command", false;
            for (std::uint32_t k = 0; k < s.nsects; k++) {
                const std::uint8_t *sec = c + 72 + 80 * k;
                std::uint32_t soff = get_le32(sec + 48);
                if (soff && get_le64(sec + 40))
                    out.first_section_offset = std::min<std::size_t>(out.first_section_offset, soff);
            }
            if (s.fileoff + s.filesize > image.size())
                return error = "Mach-O: segment " + s.name + " past the end of the file", false;
            out.segments.push_back(std::move(s));
            break;
        }
        case CMD_CODE_SIGNATURE:
            out.code_signature_command = off;
            out.signature_offset = get_le32(c + 8);
            out.signature_size = get_le32(c + 12);
            break;
        case CMD_BUILD_VERSION:
            out.platform = get_le32(c + 8);
            out.min_os = get_le32(c + 12);
            out.sdk = get_le32(c + 16);
            break;
        case CMD_DYLD_EXPORTS_TRIE:
            out.exports_offset = get_le32(c + 8);
            out.exports_size = get_le32(c + 12);
            break;
        case CMD_ID_DYLIB:
            out.install_name = cstr_at(get_le32(c + 8));
            break;
        case CMD_LOAD_DYLIB:
            out.dylibs.push_back(cstr_at(get_le32(c + 8)));
            break;
        case CMD_UUID:
            std::memcpy(out.uuid.data(), c + 8, 16);
            break;
        default:
            break;
        }
        off += size;
    }
    if (out.code_signature_command &&
        std::uint64_t(out.signature_offset) + out.signature_size > image.size()) {
        error = "Mach-O: code signature past the end of the file";
        return false;
    }
    return true;
}

std::optional<std::uint64_t> lookup_export(const Bytes &image, const Image &info, std::string_view name)
{
    if (!info.exports_size || std::uint64_t(info.exports_offset) + info.exports_size > image.size())
        return std::nullopt;
    const std::uint8_t *trie = image.data() + info.exports_offset;
    const std::size_t size = info.exports_size;
    auto uleb = [&](std::size_t &pos, std::uint64_t &v) {
        v = 0;
        for (int shift = 0; pos < size && shift < 64; shift += 7) {
            std::uint8_t b = trie[pos++];
            v |= std::uint64_t(b & 0x7f) << shift;
            if (!(b & 0x80))
                return true;
        }
        return false;
    };
    std::size_t node = 0;
    for (int steps = 0; steps < 256; steps++) {
        std::size_t pos = node;
        std::uint64_t term = 0;
        if (!uleb(pos, term))
            return std::nullopt;
        if (name.empty()) {
            std::uint64_t flags = 0, addr = 0;
            if (!term || !uleb(pos, flags) || !uleb(pos, addr))
                return std::nullopt;
            return addr;
        }
        pos += term;
        if (pos >= size)
            return std::nullopt;
        std::uint8_t children = trie[pos++];
        bool found = false;
        for (std::uint8_t k = 0; k < children && !found; k++) {
            const char *label = reinterpret_cast<const char *>(trie + pos);
            std::size_t len = strnlen(label, size - pos);
            pos += len + 1;
            std::uint64_t child = 0;
            if (!uleb(pos, child))
                return std::nullopt;
            if (name.substr(0, len) == std::string_view(label, len)) {
                name.remove_prefix(len);
                node = child;
                found = true;
            }
        }
        if (!found)
            return std::nullopt;
    }
    return std::nullopt;
}

} // namespace van::pack::macho
