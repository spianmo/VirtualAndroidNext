/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * pack: native-code packs as Mach-O dylibs, their code signature, and the
 * certificate and provisioning-profile facts a signer needs (README.md).
 *
 * - The writer makes a thin arm64 MH_DYLIB that imports nothing and needs no
 *   fixups; the signer signs it ad hoc or with a development identity whose
 *   private key stays with the caller: the RSA PKCS#1 v1.5 SHA-256 signature
 *   comes from a callback (Security.framework's SecKeyCreateSignature in the
 *   app).
 * - The probe dylib is a self-check of the whole path on a device.
 *
 * Every function is reentrant; nothing here keeps state between calls. On
 * failure a function returns nonzero (or NULL) and writes a message into
 * error[error_len] when error is not NULL.
 */
#ifndef VAN_PACK_H
#define VAN_PACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_PACK_API_VERSION 2  /* 2: a unit has hot and cold code (pack format 2) */

/* LC_BUILD_VERSION platforms */
#define VAN_PACK_PLATFORM_MACOS 1
#define VAN_PACK_PLATFORM_IOS 2

/* Bytes allocated by pack/; release them with van_pack_bytes_free. */
typedef struct van_pack_bytes {
    uint8_t *data;
    size_t size;
} van_pack_bytes;

void van_pack_bytes_free(van_pack_bytes *bytes);

/* Sign `message` (the DER of the CMS signed attributes) with RSASSA-PKCS1-v1_5
 * and SHA-256; `digest` is SHA-256(message), for signers that take a digest.
 * Write the signature (exactly the key's modulus size) to signature[0..
 * *signature_len) (*signature_len is the capacity on entry, the size on
 * return) and return 0; nonzero fails the signing. */
typedef int (*van_pack_sign_fn)(void *context, const uint8_t *message, size_t message_len, const uint8_t digest[32],
                                uint8_t *signature, size_t *signature_len);

typedef struct van_pack_identity {
    const uint8_t *certificate; /* the leaf, DER */
    size_t certificate_len;
    van_pack_sign_fn sign;
    void *context;
} van_pack_identity;

typedef struct van_pack_sign_options {
    const char *identifier; /* the code signature's identifier; required */
    const char *team_id;    /* NULL: the certificate's subject OU */
    int64_t signing_time;   /* Unix seconds, the CMS signing time */
    uint32_t page_shift;    /* 0: 14, codesign's 16 KiB for arm64 (12: 4 KiB) */
    uint32_t reserve;       /* the signature's space; 0: what it needs */
} van_pack_sign_options;

/* Signs the thin arm64 Mach-O dylib or bundle in *image (replaced by the
 * signed one). identity NULL: ad hoc. An identity's signature carries the
 * Apple WWDR G3 intermediate and Apple Root CA; a certificate whose issuer is
 * not one of them (van_pack_certificate_apple_chain 0) is refused. */
int van_pack_sign(van_pack_bytes *image, const van_pack_sign_options *options, const van_pack_identity *identity,
                  char *error, size_t error_len);

/* ---- the probe dylib ------------------------------------------------------------- */

/* An unsigned probe dylib exporting `uint64_t van_pack_probe(uint64_t)` and
 * `const uint64_t van_pack_probe_table[4]` (magic, seed, a, b); text_size
 * rounds up to 4 KiB (at least 4 KiB); the call runs through every 4 KiB of
 * its code. */
int van_pack_probe_dylib(uint32_t platform, uint64_t seed, size_t text_size, const char *install_name,
                         van_pack_bytes *out, char *error, size_t error_len);
/* what van_pack_probe(x) of that dylib returns */
uint64_t van_pack_probe_expected(uint64_t seed, size_t text_size, uint64_t x);
/* the probe table's first word */
uint64_t van_pack_probe_magic(void);

/* ---- signatures ------------------------------------------------------------------ */

typedef struct van_pack_signature_info {
    uint8_t cdhash[32];      /* SHA-256 of the CodeDirectory (the first 20 bytes: the cdhash) */
    uint32_t flags;          /* 0x2: ad hoc */
    uint32_t page_shift;
    uint32_t code_slots;
    int has_cms;             /* signed with an identity */
} van_pack_signature_info;

/* The signature of a signed image; its page hashes are checked too. */
int van_pack_signature_read(const uint8_t *image, size_t len, van_pack_signature_info *out, char *error,
                            size_t error_len);

/* ---- certificates ---------------------------------------------------------------- */

