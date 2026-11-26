// SPDX-License-Identifier: GPL-2.0-or-later
//
// A small JSON reader without exceptions, for boot.json (images/README.md):
// objects keep their key order, numbers are 64-bit integers (boot.json has
// no fractions), strings are UTF-8 with the standard escapes.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::runtime::json {

class Value {
public:
    enum class Kind { Null, Bool, Int, String, Array, Object };

    Value() = default;

    Kind kind() const { return kind_; }
    bool is_null() const { return kind_ == Kind::Null; }
    bool is_bool() const { return kind_ == Kind::Bool; }
    bool is_int() const { return kind_ == Kind::Int; }
    bool is_string() const { return kind_ == Kind::String; }
    bool is_array() const { return kind_ == Kind::Array; }
    bool is_object() const { return kind_ == Kind::Object; }

    bool as_bool() const { return bool_; }
    int64_t as_int() const { return int_; }
    const std::string& as_string() const { return string_; }
    const std::vector<Value>& items() const { return items_; }
    const std::vector<std::pair<std::string, Value>>& members() const { return members_; }

    // Member of an object, or nullptr.
    const Value* find(std::string_view key) const;

    static Value make_null() { return Value(Kind::Null); }
    static Value make_bool(bool b);
    static Value make_int(int64_t i);
    static Value make_string(std::string s);
    static Value make_array(std::vector<Value> items);
    static Value make_object(std::vector<std::pair<std::string, Value>> members);

private:
    explicit Value(Kind kind) : kind_(kind) {}

    Kind kind_ = Kind::Null;
    bool bool_ = false;
    int64_t int_ = 0;
    std::string string_;
    std::vector<Value> items_;
    std::vector<std::pair<std::string, Value>> members_;
};

// Parses a whole document. Returns false with a reason (and the byte
// offset) on malformed input, fractions, exponents, integers that do not
// fit in 64 bits, nesting deeper than 64 or trailing data.
bool parse(std::string_view text, Value& out, std::string* error);

// The value as a document parse() reads back: objects in their key order,
// strings with the standard escapes (control characters as \u00XX), no
// whitespace.
std::string write(const Value& v);

}  // namespace van::runtime::json
