// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-snd (sound.h). The pacing of the streams follows the previous
// VirtualAndroid project's hw/android/va_audio.c (GPL-2.0-or-later): output
// at real time within a lead, a stream that fell behind resumed from now
// without a burst, silence without a host.
#include "van/devices/virtio/sound.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

constexpr const char* kLog = "virtio-snd";
// An item's information larger than this is refused (the driver's is 32)
constexpr uint32_t kMaxInfoSize = 4096;

uint32_t le32(const uint8_t* p)
{
    uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, sizeof v); }
void put64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, sizeof v); }

const char* name(uint8_t direction) { return direction == snd::kDirectionOutput ? "output" : "input"; }

unsigned io_queue(uint8_t direction) { return direction == snd::kDirectionOutput ? snd::kQueueTx : snd::kQueueRx; }

}  // namespace

VirtioSound::VirtioSound(Options options)
    : options_(options), timer_(options.scheduler, [this] { service(); })
{
    if (options_.queue_size == 0) options_.queue_size = 64;
    streams_[snd::kStreamOutput].direction = snd::kDirectionOutput;
    streams_[snd::kStreamInput].direction = snd::kDirectionInput;
}

VirtioSound::~VirtioSound()
{
    // the transport is gone (it unbinds the device first): no other thread
    // reaches the streams but a timer callback, which finds no link
    timer_.cancel();
    clear_streams();
}

uint16_t VirtioSound::queue_max_size(unsigned index) const
{
    (void)index;
    return options_.queue_size;
}

void VirtioSound::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    uint8_t space[snd::kConfigSize] = {};
    put32(space + 4, snd::kStreams);  // jacks 0, streams, chmaps 0, controls 0
    std::memcpy(dst, space + offset, len);
}

void VirtioSound::bind(VirtioHost* host)
{
    link_.bind(host);
    // unbound: no queue and no timer callback reaches the streams any more
    if (!host) clear_streams();
}

void VirtioSound::reset()
{
    // under the transport lock; the queues are gone with what they held
    clear_streams();
}

void VirtioSound::clear_streams()
{
    for (Stream& s : streams_) {
        stop_host(s);
        s.queue.clear();
        s.has_params = false;
        s.state = State::Idle;
        s.origin_ns = s.frames = 0;
        s.hold_since = 0;
    }
}

uint64_t VirtioSound::frames_ns(const Stream& s, uint64_t frames) const
{
    return s.rate ? frames * kNsPerSec / s.rate : 0;
}

void VirtioSound::queue_notify(VirtioTransport& t, unsigned index)
{
    switch (index) {
    case snd::kQueueControl:
        control(t);
        break;
    case snd::kQueueTx:
    case snd::kQueueRx:
        io(t, index);
        break;
    default:
        // the event queue: its buffers stay with the driver (no events)
        break;
    }
}

void VirtioSound::service()
{
    locked([this](VirtioTransport& t) { pace(t); });
}

VirtioSound::Counts VirtioSound::counts(uint32_t stream) const
{
    Counts c{};
    if (stream >= snd::kStreams) return c;
    if (!locked([&](VirtioTransport&) { c = streams_[stream].counts; })) c = streams_[stream].counts;
    return c;
}

bool VirtioSound::running(uint32_t stream) const
{
    bool r = false;
    if (stream >= snd::kStreams) return r;
    if (!locked([&](VirtioTransport&) { r = streams_[stream].state == State::Running; }))
        r = streams_[stream].state == State::Running;
    return r;
}

bool VirtioSound::host_on(uint32_t stream) const
{
    bool r = false;
    if (stream >= snd::kStreams) return r;
    if (!locked([&](VirtioTransport&) { r = streams_[stream].host; })) r = streams_[stream].host;
    return r;
}

size_t VirtioSound::queued(uint32_t stream) const
{
    size_t n = 0;
    if (stream >= snd::kStreams) return n;
    if (!locked([&](VirtioTransport&) { n = streams_[stream].queue.size(); })) n = streams_[stream].queue.size();
    return n;
}

// ---- control queue ----

