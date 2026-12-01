// SPDX-License-Identifier: GPL-2.0-or-later
//
// SHA-256, DER, base64 and property lists.
#include <cstring>

#include "base64.h"
#include "check.h"
#include "der.h"
#include "plist.h"
#include "sha256.h"
#include "testutil.h"

using namespace van::pack;

namespace {

std::string hex_of(const Digest &d) { return to_hex(d.data(), d.size()); }
std::string str(const Bytes &b) { return std::string(b.begin(), b.end()); }

} // namespace

TEST(sha256, fips_vectors)
{
    // FIPS 180-4's examples (NIST's SHA-256 example values) and the empty message
    CHECK_EQ(hex_of(Sha256::of("", 0)), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(hex_of(Sha256::of("abc", 3)), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(hex_of(Sha256::of(two, std::strlen(two))),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    Sha256 h;
    std::string a(1000, 'a');
    for (int i = 0; i < 1000; i++)
        h.update(a.data(), a.size());
    CHECK_EQ(hex_of(h.finish()), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

TEST(sha256, streaming_and_portable_agree)
{
    Bytes data;
    for (int i = 0; i < 70000; i++)
        data.push_back(std::uint8_t(i * 131 + (i >> 7)));
    for (std::size_t len : {0u, 1u, 55u, 56u, 63u, 64u, 65u, 119u, 120u, 4096u, 16384u, 70000u}) {
        Digest one = Sha256::of(data.data(), len);
        CHECK(one == Sha256::of_portable(data.data(), len));
        for (std::size_t step : {1u, 7u, 64u, 1000u}) {
            Sha256 s;
            for (std::size_t off = 0; off < len; off += step)
                s.update(data.data() + off, std::min(step, len - off));
            CHECK(s.finish() == one);
        }
    }
    std::printf("     sha256 hardware path: %s\n", Sha256::has_hardware() ? "yes" : "no (portable only)");
}

TEST(der, lengths_and_integers)
{
    CHECK_EQ(to_hex(der::integer_u64(0)), std::string("020100"));
    CHECK_EQ(to_hex(der::integer_u64(127)), std::string("02017f"));
    CHECK_EQ(to_hex(der::integer_u64(128)), std::string("02020080"));
    CHECK_EQ(to_hex(der::integer_u64(256)), std::string("02020100"));
    CHECK_EQ(to_hex(der::integer_bytes(Bytes{0, 0, 0x7f})), std::string("02017f"));
    CHECK_EQ(to_hex(der::integer_bytes(Bytes{0xff})), std::string("020200ff"));
    CHECK_EQ(der::octets(Bytes(127, 1)).size(), std::size_t(129));
    Bytes l128 = der::octets(Bytes(128, 1));
    CHECK_EQ(to_hex(l128.data(), 3), std::string("048180"));
    Bytes l256 = der::octets(Bytes(256, 1));
    CHECK_EQ(to_hex(l256.data(), 4), std::string("04820100"));
    CHECK_EQ(to_hex(der::null()), std::string("0500"));
}

TEST(der, oids)
{
    CHECK_EQ(to_hex(der::oid("1.2.840.113549.1.7.2")), std::string("06092a864886f70d010702"));
    CHECK_EQ(to_hex(der::oid("2.16.840.1.101.3.4.2.1")), std::string("0609608648016503040201"));
    CHECK_EQ(to_hex(der::oid("1.2.840.113635.100.9.2")), std::string("06092a864886f763640902"));
    for (const char *s : {"1.2.840.113549.1.1.11", "2.5.4.3", "0.9.2342.19200300.100.1.1", "1.2.840.113635.100.6.2.1"}) {
        Bytes e = der::oid(s);
        der::Reader r(e.data(), e.size());
        der::Element el;
        CHECK(r.expect(der::OID, el));
        CHECK_EQ(der::oid_to_string(el), std::string(s));
    }
}

TEST(der, set_of_is_sorted)
{
    Bytes s = der::set_of({der::integer_u64(300), der::integer_u64(5), der::octets(Bytes{1}), der::integer_u64(4)});
    // 02 01 04 < 02 01 05 < 02 02 01 2c < 04 01 01
    CHECK_EQ(to_hex(s), std::string("310d0201040201050202012c040101"));
}

TEST(der, times)
{
    CHECK_EQ(der::unix_from_civil(1970, 1, 1, 0, 0, 0), std::int64_t(0));
    CHECK_EQ(der::unix_from_civil(2000, 3, 1, 0, 0, 0), std::int64_t(951868800));
    CHECK_EQ(der::unix_from_civil(2038, 1, 19, 3, 14, 8), std::int64_t(2147483648));
    CHECK_EQ(der::unix_from_civil(1969, 12, 31, 23, 59, 59), std::int64_t(-1));
    for (std::int64_t t : {std::int64_t(0), std::int64_t(951868800), std::int64_t(1798761599), std::int64_t(-86401),
                           std::int64_t(4102444800)}) {
        int y, mo, d, h, mi, s;
        der::civil_from_unix(t, y, mo, d, h, mi, s);
        CHECK_EQ(der::unix_from_civil(y, mo, d, h, mi, s), t);
    }
    std::int64_t t = der::unix_from_civil(2026, 11, 30, 12, 34, 56);
    Bytes u = der::time(t);
    CHECK_EQ(str(Bytes(u.begin() + 2, u.end())), std::string("261130123456Z"));
    CHECK_EQ(u[0], std::uint8_t(der::UTC_TIME));
    Bytes g = der::time(der::unix_from_civil(2050, 1, 1, 0, 0, 0));
    CHECK_EQ(g[0], std::uint8_t(der::GENERALIZED_TIME));
    CHECK_EQ(str(Bytes(g.begin() + 2, g.end())), std::string("20500101000000Z"));
    for (const Bytes &e : {u, g}) {
        der::Reader r(e.data(), e.size());
        der::Element el;
        CHECK(r.next(el));
        auto back = der::parse_time(el);
        CHECK(back.has_value());
    }
    der::Reader r(u.data(), u.size());
    der::Element el;
    r.next(el);
    CHECK_EQ(*der::parse_time(el), t);
}

TEST(der, reader_ber_forms)
{
    // an indefinite-length SEQUENCE holding an INTEGER, then a definite one
    Bytes b = test::from_hex("3080020105 0000 3003020107");
    der::Reader r(b.data(), b.size());
    der::Element a, c;
    CHECK(r.expect(der::SEQUENCE, a));
    CHECK_EQ(a.length, std::size_t(3));
    CHECK_EQ(a.size, std::size_t(7));
    der::Reader in(a);
    der::Element i;
    CHECK(in.expect(der::INTEGER, i));
    CHECK_EQ(i.value[0], std::uint8_t(5));
    CHECK(in.at_end());
    CHECK(r.expect(der::SEQUENCE, c));
    CHECK(r.at_end());
    // a constructed OCTET STRING of segments
    Bytes o = test::from_hex("24800402aabb0401cc0000");
    der::Reader ro(o.data(), o.size());
    der::Element oe;
    CHECK(ro.next(oe));
    Bytes content;
    CHECK(der::octet_string(oe, content));
    CHECK_EQ(to_hex(content), std::string("aabbcc"));
}

TEST(der, reader_rejects_malformed)
{
    for (const char *hex : {"3005020101", "30", "3081", "308480000000", "1f0100", "3080020101", "0480"}) {
        Bytes b = test::from_hex(hex);
        der::Reader r(b.data(), b.size());
        der::Element e;
        CHECK(!r.next(e));
        CHECK(!r.error().empty());
    }
    Bytes b = test::from_hex("020101");
    der::Reader r(b.data(), b.size());
    der::Element e;
    CHECK(!r.expect(der::SEQUENCE, e));
}

TEST(base64, rfc4648_vectors)
{
    const char *plain[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    const char *coded[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; i++) {
        CHECK_EQ(base64_encode(reinterpret_cast<const std::uint8_t *>(plain[i]), std::strlen(plain[i])),
                 std::string(coded[i]));
        auto d = base64_decode(coded[i]);
        CHECK(d.has_value());
        CHECK_EQ(str(*d), std::string(plain[i]));
    }
    auto ws = base64_decode("\n\t\tZm9v\n\t\tYmFy\n");
    CHECK(ws.has_value());
    CHECK_EQ(str(*ws), std::string("foobar"));
    CHECK(!base64_decode("Zm9v!").has_value());
    CHECK(!base64_decode("Zg==Zg").has_value());
}

TEST(plist, values)
{
    const char *xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"x\">\n"
                      "<plist version=\"1.0\">\n<!-- a comment -->\n<dict>\n"
                      "  <key>s</key><string>a &lt;b&gt; &amp; &#x4e2d;&#25991;</string>\n"
                      "  <key>empty</key><string/>\n"
                      "  <key>d</key><data>\n  Zm9v\n  YmFy\n  </data>\n"
                      "  <key>t</key><date>2027-11-23T06:04:01Z</date>\n"
                      "  <key>i</key><integer> -42 </integer>\n"
                      "  <key>yes</key><true/>\n  <key>no</key><false/>\n"
                      "  <key>a</key><array><string>x</string><array/><dict/></array>\n"
                      "  <key>r</key><real>1.5</real>\n"
                      "</dict>\n</plist>\n";
    std::string error;
    auto v = plist::parse(xml, error);
    CHECK_OK(v.has_value(), error);
    using T = plist::Value::Type;
    CHECK(v->type == T::Dict);
    CHECK_EQ(v->get("s")->string, std::string("a <b> & \xe4\xb8\xad\xe6\x96\x87"));
    CHECK_EQ(v->get("empty")->string, std::string());
    CHECK_EQ(str(v->get("d")->data), std::string("foobar"));
    CHECK_EQ(v->get("t")->integer, der::unix_from_civil(2027, 11, 23, 6, 4, 1));
    CHECK_EQ(v->get("i")->integer, std::int64_t(-42));
    CHECK_EQ(v->get("yes")->integer, std::int64_t(1));
    CHECK_EQ(v->get("no")->integer, std::int64_t(0));
    CHECK_EQ(v->get("a")->array.size(), std::size_t(3));
    CHECK(v->get("a")->array[1].type == T::Array);
    CHECK(v->get("a")->array[2].type == T::Dict);
    CHECK(v->get("r")->real == 1.5);
    CHECK(v->get("missing") == nullptr);
}

TEST(plist, rejects_malformed)
{
    for (const char *xml : {"", "<plist>", "<plist version=\"1.0\"><dict><key>a</key></dict></plist>",
                            "<plist><dict><string>x</string></dict></plist>", "<plist><data>!!</data></plist>",
                            "<plist><date>2027-11-23</date></plist>", "<plist><integer>1x</integer></plist>",
                            "<plist><unknown/></plist>", "<plist><string>&bogus;</string></plist>"}) {
        std::string error;
        CHECK(!plist::parse(xml, error).has_value());
        CHECK(!error.empty());
    }
}
