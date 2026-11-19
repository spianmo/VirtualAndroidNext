// SPDX-License-Identifier: GPL-2.0-or-later
//
// Minimal JSON (RFC 8259) value, writer and reader for manifest.json and
// boot.json. Objects keep insertion order; numbers are 64-bit integers or
// doubles.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::images::json {

class Value {
public:
    enum class Type { Null, Bool, Int, Double, String, Array, Object };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : type_(Type::Bool), b_(b) {}
    Value(int v) : type_(Type::Int), i_(v) {}
    Value(long v) : type_(Type::Int), i_(v) {}
    Value(long long v) : type_(Type::Int), i_(v) {}
    Value(unsigned v) : type_(Type::Int), i_(v) {}
    Value(unsigned long v) : type_(Type::Int), i_(static_cast<std::int64_t>(v)) {}
    Value(unsigned long long v) : type_(Type::Int), i_(static_cast<std::int64_t>(v)) {}
    Value(double v) : type_(Type::Double), d_(v) {}
    Value(const char *s) : type_(Type::String), s_(s) {}
    Value(std::string s) : type_(Type::String), s_(std::move(s)) {}
    Value(std::string_view s) : type_(Type::String), s_(s) {}

    static Value array() { Value v; v.type_ = Type::Array; return v; }
    static Value object() { Value v; v.type_ = Type::Object; return v; }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_object() const { return type_ == Type::Object; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_string() const { return type_ == Type::String; }

    // Accessors throw Error on a type mismatch.
    bool as_bool() const;
    std::int64_t as_int() const;
    double as_double() const;
    const std::string &as_string() const;
    const std::vector<Value> &items() const;
    const std::vector<std::pair<std::string, Value>> &members() const;

    // Object building / lookup.
    Value &set(std::string key, Value v);   // replaces an existing key
    const Value *find(std::string_view key) const;
    const Value &at(std::string_view key) const;   // throws when absent
    // Convenience getters with defaults for optional members.
    std::string get_string(std::string_view key, std::string_view fallback = {}) const;
    std::int64_t get_int(std::string_view key, std::int64_t fallback = 0) const;
    bool get_bool(std::string_view key, bool fallback = false) const;

    Value &push(Value v);   // array append

    std::string dump(int indent = 2) const;

private:
    void write(std::string &out, int indent, int level) const;

    Type type_ = Type::Null;
    bool b_ = false;
    std::int64_t i_ = 0;
    double d_ = 0;
    std::string s_;
    std::vector<Value> a_;
    std::vector<std::pair<std::string, Value>> o_;
};

Value parse(std::string_view text);   // throws Error
std::string quote(std::string_view s);

} // namespace van::images::json
