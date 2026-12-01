// SPDX-License-Identifier: GPL-2.0-or-later
//
// The code signature: ad hoc and identity signatures' structure, the CMS, the
// requirement, the C API; on Darwin the signing callback through
// Security.framework as the app uses it.
#include <cstring>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

#include "apple_ca.h"
#include "check.h"
#include "der.h"
#include "macho.h"
#include "probe.h"
#include "sign.h"
#include "testutil.h"
#include "van/pack.h"

using namespace van::pack;

namespace {

Bytes probe_image(macho::Platform platform, std::size_t text_size = 20000)
{
    Bytes out;
    std::string error;
    CHECK_OK(macho::write_dylib(probe_dylib({platform, 7, text_size, "@rpath/libprobe.dylib"}), out, nullptr, error),
             error);
    return out;
}

sign::Options options(const char *id = "org.virtualandroidnext.pack.probe")
{
    sign::Options o;
    o.identifier = id;
    o.signing_time = der::unix_from_civil(2026, 11, 30, 12, 0, 0);
    return o;
}

// a signer that records what it was given and returns a fixed pattern
struct FakeSigner {
    Bytes message;
    Digest digest{};
    std::size_t size = 256;
    sign::SignFunction fn()
    {
        return [this](const Bytes &m, const Digest &d, Bytes &sig, std::string &) {
            message = m;
            digest = d;
            sig.assign(size, 0);
            for (std::size_t i = 0; i < size; i++)
                sig[i] = std::uint8_t(i * 7 + 1);
            return true;
        };
    }
};

der::Element child(der::Reader &r, std::uint8_t tag)
{
    der::Element e;
    CHECK_OK(r.expect(tag, e), r.error());
    return e;
}

} // namespace

