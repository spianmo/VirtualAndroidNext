// SPDX-License-Identifier: GPL-2.0-or-later
//
// adb's authentication, the device's side (runtime/README.md, adb on the
// network), written from adb's protocol description (AOSP
// packages/modules/adb, protocol.txt) and the documented key format:
//  - Messages: a 24-byte little-endian header {command, arg0, arg1, data
//    length, data checksum, command ^ 0xffffffff}, then the data.
//    MessageReader takes them from a stream with a bound on the data.
//  - Keys: an adb public key is base64 of Android's RSA public key record
//    (524 bytes: the modulus size in 32-bit words (64), n0inv, the 2048-bit
//    modulus little-endian, R^2 mod n little-endian, the exponent), as
//    adbkey.pub holds it, followed by " user@host". Its fingerprint as
//    Android's prompt shows it is the MD5 of the record, in colon-separated
//    upper-case hex; SHA-256 of the record is the stable name.
//  - AUTH: the device answers CNXN with AUTH TOKEN (20 random bytes); the
//    computer answers with AUTH SIGNATURE (RSA PKCS#1 v1.5 over the token
//    as a SHA-1 digest) of each key it has, the device with a new token for
//    each signature it does not accept, and once its keys are tried the
//    computer sends AUTH RSAPUBLICKEY (its public key) for the user to
//    allow. AuthSession is that exchange; after the user allowed a key it
//    asks for a signature of that key too (a new token), and takes only
//    that key's (not a trusted key's), so a computer that sent a public
//    key whose private key it does not hold gets no connection.
// Verification uses the platform's crypto (Security.framework and
// CommonCrypto on Apple hosts, the only ones that build it).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace van::runtime::adbnet {

inline constexpr uint32_t kCnxn = 0x4e584e43;
inline constexpr uint32_t kAuth = 0x48545541;
inline constexpr uint32_t kAuthToken = 1;
inline constexpr uint32_t kAuthSignature = 2;
inline constexpr uint32_t kAuthRsaPublicKey = 3;
inline constexpr size_t kHeaderSize = 24;
inline constexpr size_t kTokenSize = 20;
inline constexpr size_t kModulusBytes = 256;  // 2048-bit keys only, as Android's format
inline constexpr size_t kKeyRecordSize = 4 + 4 + kModulusBytes + kModulusBytes + 4;
// The data of a handshake message: a CNXN's banner, a signature, a public
// key with its comment
inline constexpr size_t kMaxHandshakeData = 4096;
// A computer's comment ("user@host") as it is kept and shown
inline constexpr size_t kMaxComment = 128;

struct Message {
    uint32_t command = 0;
    uint32_t arg0 = 0;
    uint32_t arg1 = 0;
    std::string data;
};

// The message's bytes: its header, then its data
std::string encode(const Message& m);

// Messages from a stream: at most max_data bytes of data each, so it never
// holds more than one header and max_data bytes
class MessageReader {
public:
    enum class Result { None, Message, Bad };
    explicit MessageReader(size_t max_data) : max_data_(max_data) {}
    // How much feed() takes now: up to one whole message
    size_t room() const;
    void feed(const uint8_t* data, size_t len);
    // A whole message (raw: its bytes as they came), None while one is
    // incomplete, Bad for a header whose magic does not match or whose
    // data is over the bound (then always Bad)
    Result next(Message& out, std::string* raw);
    // The bytes after the last message taken (the start of the next)
    std::string rest() const { return buf_; }

private:
    size_t max_data_;
    std::string buf_;
    bool bad_ = false;
};

// An adb public key
struct PublicKey {
    std::array<uint8_t, kKeyRecordSize> record{};
    std::array<uint8_t, kModulusBytes> modulus{};  // big-endian
    uint32_t exponent = 0;
    // base64 of the record (adbkey.pub's first word)
    std::string text() const;
};

// "<base64 record>[ <comment>]" (a NUL or line break ends it): false with
// the reason for anything but a 2048-bit key with exponent 3 or 65537 in
// canonical base64. The comment comes back as printable ASCII (other
// bytes '?'), at most kMaxComment bytes.
bool parse_public_key(std::string_view text, PublicKey* key, std::string* comment, std::string* why);
// Equal records, in constant time
bool same_key(const PublicKey& a, const PublicKey& b);
// "AB:CD:...": the MD5 of the record, as Android's prompt shows it
std::string fingerprint_md5(const PublicKey& key);
// 64 lower-case hex digits: SHA-256 of the record
std::string fingerprint_sha256(const PublicKey& key);
// A signature (kModulusBytes) of the token by the key's private key: RSA
// PKCS#1 v1.5 with the token as a SHA-1 digest
bool verify_signature(const PublicKey& key, const uint8_t* token, size_t token_len, std::string_view signature);
// Random bytes from the system
void random_bytes(uint8_t* out, size_t len);

enum class Answer { Deny, AllowOnce, AllowAlways };

// The device's side of one connection's handshake: messages in, what to do
// out. Nothing but CNXN and AUTH is taken before the handshake ended.
class AuthSession {
public:
    struct Step {
        enum Kind {
            Continue,  // send `send`, read on
            Ask,       // the user decides on asked() (answer())
            Accept,    // the computer is in: the connection's CNXN (cnxn()) goes to adbd
            Hold,      // denied: no answer, the connection stays until it closes or times out
            Fail,      // close it (why)
        } kind = Continue;
        std::vector<Message> send;
        std::string why;
    };
    // The trusted key whose private key signed the token, if one did
    using FindSigner = std::function<bool(const uint8_t* token, std::string_view signature, PublicKey* signer)>;
    // Is this public key trusted already
    using IsTrusted = std::function<bool(const PublicKey& key)>;

    AuthSession(FindSigner find_signer, IsTrusted is_trusted, unsigned max_tokens = 10);
    Step on_message(const Message& m, std::string_view raw);
    // The user's answer after Ask
    Step answer(Answer a);

    // The connection's CNXN, its bytes as the computer sent them
    const std::string& cnxn() const { return cnxn_; }
    // The key Ask asks about, and its comment
    const PublicKey& asked() const { return asked_; }
    const std::string& comment() const { return comment_; }
    // After Accept: the key that signed, and whether the trusted keys had
    // it (else the user allowed it, once or always: allowed())
    const PublicKey& signer() const { return signer_; }
    bool by_trusted_key() const { return by_trusted_; }
    Answer allowed() const { return allowed_; }
    unsigned tokens() const { return tokens_; }

private:
    enum class State { Cnxn, Auth, Decision, Proof, Accepted, Held, Failed };
    Step token();
    Step fail(std::string why);
    Step signature(const Message& m);
    Step public_key(const Message& m);

    FindSigner find_signer_;
    IsTrusted is_trusted_;
    unsigned max_tokens_;
    State state_ = State::Cnxn;
    std::array<uint8_t, kTokenSize> token_{};
    unsigned tokens_ = 0;
    std::string cnxn_;
    PublicKey asked_;
    std::string comment_;
    PublicKey signer_;
    bool by_trusted_ = false;
    Answer allowed_ = Answer::Deny;
};

}  // namespace van::runtime::adbnet
