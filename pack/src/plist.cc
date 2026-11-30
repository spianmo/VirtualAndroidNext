// SPDX-License-Identifier: GPL-2.0-or-later
#include "plist.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>

#include "base64.h"
#include "der.h"

namespace van::pack::plist {

const Value *Value::get(std::string_view key) const
{
    for (const auto &[k, v] : dict)
        if (k == key)
            return &v;
    return nullptr;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view s) : s_(s) {}

    std::optional<Value> document(std::string &error)
    {
        skip_misc();
        if (!take("<plist"))
            return fail(error, "no <plist> element");
        if (!skip_to('>'))
            return fail(error, "unterminated <plist>");
        bool empty = s_[pos_ - 2] == '/';
        if (empty)
            return fail(error, "empty <plist>");
        skip_misc();
        Value v;
        if (!value(v, error, 0))
            return std::nullopt;
        skip_misc();
        if (!take("</plist>"))
            return fail(error, "no </plist>");
        return v;
    }

private:
    std::optional<Value> fail(std::string &error, const std::string &what)
    {
        error = "plist: " + what + " at offset " + std::to_string(pos_);
        return std::nullopt;
    }

    bool take(std::string_view t)
    {
        if (s_.substr(pos_, t.size()) != t)
            return false;
        pos_ += t.size();
        return true;
    }

    bool skip_to(char c)
    {
        std::size_t q = s_.find(c, pos_);
        if (q == std::string_view::npos)
            return false;
        pos_ = q + 1;
        return true;
    }

    void skip_space()
    {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r'))
            pos_++;
    }

    // whitespace, the XML declaration, the doctype and comments
    void skip_misc()
    {
        while (true) {
            skip_space();
            if (s_.substr(pos_, 4) == "<!--") {
                std::size_t q = s_.find("-->", pos_);
                pos_ = q == std::string_view::npos ? s_.size() : q + 3;
            } else if (s_.substr(pos_, 2) == "<?" || s_.substr(pos_, 2) == "<!") {
                if (!skip_to('>'))
                    pos_ = s_.size();
            } else {
                return;
            }
        }
    }

    // the tag name at '<'; `empty` is set for <name/>
    bool open_tag(std::string &name, bool &empty)
    {
        if (pos_ >= s_.size() || s_[pos_] != '<')
            return false;
        std::size_t q = s_.find('>', pos_);
        if (q == std::string_view::npos)
            return false;
        std::string_view inner = s_.substr(pos_ + 1, q - pos_ - 1);
        empty = !inner.empty() && inner.back() == '/';
        if (empty)
            inner.remove_suffix(1);
        std::size_t sp = inner.find_first_of(" \t\r\n");
        name = std::string(inner.substr(0, sp));
        pos_ = q + 1;
        return !name.empty() && name[0] != '/';
    }

