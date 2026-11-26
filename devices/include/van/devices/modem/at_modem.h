// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host modem of the stock images' radio HAL from API 36 on
// (android.hardware.radio-service.ranchu, which opens the virtio-serial
// port named "modem", vendor.qemu.vport.modem). Its own code; the protocol
// is the HAL's (AOSP device/generic/goldfish hals/radio, read for the
// protocol only) and 3GPP TS 27.007's. Two cards:
//
//  - No SIM (the default; Options::sim false): a phone with no SIM card
//    that finds no network ("No service").
//  - The virtual SIM (Options::sim): the SIM of sim_card.h, registered at
//    home on its network ("Virtual Network", short "Virtual", 310 260:
//    the stock emulator's, whose data APN the stock images' APN list has)
//    over LTE with a good signal, mobile data on the guest's eth0 (the
//    HAL's data interface) with the slirp network's addresses, and no
//    real calls or SMS.
//
// The protocol:
//
//  - A command is a line ending in CR (LF is ignored). Every command gets
//    its whole reply at once: the HAL waits up to 3 s for each and, after a
//    timeout, closes the port and opens it again with its init sequence.
//  - A reply is "\r" + lines, each ending in "\r": information lines, then
//    the final result OK, ERROR, "+CME ERROR: <n>" (numeric errors from
//    AT+CMEE=1 or 2 on, the HAL's second init command; ERROR before) or
//    "+CMS ERROR: <n>" (SMS). The separators are a bare CR: the HAL finds
//    the end of a plain value by "\rOK\r". Unsolicited result codes follow
//    the final result, each line ending in "\r". The HAL's reader knows a
//    fixed set of "+..." lines (a line it does not know makes it reopen
//    the port): every line of a reply to a command the HAL sends is one
//    of them.
//  - No echo (ATE is accepted and ignored); results are always verbose.
//  - ATA, ATH, AT+CHLD=... and AT+VTS=... get no result at all: the HAL
//    sends them without waiting for one, and a result that came later
//    would answer its next question (calls.h).
//  - State: the radio's power (AT+CFUN; off at start), the CMEE mode, the
//    registration report modes (AT+CREG, AT+CGREG, AT+CEREG), the mute
//    switch, and with the virtual SIM the network selection mode and the
//    PDP contexts, for as long as the model lives (as a real modem's
//    across the HAL's restarts). A CFUN change reports the registration
//    state (unsolicited, after the final result) for each report mode on.
//  - A line that is not a command (no "AT" first) answers ERROR (+CME
//    ERROR: 4 in numeric mode); a line longer than kMaxLine is dropped up
//    to its CR and answered the same way.
//
// No SIM:
//  - AT+CPIN? and every SIM command answer +CME ERROR: 10. Never
//    registered (state 0, not searching); the operator queries answer
//    +CME ERROR: 30 (no network service), and so do calls (but an
//    emergency number's, which goes to the host: calls.h), supplementary
//    services, USSD and data; SMS: AT+CMGD (no SIM storage) +CME ERROR:
//    10, AT+CNMA OK, the other SMS commands +CMS ERROR: 302.
//  - The few queries whose HAL filter takes only their own reply (AT+CTEC,
//    AT+CFUN?, AT+CGSN, AT+WRMP?, AT+CCSS?, AT+CSCB?, AT+CSCA?, AT+CUSATD?)
//    get one, so no request waits for the HAL's timeout, but AT+CMGS and
//    AT+CMGW: the HAL waits for the "> " prompt of a modem that sends, and
//    without a SIM Android sends no SMS; every other command it does not
//    know answers +CME ERROR: 4 (not supported) at once.
//
// The virtual SIM:
//  - SIM: AT+CPIN? READY, AT+CICCID and AT+CIMI the card's (plain values),
//    AT+CNUM its number, AT+CRSM its files (sim_card.h). No PIN: AT+CLCK's
//    queries of the SIM and FDN locks answer unlocked, a lock change, a PIN
//    entry or change +CME ERROR: 3 (AT+CPINR, which the HAL asks then,
//    3 retries); the card has no logical channels or applications to
//    open (AT+CCHO +CME ERROR: 22, AT+CSIM, AT+CGLA, AT^MBAU, AT+CUSATE
//    and AT+CUSATT +CME ERROR: 4) and no SIM toolkit.
//  - Network: while the radio is on, registered at home (stat 1, TAC
//    kTac, cell kCell, E-UTRAN) on every report (AT+CREG?, AT+CGREG?,
//    AT+CEREG? and the unsolicited lines), the operator in the three forms
//    of the HAL's query AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;+COPS=3,2;+COPS?
//    (names unquoted: the HAL's parser keeps quotes; the selection mode
//    in its first line only, its other lines say 0, the only form the
//    HAL's parser takes) and AT+COPS? alone numeric, the only single-line
//    form the HAL reads (the format is a command line's: AT+COPS=3,<f>
//    holds for the rest of its line);
//    automatic selection (AT+COPS=1 to the virtual network kept, to another
//    +CME ERROR: 30). The HAL never asks the registration or the signal
//    (it keeps what it was told), so with the radio on the modem pushes
//    the registration (each report mode on) and the signal (+CSQ: LTE
//    RSSI 25, RSRP -85 dBm, RSRQ -7 dB, SNR 15 dB, CQI 15: four bars)
//    after AT+CFUN=1 and after every AT+CFUN?, the last command of the
//    HAL's init: a HAL that started again learns them anew. Radio off:
//    not registered, operator queries +CME ERROR: 30. Commands joined by
//    ';' run in order with one final result (the first error ends them).
//  - Data: AT+CGDCONT defines or deletes a context (cid 1..kMaxContexts,
//    type IP, IPV6 or IPV4V6, any APN); AT+CGCONTRDP=<cid> answers a
//    defined context's settings in the HAL's form, kDataAddress/kDataPrefix,
//    gateway kDataGateway, one DNS server kDataDns (the HAL reads the rest
//    of the line as one address), which the HAL sets on eth0: the slirp
//    network of virtio-net (runtime/README.md). AT+CGACT, AT+CGATT and
//    AT+CGPADDR as TS 27.007 has them; no packet domain events (+CGEV is
//    no line the HAL knows).
//  - Calls (calls.h): simulated calls on the virtual network (an outgoing
//    one dials, alerts, then is active; incoming ones from the host's
//    incoming_call()), and calls handed to the host (an emergency number's
//    always; every outgoing one with Options::outgoing_to_host), listed by
//    AT+CLCC; each change the guest did not make itself is an unsolicited
//    RING, the HAL's one call indication. The radio's off (AT+CFUN=0)
//    ends every call.
//  - SMS: AT+CMGS (with a length) and AT+CMGW (with any parameters: the
//    HAL sends its format string's "%d,%d") give the "> " prompt; the PDU
//    after it (ending in Ctrl-Z; ESC cancels: OK) is taken and dropped:
//    +CMGS: <ref> (0..255, counting) or +CMGW: 1, then OK. The HAL takes only
//    that answer (an error waits for its 3 s timeout and reopens the
//    port), so Android shows the message sent although nothing leaves
//    the device. No SMS ever arrives. AT+CSCA? an empty centre.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/modem/calls.h"
#include "van/devices/modem/sim_card.h"