typedef struct van_pack_certificate van_pack_certificate;

van_pack_certificate *van_pack_certificate_parse(const uint8_t *der, size_t len, char *error, size_t error_len);
void van_pack_certificate_free(van_pack_certificate *cert);
const char *van_pack_certificate_common_name(const van_pack_certificate *cert);
/* the subject's OU: an Apple code-signing certificate's Team ID */
const char *van_pack_certificate_team_id(const van_pack_certificate *cert);
const char *van_pack_certificate_issuer_common_name(const van_pack_certificate *cert);
int64_t van_pack_certificate_not_before(const van_pack_certificate *cert);
int64_t van_pack_certificate_not_after(const van_pack_certificate *cert);
void van_pack_certificate_sha256(const van_pack_certificate *cert, uint8_t out[32]);
/* the RSA key's modulus in bits; 0: not RSA */
uint32_t van_pack_certificate_rsa_bits(const van_pack_certificate *cert);
/* 1 when its issuer's name is a bundled Apple CA's (WWDR G3, then Apple Root
 * CA): names only, the certificate's signature is not verified */
int van_pack_certificate_apple_chain(const van_pack_certificate *cert);

/* ---- provisioning profiles ------------------------------------------------------- */

typedef struct van_pack_profile van_pack_profile;

/* embedded.mobileprovision (the CMS signature is not verified) */
van_pack_profile *van_pack_profile_parse(const uint8_t *data, size_t len, char *error, size_t error_len);
void van_pack_profile_free(van_pack_profile *profile);
const char *van_pack_profile_name(const van_pack_profile *profile);
const char *van_pack_profile_uuid(const van_pack_profile *profile);
/* the first TeamIdentifier */
const char *van_pack_profile_team_id(const van_pack_profile *profile);
const char *van_pack_profile_application_identifier(const van_pack_profile *profile);
int64_t van_pack_profile_creation(const van_pack_profile *profile);
int64_t van_pack_profile_expiration(const van_pack_profile *profile);
int van_pack_profile_get_task_allow(const van_pack_profile *profile);
size_t van_pack_profile_certificate_count(const van_pack_profile *profile);
/* DeveloperCertificates[index]: its DER (valid while the profile lives) and SHA-256 */
int van_pack_profile_certificate(const van_pack_profile *profile, size_t index, const uint8_t **der, size_t *len,
                                 uint8_t sha256[32]);
/* 1 when a developer certificate of the profile has this SHA-256 */
int van_pack_profile_has_certificate(const van_pack_profile *profile, const uint8_t sha256[32]);

/* ---- native-code packs (format 2; README.md, Native-code packs) ------------------ */

#define VAN_PACK_FORMAT_VERSION 2  /* 1: one code range per unit; 2: hot and cold code, hot code together */
/* the exported name of a pack's header, for dlsym (the Mach-O name has a leading underscore) */
#define VAN_PACK_NATIVE_EXPORT "van_native_pack"
#define VAN_PACK_NATIVE_MAX_UNITS (1u << 20)

/* A pack's header: what its units were made for and who signed it */
typedef struct van_pack_native_info {
    uint32_t format;          /* VAN_PACK_FORMAT_VERSION */
    uint32_t unit_abi;        /* the units' VAN_UNIT_ABI_VERSION (engine.h) */
    uint32_t map;             /* their register map (VAN_UNIT_MAP_*) */
    uint32_t units;           /* read: units in the pack (build: ignored) */
    uint64_t map_hash;        /* van_unit_map_hash(map) */
    uint64_t profile_hash;    /* van_unit_profile_hash() of the engine they were made for */
    uint64_t hwcap, hwcap2, midr, ctr, dczid; /* that engine's CPU profile (cpu_profile.h) */
    int64_t created;          /* Unix seconds */
    uint64_t sequence;        /* the pack's number among its image's packs */
    uint64_t code_bytes;      /* read: the units' code (build: ignored) */
    uint8_t certificate_sha256[32]; /* the signing certificate's SHA-256; zero: ad hoc */
    char generator[64];       /* the generator's identity, NUL-terminated printable ASCII */
    char fingerprint[256];    /* the image's build fingerprint, the same */
} van_pack_native_info;

