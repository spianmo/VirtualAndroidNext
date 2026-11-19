/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The guest CPU profile. It is fixed, not copied from the host, so that
 * snapshots and the guest's userdata (selected ifuncs, compiled code) do not
 * depend on the host. The kernel's AT_HWCAP, AT_HWCAP2, /proc/cpuinfo and the
 * engine's answers to ID-register MRS all come from these values.
 *
 * Every feature here exists on the minimum host (Apple A13) and on the build
 * server; the engine executes the instructions of advertised features as host
 * instructions of the same kind.
 */
#ifndef VAN_CPU_PROFILE_H
#define VAN_CPU_PROFILE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid
   asimdrdm jscvt lrcpc sha3 asimddp sha512 */
#define VAN_PROFILE_HWCAP 0x000000000032BFFFull
#define VAN_PROFILE_HWCAP2 0x0000000000000000ull
#define VAN_PROFILE_CPUINFO_FEATURES                                          \
    "fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid " \
    "asimdrdm jscvt lrcpc sha3 asimddp sha512"

/* Implementer 0x00 ("reserved for software use"): selects no vendor tuning. */
#define VAN_PROFILE_MIDR_EL1 0x00000000000F0010ull
#define VAN_PROFILE_REVIDR_EL1 0x0000000000000000ull
/* What Linux returns to EL0 for MPIDR_EL1 (SYS_MPIDR_SAFE_VAL). */
#define VAN_PROFILE_MPIDR_EL1 0x0000000080000000ull

/* IminLine = DminLine = 64 B, L1Ip PIPT, ERG = CWG = 4, IDC = DIC = 0: the
   guest cleans with DC CVAU and invalidates with IC IVAU. */
#define VAN_PROFILE_CTR_EL0 0x000000008444C004ull
/* DC ZVA permitted, 64-byte blocks. */
#define VAN_PROFILE_DCZID_EL0 0x0000000000000004ull
#define VAN_PROFILE_DCZVA_BYTES 64u

/* ID registers as EL0 sees them through Linux's CPUID emulation. */
#define VAN_PROFILE_ID_AA64PFR0_EL1 0x0000000000110011ull  /* EL0/EL1 AArch64, FP16 */
#define VAN_PROFILE_ID_AA64PFR1_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64PFR2_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64ZFR0_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64SMFR0_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64FPFR0_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64DFR0_EL1 0x0000000000000006ull  /* DebugVer 8.0 */
#define VAN_PROFILE_ID_AA64DFR1_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64AFR0_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64AFR1_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64ISAR0_EL1 0x0000100110212120ull /* AES2 SHA1 SHA2(512) CRC32 Atomic RDM SHA3 DP */
#define VAN_PROFILE_ID_AA64ISAR1_EL1 0x0000000000101000ull /* JSCVT LRCPC */
#define VAN_PROFILE_ID_AA64ISAR2_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64ISAR3_EL1 0x0000000000000000ull
/* Linux shows the hidden TGRAN fields of MMFR0 at their safe values. */
#define VAN_PROFILE_ID_AA64MMFR0_EL1 0x00000111FF000000ull
#define VAN_PROFILE_ID_AA64MMFR1_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64MMFR2_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64MMFR3_EL1 0x0000000000000000ull
#define VAN_PROFILE_ID_AA64MMFR4_EL1 0x0000000000000000ull

/* FPCR bits a guest MSR keeps: AHP DN FZ RMode FZ16 (no trap enables, no
   FEAT_AFP bits). FPSR bits: QC and the cumulative exception flags. */
#define VAN_PROFILE_FPCR_WRITABLE 0x07C80000u
#define VAN_PROFILE_FPSR_WRITABLE 0x0800009Fu

/*
 * MRS of the ID space op0=3, op1=0, CRn=0 at EL0, as Linux emulates it:
 * CRm=0 allows MIDR (op2 0), MPIDR (5) and REVIDR (6); CRm=2..7 read the
 * profile's value or 0 for registers it does not list; everything else in
 * the space traps (returns 0 here, meaning "Undefined").
 * Returns 1 and stores the value when the read is allowed.
 */
int van_profile_id_reg(uint32_t crm, uint32_t op2, uint64_t* value);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* VAN_CPU_PROFILE_H */