    // the text up to </name>, entities decoded
    bool text_until(const std::string &name, std::string &out)
    {
        std::string close = "</" + name + ">";
        std::size_t q = s_.find(close, pos_);
        if (q == std::string_view::npos)
            return false;
        std::string_view raw = s_.substr(pos_, q - pos_);
        pos_ = q + close.size();
        out.clear();
        for (std::size_t i = 0; i < raw.size(); i++) {
            if (raw[i] != '&') {
                out.push_back(raw[i]);
                continue;
            }
            std::size_t semi = raw.find(';', i);
            if (semi == std::string_view::npos)
                return false;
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
                unsigned cp = 0;
                bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
                std::string_view digits = ent.substr(hex ? 2 : 1);
                auto r = std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
                if (r.ec != std::errc() || cp > 0x10ffff)
                    return false;
                if (cp < 0x80) {
                    out.push_back(char(cp));
                } else if (cp < 0x800) {
                    out.push_back(char(0xc0 | cp >> 6));
                    out.push_back(char(0x80 | (cp & 0x3f)));
                } else if (cp < 0x10000) {
                    out.push_back(char(0xe0 | cp >> 12));
                    out.push_back(char(0x80 | (cp >> 6 & 0x3f)));
                    out.push_back(char(0x80 | (cp & 0x3f)));
                } else {
                    out.push_back(char(0xf0 | cp >> 18));
                    out.push_back(char(0x80 | (cp >> 12 & 0x3f)));
                    out.push_back(char(0x80 | (cp >> 6 & 0x3f)));
                    out.push_back(char(0x80 | (cp & 0x3f)));
                }
            } else {
                return false;
            }
            i = semi;
        }
        return true;
    }

    bool value(Value &v, std::string &error, int depth)
    {
        if (depth > 64) {
            fail(error, "nested too deeply");
            return false;
        }
        std::string name;
        bool empty = false;
        std::size_t at = pos_;
        if (!open_tag(name, empty)) {
            pos_ = at;
            fail(error, "expected a value");
            return false;
        }
        if (name == "dict") {
            v.type = Value::Type::Dict;
            if (empty)
                return true;
            while (true) {
                skip_misc();
                if (take("</dict>"))
                    return true;
                std::string key, tag;
                bool kempty = false;
                if (!open_tag(tag, kempty) || tag != "key") {
                    fail(error, "expected <key>");
                    return false;
                }
                if (!kempty && !text_until("key", key)) {
                    fail(error, "unterminated <key>");
                    return false;
                }
                skip_misc();
                Value item;
                if (!value(item, error, depth + 1))
                    return false;
                v.dict.emplace_back(std::move(key), std::move(item));
            }
        }
        if (name == "array") {
            v.type = Value::Type::Array;
            if (empty)
                return true;
            while (true) {
                skip_misc();
                if (take("</array>"))
                    return true;
                Value item;
                if (!value(item, error, depth + 1))
                    return false;
                v.array.push_back(std::move(item));
            }
        }
        if (name == "true" || name == "false") {
            v.type = Value::Type::Bool;
            v.integer = name == "true";
            if (!empty && !take("</" + name + ">")) {
                fail(error, "unterminated <" + name + ">");
                return false;
            }
            return true;
        }
        std::string text;
        if (!empty && !text_until(name, text)) {
            fail(error, "unterminated <" + name + ">");
            return false;
        }
        if (name == "string") {
            v.type = Value::Type::String;
            v.string = std::move(text);
            return true;
        }
        if (name == "data") {
            v.type = Value::Type::Data;
            auto d = base64_decode(text);
            if (!d) {
                fail(error, "malformed <data>");
                return false;
            }
            v.data = std::move(*d);
            return true;
        }
        if (name == "integer") {
            v.type = Value::Type::Integer;
            std::string_view t = text;
            while (!t.empty() && (t.front() == ' ' || t.front() == '\n' || t.front() == '\t'))
                t.remove_prefix(1);
            while (!t.empty() && (t.back() == ' ' || t.back() == '\n' || t.back() == '\t'))
                t.remove_suffix(1);
            auto r = std::from_chars(t.data(), t.data() + t.size(), v.integer);
            if (r.ec != std::errc() || r.ptr != t.data() + t.size()) {
                fail(error, "malformed <integer>");
                return false;
            }
            return true;
        }
        if (name == "real") {
            v.type = Value::Type::Real;
            char *end = nullptr;
            v.real = std::strtod(text.c_str(), &end);
            return true;
        }
        if (name == "date") {
            // ISO 8601 as the DTD writes it: YYYY-MM-DDThh:mm:ssZ
            v.type = Value::Type::Date;
            int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
            if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' ||
                text[16] != ':' || text[19] != 'Z' ||
                std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ", &y, &mo, &d, &h, &mi, &s) != 6) {
                fail(error, "malformed <date>");
                return false;
            }
            v.integer = der::unix_from_civil(y, mo, d, h, mi, s);
            return true;
        }
        fail(error, "unknown element <" + name + ">");
        return false;
    }

    std::string_view s_;
    std::size_t pos_ = 0;
};

} // namespace

std::optional<Value> parse(std::string_view xml, std::string &error)
{
    Parser p(xml);
    return p.document(error);
}

} // namespace van::pack::plist
