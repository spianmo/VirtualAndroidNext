// SPDX-License-Identifier: GPL-2.0-or-later
//
// Linux bootconfig appended to an initrd: [data '\0' padding][size le32]
// [checksum le32]["#BOOTCONFIG\n"]. The checksum is the byte sum of the
// size bytes before the footer; padding makes the whole initrd a multiple of
// 4 bytes (Documentation/admin-guide/bootconfig.rst).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::images::bootconfig {

inline constexpr std::string_view kMagic = "#BOOTCONFIG\n";
inline constexpr std::uint32_t kMaxData = 32767;   // XBC_DATA_MAX

// key="value" lines (single quotes when the value contains a double quote).
std::string format(const std::vector<std::pair<std::string, std::string>> &kv);

// The bytes to append to an initrd of `initrd_size` bytes.
std::string trailer(std::string_view text, std::uint64_t initrd_size);

std::uint32_t checksum(std::string_view data);

struct Found {
    std::uint64_t offset = 0;   // start of the bootconfig data in the initrd
    std::string text;           // data without the terminating NUL and padding
};
// Locates and checks a trailer the way the kernel does; throws Error when
// absent or corrupt.
Found parse(std::string_view initrd);

// Parses key="value" / key = value lines (no nesting) back into pairs.
std::vector<std::pair<std::string, std::string>> parse_text(std::string_view text);

} // namespace van::images::bootconfig
