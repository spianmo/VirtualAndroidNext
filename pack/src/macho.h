// SPDX-License-Identifier: GPL-2.0-or-later
//
// A writer of thin arm64 MH_DYLIB images that import nothing and need no
// fixups (code and read-only tables, exported names), and the reader the
// signer and the tests use. The constants are the Mach-O format's (Apple's
// "OS X ABI Mach-O File Format Reference"; the newer load commands' values as
// otool and dyld_info report them).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bytes.h"

namespace van::pack::macho {

constexpr std::uint32_t HEADER_MAGIC_64 = 0xfeedfacf;
constexpr std::uint32_t CPU_ARM64 = 0x0100000c;
constexpr std::uint32_t CPU_ARM64_ALL = 0;
constexpr std::uint32_t FILE_DYLIB = 6;
constexpr std::uint32_t FLAG_NOUNDEFS = 0x1, FLAG_DYLDLINK = 0x4, FLAG_TWOLEVEL = 0x80,
                        FLAG_NO_REEXPORTED_DYLIBS = 0x100000;

constexpr std::uint32_t CMD_SYMTAB = 0x2, CMD_DYSYMTAB = 0xb, CMD_LOAD_DYLIB = 0xc, CMD_ID_DYLIB = 0xd,
                        CMD_SEGMENT_64 = 0x19, CMD_UUID = 0x1b, CMD_CODE_SIGNATURE = 0x1d,
                        CMD_BUILD_VERSION = 0x32, CMD_DYLD_EXPORTS_TRIE = 0x80000033,
                        CMD_DYLD_CHAINED_FIXUPS = 0x80000034;

constexpr std::uint32_t SEG_READ = 1, SEG_WRITE = 2, SEG_EXECUTE = 4;
constexpr std::uint32_t SECT_PURE_INSTRUCTIONS = 0x80000000, SECT_SOME_INSTRUCTIONS = 0x400;
constexpr std::uint8_t SYM_SECT = 0x0e, SYM_EXT = 0x01;

// segments' alignment and the linkedit's: Apple arm64 pages are 16 KiB
constexpr std::uint64_t SEGMENT_ALIGN = 0x4000;

enum class Platform : std::uint32_t { macOS = 1, iOS = 2 };

constexpr std::uint32_t version(unsigned major, unsigned minor, unsigned patch = 0)
{
    return major << 16 | minor << 8 | patch;
}

struct Export {
    std::string name;      // the Mach-O name, with its leading underscore
    bool in_const = false; // in __TEXT,__const, else __TEXT,__text
    std::uint64_t offset = 0;
};

struct DylibSpec {
    Platform platform = Platform::iOS;
    std::uint32_t min_os = version(17, 4);
    std::uint32_t sdk = version(26, 1);
    std::string install_name;   // LC_ID_DYLIB
    Bytes text;                 // __TEXT,__text: code
    Bytes rodata;               // __TEXT,__const: read-only tables (may be empty)
    std::vector<Export> exports;
    bool link_libsystem = true; // LC_LOAD_DYLIB /usr/lib/libSystem.B.dylib (no symbol is imported)
};

struct DylibLayout {
    std::uint64_t text_addr = 0;    // of __text (= its file offset)
    std::uint64_t const_addr = 0;   // of __const
    std::uint64_t text_segment_size = 0;
};

// The unsigned image: no LC_CODE_SIGNATURE yet, room for one after the load
// commands, __LINKEDIT ending 16-byte aligned (sign::sign_macho adds the
// signature there, as codesign does).
bool write_dylib(const DylibSpec &spec, Bytes &out, DylibLayout *layout, std::string &error);

// The export trie of the names (sorted or not) with their addresses.
Bytes export_trie(std::vector<std::pair<std::string, std::uint64_t>> symbols);

// ---- reading ------------------------------------------------------------------------

struct Segment {
    std::string name;
    std::uint64_t vmaddr = 0, vmsize = 0, fileoff = 0, filesize = 0;
    std::uint32_t maxprot = 0, initprot = 0, nsects = 0;
    std::size_t command_offset = 0;   // of its load command in the image
};

struct Image {
    std::uint32_t filetype = 0, ncmds = 0, sizeofcmds = 0, flags = 0;
    std::vector<Segment> segments;
    std::size_t first_section_offset = 0;   // the lowest file offset of a section's content
    std::size_t code_signature_command = 0; // 0: none
    std::uint32_t signature_offset = 0, signature_size = 0;
    std::uint32_t platform = 0, min_os = 0, sdk = 0;
    std::uint32_t exports_offset = 0, exports_size = 0;
    std::string install_name;
    std::vector<std::string> dylibs;        // LC_LOAD_DYLIB names
    std::array<std::uint8_t, 16> uuid{};

    const Segment *segment(std::string_view name) const;
};

// a thin arm64 64-bit Mach-O image
bool parse(const Bytes &image, Image &out, std::string &error);
// the address of an exported name, from the image's export trie
std::optional<std::uint64_t> lookup_export(const Bytes &image, const Image &info, std::string_view name);

} // namespace van::pack::macho
