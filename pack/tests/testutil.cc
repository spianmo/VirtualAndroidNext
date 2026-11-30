// SPDX-License-Identifier: GPL-2.0-or-later
#include "testutil.h"

#include "apple_ca.h"
#include "base64.h"
#include "der.h"

namespace van::pack::test {

namespace {

Bytes rdn(const char *oid, const std::string &value, bool printable)
{
    return der::set_of({der::seq({der::oid(oid), printable ? der::printable(value) : der::utf8(value)})});
}

} // namespace

Bytes make_certificate(const CertSpec &s)
{
    Bytes name_body;
    put_bytes(name_body, rdn("0.9.2342.19200300.100.1.1", s.user_id, false));
    put_bytes(name_body, rdn("2.5.4.3", s.common_name, false));
    put_bytes(name_body, rdn("2.5.4.11", s.org_unit, false));
    put_bytes(name_body, rdn("2.5.4.10", s.organization, false));
    put_bytes(name_body, rdn("2.5.4.6", "US", true));
    Bytes subject = der::tlv(der::SEQUENCE, name_body);
    Bytes issuer = s.issuer.empty() ? apple_certificates()[0].subject.der : s.issuer;

    Bytes modulus = s.rsa_modulus;
    if (modulus.empty()) {
        modulus.assign(256, 0x5a);
        modulus[0] = 0xc3;
    }
    Bytes spki;
    if (s.rsa) {
        Bytes key = der::seq({der::integer_bytes(modulus), der::integer_u64(65537)});
        Bytes bits{0};
        put_bytes(bits, key);
        spki = der::seq({der::seq({der::oid("1.2.840.113549.1.1.1"), der::null()}), der::tlv(der::BIT_STRING, bits)});
    } else {
        Bytes point(65, 0x04);
        Bytes bits{0};
        put_bytes(bits, point);
        spki = der::seq({der::seq({der::oid("1.2.840.10045.2.1"), der::oid("1.2.840.10045.3.1.7")}),
                         der::tlv(der::BIT_STRING, bits)});
    }
    Bytes basic = der::seq({der::seq({der::oid("2.5.29.19"), der::tlv(der::BOOLEAN, Bytes{0xff}),
                                      der::octets(der::seq({}))})});
    Bytes tbs = der::seq({
        der::context(0, der::integer_u64(2)),
        der::integer_u64(s.serial),
        der::seq({der::oid("1.2.840.113549.1.1.11"), der::null()}),
        issuer,
        der::seq({der::time(s.not_before), der::time(s.not_after)}),
        subject,
        spki,
        der::context(3, basic),
    });
    Bytes sig{0};
    sig.insert(sig.end(), 256, 0xa5);
    return der::seq({tbs, der::seq({der::oid("1.2.840.113549.1.1.11"), der::null()}), der::tlv(der::BIT_STRING, sig)});
}

Bytes make_signed_content(const Bytes &content, bool indefinite_and_segmented)
{
    Bytes alg = der::seq({der::oid("2.16.840.1.101.3.4.2.1"), der::null()});
    if (!indefinite_and_segmented) {
        Bytes encap = der::seq({der::oid("1.2.840.113549.1.7.1"), der::context(0, der::octets(content))});
        Bytes sd = der::seq({der::integer_u64(1), der::set_of({alg}), encap, der::set_of({})});
        return der::seq({der::oid("1.2.840.113549.1.7.2"), der::context(0, sd)});
    }
    // BER: indefinite lengths and the content as a constructed OCTET STRING
    // of segments, as some CMS encoders write it
    Bytes segs;
    for (std::size_t off = 0; off < content.size(); off += 1000)
        put_bytes(segs, der::tlv(der::OCTET_STRING, content.data() + off, std::min<std::size_t>(1000, content.size() - off)));
    auto indef = [](std::uint8_t tag, const Bytes &body) {
        Bytes b{tag, 0x80};
        put_bytes(b, body);
        b.push_back(0);
        b.push_back(0);
        return b;
    };
    Bytes encap_body = der::oid("1.2.840.113549.1.7.1");
    put_bytes(encap_body, indef(der::CONTEXT_0, indef(der::OCTET_STRING | 0x20, segs)));
    Bytes sd_body = der::integer_u64(1);
    put_bytes(sd_body, der::set_of({alg}));
    put_bytes(sd_body, indef(der::SEQUENCE, encap_body));
    put_bytes(sd_body, der::set_of({}));
    Bytes ci_body = der::oid("1.2.840.113549.1.7.2");
    put_bytes(ci_body, indef(der::CONTEXT_0, indef(der::SEQUENCE, sd_body)));
    return indef(der::SEQUENCE, ci_body);
}

std::string make_profile_plist(const std::string &team, const std::string &expiration_iso,
                               const std::vector<Bytes> &certificates)
{
    std::string s = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                    "<plist version=\"1.0\">\n<dict>\n"
                    "\t<key>AppIDName</key>\n\t<string>Probe &amp; Test</string>\n"
                    "\t<key>CreationDate</key>\n\t<date>2026-11-23T06:04:01Z</date>\n"
                    "\t<key>DeveloperCertificates</key>\n\t<array>\n";
    for (const Bytes &c : certificates)
        s += "\t\t<data>\n\t\t" + base64_encode(c) + "\n\t\t</data>\n";
    s += "\t</array>\n"
         "\t<key>Entitlements</key>\n\t<dict>\n"
         "\t\t<key>application-identifier</key>\n\t\t<string>" + team + ".org.example.probe</string>\n"
         "\t\t<key>get-task-allow</key>\n\t\t<true/>\n"
         "\t\t<key>keychain-access-groups</key>\n\t\t<array>\n\t\t\t<string>" + team + ".*</string>\n\t\t</array>\n"
         "\t</dict>\n"
         "\t<key>ExpirationDate</key>\n\t<date>" + expiration_iso + "</date>\n"
         "\t<key>IsXcodeManaged</key>\n\t<true/>\n"
         "\t<key>Name</key>\n\t<string>iOS Team Provisioning Profile: org.example.probe</string>\n"
         "\t<key>Platform</key>\n\t<array>\n\t\t<string>iOS</string>\n\t</array>\n"
         "\t<key>ProvisionedDevices</key>\n\t<array>\n\t\t<string>00000000-0000000000000000</string>\n\t</array>\n"
         "\t<key>TeamIdentifier</key>\n\t<array>\n\t\t<string>" + team + "</string>\n\t</array>\n"
         "\t<key>TeamName</key>\n\t<string>Probe Test</string>\n"
         "\t<key>TimeToLive</key>\n\t<integer>365</integer>\n"
         "\t<key>UUID</key>\n\t<string>01234567-89ab-cdef-0123-456789abcdef</string>\n"
         "\t<key>Version</key>\n\t<integer>1</integer>\n"
         "</dict>\n</plist>\n";
    return s;
}

Bytes from_hex(const std::string &hex)
{
    std::string h;
    for (char c : hex)
        if (c != ' ' && c != '\n')
            h.push_back(c);
    Bytes b;
    auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
    for (std::size_t i = 0; i + 1 < h.size(); i += 2)
        b.push_back(std::uint8_t(nib(h[i]) << 4 | nib(h[i + 1])));
    return b;
}

} // namespace van::pack::test
