// SPDX-License-Identifier: GPL-2.0-or-later
//
// The kernel's command line as Linux's parameter parsing reads it
// (next_arg() of kernel/params.c, which the freestanding kernel's split of
// its command line follows): words separated by whitespace outside double
// quotes; a word that starts with a quote, or whose value after its first
// '=' does, has those quotes and the one that ends the word left out, so
// key="/a b/c" and "key=/a b/c" are the word key=/a b/c. The runtime puts
// a path with whitespace (an application's "Application Support") on the
// command line that way.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace van::runtime {

// The words of a command line, without their quotes
std::vector<std::string> cmdline_words(std::string_view cmdline);

// The value of the last word that starts with key (such as "mem="), or
// empty when no word does
std::string cmdline_value(std::string_view cmdline, std::string_view key);

// A word as it goes on the command line: as it is without whitespace, else
// with its value after the first '=' (the whole word when no '=' comes
// before the whitespace) in double quotes. False, and *out untouched, for a
// word the command line cannot carry: empty, or holding a double quote or
// a control character other than a tab.
bool cmdline_word(std::string_view word, std::string* out);

}  // namespace van::runtime
