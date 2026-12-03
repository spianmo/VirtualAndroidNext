// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C API (include/van/pack.h) over the C++ pieces.
#include "van/pack.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <new>

#include "apple_ca.h"
#include "macho.h"
#include "native.h"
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


native::Info info_from(const van_pack_native_info &c)
{
    native::Info i;
    i.format = c.format;
    i.unit_abi = c.unit_abi;
    i.map = c.map;
    i.units = c.units;
    i.map_hash = c.map_hash;
    i.profile_hash = c.profile_hash;
    i.hwcap = c.hwcap;
    i.hwcap2 = c.hwcap2;
    i.midr = c.midr;
    i.ctr = c.ctr;
    i.dczid = c.dczid;
    i.created = c.created;
    i.sequence = c.sequence;
    i.code_bytes = c.code_bytes;
    std::memcpy(i.certificate.data(), c.certificate_sha256, 32);
    i.generator.assign(c.generator, strnlen(c.generator, sizeof(c.generator)));
    i.fingerprint.assign(c.fingerprint, strnlen(c.fingerprint, sizeof(c.fingerprint)));
    return i;
}

void info_to(const native::Info &i, van_pack_native_info &c)
{
    std::memset(&c, 0, sizeof(c));
    c.format = i.format;
    c.unit_abi = i.unit_abi;
    c.map = i.map;
    c.units = i.units;
    c.map_hash = i.map_hash;
    c.profile_hash = i.profile_hash;
    c.hwcap = i.hwcap;
    c.hwcap2 = i.hwcap2;
    c.midr = i.midr;
    c.ctr = i.ctr;
    c.dczid = i.dczid;
    c.created = i.created;
    c.sequence = i.sequence;
    c.code_bytes = i.code_bytes;
    std::memcpy(c.certificate_sha256, i.certificate.data(), 32);
    std::memcpy(c.generator, i.generator.data(), std::min(i.generator.size(), sizeof(c.generator) - 1));
    std::memcpy(c.fingerprint, i.fingerprint.data(), std::min(i.fingerprint.size(), sizeof(c.fingerprint) - 1));
}

void unit_to(const native::Unit &u, van_pack_unit &c)
{
    std::memset(&c, 0, sizeof(c));
    c.index = u.index;
    std::memcpy(c.digest, u.digest.data(), 16);
    c.code = u.code;
    c.code_size = u.code_size;
    c.nlinks = u.nlinks;
    c.nics = u.nics;
    c.nexits = u.nexits;
    c.entries = reinterpret_cast<const int32_t *>(u.entries);
    c.links = reinterpret_cast<const uint32_t *>(u.links);
    c.exits = reinterpret_cast<const uint32_t *>(u.exits);
    c.cold = u.cold;
    c.cold_size = u.cold_size;
    c.nrelocs = u.nrelocs;
    c.relocs = reinterpret_cast<const uint32_t *>(u.relocs);
    c.cold_delta = u.cold_delta;
}

