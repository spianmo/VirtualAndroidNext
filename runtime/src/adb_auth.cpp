// SPDX-License-Identifier: GPL-2.0-or-later
//
// adb's authentication, the device's side (adb_auth.h).
#include "adb_auth.h"

#include <cstring>
#include <utility>

#ifndef __APPLE__
#error "adb_auth: Apple hosts only (Security.framework and CommonCrypto)"
#endif
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <stdlib.h>

namespace van::runtime::adbnet {

namespace {

void put32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint32_t get32(const uint8_t* p)
{
    return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
}

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64(const uint8_t* data, size_t len)
{
    std::string out;
    out.reserve((len + 2) / 3 * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = i + 1 < len ? data[i + 1] : 0;
        const uint32_t b2 = i + 2 < len ? data[i + 2] : 0;
        const uint32_t v = b0 << 16 | b1 << 8 | b2;
        out.push_back(kBase64[(v >> 18) & 63]);
        out.push_back(kBase64[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kBase64[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? kBase64[v & 63] : '=');
    }
    return out;
}

int base64_value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

// Canonical base64 (padded, no other characters) of exactly out.size() bytes
template <size_t N>
bool unbase64(std::string_view text, std::array<uint8_t, N>& out)
{
    if (text.size() != (N + 2) / 3 * 4) return false;
    size_t at = 0;
    for (size_t i = 0; i < text.size(); i += 4) {
        uint32_t v = 0;
        int pad = 0;
        for (size_t j = 0; j < 4; j++) {
            const char c = text[i + j];
            if (c == '=' && i + 4 == text.size() && j >= 2) {
                pad++;
                v <<= 6;
                continue;
            }
            const int d = base64_value(c);
            if (d < 0 || pad) return false;
            v = v << 6 | static_cast<uint32_t>(d);
        }
        const uint8_t bytes[3] = {static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8),
                                  static_cast<uint8_t>(v)};
        for (int k = 0; k < 3 - pad; k++) {
            if (at >= N) return false;
            out[at++] = bytes[k];
        }
    }
    if (at != N) return false;
    // canonical: the padding's bits are zero (the text is the encoding of out)
    return base64(out.data(), N) == text;
}

template <typename T>
struct CFRef {
    T ref = nullptr;
    explicit CFRef(T r) : ref(r) {}
    CFRef(const CFRef&) = delete;
    CFRef& operator=(const CFRef&) = delete;
    ~CFRef()
    {
        if (ref) CFRelease(ref);
    }
};

// The key as a PKCS#1 RSAPublicKey (DER): SEQUENCE { INTEGER n, INTEGER e }
std::string der_public_key(const PublicKey& key)
{
    std::string n;
    n.push_back('\0');  // the modulus's top bit is set: a leading zero keeps the INTEGER positive
    n.append(reinterpret_cast<const char*>(key.modulus.data()), key.modulus.size());
    std::string e;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const char b = static_cast<char>((key.exponent >> shift) & 0xff);
        if (e.empty() && b == 0) continue;
        e.push_back(b);
    }
    auto tlv = [](uint8_t tag, const std::string& v) {
        std::string out(1, static_cast<char>(tag));
        if (v.size() < 0x80) {
            out.push_back(static_cast<char>(v.size()));
        } else {
            out.push_back(static_cast<char>(0x82));
            out.push_back(static_cast<char>(v.size() >> 8));
            out.push_back(static_cast<char>(v.size() & 0xff));
        }
        return out + v;
    };
    return tlv(0x30, tlv(0x02, n) + tlv(0x02, e));
}

std::string hex(const uint8_t* data, size_t len, const char* digits, bool colons)
{
    std::string out;
    for (size_t i = 0; i < len; i++) {
        if (colons && i) out.push_back(':');
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 15]);
    }
    return out;
}

}  // namespace

std::string encode(const Message& m)
{
    uint32_t sum = 0;
    for (char c : m.data) sum += static_cast<uint8_t>(c);
    std::string out;
    out.reserve(kHeaderSize + m.data.size());
    put32(out, m.command);
    put32(out, m.arg0);
    put32(out, m.arg1);
    put32(out, static_cast<uint32_t>(m.data.size()));
    put32(out, sum);
    put32(out, m.command ^ 0xffffffffu);
    out += m.data;
    return out;
}

size_t MessageReader::room() const
{
    if (bad_) return 0;
    if (buf_.size() < kHeaderSize) return kHeaderSize - buf_.size();
    const uint32_t length = get32(reinterpret_cast<const uint8_t*>(buf_.data()) + 12);
    if (length > max_data_) return 0;
    return kHeaderSize + length - buf_.size();
}

