// SPDX-License-Identifier: GPL-2.0-or-later
//
// Shared types of the images component: the error type and the progress
// callback used by every long operation.
#pragma once

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace van::images {

// Every failure of the library is reported as Error (or a subclass); only
// std::bad_alloc passes through as it is.
class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Thrown when a progress callback asked to stop.
class Cancelled : public Error {
public:
    Cancelled() : Error("cancelled") {}
};

// Called with a stage name ("verify", "extract", "userdata", ...), the bytes
// done and the total (0 when unknown). Returning false cancels the operation,
// which then throws Cancelled and leaves no partial result behind.
using Progress = std::function<bool(std::string_view stage, std::uint64_t done,
                                    std::uint64_t total)>;

inline void report(const Progress &p, std::string_view stage, std::uint64_t done,
                   std::uint64_t total)
{
    if (p && !p(stage, done, total))
        throw Cancelled();
}

} // namespace van::images
