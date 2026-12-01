// SPDX-License-Identifier: GPL-2.0-or-later
//
// Certificates (the bundled Apple CA certificates, synthetic leaves) and
// provisioning profiles.
#include "apple_ca.h"
#include "check.h"
#include "der.h"
#include "profile.h"
#include "sign.h"
#include "testutil.h"
#include "x509.h"

using namespace van::pack;

TEST(x509, bundled_apple_certificates)
{
    const auto &ca = apple_certificates();
    CHECK_EQ(ca.size(), std::size_t(2));
    // Apple's published SHA-256 fingerprints (apple.com/certificateauthority)
    CHECK_EQ(to_hex(ca[0].sha256.data(), 32),
             std::string("dcf21878c77f4198e4b4614f03d696d89c66c66008d4244e1b99161aac91601f"));
    CHECK_EQ(to_hex(ca[1].sha256.data(), 32),
             std::string("b0b1730ecbc7ff4505142c49f1295e6eda6bcaed7e2c68c5be91b5a11001f024"));
    CHECK_EQ(ca[0].subject.common_name, std::string("Apple Worldwide Developer Relations Certification Authority"));
    CHECK_EQ(ca[0].subject.org_unit, std::string("G3"));
    CHECK_EQ(ca[0].issuer.common_name, std::string("Apple Root CA"));
    CHECK_EQ(ca[0].not_after, der::unix_from_civil(2030, 2, 20, 0, 0, 0));
    CHECK_EQ(ca[1].subject.common_name, std::string("Apple Root CA"));
    CHECK(ca[1].subject.der == ca[1].issuer.der);
    CHECK_EQ(ca[1].not_after, der::unix_from_civil(2035, 2, 9, 21, 40, 36));
    CHECK(ca[0].issuer.der == ca[1].subject.der);
    for (const Certificate &c : ca) {
        CHECK_EQ(c.rsa_modulus_bytes, std::size_t(256));
        CHECK(c.is_ca);
        CHECK_EQ(c.key_algorithm, std::string(OID_RSA_ENCRYPTION));
    }
}

TEST(x509, synthetic_leaf)
{
    test::CertSpec spec;
    Bytes der = test::make_certificate(spec);
    std::string error;
    auto c = parse_certificate(der, error);
    CHECK_OK(c.has_value(), error);
    CHECK_EQ(c->subject.common_name, spec.common_name);
    CHECK_EQ(c->subject.org_unit, spec.org_unit);
    CHECK_EQ(c->subject.organization, spec.organization);
    CHECK_EQ(c->subject.user_id, spec.user_id);
    CHECK_EQ(c->subject.country, std::string("US"));
    CHECK_EQ(c->issuer.org_unit, std::string("G3"));
    CHECK_EQ(c->not_before, spec.not_before);
    CHECK_EQ(c->not_after, spec.not_after);
    CHECK_EQ(c->rsa_modulus_bytes, std::size_t(256));
    CHECK(!c->is_ca);
    CHECK(c->sha256 == Sha256::of(der));
    CHECK_EQ(to_hex(c->serial), std::string("02081234567890abcdef"));
    // Apple's chain: WWDR G3, then Apple Root CA
    auto chain = sign::apple_chain(*c);
    CHECK_EQ(chain.size(), std::size_t(2));
    CHECK(chain[0] == apple_certificates()[0].der);
    CHECK(chain[1] == apple_certificates()[1].der);
    // an issuer outside the bundle: no chain
    spec.issuer = c->subject.der;
    auto other = parse_certificate(test::make_certificate(spec), error);
    CHECK(other.has_value());
    CHECK(sign::apple_chain(*other).empty());
    // an EC key: not RSA
    spec.rsa = false;
    auto ec = parse_certificate(test::make_certificate(spec), error);
    CHECK(ec.has_value());
    CHECK_EQ(ec->rsa_modulus_bytes, std::size_t(0));
}

