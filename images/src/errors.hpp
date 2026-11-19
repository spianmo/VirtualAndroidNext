// SPDX-License-Identifier: GPL-2.0-or-later
//
// The public functions report every failure as Error (common.hpp). Standard
// library failures (std::filesystem::filesystem_error, std::out_of_range,
// ...) are translated at the entry points with as_error(); std::bad_alloc
// passes through unchanged.
#pragma once

#include <exception>
#include <new>
#include <utility>

#include "van/images/common.hpp"

namespace van::images {

template <class Fn> decltype(auto) as_error(Fn &&fn)
{
    try {
        return std::forward<Fn>(fn)();
    } catch (const Error &) {
        throw;
    } catch (const std::bad_alloc &) {
        throw;
    } catch (const std::exception &e) {
        throw Error(e.what());
    }
}

} // namespace van::images
