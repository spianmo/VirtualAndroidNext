/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * van_codegen: the generator of native units for the engine's region ABI
 * (engine/README.md, "Native units"). It turns the bytes of one guest page and
 * its entry points into a van_unit (engine.h) and its host code; the code
 * keeps the guest registers of the unit's map in host registers and never
 * names x18.
 *
 * Status: the library carries the ABI it generates for; the generator itself
 * is not built yet.
 */
#ifndef VAN_CODEGEN_H
#define VAN_CODEGEN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The VAN_UNIT_ABI_VERSION the generator emits units for. */
uint32_t van_codegen_abi_version(void);

/* Host register that holds guest register guest (0-30 for x0-x30, 31 for SP)
   in region code with map (VAN_UNIT_MAP_*); -1 when it lives in
   van_cpu_state or the map or register is unknown. */
int van_codegen_host_reg(uint32_t map, uint32_t guest);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* VAN_CODEGEN_H */
