// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's adbd over the board's vsock (guest_adb.h).
#include "guest_adb.h"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>

#include "van/devices/virtio/vsock.h"

namespace van::runtime::android {

namespace adb {

namespace {

void put32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint32_t get32(const std::string& s, size_t at)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t{static_cast<uint8_t>(s[at + static_cast<size_t>(i)])} << (8 * i);
    return v;
}

}  // namespace

std::string encode(const Message& m)
{
    uint32_t sum = 0;
    for (char c : m.data) sum += static_cast<uint8_t>(c);
    std::string out;
    out.reserve(kHeaderSize + m.data.size());
    put32(out, m.command);
    put32(out, m.arg0);
    put32(out, m.arg1);
    put32(out, static_cast<uint32_t>(m.data.size()));
    put32(out, sum);
    put32(out, m.command ^ 0xffffffffu);
    out += m.data;
    return out;
}

void Reader::feed(const uint8_t* data, size_t len)
{
    if (at_ > 0 && at_ == buf_.size()) {
        buf_.clear();
        at_ = 0;
    }
    buf_.append(reinterpret_cast<const char*>(data), len);
}

bool Reader::next(Message& out)
{
    if (bad_ || buf_.size() - at_ < kHeaderSize) return false;
    const uint32_t command = get32(buf_, at_);
    const uint32_t length = get32(buf_, at_ + 12);
    if (get32(buf_, at_ + 20) != (command ^ 0xffffffffu) || length > kMaxPayload) {
        bad_ = true;
        return false;
    }
    if (buf_.size() - at_ < kHeaderSize + length) return false;
    out.command = command;
    out.arg0 = get32(buf_, at_ + 4);
    out.arg1 = get32(buf_, at_ + 8);
    out.data.assign(buf_, at_ + kHeaderSize, length);
    at_ += kHeaderSize + length;
    return true;
}

std::vector<Message> ShellSession::start()
{
    return {Message{kCnxn, kVersion, kMaxPayload, std::string("host::\0", 7)}};
}

std::vector<Message> ShellSession::on_message(const Message& m)
{
    std::vector<Message> out;
    if (done_ || failed()) return out;
    switch (m.command) {
    case kAuth:
        error_ = "the guest's adbd wants authentication (ro.adb.secure=1)";
        break;
    case kCnxn:
        if (!connected_) {
            connected_ = true;
            std::string open = "shell:" + command_;
            open.push_back('\0');
            out.push_back(Message{kOpen, kLocalId, 0, std::move(open)});
        }
        break;
    case kOkay:
        if (m.arg1 == kLocalId) remote_ = m.arg0;
        break;
    case kWrte:
        if (m.arg1 == kLocalId) {
            output_ += m.data;
            out.push_back(Message{kOkay, kLocalId, m.arg0, {}});
        }
        break;
    case kClse:
        if (m.arg1 == kLocalId || m.arg1 == 0) {
            if (!remote_) {
                error_ = "the guest's adbd refused the shell stream";
                break;
            }
            out.push_back(Message{kClse, kLocalId, remote_, {}});
            done_ = true;
        }
        break;
    default:
        break;
    }
    return out;
}

}  // namespace adb

namespace {

namespace dv = van::devices::virtio;

// The host end of the connection: what the guest sent, its state
class Client final : public dv::VsockStreamHandler {
public:
    void on_connected(dv::VsockStream&) override
    {
        std::lock_guard lock(mu);
        connected = true;
        cv.notify_all();
    }
    size_t on_data(dv::VsockStream&, const uint8_t* data, size_t len) override
    {
        std::lock_guard lock(mu);
        in.append(reinterpret_cast<const char*>(data), len);
        cv.notify_all();
        return len;
    }
    void on_writable(dv::VsockStream&) override
    {
        std::lock_guard lock(mu);
        writable = true;
        cv.notify_all();
    }
    void on_closed(dv::VsockStream&, dv::VsockCloseReason) override
    {
        std::lock_guard lock(mu);
        closed = true;
        cv.notify_all();
    }

    std::mutex mu;
    std::condition_variable cv;
    bool connected = false;
    bool writable = false;
    bool closed = false;
    std::string in;
};

constexpr auto kSlice = std::chrono::milliseconds(50);

}  // namespace