TEST(sign, adhoc_structure)
{
    for (auto platform : {macho::Platform::iOS, macho::Platform::macOS}) {
        Bytes image = probe_image(platform);
        const Bytes unsigned_image = image;
        std::string error;
        CHECK_OK(sign::sign_macho(image, options(), nullptr, error), error);
        macho::Image info;
        CHECK_OK(macho::parse(image, info, error), error);
        CHECK(info.code_signature_command != 0);
        CHECK_EQ(info.ncmds, std::uint32_t(11));
        CHECK_EQ(info.signature_offset, std::uint32_t(unsigned_image.size()));
        CHECK_EQ(info.signature_offset % 16, std::uint32_t(0));
        CHECK_EQ(std::uint64_t(info.signature_offset) + info.signature_size, std::uint64_t(image.size()));
        const macho::Segment *le = info.segment("__LINKEDIT");
        CHECK_EQ(le->fileoff + le->filesize, std::uint64_t(image.size()));
        CHECK_EQ(le->vmsize, align_up(le->filesize, macho::SEGMENT_ALIGN));
        // the content before the signature is the unsigned image's, but for
        // the header's new load command and __LINKEDIT's sizes
        CHECK(std::memcmp(image.data() + 4096, unsigned_image.data() + 4096, unsigned_image.size() - 4096) == 0);

        sign::Signature sig;
        CHECK_OK(sign::read_signature(image, sig, error), error);
        CHECK_OK(sign::verify_hashes(image, sig, error), error);
        CHECK_EQ(sig.cd_version, sign::CD_VERSION);
        CHECK_EQ(sig.flags, sign::CD_FLAG_ADHOC);
        CHECK_EQ(sig.hash_type, std::uint32_t(sign::HASH_SHA256));
        CHECK_EQ(sig.page_shift, std::uint32_t(14));
        CHECK_EQ(sig.special_slots, std::uint32_t(2));
        CHECK_EQ(sig.code_limit, info.signature_offset);
        CHECK_EQ(sig.code_slots, std::uint32_t((sig.code_limit + (1u << sig.page_shift) - 1) >> sig.page_shift));
        CHECK_EQ(sig.exec_seg_base, std::uint64_t(0));
        CHECK_EQ(sig.exec_seg_limit, info.segment("__TEXT")->filesize);
        CHECK_EQ(sig.identifier, std::string("org.virtualandroidnext.pack.probe"));
        CHECK(sig.team_id.empty());
        CHECK(sig.cms.empty());
        CHECK(sig.requirements == sign::empty_requirements());
        CHECK_EQ(to_hex(sig.requirements), std::string("fade0c010000000c00000000"));
        // the SuperBlob: CodeDirectory, requirements, an empty CMS wrapper
        const std::uint8_t *sb = image.data() + info.signature_offset;
        CHECK_EQ(get_be32(sb), sign::MAGIC_SUPERBLOB);
        CHECK_EQ(get_be32(sb + 8), std::uint32_t(3));
        CHECK_EQ(get_be32(sb + 12), sign::SLOT_CODEDIRECTORY);
        CHECK_EQ(get_be32(sb + 16), std::uint32_t(36));
        CHECK_EQ(get_be32(sb + 20), sign::SLOT_REQUIREMENTS);
        CHECK_EQ(get_be32(sb + 28), sign::SLOT_SIGNATURE);
        const std::uint32_t wrapper = get_be32(sb + 32);
        CHECK_EQ(get_be32(sb + wrapper), sign::MAGIC_BLOBWRAPPER);
        CHECK_EQ(get_be32(sb + wrapper + 4), std::uint32_t(8));
        CHECK_EQ(info.signature_size, std::uint32_t(align_up(get_be32(sb + 4), 16)));
        // the CodeDirectory's header: identifier at 0x58, no team, special
        // slot -1 (no Info.plist) zero, -2 the requirements' hash
        const std::uint8_t *cd = sig.code_directory.data();
        CHECK_EQ(get_be32(cd + 20), std::uint32_t(0x58));
        CHECK_EQ(get_be32(cd + 48), std::uint32_t(0));
        const std::uint32_t hash_off = get_be32(cd + 16);
        CHECK_EQ(hash_off, std::uint32_t(0x58 + sig.identifier.size() + 1 + 64));
        CHECK(std::memcmp(cd + hash_off - 32, Digest{}.data(), 32) == 0);
        Digest rh = Sha256::of(sig.requirements);
        CHECK(std::memcmp(cd + hash_off - 64, rh.data(), 32) == 0);

        // signing again (the old signature replaced) gives the same bytes
        Bytes again = image;
        CHECK_OK(sign::sign_macho(again, options(), nullptr, error), error);
        CHECK(again == image);
        // a changed byte of code no longer matches its page's hash
        Bytes tampered = image;
        tampered[std::size_t(sig.code_limit) / 2] ^= 1;
        CHECK(!sign::verify_hashes(tampered, sig, error));
    }
}

TEST(sign, reserve_and_page_size)
{
    Bytes base = probe_image(macho::Platform::iOS);
    std::string error;
    Bytes exact = base;
    CHECK_OK(sign::sign_macho(exact, options(), nullptr, error), error);
    macho::Image info;
    CHECK_OK(macho::parse(exact, info, error), error);
    const std::uint32_t need = info.signature_size;
    // more space: zeros after the SuperBlob
    sign::Options o = options();
    o.reserve = need + 1000;
    Bytes padded = base;
    CHECK_OK(sign::sign_macho(padded, o, nullptr, error), error);
    CHECK_OK(macho::parse(padded, info, error), error);
    CHECK_EQ(info.signature_size, need + 1000);
    CHECK(padded.back() == 0);
    // less space than the signature: refused
    o.reserve = 64;
    Bytes small = base;
    CHECK(!sign::sign_macho(small, o, nullptr, error));
    CHECK(error.find("reserved") != std::string::npos);
    // 4 KiB pages when asked
    o = options();
    o.page_shift = 12;
    Bytes four = base;
    CHECK_OK(sign::sign_macho(four, o, nullptr, error), error);
    sign::Signature sig;
    CHECK_OK(sign::read_signature(four, sig, error), error);
    CHECK_EQ(sig.page_shift, std::uint32_t(12));
    CHECK_OK(sign::verify_hashes(four, sig, error), error);
    // a changed byte of code in a 4 KiB page: that page's hash no longer matches
    Bytes four_tampered = four;
    four_tampered[std::size_t(sig.code_limit) - 4096 - 100] ^= 0x40;
    CHECK(!sign::verify_hashes(four_tampered, sig, error));
    CHECK(error.find("page") != std::string::npos);
    // no identifier: refused
    o = options("");
    Bytes none = base;
    CHECK(!sign::sign_macho(none, o, nullptr, error));
}

