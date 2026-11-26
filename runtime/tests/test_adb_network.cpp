// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-adb-network: adb on the network (src/adb_auth.h,
// src/adb_network.h).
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
//    (one by another key does not do, a trusted one neither, nor a public
//    key alone); the token limit; nothing else before the handshake ended.
//  - The listener with fake computers in front of a fake adbd: a trusted
//    key in without a question, its CNXN replayed byte for byte, a shell
//    command through it; an unknown key asked about (fingerprint, comment,
//    peer), allowed once (asked again the next time), allowed always (not
//    asked again, then disconnected when its key is no longer trusted);
//    denied: held without an answer, its address refused for the block
//    time; a public key whose private key the computer lacks never reaches
//    adbd; bad signatures up to the limit; truncated, oversized and
//    malformed messages; the handshake's timeout; a question without an
//    answer (EXPIRED, its address refused as after a denial); the
//    connection limit; no run (no upstream); this host's own address; one
//    question at a time (another computer waits for its turn, then is
//    asked and let in; a second of one address refused); the computers in
//    (connections(): how each got in, its fingerprint and name) and the
//    user's disconnect(); stop() ending a question; an adbd that stops
//    reading (the computer held back, the relay's bound against the
//    sockets' measured buffers, no spinning once the computer hung up); an
//    adb forward that does not take the connection (a full accept queue:
//    the listener serves others meanwhile, the connection ends at the
//    handshake's timeout); the next free port and start()'s failures by
//    kind (ports, address, keys).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <thread>
#include <vector>

#include "adb_auth.h"
#include "adb_network.h"
#include "adb_network_support.h"
#include "check.h"

namespace an = van::runtime::adbnet;
using adb_test::Clock;
using adb_test::Key;
using namespace std::chrono_literals;

namespace {

std::string token_of(const an::Message& m) { return m.data; }

// pred becomes true within timeout (polled)
bool eventually(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 3s)
{
    const auto deadline = Clock::now() + timeout;
    while (!pred()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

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
        // allowed: only the allowed key's signature proves it, not a
        // trusted key's (that would let in, and remember, a key nobody proved)
        auto s = trusted.session();
        const auto t1 = feed(s, cnxn());
        feed(s, signature(unknown, t1.send[0]));
        REQUIRE(feed(s, public_key(unknown)).kind == an::AuthSession::Step::Ask);
        const auto proof = s.answer(an::Answer::AllowAlways);
        REQUIRE(is_token(proof));
        const auto by_trusted = feed(s, signature(known, proof.send[0]));
        CHECK(is_token(by_trusted));
        REQUIRE(by_trusted.kind == an::AuthSession::Step::Continue && !by_trusted.send.empty());
        const auto in = feed(s, signature(unknown, by_trusted.send[0]));
        CHECK(in.kind == an::AuthSession::Step::Accept);
        CHECK(!s.by_trusted_key());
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

// ---- the listener ----

// What the listener's callbacks saw
struct Events {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<an::KeyRequest> requests;
    std::vector<std::pair<uint64_t, an::RequestEnd>> ended;
    std::vector<std::string> log;
    std::function<void(const an::KeyRequest&)> on_request;

    bool wait(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 5s)
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, timeout, pred);
    }
};

struct Rig {
    adb_test::FakeAdbd adbd;
    Events ev;
    std::unique_ptr<an::Listener> listener;
    std::atomic<bool> running{true};

