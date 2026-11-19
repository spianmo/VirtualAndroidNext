// SPDX-License-Identifier: GPL-2.0-or-later
#include "props.hpp"

#include "van/images/common.hpp"
#include "xml.hpp"

namespace van::images::props {

namespace {

std::vector<std::string_view> lines(std::string_view text)
{
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        auto nl = text.find('\n', pos);
        std::string_view l = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos
                                                                         : nl - pos);
        if (!l.empty() && l.back() == '\r')
            l.remove_suffix(1);
        out.push_back(l);
        if (nl == std::string_view::npos)
            break;
        pos = nl + 1;
    }
    return out;
}

} // namespace

std::map<std::string, std::string> parse_build_prop(std::string_view text)
{
    std::map<std::string, std::string> m;
    for (auto l : lines(text)) {
        std::string t = xml::trim(l);
        if (t.empty() || t[0] == '#')
            continue;
        auto eq = t.find('=');
        if (eq == std::string::npos)
            continue;   // "import" lines and similar
        std::string k = xml::trim(std::string_view(t).substr(0, eq));
        if (!k.empty())
            m[k] = xml::trim(std::string_view(t).substr(eq + 1));
    }
    return m;
}

std::map<std::string, std::string> parse_properties(std::string_view text)
{
    std::map<std::string, std::string> m;
    auto ls = lines(text);
    for (std::size_t i = 0; i < ls.size(); i++) {
        std::string logical(ls[i]);
        // Line continuation: an odd number of trailing backslashes.
        auto odd_backslashes = [](const std::string &s) {
            std::size_t n = 0;
            for (auto it = s.rbegin(); it != s.rend() && *it == '\\'; ++it)
                n++;
            return n % 2 == 1;
        };
        while (odd_backslashes(logical) && i + 1 < ls.size()) {
            logical.pop_back();
            std::string next = xml::trim(ls[++i]);
            logical += next;
        }
        std::string t = xml::trim(logical);
        if (t.empty() || t[0] == '#' || t[0] == '!')
            continue;
        std::string key, value;
        bool in_value = false, esc = false;
        for (std::size_t j = 0; j < t.size(); j++) {
            char c = t[j];
            std::string &dst = in_value ? value : key;
            if (esc) {
                switch (c) {
                case 'n': dst.push_back('\n'); break;
                case 't': dst.push_back('\t'); break;
                case 'r': dst.push_back('\r'); break;
                default: dst.push_back(c);
                }
                esc = false;
                continue;
            }
            if (c == '\\') {
                esc = true;
                continue;
            }
            if (!in_value && (c == '=' || c == ':' || c == ' ' || c == '\t')) {
                in_value = true;
                // Skip the separator and surrounding blanks.
                while (j + 1 < t.size() && (t[j + 1] == ' ' || t[j + 1] == '\t'))
                    j++;
                if (c != '=' && c != ':' && j + 1 < t.size() && (t[j + 1] == '=' || t[j + 1] == ':')) {
                    j++;
                    while (j + 1 < t.size() && (t[j + 1] == ' ' || t[j + 1] == '\t'))
                        j++;
                }
                continue;
            }
            dst.push_back(c);
        }
        if (!key.empty())
            m[key] = value;
    }
    return m;
}

std::vector<std::string> parse_advanced_features(std::string_view text)
{
    std::vector<std::string> on;
    for (auto l : lines(text)) {
        std::string t = xml::trim(l);
        if (t.empty() || t[0] == '#' || t[0] == ';')
            continue;
        auto eq = t.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = xml::trim(std::string_view(t).substr(0, eq));
        std::string v = xml::trim(std::string_view(t).substr(eq + 1));
        if (!k.empty() && v == "on")
            on.push_back(k);
    }
    return on;
}

std::map<std::string, std::string> parse_verified_boot_params(std::string_view text)
{
    std::map<std::string, std::string> m;
    for (auto l : lines(text)) {
        std::string t = xml::trim(l);
        if (t.rfind("param:", 0) != 0)
            continue;
        std::string v = xml::trim(std::string_view(t).substr(6));
        if (v.size() < 2 || v.front() != '"' || v.back() != '"')
            throw Error("VerifiedBootParams: malformed line '" + t + "'");
        v = v.substr(1, v.size() - 2);
        auto eq = v.find('=');
        if (eq == std::string::npos || eq == 0)
            throw Error("VerifiedBootParams: parameter without '=': '" + v + "'");
        m[v.substr(0, eq)] = v.substr(eq + 1);
    }
    return m;
}

} // namespace van::images::props
