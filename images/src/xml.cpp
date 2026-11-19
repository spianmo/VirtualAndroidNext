// SPDX-License-Identifier: GPL-2.0-or-later
#include "xml.hpp"

#include <algorithm>
#include <cstdint>

#include "van/images/common.hpp"

namespace van::images::xml {

std::string_view local_part(std::string_view qname)
{
    auto colon = qname.find(':');
    return colon == std::string_view::npos ? qname : qname.substr(colon + 1);
}

std::string trim(std::string_view s)
{
    auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!s.empty() && ws(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && ws(s.back()))
        s.remove_suffix(1);
    return std::string(s);
}

std::string_view Node::local_name() const { return local_part(name); }

const Node *Node::child(std::string_view local) const
{
    for (const auto &c : children)
        if (c.local_name() == local)
            return &c;
    return nullptr;
}

std::vector<const Node *> Node::children_named(std::string_view local) const
{
    std::vector<const Node *> out;
    for (const auto &c : children)
        if (c.local_name() == local)
            out.push_back(&c);
    return out;
}

std::string_view Node::attr(std::string_view local) const
{
    for (const auto &[k, v] : attrs)
        if (local_part(k) == local)
            return v;
    return {};
}

bool Node::has_attr(std::string_view local) const
{
    for (const auto &kv : attrs)
        if (local_part(kv.first) == local)
            return true;
    return false;
}

std::string Node::child_text(std::string_view local) const
{
    const Node *c = child(local);
    return c ? trim(c->text) : std::string();
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view doc) : s_(doc) {}

    Node run()
    {
        if (s_.substr(0, 3) == "\xEF\xBB\xBF")
            pos_ = 3;
        std::vector<Node> stack;
        bool have_root = false;
        Node root;
        while (pos_ < s_.size()) {
            if (s_[pos_] != '<') {
                std::size_t end = s_.find('<', pos_);
                if (end == std::string_view::npos)
                    end = s_.size();
                std::string_view raw = s_.substr(pos_, end - pos_);
                if (stack.empty()) {
                    if (!trim(raw).empty())
                        fail("character data outside the root element");
                } else {
                    stack.back().text += decode(raw);
                }
                pos_ = end;
                continue;
            }
            if (starts("<?")) {
                skip_past("?>");
            } else if (starts("<!--")) {
                skip_past("-->");
            } else if (starts("<![CDATA[")) {
                if (stack.empty())
                    fail("CDATA outside the root element");
                std::size_t start = pos_ + 9;
                std::size_t end = s_.find("]]>", start);
                if (end == std::string_view::npos)
                    fail("unterminated CDATA section");
                stack.back().text.append(s_.substr(start, end - start));
                pos_ = end + 3;
            } else if (starts("<!DOCTYPE")) {
                if (have_root || !stack.empty())
                    fail("DOCTYPE after the root element");
                skip_doctype();
            } else if (starts("</")) {
                pos_ += 2;
                std::string name = read_name();
                skip_ws();
                expect('>');
                if (stack.empty() || stack.back().name != name)
                    fail("mismatched end tag </" + name + ">");
                Node done = std::move(stack.back());
                stack.pop_back();
                if (stack.empty()) {
                    root = std::move(done);
                    have_root = true;
                } else {
                    stack.back().children.push_back(std::move(done));
                }
            } else {
                if (have_root && stack.empty())
                    fail("second root element");
                pos_++;
                Node n;
                n.name = read_name();
                bool empty = read_attrs(n);
                if (empty) {
                    if (stack.empty()) {
                        root = std::move(n);
                        have_root = true;
                    } else {
                        stack.back().children.push_back(std::move(n));
                    }
                } else {
                    stack.push_back(std::move(n));
                    if (stack.size() > 256)
                        fail("elements nested too deeply");
                }
            }
        }
        if (!stack.empty())
            fail("unexpected end of document inside <" + stack.back().name + ">");
        if (!have_root)
            fail("no root element");
        return root;
    }

private:
    [[noreturn]] void fail(const std::string &what) const
    {
        std::size_t line = 1 + std::count(s_.begin(), s_.begin() + std::min(pos_, s_.size()), '\n');
        throw Error("XML line " + std::to_string(line) + ": " + what);
    }

    bool starts(std::string_view p) const { return s_.substr(pos_, p.size()) == p; }

    void skip_past(std::string_view end)
    {
        std::size_t e = s_.find(end, pos_);
        if (e == std::string_view::npos)
            fail("missing '" + std::string(end) + "'");
        pos_ = e + end.size();
    }

