// SPDX-License-Identifier: GPL-2.0-or-later
//
// API levels and Android release names.
#include <charconv>

#include "van/images/catalog.hpp"

namespace van::images {

namespace {

bool parse_uint(std::string_view s, int &out)
{
    if (s.empty() || s.size() > 6)
        return false;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc() && p == s.data() + s.size() && out >= 0;
}

} // namespace

ApiLevel ApiLevel::parse(std::string_view s)
{
    ApiLevel a;
    a.text = std::string(s);
    std::string_view t = s;
    if (!t.empty() && (t.back() == 'x' || t.back() == 'X')) {
        a.extension_suffix = true;
        t.remove_suffix(1);
    }
    auto dot = t.find('.');
    bool ok = dot == std::string_view::npos
                  ? parse_uint(t, a.major)
                  : parse_uint(t.substr(0, dot), a.major) && parse_uint(t.substr(dot + 1), a.minor);
    if (!ok || a.major == 0)
        throw Error("malformed API level '" + std::string(s) + "'");
    return a;
}

std::string ApiLevel::canonical() const
{
    // The index writes "37.0" for Android 17 and "36" for Android 16; both
    // forms stay as published, only the extension suffix is dropped.
    std::string t = text;
    if (extension_suffix && !t.empty())
        t.pop_back();
    return t;
}

int compare(const ApiLevel &a, const ApiLevel &b)
{
    if (a.major != b.major)
        return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor)
        return a.minor < b.minor ? -1 : 1;
    return 0;
}

std::string android_release_name(int api)
{
    static const char *const names[] = {
        nullptr, "1.0", "1.1", "1.5", "1.6", "2.0", "2.0.1", "2.1", "2.2",   // 0..8
        "2.3", "2.3.3", "3.0", "3.1", "3.2", "4.0", "4.0.3", "4.1", "4.2",    // 9..17
        "4.3", "4.4", "4.4W", "5.0", "5.1", "6.0", "7.0", "7.1", "8.0",       // 18..26
        "8.1", "9", "10", "11", "12", "12L", "13", "14", "15", "16", "17",    // 27..37
    };
    if (api <= 0 || api >= int(sizeof names / sizeof names[0]))
        return {};
    return names[api];
}

} // namespace van::images
