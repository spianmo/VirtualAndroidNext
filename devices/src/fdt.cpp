// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/fdt.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace van::devices {
namespace {

constexpr uint32_t kTokenBeginNode = 1;
constexpr uint32_t kTokenEndNode = 2;
constexpr uint32_t kTokenProp = 3;
constexpr uint32_t kTokenNop = 4;
constexpr uint32_t kTokenEnd = 9;
constexpr uint32_t kHeaderSize = 40;     // version 17: ends with size_dt_struct
constexpr uint32_t kHeaderSizeV16 = 36;  // version 16: no size_dt_struct
constexpr unsigned kMaxDepth = 64;

void put_be32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void put_be64(std::vector<uint8_t>& out, uint64_t v)
{
    put_be32(out, static_cast<uint32_t>(v >> 32));
    put_be32(out, static_cast<uint32_t>(v));
}

void set_be32(std::vector<uint8_t>& out, size_t at, uint32_t v)
{
    out[at] = static_cast<uint8_t>(v >> 24);
    out[at + 1] = static_cast<uint8_t>(v >> 16);
    out[at + 2] = static_cast<uint8_t>(v >> 8);
    out[at + 3] = static_cast<uint8_t>(v);
}

uint32_t get_be32(const uint8_t* p)
{
    return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
}

uint64_t get_be64(const uint8_t* p)
{
    return (uint64_t{get_be32(p)} << 32) | get_be32(p + 4);
}

void pad4(std::vector<uint8_t>& out)
{
    while (out.size() % 4) out.push_back(0);
}

std::vector<uint8_t> cells_bytes(std::span<const uint32_t> cells)
{
    std::vector<uint8_t> v;
    v.reserve(cells.size() * 4);
    for (uint32_t c : cells) put_be32(v, c);
    return v;
}

class Writer {
public:
    std::vector<uint8_t> structure;
    std::vector<uint8_t> strings;

    uint32_t string_offset(const std::string& name)
    {
        auto it = offsets_.find(name);
        if (it != offsets_.end()) return it->second;
        const auto off = static_cast<uint32_t>(strings.size());
        strings.insert(strings.end(), name.begin(), name.end());
        strings.push_back(0);
        offsets_.emplace(name, off);
        return off;
    }

    void node(const FdtNode& n)
    {
        put_be32(structure, kTokenBeginNode);
        structure.insert(structure.end(), n.name().begin(), n.name().end());
        structure.push_back(0);
        pad4(structure);
        for (const FdtProperty& p : n.props()) {
            put_be32(structure, kTokenProp);
            put_be32(structure, static_cast<uint32_t>(p.value.size()));
            put_be32(structure, string_offset(p.name));
            structure.insert(structure.end(), p.value.begin(), p.value.end());
            pad4(structure);
        }
        for (const auto& c : n.children()) node(*c);
        put_be32(structure, kTokenEndNode);
    }

private:
    std::map<std::string, uint32_t> offsets_;
};

bool fail(std::string* error, const char* why)
{
    if (error) *error = why;
    return false;
}

class Reader {
public:
    Reader(const uint8_t* s, uint32_t size, const uint8_t* strings, uint32_t strings_size)
        : s_(s), size_(size), strings_(strings), strings_size_(strings_size) {}

    bool token(uint32_t& t)
    {
        if (pos_ + 4 > size_) return false;
        t = get_be32(s_ + pos_);
        pos_ += 4;
        return true;
    }