    void skip_doctype()
    {
        int depth = 0;
        char quote = 0;
        for (; pos_ < s_.size(); pos_++) {
            char c = s_[pos_];
            if (quote) {
                if (c == quote)
                    quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '[') {
                depth++;
            } else if (c == ']') {
                depth--;
            } else if (c == '>' && depth <= 0) {
                pos_++;
                return;
            }
        }
        fail("unterminated DOCTYPE");
    }

    static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

    void skip_ws()
    {
        while (pos_ < s_.size() && is_ws(s_[pos_]))
            pos_++;
    }

    void expect(char c)
    {
        if (pos_ >= s_.size() || s_[pos_] != c)
            fail(std::string("expected '") + c + "'");
        pos_++;
    }

    std::string read_name()
    {
        std::size_t start = pos_;
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (is_ws(c) || c == '/' || c == '>' || c == '=' || c == '<' || c == '"' ||
                c == '\'')
                break;
            pos_++;
        }
        if (pos_ == start)
            fail("expected a name");
        return std::string(s_.substr(start, pos_ - start));
    }

    // Returns true for an empty-element tag.
    bool read_attrs(Node &n)
    {
        for (;;) {
            skip_ws();
            if (pos_ >= s_.size())
                fail("unterminated start tag <" + n.name + ">");
            if (starts("/>")) {
                pos_ += 2;
                return true;
            }
            if (s_[pos_] == '>') {
                pos_++;
                return false;
            }
            std::string key = read_name();
            skip_ws();
            expect('=');
            skip_ws();
            if (pos_ >= s_.size() || (s_[pos_] != '"' && s_[pos_] != '\''))
                fail("attribute value must be quoted");
            char q = s_[pos_++];
            std::size_t end = s_.find(q, pos_);
            if (end == std::string_view::npos)
                fail("unterminated attribute value");
            std::string_view raw = s_.substr(pos_, end - pos_);
            if (raw.find('<') != std::string_view::npos)
                fail("'<' in attribute value");
            for (const auto &kv : n.attrs)
                if (kv.first == key)
                    fail("duplicate attribute " + key);
            n.attrs.emplace_back(std::move(key), decode(raw));
            pos_ = end + 1;
        }
    }

    static void put_utf8(std::string &out, std::uint32_t cp)
    {
        if (cp < 0x80) {
            out.push_back(char(cp));
        } else if (cp < 0x800) {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xF0 | (cp >> 18)));
            out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }

    std::string decode(std::string_view raw) const
    {
        std::string out;
        out.reserve(raw.size());
        for (std::size_t i = 0; i < raw.size(); i++) {
            char c = raw[i];
            if (c == '\r') {
                // XML end-of-line handling: CR LF and lone CR become LF.
                out.push_back('\n');
                if (i + 1 < raw.size() && raw[i + 1] == '\n')
                    i++;
                continue;
            }
            if (c != '&') {
                out.push_back(c);
                continue;
            }
            std::size_t semi = raw.find(';', i);
            if (semi == std::string_view::npos || semi - i > 12)
                fail("unterminated entity reference");
            std::string_view ent = raw.substr(i + 1, semi - i - 1);
            if (ent == "lt")
                out.push_back('<');
            else if (ent == "gt")
                out.push_back('>');
            else if (ent == "amp")
                out.push_back('&');
            else if (ent == "quot")
                out.push_back('"');
            else if (ent == "apos")
                out.push_back('\'');
            else if (!ent.empty() && ent[0] == '#') {
                std::uint32_t cp = 0;
                bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
                std::string_view digits = ent.substr(hex ? 2 : 1);
                if (digits.empty())
                    fail("empty character reference");
                for (char d : digits) {
                    int v;
                    if (d >= '0' && d <= '9')
                        v = d - '0';
                    else if (hex && d >= 'a' && d <= 'f')
                        v = d - 'a' + 10;
                    else if (hex && d >= 'A' && d <= 'F')
                        v = d - 'A' + 10;
                    else
                        fail("bad character reference &" + std::string(ent) + ";");
                    cp = cp * (hex ? 16 : 10) + std::uint32_t(v);
                    if (cp > 0x10FFFF)
                        fail("character reference out of range");
                }
                if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF))
                    fail("invalid character reference");
                put_utf8(out, cp);
            } else {
                fail("unknown entity &" + std::string(ent) + ";");
            }
            i = semi;
        }
        return out;
    }

    std::string_view s_;
    std::size_t pos_ = 0;
};

} // namespace

Node parse(std::string_view doc) { return Parser(doc).run(); }

} // namespace van::images::xml