namespace van::devices::modem {

class AtModem {
public:
    static constexpr size_t kMaxLine = 1024;
    // AT+CGSN's IMEI: fixed, in the test range (first digits 00), Luhn-valid
    static constexpr std::string_view kImei = "004999010640000";

    // The virtual SIM's network (AT+COPS) and cell (the registration's)
    static constexpr std::string_view kOperatorLong = "Virtual Network";
    static constexpr std::string_view kOperatorShort = "Virtual";
    static constexpr std::string_view kOperatorNumeric = SimCard::kHomeNetwork;
    static constexpr std::string_view kTac = "0001";
    static constexpr std::string_view kCell = "00000001";
    // A data call's settings (AT+CGCONTRDP): the slirp network's guest
    // address (its DHCP start for virtio-net), router and DNS
    static constexpr std::string_view kDataAddress = "10.0.2.15";
    static constexpr int kDataPrefix = 24;
    static constexpr std::string_view kDataGateway = "10.0.2.2";
    static constexpr std::string_view kDataDns = "10.0.2.3";
    static constexpr int kMaxContexts = 15;

    struct Options {
        bool sim = false;  // the virtual SIM; false: no SIM card
        // calls.h: the host takes calls handed to it (an emergency call
        // fails without), and every outgoing call goes to it
        bool call_host = false;
        bool outgoing_to_host = false;
    };
    // Each command line and its whole reply (the reply's unsolicited lines
    // included), as the modem answered it; a dialled number, a USSD string
    // and an SMS PDU are left out of it
    using Trace = std::function<void(std::string_view line, std::string_view reply)>;

    AtModem() = default;
    explicit AtModem(Options options) : options_(options) {}

    // Guest bytes in any split: appends the reply of every command line
    // they complete to out.
    void receive(const uint8_t* data, size_t len, std::string& out);
    // The reply to one command line (without its CR), as receive() frames it.
    std::string reply(std::string_view line);
    // Forgets a partial line or SMS PDU (the port was closed or opened
    // again); the modem's state stays.
    void restart_framing();
    void set_trace(Trace trace) { trace_ = std::move(trace); }