    explicit Rig(const std::function<void(an::Listener::Options&)>& tune = {})
    {
        an::Listener::Options o;
        o.address = "127.0.0.1";
        o.first_port = 0;
        o.refuse_this_host = false;
        o.upstream_port = [this] { return running ? adbd.port() : uint16_t{0}; };
        o.handshake_timeout = 2s;
        o.decision_timeout = 3s;
        o.hold_timeout = 2s;
        o.block_time = 500ms;
        o.key_request = [this](const an::KeyRequest& r) {
            std::function<void(const an::KeyRequest&)> f;
            {
                std::lock_guard lock(ev.mu);
                ev.requests.push_back(r);
                f = ev.on_request;
            }
            ev.cv.notify_all();
            if (f) f(r);
        };
        o.request_ended = [this](uint64_t id, an::RequestEnd end) {
            {
                std::lock_guard lock(ev.mu);
                ev.ended.emplace_back(id, end);
            }
            ev.cv.notify_all();
        };
        o.log = [this](const std::string& line) {
            std::lock_guard lock(ev.mu);
            ev.log.push_back(line);
            std::fprintf(stderr, "  %s\n", line.c_str());
        };
        if (tune) tune(o);
        std::string why;
        listener = an::Listener::start(o, &why);
        if (!listener) std::fprintf(stderr, "start: %s\n", why.c_str());
    }
    uint16_t port() const { return listener->info().port; }
    void answer_with(an::Answer a)
    {
        std::lock_guard lock(ev.mu);
        ev.on_request = [this, a](const an::KeyRequest& r) { listener->answer(r.id, a); };
    }
    size_t requests()
    {
        std::lock_guard lock(ev.mu);
        return ev.requests.size();
    }
};

// A computer: its keys in order (the first is its user key, sent as its
// public key once none was accepted), as adb's client does it
struct Computer {
    int fd = -1;
    an::MessageReader reader{1 << 20};
    explicit Computer(uint16_t port) : fd(adb_test::connect_to(port)) {}
    ~Computer()
    {
        if (fd >= 0) ::close(fd);
    }
    bool send(const an::Message& m) { return adb_test::send_all(fd, an::encode(m)); }
    int read(an::Message& m, std::chrono::milliseconds t = 5s) { return adb_test::read_message(fd, m, t, reader); }

    // CNXN, then each key's signature, then the first key's public key, and
    // signatures again for every later token; true once adbd's CNXN came
    bool connect(const std::vector<const Key*>& keys, const Key* announce = nullptr)
    {
        if (!send(cnxn())) return false;
        size_t next = 0;
        for (int i = 0; i < 40; i++) {
            an::Message m;
            if (read(m) != 1) return false;
            if (m.command == an::kCnxn) return true;
            if (m.command != an::kAuth || m.arg0 != an::kAuthToken) return false;
            if (next < keys.size()) {
                if (!send(signature(*keys[next++], m))) return false;
            } else {
                next = 0;
                if (!send(public_key(announce ? *announce : *keys[0]))) return false;
            }
        }
        return false;
    }