void VirtioSound::control(VirtioTransport& t)
{
    SplitVirtqueue* q = t.queue(snd::kQueueControl);
    if (!q) return;
    const GuestMemory& m = t.memory();
    DescriptorChain c;
    bool answered = false;
    std::vector<uint8_t> payload;
    for (;;) {
        const SplitVirtqueue::Pop r = q->pop(c);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        payload.clear();
        uint32_t code = 0;
        uint32_t status = snd::kStatusBadMsg;
        if (c.readable_bytes >= snd::kHdrSize && c.read(m, 0, &code, sizeof code) == sizeof code) {
            status = command(t, c, code, payload);
        }
        if (status != snd::kStatusOk && status != snd::kStatusNotSupp) {
            log(LogLevel::GuestError, kLog, "request 0x%x refused (0x%x)", code, status);
        }
        uint32_t written = 0;
        if (c.writable_bytes >= snd::kHdrSize) {
            written = static_cast<uint32_t>(c.write(m, 0, &status, sizeof status));
            if (status == snd::kStatusOk && !payload.empty()) {
                written += static_cast<uint32_t>(c.write(m, snd::kHdrSize, payload.data(), payload.size()));
            }
        } else {
            log(LogLevel::GuestError, kLog, "request 0x%x has no room for its answer", code);
        }
        q->push(c.head, written);
        answered = true;
    }
    if (answered) t.notify_used(snd::kQueueControl);
    // a start or stop changes what is due
    pace(t);
}

uint32_t VirtioSound::command(VirtioTransport& t, const DescriptorChain& c, uint32_t code,
                              std::vector<uint8_t>& payload)
{
    const GuestMemory& m = t.memory();
    uint8_t req[snd::kSetParamsSize] = {};
    switch (code) {
    case snd::kPcmInfo:
        return pcm_info(c, m, payload);
    case snd::kJackInfo:
    case snd::kChmapInfo: {
        // no jacks, no channel maps: only an empty query is in range
        if (c.readable_bytes < snd::kQueryInfoSize || c.read(m, 0, req, snd::kQueryInfoSize) != snd::kQueryInfoSize)
            return snd::kStatusBadMsg;
        return le32(req + 4) == 0 && le32(req + 8) == 0 ? snd::kStatusOk : snd::kStatusBadMsg;
    }
    case snd::kJackRemap:
        return snd::kStatusBadMsg;  // no jack
    case snd::kPcmSetParams:
    case snd::kPcmPrepare:
    case snd::kPcmRelease:
    case snd::kPcmStart:
    case snd::kPcmStop: {
        const uint32_t size = code == snd::kPcmSetParams ? snd::kSetParamsSize : snd::kPcmHdrSize;
        if (c.readable_bytes < size || c.read(m, 0, req, size) != size) return snd::kStatusBadMsg;
        const uint32_t id = le32(req + 4);
        if (id >= snd::kStreams) return snd::kStatusBadMsg;
        Stream& s = streams_[id];
        const uint64_t now = options_.clock->now_ns();
        switch (code) {
        case snd::kPcmSetParams:
            return set_params(t, s, req);
        case snd::kPcmPrepare:
            if (s.state == State::Running || !s.has_params) return snd::kStatusBadMsg;
            flush(t, s);
            s.state = State::Prepared;
            s.origin_ns = s.frames = 0;
            return snd::kStatusOk;
        case snd::kPcmStart:
            if (s.state != State::Prepared && s.state != State::Stopped) return snd::kStatusBadMsg;
            start_stream(s, now);
            return snd::kStatusOk;
        case snd::kPcmStop:
            if (s.state != State::Running) return snd::kStatusBadMsg;
            s.state = State::Stopped;
            schedule_host_stop(s, now);
            log(LogLevel::Info, kLog,
                "%s stopped: %llu frames, %llu to or from the host, %llu dropped, %llu silent, %llu gaps, %llu holds, "
                "%llu late (at most %llu ms), %llu messages",
                name(s.direction), static_cast<unsigned long long>(s.counts.frames),
                static_cast<unsigned long long>(s.counts.host_frames),
                static_cast<unsigned long long>(s.counts.dropped_frames),
                static_cast<unsigned long long>(s.counts.silent_frames), static_cast<unsigned long long>(s.counts.gaps),
                static_cast<unsigned long long>(s.counts.holds),
                static_cast<unsigned long long>(s.counts.late),
                static_cast<unsigned long long>(s.counts.max_late_ns / kNsPerMs),
                static_cast<unsigned long long>(s.counts.messages));
            return snd::kStatusOk;
        default:  // release: every message completed before the answer
            if (s.state == State::Running) return snd::kStatusBadMsg;
            flush(t, s);
            s.state = State::Idle;
            schedule_host_stop(s, now);
            return snd::kStatusOk;
        }
    }
    default:
        // control elements (not offered) and unknown requests
        return snd::kStatusNotSupp;
    }
}

