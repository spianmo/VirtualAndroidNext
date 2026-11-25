// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-adb-network: adb's authentication, the device's side
// (src/adb_auth.h).
//  - Messages: adb's framing, a stream split anywhere, a bad magic and data
//    over the bound refused (and nothing past the bound held).
//  - Keys: an adbkey.pub line of Security.framework's key, written out here
//    from Android's record, parsed back; malformed, non-canonical, wrong
//    size, even modulus and other exponents refused; the comment kept as
//    printable ASCII of at most 128 bytes; fingerprints of a fixed record
//    against values computed outside (MD5 as Android shows it, SHA-256).
//  - Signatures: a token signed by the key verifies, a changed token,
//    signature or key does not; the signature checked here with a bignum
//    is PKCS#1 v1.5 of the token as a SHA-1 digest (adb's scheme).
//  - The handshake: CNXN first, AUTH TOKEN after it; a trusted key's
//    signature lets it in; an unknown key: new tokens, then its public key
//    asked about; deny holds it; allow wants its signature with that key
//    (one by another key does not do, nor a public key alone); the token
//    limit; nothing else before the handshake ended.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "adb_auth.h"
#include "adb_network_support.h"
#include "check.h"

namespace an = van::runtime::adbnet;
using adb_test::Clock;
using adb_test::Key;
using namespace std::chrono_literals;

