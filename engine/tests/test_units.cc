// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native units (region ABI): the identity functions units are matched with,
// the register map's hash, the vCPU block's region area, and what
// registration accepts (the region runtime itself: test_region.cc).
#include <cstdint>
#include <cstring>

#include "check.h"
#include "internal.h"

// van_unit_profile_hash() of cpu_profile.h as it is.
#define VAN_TEST_UNIT_PROFILE_HASH 0xd261176436c881a9ull

namespace {

void hex32(const uint8_t* d, char out[65]) {
    static const char* x = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[2 * i] = x[d[i] >> 4];
        out[2 * i + 1] = x[d[i] & 15];
    }
    out[64] = 0;
}

bool sha256_is(const void* data, size_t n, const char* want) {
    uint8_t d[32];
    van::sha256(data, n, d);
    char h[65];
    hex32(d, h);
    if (std::strcmp(h, want) == 0) return true;
    std::fprintf(stderr, "sha256(%zu bytes) = %s, want %s\n", n, h, want);
    return false;
}

}  // namespace

TEST(unit_sha256_vectors) {
    // FIPS 180-4 examples, and the padding boundaries (55, 56 and 64 bytes).
    CHECK(sha256_is("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(sha256_is("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const char* m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(sha256_is(m, 56, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    uint8_t b[64] = {};
    CHECK(sha256_is(b, 64, "f5a5fd42d16a20302798ef6ed309979b43003d2320d9f0e8ea9831a92759fb4b"));
    for (int i = 0; i < 55; ++i) b[i] = uint8_t(i);
    CHECK(sha256_is(b, 55, "463eb28e72f82e0a96c0a4cc53690c571281131f672aa229e0d45ae59b598b59"));
}

TEST(unit_digest_of_a_page) {
    alignas(4096) static uint8_t page[VAN_GUEST_PAGE_SIZE];
    for (uint32_t i = 0; i < VAN_GUEST_PAGE_SIZE; ++i) page[i] = uint8_t(i * 7 + 3);
    CHECK(sha256_is(page, sizeof page, "7486da8f1e13943fae21a0b043f1e99640d7d8ebafb25266478b5cddae1272b5"));
    uint8_t d[16];
    van_unit_digest(page, d);
    const uint8_t want[16] = {0x74, 0x86, 0xda, 0x8f, 0x1e, 0x13, 0x94, 0x3f,
                              0xae, 0x21, 0xa0, 0xb0, 0x43, 0xf1, 0xe9, 0x96};
    CHECK(std::memcmp(d, want, 16) == 0);
    page[4095] ^= 1;  // any byte changes the digest
    uint8_t e[16];
    van_unit_digest(page, e);
    CHECK(std::memcmp(d, e, 16) != 0);
}

TEST(unit_map_hashes) {
    // van_code_hash of [ABI version, host of x0..x30, SP] (0xff: in the state).
    const uint8_t map[32] = VAN_RGN_MAP_INIT;
    uint32_t w[33];
    w[0] = VAN_UNIT_ABI_VERSION;
    int pinned = 0;
    for (int g = 0; g < 32; ++g) {
        w[1 + g] = map[g];
        pinned += map[g] != 0xff;
        CHECK(map[g] != 18);
    }
    CHECK_EQ(pinned, 20);
    CHECK(map[31] != 0xff);  // SP is pinned
    CHECK_EQ(van_code_hash(w, 33), van_unit_map_hash(VAN_UNIT_MAP_PINNED));
    CHECK_EQ(van_unit_map_hash(VAN_UNIT_MAP_PINNED), 0x678cfa1cbc08c966ull);
    for (int g = 0; g < 32; ++g) w[1 + g] = 0xff;
    CHECK_EQ(van_code_hash(w, 33), van_unit_map_hash(VAN_UNIT_MAP_STATE));
    CHECK_EQ(van_unit_map_hash(VAN_UNIT_MAP_STATE), 0x367f211ab2440fedull);
    CHECK_EQ(van_unit_map_hash(2), 0ull);
}

TEST(unit_profile_hash_fixed) {
    // A change of the CPU profile changes the hash, so units made for the old
    // profile no longer register. The value is pinned so such a change is seen.
    CHECK_EQ(van_unit_profile_hash(), van_unit_profile_hash());
    CHECK_EQ(van_unit_profile_hash(), VAN_TEST_UNIT_PROFILE_HASH);
}

TEST(unit_vcpu_region_area) {
    CHECK_EQ(alignof(van::VcpuAsm), size_t(1024));
    CHECK_EQ((VAN_RGN_VC_RR % 1024), 0);
    van_engine* e = van_engine_create(nullptr);
    van_cpu* c = van_cpu_create(e);
    CHECK(c != nullptr);
    CHECK_EQ(reinterpret_cast<uintptr_t>(c) % 1024, uintptr_t(0));
    van_cpu_destroy(c);
    van_engine_destroy(e);
}

TEST(unit_register_validation) {
    // A unit whose code is one instruction (never entered here): what makes
    // a description malformed or of another ABI.
    static const uint32_t code[4] = {0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f};
    static const uint32_t cold[8] = {0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f,
                                     0xd503201f, 0xd503201f, 0xd503201f, 0xd503201f};
    static int32_t entries[1024];
    entries[0] = 1;
    static const van_unit_exit exits[2] = {{4096, VAN_UNIT_EXIT_BLOCK}, {8, VAN_UNIT_EXIT_STEP}};
    static const van_unit_link links[1] = {{4096, 0}};
    van_engine* e = van_engine_create(nullptr);
    van_unit u{};
    u.abi = VAN_UNIT_ABI_VERSION;
    u.map = VAN_UNIT_MAP_PINNED;
    u.map_hash = van_unit_map_hash(VAN_UNIT_MAP_PINNED);
    u.profile_hash = van_unit_profile_hash();
    u.index = 1;
    u.code = code;
    u.code_size = sizeof code;
    u.entries = entries;
    u.links = links;
    u.nlinks = 1;
    u.exits = exits;
    u.nexits = 2;
    uint64_t handle = 7;
    auto reg = [&](van_unit x) {
        handle = 7;
        return van_engine_register_units(e, &x, 1, &handle);
    };
    van_unit x = u;
    x.abi = VAN_UNIT_ABI_VERSION - 1;  // another version (v2: one code range, 16-bit entries)
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_ABI));
    CHECK_EQ(handle, 0ull);
    x = u;
    x.map_hash ^= 1;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_ABI));
    x = u;
    x.profile_hash ^= 1;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_ABI));
    x = u;
    x.map = 2;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_ABI));
    x = u;
    x.flags = 1;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x = u;
    x.code_size = 4;  // entry 1 (byte 4) outside the code
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x = u;
    x.code = reinterpret_cast<const uint8_t*>(code) + 2;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    // the cold code: anywhere, both or neither of its pointer and size,
    // aligned; an entry inside it (before or after the hot code) is valid,
    // one past its end or between the two is not
    static int32_t far[1024];
    const int32_t to_cold = int32_t((reinterpret_cast<intptr_t>(cold) - reinterpret_cast<intptr_t>(code)) / 4);
    x = u;
    x.cold = cold;
    x.cold_size = sizeof cold;
    x.entries = far;
    far[0] = 1;
    far[1] = to_cold + 7;  // the last word of the cold code
    CHECK_EQ(reg(x), 0ull);
    van_engine_unregister_units(e, handle);
    far[1] = to_cold + 8;  // past it
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    far[1] = 4;  // past the hot code, not in the cold code
    CHECK_EQ(reg(x) == 0, 4 - to_cold >= 0 && 4 - to_cold < 8);  // unless the cold code happens to be there
    if (handle) van_engine_unregister_units(e, handle);
    far[1] = to_cold;
    x.cold_size = 0;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x.cold_size = sizeof cold;
    x.cold = nullptr;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x.cold = reinterpret_cast<const uint8_t*>(cold) + 2;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x.cold = cold;
    x.cold_size = 6;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x = u;
    entries[1] = -1;  // before the hot code, no cold code
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    entries[1] = 0;
    x = u;
    x.nexits = 0;  // the link's exit is missing
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    static const van_unit_link bad[1] = {{4096, 1}};  // an exit of mode STEP
    x = u;
    x.links = bad;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    x = u;
    x.nics = 4097;
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_INVALID));
    CHECK_EQ(van_engine_register_units(e, nullptr, 1, &handle), uint64_t(VAN_UNIT_E_INVALID));
    // a good one; the first registration fixes the engine's map
    CHECK_EQ(reg(u), 0ull);
    const uint64_t h1 = handle;
    CHECK(h1 != 0);
    x = u;
    x.map = VAN_UNIT_MAP_STATE;
    x.map_hash = van_unit_map_hash(VAN_UNIT_MAP_STATE);
    CHECK_EQ(reg(x), uint64_t(VAN_UNIT_E_ABI));
    CHECK_EQ(reg(u), 0ull);
    CHECK(handle != h1 && handle != 0);
    van_engine_unregister_units(e, h1);
    van_engine_unregister_units(e, h1);  // twice: nothing
    van_engine_unregister_units(e, 0);
    van_engine_destroy(e);
}