    // ---- calls (calls.h) ----
    // The clock of the calls' timed changes (null: none happen); kept
    void set_clock(const Clock* clock) { clock_ = clock; }
    // A line per call change (no numbers)
    void set_call_log(Calls::Log log) { calls_.set_log(std::move(log)); }
    // Every outgoing call to the host (with Options::call_host) or simulated
    void set_outgoing_to_host(bool on) { options_.outgoing_to_host = on; }
    // When advance() has something to do (the clock's ns; 0: nothing)
    uint64_t next_deadline() const { return calls_.next_deadline(); }
    // The calls' timed changes due now: RING appended to out for them
    void advance(std::string& out);
    // The host's side (calls.h), each a RING appended to out for a change:
    // false (nothing changed) as Calls says, and without the virtual SIM's
    // registration (its radio on) for an incoming call
    bool incoming_call(std::string_view number, std::string& out);
    // incoming_call() of a good number would ring now
    bool can_take_incoming_call() const { return options_.sim && cfun_ && calls_.room_for_incoming(); }
    bool remote_hangup(std::string& out);
    // -1: no such call handed to the host; 0 or 1 (changed)
    int handoff_state(uint32_t id, Calls::HostState state, std::string& out);
    std::vector<Calls::Event> take_call_events() { return calls_.take_events(); }
    const Calls& calls() const { return calls_; }

    bool sim() const { return options_.sim; }
    bool radio_on() const { return cfun_; }
    uint64_t commands() const { return commands_; }
    // Commands answered "not supported" and lines that were not commands.
    uint64_t unsupported() const { return unsupported_; }
    // The virtual SIM's counts: data calls set up (AT+CGCONTRDP answered),
    // dials (ATD), SMS taken (AT+CMGS and AT+CMGW PDUs)
    uint64_t data_calls() const { return data_calls_; }
    uint64_t dials() const { return dials_; }
    uint64_t sms() const { return sms_; }

private:
    // A command's answer: information lines, the final result, then
    // unsolicited lines
    struct Reply {
        std::vector<std::string> info;
        std::string final;
        std::vector<std::string> unsolicited;
        bool none = false;  // no result at all (calls.h)
    };
    struct Context {
        bool defined = false;
        bool active = false;
        std::string type;
        std::string apn;
    };

    void answer(std::string_view line, std::string& out);
    void finish_pdu(std::string& out, bool cancel);
    std::string error(int cme) const;
    // One command without "AT" (a basic command or "+..."), as no-SIM's or
    // the virtual SIM's
    void no_sim(std::string_view c, Reply& r);
    void with_sim(std::string_view c, Reply& r);
    void common(std::string_view name, std::string_view rest, Reply& r, bool& done);
    void registration_lines(std::vector<std::string>& lines) const;
    std::string registration(std::string_view name, int mode, bool read) const;
    std::string signal() const;
    static void frame(const Reply& r, std::string& out);

    Options options_;
    SimCard card_;
    Trace trace_;
    std::string line_;
    bool overlong_ = false;  // the current line passed kMaxLine: dropped up to its CR
    // after an SMS prompt: the PDU until Ctrl-Z (cmgw_: AT+CMGW's)
    bool pdu_ = false;
    bool cmgw_ = false;
    std::string pdu_text_;
    bool cfun_ = false;
    int cmee_ = 0;
    int creg_ = 0, cgreg_ = 0, cereg_ = 0;
    int clip_ = 0, clir_ = 0, ccwa_ = 0;
    bool mute_ = false;
    int cops_mode_ = 0;    // AT+COPS: 0 automatic, 1 manual
    int cops_format_ = 2;  // AT+COPS=3,<f> within a command line
    bool cops_format_set_ = false;  // the line set it (the HAL's operator query)
    bool attached_ = true;
    Context contexts_[kMaxContexts + 1];
    uint64_t commands_ = 0;
    uint64_t unsupported_ = 0;
    uint64_t data_calls_ = 0;
    uint64_t dials_ = 0;
    uint64_t sms_ = 0;
    uint8_t message_ref_ = 0;
    // calls.h: the calls (their network: the virtual SIM with the radio on)
    Calls calls_;
    const Clock* clock_ = nullptr;
    uint64_t now() const { return clock_ ? clock_->now_ns() : 0; }
    void sync_calls();
    // AT+CLCC, AT+CHLD, AT+VTS (done when it was one of them)
    void call_command(std::string_view name, std::string_view rest, Reply& r, bool& done);
    // ATD, ATA, ATH
    void call_basic(std::string_view c, Reply& r);
};

}  // namespace van::devices::modem
