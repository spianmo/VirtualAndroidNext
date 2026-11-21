// SPDX-License-Identifier: GPL-2.0-or-later
//
// ThreadSanitizer suppressions of the engine's multi-threaded tests, built
// into their executables: the runtime reads them at startup (no
// TSAN_OPTIONS needed), and other builds ignore the function.
//
// Only the slow paths' plain copies to and from guest memory
// (van_guest_copy, van_guest_zero in src/exec.cc). The engine runs guest
// loads, stores and instruction fetches as host accesses, so a guest program
// whose threads race (a flag one vCPU stores and another loads, a writer
// vCPU storing to code that other vCPUs translate, as cross-modifying code
// does) races on the host too; the gadgets that do most guest accesses, and
// the guest's barriers, are not instrumented. A report is suppressed when
// one of its two accesses is such a copy (a leaf, so the copy's own access);
// everything else the slow paths do (TLB, provider callbacks, statistics)
// stays checked, which engine-tsan-scope verifies. race_top cannot be used:
// the top frame of a copy's access is the runtime's memcpy.
extern "C" const char* __tsan_default_suppressions();
extern "C" const char* __tsan_default_suppressions() {
    return "race:van_guest_copy\n"
           "race:van_guest_zero\n";
}
