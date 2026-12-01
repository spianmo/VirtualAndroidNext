// SPDX-License-Identifier: GPL-2.0-or-later
//
// SHA-256 as FIPS 180-4 defines it: section 4.2.2 (constants), 5.3.3
// (initial value), 6.2.2 (the compression function).
#include "sha256.h"

#include <cstring>

#if defined(__aarch64__) && defined(__ARM_FEATURE_SHA2)
#include <arm_neon.h>
#define VAN_PACK_SHA256_HW 1
#else
#define VAN_PACK_SHA256_HW 0
#endif

namespace van::pack {

namespace {

constexpr std::uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr std::uint32_t H0[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

inline std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void blocks_portable(std::uint32_t h[8], const std::uint8_t *p, std::size_t n)
{
    for (; n; n--, p += 64) {
        std::uint32_t w[64];
        for (int t = 0; t < 16; t++)
            w[t] = get_be32(p + 4 * t);
        for (int t = 16; t < 64; t++) {
            std::uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
            std::uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
            w[t] = w[t - 16] + s0 + w[t - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int t = 0; t < 64; t++) {
            std::uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[t] + w[t];
            std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
}

#if VAN_PACK_SHA256_HW
void blocks_hw(std::uint32_t h[8], const std::uint8_t *p, std::size_t n)
{
    uint32x4_t abcd = vld1q_u32(h), efgh = vld1q_u32(h + 4);
    for (; n; n--, p += 64) {
        uint32x4_t m[4];
        for (int i = 0; i < 4; i++)
            m[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
        uint32x4_t a0 = abcd, e0 = efgh;
        for (int r = 0; r < 16; r++) {
            uint32x4_t wk = vaddq_u32(m[r & 3], vld1q_u32(K + 4 * r));
            if (r < 12)
                m[r & 3] = vsha256su1q_u32(vsha256su0q_u32(m[r & 3], m[(r + 1) & 3]), m[(r + 2) & 3],
                                           m[(r + 3) & 3]);
            uint32x4_t a1 = vsha256hq_u32(abcd, efgh, wk);
            efgh = vsha256h2q_u32(efgh, abcd, wk);
            abcd = a1;
        }
        abcd = vaddq_u32(abcd, a0);
        efgh = vaddq_u32(efgh, e0);
    }
    vst1q_u32(h, abcd);
    vst1q_u32(h + 4, efgh);
}
#endif

} // namespace

Sha256::Sha256() { std::memcpy(h_, H0, sizeof h_); }

bool Sha256::has_hardware() { return VAN_PACK_SHA256_HW != 0; }

void Sha256::blocks(const std::uint8_t *p, std::size_t n)
{
#if VAN_PACK_SHA256_HW
    if (!portable_) {
        blocks_hw(h_, p, n);
        return;
    }
#endif
    blocks_portable(h_, p, n);
}

void Sha256::update(const void *data, std::size_t len)
{
    if (!len)
        return;   // an empty update: data may be null (memcpy's arguments never are)
    const auto *p = static_cast<const std::uint8_t *>(data);
    total_ += len;
    if (used_) {
        std::size_t take = std::min(len, sizeof buf_ - used_);
        std::memcpy(buf_ + used_, p, take);
        used_ += take;
        p += take;
        len -= take;
        if (used_ < sizeof buf_)
            return;
        blocks(buf_, 1);
        used_ = 0;
    }
    if (len >= 64) {
        blocks(p, len / 64);
        p += len / 64 * 64;
        len %= 64;
    }
    std::memcpy(buf_, p, len);
    used_ = len;
}

Digest Sha256::finish()
{
    std::uint64_t bits = total_ * 8;
    std::uint8_t pad[72] = {0x80};
    std::size_t padlen = (used_ < 56) ? 56 - used_ : 120 - used_;
    for (int i = 0; i < 8; i++)
        pad[padlen + i] = std::uint8_t(bits >> (8 * (7 - i)));
    update(pad, padlen + 8);
    Digest out;
    for (int i = 0; i < 8; i++)
        set_be32(out.data() + 4 * i, h_[i]);
    return out;
}

Digest Sha256::of(const void *data, std::size_t len)
{
    Sha256 s;
    s.update(data, len);
    return s.finish();
}

Digest Sha256::of_portable(const void *data, std::size_t len)
{
    Sha256 s;
    s.portable_ = true;
    s.update(data, len);
    return s.finish();
}

std::string to_hex(const std::uint8_t *data, std::size_t len)
{
    static const char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(len * 2);
    for (std::size_t i = 0; i < len; i++) {
        s.push_back(digits[data[i] >> 4]);
        s.push_back(digits[data[i] & 15]);
    }
    return s;
}

} // namespace van::pack
