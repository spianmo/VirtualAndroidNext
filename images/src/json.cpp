// SPDX-License-Identifier: GPL-2.0-or-later
#include "json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "van/images/common.hpp"

namespace van::images::json {

namespace {

[[noreturn]] void type_error(const char *want) { throw Error(std::string("JSON: expected ") + want); }

} // namespace

bool Value::as_bool() const
{
    if (type_ != Type::Bool)
        type_error("a boolean");
    return b_;
}

std::int64_t Value::as_int() const
{
    if (type_ == Type::Int)
        return i_;
    if (type_ == Type::Double && std::floor(d_) == d_)
        return static_cast<std::int64_t>(d_);
    type_error("an integer");
}

double Value::as_double() const
{
    if (type_ == Type::Double)
        return d_;
    if (type_ == Type::Int)
        return double(i_);
    type_error("a number");
}

const std::string &Value::as_string() const
{
    if (type_ != Type::String)
        type_error("a string");
    return s_;
}

const std::vector<Value> &Value::items() const
{
    if (type_ != Type::Array)
        type_error("an array");
    return a_;
}

const std::vector<std::pair<std::string, Value>> &Value::members() const
{
    if (type_ != Type::Object)
        type_error("an object");
    return o_;
}

Value &Value::set(std::string key, Value v)
{
    if (type_ == Type::Null)
        type_ = Type::Object;
    if (type_ != Type::Object)
        type_error("an object");
    for (auto &kv : o_)
        if (kv.first == key) {
            kv.second = std::move(v);
            return kv.second;
        }
    o_.emplace_back(std::move(key), std::move(v));
    return o_.back().second;
}

const Value *Value::find(std::string_view key) const
{
    if (type_ != Type::Object)
        return nullptr;
    for (const auto &kv : o_)
        if (kv.first == key)
            return &kv.second;
    return nullptr;
}

const Value &Value::at(std::string_view key) const
{
    const Value *v = find(key);
    if (!v)
        throw Error("JSON: missing member '" + std::string(key) + "'");
    return *v;
}

std::string Value::get_string(std::string_view key, std::string_view fallback) const
{
    const Value *v = find(key);
    return v && !v->is_null() ? v->as_string() : std::string(fallback);
}

std::int64_t Value::get_int(std::string_view key, std::int64_t fallback) const
{
    const Value *v = find(key);
    return v && !v->is_null() ? v->as_int() : fallback;
}

bool Value::get_bool(std::string_view key, bool fallback) const
{
    const Value *v = find(key);
    return v && !v->is_null() ? v->as_bool() : fallback;
}

Value &Value::push(Value v)
{
    if (type_ == Type::Null)
        type_ = Type::Array;
    if (type_ != Type::Array)
        type_error("an array");
    a_.push_back(std::move(v));
    return a_.back();
}

std::string quote(std::string_view s)
{
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(char(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

void Value::write(std::string &out, int indent, int level) const
{
    auto newline = [&](int lvl) {
        if (indent > 0) {
            out.push_back('\n');
            out.append(std::size_t(indent * lvl), ' ');
        }
    };
    switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += b_ ? "true" : "false"; break;
    case Type::Int: out += std::to_string(i_); break;
    case Type::Double: {
        if (!std::isfinite(d_))
            throw Error("JSON: non-finite number");
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.17g", d_);
        out += buf;
        break;
    }
    case Type::String: out += quote(s_); break;
    case Type::Array:
        if (a_.empty()) {
            out += "[]";
            break;
        }
        out.push_back('[');
        for (std::size_t i = 0; i < a_.size(); i++) {
            if (i)
                out.push_back(',');
            newline(level + 1);
            a_[i].write(out, indent, level + 1);
        }
        newline(level);
        out.push_back(']');
        break;
    case Type::Object:
        if (o_.empty()) {
            out += "{}";
            break;
        }
        out.push_back('{');
        for (std::size_t i = 0; i < o_.size(); i++) {
            if (i)
                out.push_back(',');
            newline(level + 1);
            out += quote(o_[i].first);
            out += indent > 0 ? ": " : ":";
            o_[i].second.write(out, indent, level + 1);
        }
        newline(level);
        out.push_back('}');
        break;
    }
}

std::string Value::dump(int indent) const
{
    std::string out;
    write(out, indent, 0);
    if (indent > 0)
        out.push_back('\n');
    return out;
}

namespace {

class Reader {
public:
    explicit Reader(std::string_view s) : s_(s) {}

    Value run()
    {
        Value v = value(0);
        ws();
        if (p_ != s_.size())
            fail("trailing characters");
        return v;
    }

private:
    [[noreturn]] void fail(const std::string &what) const
    {
        throw Error("JSON offset " + std::to_string(p_) + ": " + what);
    }

    void ws()
    {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\n' || s_[p_] == '\r'))
            p_++;
    }

    bool lit(std::string_view w)
    {
        if (s_.substr(p_, w.size()) == w) {
            p_ += w.size();
            return true;
        }
        return false;
    }

    Value value(int depth)
    {
        if (depth > 64)
            fail("nested too deeply");
        ws();
        if (p_ >= s_.size())
            fail("unexpected end");
        char c = s_[p_];
        if (c == '{') {
            p_++;
            Value o = Value::object();
            ws();
            if (p_ < s_.size() && s_[p_] == '}') {
                p_++;
                return o;
            }
            for (;;) {
                ws();
                if (p_ >= s_.size() || s_[p_] != '"')
                    fail("expected a member name");
                std::string k = string();
                ws();
                if (p_ >= s_.size() || s_[p_] != ':')
                    fail("expected ':'");
                p_++;
                o.set(std::move(k), value(depth + 1));
                ws();
                if (p_ < s_.size() && s_[p_] == ',') {
                    p_++;
                    continue;
                }
                if (p_ < s_.size() && s_[p_] == '}') {
                    p_++;
                    return o;
                }
                fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            p_++;
            Value a = Value::array();
            ws();
            if (p_ < s_.size() && s_[p_] == ']') {
                p_++;
                return a;
            }
            for (;;) {
                a.push(value(depth + 1));
                ws();
                if (p_ < s_.size() && s_[p_] == ',') {
                    p_++;
                    continue;
                }
                if (p_ < s_.size() && s_[p_] == ']') {
                    p_++;
                    return a;
                }
                fail("expected ',' or ']'");
            }
        }
        if (c == '"')
            return Value(string());
        if (lit("true"))
            return Value(true);
        if (lit("false"))
            return Value(false);
        if (lit("null"))
            return Value();
        return number();
    }

    Value number()
    {
        std::size_t start = p_;
        bool is_double = false;
        if (p_ < s_.size() && s_[p_] == '-')
            p_++;
        while (p_ < s_.size()) {
            char c = s_[p_];
            if (c >= '0' && c <= '9') {
                p_++;
            } else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
                is_double = true;
                p_++;
            } else {
                break;
            }
        }
        std::string_view t = s_.substr(start, p_ - start);
        if (t.empty() || t == "-")
            fail("expected a value");
        if (!is_double) {
            long long v = 0;
            auto [q, ec] = std::from_chars(t.data(), t.data() + t.size(), v);
            if (ec == std::errc() && q == t.data() + t.size())
                return Value(v);
        }
        std::string tmp(t);
        char *end = nullptr;
        double d = std::strtod(tmp.c_str(), &end);
        if (end != tmp.c_str() + tmp.size())
            fail("malformed number");
        return Value(d);
    }

    unsigned hex4()
    {
        if (p_ + 4 > s_.size())
            fail("short \\u escape");
        unsigned v = 0;
        for (int i = 0; i < 4; i++) {
            char c = s_[p_++];
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f')
                v |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                v |= unsigned(c - 'A' + 10);
            else
                fail("bad \\u escape");
        }
        return v;
    }

    std::string string()
    {
        p_++;   // opening quote
        std::string out;
        for (;;) {
            if (p_ >= s_.size())
                fail("unterminated string");
            char c = s_[p_++];
            if (c == '"')
                return out;
            if (static_cast<unsigned char>(c) < 0x20)
                fail("control character in string");
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (p_ >= s_.size())
                fail("unterminated escape");
            char e = s_[p_++];
            switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (!lit("\\u"))
                        fail("lone surrogate");
                    unsigned lo = hex4();
                    if (lo < 0xDC00 || lo > 0xDFFF)
                        fail("bad surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    fail("lone surrogate");
                }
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
                break;
            }
            default: fail("bad escape");
            }
        }
    }

    std::string_view s_;
    std::size_t p_ = 0;
};

} // namespace

Value parse(std::string_view text) { return Reader(text).run(); }

} // namespace van::images::json
