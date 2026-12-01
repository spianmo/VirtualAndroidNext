// SPDX-License-Identifier: GPL-2.0-or-later
//
// Base64 (RFC 4648 section 4), as property lists carry <data>.
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "bytes.h"

namespace van::pack {

std::string base64_encode(const std::uint8_t *data, std::size_t len);
inline std::string base64_encode(const Bytes &b) { return base64_encode(b.data(), b.size()); }
// whitespace is skipped; anything else outside the alphabet fails
std::optional<Bytes> base64_decode(std::string_view text);

} // namespace van::pack