uint32_t VirtioSound::pcm_info(const DescriptorChain& c, const GuestMemory& m, std::vector<uint8_t>& payload) const
{
    uint8_t q[snd::kQueryInfoSize];
    if (c.readable_bytes < snd::kQueryInfoSize || c.read(m, 0, q, sizeof q) != sizeof q) return snd::kStatusBadMsg;
    const uint32_t start = le32(q + 4), count = le32(q + 8), size = le32(q + 12);
    if (start > snd::kStreams || count > snd::kStreams - start) return snd::kStatusBadMsg;
    if (count && (size == 0 || size > kMaxInfoSize)) return snd::kStatusBadMsg;
    if (c.writable_bytes < snd::kHdrSize + uint64_t{count} * size) return snd::kStatusBadMsg;
    payload.assign(size_t{count} * size, 0);
    for (uint32_t i = 0; i < count; i++) {
        uint8_t info[snd::kPcmInfoSize] = {};
        // hda_fn_nid 0 for both: one PCM device with a playback and a
        // capture substream; features 0
        put64(info + 8, snd::kFormatsOffered);
        put64(info + 16, snd::kRatesOffered);
        info[24] = start + i == snd::kStreamOutput ? snd::kDirectionOutput : snd::kDirectionInput;
        info[25] = snd::kChannelsMin;
        info[26] = snd::kChannelsMax;
        std::memcpy(payload.data() + size_t{i} * size, info, std::min<uint32_t>(size, snd::kPcmInfoSize));
    }
    return snd::kStatusOk;
}

uint32_t VirtioSound::set_params(VirtioTransport& t, Stream& s, const uint8_t* req)
{
    const uint32_t buffer_bytes = le32(req + 8), period_bytes = le32(req + 12), features = le32(req + 16);
    const uint8_t channels = req[20], format = req[21], rate = req[22];
    if (s.state == State::Running) return snd::kStatusBadMsg;
    if (features != 0 || channels < snd::kChannelsMin || channels > snd::kChannelsMax || format != snd::kFormatS16 ||
        rate >= std::size(snd::kRates) || !((snd::kRatesOffered >> rate) & 1)) {
        return snd::kStatusNotSupp;
    }
    // the buffer bounds the messages, so the host's scratch
    if (period_bytes == 0 || buffer_bytes < period_bytes || buffer_bytes > snd::kBufferBytesMax ||
        period_bytes % (2u * channels) != 0)
        return snd::kStatusBadMsg;
    flush(t, s);
    s.has_params = true;
    s.buffer_bytes = buffer_bytes;
    s.period_bytes = period_bytes;
    s.channels = channels;
    s.rate = snd::kRates[rate];
    s.state = State::Idle;
    s.origin_ns = s.frames = 0;
    return snd::kStatusOk;
}

void VirtioSound::start_stream(Stream& s, uint64_t now)
{
    s.state = State::Running;
    s.origin_ns = now;
    s.frames = 0;
    s.hold_since = 0;
    s.counts.starts++;
    if (s.host && s.host_rate == s.rate && s.host_channels == s.channels) {
        // the host's stream of the last start goes on
        s.host_stop_ns = 0;
    } else {
        stop_host(s);
        if (options_.backend && options_.backend->start(s.direction, s.rate, s.channels)) {
            s.host = true;
            s.host_rate = s.rate;
            s.host_channels = s.channels;
            s.counts.host_starts++;
        }
    }
    // what the host recorded before this start is not this capture's
    if (s.direction == snd::kDirectionInput) drain_input(s);
    log(LogLevel::Info, kLog, "%s started: %u Hz, %u channels, period %u bytes, buffer %u bytes, %s", name(s.direction),
        s.rate, s.channels, s.period_bytes, s.buffer_bytes, s.host ? "to the host" : "paced silence");
}

// What the backend holds of the input dropped (at most a second of it),
// and the stream's silence before the host's frames again
void VirtioSound::drain_input(Stream& s)
{
    if (!s.host) return;
    s.preroll = uint64_t{s.rate} * options_.in_preroll_ms / 1000;
    const size_t chunk = 1024;
    if (scratch_.size() < chunk * s.channels) scratch_.resize(chunk * s.channels);
    for (size_t total = 0; total < s.rate;) {
        const size_t n = options_.backend->read(scratch_.data(), chunk);
        total += n;
        if (n < chunk) break;
    }
}

void VirtioSound::stop_host(Stream& s)
{
    s.host_stop_ns = 0;
    if (!s.host) return;
    s.host = false;
    if (options_.backend) options_.backend->stop(s.direction);
}

void VirtioSound::schedule_host_stop(Stream& s, uint64_t now)
{
    if (!s.host || s.host_stop_ns) return;
    if (!options_.release_grace_ms) {
        stop_host(s);
        return;
    }
    s.host_stop_ns = now + uint64_t{options_.release_grace_ms} * kNsPerMs;
}

