// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hashes, XML, JSON, properties, versions, cpio and bootconfig.
#include <cstring>

#include "bootconfig.hpp"
#include "check.hpp"
#include "cpio.hpp"
#include "json.hpp"
#include "props.hpp"
#include "van/images/catalog.hpp"
#include "van/images/hash.hpp"
#include "xml.hpp"

using namespace van::images;

TEST(hash, sha1_vectors)
{
    // FIPS 180-2 appendix A and the empty message.
    CHECK_EQ(sha1_hex(""), std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    CHECK_EQ(sha1_hex("abc"), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK_EQ(sha1_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
             std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
    Sha1 h;
    std::string a(1000, 'a');
    for (int i = 0; i < 1000; i++)
        h.update(a);
    CHECK_EQ(h.hex_digest(), std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
}

TEST(hash, sha1_streaming_matches_one_shot)
{
    std::string data;
    for (int i = 0; i < 5000; i++)
        data.push_back(char(i * 7 + 3));
    std::string expect = sha1_hex(data);
    for (std::size_t step : {1u, 3u, 63u, 64u, 65u, 1000u}) {
        Sha1 h;
        for (std::size_t off = 0; off < data.size(); off += step)
            h.update(data.data() + off, std::min(step, data.size() - off));
        CHECK_EQ(h.hex_digest(), expect);
    }
    // 55 and 56 bytes straddle the padding boundary.
    CHECK_EQ(sha1_hex(std::string(55, 'x')), std::string("cef734ba81a024479e09eb5a75b6ddae62e6abf1"));
    CHECK_EQ(sha1_hex(std::string(56, 'x')), std::string("901305367c259952f4e7af8323f480d59f81335b"));
}

TEST(hash, crc32c_vectors)
{
    // RFC 3720 B.4 and the "123456789" check value.
    CHECK_EQ(crc32c(~0u, "123456789", 9) ^ ~0u, 0xE3069283u);
    unsigned char zeros[32] = {}, ones[32];
    std::memset(ones, 0xFF, sizeof ones);
    CHECK_EQ(crc32c(~0u, zeros, 32) ^ ~0u, 0x8A9136AAu);
    CHECK_EQ(crc32c(~0u, ones, 32) ^ ~0u, 0x62A8AB43u);
    unsigned char inc[32];
    for (int i = 0; i < 32; i++)
        inc[i] = std::uint8_t(i);
    CHECK_EQ(crc32c(~0u, inc, 32) ^ ~0u, 0x46DD794Eu);
    // Incremental == one shot.
    std::uint32_t c = crc32c(~0u, "1234", 4);
    c = crc32c(c, "56789", 5);
    CHECK_EQ(c ^ ~0u, 0xE3069283u);
}

TEST(hash, crc32_ieee_vector)
{
    CHECK_EQ(crc32_ieee(0, "123456789", 9), 0xCBF43926u);
    CHECK_EQ(crc32_ieee(crc32_ieee(0, "1234", 4), "56789", 5), 0xCBF43926u);
}

TEST(xml, elements_attributes_entities)
{
    auto root = xml::parse(
        "<?xml version='1.0'?>\n<!DOCTYPE r [<!ENTITY x 'y'>]>\n<!-- c -->"
        "<a:r xmlns:a='urn:x' k=\"v &amp; w\" j='&#65;&#x42;'>"
        "<b>one &lt;two&gt; &quot;three&quot; &apos;</b><![CDATA[<raw>&]]><c/><b>2</b></a:r>");
    CHECK_EQ(root.name, std::string("a:r"));
    CHECK_EQ(std::string(root.local_name()), std::string("r"));
    CHECK_EQ(std::string(root.attr("k")), std::string("v & w"));
    CHECK_EQ(std::string(root.attr("j")), std::string("AB"));
    CHECK_EQ(root.child_text("b"), std::string("one <two> \"three\" '"));
    CHECK_EQ(root.children_named("b").size(), std::size_t(2));
    CHECK(root.child("c") != nullptr);
    CHECK(root.text.find("<raw>&") != std::string::npos);
    CHECK_EQ(xml::parse("<r>&#x20AC;</r>").text, std::string("\xE2\x82\xAC"));
    CHECK_EQ(xml::parse("<r>a\r\nb\rc</r>").text, std::string("a\nb\nc"));
}

TEST(xml, rejects_malformed)
{
    CHECK_THROWS_WITH(xml::parse("<a><b></a></b>"), "mismatched");
    CHECK_THROWS_WITH(xml::parse("<a>"), "unexpected end");
    CHECK_THROWS(xml::parse("<a x=1/>"));
    CHECK_THROWS(xml::parse("<a>&bogus;</a>"));
    CHECK_THROWS(xml::parse("<a/><b/>"));
    CHECK_THROWS(xml::parse(""));
    CHECK_THROWS(xml::parse("<a x='1' x='2'/>"));
    CHECK_THROWS_WITH(xml::parse("<a>\n\n</b>"), "line 3");
}

TEST(json, roundtrip_and_escapes)
{
    json::Value o = json::Value::object();
    o.set("s", "tab\there \"q\" \\ \x01 \xC3\xA9");
    o.set("n", std::int64_t(-1234567890123));
    o.set("u", std::uint64_t(18446744073709ull));
    o.set("b", true);
    o.set("z", json::Value());
    json::Value a = json::Value::array();
    a.push(1);
    a.push("x");
    o.set("a", std::move(a));
    for (int indent : {0, 2}) {
        json::Value back = json::parse(o.dump(indent));
        CHECK_EQ(back.at("s").as_string(), o.at("s").as_string());
        CHECK_EQ(back.at("n").as_int(), std::int64_t(-1234567890123));
        CHECK_EQ(back.at("u").as_int(), std::int64_t(18446744073709ll));
        CHECK(back.at("b").as_bool());
        CHECK(back.at("z").is_null());
        CHECK_EQ(back.at("a").items().size(), std::size_t(2));
    }
    CHECK_EQ(json::parse("\"\\u00e9\\ud83d\\ude00\"").as_string(), std::string("\xC3\xA9\xF0\x9F\x98\x80"));
    CHECK_EQ(json::parse(" 1.5e3 ").as_double(), 1500.0);
    CHECK_THROWS(json::parse("{\"a\":1,}"));
    CHECK_THROWS(json::parse("[1 2]"));
    CHECK_THROWS(json::parse("\"\\ud800\""));
    CHECK_THROWS(json::parse("{} x"));
}

TEST(props, build_prop_and_properties)
{
    auto bp = props::parse_build_prop("# c\nro.build.id=CE2A\r\nimport /x\n ro.a = b c \nro.a=d\n");
    CHECK_EQ(bp.at("ro.build.id"), std::string("CE2A"));
    CHECK_EQ(bp.at("ro.a"), std::string("d"));
    CHECK(!bp.count("import /x"));
    auto sp = props::parse_properties(
        "Pkg.Revision=6\nAndroidVersion.ApiLevel=37.0\n! bang\nSystemImage.TagId=google_apis,page_size_16kb\n"
        "Pkg.Desc=Android SDK \\\n    System Image\nkey\\:x: v\\n\nspace val\n");
    CHECK_EQ(sp.at("Pkg.Revision"), std::string("6"));
    CHECK_EQ(sp.at("AndroidVersion.ApiLevel"), std::string("37.0"));
    CHECK_EQ(sp.at("SystemImage.TagId"), std::string("google_apis,page_size_16kb"));
    CHECK_EQ(sp.at("Pkg.Desc"), std::string("Android SDK System Image"));
    CHECK_EQ(sp.at("key:x"), std::string("v\n"));
    CHECK_EQ(sp.at("space"), std::string("val"));
}

TEST(props, advanced_features_and_vbmeta)
{
    auto on = props::parse_advanced_features("A = on\nB = off\n# C = on\nVirtioVsockPipe=on\n");
    CHECK_EQ(on.size(), std::size_t(2));
    CHECK_EQ(on[1], std::string("VirtioVsockPipe"));
    auto vb = props::parse_verified_boot_params(
        "# androidboot.vbmeta.size=6784\nmajor_version: 2\n"
        "param: \"androidboot.vbmeta.size=6784\"\nparam: \"androidboot.vbmeta.hash_alg=sha256\"\n"
        "param: \"androidboot.vbmeta.digest=3f7c\"\n");
    CHECK_EQ(vb.size(), std::size_t(3));
    CHECK_EQ(vb.at("androidboot.vbmeta.size"), std::string("6784"));
    CHECK_THROWS(props::parse_verified_boot_params("param: androidboot.x=1\n"));
}

TEST(versions, api_levels_and_names)
{
    auto a = ApiLevel::parse("37.0");
    CHECK_EQ(a.major, 37);
    CHECK_EQ(a.minor, 0);
    CHECK_EQ(a.canonical(), std::string("37.0"));
    auto x = ApiLevel::parse("36x");
    CHECK(x.extension_suffix);
    CHECK_EQ(x.major, 36);
    CHECK_EQ(x.canonical(), std::string("36"));
    CHECK_EQ(ApiLevel::parse("36.1").minor, 1);
    CHECK(compare(ApiLevel::parse("37.0"), ApiLevel::parse("36.1")) > 0);
    CHECK(compare(ApiLevel::parse("37"), ApiLevel::parse("37.0")) == 0);
    CHECK_THROWS(ApiLevel::parse(""));
    CHECK_THROWS(ApiLevel::parse("CANARY"));
    CHECK_THROWS(ApiLevel::parse("37."));
    CHECK_EQ(android_release_name(37), std::string("17"));
    CHECK_EQ(android_release_name(36), std::string("16"));
    CHECK_EQ(android_release_name(33), std::string("13"));
    CHECK_EQ(android_release_name(32), std::string("12L"));
    CHECK_EQ(android_release_name(31), std::string("12"));
    CHECK_EQ(android_release_name(28), std::string("9"));
    CHECK_EQ(android_release_name(27), std::string("8.1"));
    CHECK_EQ(android_release_name(21), std::string("5.0"));
    CHECK_EQ(android_release_name(99), std::string());
}

TEST(cpio, roundtrip_and_alignment)
{
    std::vector<cpio::Entry> in = {{"lib", 040755, {}, 0, 0},
                                   {"lib/modules", 040755, {}, 0, 0},
                                   {"lib/modules/modules.load", 0100644, {}, 0, 0},
                                   {"odd", 0100644, "abcde", 7, 0}};
    std::string a = cpio::write_newc(in);
    CHECK_EQ(a.size() % 4, std::size_t(0));
    CHECK_EQ(a.substr(0, 6), std::string("070701"));
    CHECK(a.find("TRAILER!!!") != std::string::npos);
    // Two archives with zero padding in between, as in an initrd.
    std::string two = a + std::string(8, '\0') + a;
    auto out = cpio::read_newc(two);
    CHECK_EQ(out.size(), std::size_t(8));
    CHECK_EQ(out[2].name, std::string("lib/modules/modules.load"));
    CHECK(out[2].data.empty());
    CHECK_EQ(out[3].data, std::string("abcde"));
    CHECK_EQ(out[3].mtime, 7u);
    CHECK_EQ(out[1].mode, 040755u);
    CHECK_THROWS(cpio::write_newc({{"/abs", 0100644, {}, 0, 0}}));
    CHECK_THROWS(cpio::read_newc("070702xxxx"));
}

TEST(bootconfig, trailer_format)
{
    std::vector<std::pair<std::string, std::string>> kv = {
        {"androidboot.hardware", "ranchu"},
        {"androidboot.logcat", "*:V"},
        {"androidboot.quoted", "a\"b"}};
    std::string text = bootconfig::format(kv);
    CHECK_EQ(text, std::string("androidboot.hardware=\"ranchu\"\nandroidboot.logcat=\"*:V\"\n"
                               "androidboot.quoted='a\"b'\n"));
    for (std::uint64_t initrd = 1000; initrd < 1004; initrd++) {
        std::string blob = bootconfig::trailer(text, initrd);
        CHECK_EQ((initrd + blob.size()) % 4, std::uint64_t(0));
        CHECK_EQ(blob.substr(blob.size() - 12), std::string("#BOOTCONFIG\n"));
        std::string image = std::string(std::size_t(initrd), 'R') + blob;
        auto found = bootconfig::parse(image);
        CHECK_EQ(found.offset, initrd);
        CHECK_EQ(found.text, text);
        auto back = bootconfig::parse_text(found.text);
        CHECK_EQ(back.size(), std::size_t(3));
        CHECK_EQ(back[1].second, std::string("*:V"));
        CHECK_EQ(back[2].second, std::string("a\"b"));
        // Size and checksum as the kernel reads them.
        const auto *hdr = reinterpret_cast<const unsigned char *>(image.data() + image.size() - 20);
        std::uint32_t size = hdr[0] | (hdr[1] << 8) | (hdr[2] << 16) | (std::uint32_t(hdr[3]) << 24);
        std::uint32_t csum = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | (std::uint32_t(hdr[7]) << 24);
        CHECK_EQ(std::uint64_t(size), blob.size() - 20);
        CHECK_EQ(csum, bootconfig::checksum(std::string_view(image).substr(image.size() - 20 - size, size)));
    }
    std::string broken = std::string(100, 'R') + bootconfig::trailer(text, 100);
    broken[110] ^= 1;
    CHECK_THROWS_WITH(bootconfig::parse(broken), "checksum");
    CHECK_THROWS(bootconfig::format({{"bad key", "v"}}));
    CHECK_THROWS(bootconfig::format({{"k", "a'b\"c"}}));
    CHECK_THROWS(bootconfig::trailer(std::string(40000, 'x'), 0));
}