void MessageReader::feed(const uint8_t* data, size_t len)
{
    buf_.append(reinterpret_cast<const char*>(data), len);
}

MessageReader::Result MessageReader::next(Message& out, std::string* raw)
{
    if (bad_) return Result::Bad;
    if (buf_.size() < kHeaderSize) return Result::None;
    const auto* p = reinterpret_cast<const uint8_t*>(buf_.data());
    const uint32_t command = get32(p);
    const uint32_t length = get32(p + 12);
    if (get32(p + 20) != (command ^ 0xffffffffu) || length > max_data_) {
        bad_ = true;
        return Result::Bad;
    }
    if (buf_.size() < kHeaderSize + length) return Result::None;
    out.command = command;
    out.arg0 = get32(p + 4);
    out.arg1 = get32(p + 8);
    out.data.assign(buf_, kHeaderSize, length);
    if (raw) raw->assign(buf_, 0, kHeaderSize + length);
    buf_.erase(0, kHeaderSize + length);
    return Result::Message;
}

std::string PublicKey::text() const { return base64(record.data(), record.size()); }

bool parse_public_key(std::string_view text, PublicKey* key, std::string* comment, std::string* why)
{
    auto fail = [why](const char* w) {
        if (why) *why = w;
        return false;
    };
    const size_t end = text.find_first_of(std::string_view("\0\r\n", 3));
    if (end != std::string_view::npos) text = text.substr(0, end);
    const size_t space = text.find(' ');
    const std::string_view b64 = text.substr(0, space);
    std::string_view rest = space == std::string_view::npos ? std::string_view() : text.substr(space + 1);
    PublicKey k;
    if (!unbase64(b64, k.record)) return fail("not a base64 adb key record of 524 bytes");
    const uint8_t* r = k.record.data();
    if (get32(r) != kModulusBytes / 4) return fail("not a 2048-bit key");
    const uint8_t* modulus = r + 8;
    for (size_t i = 0; i < kModulusBytes; i++) k.modulus[i] = modulus[kModulusBytes - 1 - i];
    if (!(k.modulus[0] & 0x80) || !(k.modulus[kModulusBytes - 1] & 1)) return fail("not an RSA modulus of 2048 bits");
    k.exponent = get32(r + 8 + 2 * kModulusBytes);
    if (k.exponent != 3 && k.exponent != 65537) return fail("an exponent other than 3 or 65537");
    if (key) *key = k;
    if (comment) {
        comment->clear();
        for (char c : rest) {
            if (comment->size() >= kMaxComment) break;
            comment->push_back(c >= 0x20 && c < 0x7f ? c : '?');
        }
        while (!comment->empty() && comment->back() == ' ') comment->pop_back();
    }
    return true;
}

bool same_key(const PublicKey& a, const PublicKey& b)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < kKeyRecordSize; i++) diff |= static_cast<uint8_t>(a.record[i] ^ b.record[i]);
    return diff == 0;
}

std::string fingerprint_md5(const PublicKey& key)
{
    uint8_t digest[CC_MD5_DIGEST_LENGTH];
    // the fingerprint Android's prompt shows, a name for the user to compare,
    // not a check (keys are compared whole)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CC_MD5(key.record.data(), static_cast<CC_LONG>(key.record.size()), digest);
#pragma clang diagnostic pop
    return hex(digest, sizeof(digest), "0123456789ABCDEF", true);
}

std::string fingerprint_sha256(const PublicKey& key)
{
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(key.record.data(), static_cast<CC_LONG>(key.record.size()), digest);
    return hex(digest, sizeof(digest), "0123456789abcdef", false);
}

bool verify_signature(const PublicKey& key, const uint8_t* token, size_t token_len, std::string_view signature)
{
    if (token_len != kTokenSize || signature.size() != kModulusBytes) return false;
    const std::string der = der_public_key(key);
    CFRef<CFDataRef> data(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(der.data()),
                                       static_cast<CFIndex>(der.size())));
    CFRef<CFMutableDictionaryRef> attrs(
        CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    if (!data.ref || !attrs.ref) return false;
    int bits = 2048;
    CFRef<CFNumberRef> size(CFNumberCreate(nullptr, kCFNumberIntType, &bits));
    CFDictionarySetValue(attrs.ref, kSecAttrKeyType, kSecAttrKeyTypeRSA);
    CFDictionarySetValue(attrs.ref, kSecAttrKeyClass, kSecAttrKeyClassPublic);
    CFDictionarySetValue(attrs.ref, kSecAttrKeySizeInBits, size.ref);
    CFRef<SecKeyRef> sec(SecKeyCreateWithData(data.ref, attrs.ref, nullptr));
    if (!sec.ref) return false;
    CFRef<CFDataRef> digest(CFDataCreate(nullptr, token, static_cast<CFIndex>(token_len)));
    CFRef<CFDataRef> sig(CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(signature.data()),
                                      static_cast<CFIndex>(signature.size())));
    if (!digest.ref || !sig.ref) return false;
    return SecKeyVerifySignature(sec.ref, kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA1, digest.ref, sig.ref,
                                 nullptr);
}

