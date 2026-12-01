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

#define VAN_PACK_API_VERSION 1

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

#ifdef __cplusplus
}
#endif

#endif /* VAN_PACK_H */
