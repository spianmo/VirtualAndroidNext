// SPDX-License-Identifier: GPL-2.0-or-later
//
// A guest pipe without a transport: the devices' PipeConnection (connector
// handshake and dispatch) on a PipeHw that records wakes and host closes.
// The test thread plays the guest driver; every call takes the pipe lock as
// the transports do.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/services/protocol.h"

namespace van_test {

namespace gf = van::devices::goldfish;

class FakePipe final : public gf::PipeHw {
public:
    explicit FakePipe(gf::PipeCore& core) : PipeHw(core), conn(core, *this) {}
    ~FakePipe()
    {
        gf::PipeLockGuard guard(core());
        conn.close(gf::PipeCloseReason::Graceful);
    }
    FakePipe(const FakePipe&) = delete;
    FakePipe& operator=(const FakePipe&) = delete;

    void signal_wake(unsigned flags) override { signalled |= flags; }
    void close_from_host() override { host_closed = true; }

    // qemu_pipe_open_ns(): the connector string with its NUL. False if refused.
    bool open(const std::string& name)
    {
        std::string s = name;
        s.push_back('\0');
        return write(s) == static_cast<int>(s.size());
    }
    int write(std::string_view data)
    {
        gf::PipeLockGuard guard(core());
        AndroidPipeBuffer b{reinterpret_cast<uint8_t*>(const_cast<char*>(data.data())), data.size()};
        return conn.send(&b, 1);
    }
    // One write split into buffers of at most `piece` bytes (one sendBuffers call).
    int write_split(std::string_view data, size_t piece)
    {
        gf::PipeLockGuard guard(core());
        std::vector<AndroidPipeBuffer> bufs;
        for (size_t off = 0; off < data.size(); off += piece) {
            const size_t n = std::min(piece, data.size() - off);
            bufs.push_back({reinterpret_cast<uint8_t*>(const_cast<char*>(data.data() + off)), n});
        }
        return conn.send(bufs.data(), static_cast<int>(bufs.size()));
    }
    // One recvBuffers call of up to `max` bytes; the result code in `code`.
    std::string read(size_t max, int* code = nullptr)
    {
        gf::PipeLockGuard guard(core());
        std::string out(max, '\0');
        AndroidPipeBuffer b{reinterpret_cast<uint8_t*>(out.data()), out.size()};
        const int r = conn.recv(&b, 1);
        if (code) *code = r;
        out.resize(r > 0 ? static_cast<size_t>(r) : 0);
        return out;
    }
    // Everything queued now.
    std::string read_all()
    {
        std::string out;
        for (;;) {
            const std::string chunk = read(64 * 1024);
            if (chunk.empty()) return out;
            out += chunk;
        }
    }
    unsigned poll()
    {
        gf::PipeLockGuard guard(core());
        return conn.poll();
    }
    void wake_on(int flags)
    {
        gf::PipeLockGuard guard(core());
        conn.wake_on(flags);
    }

    gf::PipeConnection conn;
    unsigned signalled = 0;
    bool host_closed = false;
};

// The host's qemud frames in `bytes` (hex headers, as the guest reads them).
// A trailing partial frame is reported as "<partial>".
inline std::vector<std::string> qemud_frames(std::string_view bytes)
{
    std::vector<std::string> out;
    while (!bytes.empty()) {
        if (bytes.size() < 4) {
            out.push_back("<partial>");
            break;
        }
        const size_t n = std::stoul(std::string(bytes.substr(0, 4)), nullptr, 16);
        if (bytes.size() < 4 + n) {
            out.push_back("<partial>");
            break;
        }
        out.emplace_back(bytes.substr(4, n));
        bytes.remove_prefix(4 + n);
    }
    return out;
}

// What libqemud's qemud_channel_send() writes: the header, then the message.
inline void qemud_send(FakePipe& p, std::string_view message)
{
    const std::string frame = van::services::protocol::qemud_frame(message);
    p.write(std::string_view(frame).substr(0, 4));
    p.write(std::string_view(frame).substr(4));
}

}  // namespace van_test
