// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test support for adb on the network (src/adb_network.h): a computer's
// RSA key made with Security.framework, its adbkey.pub line written out by
// hand from Android's documented record (n0inv, R^2 mod n computed here
// with a small bignum, the oracle of the runtime's parser), its signatures
// of adb's tokens; a fake adbd on a loopback port, as the run's adb forward
// would be (it answers CNXN with its own and a legacy shell command with
// "37\n"); and blocking socket helpers with deadlines.
#pragma once

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include "adb_auth.h"

namespace adb_test {

namespace an = van::runtime::adbnet;
using Clock = std::chrono::steady_clock;

// ---- a small bignum: little-endian 32-bit limbs ----

using Big = std::vector<uint32_t>;

inline void trim(Big& a)
{
    while (!a.empty() && a.back() == 0) a.pop_back();
}

inline int compare(Big a, Big b)
{
    trim(a);
    trim(b);
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    for (size_t i = a.size(); i-- > 0;) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

inline void sub_in_place(Big& a, const Big& b)  // a >= b
{
    uint64_t borrow = 0;
    for (size_t i = 0; i < a.size(); i++) {
        const uint64_t bi = i < b.size() ? b[i] : 0;
        const uint64_t d = uint64_t{a[i]} - bi - borrow;
        a[i] = static_cast<uint32_t>(d);
        borrow = (d >> 63) & 1;
    }
    trim(a);
}

inline Big mul(const Big& a, const Big& b)
{
    Big r(a.size() + b.size() + 1, 0);
    for (size_t i = 0; i < a.size(); i++) {
        uint64_t carry = 0;
        for (size_t j = 0; j < b.size(); j++) {
            const uint64_t t = uint64_t{a[i]} * b[j] + r[i + j] + carry;
            r[i + j] = static_cast<uint32_t>(t);
            carry = t >> 32;
        }
        size_t k = i + b.size();
        while (carry) {
            const uint64_t t = uint64_t{r[k]} + carry;
            r[k++] = static_cast<uint32_t>(t);
            carry = t >> 32;
        }
    }
    trim(r);
    return r;
}

// a mod n, bit by bit
inline Big mod(const Big& a, const Big& n)
{
    Big r;
    const size_t bits = a.size() * 32;
    for (size_t i = bits; i-- > 0;) {
        // r = 2r + bit
        uint32_t carry = (a[i / 32] >> (i % 32)) & 1;
        for (auto& limb : r) {
            const uint32_t top = limb >> 31;
            limb = limb << 1 | carry;
            carry = top;
        }
        if (carry) r.push_back(carry);
        if (compare(r, n) >= 0) sub_in_place(r, n);
    }
    trim(r);
    return r;
}

inline Big pow_mod(const Big& base, uint32_t e, const Big& n)
{
    Big result{1};
    Big b = mod(base, n);
    for (int bit = 31; bit >= 0; bit--) {
        result = mod(mul(result, result), n);
        if ((e >> bit) & 1) result = mod(mul(result, b), n);
    }
    return result;
}

inline Big from_be(const uint8_t* p, size_t len)
{
    Big r((len + 3) / 4, 0);
    for (size_t i = 0; i < len; i++) {
        const size_t bit = (len - 1 - i) * 8;
        r[bit / 32] |= uint32_t{p[i]} << (bit % 32);
    }
    trim(r);
    return r;
}

inline std::vector<uint8_t> to_le(const Big& a, size_t len)
{
    std::vector<uint8_t> out(len, 0);
    for (size_t i = 0; i < len && i / 4 < a.size(); i++) out[i] = static_cast<uint8_t>(a[i / 4] >> (8 * (i % 4)));
    return out;
}

inline std::string base64(const std::vector<uint8_t>& d)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < d.size(); i += 3) {
        const uint32_t v = uint32_t{d[i]} << 16 | (i + 1 < d.size() ? uint32_t{d[i + 1]} << 8 : 0) |
                           (i + 2 < d.size() ? d[i + 2] : 0);
        out += t[(v >> 18) & 63];
        out += t[(v >> 12) & 63];
        out += i + 1 < d.size() ? t[(v >> 6) & 63] : '=';
        out += i + 2 < d.size() ? t[v & 63] : '=';
    }
    return out;
}

