// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C API (include/van/pack.h) over the C++ pieces.
#include "van/pack.h"

#include <cstdlib>
#include <cstring>
#include <new>

#include "apple_ca.h"
#include "macho.h"
#include "probe.h"
#include "profile.h"
#include "sign.h"
#include "x509.h"

using namespace van::pack;

struct van_pack_certificate {
    Certificate cert;
    bool apple_chain = false;
};

struct van_pack_profile {
    Profile profile;
    std::string team;
};

namespace {

int fail(char *error, std::size_t error_len, const std::string &message)
{
    if (error && error_len) {
        std::size_t n = std::min(message.size(), error_len - 1);
        std::memcpy(error, message.data(), n);
        error[n] = 0;
    }
    return 1;
}

bool give(van_pack_bytes *out, const Bytes &b)
{
    out->data = static_cast<std::uint8_t *>(std::malloc(b.size() ? b.size() : 1));
    if (!out->data) {
        out->size = 0;
        return false;
    }
    if (!b.empty())
        std::memcpy(out->data, b.data(), b.size());
    out->size = b.size();
    return true;
}

} // namespace

extern "C" {

void van_pack_bytes_free(van_pack_bytes *bytes)
{
    if (!bytes)
        return;
    std::free(bytes->data);
    bytes->data = nullptr;
    bytes->size = 0;
}

int van_pack_sign(van_pack_bytes *image, const van_pack_sign_options *options, const van_pack_identity *identity,
                  char *error, size_t error_len)
{
    if (!image || !image->data || !options || !options->identifier)
        return fail(error, error_len, "van_pack_sign: missing image or identifier");
    sign::Options o;
    o.identifier = options->identifier;
    o.team_id = options->team_id ? options->team_id : "";
    o.signing_time = options->signing_time;
    o.page_shift = options->page_shift;
    o.reserve = options->reserve;
    sign::Identity id;
    if (identity) {
        if (!identity->certificate || !identity->sign)
            return fail(error, error_len, "van_pack_sign: identity without certificate or callback");
        id.certificate.assign(identity->certificate, identity->certificate + identity->certificate_len);
        van_pack_sign_fn fn = identity->sign;
        void *ctx = identity->context;
        id.sign = [fn, ctx](const Bytes &message, const Digest &digest, Bytes &signature, std::string &err) {
            std::size_t len = 1024;
            signature.assign(len, 0);
            if (fn(ctx, message.data(), message.size(), digest.data(), signature.data(), &len) != 0) {
                err = "signing: the signature callback failed";
                return false;
            }
            if (len > 1024) {
                err = "signing: the signature callback overran its buffer";
                return false;
            }
            signature.resize(len);
            return true;
        };
    }
    Bytes b(image->data, image->data + image->size);
    std::string err;
    if (!sign::sign_macho(b, o, identity ? &id : nullptr, err))
        return fail(error, error_len, err);
    van_pack_bytes out{};
    if (!give(&out, b))
        return fail(error, error_len, "van_pack_sign: out of memory");
    van_pack_bytes_free(image);
    *image = out;
    return 0;
}

int van_pack_probe_dylib(uint32_t platform, uint64_t seed, size_t text_size, const char *install_name,
                         van_pack_bytes *out, char *error, size_t error_len)
{
    if (!out || !install_name || (platform != VAN_PACK_PLATFORM_IOS && platform != VAN_PACK_PLATFORM_MACOS))
        return fail(error, error_len, "van_pack_probe_dylib: bad arguments");
    ProbeSpec spec;
    spec.platform = macho::Platform(platform);
    spec.seed = seed;
    spec.text_size = text_size;
    spec.install_name = install_name;
    Bytes b;
    std::string err;
    if (!macho::write_dylib(probe_dylib(spec), b, nullptr, err))
        return fail(error, error_len, err);
    if (!give(out, b))
        return fail(error, error_len, "van_pack_probe_dylib: out of memory");
    return 0;
}

uint64_t van_pack_probe_expected(uint64_t seed, size_t text_size, uint64_t x) { return probe_expected(seed, text_size, x); }

uint64_t van_pack_probe_magic(void) { return PROBE_MAGIC; }

int van_pack_signature_read(const uint8_t *image, size_t len, van_pack_signature_info *out, char *error,
                            size_t error_len)
{
    if (!image || !out)
        return fail(error, error_len, "van_pack_signature_read: bad arguments");
    Bytes b(image, image + len);
    sign::Signature sig;
    std::string err;
    if (!sign::read_signature(b, sig, err) || !sign::verify_hashes(b, sig, err))
        return fail(error, error_len, err);
    std::memcpy(out->cdhash, sig.cdhash.data(), 32);
    out->flags = sig.flags;
    out->page_shift = sig.page_shift;
    out->code_slots = sig.code_slots;
    out->has_cms = !sig.cms.empty();
    return 0;
}

van_pack_certificate *van_pack_certificate_parse(const uint8_t *der, size_t len, char *error, size_t error_len)
{
    if (!der) {
        fail(error, error_len, "van_pack_certificate_parse: no data");
        return nullptr;
    }
    std::string err;
    auto c = parse_certificate(der, len, err);
    if (!c) {
        fail(error, error_len, err);
        return nullptr;
    }
    auto *out = new (std::nothrow) van_pack_certificate;
    if (!out) {
        fail(error, error_len, "out of memory");
        return nullptr;
    }
    out->apple_chain = !sign::apple_chain(*c).empty();
    out->cert = std::move(*c);
    return out;
}

void van_pack_certificate_free(van_pack_certificate *cert) { delete cert; }
const char *van_pack_certificate_common_name(const van_pack_certificate *c) { return c->cert.subject.common_name.c_str(); }
const char *van_pack_certificate_team_id(const van_pack_certificate *c) { return c->cert.subject.org_unit.c_str(); }
const char *van_pack_certificate_issuer_common_name(const van_pack_certificate *c)
{
    return c->cert.issuer.common_name.c_str();
}
int64_t van_pack_certificate_not_before(const van_pack_certificate *c) { return c->cert.not_before; }
int64_t van_pack_certificate_not_after(const van_pack_certificate *c) { return c->cert.not_after; }
void van_pack_certificate_sha256(const van_pack_certificate *c, uint8_t out[32])
{
    std::memcpy(out, c->cert.sha256.data(), 32);
}
uint32_t van_pack_certificate_rsa_bits(const van_pack_certificate *c) { return uint32_t(c->cert.rsa_modulus_bytes * 8); }
int van_pack_certificate_apple_chain(const van_pack_certificate *c) { return c->apple_chain ? 1 : 0; }

van_pack_profile *van_pack_profile_parse(const uint8_t *data, size_t len, char *error, size_t error_len)
{
    if (!data) {
        fail(error, error_len, "van_pack_profile_parse: no data");
        return nullptr;
    }
    std::string err;
    auto p = parse_profile(data, len, err);
    if (!p) {
        fail(error, error_len, err);
        return nullptr;
    }
    auto *out = new (std::nothrow) van_pack_profile;
    if (!out) {
        fail(error, error_len, "out of memory");
        return nullptr;
    }
    out->profile = std::move(*p);
    out->team = out->profile.team_identifiers.front();
    return out;
}

void van_pack_profile_free(van_pack_profile *p) { delete p; }
const char *van_pack_profile_name(const van_pack_profile *p) { return p->profile.name.c_str(); }
const char *van_pack_profile_uuid(const van_pack_profile *p) { return p->profile.uuid.c_str(); }
const char *van_pack_profile_team_id(const van_pack_profile *p) { return p->team.c_str(); }
const char *van_pack_profile_application_identifier(const van_pack_profile *p)
{
    return p->profile.application_identifier.c_str();
}
int64_t van_pack_profile_creation(const van_pack_profile *p) { return p->profile.creation; }
int64_t van_pack_profile_expiration(const van_pack_profile *p) { return p->profile.expiration; }
int van_pack_profile_get_task_allow(const van_pack_profile *p) { return p->profile.get_task_allow ? 1 : 0; }
size_t van_pack_profile_certificate_count(const van_pack_profile *p) { return p->profile.developer_certificates.size(); }

int van_pack_profile_certificate(const van_pack_profile *p, size_t index, const uint8_t **der, size_t *len,
                                 uint8_t sha256[32])
{
    if (index >= p->profile.developer_certificates.size())
        return 1;
    const Bytes &c = p->profile.developer_certificates[index];
    if (der)
        *der = c.data();
    if (len)
        *len = c.size();
    if (sha256)
        std::memcpy(sha256, p->profile.developer_certificate_sha256[index].data(), 32);
    return 0;
}

int van_pack_profile_has_certificate(const van_pack_profile *p, const uint8_t sha256[32])
{
    Digest d;
    std::memcpy(d.data(), sha256, 32);
    return p->profile.has_certificate(d) ? 1 : 0;
}

} // extern "C"