TEST(sign, dylibs_and_bundles_only)
{
    // codesign gives a main executable's executable segment the flag
    // CS_EXECSEG_MAIN_BINARY; pack signs what packs are, dylibs and bundles
    Bytes base = probe_image(macho::Platform::iOS);
    std::string error;
    Bytes exe = base;
    set_le32(exe.data() + 12, 2);   // MH_EXECUTE
    CHECK(!sign::sign_macho(exe, options(), nullptr, error));
    CHECK(error.find("not a dylib or bundle") != std::string::npos);
    Bytes bundle = base;
    set_le32(bundle.data() + 12, 8);   // MH_BUNDLE
    CHECK_OK(sign::sign_macho(bundle, options(), nullptr, error), error);
    sign::Signature sig;
    CHECK_OK(sign::read_signature(bundle, sig, error), error);
    CHECK_EQ(sig.exec_seg_flags, std::uint64_t(0));
}

TEST(sign, designated_requirement_as_codesign_encodes_it)
{
    // designated => identifier "libvan_gfx" and anchor apple generic and
    //   certificate leaf[subject.CN] = "Apple Development: Test Person (ABCDE12345)" and
    //   certificate 1[field.1.2.840.113635.100.6.2.1] /* exists */
    // csreq -b compiles this text nested to the left: and(and(and(ident,
    // anchor), leaf CN), issuer marker)
    const std::string csreq =
        "fade0c01000000ac000000010000000300000014fade0c000000009800000001000000060000000600000006000000020000000a"
        "6c696276616e5f67667800000000000f0000000b000000000000000a7375626a6563742e434e0000000000010000002b4170706c"
        "6520446576656c6f706d656e743a205465737420506572736f6e20284142434445313233343529000000000e000000010000000a"
        "2a864886f76364060201000000000000";
    // codesign, generating it for an Apple Development leaf, nests it to the
    // right: and(ident, and(anchor, and(leaf CN, issuer marker))) (observed in
    // its signatures); the same leaves, the same size
    const std::string left = "000000060000000600000006000000020000000a6c696276616e5f67667800000000000f";
    const std::string right = "00000006000000020000000a6c696276616e5f6766780000000000060000000f00000006";
    std::string codesign = csreq;
    CHECK(codesign.find(left) != std::string::npos);
    codesign.replace(codesign.find(left), left.size(), right);
    CHECK_EQ(to_hex(sign::apple_designated_requirement("libvan_gfx", "Apple Development: Test Person (ABCDE12345)")),
             codesign);
}

TEST(sign, cdhashes_plist_as_codesign_writes_it)
{
    Bytes h(20);
    for (int i = 0; i < 20; i++)
        h[std::size_t(i)] = std::uint8_t(i);
    std::string p = sign::cdhashes_plist({h});
    CHECK_EQ(p, std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                            "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                            "<plist version=\"1.0\">\n<dict>\n\t<key>cdhashes</key>\n\t<array>\n"
                            "\t\t<data>\n\t\tAAECAwQFBgcICQoLDA0ODxAREhM=\n\t\t</data>\n"
                            "\t</array>\n</dict>\n</plist>\n"));
    CHECK_EQ(p.size(), std::size_t(278));
}