    // a legacy shell command through adbd
    std::string shell(const std::string& command)
    {
        std::string open = "shell:" + command;
        open.push_back('\0');
        if (!send(an::Message{0x4e45504f, 1, 0, open})) return "";
        std::string out;
        for (int i = 0; i < 10; i++) {
            an::Message m;
            if (read(m) != 1) break;
            if (m.command == 0x45545257) out += m.data;
            if (m.command == 0x45534c43) break;
        }
        return out;
    }
};

TEST(listener_trusted_key)
{
    Key key;
    Rig rig([&](an::Listener::Options& o) { o.trusted_keys = {key.line()}; });
    REQUIRE(rig.listener);
    Computer c(rig.port());
    REQUIRE(c.connect({&key}));
    CHECK_EQ(c.shell("getprop ro.build.version.sdk"), std::string("37\n"));
    CHECK_EQ(rig.requests(), 0u);
    const auto first = rig.adbd.first_messages();
    REQUIRE(first.size() == 1);
    CHECK_EQ(first[0], an::encode(cnxn()));  // replayed as it came
    REQUIRE(eventually([&] { return rig.listener->info().connections == 1; }));
    CHECK_EQ(rig.listener->info().accepted, 1u);
}

TEST(listener_allow_once)
{
    Key key, other;
    Rig rig;
    rig.answer_with(an::Answer::AllowOnce);
    {
        Computer c(rig.port());
        // two keys: neither trusted; its first key is asked about
        REQUIRE(c.connect({&key, &other}));
        CHECK_EQ(c.shell("getprop ro.build.version.sdk"), std::string("37\n"));
    }
    REQUIRE(rig.ev.wait([&] { return !rig.ev.ended.empty(); }));
    {
        std::lock_guard lock(rig.ev.mu);
        REQUIRE(rig.ev.requests.size() == 1);
        const an::KeyRequest& r = rig.ev.requests[0];
        CHECK_EQ(r.key, key.text);
        CHECK_EQ(r.comment, std::string("tester@test-host"));
        CHECK_EQ(r.fingerprint_md5.size(), 47u);
        CHECK_EQ(r.fingerprint_sha256.size(), 64u);
        CHECK(r.peer.rfind("127.0.0.1:", 0) == 0);
        CHECK(rig.ev.ended[0] == std::make_pair(r.id, an::RequestEnd::Connected));
    }
    // once: asked again the next time
    Computer c2(rig.port());
    REQUIRE(c2.connect({&key}));
    CHECK_EQ(rig.requests(), 2u);
}

TEST(listener_allow_always_and_revoke)
{
    Key key;
    Rig rig;
    rig.answer_with(an::Answer::AllowAlways);
    auto c = std::make_unique<Computer>(rig.port());
    REQUIRE(c->connect({&key}));
    CHECK_EQ(rig.requests(), 1u);
    // trusted now: in without a question
    Computer c2(rig.port());
    REQUIRE(c2.connect({&key}));
    CHECK_EQ(rig.requests(), 1u);
    CHECK_EQ(c2.shell("getprop ro.build.version.sdk"), std::string("37\n"));
    // no longer trusted: both are disconnected, and it is asked again
    std::string why;
    REQUIRE(rig.listener->set_trusted({}, &why));
    CHECK(adb_test::closed_within(c->fd, 3s));
    CHECK(adb_test::closed_within(c2.fd, 3s));
    rig.answer_with(an::Answer::Deny);
    Computer c3(rig.port());
    CHECK(!c3.connect({&key}));
    CHECK_EQ(rig.requests(), 2u);
    // a bad trusted key changes nothing
    CHECK(!rig.listener->set_trusted({"not a key"}, &why));
    CHECK(!why.empty());
}

TEST(listener_deny)
{
    Key key;
    Rig rig;
    rig.answer_with(an::Answer::Deny);
    Computer c(rig.port());
    REQUIRE(c.send(cnxn()));
    an::Message m;
    REQUIRE(c.read(m) == 1);
    REQUIRE(c.send(public_key(key)));
    REQUIRE(rig.ev.wait([&] { return !rig.ev.ended.empty(); }));
    {
        std::lock_guard lock(rig.ev.mu);
        CHECK(rig.ev.ended[0].second == an::RequestEnd::Denied);
    }
    // held: no answer, still open
    CHECK(c.read(m, 300ms) == -1);
    CHECK(eventually([&] { return rig.listener->info().handshakes == 1; }));
    // its address is refused meanwhile, then taken again
    {
        Computer again(rig.port());
        CHECK(adb_test::closed_within(again.fd, 2s));
    }
    std::this_thread::sleep_for(600ms);
    {
        Computer again(rig.port());
        REQUIRE(again.send(cnxn()));
        an::Message t;
        CHECK(again.read(t, 2s) == 1 && t.command == an::kAuth);
    }
    // and the held one ends at its timeout
    CHECK(adb_test::closed_within(c.fd, 4s));
    CHECK_EQ(rig.adbd.connections(), 0u);
}

TEST(listener_public_key_without_private_key)
{
    Key victim, thief;
    Rig rig;
    rig.answer_with(an::Answer::AllowAlways);
    Computer c(rig.port());
    // it signs with its own key, announces the victim's public key
    CHECK(!c.connect({&thief}, &victim));
    REQUIRE(rig.ev.wait([&] { return !rig.ev.ended.empty(); }));
    {
        std::lock_guard lock(rig.ev.mu);
        CHECK(rig.ev.ended[0].second == an::RequestEnd::Gone);
    }
    CHECK_EQ(rig.adbd.connections(), 0u);
    CHECK_EQ(rig.listener->info().accepted, 0u);
}

TEST(listener_bad_signatures)
{
    Rig rig([](an::Listener::Options& o) { o.max_tokens = 4; });
    Computer c(rig.port());
    REQUIRE(c.send(cnxn()));
    int tokens = 0;
    for (int i = 0; i < 10; i++) {
        an::Message m;
        if (c.read(m, 2s) != 1) break;
        tokens++;
        c.send(an::Message{an::kAuth, an::kAuthSignature, 0, std::string(256, static_cast<char>(i))});
    }
    CHECK_EQ(tokens, 4);
    CHECK(adb_test::closed_within(c.fd, 2s));
    CHECK_EQ(rig.adbd.connections(), 0u);
    CHECK(rig.listener->info().refused >= 1u);
}

TEST(listener_malformed)
{
    Rig rig([](an::Listener::Options& o) {
        o.handshake_timeout = 400ms;
        o.failures_allowed = 100;
    });
    {
        // a truncated message, then silence: the handshake's timeout
        Computer c(rig.port());
        const std::string m = an::encode(cnxn());
        REQUIRE(adb_test::send_all(c.fd, m.substr(0, 30)));
        const auto t0 = Clock::now();
        CHECK(adb_test::closed_within(c.fd, 3s));
        CHECK(Clock::now() - t0 >= 300ms);
    }
    {
        // data over the bound: closed at once
        Computer c(rig.port());
        std::string m = an::encode(an::Message{an::kCnxn, 1, 1, std::string(10, 'x')});
        const uint32_t big = 1 << 20;
        std::memcpy(&m[12], &big, 4);
        REQUIRE(adb_test::send_all(c.fd, m.substr(0, an::kHeaderSize)));
        const auto t0 = Clock::now();
        CHECK(adb_test::closed_within(c.fd, 3s));
        CHECK(Clock::now() - t0 < 300ms);
    }
    {
        // a bad magic
        Computer c(rig.port());
        std::string m = an::encode(cnxn());
        m[21] ^= 0x40;
        REQUIRE(adb_test::send_all(c.fd, m));
        CHECK(adb_test::closed_within(c.fd, 1s));
    }
    {
        // nothing at all
        Computer c(rig.port());
        CHECK(adb_test::closed_within(c.fd, 3s));
    }
    CHECK_EQ(rig.adbd.connections(), 0u);
}

TEST(listener_answer_timeout)
{
    Key key;
    Rig rig([](an::Listener::Options& o) {
        o.decision_timeout = 500ms;
        o.block_time = 1500ms;
    });
    Computer c(rig.port());
    CHECK(!c.connect({&key}));
    REQUIRE(rig.ev.wait([&] { return !rig.ev.ended.empty(); }));
    {
        std::lock_guard lock(rig.ev.mu);
        CHECK(rig.ev.ended[0].second == an::RequestEnd::Expired);
        // answering it afterwards does nothing
        CHECK(!rig.listener->answer(rig.ev.requests[0].id, an::Answer::AllowOnce));
    }
    // a question left without an answer counts as a denial: its address is
    // refused for the block time, so one computer cannot keep the question
    // busy by asking again and again
    {
        Computer again(rig.port());
        CHECK(adb_test::closed_within(again.fd, 1s));
    }
    CHECK_EQ(rig.requests(), 1u);
}

// One question at a time: another unknown computer waits for its turn and
// is asked once the question before it ended
TEST(listener_queue)
{
    Key a, b;
    Rig rig([](an::Listener::Options& o) {
        o.questions_per_address = 2;  // both computers are at 127.0.0.1
        o.failures_allowed = 100;
    });
    {
        std::lock_guard lock(rig.ev.mu);
        rig.ev.on_request = [&](const an::KeyRequest& r) {
            if (r.key == b.text) rig.listener->answer(r.id, an::Answer::AllowOnce);
        };
    }
    Computer first(rig.port());
    REQUIRE(first.send(cnxn()));
    an::Message m;
    REQUIRE(first.read(m) == 1);
    REQUIRE(first.send(public_key(a)));
    REQUIRE(rig.ev.wait([&] { return rig.ev.requests.size() == 1; }));
    uint64_t first_id = 0;
    {
        std::lock_guard lock(rig.ev.mu);
        first_id = rig.ev.requests[0].id;
    }
    Computer second(rig.port());
    std::atomic<bool> in{false};
    std::thread t([&] { in = second.connect({&b}); });
    std::this_thread::sleep_for(400ms);
    CHECK_EQ(rig.requests(), 1u);  // waiting, not refused, and not asked yet
    CHECK(rig.listener->answer(first_id, an::Answer::Deny));
    t.join();
    CHECK(in.load());
    CHECK_EQ(rig.requests(), 2u);
    CHECK_EQ(second.shell("getprop ro.build.version.sdk"), std::string("37\n"));
}

// The computers in, as connections(), and the user's disconnect()
TEST(listener_connections_and_disconnect)
{
    Key trusted, once;
    std::atomic<int> changes{0};
    Rig rig([&](an::Listener::Options& o) {
        o.trusted_keys = {trusted.line()};
        o.changed = [&] { changes++; };
    });
    rig.answer_with(an::Answer::AllowOnce);
    Computer a(rig.port());
    REQUIRE(a.connect({&trusted}));
    Computer b(rig.port());
    REQUIRE(b.connect({&once}));
    REQUIRE(eventually([&] { return rig.listener->connections().size() == 2; }));
    const auto live = rig.listener->connections();
    CHECK(live[0].entry == an::Entry::TrustedKey);
    CHECK(live[0].comment.empty());
    CHECK(live[0].peer.rfind("127.0.0.1:", 0) == 0);
    CHECK(live[1].entry == an::Entry::AllowedOnce);
    CHECK_EQ(live[1].comment, std::string("tester@test-host"));
    an::PublicKey k;
    REQUIRE(an::parse_public_key(once.text, &k, nullptr, nullptr));
    CHECK_EQ(live[1].fingerprint_md5, an::fingerprint_md5(k));
    CHECK(live[0].id != live[1].id);
    CHECK(changes.load() >= 2);
    // the user ends b's connection: b alone
    CHECK(rig.listener->disconnect(live[1].id));
    CHECK(adb_test::closed_within(b.fd, 2s));
    REQUIRE(eventually([&] { return rig.listener->connections().size() == 1; }));
    CHECK_EQ(a.shell("getprop ro.build.version.sdk"), std::string("37\n"));
    CHECK(!rig.listener->disconnect(live[1].id));
    CHECK(!rig.listener->disconnect(999999));
}

TEST(listener_limits)
{
    Key key, key2;
    Rig rig([](an::Listener::Options& o) {
        o.max_handshakes = 3;
        o.max_connections = 4;
        o.failures_allowed = 100;
    });
    std::vector<std::unique_ptr<Computer>> idle;
    for (int i = 0; i < 3; i++) idle.push_back(std::make_unique<Computer>(rig.port()));
    REQUIRE(eventually([&] { return rig.listener->info().handshakes == 3; }));
    {
        Computer extra(rig.port());
        CHECK(adb_test::closed_within(extra.fd, 2s));
    }
    idle.clear();
    REQUIRE(eventually([&] { return rig.listener->info().handshakes == 0; }));

    // one question per address: a second unknown computer of its address
    // meanwhile is refused
    Computer first(rig.port());
    REQUIRE(first.send(cnxn()));
    an::Message m;
    REQUIRE(first.read(m) == 1);
    REQUIRE(first.send(public_key(key)));
    REQUIRE(rig.ev.wait([&] { return rig.ev.requests.size() == 1; }));
    Computer second(rig.port());
    CHECK(!second.connect({&key2}));
    CHECK_EQ(rig.requests(), 1u);
    // stop() ends the question in progress before it returns
    rig.listener->stop();
    std::lock_guard lock(rig.ev.mu);
    REQUIRE(rig.ev.ended.size() == 1);
    CHECK(rig.ev.ended[0].second == an::RequestEnd::Gone);
}

TEST(listener_refusals)
{
    Key key;
    {
        // no run: refused before any question
        Rig rig([&](an::Listener::Options& o) { o.trusted_keys = {key.line()}; });
        rig.running = false;
        Computer c(rig.port());
        CHECK(adb_test::closed_within(c.fd, 2s));
        CHECK_EQ(rig.requests(), 0u);
    }
    {
        // this host's own address
        Rig rig([&](an::Listener::Options& o) {
            o.refuse_this_host = true;
            o.trusted_keys = {key.line()};
        });
        Computer c(rig.port());
        CHECK(adb_test::closed_within(c.fd, 2s));
        CHECK_EQ(rig.adbd.connections(), 0u);
    }
    {
        // without anyone to ask: denied (held until its time ran out)
        Rig rig([](an::Listener::Options& o) {
            o.key_request = nullptr;
            o.hold_timeout = 300ms;
        });
        Computer c(rig.port());
        CHECK(!c.connect({&key}));
        CHECK_EQ(rig.requests(), 0u);
        CHECK_EQ(rig.adbd.connections(), 0u);
    }
}

// The bytes waiting in a socket's receive (SO_NREAD) or send (SO_NWRITE) buffer
size_t queued(int fd, int which)
{
    int n = 0;
    socklen_t len = sizeof(n);
    return ::getsockopt(fd, SOL_SOCKET, which, &n, &len) == 0 && n > 0 ? static_cast<size_t>(n) : 0;
}

uint16_t port_of(int fd, bool peer)
{
    sockaddr_in a{};
    socklen_t len = sizeof(a);
    const int r = peer ? ::getpeername(fd, reinterpret_cast<sockaddr*>(&a), &len)
                       : ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    return r == 0 && a.sin_family == AF_INET ? ntohs(a.sin_port) : 0;
}

// This process's connected socket from local to peer (the listener's own
// sockets, found by their ports); -1: none
int socket_between(uint16_t local, uint16_t peer)
{
    const int max = std::min(::getdtablesize(), 1 << 16);
    for (int fd = 0; fd < max; fd++) {
        if (port_of(fd, false) == local && port_of(fd, true) == peer) return fd;
    }
    return -1;
}

// An adbd that takes the connection and never reads: the computer is held
// back (less goes than the four sockets' buffers on the way, each at most
// kern.ipc.maxsockbuf, and the relay's can hold), and of what went, what
// those sockets' buffers do not hold (measured: autotuning grows them to
// megabytes) is in the relay's buffer, at most relay_buffer. The computer
// then hangs up, and the listener waits without spinning (its CPU time
// over a second) until the connection ends at the listener's stop
TEST(listener_stalled_adbd)
{
    const int up = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::bind(up, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0 && ::listen(up, 4) == 0);
    socklen_t len = sizeof(sa);
    ::getsockname(up, reinterpret_cast<sockaddr*>(&sa), &len);
    const uint16_t up_port = ntohs(sa.sin_port);

    Key key;
    an::Listener::Options o;
    o.address = "127.0.0.1";
    o.first_port = 0;
    o.refuse_this_host = false;
    o.trusted_keys = {key.line()};
    o.upstream_port = [up_port] { return up_port; };
    o.relay_buffer = 64 * 1024;
    std::string why;
    auto l = an::Listener::start(o, &why);
    REQUIRE(l);
    Computer c(l->info().port);
    REQUIRE(c.send(cnxn()));
    an::Message t;
    REQUIRE(c.read(t) == 1);
    REQUIRE(c.send(signature(key, t)));
    REQUIRE(eventually([&] { return l->info().connections == 1; }));
    pollfd p{up, POLLIN, 0};
    REQUIRE(::poll(&p, 1, 3000) == 1);
    const int adbd = ::accept(up, nullptr, nullptr);
    REQUIRE(adbd >= 0);
    const int from_computer = socket_between(l->info().port, port_of(c.fd, false));
    const int to_adbd = socket_between(port_of(adbd, true), up_port);
    REQUIRE(from_computer >= 0 && to_adbd >= 0);

    // fill it for 500 ms with sends that do not wait (the socket's own
    // O_NONBLOCK: Darwin's send() waits with MSG_DONTWAIT), up to more than
    // the four sockets' buffers and the relay's can hold
    uint32_t maxsockbuf = 0;
    size_t size = sizeof(maxsockbuf);
    REQUIRE(::sysctlbyname("kern.ipc.maxsockbuf", &maxsockbuf, &size, nullptr, 0) == 0 && maxsockbuf > 0);
    const size_t limit = 4 * size_t{maxsockbuf} + o.relay_buffer;
    ::fcntl(c.fd, F_SETFL, ::fcntl(c.fd, F_GETFL) | O_NONBLOCK);
    const std::string chunk(16384, 'x');
    size_t sent = 0;
    const auto end = Clock::now() + 500ms;
    while (sent < limit && Clock::now() < end) {
        const ssize_t n = ::send(c.fd, chunk.data(), std::min(chunk.size(), limit - sent), 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        REQUIRE(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR));
        pollfd w{c.fd, POLLOUT, 0};
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
        ::poll(&w, 1, static_cast<int>(std::clamp<long long>(left + 1, 1, 500)));
    }
    // the sockets' buffers read in the bytes' direction: a byte moving on
    // meanwhile is counted twice at most, one counted in none was in the
    // relay's buffer when the listener's receive buffer was read
    size_t kernel = queued(c.fd, SO_NWRITE);
    kernel += queued(from_computer, SO_NREAD);
    kernel += queued(to_adbd, SO_NWRITE);
    kernel += queued(adbd, SO_NREAD);
    const size_t forwarded = an::encode(cnxn()).size() + sent;  // its CNXN replayed, then the flood
    std::fprintf(stderr, "  sent %zu, in the sockets' buffers %zu, in the relay's at most %zu\n", sent, kernel,
                 forwarded > kernel ? forwarded - kernel : 0);
    CHECK(sent > o.relay_buffer);
    CHECK(sent < limit);  // held back: not all of it went
    CHECK(forwarded <= kernel + o.relay_buffer);
    ::shutdown(c.fd, SHUT_RDWR);
    auto cpu = [] {
        rusage u{};
        ::getrusage(RUSAGE_SELF, &u);
        return u.ru_utime.tv_sec + u.ru_stime.tv_sec + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
    };
    const double before = cpu();
    std::this_thread::sleep_for(1s);
    const double used = cpu() - before;
    std::fprintf(stderr, "  CPU time over 1 s with adbd stalled: %.3f s\n", used);
    CHECK(used < 0.3);
    l->stop();
    CHECK_EQ(l->info().connections, 0u);
    ::close(adbd);
    ::close(up);
}

// An adb forward whose accept queue is full: the connection to it waits
// (Connecting) without holding up the listener's thread: another computer
// gets its token meanwhile, the waiting one is closed at the handshake's
// timeout, and stop() returns at once
TEST(listener_stalled_forward)
{
    const int up = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::bind(up, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0 && ::listen(up, 1) == 0);
    socklen_t len = sizeof(sa);
    ::getsockname(up, reinterpret_cast<sockaddr*>(&sa), &len);
    const uint16_t up_port = ntohs(sa.sin_port);
    // its queue filled by connections nobody accepts, until one waits
    std::vector<int> fillers;
    bool full = false;
    for (int i = 0; i < 16 && !full; i++) {
        const int f = ::socket(AF_INET, SOCK_STREAM, 0);
        ::fcntl(f, F_SETFL, ::fcntl(f, F_GETFL) | O_NONBLOCK);
        fillers.push_back(f);
        if (::connect(f, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0) continue;
        pollfd p{f, POLLOUT, 0};
        full = ::poll(&p, 1, 200) == 0;
    }
    REQUIRE(full);

    Key key;
    an::Listener::Options o;
    o.address = "127.0.0.1";
    o.first_port = 0;
    o.refuse_this_host = false;
    o.trusted_keys = {key.line()};
    o.upstream_port = [up_port] { return up_port; };
    o.handshake_timeout = 1s;
    std::string why;
    auto l = an::Listener::start(o, &why);
    REQUIRE(l);
    Computer a(l->info().port);
    REQUIRE(a.send(cnxn()));
    an::Message t;
    REQUIRE(a.read(t) == 1);
    REQUIRE(a.send(signature(key, t)));
    std::this_thread::sleep_for(100ms);
    // another computer is served meanwhile
    const auto t0 = Clock::now();
    Computer b(l->info().port);
    REQUIRE(b.send(cnxn()));
    an::Message tb;
    CHECK(b.read(tb, 500ms) == 1 && tb.command == an::kAuth);
    CHECK(Clock::now() - t0 < 500ms);
    // the waiting one ends at the handshake's timeout
    CHECK(adb_test::closed_within(a.fd, 3s));
    const auto t1 = Clock::now();
    l->stop();
    CHECK(Clock::now() - t1 < 500ms);
    for (int f : fillers) ::close(f);
    ::close(up);
}

TEST(listener_ports)
{
    // the next free port of the range
    an::Listener::Options o;
    o.address = "127.0.0.1";
    o.first_port = 0;
    std::string why;
    auto a = an::Listener::start(o, &why);
    REQUIRE(a);
    const uint16_t taken = a->info().port;
    o.first_port = taken;
    o.last_port = static_cast<uint16_t>(taken + 1);
    auto b = an::Listener::start(o, &why);
    if (b) {
        CHECK_EQ(b->info().port, static_cast<uint16_t>(taken + 1));
    } else {
        std::fprintf(stderr, "  (port %u taken by another process: %s)\n", taken + 1, why.c_str());
    }
    o.last_port = taken;
    an::StartError code = an::StartError::None;
    CHECK(!an::Listener::start(o, &why, &code));
    CHECK(why.find("cannot listen") != std::string::npos);
    CHECK(code == an::StartError::Ports);
    o.address = "not-an-address";
    CHECK(!an::Listener::start(o, &why, &code));
    CHECK(code == an::StartError::Other);
    // not one of this host's addresses (TEST-NET-1)
    o.address = "192.0.2.1";
    o.first_port = 0;
    CHECK(!an::Listener::start(o, &why, &code));
    CHECK(code == an::StartError::Address);
    o.address = "127.0.0.1";
    o.trusted_keys = {"garbage"};
    CHECK(!an::Listener::start(o, &why, &code));
    CHECK(code == an::StartError::Keys);
    // more than max_trusted_keys
    std::vector<Key> many(3);
    o.trusted_keys = {many[0].line(), many[1].line(), many[2].line()};
    o.max_trusted_keys = 2;
    CHECK(!an::Listener::start(o, &why, &code));
    CHECK(code == an::StartError::Keys);
}

}  // namespace