// ---- I/O queues ----

void VirtioSound::io(VirtioTransport& t, unsigned index)
{
    SplitVirtqueue* q = t.queue(index);
    if (!q) return;
    const GuestMemory& m = t.memory();
    const uint8_t want = index == snd::kQueueTx ? snd::kDirectionOutput : snd::kDirectionInput;
    DescriptorChain c;
    bool answered = false;
    for (;;) {
        const SplitVirtqueue::Pop r = q->pop(c);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        uint32_t id = UINT32_MAX;
        if (c.readable_bytes >= snd::kXferSize) c.read(m, 0, &id, sizeof id);
        Stream* s = id < snd::kStreams && streams_[id].direction == want ? &streams_[id] : nullptr;
        // the frames' bytes: at most the stream's buffer (the host's
        // scratch is sized from them)
        const uint64_t data = want == snd::kDirectionOutput
                                  ? (c.readable_bytes >= snd::kXferSize ? c.readable_bytes - snd::kXferSize : 0)
                                  : (c.writable_bytes >= snd::kIoStatusSize ? c.writable_bytes - snd::kIoStatusSize : 0);
        if (!s || !s->has_params || c.writable_bytes < snd::kIoStatusSize ||
            c.writable_bytes > UINT32_MAX || c.readable_bytes > UINT32_MAX || data > s->buffer_bytes) {
            streams_[want == snd::kDirectionOutput ? snd::kStreamOutput : snd::kStreamInput].counts.bad_messages++;
            log(LogLevel::GuestError, kLog, "%s message for stream %u refused", name(want), id);
            uint32_t written = 0;
            if (c.writable_bytes >= snd::kIoStatusSize && c.writable_bytes <= UINT32_MAX) {
                uint8_t status[snd::kIoStatusSize] = {};
                put32(status, snd::kStatusBadMsg);
                c.write(m, c.writable_bytes - snd::kIoStatusSize, status, sizeof status);
                written = static_cast<uint32_t>(c.writable_bytes);
            }
            q->push(c.head, written);
            answered = true;
            continue;
        }
        Message msg;
        msg.chain = c;
        msg.frames = static_cast<uint32_t>(data / s->frame_bytes());
        s->queue.push_back(std::move(msg));
    }
    if (answered) t.notify_used(index);
    pace(t);
}

void VirtioSound::flush(VirtioTransport& t, Stream& s)
{
    s.hold_since = 0;
    if (s.queue.empty()) return;
    for (const Message& msg : s.queue) complete(t, s, msg, false, 0);
    s.queue.clear();
    t.notify_used(io_queue(s.direction));
}

void VirtioSound::complete(VirtioTransport& t, Stream& s, const Message& msg, bool played, uint32_t latency_bytes)
{
    SplitVirtqueue* q = t.queue(io_queue(s.direction));
    if (!q) return;
    const GuestMemory& m = t.memory();
    const DescriptorChain& c = msg.chain;
    const size_t samples = size_t{msg.frames} * s.channels;
    if (s.direction == snd::kDirectionOutput) {
        if (played) {
            s.counts.frames += msg.frames;
            if (s.host) {
                if (scratch_.size() < samples) scratch_.resize(samples);
                const size_t got = c.read(m, snd::kXferSize, scratch_.data(), samples * sizeof(int16_t));
                if (got < samples * sizeof(int16_t)) {
                    std::memset(reinterpret_cast<uint8_t*>(scratch_.data()) + got, 0,
                                samples * sizeof(int16_t) - got);
                }
                const size_t taken = std::min<size_t>(options_.backend->write(scratch_.data(), msg.frames), msg.frames);
                s.counts.host_frames += taken;
                s.counts.dropped_frames += msg.frames - taken;
            }
        }
    } else {
        // the whole buffer: the frames (from the host, the rest silence),
        // then the bytes past the last whole frame
        const size_t data = static_cast<size_t>(c.writable_bytes - snd::kIoStatusSize);
        const size_t words = (data + 1) / 2;
        if (scratch_.size() < words) scratch_.resize(words);
        size_t got = 0;
        if (played) {
            s.counts.frames += msg.frames;
            // the stream's first frames: silence, so the host's are a
            // pre-roll behind (the host's quantum and the lead)
            const size_t quiet = static_cast<size_t>(std::min<uint64_t>(s.preroll, msg.frames));
            s.preroll -= quiet;
            std::fill(scratch_.begin(), scratch_.begin() + static_cast<std::ptrdiff_t>(quiet * s.channels), int16_t{0});
            if (s.host && msg.frames > quiet) {
                got = std::min<size_t>(options_.backend->read(scratch_.data() + quiet * s.channels, msg.frames - quiet),
                                       msg.frames - quiet);
            }
            s.counts.host_frames += got;
            s.counts.silent_frames += msg.frames - quiet - got;
            got += quiet;
        }
        std::fill(scratch_.begin() + static_cast<std::ptrdiff_t>(got * s.channels),
                  scratch_.begin() + static_cast<std::ptrdiff_t>(words), int16_t{0});
        c.write(m, 0, scratch_.data(), data);
    }
    uint8_t status[snd::kIoStatusSize];
    put32(status, snd::kStatusOk);
    put32(status + 4, latency_bytes);
    c.write(m, c.writable_bytes - snd::kIoStatusSize, status, sizeof status);
    q->push(c.head, static_cast<uint32_t>(c.writable_bytes));
    s.counts.messages++;
}