    // Parses a node whose BEGIN_NODE token was consumed.
    bool node(FdtNode& n, unsigned depth, std::string* error)
    {
        if (depth > kMaxDepth) return fail(error, "nodes nested too deep");
        bool children_started = false;
        for (;;) {
            uint32_t t;
            if (!token(t)) return fail(error, "structure block ends inside a node");
            switch (t) {
            case kTokenNop:
                break;
            case kTokenProp: {
                if (children_started) return fail(error, "property after a child node");
                if (pos_ + 8 > size_) return fail(error, "truncated property header");
                const uint32_t len = get_be32(s_ + pos_);
                const uint32_t nameoff = get_be32(s_ + pos_ + 4);
                pos_ += 8;
                if (len > size_ - pos_) return fail(error, "property value past the block end");
                std::string name;
                if (!string_at(nameoff, name)) return fail(error, "bad property name offset");
                std::vector<uint8_t> value(s_ + pos_, s_ + pos_ + len);
                pos_ += (len + 3) & ~3u;
                if (pos_ > size_) return fail(error, "property padding past the block end");
                if (n.prop(name)) return fail(error, "duplicate property");
                n.set(std::move(name), std::move(value));
                break;
            }
            case kTokenBeginNode: {
                children_started = true;
                std::string name;
                if (!node_name(name)) return fail(error, "unterminated node name");
                if (name.empty()) return fail(error, "empty child node name");
                if (n.child(name)) return fail(error, "duplicate child node");
                if (!node(n.add_child(std::move(name)), depth + 1, error)) return false;
                break;
            }
            case kTokenEndNode:
                return true;
            default:
                return fail(error, "unexpected token in the structure block");
            }
        }
    }

    bool node_name(std::string& name)
    {
        const void* nul = std::memchr(s_ + pos_, 0, size_ - pos_);
        if (!nul) return false;
        const auto len = static_cast<uint32_t>(static_cast<const uint8_t*>(nul) - (s_ + pos_));
        name.assign(reinterpret_cast<const char*>(s_ + pos_), len);
        pos_ += (len + 1 + 3) & ~3u;
        return pos_ <= size_;
    }

    bool string_at(uint32_t off, std::string& out) const
    {
        if (off >= strings_size_) return false;
        const void* nul = std::memchr(strings_ + off, 0, strings_size_ - off);
        if (!nul) return false;
        out.assign(reinterpret_cast<const char*>(strings_ + off),
                   static_cast<const uint8_t*>(nul) - (strings_ + off));
        return !out.empty();
    }

    uint32_t pos_ = 0;

private:
    const uint8_t* s_;
    uint32_t size_;
    const uint8_t* strings_;
    uint32_t strings_size_;
};

}  // namespace

std::optional<std::vector<uint32_t>> FdtProperty::cells() const
{
    if (value.size() % 4) return std::nullopt;
    std::vector<uint32_t> out;
    for (size_t i = 0; i < value.size(); i += 4) out.push_back(get_be32(value.data() + i));
    return out;
}

std::optional<uint32_t> FdtProperty::u32() const
{
    if (value.size() != 4) return std::nullopt;
    return get_be32(value.data());
}

std::optional<uint64_t> FdtProperty::u64() const
{
    if (value.size() != 8) return std::nullopt;
    return get_be64(value.data());
}

std::optional<std::string> FdtProperty::string() const
{
    if (value.empty() || value.back() != 0) return std::nullopt;
    if (std::memchr(value.data(), 0, value.size()) != value.data() + value.size() - 1) {
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char*>(value.data()), value.size() - 1);
}

std::optional<std::vector<std::string>> FdtProperty::strings() const
{
    if (value.empty() || value.back() != 0) return std::nullopt;
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i < value.size(); i++) {
        if (value[i] == 0) {
            out.emplace_back(reinterpret_cast<const char*>(value.data() + start), i - start);
            start = i + 1;
        }
    }
    return out;
}

std::string_view FdtNode::base_name() const
{
    std::string_view n(name_);
    return n.substr(0, n.find('@'));
}

FdtNode& FdtNode::add_child(std::string name)
{
    children_.push_back(std::make_unique<FdtNode>(std::move(name)));
    return *children_.back();
}

FdtNode* FdtNode::child(std::string_view name)
{
    for (auto& c : children_) {
        if (c->name() == name) return c.get();
    }
    return nullptr;
}