inline void put32le(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 0; i < 4; i++) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

// Android's RSA public key record of n (big-endian) and e
inline std::vector<uint8_t> android_record(const std::vector<uint8_t>& n_be, uint32_t e)
{
    const Big n = from_be(n_be.data(), n_be.size());
    // n0inv = -1 / n[0] mod 2^32 (Newton's iteration for the inverse)
    uint32_t inv = n[0];
    for (int i = 0; i < 5; i++) inv *= 2 - n[0] * inv;
    const uint32_t n0inv = 0u - inv;
    // R^2 mod n, R = 2^2048
    Big r2(129, 0);
    r2[128] = 1;
    const Big rr = mod(r2, n);
    std::vector<uint8_t> out;
    put32le(out, 64);
    put32le(out, n0inv);
    const auto nle = to_le(n, 256);
    out.insert(out.end(), nle.begin(), nle.end());
    const auto rrle = to_le(rr, 256);
    out.insert(out.end(), rrle.begin(), rrle.end());
    put32le(out, e);
    return out;
}

// A computer's key pair
struct Key {
    SecKeyRef priv = nullptr;
    std::vector<uint8_t> n;  // big-endian, 256 bytes
    uint32_t e = 0;
    std::vector<uint8_t> record;
    std::string text;  // base64 of the record

    Key()
    {
        CFMutableDictionaryRef attrs =
            CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        int bits = 2048;
        CFNumberRef size = CFNumberCreate(nullptr, kCFNumberIntType, &bits);
        CFDictionarySetValue(attrs, kSecAttrKeyType, kSecAttrKeyTypeRSA);
        CFDictionarySetValue(attrs, kSecAttrKeySizeInBits, size);
        priv = SecKeyCreateRandomKey(attrs, nullptr);
        CFRelease(size);
        CFRelease(attrs);
        SecKeyRef pub = SecKeyCopyPublicKey(priv);
        CFDataRef der = SecKeyCopyExternalRepresentation(pub, nullptr);
        parse_der(CFDataGetBytePtr(der), static_cast<size_t>(CFDataGetLength(der)));
        CFRelease(der);
        CFRelease(pub);
        record = android_record(n, e);
        text = base64(record);
    }
    ~Key()
    {
        if (priv) CFRelease(priv);
    }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;

    // adbkey.pub's line
    std::string line(const std::string& comment = "tester@test-host") const { return text + " " + comment; }

    // adb's signature of a token: PKCS#1 v1.5, the token as a SHA-1 digest
    std::string sign(const std::string& token) const
    {
        CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(token.data()),
                                      static_cast<CFIndex>(token.size()));
        CFDataRef sig = SecKeyCreateSignature(priv, kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA1, data, nullptr);
        CFRelease(data);
        if (!sig) return {};
        std::string out(reinterpret_cast<const char*>(CFDataGetBytePtr(sig)), static_cast<size_t>(CFDataGetLength(sig)));
        CFRelease(sig);
        return out;
    }

private:
    // PKCS#1 RSAPublicKey: SEQUENCE { INTEGER n, INTEGER e }
    void parse_der(const uint8_t* p, size_t len)
    {
        size_t at = 0;
        auto length = [&]() {
            size_t l = p[at++];
            if (l & 0x80) {
                const size_t k = l & 0x7f;
                l = 0;
                for (size_t i = 0; i < k; i++) l = l << 8 | p[at++];
            }
            return l;
        };
        at++;  // SEQUENCE
        length();
        at++;  // INTEGER n
        size_t nl = length();
        const uint8_t* np = p + at;
        at += nl;
        while (nl > 256 && *np == 0) {
            np++;
            nl--;
        }
        n.assign(np, np + nl);
        at++;  // INTEGER e
        const size_t el = length();
        for (size_t i = 0; i < el; i++) e = e << 8 | p[at + i];
        (void)len;
    }
};

// ---- adb messages on a socket ----

inline int connect_to(uint16_t port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        ::close(fd);
        return -1;
    }
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    return fd;
}