bool guest_shell(dv::VirtioVsock& vsock, uint32_t port, const std::string& command, std::chrono::milliseconds timeout,
                 const std::atomic<bool>& cancel, std::string* output, std::string* why)
{
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + timeout;
    auto fail = [why](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    auto client = std::make_shared<Client>();
    std::shared_ptr<dv::VsockStream> stream = vsock.connect(port, client);
    if (!stream) return fail("the guest's vsock driver is not live");
    // waits for pred under the client's lock, in slices that see cancel
    auto wait = [&](std::unique_lock<std::mutex>& lock, auto pred) {
        while (!pred()) {
            if (cancel.load() || Clock::now() >= deadline) return false;
            client->cv.wait_for(lock, kSlice);
        }
        return true;
    };
    auto send = [&](const std::string& bytes) {
        size_t done = 0;
        while (done < bytes.size()) {
            {
                std::lock_guard lock(client->mu);
                client->writable = false;
            }
            done += stream->write(bytes.data() + done, bytes.size() - done);
            if (done == bytes.size()) break;
            std::unique_lock lock(client->mu);
            if (!wait(lock, [&] { return client->writable || client->closed; }) || client->closed) return false;
        }
        return true;
    };
    bool ok = false;
    std::string reason;
    {
        std::unique_lock lock(client->mu);
        if (!wait(lock, [&] { return client->connected || client->closed; }) || !client->connected) {
            reason = cancel.load() ? "cancelled" : "the guest did not accept vsock port " + std::to_string(port);
        }
    }
    adb::ShellSession session(command);
    adb::Reader reader;
    if (reason.empty()) {
        for (const auto& m : session.start()) {
            if (!send(adb::encode(m))) reason = "the connection closed";
        }
    }
    while (reason.empty() && !session.done()) {
        std::string got;
        {
            std::unique_lock lock(client->mu);
            if (!wait(lock, [&] { return !client->in.empty() || client->closed; })) {
                reason = cancel.load() ? "cancelled" : "no answer within " + std::to_string(timeout.count()) + " ms";
                break;
            }
            got.swap(client->in);
            if (got.empty() && client->closed) {
                reason = "the guest closed the connection";
                break;
            }
        }
        reader.feed(reinterpret_cast<const uint8_t*>(got.data()), got.size());
        adb::Message m;
        while (reason.empty() && reader.next(m)) {
            for (const auto& reply : session.on_message(m)) {
                if (!send(adb::encode(reply))) reason = "the connection closed";
            }
            if (session.failed()) reason = session.error();
            if (session.done()) break;
        }
        if (reader.bad()) reason = "a malformed adb message";
    }
    ok = reason.empty() && session.done();
    stream->close();
    if (output) *output = session.output();
    if (!ok) return fail(reason.empty() ? "the shell did not finish" : reason);
    return true;
}

namespace {

// The settings tool's one line, without its line ending
std::string one_line(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// A value of the setting: a decimal integer (the tool's error lines are not)
bool integer_value(const std::string& s)
{
    const size_t digits = s.size() - (!s.empty() && s[0] == '-');
    return digits >= 1 && digits <= 10 &&
           std::all_of(s.end() - static_cast<std::ptrdiff_t>(digits), s.end(),
                       [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

GuestSetting ensure_vibrate_input_devices(const GuestShell& shell)
{
    GuestSetting r;
    std::string out, why;
    if (!shell(kVibrateGet, &out, &why)) {
        r.detail = "reading it: " + why;
        return r;
    }
    out = one_line(out);
    if (out.empty() || out.find_first_of("\r\n") != std::string::npos || out.size() > 64) {
        r.detail = "reading it gave '" + out.substr(0, 64) + "'";
        return r;
    }
    if (integer_value(out)) {
        r.outcome = GuestSetting::Outcome::Kept;
        r.detail = out;
        return r;
    }
    if (out != "null") {
        r.detail = "reading it gave '" + out + "'";
        return r;
    }
    if (!shell(kVibrateSet, &out, &why)) {
        r.detail = "setting it: " + why;
        return r;
    }
    out = one_line(out);
    if (out != "1") {
        r.detail = "setting it gave '" + out.substr(0, 64) + "'";
        return r;
    }
    r.outcome = GuestSetting::Outcome::Set;
    return r;
}

}  // namespace van::runtime::android
