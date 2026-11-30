// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native units (region ABI, engine/README.md "Native units"): the identity
// functions units are matched with, and their registration. The region
// runtime itself (bindings, heads, exits, links) is not built yet:
// registration reports VAN_UNIT_E_UNSUPPORTED.
#include <cstring>

#include "internal.h"

namespace {

// ---- SHA-256 (FIPS 180-4) ----------------------------------------------------------

constexpr uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t ror32(uint32_t x, unsigned r) { return (x >> r) | (x << (32 - r)); }

void sha256_block(uint32_t h[8], const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 |
               uint32_t(p[4 * i + 3]);
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = k + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        k = g;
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
    h[7] += k;
}

}  // namespace

namespace van {

// SHA-256 of n bytes (any length), 32 bytes out.
void sha256(const void* data, size_t n, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t left = n;
    for (; left >= 64; left -= 64, p += 64) sha256_block(h, p);
    uint8_t tail[128] = {};
    std::memcpy(tail, p, left);
    tail[left] = 0x80;
    const size_t tlen = left < 56 ? 64 : 128;
    const uint64_t bits = uint64_t(n) * 8;
    for (int i = 0; i < 8; ++i) tail[tlen - 1 - i] = uint8_t(bits >> (8 * i));
    sha256_block(h, tail);
    if (tlen == 128) sha256_block(h, tail + 64);
    for (int i = 0; i < 8; ++i) {
        out[4 * i] = uint8_t(h[i] >> 24);
        out[4 * i + 1] = uint8_t(h[i] >> 16);
        out[4 * i + 2] = uint8_t(h[i] >> 8);
        out[4 * i + 3] = uint8_t(h[i]);
    }
}

}  // namespace van

extern "C" {

int van_engine_register_units(van_engine* e, const van_unit* units, size_t n, uint64_t* handle) {
    (void)e;
    (void)units;
    (void)n;
    if (handle) *handle = 0;
    return VAN_UNIT_E_UNSUPPORTED;
}

void van_engine_unregister_units(van_engine* e, uint64_t handle) {
    (void)e;
    (void)handle;
}

uint64_t van_unit_map_hash(uint32_t map) {
    switch (map) {
    case VAN_UNIT_MAP_PINNED:
        return VAN_RGN_MAP_HASH_PINNED;
    case VAN_UNIT_MAP_STATE:
        return VAN_RGN_MAP_HASH_STATE;
    default:
        return 0;
    }
}

uint64_t van_unit_profile_hash(void) {
    // ABI version, HWCAP, HWCAP2, CTR, DCZID (as 32-bit halves), the FPCR and
    // FPSR masks, then every MRS of the ID space (CRm 0-7, op2 0-7): the
    // value's halves, or 0xffffffff twice where the read is undefined.
    uint32_t w[1 + 8 + 2 + 2 * 64];
    size_t n = 0;
    const auto put64 = [&](uint64_t v) {
        w[n++] = uint32_t(v);
        w[n++] = uint32_t(v >> 32);
    };
    w[n++] = VAN_UNIT_ABI_VERSION;
    put64(VAN_PROFILE_HWCAP);
    put64(VAN_PROFILE_HWCAP2);
    put64(VAN_PROFILE_CTR_EL0);
    put64(VAN_PROFILE_DCZID_EL0);
    w[n++] = VAN_PROFILE_FPCR_WRITABLE;
    w[n++] = VAN_PROFILE_FPSR_WRITABLE;
    for (uint32_t crm = 0; crm < 8; ++crm)
        for (uint32_t op2 = 0; op2 < 8; ++op2) {
            uint64_t v = 0;
            if (van_profile_id_reg(crm, op2, &v)) put64(v);
            else put64(~0ull);
        }
    return van_code_hash(w, n);
}

void van_unit_digest(const void* page, uint8_t out[16]) {
    uint8_t full[32];
    van::sha256(page, VAN_GUEST_PAGE_SIZE, full);
    std::memcpy(out, full, 16);
}

}  // extern "C"
