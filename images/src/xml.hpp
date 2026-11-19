// SPDX-License-Identifier: GPL-2.0-or-later
//
// A small non-validating XML reader for the SDK index files: elements,
// attributes, character data, CDATA, comments, processing instructions and a
// skipped DOCTYPE; the predefined entities and numeric character references.
// Names keep their prefix; lookups match local names (namespaces ignored).
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::images::xml {

struct Node {
    std::string name;                                        // qualified name
    std::vector<std::pair<std::string, std::string>> attrs;  // qualified name, value
    std::string text;                                        // character data of this element
    std::vector<Node> children;

    std::string_view local_name() const;
    const Node *child(std::string_view local) const;          // first match
    std::vector<const Node *> children_named(std::string_view local) const;
    std::string_view attr(std::string_view local) const;      // "" when absent
    bool has_attr(std::string_view local) const;
    std::string child_text(std::string_view local) const;     // trimmed text of child
};

std::string_view local_part(std::string_view qname);
std::string trim(std::string_view s);

// Parses a whole document and returns its root element. Throws Error with a
// line number on malformed input.
Node parse(std::string_view doc);

} // namespace van::images::xml