// The streams' due messages completed, the backend's late stops made, the
// timer armed for what is due next
void VirtioSound::pace(VirtioTransport& t)
{
    if (!t.driver_ok()) return;
    const uint64_t now = options_.clock->now_ns();
    const int64_t lead[2] = {int64_t{options_.out_lead_ms} * int64_t{kNsPerMs}, int64_t{options_.in_lead_ms} * int64_t{kNsPerMs}};
    const uint64_t gap = uint64_t{options_.gap_ms} * kNsPerMs;
    uint64_t next = std::numeric_limits<uint64_t>::max();
    for (Stream& s : streams_) {
        if (s.host_stop_ns) {
            if (now >= s.host_stop_ns) {
                stop_host(s);
            } else {
                next = std::min(next, s.host_stop_ns);
            }
        }
        if (s.state != State::Running || s.queue.empty()) continue;
        const bool output = s.direction == snd::kDirectionOutput;
        const bool holding = s.hold_since && s.queue.size() == 1;
        const int64_t ahead = lead[output ? 0 : 1];
        // a message's due time: its end, less the direction's lead
        auto due_at = [ahead](uint64_t end) {
            return ahead >= 0 ? (end > uint64_t(ahead) ? end - uint64_t(ahead) : 0) : end + uint64_t(-ahead);
        };
        if (!holding && now > due_at(s.origin_ns + frames_ns(s, s.frames + s.queue.front().frames)) + gap) {
            // the head message came due more than the gap ago (a message
            // longer than the gap is due only after its whole length):
            // the guest left the stream without buffers: from now on, no
            // burst to catch up; capture the host kept meanwhile is stale
            s.origin_ns = now;
            s.frames = 0;
            s.hold_since = 0;
            s.counts.gaps++;
            if (!output) drain_input(s);
        }
        bool used = false;
        while (!s.queue.empty()) {
            const Message& msg = s.queue.front();
            const uint64_t end = s.origin_ns + frames_ns(s, s.frames + msg.frames);
            const uint64_t due = due_at(end);
            if (due > now) {
                next = std::min(next, due);
                break;
            }
            if (s.queue.size() == 1 && options_.hold_ms) {
                // the guest's last buffer: kept while it may still give
                // another, as its ALSA would see an xrun the moment it is
                // given back (playback drained, capture full)
                if (!s.hold_since) {
                    s.hold_since = now;
                    s.counts.holds++;
                }
                const uint64_t until = s.hold_since + uint64_t{options_.hold_ms} * kNsPerMs;
                if (now < until) {
                    next = std::min(next, until);
                    break;
                }
            }
            s.hold_since = 0;
            if (now > due + 10 * kNsPerMs) {
                s.counts.late++;
                s.counts.max_late_ns = std::max(s.counts.max_late_ns, now - due);
            }
            s.frames += msg.frames;
            uint32_t latency = 0;
            if (output && end > now) {
                latency = static_cast<uint32_t>((end - now) * s.rate / kNsPerSec * s.frame_bytes());
            }
            complete(t, s, msg, true, latency);
            s.queue.pop_front();
            used = true;
            if (s.frames >= uint64_t{s.rate} * 60) {
                // the cursor's frames stay small: whole seconds into its origin
                const uint64_t secs = s.frames / s.rate;
                s.origin_ns += secs * kNsPerSec;
                s.frames -= secs * s.rate;
            }
        }
        if (used) t.notify_used(io_queue(s.direction));
    }
    if (next != std::numeric_limits<uint64_t>::max()) timer_.arm_at(next);
}

}  // namespace van::devices::virtio