void random_bytes(uint8_t* out, size_t len) { arc4random_buf(out, len); }

// ---- the handshake ----

AuthSession::AuthSession(FindSigner find_signer, IsTrusted is_trusted, unsigned max_tokens)
    : find_signer_(std::move(find_signer)), is_trusted_(std::move(is_trusted)), max_tokens_(max_tokens)
{
}

AuthSession::Step AuthSession::fail(std::string why)
{
    state_ = State::Failed;
    Step s;
    s.kind = Step::Fail;
    s.why = std::move(why);
    return s;
}

// A new token for the next signature, while the computer may have more
AuthSession::Step AuthSession::token()
{
    if (tokens_ >= max_tokens_) return fail("no accepted signature in " + std::to_string(tokens_) + " tries");
    tokens_++;
    random_bytes(token_.data(), token_.size());
    Step s;
    s.send.push_back(Message{kAuth, kAuthToken, 0,
                             std::string(reinterpret_cast<const char*>(token_.data()), token_.size())});
    return s;
}

AuthSession::Step AuthSession::signature(const Message& m)
{
    PublicKey signer;
    bool ok = false;
    bool trusted = false;
    if (state_ == State::Proof) {
        // allowed: only the key the user allowed proves it (one trusted
        // already would let in, and remember, a key nobody proved)
        ok = verify_signature(asked_, token_.data(), token_.size(), m.data);
        signer = asked_;
    } else if (find_signer_ && find_signer_(token_.data(), m.data, &signer)) {
        ok = trusted = true;
    }
    if (!ok) return token();
    state_ = State::Accepted;
    signer_ = signer;
    by_trusted_ = trusted;
    Step s;
    s.kind = Step::Accept;
    return s;
}

AuthSession::Step AuthSession::public_key(const Message& m)
{
    PublicKey key;
    std::string comment;
    std::string why;
    if (!parse_public_key(m.data, &key, &comment, &why)) return fail("a bad public key: " + why);
    if (state_ == State::Proof) {
        // its keys tried again (none signed with the key allowed): another
        // round, while tokens last
        return token();
    }
    if (is_trusted_ && is_trusted_(key)) {
        // trusted already, so its signature did not come: it must sign
        return token();
    }
    asked_ = key;
    comment_ = comment;
    state_ = State::Decision;
    Step s;
    s.kind = Step::Ask;
    return s;
}

AuthSession::Step AuthSession::on_message(const Message& m, std::string_view raw)
{
    switch (state_) {
    case State::Cnxn:
        if (m.command != kCnxn) return fail("a message before CNXN");
        cnxn_.assign(raw);
        state_ = State::Auth;
        return token();
    case State::Auth:
    case State::Proof:
        if (m.command == kCnxn && state_ == State::Auth) {
            cnxn_.assign(raw);
            return token();
        }
        if (m.command != kAuth) return fail("a message other than AUTH before the handshake ended");
        if (m.arg0 == kAuthSignature) return signature(m);
        if (m.arg0 == kAuthRsaPublicKey) return public_key(m);
        return fail("an AUTH of type " + std::to_string(m.arg0));
    case State::Decision:
    case State::Held:
        // the computer waits for the user; anything but its own AUTH ends it
        if (m.command != kAuth) return fail("a message other than AUTH while the user decides");
        return Step{};
    case State::Accepted:
    case State::Failed:
        break;
    }
    return fail("the handshake ended");
}

AuthSession::Step AuthSession::answer(Answer a)
{
    if (state_ != State::Decision) return fail("no question");
    allowed_ = a;
    if (a == Answer::Deny) {
        state_ = State::Held;
        Step s;
        s.kind = Step::Hold;
        return s;
    }
    // allowed: the computer signs with that key before it is in
    state_ = State::Proof;
    return token();
}

}  // namespace van::runtime::adbnet
