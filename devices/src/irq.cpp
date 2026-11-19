// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/irq.h"

#include <algorithm>
#include <bit>

namespace van::devices {
namespace {

std::unique_ptr<std::atomic<uint64_t>[]> make_words(unsigned words)
{
    auto p = std::make_unique<std::atomic<uint64_t>[]>(words);
    for (unsigned i = 0; i < words; i++) {
        p[i].store(0, std::memory_order_relaxed);
    }
    return p;
}

constexpr uint64_t bit_of(unsigned line) { return uint64_t{1} << (line % 64); }

}  // namespace

IrqController::IrqController(unsigned lines)
    : lines_(std::clamp(lines, 1u, kMaxLines)),
      words_((lines_ + 63) / 64),
      level_(make_words(words_)),
      latch_(make_words(words_)),
      enabled_(make_words(words_)),
      edge_(make_words(words_))
{
}

void IrqController::configure(unsigned line, IrqTrigger trigger)
{
    if (!valid(line)) return;
    if (trigger == IrqTrigger::Edge) {
        edge_[line / 64].fetch_or(bit_of(line), std::memory_order_acq_rel);
    } else {
        edge_[line / 64].fetch_and(~bit_of(line), std::memory_order_acq_rel);
    }
}

IrqTrigger IrqController::trigger(unsigned line) const
{
    if (!valid(line)) return IrqTrigger::Level;
    return (edge_[line / 64].load(std::memory_order_acquire) & bit_of(line)) ? IrqTrigger::Edge
                                                                              : IrqTrigger::Level;
}

void IrqController::set_kick(KickFn fn, void* opaque)
{
    kick_opaque_.store(opaque, std::memory_order_release);
    kick_.store(fn, std::memory_order_release);
}

void IrqController::maybe_kick(unsigned line)
{
    if (!pending(line)) return;
    if (KickFn fn = kick_.load(std::memory_order_acquire)) {
        fn(kick_opaque_.load(std::memory_order_acquire), line);
    }
}

void IrqController::set_level(unsigned line, bool asserted)
{
    if (!valid(line)) return;
    const unsigned w = line / 64;
    const uint64_t b = bit_of(line);
    if (!asserted) {
        level_[w].fetch_and(~b, std::memory_order_acq_rel);
        return;
    }
    const uint64_t old = level_[w].fetch_or(b, std::memory_order_acq_rel);
    if (old & b) return;  // already asserted: no edge, still pending if level
    if (edge_[w].load(std::memory_order_acquire) & b) {
        latch_[w].fetch_or(b, std::memory_order_acq_rel);
    }
    maybe_kick(line);
}

void IrqController::pulse(unsigned line)
{
    if (!valid(line)) return;
    latch_[line / 64].fetch_or(bit_of(line), std::memory_order_acq_rel);
    maybe_kick(line);
}

void IrqController::mask(unsigned line)
{
    if (!valid(line)) return;
    enabled_[line / 64].fetch_and(~bit_of(line), std::memory_order_acq_rel);
}

void IrqController::unmask(unsigned line)
{
    if (!valid(line)) return;
    enabled_[line / 64].fetch_or(bit_of(line), std::memory_order_acq_rel);
}

bool IrqController::masked(unsigned line) const
{
    if (!valid(line)) return true;
    return (enabled_[line / 64].load(std::memory_order_acquire) & bit_of(line)) == 0;
}

void IrqController::ack(unsigned line)
{
    if (!valid(line)) return;
    latch_[line / 64].fetch_and(~bit_of(line), std::memory_order_acq_rel);
}

uint64_t IrqController::pending_word(unsigned word) const
{
    if (word >= words_) return 0;
    const uint64_t level = level_[word].load(std::memory_order_acquire);
    const uint64_t edge = edge_[word].load(std::memory_order_acquire);
    const uint64_t latch = latch_[word].load(std::memory_order_acquire);
    uint64_t pending = ((level & ~edge) | latch) & enabled_[word].load(std::memory_order_acquire);
    if (word == words_ - 1 && lines_ % 64) {
        pending &= (uint64_t{1} << (lines_ % 64)) - 1;
    }
    return pending;
}

bool IrqController::any_pending() const
{
    for (unsigned w = 0; w < words_; w++) {
        if (pending_word(w)) return true;
    }
    return false;
}

int IrqController::next_pending(unsigned from) const
{
    for (unsigned w = from / 64; w < words_; w++) {
        uint64_t bits = pending_word(w);
        if (w == from / 64) {
            bits &= ~uint64_t{0} << (from % 64);
        }
        if (bits) {
            return static_cast<int>(w * 64 + static_cast<unsigned>(std::countr_zero(bits)));
        }
    }
    return -1;
}

bool IrqController::pending(unsigned line) const
{
    if (!valid(line)) return false;
    return (pending_word(line / 64) & bit_of(line)) != 0;
}

void IrqController::reset_line(unsigned line)
{
    if (!valid(line)) return;
    const unsigned w = line / 64;
    const uint64_t b = bit_of(line);
    enabled_[w].fetch_and(~b, std::memory_order_acq_rel);
    level_[w].fetch_and(~b, std::memory_order_acq_rel);
    latch_[w].fetch_and(~b, std::memory_order_acq_rel);
}

void IrqController::reset()
{
    for (unsigned w = 0; w < words_; w++) {
        enabled_[w].store(0, std::memory_order_release);
        level_[w].store(0, std::memory_order_release);
        latch_[w].store(0, std::memory_order_release);
    }
}

bool IrqController::asserted(unsigned line) const
{
    if (!valid(line)) return false;
    return (level_[line / 64].load(std::memory_order_acquire) & bit_of(line)) != 0;
}

bool IrqController::latched(unsigned line) const
{
    if (!valid(line)) return false;
    return (latch_[line / 64].load(std::memory_order_acquire) & bit_of(line)) != 0;
}

}  // namespace van::devices