TEST(cms, identity_signature)
{
    // a leaf larger than Apple's CA certificates (1109 and 1215 bytes), as a
    // real one is: the certificate SET's DER order then differs from the
    // order leaf, intermediate, root
    test::CertSpec spec;
    spec.organization = "Probe Test " + std::string(480, 'p');
    Bytes leaf_der = test::make_certificate(spec);
    CHECK(leaf_der.size() > apple_certificates()[1].der.size());
    std::string error;
    auto leaf = parse_certificate(leaf_der, error);
    CHECK_OK(leaf.has_value(), error);
    FakeSigner fake;
    sign::Identity id;
    id.certificate = leaf_der;
    id.sign = fake.fn();
    Bytes image = probe_image(macho::Platform::iOS, 4 << 20);
    CHECK_OK(sign::sign_macho(image, options(), &id, error), error);
    sign::Signature sig;
    CHECK_OK(sign::read_signature(image, sig, error), error);
    CHECK_OK(sign::verify_hashes(image, sig, error), error);
    CHECK_EQ(sig.flags, std::uint32_t(0));
    CHECK_EQ(sig.team_id, std::string("TESTTEAM01"));
    CHECK_EQ(sig.code_slots, std::uint32_t((sig.code_limit + 16383) / 16384));
    // designated => identifier "org.virtualandroidnext.pack.probe" and anchor
    // apple generic and certificate leaf[subject.CN] = "Apple Development:
    // Probe Test (ABCDE12345)" and certificate 1[field.1.2.840.113635.100.6.2.1]
    // /* exists */, nested to the right (encoded independently of pack)
    CHECK_EQ(to_hex(sig.requirements),
             std::string("fade0c01000000c4000000010000000300000014fade0c00000000b00000000100000006000000020000002"
                         "16f72672e7669727475616c616e64726f69646e6578742e7061636b2e70726f6265000000000000060000"
                         "000f000000060000000b000000000000000a7375626a6563742e434e0000000000010000002a4170706c65"
                         "20446576656c6f706d656e743a2050726f626520546573742028414243444531323334352900000000000e"
                         "000000010000000a2a864886f76364060201000000000000"));
    // the team follows the identifier in the CodeDirectory
    const std::uint8_t *cd = sig.code_directory.data();
    CHECK_EQ(get_be32(cd + 48), std::uint32_t(0x58 + sig.identifier.size() + 1));

    // the callback saw the DER SET of the signed attributes and its SHA-256
    CHECK_EQ(fake.message[0], std::uint8_t(der::SET));
    CHECK(fake.digest == Sha256::of(fake.message));
    CHECK(fake.message == sign::cms_signed_attributes(sig.code_directory, options().signing_time));

    // ContentInfo { signedData, [0] SignedData }
    der::Reader top(sig.cms.data(), sig.cms.size());
    der::Element ci = child(top, der::SEQUENCE);
    CHECK(top.at_end());
    der::Reader cir(ci);
    CHECK_EQ(der::oid_to_string(child(cir, der::OID)), std::string("1.2.840.113549.1.7.2"));
    der::Element e0 = child(cir, der::CONTEXT_0);
    der::Reader e0r(e0);
    der::Element sd = child(e0r, der::SEQUENCE);
    der::Reader s(sd);
    CHECK_EQ(to_hex(child(s, der::INTEGER).encoding()), std::string("020101"));
    der::Element algs = child(s, der::SET);
    CHECK_EQ(to_hex(algs.encoding()), std::string("310f300d06096086480165030402010500"));
    der::Element encap = child(s, der::SEQUENCE);
    CHECK_EQ(to_hex(encap.encoding()), std::string("300b06092a864886f70d010701"));   // detached
    der::Element certs = child(s, der::CONTEXT_0);
    der::Reader cr(certs);
    std::vector<Bytes> got;
    while (!cr.at_end())
        got.push_back(child(cr, der::SEQUENCE).encoding());
    CHECK_EQ(got.size(), std::size_t(3));
    std::vector<Bytes> want = {leaf_der, apple_certificates()[0].der, apple_certificates()[1].der};
    for (const Bytes &w : want) {
        bool present = false;
        for (const Bytes &g : got)
            present = present || g == w;
        CHECK(present);
    }
    CHECK(der::set_of(want) == der::tlv(der::SET, certs.content()));   // DER order
    // ... which is not the order given: intermediate, root, then the leaf
    Bytes given;
    for (const Bytes &w : want)
        put_bytes(given, w);
    CHECK(Bytes(certs.content()) != given);
    CHECK(got[0] == apple_certificates()[0].der && got[1] == apple_certificates()[1].der && got[2] == leaf_der);
    der::Element infos = child(s, der::SET);
    CHECK(s.at_end());
    der::Reader ir(infos);
    der::Element si = child(ir, der::SEQUENCE);
    der::Reader sr(si);
    CHECK_EQ(to_hex(child(sr, der::INTEGER).encoding()), std::string("020101"));
    der::Element ias = child(sr, der::SEQUENCE);
    CHECK(ias.content() == [&] { Bytes b = leaf->issuer.der; put_bytes(b, leaf->serial); return b; }());
    CHECK_EQ(to_hex(child(sr, der::SEQUENCE).encoding()), std::string("300d06096086480165030402010500"));
    der::Element attrs = child(sr, der::CONTEXT_0);
    CHECK(der::tlv(der::SET, attrs.content()) == fake.message);
    CHECK_EQ(to_hex(child(sr, der::SEQUENCE).encoding()), std::string("300d06092a864886f70d01010b0500"));
    der::Element sigval = child(sr, der::OCTET_STRING);
    CHECK_EQ(sigval.length, std::size_t(256));
    CHECK_EQ(sigval.value[1], std::uint8_t(8));
    CHECK(sr.at_end());

    // the signed attributes, in DER order
    der::Reader ar(attrs);
    std::vector<std::string> oids;
    Digest cdhash = Sha256::of(sig.code_directory);
    while (!ar.at_end()) {
        der::Element a = child(ar, der::SEQUENCE);
        der::Reader a2(a);
        std::string oid = der::oid_to_string(child(a2, der::OID));
        oids.push_back(oid);
        der::Element vals = child(a2, der::SET);
        der::Reader vr(vals);
        der::Element v;
        CHECK(vr.next(v));
        if (oid == "1.2.840.113549.1.9.4")
            CHECK(v.content() == Bytes(cdhash.begin(), cdhash.end()));
        if (oid == "1.2.840.113549.1.9.5")
            CHECK_EQ(std::string(v.value, v.value + v.length), std::string("261130120000Z"));
        if (oid == "1.2.840.113635.100.9.2") {
            der::Reader hr(v);
            CHECK_EQ(der::oid_to_string(child(hr, der::OID)), std::string("2.16.840.1.101.3.4.2.1"));
            CHECK(child(hr, der::OCTET_STRING).content() == Bytes(cdhash.begin(), cdhash.end()));
        }
        if (oid == "1.2.840.113635.100.9.1") {
            std::string plist(v.value, v.value + v.length);
            CHECK(plist == sign::cdhashes_plist({Bytes(cdhash.begin(), cdhash.begin() + 20)}));
        }
    }
    CHECK_EQ(oids.size(), std::size_t(5));
    CHECK_EQ(oids[0], std::string("1.2.840.113549.1.9.3"));
    CHECK_EQ(oids[1], std::string("1.2.840.113549.1.9.5"));
    CHECK_EQ(oids[2], std::string("1.2.840.113549.1.9.4"));
    CHECK_EQ(oids[3], std::string("1.2.840.113635.100.9.2"));
    CHECK_EQ(oids[4], std::string("1.2.840.113635.100.9.1"));

    // a changed byte of code on the last page: its hash no longer matches
    Bytes tampered = image;
    tampered[std::size_t(sig.code_limit) - 1] ^= 0x01;
    CHECK(!sign::verify_hashes(tampered, sig, error));
}

