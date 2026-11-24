// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host modem of the stock images' radio HAL from API 36 on
// (android.hardware.radio-service.ranchu, which opens the virtio-serial
// port named "modem", vendor.qemu.vport.modem): a phone with no SIM card
// that finds no network ("No service"). Its own code; the protocol is the
// HAL's (AOSP device/generic/goldfish hals/radio, read for the protocol
// only):
//
//  - A command is a line ending in CR (LF is ignored). Every command gets
//    its whole reply at once: the HAL waits up to 3 s for each and, after a
//    timeout, closes the port and opens it again with its init sequence.
//  - A reply is "\r" + lines, each ending in "\r": information lines, then
//    the final result OK, ERROR, "+CME ERROR: <n>" (numeric errors from
//    AT+CMEE=1 or 2 on, the HAL's second init command; ERROR before) or
//    "+CMS ERROR: <n>" (SMS). The separators are a bare CR: the HAL finds
//    the end of a plain value by "\rOK\r".
//  - No echo (ATE is accepted and ignored); results are always verbose.
//  - State: the radio's power (AT+CFUN; off at start), the CMEE mode, the
//    registration report modes (AT+CREG, AT+CGREG, AT+CEREG) and the mute
//    switch, for as long as the model lives (as a real modem's across the
//    HAL's restarts). A CFUN change reports the registration state
//    (unsolicited, after the final result) for each report mode on.
//  - No SIM: AT+CPIN? and every SIM command answer +CME ERROR: 10. Never
//    registered (state 0, not searching); the operator queries answer
//    +CME ERROR: 30 (no network service), and so do calls, supplementary
//    services, USSD and data; SMS: AT+CMGD (no SIM storage) +CME ERROR:
//    10, AT+CNMA OK, the other SMS commands +CMS ERROR: 302.
//  - The few queries whose HAL filter takes only their own reply (AT+CTEC,
//    AT+CFUN?, AT+CGSN, AT+WRMP?, AT+CCSS?, AT+CSCB?, AT+CSCA?, AT+CUSATD?)
//    get one, so no request waits for the HAL's timeout, but AT+CMGS and
//    AT+CMGW: the HAL waits for the "> " prompt of a modem that sends, and
//    without a SIM Android sends no SMS; every other command it does not
//    know answers +CME ERROR: 4 (not supported) at once.
//  - A line that is not a command (no "AT" first) answers ERROR (+CME
//    ERROR: 4 in numeric mode); a line longer than kMaxLine is dropped up
//    to its CR and answered the same way.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace van::devices::modem {

class AtModem {
public:
    static constexpr size_t kMaxLine = 1024;
    // AT+CGSN's IMEI: fixed, in the test range (first digits 00), Luhn-valid
    static constexpr std::string_view kImei = "004999010640000";

    // Guest bytes in any split: appends the reply of every command line
    // they complete to out.
    void receive(const uint8_t* data, size_t len, std::string& out);
    // The reply to one command line (without its CR), as receive() frames it.
    std::string reply(std::string_view line);
    // Forgets a partial line (the port was closed or opened again); the
    // modem's state stays.
    void restart_framing();

    bool radio_on() const { return cfun_; }
    uint64_t commands() const { return commands_; }
    // Commands answered "not supported" and lines that were not commands.
    uint64_t unsupported() const { return unsupported_; }

private:
    void answer(std::string_view line, std::string& out);
    std::string error(int cme) const;

    std::string line_;
    bool overlong_ = false;  // the current line passed kMaxLine: dropped up to its CR
    bool cfun_ = false;
    int cmee_ = 0;
    int creg_ = 0, cgreg_ = 0, cereg_ = 0;
    int clip_ = 0, clir_ = 0, ccwa_ = 0;
    bool mute_ = false;
    uint64_t commands_ = 0;
    uint64_t unsupported_ = 0;
};

}  // namespace van::devices::modem
