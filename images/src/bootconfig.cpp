// SPDX-License-Identifier: GPL-2.0-or-later
#include "bootconfig.hpp"

#include <cctype>
#include <cstring>

#include "van/images/common.hpp"
#include "xml.hpp"

namespace van::images::bootconfig {

namespace {

bool valid_key(std::string_view k)
{
    if (k.empty() || k.front() == '.' || k.back() == '.' || k.find("..") != std::string_view::npos)
        return false;
    for (char c : k)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-'))
            return false;
    return true;
}

std::uint32_t le32(const unsigned char *p)
{
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}

} // namespace

std::string format(const std::vector<std::pair<std::string, std::string>> &kv)
{
    std::string out;
    for (const auto &[k, v] : kv) {
        if (!valid_key(k))
            throw Error("bootconfig: invalid key '" + k + "'");
        if (v.find('\n') != std::string::npos || v.find('\0') != std::string::npos)
            throw Error("bootconfig: value of " + k + " contains a newline");
        char q = '"';
        if (v.find('"') != std::string::npos) {
            if (v.find('\'') != std::string::npos)
                throw Error("bootconfig: value of " + k + " contains both quote characters");
            q = '\'';
        }
        out += k;
        out += '=';
        out += q;
        out += v;
        out += q;
        out += '\n';
    }
    return out;
}

std::uint32_t checksum(std::string_view data)
{
    std::uint32_t s = 0;
    for (unsigned char c : data)
        s += c;
    return s;
}

std::string trailer(std::string_view text, std::uint64_t initrd_size)
{
    std::string data(text);
    data.push_back('\0');
    std::uint64_t total = initrd_size + data.size() + 8 + kMagic.size();
    while (total % 4) {
        data.push_back('\0');
        total++;
    }
    if (data.size() > kMaxData)
        throw Error("bootconfig: " + std::to_string(data.size()) + " bytes exceed the kernel's " +
                    std::to_string(kMaxData));
    std::uint32_t size = std::uint32_t(data.size());
    std::uint32_t csum = checksum(data);
    std::string out = data;
    for (int i = 0; i < 4; i++)
        out.push_back(char(size >> (8 * i)));
    for (int i = 0; i < 4; i++)
        out.push_back(char(csum >> (8 * i)));
    out += kMagic;
    return out;
}

Found parse(std::string_view initrd)
{
    if (initrd.size() < kMagic.size() + 8)
        throw Error("bootconfig: initrd too small");
    // The kernel also accepts the magic up to 3 bytes before the end.
    std::size_t magic_at = std::string_view::npos;
    for (std::size_t back = 0; back < 4 && kMagic.size() + back <= initrd.size(); back++) {
        std::size_t at = initrd.size() - kMagic.size() - back;
        if (initrd.substr(at, kMagic.size()) == kMagic) {
            magic_at = at;
            break;
        }
    }
    if (magic_at == std::string_view::npos || magic_at < 8)
        throw Error("bootconfig: no #BOOTCONFIG trailer");
    const auto *hdr = reinterpret_cast<const unsigned char *>(initrd.data() + magic_at - 8);
    std::uint32_t size = le32(hdr), csum = le32(hdr + 4);
    if (size > kMaxData || size > magic_at - 8)
        throw Error("bootconfig: bad size " + std::to_string(size));
    std::size_t start = magic_at - 8 - size;
    std::string_view data = initrd.substr(start, size);
    if (checksum(data) != csum)
        throw Error("bootconfig: checksum mismatch");
    auto nul = data.find('\0');
    Found f;
    f.offset = start;
    f.text = std::string(data.substr(0, nul));
    return f;
}

std::vector<std::pair<std::string, std::string>> parse_text(std::string_view text)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        auto nl = text.find('\n', pos);
        std::string line = xml::trim(text.substr(pos, nl == std::string_view::npos ? std::string_view::npos
                                                                                   : nl - pos));
        pos = nl == std::string_view::npos ? text.size() : nl + 1;
        if (line.empty() || line[0] == '#')
            continue;
        auto eq = line.find('=');
        if (eq == std::string::npos)
            throw Error("bootconfig: line without '=': " + line);
        std::string k = xml::trim(std::string_view(line).substr(0, eq));
        std::string v = xml::trim(std::string_view(line).substr(eq + 1));
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
            v = v.substr(1, v.size() - 2);
        out.emplace_back(std::move(k), std::move(v));
    }
    return out;
}

} // namespace van::images::bootconfig
