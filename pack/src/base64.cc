// SPDX-License-Identifier: GPL-2.0-or-later
#include "base64.h"

namespace van::pack {

namespace {
const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
}

std::string base64_encode(const std::uint8_t *data, std::size_t len)
{
    std::string out;
    out.reserve((len + 2) / 3 * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        std::uint32_t v = std::uint32_t(data[i]) << 16;
        if (i + 1 < len)
            v |= std::uint32_t(data[i + 1]) << 8;
        if (i + 2 < len)
            v |= data[i + 2];
        out.push_back(ALPHABET[v >> 18 & 63]);
        out.push_back(ALPHABET[v >> 12 & 63]);
        out.push_back(i + 1 < len ? ALPHABET[v >> 6 & 63] : '=');
        out.push_back(i + 2 < len ? ALPHABET[v & 63] : '=');
    }
    return out;
}

std::optional<Bytes> base64_decode(std::string_view text)
{
    Bytes out;
    std::uint32_t acc = 0;
    int bits = 0, pad = 0;
    for (char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z')
            v = c - 'A';
        else if (c >= 'a' && c <= 'z')
            v = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            v = c - '0' + 52;
        else if (c == '+')
            v = 62;
        else if (c == '/')
            v = 63;
        else if (c == '=') {
            pad++;
            continue;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;
        else
            return std::nullopt;
        if (pad)
            return std::nullopt;   // data after padding
        acc = acc << 6 | std::uint32_t(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(std::uint8_t(acc >> bits));
        }
    }
    if (pad > 2 || bits >= 6)
        return std::nullopt;
    return out;
}

} // namespace van::pack