namespace {

std::string token_of(const an::Message& m) { return m.data; }

// ---- messages ----

TEST(messages)
{
    const an::Message a{an::kCnxn, 0x01000001, 4096, adb_test::cnxn_banner()};
    const an::Message b{an::kAuth, an::kAuthToken, 0, std::string(20, '\x7f')};
    const std::string bytes = an::encode(a) + an::encode(b);
    CHECK_EQ(bytes.size(), 2 * an::kHeaderSize + a.data.size() + b.data.size());
    // the checksum is the sum of the data's bytes, the magic the command's complement
    uint32_t sum = 0;
    for (char c : a.data) sum += static_cast<uint8_t>(c);
    CHECK_EQ(static_cast<uint8_t>(bytes[16]), sum & 0xff);
    CHECK_EQ(static_cast<uint8_t>(bytes[20]), (an::kCnxn ^ 0xffffffffu) & 0xff);
    for (size_t split = 1; split < bytes.size(); split += 7) {
        an::MessageReader r(an::kMaxHandshakeData);
        std::vector<an::Message> got;
        std::vector<std::string> raws;
        for (size_t at = 0; at < bytes.size();) {
            const size_t n = std::min({split, bytes.size() - at, std::max<size_t>(r.room(), 1)});
            r.feed(reinterpret_cast<const uint8_t*>(bytes.data() + at), n);
            at += n;
            an::Message m;
            std::string raw;
            while (r.next(m, &raw) == an::MessageReader::Result::Message) {
                got.push_back(m);
                raws.push_back(raw);
            }
        }
        REQUIRE(got.size() == 2);
        CHECK(got[0].command == an::kCnxn && got[0].arg0 == 0x01000001 && got[0].data == a.data);
        CHECK(got[1].command == an::kAuth && got[1].data == b.data);
        CHECK_EQ(raws[0], an::encode(a));
        CHECK(r.rest().empty());
    }
    {
        an::MessageReader r(an::kMaxHandshakeData);
        std::string bad = an::encode(a);
        bad[20] ^= 1;
        r.feed(reinterpret_cast<const uint8_t*>(bad.data()), bad.size());
        an::Message m;
        CHECK(r.next(m, nullptr) == an::MessageReader::Result::Bad);
        CHECK_EQ(r.room(), 0u);
    }
    {
        an::MessageReader r(64);
        const std::string big = an::encode(an::Message{an::kAuth, an::kAuthSignature, 0, std::string(65, 'x')});
        // the header alone: no room for its data, and it is bad
        CHECK_EQ(r.room(), an::kHeaderSize);
        r.feed(reinterpret_cast<const uint8_t*>(big.data()), an::kHeaderSize);
        CHECK_EQ(r.room(), 0u);
        an::Message m;
        CHECK(r.next(m, nullptr) == an::MessageReader::Result::Bad);
    }
}

// ---- keys ----

TEST(keys)
{
    Key key;
    an::PublicKey k;
    std::string comment, why;
    REQUIRE(an::parse_public_key(key.line("tester@test-host") + "\n", &k, &comment, &why));
    CHECK_EQ(comment, std::string("tester@test-host"));
    CHECK_EQ(k.exponent, key.e);
    CHECK(std::equal(k.modulus.begin(), k.modulus.end(), key.n.begin(), key.n.end()));
    CHECK_EQ(k.text(), key.text);
    // without a comment, with a NUL ending it (AUTH RSAPUBLICKEY's data)
    an::PublicKey k2;
    REQUIRE(an::parse_public_key(key.text + std::string(1, '\0') + "junk", &k2, &comment, &why));
    CHECK(comment.empty());
    CHECK(an::same_key(k, k2));
    Key other;
    an::PublicKey k3;
    REQUIRE(an::parse_public_key(other.text, &k3, nullptr, &why));
    CHECK(!an::same_key(k, k3));
    // the comment: printable ASCII, at most 128 bytes
    REQUIRE(an::parse_public_key(key.text + " us\x01" "er@h\xc3\xa9st\x7f", &k2, &comment, &why));
    CHECK_EQ(comment, std::string("us?er@h??st?"));
    REQUIRE(an::parse_public_key(key.text + " " + std::string(300, 'a'), &k2, &comment, &why));
    CHECK_EQ(comment.size(), an::kMaxComment);

    auto refused = [](const std::string& text) {
        std::string w;
        return !an::parse_public_key(text, nullptr, nullptr, &w) && !w.empty();
    };
    CHECK(refused(""));
    CHECK(refused("not base64 at all"));
    CHECK(refused(key.text.substr(0, key.text.size() - 4)));
    CHECK(refused(key.text + "AAAA"));
    std::string bad_char = key.text;
    bad_char[10] = '*';
    CHECK(refused(bad_char));
    // 524 bytes end in one '=': its two last bits must be zero
    std::string noncanonical = key.text;
    REQUIRE(noncanonical[noncanonical.size() - 1] == '=');
    noncanonical[noncanonical.size() - 2] = noncanonical[noncanonical.size() - 2] == 'A' ? 'B' : 'A';
    CHECK(refused(noncanonical));
    auto with = [&](size_t at, uint8_t v) {
        auto rec = key.record;
        rec[at] = v;
        return adb_test::base64(rec);
    };
    CHECK(refused(with(0, 65)));               // not 64 words
    CHECK(refused(with(8, key.record[8] & 0xfe)));  // an even modulus
    CHECK(refused(with(8 + 255, 0x7f)));       // not 2048 bits
    auto rec = key.record;
    rec[rec.size() - 4] = 5;
    rec[rec.size() - 3] = rec[rec.size() - 2] = rec[rec.size() - 1] = 0;
    CHECK(refused(adb_test::base64(rec)));     // exponent 5

    // fingerprints of a fixed record (values computed with Python's hashlib)
    const std::string fixed =
        "QAAAAHhWNBIDChEYHyYtNDtCSVBXXmVsc3qBiI+WnaSrsrnAx87V3OPq8fj/Bg0UGyIpMDc+RUxTWmFob3Z9hIuSmaCnrrW8w8rR2N/m7fT7AgkQFx4"
        "lLDM6QUhPVl1ka3J5gIeOlZyjqrG4v8bN1Nvi6fD3/gUMExohKC82PURLUllgZ251fIOKkZifpq20u8LJ0Nfe5ezz+gEIDxYdJCsyOUBHTlVcY2px"
        "eH+GjZSboqmwt77FzNPa4ejv9v0ECxIZICcuNTxDSlFYX2ZtdHuCiZCXnqWss7rByM/W3eTr8vkABw4VHCMqMTg/Rk1UW2JpcHd+hYyTmqGor7a9x"
        "MvS2eDn7vX8BRIfLDlGU2BteoeUoa67yNXi7/wJFiMwPUpXZHF+i5ilsr/M2ebzAA0aJzRBTltodYKPnKm2w9Dd6vcEER4rOEVSX2x5hpOgrbrH1O"
        "Hu+wgVIi88SVZjcH2Kl6SxvsvY5fL/DBkmM0BNWmd0gY6bqLXCz9zp9gMQHSo3RFFea3iFkp+sucbT4O36BxQhLjtIVWJvfImWo7C9ytfk8f4LGCU"
        "yP0xZZnOAjZqntMHO2+j1Ag8cKTZDUF1qd4SRnqu4xdLf7PkGEyAtOkdUYW57iJWir7zJ1uPw/QoXJDE+S1hlcn+MmaazwM3a5/QBDhsoNUJPXGl2"
        "g5CdqrfE0d7r+AEAAQA=";
    an::PublicKey f;
    REQUIRE(an::parse_public_key(fixed + " fixed@record", &f, nullptr, &why));
    CHECK_EQ(an::fingerprint_md5(f), std::string("07:53:32:69:91:DD:72:77:23:FF:8E:03:B7:ED:E8:86"));
    CHECK_EQ(an::fingerprint_sha256(f), std::string("d188acc8d2b27b03c08dbb200e6250fbd71b81275bbc302d2d48a2c63fe42cfd"));
    CHECK_EQ(f.text(), fixed);
}

// ---- signatures ----

TEST(signatures)
{
    Key key, other;
    an::PublicKey k, ko;
    REQUIRE(an::parse_public_key(key.text, &k, nullptr, nullptr));
    REQUIRE(an::parse_public_key(other.text, &ko, nullptr, nullptr));
    uint8_t token[an::kTokenSize];
    an::random_bytes(token, sizeof(token));
    const std::string t(reinterpret_cast<const char*>(token), sizeof(token));
    const std::string sig = key.sign(t);
    REQUIRE(sig.size() == an::kModulusBytes);
    CHECK(an::verify_signature(k, token, sizeof(token), sig));
    CHECK(!an::verify_signature(ko, token, sizeof(token), sig));
    std::string bent = sig;
    bent[100] ^= 0x10;
    CHECK(!an::verify_signature(k, token, sizeof(token), bent));
    uint8_t token2[an::kTokenSize];
    std::memcpy(token2, token, sizeof(token));
    token2[0] ^= 1;
    CHECK(!an::verify_signature(k, token2, sizeof(token2), sig));
    CHECK(!an::verify_signature(k, token, sizeof(token), sig.substr(1)));
    CHECK(!an::verify_signature(k, token, sizeof(token) - 1, sig));

    // the scheme, independently: sig^e mod n = 00 01 FF..FF 00 DigestInfo(SHA-1) token
    const auto n = adb_test::from_be(key.n.data(), key.n.size());
    const auto s = adb_test::from_be(reinterpret_cast<const uint8_t*>(sig.data()), sig.size());
    const auto m = adb_test::pow_mod(s, key.e, n);
    std::vector<uint8_t> em(256, 0xff);
    em[0] = 0;
    em[1] = 1;
    const uint8_t prefix[] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
    const size_t at = 256 - sizeof(prefix) - sizeof(token);
    em[at - 1] = 0;
    std::memcpy(em.data() + at, prefix, sizeof(prefix));
    std::memcpy(em.data() + at + sizeof(prefix), token, sizeof(token));
    CHECK(adb_test::compare(m, adb_test::from_be(em.data(), em.size())) == 0);
}

// ---- the handshake ----

struct Trusted {
    std::vector<an::PublicKey> keys;
    an::AuthSession session(unsigned max_tokens = 10)
    {
        return an::AuthSession(
            [this](const uint8_t* token, std::string_view sig, an::PublicKey* signer) {
                for (const auto& k : keys) {
                    if (an::verify_signature(k, token, an::kTokenSize, sig)) {
                        *signer = k;
                        return true;
                    }
                }
                return false;
            },
            [this](const an::PublicKey& key) {
                return std::any_of(keys.begin(), keys.end(), [&](const an::PublicKey& k) { return an::same_key(k, key); });
            },
            max_tokens);
    }
};

an::Message cnxn() { return an::Message{an::kCnxn, 0x01000001, 256 * 1024, adb_test::cnxn_banner()}; }
an::Message signature(const Key& key, const an::Message& token)
{
    return an::Message{an::kAuth, an::kAuthSignature, 0, key.sign(token_of(token))};
}
an::Message public_key(const Key& key)
{
    std::string data = key.line("tester@test-host");
    data.push_back('\0');
    return an::Message{an::kAuth, an::kAuthRsaPublicKey, 0, data};
}

an::AuthSession::Step feed(an::AuthSession& s, const an::Message& m) { return s.on_message(m, an::encode(m)); }

bool is_token(const an::AuthSession::Step& s)
{
    return s.kind == an::AuthSession::Step::Continue && s.send.size() == 1 && s.send[0].command == an::kAuth &&
           s.send[0].arg0 == an::kAuthToken && s.send[0].data.size() == an::kTokenSize;
}

TEST(handshake)
{
    Key known, unknown, thief;
    an::PublicKey kk;
    REQUIRE(an::parse_public_key(known.text, &kk, nullptr, nullptr));
    Trusted trusted{{kk}};
    {
        // a trusted key
        auto s = trusted.session();
        CHECK(feed(s, an::Message{an::kAuth, an::kAuthSignature, 0, std::string(256, 'x')}).kind ==
              an::AuthSession::Step::Fail);
    }
    {
        auto s = trusted.session();
        const auto t1 = feed(s, cnxn());
        REQUIRE(is_token(t1));
        CHECK_EQ(s.cnxn(), an::encode(cnxn()));
        const auto in = feed(s, signature(known, t1.send[0]));
        CHECK(in.kind == an::AuthSession::Step::Accept);
        CHECK(s.by_trusted_key());
        CHECK(an::same_key(s.signer(), kk));
    }
    {
        // unknown: a new token, its public key, deny
        auto s = trusted.session();
        const auto t1 = feed(s, cnxn());
        const auto t2 = feed(s, signature(unknown, t1.send[0]));
        REQUIRE(is_token(t2));
        CHECK(t2.send[0].data != t1.send[0].data);
        const auto ask = feed(s, public_key(unknown));
        REQUIRE(ask.kind == an::AuthSession::Step::Ask);
        CHECK_EQ(s.asked().text(), unknown.text);
        CHECK_EQ(s.comment(), std::string("tester@test-host"));
        // while the user decides: its AUTH is taken, nothing else
        CHECK(feed(s, public_key(unknown)).kind == an::AuthSession::Step::Continue);
        CHECK(s.answer(an::Answer::Deny).kind == an::AuthSession::Step::Hold);
        CHECK(feed(s, signature(unknown, t2.send[0])).kind == an::AuthSession::Step::Continue);
        CHECK(feed(s, cnxn()).kind == an::AuthSession::Step::Fail);
    }
    {
        // allowed once: the computer signs with that key
        auto s = trusted.session();
        const auto t1 = feed(s, cnxn());
        feed(s, signature(unknown, t1.send[0]));
        REQUIRE(feed(s, public_key(unknown)).kind == an::AuthSession::Step::Ask);
        const auto proof = s.answer(an::Answer::AllowOnce);
        REQUIRE(is_token(proof));
        const auto in = feed(s, signature(unknown, proof.send[0]));
        CHECK(in.kind == an::AuthSession::Step::Accept);
        CHECK(!s.by_trusted_key());
        CHECK(s.allowed() == an::Answer::AllowOnce);
        CHECK(an::same_key(s.signer(), s.asked()));
    }
    {
        // allowed, but the computer holds not that key's private key: tokens
        // until the limit, never in
        auto s = trusted.session(6);
        const auto t1 = feed(s, cnxn());
        auto last = feed(s, signature(thief, t1.send[0]));
        REQUIRE(feed(s, public_key(unknown)).kind == an::AuthSession::Step::Ask);
        last = s.answer(an::Answer::AllowAlways);
        int rounds = 0;
        while (is_token(last) && rounds < 20) {
            last = feed(s, rounds % 2 ? public_key(unknown) : signature(thief, last.send[0]));
            if (last.kind == an::AuthSession::Step::Continue && last.send.empty()) break;
            rounds++;
        }
        CHECK(last.kind == an::AuthSession::Step::Fail);
        CHECK_EQ(s.tokens(), 6u);
    }
    {
        // a trusted public key without its signature is not asked about: it must sign
        auto s = trusted.session(3);
        feed(s, cnxn());
        CHECK(is_token(feed(s, public_key(known))));
        CHECK(is_token(feed(s, public_key(known))));
        CHECK(feed(s, public_key(known)).kind == an::AuthSession::Step::Fail);
    }
    {
        auto s = trusted.session();
        feed(s, cnxn());
        CHECK(feed(s, an::Message{0x4e45504f, 1, 0, "shell:id"}).kind == an::AuthSession::Step::Fail);
    }
    {
        auto s = trusted.session();
        feed(s, cnxn());
        CHECK(feed(s, an::Message{an::kAuth, an::kAuthRsaPublicKey, 0, "garbage"}).kind ==
              an::AuthSession::Step::Fail);
    }
    {
        auto s = trusted.session();
        CHECK(s.answer(an::Answer::AllowOnce).kind == an::AuthSession::Step::Fail);
    }
}

}  // namespace
