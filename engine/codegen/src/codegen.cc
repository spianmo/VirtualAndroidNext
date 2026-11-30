// SPDX-License-Identifier: GPL-2.0-or-later
//
// van_codegen: the region ABI the generator emits for (van_unit_abi.h, written
// by engine/gen/gen_gadgets.py).
#include "van/codegen.h"

#include "van/engine.h"
#include "van_unit_abi.h"

namespace {

constexpr uint8_t kPinnedMap[32] = VAN_RGN_MAP_INIT;

constexpr bool map_avoids_x18() {
    for (uint8_t h : kPinnedMap)
        if (h == 18) return false;
    return true;
}
static_assert(map_avoids_x18(), "the register map never uses host register 18");
static_assert(VAN_RGN_ABI_VERSION == VAN_UNIT_ABI_VERSION);
static_assert(VAN_RGN_MAP_PINNED == VAN_UNIT_MAP_PINNED && VAN_RGN_MAP_STATE == VAN_UNIT_MAP_STATE);

}  // namespace

extern "C" {

uint32_t van_codegen_abi_version(void) { return VAN_UNIT_ABI_VERSION; }

int van_codegen_host_reg(uint32_t map, uint32_t guest) {
    if (map != VAN_UNIT_MAP_PINNED || guest > 31) return -1;
    const uint8_t h = kPinnedMap[guest];
    return h == 0xff ? -1 : int(h);
}

}  // extern "C"
