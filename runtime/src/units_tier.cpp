// SPDX-License-Identifier: GPL-2.0-or-later
//
// The freestanding kernel's host on the Mac and Linux: native units for the
// engine from a page set (engine_units; engine/codegen/README.md, Page sets),
// generated when the engine is created and registered before any guest code
// runs. Development and measurement only: never built for iOS.
#include <cstdio>
#include <cstring>
#include <string>

#include "van/codegen.h"
#include "van/engine.h"

namespace van::runtime::kernel {

// Generates and registers the units of the page set at path with map
// "pinned" (default) or "state"; returns the tier (null: none) and the line
// to log in *message. kernel_host.cpp declares these two (VAN_UNITS_TIER).
void* units_tier_load(van_engine* e, const std::string& path, const std::string& map, std::string* message)
{
    if (path.empty()) return nullptr;
    const uint32_t m = map == "state" ? VAN_UNIT_MAP_STATE : VAN_UNIT_MAP_PINNED;
    char err[256] = {};
    van_codegen_tier* tier = van_codegen_tier_load(e, path.c_str(), m, err, sizeof(err));
    char line[512];
    if (!tier) {
        std::snprintf(line, sizeof(line), "van-kernel: engine units: %s; running on gadgets only\n", err);
        *message = line;
        return nullptr;
    }
    const van_codegen_tier_info* i = van_codegen_tier_info_of(tier);
    std::snprintf(line, sizeof(line),
                  "van-kernel: engine units: %u units of %u pages (%llu guest instructions, %llu bytes of code, "
                  "map %s), %u pages with other words, %u refused\n",
                  i->units, i->pages, static_cast<unsigned long long>(i->covered_words),
                  static_cast<unsigned long long>(i->code_bytes), m == VAN_UNIT_MAP_STATE ? "state" : "pinned",
                  i->bad_pages, i->failed);
    *message = line;
    return tier;
}

// After van_engine_destroy().
void units_tier_destroy(void* tier)
{
    van_codegen_tier_destroy(static_cast<van_codegen_tier*>(tier));
}

}  // namespace van::runtime::kernel
