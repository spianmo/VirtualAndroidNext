// SPDX-License-Identifier: GPL-2.0-or-later
//
// RFC 5280 section 4.1 (Certificate, TBSCertificate, Name, Validity,
// SubjectPublicKeyInfo, Extensions), 4.2.1.9 (basicConstraints); RFC 8017
// appendix A.1.1 (RSAPublicKey).
#include "x509.h"

#include "der.h"

namespace van::pack {

namespace {

bool parse_name(const der::Element &e, Name &out)
{
    out.der = e.encoding();
    der::Reader rdns(e);
    while (!rdns.at_end()) {
        der::Element rdn;
        if (!rdns.expect(der::SET, rdn))
            return false;
        der::Reader atvs(rdn);
        while (!atvs.at_end()) {
            der::Element atv, type, value;
            if (!atvs.expect(der::SEQUENCE, atv))
                return false;
            der::Reader r(atv);
            if (!r.expect(der::OID, type) || !r.next(value))
                return false;
            auto s = der::parse_string(value);
            if (!s)
                continue;
            std::string oid = der::oid_to_string(type);
            if (oid == "2.5.4.3")
                out.common_name = *s;
            else if (oid == "2.5.4.11")
                out.org_unit = *s;
            else if (oid == "2.5.4.10")
                out.organization = *s;
            else if (oid == "0.9.2342.19200300.100.1.1")
                out.user_id = *s;
            else if (oid == "2.5.4.6")
                out.country = *s;
        }
    }
    return true;
}

// the size of an RSAPublicKey's modulus, leading zero octets not counted
std::size_t rsa_modulus_bytes(const der::Element &bits)
{
    if (bits.length < 1 || bits.value[0] != 0)
        return 0;
    der::Reader r(bits.value + 1, bits.length - 1);
    der::Element key, modulus;
    if (!r.expect(der::SEQUENCE, key))
        return 0;
    der::Reader k(key);
    if (!k.expect(der::INTEGER, modulus))
        return 0;
    std::size_t n = modulus.length;
    const std::uint8_t *p = modulus.value;
    while (n && *p == 0) {
        p++;
        n--;
    }
    return n;
}

bool parse_extensions(const der::Element &e, Certificate &out)
{
    der::Reader outer(e);
    der::Element list;
    if (!outer.expect(der::SEQUENCE, list))
        return false;
    der::Reader r(list);
    while (!r.at_end()) {
        der::Element ext, id, value, critical;
        if (!r.expect(der::SEQUENCE, ext))
            return false;
        der::Reader x(ext);
        if (!x.expect(der::OID, id))
            return false;
        x.optional(der::BOOLEAN, critical);
        if (!x.expect(der::OCTET_STRING, value))
            return false;
        if (der::oid_to_string(id) == "2.5.29.19") {
            der::Reader v(value.value, value.length);
            der::Element bc, ca;
            if (v.expect(der::SEQUENCE, bc)) {
                der::Reader b(bc);
                if (b.optional(der::BOOLEAN, ca) && ca.length == 1)
                    out.is_ca = ca.value[0] != 0;
            }
        }
    }
    return true;
}

} // namespace

std::optional<Certificate> parse_certificate(const std::uint8_t *data, std::size_t len, std::string &error)
{
    Certificate c;
    der::Reader top(data, len);
    der::Element cert, tbs;
    if (!top.expect(der::SEQUENCE, cert)) {
        error = "certificate: " + top.error();
        return std::nullopt;
    }
    c.der.assign(cert.start, cert.start + cert.size);
    c.sha256 = Sha256::of(c.der);
    der::Reader cr(cert);
    if (!cr.expect(der::SEQUENCE, tbs)) {
        error = "certificate: " + cr.error();
        return std::nullopt;
    }
    der::Reader t(tbs);
    der::Element version, serial, sigalg, issuer, validity, subject, spki, e;
    t.optional(der::CONTEXT_0, version);
    if (!t.expect(der::INTEGER, serial) || !t.expect(der::SEQUENCE, sigalg) || !t.expect(der::SEQUENCE, issuer) ||
        !t.expect(der::SEQUENCE, validity) || !t.expect(der::SEQUENCE, subject) ||
        !t.expect(der::SEQUENCE, spki)) {
        error = "certificate: TBSCertificate: " + t.error();
        return std::nullopt;
    }
    c.serial = serial.encoding();
    if (!parse_name(issuer, c.issuer) || !parse_name(subject, c.subject)) {
        error = "certificate: malformed name";
        return std::nullopt;
    }
    der::Reader v(validity);
    der::Element nb, na;
    if (!v.next(nb) || !v.next(na)) {
        error = "certificate: malformed validity";
        return std::nullopt;
    }
    auto tb = der::parse_time(nb), ta = der::parse_time(na);
    if (!tb || !ta) {
        error = "certificate: malformed validity time";
        return std::nullopt;
    }
    c.not_before = *tb;
    c.not_after = *ta;
    der::Reader k(spki);
    der::Element alg, bits, algid;
    if (!k.expect(der::SEQUENCE, alg) || !k.expect(der::BIT_STRING, bits)) {
        error = "certificate: malformed public key";
        return std::nullopt;
    }
    der::Reader a(alg);
    if (!a.expect(der::OID, algid)) {
        error = "certificate: malformed key algorithm";
        return std::nullopt;
    }
    c.key_algorithm = der::oid_to_string(algid);
    if (c.key_algorithm == OID_RSA_ENCRYPTION)
        c.rsa_modulus_bytes = rsa_modulus_bytes(bits);
    while (!t.at_end()) {
        if (!t.next(e)) {
            error = "certificate: " + t.error();
            return std::nullopt;
        }
        if (e.tag == der::CONTEXT_3 && !parse_extensions(e, c)) {
            error = "certificate: malformed extensions";
            return std::nullopt;
        }
    }
    return c;
}

} // namespace van::pack
