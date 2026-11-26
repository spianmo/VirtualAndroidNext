// SPDX-License-Identifier: GPL-2.0-or-later
//
// Console port endpoints that answer the guest with a protocol model of
// devices/ (runtime/README.md, Console ports): the radio HAL's modem
// (devices' AtModem) and the UWB HAL's controller (devices' UciController),
// which the Android extension adds on the ports "modem" and "uwb".
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/modem/at_modem.h"
#include "van/devices/uwb/uci_controller.h"
#include "van/runtime/port_endpoint.h"

namespace van::runtime {

// A byte-stream model's host end of a port. The guest's bytes go to the
// model as they come, in pieces of at most kPiece bytes, and its replies
// go to the port in order from the callback that completed them. Replies
// the port has no room for (the guest is not reading) wait here; while
// more than kMaxPending bytes wait, the endpoint takes no more guest bytes
// (a generic port's guest writes wait, a console port buffers them) until
// the port's on_writable(). The guest's open of the port restarts the
// model's framing and drops the replies still waiting (the last opener's);
// after the guest's close, guest bytes still held (a process that wrote
// and exited) are read and dropped. Callbacks run under the console's
// transport lock and never block; from stop() on the endpoint answers
// nothing and logs its counts once. A model may also speak first
// (host_push(): from a host thread, in the callbacks' lock order).
class ModelEndpoint : public PortEndpoint {
public:
    static constexpr size_t kPiece = 256;
    static constexpr size_t kMaxPending = 16 * 1024;
    using Log = std::function<void(const std::string&)>;

    void attached(devices::virtio::ConsolePort& port) override;
    size_t on_data(devices::virtio::ConsolePort& port, const uint8_t* data, size_t len) override;
    void on_guest_open(devices::virtio::ConsolePort& port, bool open) override;
    void on_writable(devices::virtio::ConsolePort& port) override;
    void stop() override;

    // Guest bytes the model took, reply bytes the port took, replies waiting
    uint64_t guest_bytes() const;
    uint64_t reply_bytes() const;
    size_t pending() const;

protected:
    explicit ModelEndpoint(Log log) : log_(std::move(log)) {}
    // Under the endpoint's lock
    virtual void receive(const uint8_t* data, size_t len, std::string& out) = 0;
    virtual void restart() = 0;
    virtual std::string summary() const = 0;
    // From a host thread that holds no lock the port's callbacks take:
    // fn(out) under the console's transport lock and the endpoint's lock,
    // its bytes to the guest after the replies before them (dropped while
    // the guest has the port closed); false (fn not run) before attached()
    // or after stop(), or while the console has no transport
    bool host_push(const std::function<void(std::string& out)>& fn);
    mutable std::recursive_mutex mu_;

private:
    void flush(devices::virtio::ConsolePort& port);
    size_t waiting() const { return pending_.size() - pending_off_; }

    Log log_;
    devices::virtio::ConsolePort* port_ = nullptr;  // attached()'s
    std::string pending_;  // replies from pending_off_ on
    size_t pending_off_ = 0;
    bool flushing_ = false;
    bool in_data_ = false;
    bool refused_ = false;  // on_data took less than it was offered
    bool closed_ = false;   // the guest closed the port (not yet open again)
    bool stopped_ = false;
    uint64_t guest_bytes_ = 0;
    uint64_t reply_bytes_ = 0;
};

// The radio HAL's modem ("modem", devices' AtModem): no SIM, no network;
// or with options.sim the virtual SIM on its virtual network. With a trace,
// each command line and its reply (a dialled number, a USSD string, an SMS
// PDU and the calls' numbers left out), on the console's thread under the
// endpoint's lock.
//
// Calls (devices' calls.h): with a scheduler, the calls' timed changes (a
// simulated call's alerting and answer, a ringing call's RING, an
// unanswered call's end) run on its thread; the modem's events for the
// host (a call handed to it, the guest's end of one) go to CallHooks::events
// as they happen, under the console's transport lock and the endpoint's
// (post them on; never block), and each call change is a line of the log
// (no number). The host's side (the pushes below) comes from a host thread
// that holds no lock the callbacks take.
struct ModemCallHooks {
    devices::Scheduler* scheduler = nullptr;  // null: no timed change happens
    std::function<void(const devices::modem::Calls::Event&)> events;
};

class ModemEndpoint final : public ModelEndpoint {
public:
    using Trace = devices::modem::AtModem::Trace;
    using Calls = devices::modem::Calls;
    using CallHooks = ModemCallHooks;
    explicit ModemEndpoint(Log log, devices::modem::AtModem::Options options = {}, Trace trace = nullptr,
                           CallHooks calls = {});
    void stop() override;
    uint64_t commands() const;
    uint64_t unsupported() const;
    bool radio_on() const;
    bool sim() const { return modem_.sim(); }
    uint64_t data_calls() const;

    // The host's side of the calls (AtModem's): false or -1 as the modem
    // says, and before the port is attached or after stop()
    bool incoming_call(std::string_view number);
    bool remote_hangup();
    int handoff_state(uint32_t id, Calls::HostState state);
    void set_outgoing_to_host(bool on);
    // The virtual SIM registered (its radio on): an incoming call may come
    bool registered() const { return registered_.load(); }
    // An incoming call of a good number would ring now (the modem's
    // state under the endpoint's lock: registered, no call that rings,
    // dials or alerts, room for one more); any thread
    bool can_take_incoming_call() const;
    // The calls' counts and the hand-offs whose guest side is open
    Calls::Counts call_counts() const;
    std::vector<uint32_t> open_handoffs() const;

private:
    void receive(const uint8_t* data, size_t len, std::string& out) override;
    void restart() override { modem_.restart_framing(); }
    std::string summary() const override;
    // Under the endpoint's lock: the modem's events to the hook, the
    // registration's flag, the timer at the next timed change
    void after_change();
    void on_timer();

    devices::modem::AtModem modem_;
    std::function<void(const Calls::Event&)> events_;
    std::atomic<bool> registered_{false};
    devices::Timer timer_;  // last: destroyed before the state it touches
};

// The UWB HAL's controller ("uwb"): the stack's initialization (devices'
// UciController)
class UwbEndpoint final : public ModelEndpoint {
public:
    explicit UwbEndpoint(Log log) : ModelEndpoint(std::move(log)) {}
    uint64_t commands() const;
    uint64_t resets() const;

private:
    void receive(const uint8_t* data, size_t len, std::string& out) override { uci_.receive(data, len, out); }
    void restart() override { uci_.restart_framing(); }
    std::string summary() const override;

    devices::uwb::UciController uci_;
};

}  // namespace van::runtime