const FdtNode* FdtNode::child(std::string_view name) const
{
    for (const auto& c : children_) {
        if (c->name() == name) return c.get();
    }
    return nullptr;
}

void FdtNode::set(std::string name, std::vector<uint8_t> value)
{
    for (FdtProperty& p : props_) {
        if (p.name == name) {
            p.value = std::move(value);
            return;
        }
    }
    props_.push_back(FdtProperty{std::move(name), std::move(value)});
}

void FdtNode::set_u32(std::string name, uint32_t value)
{
    const uint32_t cells[] = {value};
    set_cells(std::move(name), cells);
}

void FdtNode::set_u64(std::string name, uint64_t value)
{
    const uint32_t cells[] = {static_cast<uint32_t>(value >> 32), static_cast<uint32_t>(value)};
    set_cells(std::move(name), cells);
}

void FdtNode::set_cells(std::string name, std::span<const uint32_t> cells)
{
    set(std::move(name), cells_bytes(cells));
}

void FdtNode::set_cells(std::string name, std::initializer_list<uint32_t> cells)
{
    set_cells(std::move(name), std::span<const uint32_t>(cells.begin(), cells.size()));
}

void FdtNode::set_string(std::string name, std::string_view value)
{
    std::vector<uint8_t> v(value.begin(), value.end());
    v.push_back(0);
    set(std::move(name), std::move(v));
}

void FdtNode::set_strings(std::string name, std::span<const std::string> values)
{
    std::vector<uint8_t> v;
    for (const std::string& s : values) {
        v.insert(v.end(), s.begin(), s.end());
        v.push_back(0);
    }
    set(std::move(name), std::move(v));
}

void FdtNode::set_strings(std::string name, std::initializer_list<std::string_view> values)
{
    std::vector<uint8_t> v;
    for (std::string_view s : values) {
        v.insert(v.end(), s.begin(), s.end());
        v.push_back(0);
    }
    set(std::move(name), std::move(v));
}

