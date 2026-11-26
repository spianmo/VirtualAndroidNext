// SPDX-License-Identifier: GPL-2.0-or-later
//
// Console port endpoints that answer the guest with a protocol model of
// devices/ (runtime/README.md, Console ports): the radio HAL's modem
// (devices' AtModem) and the UWB HAL's controller (devices' UciController),
// which the Android extension adds on the ports "modem" and "uwb".
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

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
// nothing and logs its counts once.
class ModelEndpoint : public PortEndpoint {
public:
    static constexpr size_t kPiece = 256;
    static constexpr size_t kMaxPending = 16 * 1024;
    using Log = std::function<void(const std::string&)>;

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
    mutable std::recursive_mutex mu_;

private:
    void flush(devices::virtio::ConsolePort& port);
    size_t waiting() const { return pending_.size() - pending_off_; }

    Log log_;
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
// each command line and its reply (a dialled number, a USSD string and an
// SMS PDU left out), on the console's thread under the endpoint's lock.
class ModemEndpoint final : public ModelEndpoint {
public:
    using Trace = devices::modem::AtModem::Trace;
    explicit ModemEndpoint(Log log, devices::modem::AtModem::Options options = {}, Trace trace = nullptr)
        : ModelEndpoint(std::move(log)), modem_(options)
    {
        modem_.set_trace(std::move(trace));
    }
    uint64_t commands() const;
    uint64_t unsupported() const;
    bool radio_on() const;
    bool sim() const { return modem_.sim(); }
    uint64_t data_calls() const;

private:
    void receive(const uint8_t* data, size_t len, std::string& out) override { modem_.receive(data, len, out); }
    void restart() override { modem_.restart_framing(); }
    std::string summary() const override;

    devices::modem::AtModem modem_;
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