TEST(cms, refuses)
{
    std::string error;
    Bytes image = probe_image(macho::Platform::iOS);
    test::CertSpec spec;
    // a signature of the wrong size
    FakeSigner fake;
    fake.size = 255;
    sign::Identity id;
    id.certificate = test::make_certificate(spec);
    id.sign = fake.fn();
    Bytes a = image;
    CHECK(!sign::sign_macho(a, options(), &id, error));
    CHECK(error.find("255 bytes") != std::string::npos);
    // a callback that fails
    id.sign = [](const Bytes &, const Digest &, Bytes &, std::string &e) {
        e = "no key";
        return false;
    };
    Bytes b = image;
    CHECK(!sign::sign_macho(b, options(), &id, error));
    CHECK_EQ(error, std::string("no key"));
    // no callback, not RSA, not a certificate
    id.sign = nullptr;
    Bytes c = image;
    CHECK(!sign::sign_macho(c, options(), &id, error));
    spec.rsa = false;
    id.certificate = test::make_certificate(spec);
    id.sign = fake.fn();
    Bytes d = image;
    CHECK(!sign::sign_macho(d, options(), &id, error));
    CHECK(error.find("not RSA") != std::string::npos);
    id.certificate = Bytes{1, 2, 3};
    Bytes e = image;
    CHECK(!sign::sign_macho(e, options(), &id, error));
    // a leaf whose issuer is no bundled Apple CA, without a chain of the
    // caller's: refused (a Team ID without a chain to it never loads)
    spec.rsa = true;
    spec.issuer = der::seq({der::set_of({der::seq({der::oid("2.5.4.3"), der::utf8("Not An Apple CA")})})});
    id.certificate = test::make_certificate(spec);
    id.chain.clear();
    fake.size = 256;
    Bytes g = image;
    CHECK(!sign::sign_macho(g, options(), &id, error));
    CHECK(error.find("not issued by a bundled Apple CA") != std::string::npos);
    spec.issuer.clear();
    // a test identity's own chain: no Apple requirement
    id.certificate = test::make_certificate(spec);
    id.chain = {test::make_certificate({})};
    Bytes f = image;
    CHECK_OK(sign::sign_macho(f, options(), &id, error), error);
    sign::Signature sig;
    CHECK_OK(sign::read_signature(f, sig, error), error);
    CHECK(sig.requirements == sign::empty_requirements());
}

