// SPDX-License-Identifier: GPL-2.0-or-later
#include "port_models.h"

#include <algorithm>

namespace van::runtime {

using devices::virtio::ConsolePort;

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
             std::to_string(modem_.dials()) + " dials refused, " + std::to_string(modem_.sms()) + " SMS taken";
    }
    return s;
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
