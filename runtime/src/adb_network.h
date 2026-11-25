// SPDX-License-Identifier: GPL-2.0-or-later
//
// adb on the network (runtime/README.md, adb on the network): a TCP
// listener on a network address that does adb's authentication itself
// (adb_auth.h) before a computer reaches the guest's adbd, which the image
// runs without authentication (ro.adb.secure=0). A computer whose key is
// trusted (trusted keys, or allowed always earlier) is in at once; an
// unknown key is the embedder's to allow (key_request, answer()): once,
// always, or not. Only then the connection is relayed to the loopback adb
// forward of the run in progress (upstream_port()), its CNXN first, as the
// computer sent it.
//
// Limits: connections from this host's own addresses are refused (the
// guest's own network leaves through them: a guest app must not become
// adb's shell user) unless refuse_this_host is off; at most max_handshakes
// connections authenticate at once and max_connections are open; a
// handshake has handshake_timeout (the user's answer decision_timeout,
// the connection to the adb forward handshake_timeout again);
// failures_allowed failed handshakes of an address within failure_window,
// one denial, or one question left without an answer, refuse its
// connections for block_time; one key request at a time: another unknown
// computer waits for its turn (asked once the one before ended, one
// question per address, waiting at most decision_timeout); each relay
// direction holds at most relay_buffer bytes.
//
// One thread of its own (start_host_thread()) runs every socket. The
// callbacks run on it and must return at once; they may call answer(),
// set_trusted(), info(), connections() and disconnect(), not stop().
// stop() (and the destructor) closes every connection, ending a request in
// progress (Gone), and returns once the thread ended: no callback runs
// after it.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "adb_auth.h"

namespace van::runtime::adbnet {

struct KeyRequest {
    uint64_t id = 0;
    std::string key;  // base64, as adbkey.pub's first word
    std::string comment;
    std::string fingerprint_md5;
    std::string fingerprint_sha256;
    std::string peer;  // "<IPv4>:<port>"
};

enum class RequestEnd {
    Connected = 0,  // allowed, and the computer signed with that key
    Denied = 1,     // its address refused for block_time
    Gone = 2,       // the computer left or failed, or stop()
    Expired = 3,    // no answer within decision_timeout: refused as after a denial
};

// How a computer got in
enum class Entry {
    TrustedKey = 0,     // a key trusted at the time (trusted keys, or allowed always earlier)
    AllowedOnce = 1,    // the user allowed this connection
    AllowedAlways = 2,  // the user allowed it always with this connection
};

// A computer that is in (relayed to adbd)
struct Connection {
    uint64_t id = 0;
    std::string peer;  // "<IPv4>:<port>"
    std::string fingerprint_md5;
    std::string comment;  // its name as it asked with it; empty for a trusted key
    Entry entry = Entry::TrustedKey;
};

// Why start() failed
enum class StartError {
    None = 0,
    Other = 1,    // a bad option, a system call
    Ports = 2,    // no free port of the range (or the port taken)
    Address = 3,  // the address is not one of this host's
    Keys = 4,     // a bad trusted key, or more than max_trusted_keys
};

class Listener {
public:
    struct Options {
        std::string address;  // IPv4; "" or "0.0.0.0": every interface
        // the first free port of first_port..last_port; first_port 0: one the system picks
        uint16_t first_port = 5555;
        uint16_t last_port = 5585;
        bool refuse_this_host = true;
        // the loopback adb forward's port of the run in progress, 0 without one
        std::function<uint16_t()> upstream_port;
        std::vector<std::string> trusted_keys;  // adbkey.pub lines
        std::function<void(const KeyRequest&)> key_request;
        std::function<void(uint64_t id, RequestEnd end)> request_ended;
        // connections came or went (info())
        std::function<void()> changed;
        std::function<void(const std::string&)> log;
        std::chrono::milliseconds handshake_timeout{10000};
        std::chrono::milliseconds decision_timeout{120000};
        // a denied connection stays (adb shows it as unauthorized) this long
        std::chrono::milliseconds hold_timeout{60000};
        unsigned max_handshakes = 8;
        unsigned max_connections = 16;
        unsigned max_tokens = 10;
        unsigned max_trusted_keys = 64;
        // questions (asked, or waiting for their turn) from one address
        unsigned questions_per_address = 1;
        unsigned failures_allowed = 5;
        std::chrono::milliseconds failure_window{60000};
        std::chrono::milliseconds block_time{60000};
        size_t relay_buffer = 256 * 1024;
    };

    struct Info {
        std::string address;  // "<IPv4>"
        uint16_t port = 0;
        unsigned connections = 0;  // relayed to adbd
        unsigned handshakes = 0;   // authenticating, waiting for the user, or denied
        uint64_t accepted = 0;
        uint64_t refused = 0;
    };

    // Binds and starts its thread; null with the reason (and its kind)
    static std::unique_ptr<Listener> start(Options options, std::string* error, StartError* code = nullptr);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    void stop();
    // The user's answer to request id; false when it is not the request in progress
    bool answer(uint64_t id, Answer answer);
    // Replaces the trusted keys (each line checked first: false with the
    // reason, nothing changed); connections a removed key let in are closed
    bool set_trusted(const std::vector<std::string>& keys, std::string* error);
    Info info() const;
    // The computers in now, in the order they came
    std::vector<Connection> connections() const;
    // Closes the connection of a computer that is in; false when none has id
    bool disconnect(uint64_t id);

private:
    struct Conn;
    struct Loop;
    explicit Listener(Options options);
    bool bind(std::string* error, StartError* code);
    void run();
    void wake();

    Options options_;
    int listen_fd_ = -1;
    int wake_[2] = {-1, -1};
    std::string address_;
    uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<bool> stop_{false};

    mutable std::mutex mutex_;  // the fields below
    std::vector<PublicKey> trusted_;
    uint64_t trusted_generation_ = 0;
    std::vector<std::pair<uint64_t, Answer>> answers_;
    uint64_t pending_request_ = 0;
    std::vector<Connection> live_;
    std::vector<uint64_t> kicks_;  // disconnect()'s, for the thread
    unsigned connections_ = 0;
    unsigned handshakes_ = 0;
    uint64_t accepted_ = 0;
    uint64_t refused_ = 0;
};

}  // namespace van::runtime::adbnet