const FdtProperty* FdtNode::prop(std::string_view name) const
{
    for (const FdtProperty& p : props_) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

const FdtNode* Fdt::find(std::string_view path) const
{
    if (path.empty() || path[0] != '/') return nullptr;
    const FdtNode* n = &root_;
    path.remove_prefix(1);
    while (!path.empty()) {
        const size_t slash = path.find('/');
        std::string_view component = path.substr(0, slash);
        if (!component.empty()) {
            n = n->child(component);
            if (!n) return nullptr;
        }
        if (slash == std::string_view::npos) break;
        path.remove_prefix(slash + 1);
    }
    return n;
}

std::vector<uint8_t> Fdt::serialize() const
{
    Writer w;
    w.node(root_);
    put_be32(w.structure, kTokenEnd);

    std::vector<uint8_t> out(kHeaderSize, 0);
    const auto rsvmap_off = static_cast<uint32_t>(out.size());  // 40: 8-aligned
    for (const FdtReservation& r : reservations) {
        put_be64(out, r.address);
        put_be64(out, r.size);
    }
    put_be64(out, 0);
    put_be64(out, 0);
    const auto struct_off = static_cast<uint32_t>(out.size());
    out.insert(out.end(), w.structure.begin(), w.structure.end());
    const auto strings_off = static_cast<uint32_t>(out.size());
    out.insert(out.end(), w.strings.begin(), w.strings.end());
    pad4(out);

    set_be32(out, 0, kMagic);
    set_be32(out, 4, static_cast<uint32_t>(out.size()));
    set_be32(out, 8, struct_off);
    set_be32(out, 12, strings_off);
    set_be32(out, 16, rsvmap_off);
    set_be32(out, 20, kVersion);
    set_be32(out, 24, kLastCompatibleVersion);
    set_be32(out, 28, boot_cpuid_phys);
    set_be32(out, 32, static_cast<uint32_t>(w.strings.size()));
    set_be32(out, 36, static_cast<uint32_t>(w.structure.size()));
    return out;
}

std::optional<Fdt> Fdt::parse(std::span<const uint8_t> blob, std::string* error)
{
    if (blob.size() < kHeaderSizeV16) {
        fail(error, "blob shorter than the header");
        return std::nullopt;
    }
    const uint8_t* b = blob.data();
    const uint32_t magic = get_be32(b);
    const uint32_t totalsize = get_be32(b + 4);
    const uint32_t off_struct = get_be32(b + 8);
    const uint32_t off_strings = get_be32(b + 12);
    const uint32_t off_rsvmap = get_be32(b + 16);
    const uint32_t version = get_be32(b + 20);
    const uint32_t last_comp = get_be32(b + 24);
    const uint32_t boot_cpuid = get_be32(b + 28);
    const uint32_t size_strings = get_be32(b + 32);

    auto within = [totalsize](uint32_t off, uint32_t size) {
        return off <= totalsize && size <= totalsize - off;
    };
    if (magic != kMagic) {
        fail(error, "bad magic");
        return std::nullopt;
    }
    if (version < 16 || last_comp > kVersion) {
        fail(error, "unsupported version");
        return std::nullopt;
    }
    const uint32_t header_size = version >= 17 ? kHeaderSize : kHeaderSizeV16;
    if (totalsize > blob.size() || totalsize < header_size) {
        fail(error, "totalsize does not match the blob");
        return std::nullopt;
    }
    uint32_t size_struct = 0;
    if (version >= 17) {
        size_struct = get_be32(b + 36);
    } else if (off_struct <= totalsize) {
        // Version 16 has no size_dt_struct: the structure block runs to the
        // next block that follows it, or to the end of the blob. FDT_END
        // ends the parse; anything after it inside this bound is ignored.
        uint32_t end = totalsize;
        if (off_strings > off_struct) end = std::min(end, off_strings);
        if (off_rsvmap > off_struct) end = std::min(end, off_rsvmap);
        size_struct = (end - off_struct) & ~uint32_t{3};
    }
    if (off_rsvmap % 8 || off_rsvmap < header_size || off_struct % 4 || off_struct < header_size ||
        off_strings < header_size || size_struct % 4 || !within(off_struct, size_struct) ||
        !within(off_strings, size_strings) || !within(off_rsvmap, 16)) {
        fail(error, "block offsets or sizes out of bounds");
        return std::nullopt;
    }

    Fdt fdt;
    fdt.boot_cpuid_phys = boot_cpuid;
    for (uint32_t off = off_rsvmap;; off += 16) {
        if (!within(off, 16)) {
            fail(error, "unterminated memory reservation block");
            return std::nullopt;
        }
        const uint64_t address = get_be64(b + off);
        const uint64_t size = get_be64(b + off + 8);
        if (address == 0 && size == 0) break;
        fdt.reservations.push_back(FdtReservation{address, size});
    }

    Reader r(b + off_struct, size_struct, b + off_strings, size_strings);
    uint32_t t = kTokenNop;
    while (t == kTokenNop) {
        if (!r.token(t)) {
            fail(error, "empty structure block");
            return std::nullopt;
        }
    }
    if (t != kTokenBeginNode) {
        fail(error, "structure block does not start with the root node");
        return std::nullopt;
    }
    std::string root_name;
    if (!r.node_name(root_name) || !root_name.empty()) {
        fail(error, "the root node must have an empty name");
        return std::nullopt;
    }
    if (!r.node(fdt.root_, 0, error)) {
        return std::nullopt;
    }
    do {
        if (!r.token(t)) {
            fail(error, "missing FDT_END");
            return std::nullopt;
        }
    } while (t == kTokenNop);
    if (t != kTokenEnd) {
        fail(error, "data after the root node");
        return std::nullopt;
    }
    return fdt;
}

}  // namespace van::devices