int give_units(const native::Info &i, const std::vector<native::Unit> &v, van_pack_native_info *info,
               van_pack_unit *units, size_t capacity, size_t *count)
{
    if (info)
        info_to(i, *info);
    if (count)
        *count = v.size();
    if (units)
        for (size_t k = 0; k < v.size() && k < capacity; k++)
            unit_to(v[k], units[k]);
    return 0;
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

int van_pack_native_build(uint32_t platform, const char *install_name, const van_pack_native_info *info,
                          const van_pack_unit *units, size_t n, van_pack_bytes *out, char *error, size_t error_len)
{
    if (!install_name || !info || !units || !out)
        return fail(error, error_len, "van_pack_native_build: missing argument");
    if (platform != VAN_PACK_PLATFORM_MACOS && platform != VAN_PACK_PLATFORM_IOS)
        return fail(error, error_len, "van_pack_native_build: unknown platform");
    if (!std::memchr(info->generator, 0, sizeof(info->generator)) ||
        !std::memchr(info->fingerprint, 0, sizeof(info->fingerprint)))
        return fail(error, error_len, "van_pack_native_build: the generator or fingerprint is not terminated");
    std::vector<native::Unit> v(n);
    for (size_t k = 0; k < n; k++) {
        const van_pack_unit &c = units[k];
        native::Unit &u = v[k];
        u.index = c.index;
        std::memcpy(u.digest.data(), c.digest, 16);
        u.code = static_cast<const std::uint8_t *>(c.code);
        u.code_size = c.code_size;
        u.nlinks = c.nlinks;
        u.nics = c.nics;
        u.nexits = c.nexits;
        u.entries = reinterpret_cast<const std::uint8_t *>(c.entries);
        u.links = reinterpret_cast<const std::uint8_t *>(c.links);
        u.exits = reinterpret_cast<const std::uint8_t *>(c.exits);
        u.cold = static_cast<const std::uint8_t *>(c.cold);
        u.cold_size = c.cold_size;
        u.nrelocs = c.nrelocs;
        u.relocs = reinterpret_cast<const std::uint8_t *>(c.relocs);
        u.cold_delta = c.cold_delta;
    }
    Bytes image;
    std::string why;
    if (!native::build(platform == VAN_PACK_PLATFORM_IOS ? macho::Platform::iOS : macho::Platform::macOS,
                       install_name, info_from(*info), v, image, why))
        return fail(error, error_len, why);
    if (!give(out, image))
        return fail(error, error_len, "out of memory");
    return 0;
}

int van_pack_native_read_file(const uint8_t *file, size_t len, van_pack_native_info *info, van_pack_unit *units,
                              size_t capacity, size_t *count, char *error, size_t error_len)
{
    if (!file)
        return fail(error, error_len, "van_pack_native_read_file: no file");
    // the views point into the caller's bytes
    const Bytes copy(file, file + len);
    native::Info i;
    std::vector<native::Unit> v;
    std::string why;
    if (!native::read_file(copy, i, &v, why))
        return fail(error, error_len, why);
    const auto moved = [&](const std::uint8_t *p) { return p ? file + (p - copy.data()) : nullptr; };
    for (native::Unit &u : v) {
        u.code = moved(u.code);
        u.entries = moved(u.entries);
        u.links = moved(u.links);
        u.exits = moved(u.exits);
        u.cold = moved(u.cold);
        u.relocs = moved(u.relocs);
    }
    return give_units(i, v, info, units, capacity, count);
}

int van_pack_native_header_offset(const uint8_t *head, size_t len, uint64_t *offset, char *error, size_t error_len)
{
    std::string why;
    std::uint64_t at = 0;
    if (!head || !offset || !native::header_offset(head, len, at, why))
        return fail(error, error_len, why.empty() ? "van_pack_native_header_offset: missing argument" : why);
    *offset = at;
    return 0;
}

int van_pack_native_read_header(const uint8_t *header, uint64_t offset, uint64_t file_size, van_pack_native_info *info,
                                char *error, size_t error_len)
{
    native::Info i;
    std::string why;
    if (!header || !native::read_header(header, offset, file_size, i, why))
        return fail(error, error_len, why.empty() ? "van_pack_native_read_header: no header" : why);
    if (info)
        info_to(i, *info);
    return 0;
}

int van_pack_native_read_loaded(const void *mach_header, const void *header, van_pack_native_info *info,
                                van_pack_unit *units, size_t capacity, size_t *count, char *error,
                                size_t error_len)
{
    native::Info i;
    std::vector<native::Unit> v;
    std::string why;
    if (!native::read_loaded(mach_header, header, i, &v, why))
        return fail(error, error_len, why);
    return give_units(i, v, info, units, capacity, count);
}

int van_pack_native_set_certificate(van_pack_bytes *image, const uint8_t sha256[32], char *error, size_t error_len)
{
    if (!image || !image->data || !sha256)
        return fail(error, error_len, "van_pack_native_set_certificate: missing argument");
    Bytes b(image->data, image->data + image->size);
    std::array<std::uint8_t, 32> d;
    std::memcpy(d.data(), sha256, 32);
    std::string why;
    if (!native::set_certificate(b, d, why))
        return fail(error, error_len, why);
    std::memcpy(image->data, b.data(), b.size());
    return 0;
}

int van_pack_native_compare(const van_pack_native_info *pack, const van_pack_native_info *expect)
{
    if (!pack || !expect)
        return VAN_PACK_NATIVE_OTHER_FORMAT;
    return int(native::compare(info_from(*pack), info_from(*expect)));
}

const char *van_pack_native_compare_text(int difference)
{
    if (difference < 0 || difference > int(native::Mismatch::Certificate))
        return "unknown";
    return native::mismatch_text(native::Mismatch(difference));
}

} // extern "C"