namespace {

int fake_c_signer(void *ctx, const uint8_t *, size_t, const uint8_t digest[32], uint8_t *sig, size_t *len)
{
    auto *count = static_cast<int *>(ctx);
    (*count)++;
    if (*len < 256)
        return 1;
    for (int i = 0; i < 256; i++)
        sig[i] = digest[i % 32];
    *len = 256;
    return 0;
}

} // namespace

TEST(capi, probe_sign_read)
{
    van_pack_bytes image{};
    char error[256] = {};
    CHECK_EQ(van_pack_probe_dylib(VAN_PACK_PLATFORM_IOS, 9, 8192, "@rpath/p.dylib", &image, error, sizeof error), 0);
    CHECK(image.size > 0);
    van_pack_signature_info info{};
    CHECK(van_pack_signature_read(image.data, image.size, &info, error, sizeof error) != 0);   // unsigned
    CHECK(std::strstr(error, "none") != nullptr);
    van_pack_sign_options o{};
    o.identifier = "org.example.p";
    o.signing_time = 1800000000;
    CHECK_EQ(van_pack_sign(&image, &o, nullptr, error, sizeof error), 0);
    CHECK_EQ(van_pack_signature_read(image.data, image.size, &info, error, sizeof error), 0);
    CHECK_EQ(info.flags, std::uint32_t(2));
    CHECK_EQ(info.page_shift, std::uint32_t(14));
    CHECK_EQ(info.has_cms, 0);
    Bytes leaf = test::make_certificate({});
    int calls = 0;
    van_pack_identity id{leaf.data(), leaf.size(), fake_c_signer, &calls};
    CHECK_EQ(van_pack_sign(&image, &o, &id, error, sizeof error), 0);
    CHECK_EQ(calls, 1);
    CHECK_EQ(van_pack_signature_read(image.data, image.size, &info, error, sizeof error), 0);
    CHECK_EQ(info.flags, std::uint32_t(0));
    CHECK_EQ(info.has_cms, 1);
    // a leaf no bundled Apple CA issued: the C API (no chain parameter) refuses it
    test::CertSpec other;
    other.issuer = der::seq({der::set_of({der::seq({der::oid("2.5.4.3"), der::utf8("Not An Apple CA")})})});
    Bytes other_leaf = test::make_certificate(other);
    van_pack_identity other_id{other_leaf.data(), other_leaf.size(), fake_c_signer, &calls};
    CHECK(van_pack_sign(&image, &o, &other_id, error, sizeof error) != 0);
    CHECK(std::strstr(error, "not issued by a bundled Apple CA") != nullptr);
    CHECK_EQ(van_pack_signature_read(image.data, image.size, &info, error, sizeof error), 0);   // unchanged
    CHECK_EQ(info.has_cms, 1);
    CHECK_EQ(van_pack_probe_expected(9, 8192, 1), probe_expected(9, 8192, 1));
    CHECK_EQ(van_pack_probe_magic(), PROBE_MAGIC);
    van_pack_bytes_free(&image);
    CHECK(image.data == nullptr);
    o.identifier = nullptr;
    CHECK(van_pack_sign(&image, &o, nullptr, error, sizeof error) != 0);
    CHECK(van_pack_probe_dylib(3, 1, 1, "x", &image, error, sizeof error) != 0);
}