/* One unit (engine.h's van_unit without the ABI fields): the code of one guest
 * page, in a hot and a cold part, and its tables. links and exits are nlinks
 * and nexits pairs of 32-bit little-endian words: {int32 target, uint32 exit
 * index} and {int32 target, uint32 mode}, as engine.h's van_unit_link and
 * van_unit_exit. The code is linked for its cold part at cold_delta bytes
 * from its hot part: entries (int32, in words from code) and the branches
 * between the parts (relocs: the B and BL among the hot words, then the
 * cold words, whose target lies in the other part) are what they would be
 * with the cold part there; a unit as van_codegen makes it has cold_delta =
 * code_size, one read from a pack its distance in the pack. */
typedef struct van_pack_unit {
    uint64_t index;           /* van_code_hash(page words, 1024) */
    uint8_t digest[16];       /* van_unit_digest(page) */
    const void *code;         /* the hot part: code_size bytes (whole words) */
    uint32_t code_size;
    uint32_t nlinks, nics, nexits;
    const int32_t *entries;   /* 1024: word i enters at code + 4 * entries[i], hot or cold; 0 = not covered */
    const uint32_t *links;
    const uint32_t *exits;
    const void *cold;         /* the cold part: cold_size bytes (whole words); NULL when 0 */
    uint32_t cold_size;
    uint32_t nrelocs;
    const uint32_t *relocs;   /* word indexes: below code_size / 4 the hot part's, else the cold part's */
    int64_t cold_delta;
} van_pack_unit;

/* The unsigned dylib (platform VAN_PACK_PLATFORM_*) of n units (no two with
 * one index and digest) with info's header; sign it with van_pack_sign. The
 * code goes in segments of units in the order given (each segment's hot
 * parts, then its cold parts; at most 120 MiB, so B and BL reach across it),
 * the branches between a unit's parts linked for where they are. Every unit
 * is checked as the engine checks it. */
int van_pack_native_build(uint32_t platform, const char *install_name, const van_pack_native_info *info,
                          const van_pack_unit *units, size_t n, van_pack_bytes *out, char *error, size_t error_len);

/* Validates a pack file's bytes (its Mach-O shape, the header, every record
 * and table): fills *info and, when units is not NULL, up to capacity units
 * (pointers into file); *count (may be NULL) is the pack's unit count. */
int van_pack_native_read_file(const uint8_t *file, size_t len, van_pack_native_info *info, van_pack_unit *units,
                              size_t capacity, size_t *count, char *error, size_t error_len);

/* A pack file's header without reading the rest: its offset (that of the
 * file's __TEXT,__const) from the file's first len bytes (the Mach-O header
 * and load commands), then the header's 512 bytes read there, checked alone
 * (the units are checked by van_pack_native_read_loaded after dlopen). */
#define VAN_PACK_NATIVE_HEADER_SIZE 512
int van_pack_native_header_offset(const uint8_t *head, size_t len, uint64_t *offset, char *error, size_t error_len);
int van_pack_native_read_header(const uint8_t *header, uint64_t offset, uint64_t file_size, van_pack_native_info *info,
                                char *error, size_t error_len);

/* The same for a loaded pack: mach_header is the image's (dladdr's
 * dli_fbase), header its van_native_pack (dlsym); pointers into the image. */
int van_pack_native_read_loaded(const void *mach_header, const void *header, van_pack_native_info *info,
                                van_pack_unit *units, size_t capacity, size_t *count, char *error,
                                size_t error_len);

/* Rewrites the header's certificate SHA-256 of a pack file (before signing it
 * again with that certificate's identity) */
int van_pack_native_set_certificate(van_pack_bytes *image, const uint8_t sha256[32], char *error, size_t error_len);

/* How a pack's header differs from what the running engine, image and
 * identity expect: the first difference in this order, 0 none */
#define VAN_PACK_NATIVE_SAME 0
#define VAN_PACK_NATIVE_OTHER_FORMAT 1
#define VAN_PACK_NATIVE_OTHER_UNIT_ABI 2
#define VAN_PACK_NATIVE_OTHER_MAP 3
#define VAN_PACK_NATIVE_OTHER_PROFILE 4      /* profile hash, HWCAP, HWCAP2, MIDR, CTR, DCZID */
#define VAN_PACK_NATIVE_OTHER_FINGERPRINT 5
#define VAN_PACK_NATIVE_OTHER_GENERATOR 6
#define VAN_PACK_NATIVE_OTHER_CERTIFICATE 7
int van_pack_native_compare(const van_pack_native_info *pack, const van_pack_native_info *expect);
const char *van_pack_native_compare_text(int difference);

#ifdef __cplusplus
}
#endif

#endif /* VAN_PACK_H */