inline bool send_all(int fd, const std::string& bytes)
{
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = ::send(fd, bytes.data() + done, bytes.size() - done, 0);
        if (n <= 0) return false;
        done += static_cast<size_t>(n);
    }
    return true;
}

// Reads one message within timeout: 1 one, 0 the peer closed, -1 the time ran out
inline int read_message(int fd, an::Message& m, std::chrono::milliseconds timeout, an::MessageReader& reader)
{
    const auto deadline = Clock::now() + timeout;
    for (;;) {
        std::string raw;
        if (reader.next(m, &raw) == an::MessageReader::Result::Message) return 1;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return -1;
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(left)) <= 0) return -1;
        uint8_t buf[8192];
        const ssize_t n = ::recv(fd, buf, std::min(sizeof(buf), std::max<size_t>(reader.room(), 1)), 0);
        if (n <= 0) return 0;
        reader.feed(buf, static_cast<size_t>(n));
    }
}

// The peer closed the connection within timeout (reading and dropping what comes)
inline bool closed_within(int fd, std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return false;
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(left)) <= 0) return false;
        char buf[4096];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return true;
    }
}

inline std::string cnxn_banner()
{
    std::string b = "host::features=shell_v2,cmd";
    b.push_back('\0');
    return b;
}

// ---- a fake adbd behind a loopback port ----

class FakeAdbd {
public:
    FakeAdbd()
    {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        const int one = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
        ::listen(fd_, 16);
        socklen_t len = sizeof(sa);
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&sa), &len);
        port_ = ntohs(sa.sin_port);
        thread_ = std::thread([this] { run(); });
    }
    ~FakeAdbd()
    {
        stop_ = true;
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        thread_.join();
        for (auto& t : sessions_) t.join();
    }
    uint16_t port() const { return port_; }
    unsigned connections() const { return connections_.load(); }
    // the bytes of each connection's first message (the replayed CNXN)
    std::vector<std::string> first_messages()
    {
        std::lock_guard lock(mu_);
        return first_;
    }

private:
    void run()
    {
        while (!stop_) {
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, 100) <= 0) continue;
            const int c = ::accept(fd_, nullptr, nullptr);
            if (c < 0) continue;
            connections_++;
            sessions_.emplace_back([this, c] { session(c); });
        }
    }

    void session(int c)
    {
        const int one = 1;
        ::setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
        an::MessageReader reader(1 << 20);
        bool first = true;
        while (!stop_) {
            pollfd p{c, POLLIN, 0};
            if (::poll(&p, 1, 100) <= 0) continue;
            uint8_t buf[8192];
            const ssize_t n = ::recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;
            reader.feed(buf, static_cast<size_t>(n));
            an::Message m;
            std::string raw;
            while (reader.next(m, &raw) == an::MessageReader::Result::Message) {
                if (first) {
                    std::lock_guard lock(mu_);
                    first_.push_back(raw);
                    first = false;
                }
                std::string reply;
                if (m.command == an::kCnxn) {
                    std::string banner = "device::ro.product.name=van_fake;ro.product.model=fake;ro.product.device=fake;";
                    banner.push_back('\0');
                    reply = an::encode(an::Message{an::kCnxn, 0x01000001, 256 * 1024, banner});
                } else if (m.command == kOpen) {
                    const uint32_t local = 7;
                    reply = an::encode(an::Message{kOkay, local, m.arg0, {}});
                    std::string out = m.data.rfind("shell:getprop ro.build.version.sdk", 0) == 0 ? "37\n" : "fake\n";
                    reply += an::encode(an::Message{kWrte, local, m.arg0, out});
                    reply += an::encode(an::Message{kClse, local, m.arg0, {}});
                }
                if (!reply.empty() && !send_all(c, reply)) break;
            }
        }
        ::close(c);
    }

    static constexpr uint32_t kOpen = 0x4e45504f;
    static constexpr uint32_t kOkay = 0x59414b4f;
    static constexpr uint32_t kClse = 0x45534c43;
    static constexpr uint32_t kWrte = 0x45545257;

    int fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::atomic<unsigned> connections_{0};
    std::thread thread_;
    std::vector<std::thread> sessions_;
    std::mutex mu_;
    std::vector<std::string> first_;
};

}  // namespace adb_test
