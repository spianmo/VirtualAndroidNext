// SPDX-License-Identifier: GPL-2.0-or-later
#include "json.h"

#include <cstdio>

namespace van::runtime::json {

const Value* Value::find(std::string_view key) const
{
    if (kind_ != Kind::Object) return nullptr;
    for (const auto& [k, v] : members_) {
        if (k == key) return &v;
    }
    return nullptr;
}

Value Value::make_bool(bool b)
{
    Value v(Kind::Bool);
    v.bool_ = b;
    return v;
}

Value Value::make_int(int64_t i)
{
    Value v(Kind::Int);
    v.int_ = i;
    return v;
}

Value Value::make_string(std::string s)
{
    Value v(Kind::String);
    v.string_ = std::move(s);
    return v;
}

Value Value::make_array(std::vector<Value> items)
{
    Value v(Kind::Array);
    v.items_ = std::move(items);
    return v;
}

Value Value::make_object(std::vector<std::pair<std::string, Value>> members)
{
    Value v(Kind::Object);
    v.members_ = std::move(members);
    return v;
}

namespace {

constexpr int kMaxDepth = 64;

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    bool document(Value& out, std::string* error)
    {
        skip_space();
        if (!value(out, 0)) return report(error);
        skip_space();
        if (pos_ != text_.size()) {
            fail("trailing data");
            return report(error);
        }
        return true;
    }

private:
    bool report(std::string* error) const
    {
        if (error) {
            char at[32];
            std::snprintf(at, sizeof(at), " at byte %zu", pos_);
            *error = what_ + at;
        }
        return false;
    }

    bool fail(const char* what)
    {
        if (what_.empty()) what_ = what;
        return false;
    }

    void skip_space()
    {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
            pos_++;
        }
    }

    bool literal(std::string_view word)
    {
        if (text_.substr(pos_, word.size()) != word) return fail("invalid literal");
        pos_ += word.size();
        return true;
    }

    bool value(Value& out, int depth)
    {
        if (depth >= kMaxDepth) return fail("nesting too deep");
        if (pos_ >= text_.size()) return fail("unexpected end");
        const char c = text_[pos_];
        switch (c) {
        case '{':
            return object(out, depth);
        case '[':
            return array(out, depth);
        case '"': {
            std::string s;
            if (!string(s)) return false;
            out = Value::make_string(std::move(s));
            return true;
        }
        case 't':
            if (!literal("true")) return false;
            out = Value::make_bool(true);
            return true;
        case 'f':
            if (!literal("false")) return false;
            out = Value::make_bool(false);
            return true;
        case 'n':
            if (!literal("null")) return false;
            out = Value::make_null();
            return true;
        default:
            if (c == '-' || (c >= '0' && c <= '9')) return number(out);
            return fail("unexpected character");
        }
    }

    bool number(Value& out)
    {
        bool negative = false;
        if (text_[pos_] == '-') {
            negative = true;
            pos_++;
        }
        if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') return fail("bad number");
        if (text_[pos_] == '0' && pos_ + 1 < text_.size() && text_[pos_ + 1] >= '0' &&
            text_[pos_ + 1] <= '9') {
            return fail("leading zero");
        }
        // Accumulate as a negative number, which has the larger range.
        int64_t acc = 0;
        while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
            const int digit = text_[pos_] - '0';
            if (acc < (INT64_MIN + digit) / 10) return fail("integer out of range");
            acc = acc * 10 - digit;
            pos_++;
        }
        if (pos_ < text_.size() &&
            (text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E')) {
            return fail("only integers are supported");
        }
        if (!negative) {
            if (acc == INT64_MIN) return fail("integer out of range");
            acc = -acc;
        }
        out = Value::make_int(acc);
        return true;
    }

    static int hex(char c)
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    bool hex4(uint32_t& out)
    {
        if (pos_ + 4 > text_.size()) return fail("short \\u escape");
        out = 0;
        for (int i = 0; i < 4; i++) {
            const int h = hex(text_[pos_++]);
            if (h < 0) return fail("bad \\u escape");
            out = out << 4 | static_cast<uint32_t>(h);
        }
        return true;
    }

