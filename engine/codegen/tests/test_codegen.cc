// SPDX-License-Identifier: GPL-2.0-or-later
//
// codegen-unit: the generator's view of the region ABI agrees with the
// engine's (the ABI version, a register map whose hash is the engine's
// van_unit_map_hash), then the encoder (test_encoder.cc) and descent and
// lowering (test_lowering.cc).
#include <cstdio>

#include "check_util.h"
#include "van/codegen.h"
#include "van/engine.h"

int g_failures = 0;

namespace {

void expect(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "check failed: %s\n", what);
        ++g_failures;
    }
}

void map_tests() {
    expect(van_codegen_abi_version() == VAN_UNIT_ABI_VERSION, "ABI version");
    expect(van_codegen_version() == VAN_CODEGEN_VERSION && VAN_CODEGEN_VERSION >= 1, "generator version");

    // The pinned map: 20 registers, SP among them, each host once, never x18,
    // only hosts of the region pool (x0-x15, x19, x21, x22, x28).
    uint32_t words[33];
    words[0] = VAN_UNIT_ABI_VERSION;
    int pinned = 0;
    bool seen[32] = {};
    for (uint32_t g = 0; g < 32; ++g) {
        const int h = van_codegen_host_reg(VAN_UNIT_MAP_PINNED, g);
        words[1 + g] = h < 0 ? 0xffu : uint32_t(h);
        if (h < 0) continue;
        ++pinned;
        expect(h != 18, "never host register 18");
        expect(h <= 15 || h == 19 || h == 21 || h == 22 || h == 28, "host in the region pool");
        expect(!seen[h], "each host once");
        seen[h] = true;
    }
    expect(pinned == 20, "20 pinned registers");
    expect(van_codegen_host_reg(VAN_UNIT_MAP_PINNED, 31) >= 0, "SP pinned");
    expect(van_codegen_host_reg(VAN_UNIT_MAP_PINNED, 18) < 0, "guest register 18 in the state");
    expect(van_code_hash(words, 33) == van_unit_map_hash(VAN_UNIT_MAP_PINNED), "pinned map hash");

    for (uint32_t g = 0; g < 32; ++g) {
        expect(van_codegen_host_reg(VAN_UNIT_MAP_STATE, g) < 0, "state map keeps everything in the state");
        words[1 + g] = 0xffu;
    }
    expect(van_code_hash(words, 33) == van_unit_map_hash(VAN_UNIT_MAP_STATE), "state map hash");
    expect(van_codegen_host_reg(7, 0) < 0 && van_codegen_host_reg(VAN_UNIT_MAP_PINNED, 32) < 0, "bad input");
}

}  // namespace

int main() {
    map_tests();
    run_encoder_tests();
    run_lowering_tests();
    if (g_failures) {
        std::fprintf(stderr, "codegen-unit: %d failures\n", g_failures);
        return 1;
    }
    std::printf("codegen-unit: ok\n");
    return 0;
}
