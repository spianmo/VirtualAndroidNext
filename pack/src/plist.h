// SPDX-License-Identifier: GPL-2.0-or-later
//
// A reader of XML property lists (Apple's PropertyList-1.0 DTD: dict, array,
// string, data, date, integer, real, true, false), as a provisioning profile
// carries one.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bytes.h"

namespace van::pack::plist {

struct Value {
    enum class Type { String, Data, Date, Integer, Real, Bool, Array, Dict };
    Type type = Type::String;
    std::string string;          // String
    Bytes data;                  // Data
    std::int64_t integer = 0;    // Integer, Date (Unix seconds), Bool (0/1)
    double real = 0;
    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> dict;   // in document order

    const Value *get(std::string_view key) const;   // Dict only
};

std::optional<Value> parse(std::string_view xml, std::string &error);

} // namespace van::pack::plist