TEST(capi, certificate_and_profile)
{
    char error[256] = {};
    Bytes leaf = test::make_certificate({});
    van_pack_certificate *c = van_pack_certificate_parse(leaf.data(), leaf.size(), error, sizeof error);
    CHECK(c != nullptr);
    CHECK_EQ(std::string(van_pack_certificate_team_id(c)), std::string("TESTTEAM01"));
    CHECK_EQ(std::string(van_pack_certificate_common_name(c)), std::string("Apple Development: Probe Test (ABCDE12345)"));
    CHECK_EQ(std::string(van_pack_certificate_issuer_common_name(c)),
             std::string("Apple Worldwide Developer Relations Certification Authority"));
    CHECK_EQ(van_pack_certificate_not_after(c), std::int64_t(1798761600));
    CHECK_EQ(van_pack_certificate_rsa_bits(c), std::uint32_t(2048));
    CHECK_EQ(van_pack_certificate_apple_chain(c), 1);
    std::uint8_t sha[32];
    van_pack_certificate_sha256(c, sha);
    CHECK(std::memcmp(sha, Sha256::of(leaf).data(), 32) == 0);
    van_pack_certificate_free(c);
    CHECK(van_pack_certificate_parse(leaf.data(), 10, error, sizeof error) == nullptr);
    CHECK(error[0] != 0);

    std::string xml = test::make_profile_plist("TESTTEAM01", "2027-11-23T06:04:01Z", {leaf});
    Bytes cms = test::make_signed_content(Bytes(xml.begin(), xml.end()), false);
    van_pack_profile *p = van_pack_profile_parse(cms.data(), cms.size(), error, sizeof error);
    CHECK(p != nullptr);
    CHECK_EQ(std::string(van_pack_profile_team_id(p)), std::string("TESTTEAM01"));
    CHECK_EQ(van_pack_profile_expiration(p), der::unix_from_civil(2027, 11, 23, 6, 4, 1));
    CHECK_EQ(van_pack_profile_certificate_count(p), std::size_t(1));
    CHECK_EQ(van_pack_profile_has_certificate(p, sha), 1);
    CHECK_EQ(van_pack_profile_get_task_allow(p), 1);
    const std::uint8_t *der = nullptr;
    std::size_t len = 0;
    std::uint8_t sha2[32];
    CHECK_EQ(van_pack_profile_certificate(p, 0, &der, &len, sha2), 0);
    CHECK(len == leaf.size() && std::memcmp(der, leaf.data(), len) == 0);
    CHECK(van_pack_profile_certificate(p, 1, &der, &len, sha2) != 0);
    sha[0] ^= 1;
    CHECK_EQ(van_pack_profile_has_certificate(p, sha), 0);
    van_pack_profile_free(p);
}

#if defined(__APPLE__)
namespace {

struct SecKeyContext {
    SecKeyRef key = nullptr;
    bool use_digest = false;
};

// the app's callback: SecKeyCreateSignature with PKCS#1 v1.5 SHA-256, of the
// message or of its digest
int seckey_sign(void *ctx, const uint8_t *message, size_t message_len, const uint8_t digest[32], uint8_t *sig,
                size_t *sig_len)
{
    auto *c = static_cast<SecKeyContext *>(ctx);
    CFDataRef in = c->use_digest ? CFDataCreate(nullptr, digest, 32)
                                 : CFDataCreate(nullptr, message, CFIndex(message_len));
    CFErrorRef err = nullptr;
    CFDataRef out = SecKeyCreateSignature(c->key,
                                          c->use_digest ? kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA256
                                                        : kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256,
                                          in, &err);
    CFRelease(in);
    if (!out) {
        if (err)
            CFRelease(err);
        return 1;
    }
    size_t n = size_t(CFDataGetLength(out));
    if (n > *sig_len) {
        CFRelease(out);
        return 1;
    }
    std::memcpy(sig, CFDataGetBytePtr(out), n);
    *sig_len = n;
    CFRelease(out);
    return 0;
}

} // namespace

