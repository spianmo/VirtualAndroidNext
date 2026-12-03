// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native-code packs, format 2 (README.md, "Native-code packs"): a thin arm64
// MH_DYLIB holding the code of native units in __TEXT,__text (in segments:
// the hot parts of a segment's units, then their cold parts) and, in
// __TEXT,__const, a header, one record per unit sorted by (index, digest) and
// the units' tables (entry table, links, exits, relocations), all addressed
// by offsets from the image's start (the Mach-O header; __TEXT starts there
// in the file and in memory). The header is exported as _van_native_pack.
// Nothing in a pack needs a fixup and no guest byte is in it.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "bytes.h"
#include "macho.h"

namespace van::pack::native {

constexpr char MAGIC[8] = {'V', 'A', 'N', 'N', 'P', 'A', 'C', 'K'};
constexpr std::uint32_t FORMAT = 2;
constexpr std::size_t HEADER_SIZE = 512;
constexpr std::size_t RECORD_SIZE = 96;
constexpr std::size_t PAGE_WORDS = 1024;
constexpr std::uint32_t MAX_UNITS = 1u << 20;
constexpr std::uint32_t MAX_CODE = 256 * 1024;   // per unit (the region ABI's limit)
constexpr std::uint32_t MAX_SLOTS = 4096;        // links, inline caches, exits each
constexpr std::uint32_t MAX_RELOCS = 1u << 17;   // branches between a unit's parts (at most one per word)
constexpr std::uint64_t SEGMENT = std::uint64_t(120) << 20;  // B and BL reach across a segment of code
constexpr std::uint32_t EXIT_STEP = 0, EXIT_BLOCK = 1;
constexpr const char *EXPORT = "_van_native_pack";

// header offsets
constexpr std::size_t H_FORMAT = 0x08, H_HEADER_SIZE = 0x0c, H_UNIT_ABI = 0x10, H_MAP = 0x14, H_MAP_HASH = 0x18,
                      H_PROFILE_HASH = 0x20, H_HWCAP = 0x28, H_HWCAP2 = 0x30, H_MIDR = 0x38, H_CTR = 0x40,
                      H_DCZID = 0x48, H_CREATED = 0x50, H_SEQUENCE = 0x58, H_HEADER_OFFSET = 0x60,
                      H_IMAGE_SIZE = 0x68, H_UNITS = 0x70, H_FLAGS = 0x74, H_RECORDS = 0x78, H_CODE = 0x80,
                      H_CODE_SIZE = 0x88, H_TABLES = 0x90, H_TABLES_SIZE = 0x98, H_CERTIFICATE = 0xa0,
                      H_GENERATOR = 0xc0, H_FINGERPRINT = 0x100;
constexpr std::size_t GENERATOR_SIZE = 64, FINGERPRINT_SIZE = 256;

// record offsets
constexpr std::size_t R_INDEX = 0x00, R_DIGEST = 0x08, R_CODE = 0x18, R_CODE_SIZE = 0x20, R_NLINKS = 0x24,
                      R_NICS = 0x28, R_NEXITS = 0x2c, R_ENTRIES = 0x30, R_TABLES = 0x38, R_COLD = 0x40,
                      R_COLD_SIZE = 0x48, R_NRELOCS = 0x4c, R_RESERVED = 0x50;

struct Info {
    std::uint32_t format = FORMAT;
    std::uint32_t unit_abi = 0;
    std::uint32_t map = 0;
    std::uint32_t units = 0;
    std::uint64_t map_hash = 0, profile_hash = 0;
    std::uint64_t hwcap = 0, hwcap2 = 0, midr = 0, ctr = 0, dczid = 0;
    std::int64_t created = 0;
    std::uint64_t sequence = 0;
    std::uint64_t code_bytes = 0;
    std::array<std::uint8_t, 32> certificate{};   // the signing certificate's SHA-256; zero: ad hoc
    std::string generator;
    std::string fingerprint;
};

// A unit's view: pointers into the caller's memory (build) or the pack (read).
// The code is linked for its cold part at cold_delta bytes from the hot part
// (pack.h, van_pack_unit): entries and the relocations' branches.
struct Unit {
    std::uint64_t index = 0;
    std::array<std::uint8_t, 16> digest{};
    const std::uint8_t *code = nullptr;      // the hot part
    std::uint32_t code_size = 0;
    std::uint32_t nlinks = 0, nics = 0, nexits = 0;
    const std::uint8_t *entries = nullptr;   // 1024 little-endian s32, in words from code
    const std::uint8_t *links = nullptr;     // nlinks x {s32 target, u32 exit}
    const std::uint8_t *exits = nullptr;     // nexits x {s32 target, u32 mode}
    const std::uint8_t *cold = nullptr;      // the cold part
    std::uint32_t cold_size = 0;
    std::uint32_t nrelocs = 0;
    const std::uint8_t *relocs = nullptr;    // nrelocs little-endian u32, increasing
    std::int64_t cold_delta = 0;
};

// Checks one unit's description (the engine's rules, engine.h "Native units")
bool check_unit(const Unit &u, std::string &error);

// The unsigned dylib of the units (records sorted into the pack; code placed
// in the order given), with the header from info (units and code_bytes are
// counted; format is FORMAT).
bool build(macho::Platform platform, const std::string &install_name, const Info &info,
           const std::vector<Unit> &units, Bytes &out, std::string &error);

// Validates the pack whose __TEXT is [base, base + size) and whose header is
// at base + header_offset; fills info and the units (pointers into it).
bool read(const std::uint8_t *base, std::size_t size, std::uint64_t header_offset, Info &info,
          std::vector<Unit> *units, std::string &error);

// The header's fields alone (h: its 512 bytes, at header_offset of an image
// of size bytes): magic, format, sizes, the strings, the records' place.
bool read_header(const std::uint8_t *h, std::uint64_t header_offset, std::uint64_t size, Info &info,
                 std::string &error);

// Where a pack file's header is: the offset of __TEXT,__const from the
// Mach-O header and load commands at the file's start (head: its first len
// bytes, at least the load commands), without reading the rest.
bool header_offset(const std::uint8_t *head, std::size_t len, std::uint64_t &offset, std::string &error);

// The same for a pack file's bytes (signed or not): its Mach-O shape, the
// export, then read().
bool read_file(const Bytes &file, Info &info, std::vector<Unit> *units, std::string &error);

// A loaded pack: the image's Mach-O header in memory (dladdr's dli_fbase) and
// its exported header; __TEXT's size from the image's own load commands.
bool read_loaded(const void *mach_header, const void *header, Info &info, std::vector<Unit> *units,
                 std::string &error);

// Rewrites the header's certificate SHA-256 of an unsigned or signed pack
// file (signing it again afterwards replaces its signature).
bool set_certificate(Bytes &file, const std::array<std::uint8_t, 32> &sha256, std::string &error);

// How a pack's header differs from what the running engine, image and
// identity expect (first difference, in this order)
enum class Mismatch {
    None = 0,
    Format,
    UnitAbi,
    Map,
    Profile,
    Fingerprint,
    Generator,
    Certificate,
};
Mismatch compare(const Info &pack, const Info &expect);
const char *mismatch_text(Mismatch m);

} // namespace van::pack::native
