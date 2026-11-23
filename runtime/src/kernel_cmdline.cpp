// SPDX-License-Identifier: GPL-2.0-or-later
//
// The kernel's command line (kernel_cmdline.h).
#include "kernel_cmdline.h"

namespace van::runtime {
namespace {

// isspace() of the kernel's ctype (and of the C locale)
bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

}  // namespace

std::vector<std::string> cmdline_words(std::string_view s)
{
    std::vector<std::string> out;
    size_t p = 0;
    while (p < s.size()) {
        while (p < s.size() && is_space(s[p])) p++;
        if (p >= s.size()) break;
        // as next_arg(): a quote at the start, the first '=', the end at
        // whitespace outside quotes
        bool quoted = false, in_quote = false;
        if (s[p] == '"') {
            quoted = in_quote = true;
            p++;
        }
        const size_t start = p;
        size_t eq = std::string_view::npos;
        for (; p < s.size(); p++) {
            if (is_space(s[p]) && !in_quote) break;
            if (eq == std::string_view::npos && s[p] == '=') eq = p;
            if (s[p] == '"') in_quote = !in_quote;
        }
        size_t end = p;
        const bool value_quoted = eq != std::string_view::npos && eq + 1 < end && s[eq + 1] == '"';
        if ((quoted || value_quoted) && end > start && s[end - 1] == '"') end--;
        std::string word;
        if (value_quoted) {
            word.assign(s.substr(start, eq + 1 - start));
            if (end > eq + 2) word.append(s.substr(eq + 2, end - eq - 2));
        } else {
            word.assign(s.substr(start, end - start));
        }
        out.push_back(std::move(word));
    }
    return out;
}

std::string cmdline_value(std::string_view cmdline, std::string_view key)
{
    std::string value;
    for (const std::string& w : cmdline_words(cmdline))
        if (w.compare(0, key.size(), key) == 0) value = w.substr(key.size());
    return value;
}

bool cmdline_word(std::string_view word, std::string* out)
{
    // a newline or another control character would end a line of the logs
    if (word.empty()) return false;
    size_t space = std::string_view::npos;
    for (size_t i = 0; i < word.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(word[i]);
        if (c == '"' || c == 0x7f || (c < 0x20 && c != '\t')) return false;
        if ((c == ' ' || c == '\t') && space == std::string_view::npos) space = i;
    }
    if (space == std::string_view::npos) {
        out->assign(word);
        return true;
    }
    const size_t eq = word.find('=');
    const size_t open = eq != std::string_view::npos && eq < space ? eq + 1 : 0;
    out->assign(word.substr(0, open));
    out->append("\"");
    out->append(word.substr(open));
    out->append("\"");
    return true;
}

}  // namespace van::runtime
