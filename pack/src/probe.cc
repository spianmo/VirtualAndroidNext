// SPDX-License-Identifier: GPL-2.0-or-later
//
// A64 encodings (Arm ARM, C6.2): ADRP, ADD (immediate), LDP (signed offset),
// MADD, EOR (shifted register), B, RET. Scratch registers x9-x11 only.
#include "probe.h"

namespace van::pack {

namespace {

constexpr std::uint64_t CHUNK = 4096;

std::uint64_t splitmix(std::uint64_t &s)
{
    std::uint64_t z = (s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

std::size_t chunks_of(std::size_t text_size)
{
    std::size_t n = (text_size + CHUNK - 1) / CHUNK;
    return n ? n : 1;
}

std::uint64_t mix(std::uint64_t v) { return v ^ (v >> 29); }

void put_insn(Bytes &b, std::size_t at, std::uint32_t insn) { set_le32(b.data() + at, insn); }

std::uint32_t adrp(unsigned rd, std::int64_t page_delta)
{
    std::uint32_t imm = std::uint32_t(page_delta) & 0x1fffff;
    return 0x90000000u | (imm & 3) << 29 | (imm >> 2) << 5 | rd;
}
std::uint32_t add_imm(unsigned rd, unsigned rn, unsigned imm12) { return 0x91000000u | imm12 << 10 | rn << 5 | rd; }
std::uint32_t ldp(unsigned rt1, unsigned rt2, unsigned rn) { return 0xa9400000u | rt2 << 10 | rn << 5 | rt1; }
std::uint32_t madd(unsigned rd, unsigned rn, unsigned rm, unsigned ra)
{
    return 0x9b000000u | rm << 16 | ra << 10 | rn << 5 | rd;
}
std::uint32_t eor_lsr(unsigned rd, unsigned rn, unsigned rm, unsigned shift)
{
    return 0xca400000u | rm << 16 | shift << 10 | rn << 5 | rd;
}
std::uint32_t b(std::int64_t delta) { return 0x14000000u | (std::uint32_t(delta / 4) & 0x3ffffff); }
constexpr std::uint32_t RET = 0xd65f03c0u;

} // namespace

void probe_table(std::uint64_t seed, std::uint64_t out[PROBE_TABLE_WORDS])
{
    std::uint64_t s = seed;
    out[0] = PROBE_MAGIC;
    out[1] = seed;
    out[2] = splitmix(s) | 1;
    out[3] = splitmix(s);
}

std::uint64_t probe_expected(std::uint64_t seed, std::size_t text_size, std::uint64_t x)
{
    std::uint64_t t[PROBE_TABLE_WORDS];
    probe_table(seed, t);
    return mix(x * t[2] + t[3]) + (chunks_of(text_size) - 1);
}

macho::DylibSpec probe_dylib(const ProbeSpec &spec)
{
    const std::size_t chunks = chunks_of(spec.text_size);
    macho::DylibSpec d;
    d.platform = spec.platform;
    d.min_os = spec.platform == macho::Platform::iOS ? macho::version(17, 4) : macho::version(14, 0);
    d.sdk = spec.platform == macho::Platform::iOS ? macho::version(26, 1) : macho::version(26, 1);
    d.install_name = spec.install_name;
    d.text.assign(chunks * CHUNK, 0);   // 0: UDF #0 between the chunks' code
    std::uint64_t table[PROBE_TABLE_WORDS];
    probe_table(spec.seed, table);
    for (std::uint64_t w : table)
        put_le64(d.rodata, w);
    d.exports = {{"_van_pack_probe", false, 0}, {"_van_pack_probe_table", true, 0}};

    // where write_dylib puts __text and __const, for ADRP's page distance
    macho::DylibLayout layout;
    Bytes scratch;
    std::string error;
    macho::write_dylib(d, scratch, &layout, error);
    const std::uint64_t text = layout.text_addr, table_addr = layout.const_addr;
    const std::int64_t page_delta = std::int64_t(table_addr >> 12) - std::int64_t(text >> 12);

    put_insn(d.text, 0, adrp(9, page_delta));
    put_insn(d.text, 4, add_imm(9, 9, unsigned(table_addr & 0xfff)));
    put_insn(d.text, 8, ldp(10, 11, 9) | (2 << 15));    // ldp x10, x11, [x9, #16]: a, b
    put_insn(d.text, 12, madd(0, 0, 10, 11));           // x0 = x0 * a + b
    put_insn(d.text, 16, eor_lsr(0, 0, 0, 29));         // x0 ^= x0 >> 29
    std::size_t at = 20;
    for (std::size_t k = 1; k < chunks; k++) {
        put_insn(d.text, at, b(std::int64_t(k * CHUNK) - std::int64_t(at)));
        at = k * CHUNK;
        put_insn(d.text, at, add_imm(0, 0, 1));
        at += 4;
    }
    put_insn(d.text, at, RET);
    return d;
}

} // namespace van::pack
