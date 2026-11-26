// SPDX-License-Identifier: GPL-2.0-or-later
#include "port_models.h"

#include <algorithm>

namespace van::runtime {

using devices::virtio::ConsolePort;

void ModelEndpoint::attached(ConsolePort& port)
{
    std::lock_guard lock(mu_);
    port_ = &port;
}

bool ModelEndpoint::host_push(const std::function<void(std::string& out)>& fn)
{
    ConsolePort* port = nullptr;
    {
        std::lock_guard lock(mu_);
        if (stopped_ || !port_) return false;
        port = port_;
    }
    bool ran = false;
    port->run_locked([&] {
        std::lock_guard lock(mu_);
        if (stopped_) return;
        ran = true;
        std::string out;
        fn(out);
        if (closed_ || out.empty()) return;
        pending_ += out;
        flush(*port);
    });
    return ran;
}

size_t ModelEndpoint::on_data(ConsolePort& port, const uint8_t* data, size_t len)
{
    std::lock_guard lock(mu_);
    // after stop(), or the guest's bytes from before its close: dropped
    if (stopped_ || closed_) return len;
    in_data_ = true;
    size_t taken = 0;
    while (taken < len && waiting() <= kMaxPending) {
        const size_t n = std::min(kPiece, len - taken);
        receive(data + taken, n, pending_);
        taken += n;
        guest_bytes_ += n;
        flush(port);
    }
    in_data_ = false;
    if (taken < len) refused_ = true;
    return taken;
}

void ModelEndpoint::flush(ConsolePort& port)
{
    // a write's on_writable() comes back here: the outer loop writes on
    if (flushing_) return;
    flushing_ = true;
    while (waiting() > 0) {
        const size_t n = port.write(pending_.data() + pending_off_, waiting());
        if (n == 0) break;
        pending_off_ += n;
        reply_bytes_ += n;
    }
    if (waiting() == 0) {
        pending_.clear();
        pending_off_ = 0;
    } else if (pending_off_ >= kMaxPending) {
        pending_.erase(0, pending_off_);
        pending_off_ = 0;
    }
    flushing_ = false;
}

void ModelEndpoint::on_writable(ConsolePort& port)
{
    std::lock_guard lock(mu_);
    if (stopped_) return;
    flush(port);
    // the guest bytes refused while replies waited, now that there is room
    // (never from inside on_data, whose return value counts)
    if (refused_ && !in_data_ && waiting() <= kMaxPending) {
        refused_ = false;
        port.resume_read();
    }
}

void ModelEndpoint::on_guest_open(ConsolePort& port, bool open)
{
    std::lock_guard lock(mu_);
    if (stopped_) return;
    closed_ = !open;
    restart();
    pending_.clear();
    pending_off_ = 0;
    // what the port still holds of the closer's bytes is read (and dropped)
    if (!open && refused_ && !in_data_) {
        refused_ = false;
        port.resume_read();
    }
}

void ModelEndpoint::stop()
{
    std::lock_guard lock(mu_);
    if (stopped_) return;
    stopped_ = true;
    pending_.clear();
    pending_off_ = 0;
    if (log_) log_(summary());
}

uint64_t ModelEndpoint::guest_bytes() const
{
    std::lock_guard lock(mu_);
    return guest_bytes_;
}

uint64_t ModelEndpoint::reply_bytes() const
{
    std::lock_guard lock(mu_);
    return reply_bytes_;
}

size_t ModelEndpoint::pending() const
{
    std::lock_guard lock(mu_);
    return waiting();
}

// ---- the modem ----

uint64_t ModemEndpoint::commands() const
{
    std::lock_guard lock(mu_);
    return modem_.commands();
}

uint64_t ModemEndpoint::unsupported() const
{
    std::lock_guard lock(mu_);
    return modem_.unsupported();
}

bool ModemEndpoint::radio_on() const
{
    std::lock_guard lock(mu_);
    return modem_.radio_on();
}

uint64_t ModemEndpoint::data_calls() const
{
    std::lock_guard lock(mu_);
    return modem_.data_calls();
}

std::string ModemEndpoint::summary() const
{
    std::string s = "modem: " + std::to_string(modem_.commands()) + " commands (not supported " +
                    std::to_string(modem_.unsupported()) + "), radio " + (modem_.radio_on() ? "on" : "off");
    if (modem_.sim()) {
        s += "; virtual SIM: " + std::to_string(modem_.data_calls()) + " data calls, " +
             std::to_string(modem_.dials()) + " dials, " + std::to_string(modem_.sms()) + " SMS taken";
    }
    const Calls::Counts& c = modem_.calls().counts();
    if (!(c.simulated || c.handed || c.refused || c.incoming)) return s;
    s += "; calls: " + std::to_string(c.simulated) + " simulated, " + std::to_string(c.handed) +
         " handed to the host (" + std::to_string(c.emergency) + " emergency), " + std::to_string(c.refused) +
         " refused, " + std::to_string(c.incoming) + " incoming (" + std::to_string(c.answered) + " answered)";
    return s;
}

// ---- the modem's calls ----

ModemEndpoint::ModemEndpoint(Log log, devices::modem::AtModem::Options options, Trace trace, CallHooks calls)
    : ModelEndpoint(log), modem_(options), events_(std::move(calls.events)),
      timer_(calls.scheduler, [this] { on_timer(); })
{
    modem_.set_trace(std::move(trace));
    if (log) modem_.set_call_log([log](const std::string& line) { log("modem: " + line); });
    if (calls.scheduler) modem_.set_clock(&calls.scheduler->clock());
}

void ModemEndpoint::stop()
{
    // no lock held: a timer callback that runs takes the console's and ours
    timer_.cancel();
    ModelEndpoint::stop();
}

void ModemEndpoint::receive(const uint8_t* data, size_t len, std::string& out)
{
    modem_.receive(data, len, out);
    after_change();
}

void ModemEndpoint::after_change()
{
    registered_.store(modem_.sim() && modem_.radio_on());
    for (const Calls::Event& e : modem_.take_call_events()) {
        if (events_) events_(e);
    }
    if (!timer_.usable()) return;
    const uint64_t next = modem_.next_deadline();
    if (next) {
        timer_.arm_at(next);
    } else {
        timer_.disarm();
    }
}

void ModemEndpoint::on_timer()
{
    host_push([this](std::string& out) {
        modem_.advance(out);
        after_change();
    });
}

bool ModemEndpoint::incoming_call(std::string_view number)
{
    bool rc = false;
    host_push([&](std::string& out) {
        rc = modem_.incoming_call(number, out);
        after_change();
    });
    return rc;
}

bool ModemEndpoint::can_take_incoming_call() const
{
    std::lock_guard lock(mu_);
    return modem_.can_take_incoming_call();
}

bool ModemEndpoint::remote_hangup()
{
    bool rc = false;
    host_push([&](std::string& out) {
        rc = modem_.remote_hangup(out);
        after_change();
    });
    return rc;
}

int ModemEndpoint::handoff_state(uint32_t id, Calls::HostState state)
{
    int rc = -1;
    host_push([&](std::string& out) {
        rc = modem_.handoff_state(id, state, out);
        after_change();
    });
    return rc;
}

void ModemEndpoint::set_outgoing_to_host(bool on)
{
    std::lock_guard lock(mu_);
    modem_.set_outgoing_to_host(on);
}

ModemEndpoint::Calls::Counts ModemEndpoint::call_counts() const
{
    std::lock_guard lock(mu_);
    return modem_.calls().counts();
}

std::vector<uint32_t> ModemEndpoint::open_handoffs() const
{
    std::lock_guard lock(mu_);
    return modem_.calls().open_handoffs();
}

// ---- the UWB controller ----

uint64_t UwbEndpoint::commands() const
{
    std::lock_guard lock(mu_);
    return uci_.commands();
}

uint64_t UwbEndpoint::resets() const
{
    std::lock_guard lock(mu_);
    return uci_.resets();
}

std::string UwbEndpoint::summary() const
{
    return "uwb: " + std::to_string(uci_.commands()) + " commands (resets " + std::to_string(uci_.resets()) +
           ", rejected " + std::to_string(uci_.rejected()) + ")";
}

}  // namespace van::runtime
