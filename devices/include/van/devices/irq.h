// SPDX-License-Identifier: GPL-2.0-or-later
//
// Interrupt lines between the host device models and the UML kernel's
// "van,uml-intc" interrupt controller (devices/README.md, IRQ contract).
//
// A line number is the controller's hwirq: GIC INTID numbering, so the DT
// specifier <0 N flags> (SPI N) is line 32 + N and <1 N flags> (PPI N) is
// line 16 + N. Devices drive lines from any thread; the kernel polls the
// pending set from its vCPU threads. Everything is lock-free (atomics).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

namespace van::devices {

enum class IrqTrigger : uint8_t {
    Level,  // pending while the line is asserted (DT flag 4, level high)
    Edge,   // a rising edge or a pulse latches pending until ack (DT flag 1)
};

class IrqController {
public:
    static constexpr unsigned kSpiBase = 32;
    static constexpr unsigned kPpiBase = 16;
    static constexpr unsigned kDefaultLines = 256;
    static constexpr unsigned kMaxLines = 1024;

    // Called when a line becomes pending while unmasked, on the thread that
    // raised it and possibly under a device lock: it must not block and must
    // not call into a device (set a vCPU's exit request and wake it).
    using KickFn = void (*)(void* opaque, unsigned line);

    explicit IrqController(unsigned lines = kDefaultLines);
    IrqController(const IrqController&) = delete;
    IrqController& operator=(const IrqController&) = delete;

    unsigned size() const { return lines_; }
    unsigned words() const { return words_; }

    // Board setup, and the kernel's irq_set_type(). Lines start as level.
    void configure(unsigned line, IrqTrigger trigger);
    IrqTrigger trigger(unsigned line) const;
    void set_kick(KickFn fn, void* opaque);

    // ---- device side (any thread) ----
    // Level lines are pending while asserted; on edge lines a 0 -> 1
    // transition latches pending.
    void set_level(unsigned line, bool asserted);
    // Latches pending whatever the trigger type (an edge without a level).
    void pulse(unsigned line);

    // ---- kernel side (vCPU threads) ----
    // Lines start masked; the kernel unmasks when a handler is requested.
    void mask(unsigned line);
    void unmask(unsigned line);
    bool masked(unsigned line) const;
    // Clears an edge latch (irq_ack). Level lines stay pending while asserted
    // (handle_level_irq / fasteoi re-pend), so ack is a no-op for them.
    void ack(unsigned line);
    // Pending and unmasked lines of word `word` (lines 64*word .. +63).
    uint64_t pending_word(unsigned word) const;
    bool any_pending() const;
    // Lowest pending unmasked line >= from, or -1.
    int next_pending(unsigned from = 0) const;
    bool pending(unsigned line) const;

    // ---- reset (a guest reboot) ----
    // Returns a line to its power-on state: masked, not asserted, no edge
    // latch. The trigger type set by configure() is kept (board wiring).
    void reset_line(unsigned line);
    // reset_line() for every line.
    void reset();

    // Raw state for diagnostics and tests (ignores the mask).
    bool asserted(unsigned line) const;
    bool latched(unsigned line) const;

private:
    bool valid(unsigned line) const { return line < lines_; }
    void maybe_kick(unsigned line);

    unsigned lines_;
    unsigned words_;
    std::unique_ptr<std::atomic<uint64_t>[]> level_;
    std::unique_ptr<std::atomic<uint64_t>[]> latch_;
    std::unique_ptr<std::atomic<uint64_t>[]> enabled_;
    std::unique_ptr<std::atomic<uint64_t>[]> edge_;
    std::atomic<KickFn> kick_{nullptr};
    std::atomic<void*> kick_opaque_{nullptr};
};

// A device's handle on one line. A default-constructed line is not
// connected and ignores everything.
class IrqLine {
public:
    IrqLine() = default;
    IrqLine(IrqController* controller, unsigned line) : controller_(controller), line_(line) {}

    void set_level(bool asserted) const
    {
        if (controller_) controller_->set_level(line_, asserted);
    }
    void raise() const { set_level(true); }
    void lower() const { set_level(false); }
    void pulse() const
    {
        if (controller_) controller_->pulse(line_);
    }
    bool connected() const { return controller_ != nullptr; }
    unsigned number() const { return line_; }
    IrqController* controller() const { return controller_; }

private:
    IrqController* controller_ = nullptr;
    unsigned line_ = 0;
};

}  // namespace van::devices
