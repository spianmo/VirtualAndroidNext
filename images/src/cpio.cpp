// SPDX-License-Identifier: GPL-2.0-or-later
#include "cpio.hpp"

#include <cstdio>

#include "van/images/common.hpp"

namespace van::images::cpio {

namespace {

void pad4(std::string &s)
{
    while (s.size() % 4)
        s.push_back('\0');
}

void header(std::string &out, std::uint32_t ino, std::uint32_t mode, std::uint32_t nlink,
            std::uint32_t mtime, std::uint32_t filesize, std::uint32_t namesize)
{
    char buf[111];
    std::snprintf(buf, sizeof buf,
                  "070701%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X%08X", ino, mode,
                  0u /* uid */, 0u /* gid */, nlink, mtime, filesize, 0u, 0u /* dev */, 0u,
                  0u /* rdev */, namesize, 0u /* check */);
    out.append(buf, 110);
}

std::uint32_t hex8(std::string_view s, std::size_t off)
{
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 8; i++) {
        char c = s[off + i];
        v <<= 4;
        if (c >= '0' && c <= '9')
            v |= std::uint32_t(c - '0');
        else if (c >= 'a' && c <= 'f')
            v |= std::uint32_t(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            v |= std::uint32_t(c - 'A' + 10);
        else
            throw Error("cpio: bad hex digit in header");
    }
    return v;
}

} // namespace

std::string write_newc(const std::vector<Entry> &entries)
{
    std::string out;
    std::uint32_t next_ino = 300000;   // away from the stock archive's numbers
    for (const auto &e : entries) {
        if (e.name.empty() || e.name[0] == '/' || e.name.find("..") != std::string::npos)
            throw Error("cpio: bad entry name '" + e.name + "'");
        bool dir = (e.mode & 0170000) == 040000;
        if (dir && !e.data.empty())
            throw Error("cpio: directory with data");
        header(out, e.ino ? e.ino : next_ino++, e.mode, dir ? 2 : 1, e.mtime,
               std::uint32_t(e.data.size()), std::uint32_t(e.name.size() + 1));
        out += e.name;
        out.push_back('\0');
        pad4(out);
        out += e.data;
        pad4(out);
    }
    static const char trailer[] = "TRAILER!!!";
    header(out, 0, 0, 1, 0, 0, sizeof trailer);
    out.append(trailer, sizeof trailer);
    pad4(out);
    return out;
}

std::vector<Entry> read_newc(std::string_view d)
{
    std::vector<Entry> out;
    std::size_t p = 0;
    while (p < d.size()) {
        if (d[p] == '\0') {
            p++;
            continue;
        }
        if (p % 4)
            throw Error("cpio: archive not 4-byte aligned");
        if (p + 110 > d.size() || d.substr(p, 6) != "070701")
            throw Error("cpio: bad magic at offset " + std::to_string(p));
        Entry e;
        e.ino = hex8(d, p + 6);
        e.mode = hex8(d, p + 14);
        e.mtime = hex8(d, p + 46);
        std::uint32_t filesize = hex8(d, p + 54);
        std::uint32_t namesize = hex8(d, p + 94);
        std::size_t name_off = p + 110;
        if (namesize == 0 || name_off + namesize > d.size())
            throw Error("cpio: truncated name");
        e.name = std::string(d.substr(name_off, namesize - 1));
        std::size_t data_off = (name_off + namesize + 3) & ~std::size_t(3);
        if (data_off + filesize > d.size())
            throw Error("cpio: truncated data of " + e.name);
        e.data = std::string(d.substr(data_off, filesize));
        p = (data_off + filesize + 3) & ~std::size_t(3);
        if (e.name == "TRAILER!!!")
            continue;
        out.push_back(std::move(e));
    }
    return out;
}

} // namespace van::images::cpio
