// SPDX-License-Identifier: GPL-2.0-or-later
//
// The freestanding kernel image (kernel/README.md, "The freestanding
// image"): parsing and checking the ELF, and the plan the loader follows.
// Platform independent: the Linux loader and the Darwin one (P1) map the
// same plan in their own ways.
//
// The plan: the image's read-only and executable part, [0, text_end), is
// mapped in place from the image (never written); the writable segments
// are copied into RAM at their link addresses (RAM starts at mem_start, the
// first writable host page) and the R_AARCH64_RELATIVE relocations are
// applied there; the BSS reads as zero because RAM does.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace van::runtime::kernel {

struct Segment {
    uint64_t vaddr = 0;
    uint64_t offset = 0;  // in the file
    uint64_t filesz = 0;
    uint64_t memsz = 0;
    bool writable = false;
    bool executable = false;
};

struct Relocation {
    uint64_t offset = 0;  // link address of the 64-bit word
    int64_t addend = 0;   // the word becomes base + addend
};

struct Image {
    uint64_t entry = 0;               // link address of van_kernel_entry
    std::vector<Segment> segments;    // PT_LOAD, in file order
    uint64_t text_end = 0;            // end of the read-only part, host-page aligned
    uint64_t mem_start = 0;           // the first writable page (== text_end)
    uint64_t image_end = 0;           // end of the writable segments, host-page aligned
    std::vector<Relocation> relocations;
    uint64_t bridge_abi = 0;          // the image's VAN_BRIDGE_NOTE_ABI note
};

// Parses and checks data (the whole image file) for a host whose pages are
// host_page bytes (a power of two, 4 KiB or more): an aarch64 ELF64 PIE at
// address 0 without an interpreter or needed libraries; one executable
// segment at file offset 0 holding the entry point; no writable and
// executable segment; every read-only segment at its own address in the
// file (file offset == address), without a zero-filled tail, ending before
// the first writable host page (text_end), which the file reaches;
// writable segments host-page aligned, their bytes in the file at or after
// text_end; no dynamic tag but those of DT_RELA, hash and symbol tables,
// DT_DEBUG and flags without DF_TEXTREL (so no DT_REL, DT_RELR, DT_JMPREL,
// Android's packed relocations or initializers); DT_RELA holds
// R_AARCH64_RELATIVE (and R_AARCH64_NONE) entries only, each on an aligned
// word inside a writable segment; the bridge ABI note present. On failure
// returns false with the reason.
bool parse_image(const uint8_t* data, size_t size, uint64_t host_page, Image& out, std::string* why);

// Writes the image into memory at host address base (the window's start):
// copies the writable segments' file bytes into the RAM that holds them
// (which must already read as zero) and applies the relocations. The
// read-only part is the caller's to map. data is the file parse_image()
// accepted.
void place_writable(const Image& image, const uint8_t* data, uint8_t* base);

}  // namespace van::runtime::kernel
