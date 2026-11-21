// SPDX-License-Identifier: GPL-2.0-or-later
//
// Engine micro-benchmarks: ns per guest instruction for a dependent ADD
// chain, a load-add-store loop, a branchy loop with calls, a SIMD FMLA loop,
// a NEON copy loop (LDP/STP Q), a CAS loop (fused) and a LDADDAL loop, and
// the SVC round trip. Each workload checks its result, so a wrong engine
// fails the test; the timings are reported, never judged.
//
//   engine_bench [--scale N] [--profile]
//     --scale N    multiplies the iteration counts (default 1)
//     --profile    engines count block entries (VAN_ENGINE_F_PROFILE)
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "guest.h"

using namespace a64;
using testenv::Guest;

namespace {

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;

double best_of(int reps, Guest& g, uint64_t pc, void (*reset)(Guest&)) {
    double best = 1e30;
    for (int r = 0; r < reps; ++r) {
        reset(g);
        const auto t0 = std::chrono::steady_clock::now();
        g.run(pc);
        const auto t1 = std::chrono::steady_clock::now();
        best = std::min(best, std::chrono::duration<double, std::nano>(t1 - t0).count());
    }
    return best;
}

int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "bench result check failed: %s\n", what);
        ++failures;
    }
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t scale = 1;
    van_engine_config cfg{};
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--scale") && i + 1 < argc) scale = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--profile")) cfg.flags |= VAN_ENGINE_F_PROFILE;
    }
    const int reps = 5;

    // 1. Dependent ADD chain: 200 x (add x1, x1, #1) per iteration.
    {
        Guest g(&cfg);
        const uint64_t iters = 20000 * scale;
        std::vector<uint32_t> c;
        li(c, 0, iters);
        for (int i = 0; i < 200; ++i) c.push_back(addi(1, 1, 1));
        c.push_back(subsi(0, 0, 1));
        c.push_back(bcond(NE, -201));
        c.push_back(svc(0));
        g.load(kCode, c);
        static uint64_t n;
        n = iters;
        const double ns = best_of(reps, g, kCode, [](Guest& h) {
            h.st.x[0] = 0;
            h.st.x[1] = 0;
        });
        expect(g.st.x[1] == 200 * iters, "add chain");
        const double insns = double(iters) * 202;
        std::printf("add_chain        %7.3f ns/insn  (%.0f guest insns)\n", ns / insns, insns);
        (void)n;
    }

    // 2. Load-add-store: 64 x (ldr; add; str) per iteration, TLB hits.
    {
        Guest g(&cfg);
        g.map(kData);
        const uint64_t iters = 20000 * scale;
        std::vector<uint32_t> c;
        li(c, 0, iters);
        li(c, 10, kData);
        const size_t top = c.size();
        for (int i = 0; i < 64; ++i) {
            c.push_back(ldr_u(3, 2, 10, uint32_t((i * 8) & 1023)));
            c.push_back(addr(3, 3, 2));
            c.push_back(str_u(3, 3, 10, uint32_t(2048 + ((i * 8) & 1023))));
        }
        c.push_back(subsi(0, 0, 1));
        c.push_back(bcond(NE, int32_t(top) - int32_t(c.size())));
        c.push_back(svc(0));
        g.load(kCode, c);
        for (int i = 0; i < 128; ++i) g.wr64(kData + 8 * i, 1);
        const double ns = best_of(reps, g, kCode, [](Guest& h) { h.st.x[3] = 0; });
        expect(g.st.x[3] == 64 * iters, "load-add-store");
        const double insns = double(iters) * (64 * 3 + 2);
        std::printf("load_add_store   %7.3f ns/insn  (%.0f guest insns)\n", ns / insns, insns);
    }

    // 3. Branchy loop: data-dependent branches, a fused compare, a call.
    {
        Guest g(&cfg);
        const uint64_t iters = 400000 * scale;
        std::vector<uint32_t> c;
        li(c, 0, iters);
        // L: and x2, x0, #3 ; cbz x2, A ; cmp x2, #2 ; b.eq B ; add x3, x3, #1 ; b C
        // A: add x4, x4, #1 ; b C
        // B: bl F
        // C: subs x0, x0, #1 ; b.ne L ; svc #0
        // F: add x5, x5, #1 ; ret
        const int32_t L = int32_t(c.size());
        c.push_back(0x92400402u);      // and x2, x0, #3
        c.push_back(cbz(2, 5));        // -> A
        c.push_back(cmpi(2, 2));
        c.push_back(bcond(EQ, 5));     // -> B
        c.push_back(addi(3, 3, 1));
        c.push_back(b(4));             // -> C
        c.push_back(addi(4, 4, 1));    // A
        c.push_back(b(2));             // -> C
        c.push_back(bl(4));            // B -> F
        c.push_back(subsi(0, 0, 1));   // C
        c.push_back(bcond(NE, L - int32_t(c.size())));
        c.push_back(svc(0));
        c.push_back(addi(5, 5, 1));    // F
        c.push_back(ret());
        g.load(kCode, c);
        const double ns = best_of(reps, g, kCode, [](Guest& h) {
            h.st.x[3] = h.st.x[4] = h.st.x[5] = 0;
        });
        // Paths per x0 mod 4: 0 -> 6, 1 -> 8, 2 -> 9 (with the call), 3 -> 8.
        uint64_t q[4] = {0, 0, 0, 0};
        for (uint64_t k = 1; k <= iters; ++k) q[k & 3]++;
        expect(g.st.x[4] == q[0] && g.st.x[5] == q[2] && g.st.x[3] == q[1] + q[3], "branchy");
        const double insns = double(q[0] * 6 + q[1] * 8 + q[2] * 9 + q[3] * 8);
        std::printf("branchy          %7.3f ns/insn  (%.0f guest insns)\n", ns / insns, insns);
    }

    // 5. SIMD: 32 x (fmla v{k}.4s, v30.4s, v31.4s) per iteration.
    {
        Guest g(&cfg);
        const uint64_t iters = 20000 * scale;
        std::vector<uint32_t> c;
        li(c, 0, iters);
        const size_t top = c.size();
        for (uint32_t k = 0; k < 32; ++k) c.push_back(0x4e3fcfc0u | (k % 30));  // fmla vk.4s, v30.4s, v31.4s
        c.push_back(subsi(0, 0, 1));
        c.push_back(bcond(NE, int32_t(top) - int32_t(c.size())));
        c.push_back(svc(0));
        g.load(kCode, c);
        const double ns = best_of(reps, g, kCode, [](Guest& h) {
            for (int v = 0; v < 30; ++v) h.st.v[v][0] = h.st.v[v][1] = 0;
            h.st.v[30][0] = h.st.v[30][1] = 0x3f8000003f800000ull;  // 1.0f
            h.st.v[31][0] = h.st.v[31][1] = 0x3f8000003f800000ull;
        });
        // v0, v1 get two FMLAs per iteration (k = 0..31 mod 30), v2..v29 one.
        float f;
        std::memcpy(&f, &g.st.v[0][0], 4);
        expect(f == float(2 * iters), "simd fmla");
        const double insns = double(iters) * 34;
        std::printf("simd_fmla        %7.3f ns/insn  (%.0f guest insns)\n", ns / insns, insns);
    }

    // 6. NEON copy: 1 KiB with ldp q / stp q per iteration (TLB hits).
    {
        Guest g(&cfg);
        g.map(kData);
        const uint64_t iters = 20000 * scale;
        std::vector<uint32_t> c;
        li(c, 0, iters);
        li(c, 10, kData);
        li(c, 11, kData + 2048);
        const size_t top = c.size();
        for (uint32_t i = 0; i < 32; ++i) {
            c.push_back(ldp_q(0, 1, 10, int32_t(32 * (i % 16))));
            c.push_back(stp_q(0, 1, 11, int32_t(32 * (i % 16))));
        }
        c.push_back(subsi(0, 0, 1));
        c.push_back(bcond(NE, int32_t(top) - int32_t(c.size())));
        c.push_back(svc(0));
        g.load(kCode, c);
        for (int i = 0; i < 64; ++i) g.wr64(kData + 8 * i, 0x1111111111111111ull * uint64_t(i & 15));
        const double ns = best_of(reps, g, kCode, [](Guest&) {});
        expect(g.rd64(kData + 2048 + 8 * 63) == g.rd64(kData + 8 * 63), "neon copy");
        const double insns = double(iters) * 66;
        std::printf("neon_copy        %7.3f ns/insn  (%.0f guest insns)\n", ns / insns, insns);
    }

    // 7. ART's CAS loop (ldaxr; cmp; b.ne; stlxr; cbnz), fused, as a counter;
    //    8. the same loop with an extended-register CMP, which the fusion
    //    does not match; 9. the same counter with LDADDAL.
    for (int kind = 0; kind < 3; ++kind) {
        Guest g(&cfg);
        g.map(kData);
        const uint64_t iters = 400000 * scale;
        std::vector<uint32_t> c;
        li(c, 0, iters);
        li(c, 1, kData);
        const int32_t top = int32_t(c.size());
        if (kind < 2) {
            c.push_back(ldr_u(3, 3, 1, 0));                  // L: ldr x3, [x1]
            c.push_back(addi(4, 3, 1));                      //    add x4, x3, #1
            c.push_back(ldxr(3, 2, 1, true));                //    ldaxr x2, [x1]
            c.push_back(kind == 0 ? cmpr(2, 3)               //    cmp x2, x3
                                  : 0xEB23605Fu);            //    cmp x2, x3, uxtx
            c.push_back(bcond(NE, -4));                      //    b.ne L
            c.push_back(stxr(3, 5, 4, 1, true));             //    stlxr w5, x4, [x1]
            c.push_back(cbnz(5, -4, false));                 //    cbnz w5, (ldaxr)
        } else {
            c.push_back(movz(4, 1));
            c.push_back(lse(0, 3, 4, 2, 1, true, true));     // ldaddal x4, x2, [x1]
        }
        c.push_back(subsi(0, 0, 1));
        c.push_back(bcond(NE, top - int32_t(c.size())));
        c.push_back(svc(0));
        g.load(kCode, c);
        const double ns = best_of(reps, g, kCode, [](Guest& h) { h.wr64(kData, 0); });
        static const char* const names[] = {"cas_loop_fused  ", "cas_loop_plain  ", "ldaddal_loop    "};
        expect(g.rd64(kData) == iters, names[kind]);
        const double insns = double(iters) * (kind < 2 ? 9 : 4);
        std::printf("%s %7.3f ns/insn  (%.0f guest insns)\n", names[kind], ns / insns, insns);
    }

    // 4. SVC round trip: each SVC leaves van_run and the caller resumes.
    {
        Guest g(&cfg);
        g.load(kCode, {addi(0, 0, 1), svc(0), b(-2)});
        const uint64_t n = 200000 * scale;
        g.st.pc = kCode;
        double best = 1e30;
        for (int r = 0; r < reps; ++r) {
            g.st.x[0] = 0;
            g.st.pc = kCode;
            const auto t0 = std::chrono::steady_clock::now();
            for (uint64_t i = 0; i < n; ++i) van_run(g.c, &g.st, 0, &g.ex);
            const auto t1 = std::chrono::steady_clock::now();
            best = std::min(best, std::chrono::duration<double, std::nano>(t1 - t0).count());
        }
        expect(g.st.x[0] == n, "svc round trip");
        std::printf("svc_round_trip   %7.1f ns/exit\n", best / double(n));
    }

    return failures ? 1 : 0;
}
