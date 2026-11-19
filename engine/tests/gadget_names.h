// SPDX-License-Identifier: GPL-2.0-or-later
//
// Gadget names for the tests' diagnostics; the engine library itself carries
// only the gadget addresses (van::kGadgetAddr).
#pragma once

#include "internal.h"

namespace van {

inline const char* const kGadgetName[G_COUNT] = {
#define VAN_G(n) #n,
#include "gadget_list.inc"
#undef VAN_G
};

}  // namespace van