TEST(seckey, signature_verifies_with_security_framework)
{
    // an RSA 2048 key in memory (not in a keychain)
    int bits = 2048;
    CFNumberRef size = CFNumberCreate(nullptr, kCFNumberIntType, &bits);
    const void *keys[] = {kSecAttrKeyType, kSecAttrKeySizeInBits, kSecAttrIsPermanent};
    const void *vals[] = {kSecAttrKeyTypeRSA, size, kCFBooleanFalse};
    CFDictionaryRef attrs = CFDictionaryCreate(nullptr, keys, vals, 3, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CFErrorRef err = nullptr;
    SecKeyRef priv = SecKeyCreateRandomKey(attrs, &err);
    CFRelease(attrs);
    CFRelease(size);
    CHECK(priv != nullptr);
    SecKeyRef pub = SecKeyCopyPublicKey(priv);
    CFDataRef pub_data = SecKeyCopyExternalRepresentation(pub, nullptr);   // PKCS#1 RSAPublicKey
    CHECK(pub_data != nullptr);
    // the leaf carries this key's modulus
    Bytes pk(CFDataGetBytePtr(pub_data), CFDataGetBytePtr(pub_data) + CFDataGetLength(pub_data));
    CFRelease(pub_data);
    der::Reader kr(pk.data(), pk.size());
    der::Element seq, mod;
    CHECK(kr.expect(der::SEQUENCE, seq));
    der::Reader mr(seq);
    CHECK(mr.expect(der::INTEGER, mod));
    test::CertSpec spec;
    spec.rsa_modulus = mod.content();
    Bytes leaf = test::make_certificate(spec);

    for (bool digest : {false, true}) {
        SecKeyContext ctx{priv, digest};
        van_pack_bytes image{};
        char error[256] = {};
        CHECK_EQ(van_pack_probe_dylib(VAN_PACK_PLATFORM_IOS, 3, 4096, "@rpath/p.dylib", &image, error, sizeof error), 0);
        van_pack_sign_options o{};
        o.identifier = "org.example.p";
        o.signing_time = 1800000000;
        van_pack_identity id{leaf.data(), leaf.size(), seckey_sign, &ctx};
        CHECK_EQ(van_pack_sign(&image, &o, &id, error, sizeof error), 0);
        Bytes signed_image(image.data, image.data + image.size);
        van_pack_bytes_free(&image);
        sign::Signature sig;
        std::string e;
        CHECK_OK(sign::read_signature(signed_image, sig, e), e);
        // the SignerInfo's signature verifies over the DER SET of the attributes
        Bytes message = sign::cms_signed_attributes(sig.code_directory, 1800000000);
        der::Reader top(sig.cms.data(), sig.cms.size());
        der::Element ci = child(top, der::SEQUENCE);
        der::Reader cir(ci);
        child(cir, der::OID);
        der::Element e0 = child(cir, der::CONTEXT_0);
        der::Reader e0r(e0);
        der::Element sd = child(e0r, der::SEQUENCE);
        der::Reader s(sd);
        for (int i = 0; i < 4; i++) {
            der::Element skip;
            CHECK(s.next(skip));
        }
        der::Element infos = child(s, der::SET);
        der::Reader ir(infos);
        der::Element si = child(ir, der::SEQUENCE);
        der::Reader sr(si);
        for (int i = 0; i < 5; i++) {
            der::Element skip;
            CHECK(sr.next(skip));
        }
        der::Element sigval = child(sr, der::OCTET_STRING);
        CFDataRef m = CFDataCreate(nullptr, message.data(), CFIndex(message.size()));
        CFDataRef sv = CFDataCreate(nullptr, sigval.value, CFIndex(sigval.length));
        CHECK(SecKeyVerifySignature(pub, kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256, m, sv, nullptr));
        CFRelease(m);
        CFRelease(sv);
    }
    CFRelease(pub);
    CFRelease(priv);
}
#endif
