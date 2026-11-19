// SPDX-License-Identifier: GPL-2.0-or-later
//
// ID-register reads at EL0, with Linux's emulation rules (arm64
// emulate_sys_reg): CRm 0 exposes MIDR, MPIDR and REVIDR only; CRm 1 traps;
// CRm 2..7 read the profile's value or zero.
#include "van/cpu_profile.h"

extern "C" int van_profile_id_reg(uint32_t crm, uint32_t op2, uint64_t* value) {
    if (crm == 0) {
        switch (op2) {
        case 0: *value = VAN_PROFILE_MIDR_EL1; return 1;
        case 5: *value = VAN_PROFILE_MPIDR_EL1; return 1;
        case 6: *value = VAN_PROFILE_REVIDR_EL1; return 1;
        default: return 0;
        }
    }
    if (crm < 2 || crm > 7) return 0;
    uint64_t v = 0;
    switch ((crm << 3) | op2) {
    case (4 << 3) | 0: v = VAN_PROFILE_ID_AA64PFR0_EL1; break;
    case (4 << 3) | 1: v = VAN_PROFILE_ID_AA64PFR1_EL1; break;
    case (4 << 3) | 2: v = VAN_PROFILE_ID_AA64PFR2_EL1; break;
    case (4 << 3) | 4: v = VAN_PROFILE_ID_AA64ZFR0_EL1; break;
    case (4 << 3) | 5: v = VAN_PROFILE_ID_AA64SMFR0_EL1; break;
    case (4 << 3) | 7: v = VAN_PROFILE_ID_AA64FPFR0_EL1; break;
    case (5 << 3) | 0: v = VAN_PROFILE_ID_AA64DFR0_EL1; break;
    case (5 << 3) | 1: v = VAN_PROFILE_ID_AA64DFR1_EL1; break;
    case (5 << 3) | 4: v = VAN_PROFILE_ID_AA64AFR0_EL1; break;
    case (5 << 3) | 5: v = VAN_PROFILE_ID_AA64AFR1_EL1; break;
    case (6 << 3) | 0: v = VAN_PROFILE_ID_AA64ISAR0_EL1; break;
    case (6 << 3) | 1: v = VAN_PROFILE_ID_AA64ISAR1_EL1; break;
    case (6 << 3) | 2: v = VAN_PROFILE_ID_AA64ISAR2_EL1; break;
    case (6 << 3) | 3: v = VAN_PROFILE_ID_AA64ISAR3_EL1; break;
    case (7 << 3) | 0: v = VAN_PROFILE_ID_AA64MMFR0_EL1; break;
    case (7 << 3) | 1: v = VAN_PROFILE_ID_AA64MMFR1_EL1; break;
    case (7 << 3) | 2: v = VAN_PROFILE_ID_AA64MMFR2_EL1; break;
    case (7 << 3) | 3: v = VAN_PROFILE_ID_AA64MMFR3_EL1; break;
    case (7 << 3) | 4: v = VAN_PROFILE_ID_AA64MMFR4_EL1; break;
    default: v = 0; break;  // untracked: reserved RAZ
    }
    *value = v;
    return 1;
}