TEST(x509, rejects_malformed)
{
    Bytes der = test::make_certificate({});
    std::string error;
    for (std::size_t cut : {std::size_t(0), std::size_t(1), std::size_t(10), der.size() / 2, der.size() - 1}) {
        Bytes b(der.begin(), der.begin() + std::ptrdiff_t(cut));
        CHECK(!parse_certificate(b, error).has_value());
    }
    Bytes bad = der;
    bad[0] = 0x31;
    CHECK(!parse_certificate(bad, error).has_value());
}

TEST(profile, parse)
{
    test::CertSpec a, b;
    b.common_name = "Apple Development: Other (FGHIJ67890)";
    b.serial = 7;
    Bytes ca = test::make_certificate(a), cb = test::make_certificate(b);
    std::string xml = test::make_profile_plist("TESTTEAM01", "2027-11-23T06:04:01Z", {ca, cb});
    for (bool ber : {false, true}) {
        Bytes cms = test::make_signed_content(Bytes(xml.begin(), xml.end()), ber);
        std::string error;
        auto p = parse_profile(cms.data(), cms.size(), error);
        CHECK_OK(p.has_value(), error);
        CHECK_EQ(p->team_identifiers.size(), std::size_t(1));
        CHECK_EQ(p->team_identifiers[0], std::string("TESTTEAM01"));
        CHECK_EQ(p->expiration, der::unix_from_civil(2027, 11, 23, 6, 4, 1));
        CHECK_EQ(p->creation, der::unix_from_civil(2026, 11, 23, 6, 4, 1));
        CHECK_EQ(p->application_identifier, std::string("TESTTEAM01.org.example.probe"));
        CHECK_EQ(p->app_id_name, std::string("Probe & Test"));
        CHECK_EQ(p->uuid, std::string("01234567-89ab-cdef-0123-456789abcdef"));
        CHECK(p->get_task_allow);
        CHECK_EQ(p->platforms.size(), std::size_t(1));
        CHECK_EQ(p->developer_certificates.size(), std::size_t(2));
        CHECK(p->developer_certificates[1] == cb);
        CHECK(p->has_certificate(Sha256::of(ca)));
        CHECK(p->has_certificate(Sha256::of(cb)));
        CHECK(!p->has_certificate(Sha256::of(apple_certificates()[0].der)));
    }
}

TEST(profile, rejects)
{
    std::string error;
    // no ExpirationDate
    std::string xml = test::make_profile_plist("T", "2027-11-23T06:04:01Z", {});
    std::string no_exp = xml;
    no_exp.replace(no_exp.find("<key>ExpirationDate</key>"), std::string("<key>ExpirationDate</key>").size(),
                   "<key>Expiration</key>");
    Bytes cms = test::make_signed_content(Bytes(no_exp.begin(), no_exp.end()), false);
    CHECK(!parse_profile(cms.data(), cms.size(), error).has_value());
    CHECK(error.find("ExpirationDate") != std::string::npos);
    // not CMS, truncated, a detached signature (no content)
    Bytes junk{0x30, 0x03, 0x02, 0x01, 0x01};
    CHECK(!parse_profile(junk.data(), junk.size(), error).has_value());
    Bytes good = test::make_signed_content(Bytes(xml.begin(), xml.end()), false);
    CHECK(parse_profile(good.data(), good.size(), error).has_value());
    CHECK(!parse_profile(good.data(), good.size() - 3, error).has_value());
    Bytes detached = der::seq({der::oid("1.2.840.113549.1.7.2"),
                               der::context(0, der::seq({der::integer_u64(1), der::set_of({}),
                                                         der::seq({der::oid("1.2.840.113549.1.7.1")}),
                                                         der::set_of({})}))});
    CHECK(!parse_profile(detached.data(), detached.size(), error).has_value());
    CHECK(error.find("detached") != std::string::npos);
}