    static void utf8(std::string& s, uint32_t cp)
    {
        if (cp < 0x80) {
            s += static_cast<char>(cp);
        } else if (cp < 0x800) {
            s += static_cast<char>(0xc0 | (cp >> 6));
            s += static_cast<char>(0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            s += static_cast<char>(0xe0 | (cp >> 12));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            s += static_cast<char>(0x80 | (cp & 0x3f));
        } else {
            s += static_cast<char>(0xf0 | (cp >> 18));
            s += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            s += static_cast<char>(0x80 | (cp & 0x3f));
        }
    }

    bool string(std::string& out)
    {
        pos_++;  // opening quote
        while (true) {
            if (pos_ >= text_.size()) return fail("unterminated string");
            const char c = text_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return fail("control character in string");
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= text_.size()) return fail("unterminated escape");
            const char e = text_[pos_++];
            switch (e) {
            case '"':
            case '\\':
            case '/':
                out += e;
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'u': {
                uint32_t cp = 0;
                if (!hex4(cp)) return false;
                if (cp >= 0xd800 && cp < 0xdc00) {
                    uint32_t low = 0;
                    if (text_.substr(pos_, 2) != "\\u") return fail("lone surrogate");
                    pos_ += 2;
                    if (!hex4(low)) return false;
                    if (low < 0xdc00 || low >= 0xe000) return fail("bad surrogate pair");
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp < 0xe000) {
                    return fail("lone surrogate");
                }
                utf8(out, cp);
                break;
            }
            default:
                return fail("unknown escape");
            }
        }
    }

    bool array(Value& out, int depth)
    {
        pos_++;
        std::vector<Value> items;
        skip_space();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            pos_++;
            out = Value::make_array(std::move(items));
            return true;
        }
        while (true) {
            skip_space();
            Value item;
            if (!value(item, depth + 1)) return false;
            items.push_back(std::move(item));
            skip_space();
            if (pos_ >= text_.size()) return fail("unterminated array");
            const char c = text_[pos_++];
            if (c == ']') break;
            if (c != ',') return fail("expected , or ]");
        }
        out = Value::make_array(std::move(items));
        return true;
    }

    bool object(Value& out, int depth)
    {
        pos_++;
        std::vector<std::pair<std::string, Value>> members;
        skip_space();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            pos_++;
            out = Value::make_object(std::move(members));
            return true;
        }
        while (true) {
            skip_space();
            if (pos_ >= text_.size() || text_[pos_] != '"') return fail("expected a key");
            std::string key;
            if (!string(key)) return false;
            for (const auto& m : members) {
                if (m.first == key) return fail("duplicate key");
            }
            skip_space();
            if (pos_ >= text_.size() || text_[pos_] != ':') return fail("expected :");
            pos_++;
            skip_space();
            Value v;
            if (!value(v, depth + 1)) return false;
            members.emplace_back(std::move(key), std::move(v));
            skip_space();
            if (pos_ >= text_.size()) return fail("unterminated object");
            const char c = text_[pos_++];
            if (c == '}') break;
            if (c != ',') return fail("expected , or }");
        }
        out = Value::make_object(std::move(members));
        return true;
    }

    std::string_view text_;
    size_t pos_ = 0;
    std::string what_;
};

}  // namespace

bool parse(std::string_view text, Value& out, std::string* error)
{
    Parser p(text);
    Value v;
    if (!p.document(v, error)) return false;
    out = std::move(v);
    return true;
}

namespace {

void write_string(std::string& out, const std::string& s)
{
    static const char kHex[] = "0123456789abcdef";
    out += '"';
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out += kHex[c >> 4];
                out += kHex[c & 15];
            } else {
                out += ch;
            }
        }
    }
    out += '"';
}

void write_value(std::string& out, const Value& v)
{
    switch (v.kind()) {
    case Value::Kind::Null: out += "null"; break;
    case Value::Kind::Bool: out += v.as_bool() ? "true" : "false"; break;
    case Value::Kind::Int: out += std::to_string(v.as_int()); break;
    case Value::Kind::String: write_string(out, v.as_string()); break;
    case Value::Kind::Array:
        out += '[';
        for (size_t i = 0; i < v.items().size(); i++) {
            if (i) out += ',';
            write_value(out, v.items()[i]);
        }
        out += ']';
        break;
    case Value::Kind::Object:
        out += '{';
        for (size_t i = 0; i < v.members().size(); i++) {
            if (i) out += ',';
            write_string(out, v.members()[i].first);
            out += ':';
            write_value(out, v.members()[i].second);
        }
        out += '}';
        break;
    }
}

}  // namespace

std::string write(const Value& v)
{
    std::string out;
    write_value(out, v);
    return out;
}

}  // namespace van::runtime::json
