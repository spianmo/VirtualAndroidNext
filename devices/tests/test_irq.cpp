// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <thread>
#include <vector>

#include "check.h"
#include "van/devices/irq.h"

using namespace van::devices;

TEST(level_line_pending_while_asserted)
{
    IrqController c;
    const unsigned line = IrqController::kSpiBase + 17;
    c.configure(line, IrqTrigger::Level);
    c.unmask(line);
    CHECK(!c.any_pending());
    c.set_level(line, true);
    CHECK(c.pending(line));
    c.ack(line);  // level lines re-pend while asserted
    CHECK(c.pending(line));
    CHECK_EQ(c.next_pending(), static_cast<int>(line));
    c.set_level(line, false);
    CHECK(!c.pending(line));
    CHECK_EQ(c.next_pending(), -1);
}

TEST(edge_line_latches_until_ack)
{
    IrqController c;
    const unsigned line = IrqController::kSpiBase + 59;
    c.configure(line, IrqTrigger::Edge);
    c.unmask(line);
    c.set_level(line, true);
    CHECK(c.pending(line));
    c.set_level(line, false);
    CHECK(c.pending(line));  // latched
    c.ack(line);
    CHECK(!c.pending(line));
    c.pulse(line);
    CHECK(c.pending(line));
    c.ack(line);
    c.set_level(line, true);
    c.ack(line);
    c.set_level(line, true);  // no new edge while high
    CHECK(!c.pending(line));
}

TEST(mask_hides_but_keeps_state)
{
    IrqController c;
    const unsigned line = 40;
    c.configure(line, IrqTrigger::Edge);
    CHECK(c.masked(line));
    c.pulse(line);
    CHECK(!c.pending(line));
    CHECK(c.latched(line));
    c.unmask(line);
    CHECK(c.pending(line));
    c.mask(line);
    CHECK(!c.any_pending());
}

TEST(pending_words_and_bounds)
{
    IrqController c(130);
    CHECK_EQ(c.size(), 130u);
    CHECK_EQ(c.words(), 3u);
    for (unsigned l : {0u, 63u, 64u, 129u}) {
        c.unmask(l);
        c.set_level(l, true);
    }
    CHECK_EQ(c.pending_word(0), (1ull << 0) | (1ull << 63));
    CHECK_EQ(c.pending_word(1), 1ull);
    CHECK_EQ(c.pending_word(2), 1ull << 1);
    CHECK_EQ(c.next_pending(1), 63);
    CHECK_EQ(c.next_pending(65), 129);
    c.set_level(500, true);  // out of range: ignored
    CHECK(!c.pending(500));
    CHECK_EQ(c.trigger(500), IrqTrigger::Level);
}

namespace {
std::atomic<unsigned> g_kicks{0};
void count_kick(void*, unsigned) { g_kicks++; }
}  // namespace

TEST(kick_only_for_unmasked_new_pending)
{
    IrqController c;
    c.set_kick(count_kick, nullptr);
    g_kicks = 0;
    const unsigned line = 52;
    c.set_level(line, true);
    CHECK_EQ(g_kicks.load(), 0u);  // masked
    c.set_level(line, false);
    c.unmask(line);
    c.set_level(line, true);
    CHECK_EQ(g_kicks.load(), 1u);
    c.set_level(line, true);  // no change
    CHECK_EQ(g_kicks.load(), 1u);
    c.pulse(line);
    CHECK_EQ(g_kicks.load(), 2u);
}

TEST(irq_line_handle)
{
    IrqController c;
    IrqLine none;
    none.raise();  // no controller: no-op
    CHECK(!none.connected());
    IrqLine l(&c, 33);
    c.unmask(33);
    l.raise();
    CHECK(c.pending(33));
    l.lower();
    CHECK(!c.pending(33));
    CHECK_EQ(l.number(), 33u);
}

TEST(concurrent_raisers)
{
    IrqController c;
    for (unsigned l = 32; l < 96; l++) {
        c.configure(l, IrqTrigger::Edge);
        c.unmask(l);
    }
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 4; t++) {
        threads.emplace_back([&c, t] {
            for (int i = 0; i < 1000; i++) c.pulse(32 + (t * 16 + static_cast<unsigned>(i)) % 64);
        });
    }
    for (auto& th : threads) th.join();
    unsigned seen = 0;
    for (int l = c.next_pending(); l >= 0; l = c.next_pending(static_cast<unsigned>(l) + 1)) {
        c.ack(static_cast<unsigned>(l));
        seen++;
    }
    CHECK_EQ(seen, 64u);
    CHECK(!c.any_pending());
}

TEST(reset_masks_and_clears_lines)
{
    IrqController c;
    c.configure(40, IrqTrigger::Edge);
    c.configure(41, IrqTrigger::Level);
    c.configure(42, IrqTrigger::Edge);
    for (unsigned l : {40u, 41u, 42u}) c.unmask(l);
    c.pulse(40);
    c.set_level(41, true);
    c.pulse(42);
    CHECK(c.pending(40) && c.pending(41) && c.pending(42));

    // One line: masked, deasserted, latch cleared, trigger kept.
    c.reset_line(40);
    CHECK(c.masked(40));
    CHECK(!c.latched(40));
    CHECK(!c.pending(40));
    CHECK(c.trigger(40) == IrqTrigger::Edge);
    CHECK(c.pending(41) && c.pending(42));
    c.unmask(40);
    CHECK(!c.pending(40));  // the old edge does not come back

    // Every line.
    c.reset();
    for (unsigned l : {40u, 41u, 42u}) {
        CHECK(c.masked(l));
        CHECK(!c.asserted(l));
        CHECK(!c.latched(l));
    }
    CHECK(!c.any_pending());
    CHECK(c.trigger(41) == IrqTrigger::Level);
    CHECK(c.trigger(42) == IrqTrigger::Edge);
    c.unmask(41);
    c.unmask(42);
    CHECK(!c.any_pending());
    c.reset_line(5000);  // out of range: ignored
}
