// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-snd driven as Linux's sound/virtio driver drives it: the PCM
// information query, a stream's SET_PARAMS, PREPARE, START, STOP and
// RELEASE, I/O messages ({stream_id}, the frames, the status at the end)
// queued before START (output) or at START (input) and given back as the
// ALSA position needs them (a lead, a pre-roll, the last one held); on a
// manual clock and scheduler, then on the board's threads with host
// threads at the backend.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/sound.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::Buf;
using van_test::FakeGuest;
using van_test::VirtioDriver;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 7;
constexpr uint8_t kRate8000 = 1, kRate44100 = 6, kRate48000 = 7, kRate96000 = 10, kRate5512 = 0;

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{1'000'000'000};
};

// A perfect timer: advance() runs each callback at its deadline
class ManualScheduler final : public Scheduler {
public:
    explicit ManualScheduler(ManualClock& clock) : clock_(clock) {}
    const Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t deadline_ns, TimerCallback fn) override
    {
        std::lock_guard lock(mu_);
        const uint64_t id = next_++;
        timers_[{deadline_ns, id}] = std::move(fn);
        return id;
    }
    bool cancel(uint64_t id) override
    {
        std::lock_guard lock(mu_);
        for (auto it = timers_.begin(); it != timers_.end(); ++it) {
            if (it->first.second == id) {
                timers_.erase(it);
                return true;
            }
        }
        return false;
    }
    void advance(uint64_t ns)
    {
        const uint64_t end = clock_.now + ns;
        for (;;) {
            TimerCallback fn;
            {
                std::lock_guard lock(mu_);
                if (timers_.empty() || timers_.begin()->first.first > end) break;
                auto node = timers_.extract(timers_.begin());
                clock_.now = std::max(clock_.now.load(), node.key().first);
                fn = std::move(node.mapped());
            }
            fn();
        }
        clock_.now = end;
    }

private:
    ManualClock& clock_;
    std::mutex mu_;
    std::map<std::pair<uint64_t, uint64_t>, TimerCallback> timers_;
    uint64_t next_ = 1;
};

struct FakeBackend final : SoundBackend {
    std::mutex mu;
    bool take[2] = {true, true};
    std::vector<std::tuple<uint8_t, uint32_t, uint32_t>> starts;
    std::vector<uint8_t> stops;
    size_t write_limit = SIZE_MAX;  // frames per write()
    uint32_t channels[2] = {};
    std::vector<int16_t> played;
    std::deque<int16_t> mic;
    uint64_t reads = 0;

    bool start(uint8_t dir, uint32_t rate, uint32_t ch) override
    {
        std::lock_guard lock(mu);
        starts.emplace_back(dir, rate, ch);
        channels[dir] = ch;
        return take[dir];
    }
    void stop(uint8_t dir) override
    {
        std::lock_guard lock(mu);
        stops.push_back(dir);
    }
    size_t write(const int16_t* pcm, size_t frames) override
    {
        std::lock_guard lock(mu);
        const size_t n = std::min(frames, write_limit);
        played.insert(played.end(), pcm, pcm + n * channels[0]);
        return n;
    }
    size_t read(int16_t* pcm, size_t frames) override
    {
        std::lock_guard lock(mu);
        reads++;
        const size_t ch = channels[1] ? channels[1] : 1;
        const size_t n = std::min(frames, mic.size() / ch);
        for (size_t i = 0; i < n * ch; i++) {
            pcm[i] = mic.front();
            mic.pop_front();
        }
        return n;
    }
    size_t start_count()
    {
        std::lock_guard lock(mu);
        return starts.size();
    }
    size_t stop_count()
    {
        std::lock_guard lock(mu);
        return stops.size();
    }
};

void put32(std::vector<uint8_t>& v, size_t at, uint32_t x)
{
    if (v.size() < at + 4) v.resize(at + 4);
    std::memcpy(v.data() + at, &x, 4);
}

struct Io {
    uint16_t head = 0;
    uint64_t data = 0;
    uint32_t len = 0;
    uint64_t status = 0;
};

// The pacing a test runs with; the defaults here: a 20 ms output lead,
// input at real time, no pre-roll and no hold (the device's own defaults
// are Pacing::device())
struct Pacing {
    int32_t out_lead_ms = 20;
    int32_t in_lead_ms = 0;
    uint32_t in_preroll_ms = 0;
    uint32_t hold_ms = 0;
    static Pacing device()
    {
        const VirtioSound::Options o;
        return {o.out_lead_ms, o.in_lead_ms, o.in_preroll_ms, o.hold_ms};
    }
};

struct Rig {
    FakeGuest g{8 << 20};
    IrqController irqs;
    ManualClock clock;
    ManualScheduler sched{clock};
    FakeBackend backend;
    VirtioSound dev;
    VirtioMmioTransport t;
    VirtioDriver d{t, g};
    std::map<unsigned, std::vector<std::pair<uint32_t, uint32_t>>> seen;

    static VirtioSound::Options options(Rig* r, bool with_backend, Pacing p)
    {
        VirtioSound::Options o;
        o.clock = &r->clock;
        o.scheduler = &r->sched;
        o.backend = with_backend ? &r->backend : nullptr;
        o.out_lead_ms = p.out_lead_ms;
        o.in_lead_ms = p.in_lead_ms;
        o.in_preroll_ms = p.in_preroll_ms;
        o.hold_ms = p.hold_ms;
        return o;
    }
    explicit Rig(bool with_backend = true, Pacing p = {})
        : dev(options(this, with_backend, p)), t(g.memory, IrqLine(&irqs, kLine), &dev)
    {
        irqs.configure(kLine, IrqTrigger::Edge);
        irqs.unmask(kLine);
    }

    bool probe() { return d.probe(feature_bit(kFeatureRingEventIdx), {64, 64, 64, 64}); }

    // Used buffers of a queue since the last call: (head, written)
    std::vector<std::pair<uint32_t, uint32_t>> used(unsigned q)
    {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        uint32_t id = 0, len = 0;
        while (d.queues[q]->get_used(id, len)) out.emplace_back(id, len);
        return out;
    }

    // A control request and its answer: status (0 without one), payload
    uint32_t ctl(const std::vector<uint8_t>& req, uint32_t resp_size = 4, std::vector<uint8_t>* payload = nullptr,
                 uint32_t* written = nullptr)
    {
        const uint64_t rq = g.alloc(std::max<size_t>(req.size(), 1));
        const uint64_t rs = g.alloc(resp_size);
        for (size_t i = 0; i < req.size(); i++) g.put<uint8_t>(rq + i, req[i]);
        std::vector<Buf> bufs;
        if (!req.empty()) bufs.push_back({rq, static_cast<uint32_t>(req.size()), false});
        if (resp_size) bufs.push_back({rs, resp_size, true});
        const uint16_t head = d.submit(snd::kQueueControl, bufs);
        for (auto [id, len] : used(snd::kQueueControl)) {
            if (id != head) continue;
            if (written) *written = len;
            if (payload && resp_size > 4) {
                payload->resize(resp_size - 4);
                for (size_t i = 0; i < payload->size(); i++) (*payload)[i] = g.get<uint8_t>(rs + 4 + i);
            }
            return resp_size >= 4 ? g.get<uint32_t>(rs) : 0x7fffffff;
        }
        return 0;
    }
    uint32_t pcm(uint32_t code, uint32_t stream)
    {
        std::vector<uint8_t> r;
        put32(r, 0, code);
        put32(r, 4, stream);
        return ctl(r);
    }
    uint32_t set_params(uint32_t stream, uint32_t buffer, uint32_t period, uint8_t channels, uint8_t rate,
                        uint8_t format = snd::kFormatS16, uint32_t features = 0)
    {
        std::vector<uint8_t> r(snd::kSetParamsSize, 0);
        put32(r, 0, snd::kPcmSetParams);
        put32(r, 4, stream);
        put32(r, 8, buffer);
        put32(r, 12, period);
        put32(r, 16, features);
        r[20] = channels;
        r[21] = format;
        r[22] = rate;
        return ctl(r);
    }
    uint32_t query(uint32_t code, uint32_t start, uint32_t count, uint32_t size, uint32_t resp,
                   std::vector<uint8_t>* payload = nullptr)
    {
        std::vector<uint8_t> r;
        put32(r, 0, code);
        put32(r, 4, start);
        put32(r, 8, count);
        put32(r, 12, size);
        return ctl(r, resp, payload);
    }
    // An output message: {stream}, the samples, the status
    Io tx(uint32_t stream, const std::vector<int16_t>& samples, uint32_t status_len = snd::kIoStatusSize)
    {
        Io io;
        const uint64_t hdr = g.alloc(4);
        g.put<uint32_t>(hdr, stream);
        io.len = static_cast<uint32_t>(samples.size() * 2);
        io.data = g.alloc(std::max<uint32_t>(io.len, 2));
        for (size_t i = 0; i < samples.size(); i++) g.put<int16_t>(io.data + 2 * i, samples[i]);
        io.status = g.alloc(16);
        g.put<uint32_t>(io.status, 0xdead);
        std::vector<Buf> bufs{{hdr, 4, false}};
        if (io.len) bufs.push_back({io.data, io.len, false});
        if (status_len) bufs.push_back({io.status, status_len, true});
        io.head = d.submit(snd::kQueueTx, bufs);
        return io;
    }
    // An input message of `bytes` of frames
    Io rx(uint32_t stream, uint32_t bytes)
    {
        Io io;
        const uint64_t hdr = g.alloc(4);
        g.put<uint32_t>(hdr, stream);
        io.len = bytes;
        io.data = g.alloc(bytes);
        for (uint32_t i = 0; i < bytes; i++) g.put<uint8_t>(io.data + i, 0x5a);
        io.status = g.alloc(16);
        g.put<uint32_t>(io.status, 0xdead);
        io.head = d.submit(snd::kQueueRx, {{hdr, 4, false}, {io.data, bytes, true}, {io.status, 8, true}});
        return io;
    }
    uint32_t status_of(const Io& io) { return g.get<uint32_t>(io.status); }
};

std::vector<int16_t> ramp(size_t samples, int16_t from)
{
    std::vector<int16_t> v(samples);
    for (size_t i = 0; i < samples; i++) v[i] = static_cast<int16_t>(from + static_cast<int16_t>(i));
    return v;
}

constexpr uint64_t kMs = kNsPerMs;

}  // namespace

TEST(config_and_stream_information)
{
    Rig rig;
    REQUIRE(rig.probe());
    CHECK_EQ(rig.dev.device_id(), 25u);
    CHECK_EQ(rig.d.features & feature_bit(snd::kFeatureCtls), 0u);
    uint32_t cfg[4];
    for (unsigned i = 0; i < 4; i++) cfg[i] = static_cast<uint32_t>(rig.t.mmio_read(mmio_reg::kConfig + 4 * i, 4));
    CHECK_EQ(cfg[0], 0u);  // jacks
    CHECK_EQ(cfg[1], 2u);  // streams
    CHECK_EQ(cfg[2], 0u);  // chmaps
    CHECK_EQ(cfg[3], 0u);  // controls
    std::vector<uint8_t> info;
    REQUIRE(rig.query(snd::kPcmInfo, 0, 2, snd::kPcmInfoSize, 4 + 2 * snd::kPcmInfoSize, &info) == snd::kStatusOk);
    for (unsigned i = 0; i < 2; i++) {
        const uint8_t* p = info.data() + i * snd::kPcmInfoSize;
        uint32_t nid, features;
        uint64_t formats, rates;
        std::memcpy(&nid, p, 4);
        std::memcpy(&features, p + 4, 4);
        std::memcpy(&formats, p + 8, 8);
        std::memcpy(&rates, p + 16, 8);
        CHECK_EQ(nid, 0u);  // one PCM device: pcmC0D0p and pcmC0D0c
        CHECK_EQ(features, 0u);
        CHECK_EQ(formats, uint64_t{1} << snd::kFormatS16);
        CHECK_EQ(rates, 0xfeu);  // 8000 .. 48000
        CHECK_EQ(p[24], i == 0 ? snd::kDirectionOutput : snd::kDirectionInput);
        CHECK_EQ(p[25], 1u);
        CHECK_EQ(p[26], 2u);
        for (unsigned k = 27; k < 32; k++) CHECK_EQ(p[k], 0u);
    }
    // one item from 1; a larger item size is padded
    REQUIRE(rig.query(snd::kPcmInfo, 1, 1, 40, 44, &info) == snd::kStatusOk);
    CHECK_EQ(info[24], snd::kDirectionInput);
    CHECK_EQ(info[39], 0u);
    // out of range, an answer too small, no size
    CHECK_EQ(rig.query(snd::kPcmInfo, 1, 2, snd::kPcmInfoSize, 68), snd::kStatusBadMsg);
    CHECK_EQ(rig.query(snd::kPcmInfo, 3, 0, snd::kPcmInfoSize, 4), snd::kStatusBadMsg);
    CHECK_EQ(rig.query(snd::kPcmInfo, 0, 2, snd::kPcmInfoSize, 60), snd::kStatusBadMsg);
    CHECK_EQ(rig.query(snd::kPcmInfo, 0, 1, 0, 40), snd::kStatusBadMsg);
    // no jacks, no channel maps: only empty queries
    CHECK_EQ(rig.query(snd::kJackInfo, 0, 0, 24, 4), snd::kStatusOk);
    CHECK_EQ(rig.query(snd::kJackInfo, 0, 1, 24, 28), snd::kStatusBadMsg);
    CHECK_EQ(rig.query(snd::kChmapInfo, 0, 1, 24, 28), snd::kStatusBadMsg);
    CHECK_EQ(rig.pcm(snd::kJackRemap, 0), snd::kStatusBadMsg);
    // control elements are not offered; unknown requests
    CHECK_EQ(rig.pcm(snd::kCtlInfo, 0), snd::kStatusNotSupp);
    CHECK_EQ(rig.pcm(snd::kCtlTlvCommand, 0), snd::kStatusNotSupp);
    CHECK_EQ(rig.pcm(0x999, 0), snd::kStatusNotSupp);
    // a request shorter than its header, one without room for an answer
    CHECK_EQ(rig.ctl({1, 1}), snd::kStatusBadMsg);
    uint32_t written = 99;
    std::vector<uint8_t> r;
    put32(r, 0, snd::kPcmInfo);
    CHECK_EQ(rig.ctl(r, 2, nullptr, &written), 0x7fffffffu);
    CHECK_EQ(written, 0u);
    CHECK_EQ(rig.ctl(r, 0, nullptr, &written), 0x7fffffffu);
    CHECK_EQ(written, 0u);
    CHECK(!(rig.t.status() & kStatusNeedsReset));
}

TEST(set_params_and_the_stream_states)
{
    Rig rig;
    REQUIRE(rig.probe());
    // what the device does not have
    CHECK_EQ(rig.set_params(2, 8704, 2176, 2, kRate48000), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 3, kRate48000), snd::kStatusNotSupp);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 0, kRate48000), snd::kStatusNotSupp);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 2, kRate48000, 17 /* S32 */), snd::kStatusNotSupp);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 2, kRate5512), snd::kStatusNotSupp);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 2, kRate96000), snd::kStatusNotSupp);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 2, 14), snd::kStatusNotSupp);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 2, kRate48000, snd::kFormatS16, 1u << 2 /* MSG_POLLING */),
             snd::kStatusNotSupp);
    // bad sizes
    CHECK_EQ(rig.set_params(0, 8704, 0, 2, kRate48000), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(0, 1000, 2176, 2, kRate48000), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(0, 8704, 2174, 2, kRate48000), snd::kStatusBadMsg);  // not whole frames
    CHECK_EQ(rig.set_params(0, snd::kBufferBytesMax + 4, 2176, 2, kRate48000), snd::kStatusBadMsg);  // over the cap
    CHECK_EQ(rig.set_params(0, 0xfffffffcu, 2176, 2, kRate48000), snd::kStatusBadMsg);
    std::vector<uint8_t> short_req(20, 0);
    put32(short_req, 0, snd::kPcmSetParams);
    CHECK_EQ(rig.ctl(short_req), snd::kStatusBadMsg);
    // the order of the commands
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 0), snd::kStatusBadMsg);  // no parameters yet
    CHECK_EQ(rig.pcm(snd::kPcmStart, 0), snd::kStatusBadMsg);
    CHECK_EQ(rig.pcm(snd::kPcmStop, 0), snd::kStatusBadMsg);
    CHECK_EQ(rig.pcm(snd::kPcmStart, 5), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 2, kRate48000), snd::kStatusOk);
    CHECK_EQ(rig.pcm(snd::kPcmStart, 0), snd::kStatusBadMsg);  // not prepared
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 0), snd::kStatusOk);
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 0), snd::kStatusOk);  // again: still prepared
    CHECK_EQ(rig.pcm(snd::kPcmStart, 0), snd::kStatusOk);
    CHECK(rig.dev.running(snd::kStreamOutput));
    CHECK_EQ(rig.pcm(snd::kPcmStart, 0), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(0, 8704, 2176, 1, kRate44100), snd::kStatusBadMsg);  // not while running
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 0), snd::kStatusBadMsg);
    CHECK_EQ(rig.pcm(snd::kPcmRelease, 0), snd::kStatusBadMsg);
    CHECK_EQ(rig.pcm(snd::kPcmStop, 0), snd::kStatusOk);
    CHECK(!rig.dev.running(snd::kStreamOutput));
    CHECK_EQ(rig.pcm(snd::kPcmStop, 0), snd::kStatusBadMsg);
    CHECK_EQ(rig.pcm(snd::kPcmStart, 0), snd::kStatusOk);  // a pause released
    CHECK_EQ(rig.pcm(snd::kPcmStop, 0), snd::kStatusOk);
    CHECK_EQ(rig.pcm(snd::kPcmRelease, 0), snd::kStatusOk);
    CHECK_EQ(rig.pcm(snd::kPcmStart, 0), snd::kStatusBadMsg);  // released: prepare first
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 0), snd::kStatusOk);   // the parameters are kept
    CHECK_EQ(rig.set_params(0, 8704, 2176, 1, kRate44100), snd::kStatusOk);
    // the input stream on its own
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 1), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(1, 3840, 960, 1, kRate8000), snd::kStatusOk);
    CHECK_EQ(rig.pcm(snd::kPcmPrepare, 1), snd::kStatusOk);
    CHECK_EQ(rig.pcm(snd::kPcmStart, 1), snd::kStatusOk);
    CHECK(rig.dev.running(snd::kStreamInput));
    CHECK(!rig.dev.running(snd::kStreamOutput));
}

TEST(the_host_streams_follow_start_and_stop)
{
    Rig rig;
    REQUIRE(rig.probe());
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    CHECK_EQ(rig.backend.start_count(), 0u);
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    REQUIRE(rig.backend.start_count() == 1u);
    CHECK(rig.backend.starts[0] == std::make_tuple(uint8_t{0}, 48000u, 2u));
    CHECK(rig.dev.host_on(0));
    // ALSA's recovery after an xrun keeps the host's stream
    REQUIRE(rig.pcm(snd::kPcmStop, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmRelease, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    rig.sched.advance(100 * kMs);
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    CHECK_EQ(rig.backend.start_count(), 1u);
    CHECK_EQ(rig.backend.stop_count(), 0u);
    // a stop that lasts: the host's stream stops after the grace
    REQUIRE(rig.pcm(snd::kPcmStop, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmRelease, 0) == snd::kStatusOk);
    rig.sched.advance(499 * kMs);
    CHECK_EQ(rig.backend.stop_count(), 0u);
    rig.sched.advance(2 * kMs);
    CHECK_EQ(rig.backend.stop_count(), 1u);
    CHECK(!rig.dev.host_on(0));
    // another format within the grace: the host's stream starts again
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmStop, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmRelease, 0) == snd::kStatusOk);
    REQUIRE(rig.set_params(0, 4352, 1088, 1, kRate44100) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    REQUIRE(rig.backend.start_count() == 3u);
    CHECK(rig.backend.starts[2] == std::make_tuple(uint8_t{0}, 44100u, 1u));
    CHECK_EQ(rig.backend.stop_count(), 2u);
    CHECK_EQ(rig.dev.counts(0).host_starts, 3u);
    // a backend that does not take the direction: paced silence
    rig.backend.take[1] = false;
    REQUIRE(rig.set_params(1, 3840, 960, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmStart, 1) == snd::kStatusOk);
    CHECK(rig.dev.running(1) && !rig.dev.host_on(1));
    // a device reset stops the host's streams at once
    rig.t.mmio_write(mmio_reg::kStatus, 4, 0);
    CHECK(!rig.dev.host_on(0) && !rig.dev.running(0) && !rig.dev.running(1));
    CHECK_EQ(rig.backend.stop_count(), 3u);
}

TEST(output_is_paced_at_real_time_with_a_lead)
{
    Rig rig;
    REQUIRE(rig.probe());
    // the HAL's 48 kHz stereo stream: 4 periods of 544 frames
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    // three periods before START (the start threshold), as the driver's ack sends them
    std::vector<Io> msgs;
    for (int i = 0; i < 3; i++) msgs.push_back(rig.tx(0, ramp(1088, static_cast<int16_t>(i * 1088))));
    CHECK(rig.used(snd::kQueueTx).empty());
    CHECK_EQ(rig.dev.queued(0), 3u);
    const uint64_t t0 = rig.clock.now;
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    // the first ends 11.3 ms after the start, within the 20 ms lead: at once
    auto u = rig.used(snd::kQueueTx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, msgs[0].head);
    CHECK_EQ(u[0].second, 8u);
    CHECK_EQ(rig.status_of(msgs[0]), snd::kStatusOk);
    // its latency: 11.3 ms of 4-byte frames ahead
    const uint32_t latency = rig.g.get<uint32_t>(msgs[0].status + 4);
    CHECK(latency >= 2172 && latency <= 2176);
    msgs.push_back(rig.tx(0, ramp(1088, 3 * 1088)));
    // each next one at its end less 20 ms: 2.67, 14, 25.3 ms
    const uint64_t due[] = {2'666'667, 14'000'000, 25'333'334};
    for (int i = 0; i < 3; i++) {
        rig.sched.advance(t0 + due[i] - 50'000 - rig.clock.now);
        CHECK(rig.used(snd::kQueueTx).empty());
        rig.sched.advance(100'000);
        u = rig.used(snd::kQueueTx);
        REQUIRE(u.size() == 1u);
        CHECK_EQ(u[0].first, msgs[static_cast<size_t>(i) + 1].head);
    }
    // what the host got: the frames in order
    {
        std::lock_guard lock(rig.backend.mu);
        REQUIRE(rig.backend.played.size() == 4u * 1088);
        for (size_t i = 0; i < rig.backend.played.size(); i++) {
            if (rig.backend.played[i] != static_cast<int16_t>(i)) {
                CHECK(false);
                break;
            }
        }
    }
    // a long run: completions keep to the clock (1 s of periods, refilled)
    for (int i = 0; i < 4; i++) rig.tx(0, ramp(1088, 0));
    uint64_t completed = 4;
    for (int step = 0; step < 1000; step++) {
        rig.sched.advance(kMs);
        for (size_t k = rig.used(snd::kQueueTx).size(); k; k--) {
            completed++;
            rig.tx(0, ramp(1088, 0));
        }
    }
    // 1.0253 s of frames after the start, at most 20 ms ahead: 52032..53088 frames
    const uint64_t elapsed = rig.clock.now - t0;
    const uint64_t frames = completed * 544;
    CHECK(frames * kNsPerSec / 48000 <= elapsed + 20 * kMs + 1);
    CHECK(frames * kNsPerSec / 48000 + 12 * kMs >= elapsed);
    const VirtioSound::Counts c = rig.dev.counts(0);
    CHECK_EQ(c.frames, frames);
    CHECK_EQ(c.host_frames, frames);
    CHECK_EQ(c.dropped_frames, 0u);
    CHECK_EQ(c.gaps, 0u);
}

TEST(input_is_paced_with_the_host_frames_then_silence)
{
    Rig rig;
    REQUIRE(rig.probe());
    REQUIRE(rig.set_params(1, 3840, 960, 1, kRate48000) == snd::kStatusOk);  // 10 ms periods, mono
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    {
        std::lock_guard lock(rig.backend.mu);
        for (int i = 0; i < 300; i++) rig.backend.mic.push_back(-1);  // from before the start: dropped
    }
    std::vector<Io> msgs;
    for (int i = 0; i < 4; i++) msgs.push_back(rig.rx(1, 960));
    REQUIRE(rig.pcm(snd::kPcmStart, 1) == snd::kStatusOk);
    {
        std::lock_guard lock(rig.backend.mu);
        CHECK(rig.backend.mic.empty());
        for (int i = 0; i < 700; i++) rig.backend.mic.push_back(static_cast<int16_t>(i + 1));
    }
    rig.sched.advance(9'900'000);
    CHECK(rig.used(snd::kQueueRx).empty());
    rig.sched.advance(200'000);
    auto u = rig.used(snd::kQueueRx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, msgs[0].head);
    CHECK_EQ(u[0].second, 968u);  // the whole buffer and the status
    CHECK_EQ(rig.status_of(msgs[0]), snd::kStatusOk);
    for (int i = 0; i < 480; i++) CHECK_EQ(rig.g.get<int16_t>(msgs[0].data + 2 * i), static_cast<int16_t>(i + 1));
    rig.sched.advance(10 * kMs);
    u = rig.used(snd::kQueueRx);
    REQUIRE(u.size() == 1u);
    // 220 of the host's frames, then silence
    for (int i = 0; i < 480; i++) {
        CHECK_EQ(rig.g.get<int16_t>(msgs[1].data + 2 * i), static_cast<int16_t>(i < 220 ? 481 + i : 0));
    }
    const VirtioSound::Counts c = rig.dev.counts(1);
    CHECK_EQ(c.frames, 960u);
    CHECK_EQ(c.host_frames, 700u);
    CHECK_EQ(c.silent_frames, 260u);

    // without a backend: silence at the same pace
    Rig quiet(false);
    REQUIRE(quiet.probe());
    REQUIRE(quiet.set_params(1, 3840, 960, 2, kRate48000) == snd::kStatusOk);  // 5 ms periods, stereo
    REQUIRE(quiet.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    const Io a = quiet.rx(1, 960), b = quiet.rx(1, 960);
    REQUIRE(quiet.pcm(snd::kPcmStart, 1) == snd::kStatusOk);
    CHECK(quiet.used(snd::kQueueRx).empty());
    quiet.sched.advance(5 * kMs);
    CHECK_EQ(quiet.used(snd::kQueueRx).size(), 1u);
    quiet.sched.advance(5 * kMs);
    CHECK_EQ(quiet.used(snd::kQueueRx).size(), 1u);
    for (const Io& io : {a, b}) {
        for (uint32_t i = 0; i < 960; i++) CHECK_EQ(quiet.g.get<uint8_t>(io.data + i), 0u);
        CHECK_EQ(quiet.status_of(io), snd::kStatusOk);
    }
    CHECK_EQ(quiet.dev.counts(1).silent_frames, 480u);
}

TEST(underrun_and_overrun_start_again_from_now)
{
    Rig rig;
    REQUIRE(rig.probe());
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    rig.tx(0, ramp(1088, 0));
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    // the guest falls 200 ms behind: no burst of completions after it
    rig.sched.advance(200 * kMs);
    for (int i = 0; i < 4; i++) rig.tx(0, ramp(1088, 0));
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);  // within the lead of now only
    CHECK_EQ(rig.dev.counts(0).gaps, 1u);
    rig.sched.advance(3 * kMs);
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    // then at the pace again
    rig.sched.advance(40 * kMs);
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 2u);
    CHECK_EQ(rig.dev.counts(0).gaps, 1u);

    // input: no buffers for 200 ms; the host's capture of that time dropped
    REQUIRE(rig.set_params(1, 3840, 960, 1, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    rig.rx(1, 960);
    REQUIRE(rig.pcm(snd::kPcmStart, 1) == snd::kStatusOk);
    rig.sched.advance(10 * kMs);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    {
        std::lock_guard lock(rig.backend.mu);
        for (int i = 0; i < 4800; i++) rig.backend.mic.push_back(7);
    }
    rig.sched.advance(200 * kMs);
    const Io late = rig.rx(1, 960);
    CHECK_EQ(rig.dev.counts(1).gaps, 1u);
    {
        std::lock_guard lock(rig.backend.mu);
        CHECK(rig.backend.mic.empty());
        for (int i = 0; i < 480; i++) rig.backend.mic.push_back(9);
    }
    CHECK(rig.used(snd::kQueueRx).empty());
    rig.sched.advance(10 * kMs);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    CHECK_EQ(rig.g.get<int16_t>(late.data), 9);
}

// Periods longer than the gap (the driver allows up to 80 ms): with the
// device's pacing, four queued and each completion queued again, the
// timer a little late (its callbacks run on 0.7 ms steps), they keep to
// the clock for 2 s with no gap (a cursor check at the head message's
// start would see a gap at every completion and never complete one)
TEST(periods_longer_than_the_gap_keep_their_pace)
{
    struct Case {
        bool output;
        uint32_t period_ms;
        uint32_t want;  // completions in 2 s
    };
    for (const Case k : {Case{true, 70, 28}, Case{true, 80, 25}, Case{false, 80, 25}}) {
        Rig rig(true, Pacing::device());
        REQUIRE(rig.probe());
        const uint32_t stream = k.output ? 0 : 1;
        const uint32_t frames = 48 * k.period_ms, bytes = frames * 4;  // 48 kHz stereo
        REQUIRE(rig.set_params(stream, 4 * bytes, bytes, 2, kRate48000) == snd::kStatusOk);
        REQUIRE(rig.pcm(snd::kPcmPrepare, stream) == snd::kStatusOk);
        auto queue_one = [&] {
            if (k.output) rig.tx(0, ramp(size_t{frames} * 2, 0));
            else rig.rx(1, bytes);
        };
        for (int i = 0; i < 4; i++) queue_one();
        const unsigned q = k.output ? snd::kQueueTx : snd::kQueueRx;
        REQUIRE(rig.pcm(snd::kPcmStart, stream) == snd::kStatusOk);
        uint32_t completed = 0;
        for (uint64_t at = 0; at < 2000 * kMs; at += 700'000) {
            rig.sched.advance(700'000);
            for (size_t n = rig.used(q).size(); n; n--) {
                completed++;
                queue_one();
            }
        }
        const VirtioSound::Counts c = rig.dev.counts(stream);
        std::printf("%s %u ms periods: %u completions in 2 s, gaps %llu, late %llu\n", k.output ? "output" : "input",
                    k.period_ms, completed, static_cast<unsigned long long>(c.gaps),
                    static_cast<unsigned long long>(c.late));
        CHECK(completed + 1 >= k.want && completed <= k.want + 1);
        CHECK_EQ(c.gaps, 0u);
        CHECK_EQ(c.late, 0u);
        CHECK_EQ(c.frames, uint64_t{completed} * frames);
    }
}

TEST(the_host_not_taking_output_never_stalls_the_guest)
{
    Rig rig;
    REQUIRE(rig.probe());
    rig.backend.write_limit = 100;
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    for (int i = 0; i < 4; i++) rig.tx(0, ramp(1088, 0));
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    rig.sched.advance(40 * kMs);
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 4u);
    const VirtioSound::Counts c = rig.dev.counts(0);
    CHECK_EQ(c.frames, 4u * 544);
    CHECK_EQ(c.host_frames, 400u);
    CHECK_EQ(c.dropped_frames, 4u * 544 - 400);
}

TEST(release_and_prepare_complete_the_queued_messages)
{
    Rig rig;
    REQUIRE(rig.probe());
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    std::vector<Io> out;
    for (int i = 0; i < 4; i++) out.push_back(rig.tx(0, ramp(1088, 0)));
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    REQUIRE(rig.pcm(snd::kPcmStop, 0) == snd::kStatusOk);
    rig.sched.advance(100 * kMs);
    CHECK(rig.used(snd::kQueueTx).empty());  // stopped: kept
    CHECK_EQ(rig.dev.queued(0), 3u);
    // RELEASE answers after every message came back
    REQUIRE(rig.pcm(snd::kPcmRelease, 0) == snd::kStatusOk);
    auto u = rig.used(snd::kQueueTx);
    CHECK_EQ(u.size(), 3u);
    for (size_t i = 1; i < 4; i++) CHECK_EQ(rig.status_of(out[i]), snd::kStatusOk);
    CHECK_EQ(rig.dev.queued(0), 0u);
    CHECK_EQ(rig.dev.counts(0).frames, 544u);  // the flushed ones were not played
    CHECK_EQ(rig.dev.counts(0).messages, 4u);
    // PREPARE and SET_PARAMS too; input buffers come back as silence
    REQUIRE(rig.set_params(1, 3840, 960, 1, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    const Io in = rig.rx(1, 960);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    u = rig.used(snd::kQueueRx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].second, 968u);
    CHECK_EQ(rig.g.get<uint16_t>(in.data), 0u);
    CHECK_EQ(rig.status_of(in), snd::kStatusOk);
    rig.rx(1, 960);
    REQUIRE(rig.set_params(1, 3840, 960, 2, kRate48000) == snd::kStatusOk);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
}

TEST(bad_io_messages_are_answered_at_once)
{
    Rig rig;
    REQUIRE(rig.probe());
    // no parameters yet
    Io a = rig.tx(0, ramp(8, 0));
    // the other direction's stream, a stream that does not exist
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    Io b = rig.tx(1, ramp(8, 0));
    Io c = rig.tx(9, ramp(8, 0));
    auto u = rig.used(snd::kQueueTx);
    CHECK_EQ(u.size(), 3u);
    for (const Io* io : {&a, &b, &c}) CHECK_EQ(rig.status_of(*io), snd::kStatusBadMsg);
    // no room for the status: given back with nothing written
    rig.tx(0, ramp(8, 0), 4);
    u = rig.used(snd::kQueueTx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].second, 0u);
    // an input buffer for the output stream
    Io d = rig.rx(0, 64);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    CHECK_EQ(rig.status_of(d), snd::kStatusBadMsg);
    CHECK_EQ(rig.dev.counts(0).bad_messages, 4u);
    CHECK_EQ(rig.dev.counts(1).bad_messages, 1u);
    CHECK(!(rig.t.status() & kStatusNeedsReset));
    // more frames than the stream's buffer (8704 bytes): refused, its
    // whole buffer never taken
    Io big = rig.tx(0, ramp(4353, 0));
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    CHECK_EQ(rig.status_of(big), snd::kStatusBadMsg);
    REQUIRE(rig.set_params(1, 3840, 960, 1, kRate48000) == snd::kStatusOk);
    Io big_in = rig.rx(1, 3842);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    CHECK_EQ(rig.status_of(big_in), snd::kStatusBadMsg);
    CHECK_EQ(rig.dev.counts(0).bad_messages, 5u);
    CHECK_EQ(rig.dev.counts(1).bad_messages, 2u);
    // a SET_PARAMS buffer over the cap: refused, the stream's buffer kept,
    // so a message over it is still refused (the host's scratch never
    // sized from a guest's buffer of 512 MiB); a buffer at the cap taken
    CHECK_EQ(rig.set_params(0, 512u << 20, 2176, 2, kRate48000), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(0, snd::kBufferBytesMax + 4, 2176, 2, kRate48000), snd::kStatusBadMsg);
    CHECK_EQ(rig.set_params(1, snd::kBufferBytesMax + 2, 960, 1, kRate48000), snd::kStatusBadMsg);
    Io big_again = rig.tx(0, ramp(4353, 0));
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    CHECK_EQ(rig.status_of(big_again), snd::kStatusBadMsg);
    Io big_in_again = rig.rx(1, 3842);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    CHECK_EQ(rig.status_of(big_in_again), snd::kStatusBadMsg);
    REQUIRE(rig.set_params(0, snd::kBufferBytesMax, 2176, 2, kRate48000) == snd::kStatusOk);
    const Io at_cap = rig.tx(0, ramp(snd::kBufferBytesMax / 2, 0));
    CHECK(rig.used(snd::kQueueTx).empty());
    CHECK_EQ(rig.dev.queued(0), 1u);
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);  // completes it
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    CHECK_EQ(rig.status_of(at_cap), snd::kStatusOk);
    // a whole buffer is a message (PREPARE gives it back)
    const Io whole = rig.tx(0, ramp(4352, 0));
    CHECK(rig.used(snd::kQueueTx).empty());
    CHECK_EQ(rig.dev.queued(0), 1u);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
    CHECK_EQ(rig.status_of(whole), snd::kStatusOk);
    // a message without frames completes when it is due
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    rig.tx(0, {});
    CHECK_EQ(rig.used(snd::kQueueTx).size(), 1u);
}

// The device's own pacing: the guest's last message held until it gives
// another (a guest that keeps one queued never sees an xrun), at most for
// hold_ms; a hold past the gap starts the cursor again from now
TEST(the_last_message_is_held_while_the_guest_may_give_another)
{
    Rig rig(true, Pacing::device());
    REQUIRE(rig.probe());
    const Pacing p = Pacing::device();
    REQUIRE(p.out_lead_ms == 0 && p.hold_ms == 200);
    REQUIRE(rig.set_params(0, 8704, 2176, 2, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 0) == snd::kStatusOk);
    const Io a = rig.tx(0, ramp(1088, 0)), b = rig.tx(0, ramp(1088, 0));
    REQUIRE(rig.pcm(snd::kPcmStart, 0) == snd::kStatusOk);
    // at real time: the first at its end, 11.33 ms
    rig.sched.advance(11 * kMs);
    CHECK(rig.used(snd::kQueueTx).empty());
    rig.sched.advance(400'000);
    auto u = rig.used(snd::kQueueTx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, a.head);
    // the second, the last, is held past its end (22.67 ms)
    rig.sched.advance(30 * kMs);
    CHECK(rig.used(snd::kQueueTx).empty());
    CHECK_EQ(rig.dev.counts(0).holds, 1u);
    // another one, within the gap: the held one at once, the new one held
    const Io c = rig.tx(0, ramp(1088, 0));
    u = rig.used(snd::kQueueTx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, b.head);
    CHECK_EQ(rig.dev.counts(0).gaps, 0u);
    // held for at most 200 ms, then given back (the guest's own xrun)
    rig.sched.advance(199 * kMs);
    CHECK(rig.used(snd::kQueueTx).empty());
    rig.sched.advance(2 * kMs);
    u = rig.used(snd::kQueueTx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, c.head);
    CHECK_EQ(rig.dev.queued(0), 0u);
    // a hold past the gap: when the guest gives another, the cursor
    // starts again from now (no burst): the held one completes a period on
    // (the guest's next one after that xrun is the stream's first gap)
    const Io d = rig.tx(0, ramp(1088, 0));
    CHECK_EQ(rig.dev.counts(0).gaps, 1u);
    rig.sched.advance(100 * kMs);
    CHECK(rig.used(snd::kQueueTx).empty());
    rig.tx(0, ramp(1088, 0));
    CHECK(rig.used(snd::kQueueTx).empty());
    CHECK_EQ(rig.dev.counts(0).gaps, 2u);
    rig.sched.advance(11'400'000);
    u = rig.used(snd::kQueueTx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, d.head);
    // the same for input: the capture's last buffer is kept
    REQUIRE(rig.set_params(1, 3840, 960, 1, kRate48000) == snd::kStatusOk);
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    const Io r1 = rig.rx(1, 960), r2 = rig.rx(1, 960);
    REQUIRE(rig.pcm(snd::kPcmStart, 1) == snd::kStatusOk);
    // the input lead (20 ms): the first two are due at once, the second held
    u = rig.used(snd::kQueueRx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, r1.head);
    rig.sched.advance(100 * kMs);
    CHECK(rig.used(snd::kQueueRx).empty());
    rig.rx(1, 960);
    u = rig.used(snd::kQueueRx);
    REQUIRE(u.size() == 1u);
    CHECK_EQ(u[0].first, r2.head);
    CHECK(rig.dev.counts(1).holds >= 1u);
}

// The device's own input pacing: 20 ms ahead of real time, after 30 ms of
// silence, so the host's frames it reads were captured by then
TEST(input_ahead_of_time_after_a_preroll)
{
    Pacing p = Pacing::device();
    REQUIRE(p.in_lead_ms == 20 && p.in_preroll_ms == 30);
    p.hold_ms = 0;
    Rig rig(true, p);
    REQUIRE(rig.probe());
    REQUIRE(rig.set_params(1, 3840, 960, 1, kRate48000) == snd::kStatusOk);  // 10 ms periods, mono
    REQUIRE(rig.pcm(snd::kPcmPrepare, 1) == snd::kStatusOk);
    std::vector<Io> msgs;
    for (int i = 0; i < 4; i++) msgs.push_back(rig.rx(1, 960));
    REQUIRE(rig.pcm(snd::kPcmStart, 1) == snd::kStatusOk);
    {
        std::lock_guard lock(rig.backend.mu);
        for (int i = 0; i < 960; i++) rig.backend.mic.push_back(static_cast<int16_t>(i + 1));
    }
    // ends at 10 and 20 ms: due at once; at 30 ms: after 10 ms; at 40: 20 ms
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 2u);
    rig.sched.advance(9'900'000);
    CHECK(rig.used(snd::kQueueRx).empty());
    rig.sched.advance(200'000);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    rig.sched.advance(10 * kMs);
    CHECK_EQ(rig.used(snd::kQueueRx).size(), 1u);
    // 30 ms of silence (the first three), then the host's frames
    for (int m = 0; m < 3; m++) {
        for (int i = 0; i < 480; i++) CHECK_EQ(rig.g.get<int16_t>(msgs[m].data + 2 * i), 0);
    }
    for (int i = 0; i < 480; i++) CHECK_EQ(rig.g.get<int16_t>(msgs[3].data + 2 * i), static_cast<int16_t>(i + 1));
    const VirtioSound::Counts c = rig.dev.counts(1);
    CHECK_EQ(c.frames, 1920u);
    CHECK_EQ(c.host_frames, 480u);
    CHECK_EQ(c.silent_frames, 0u);  // the pre-roll is not the host's silence
}

// On the board's threads (a virtio executor, a device loop on the host's
// clock) with host threads at the backend, the device's own pacing: a
// playback and a capture of 600 ms at real time, then the transport
// destroyed with messages in flight and the timer armed, then the device
TEST(threads_real_time_and_teardown_in_flight)
{
    struct LockedBackend final : SoundBackend {
        std::mutex mu;
        std::vector<int16_t> out;
        uint64_t written = 0, given = 0;
        std::atomic<int> active{0};
        bool start(uint8_t, uint32_t, uint32_t) override { return true; }
        void stop(uint8_t) override {}
        size_t write(const int16_t* pcm, size_t frames) override
        {
            std::lock_guard lock(mu);
            out.insert(out.end(), pcm, pcm + 2 * frames);
            written += frames;
            return frames;
        }
        size_t read(int16_t* pcm, size_t frames) override
        {
            std::lock_guard lock(mu);
            for (size_t i = 0; i < frames; i++) pcm[i] = 1000;
            given += frames;
            return frames;
        }
    } backend;
    HostClock clock;
    EventLoop virtio_loop(clock, "snd-virtio"), device_loop(clock, "snd-devices");
    FakeGuest g(8 << 20);
    IrqController irqs;
    irqs.configure(kLine, IrqTrigger::Edge);
    irqs.unmask(kLine);
    VirtioSound::Options o;
    o.clock = &clock;
    o.scheduler = &device_loop;
    o.backend = &backend;
    auto dev = std::make_unique<VirtioSound>(o);
    VirtioMmioTransport::Options to;
    to.executor = &virtio_loop;
    auto t = std::make_unique<VirtioMmioTransport>(g.memory, IrqLine(&irqs, kLine), dev.get(), to);
    VirtioDriver d(*t, g);
    REQUIRE(d.probe(feature_bit(kFeatureRingEventIdx), {64, 64, 64, 64}));
    // control requests one at a time, as the driver sends them (waiting for each)
    auto ctl = [&](uint32_t code, uint32_t stream, std::vector<uint8_t> extra = {}) {
        std::vector<uint8_t> r;
        put32(r, 0, code);
        put32(r, 4, stream);
        r.insert(r.end(), extra.begin(), extra.end());
        const uint64_t rq = g.alloc(r.size()), rs = g.alloc(4);
        for (size_t i = 0; i < r.size(); i++) g.put<uint8_t>(rq + i, r[i]);
        d.submit(snd::kQueueControl, {{rq, static_cast<uint32_t>(r.size()), false}, {rs, 4, true}});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        uint32_t id, len;
        while (!d.queues[snd::kQueueControl]->get_used(id, len)) {
            if (std::chrono::steady_clock::now() > deadline) return 0u;
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        return g.get<uint32_t>(rs);
    };
    auto params = [](uint32_t buffer, uint32_t period, uint8_t channels) {
        std::vector<uint8_t> p(16, 0);
        put32(p, 0, buffer);
        put32(p, 4, period);
        p[12] = channels;
        p[13] = snd::kFormatS16;
        p[14] = kRate48000;
        return p;
    };
    REQUIRE(ctl(snd::kPcmSetParams, 0, params(8704, 2176, 2)) == snd::kStatusOk);
    REQUIRE(ctl(snd::kPcmSetParams, 1, params(3840, 960, 1)) == snd::kStatusOk);
    REQUIRE(ctl(snd::kPcmPrepare, 0) == snd::kStatusOk);
    REQUIRE(ctl(snd::kPcmPrepare, 1) == snd::kStatusOk);
    // fixed buffers, given again as they come back
    struct Slot {
        uint64_t hdr, data, status;
    };
    std::map<uint16_t, Slot> tx_slots, rx_slots;
    auto send_tx = [&](const Slot& s) {
        const uint16_t h = d.submit(snd::kQueueTx, {{s.hdr, 4, false}, {s.data, 2176, false}, {s.status, 8, true}});
        tx_slots[h] = s;
    };
    auto send_rx = [&](const Slot& s) {
        const uint16_t h = d.submit(snd::kQueueRx, {{s.hdr, 4, false}, {s.data, 960, true}, {s.status, 8, true}});
        rx_slots[h] = s;
    };
    for (int i = 0; i < 4; i++) {
        Slot s{g.alloc(4), g.alloc(2176), g.alloc(8)};
        g.put<uint32_t>(s.hdr, 0);
        for (int k = 0; k < 1088; k++) g.put<int16_t>(s.data + 2 * uint64_t(k), static_cast<int16_t>(k));
        send_tx(s);
        Slot r{g.alloc(4), g.alloc(960), g.alloc(8)};
        g.put<uint32_t>(r.hdr, 1);
        send_rx(r);
    }
    // the host's threads at the backend meanwhile (as the audio engine's)
    std::atomic<bool> host_run{true};
    std::thread host([&] {
        while (host_run) {
            {
                std::lock_guard lock(backend.mu);
                backend.out.clear();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    // before the starts: no stream's time began before t0
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(ctl(snd::kPcmStart, 0) == snd::kStatusOk);
    REQUIRE(ctl(snd::kPcmStart, 1) == snd::kStatusOk);
    uint64_t tx_done = 0, rx_done = 0;
    bool rx_ok = true;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(600)) {
        uint32_t id, len;
        while (d.queues[snd::kQueueTx]->get_used(id, len)) {
            tx_done++;
            const Slot s = tx_slots[static_cast<uint16_t>(id)];
            tx_slots.erase(static_cast<uint16_t>(id));
            send_tx(s);
        }
        while (d.queues[snd::kQueueRx]->get_used(id, len)) {
            rx_done++;
            const Slot s = rx_slots[static_cast<uint16_t>(id)];
            rx_slots.erase(static_cast<uint16_t>(id));
            // the first three: the pre-roll's 30 ms of silence
            const int16_t want = rx_done <= 3 ? 0 : 1000;
            rx_ok = rx_ok && len == 968 && g.get<int16_t>(s.data) == want && g.get<uint32_t>(s.status) == snd::kStatusOk;
            send_rx(s);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    host_run = false;
    host.join();
    CHECK(rx_ok);
    // real time within the timers' jitter: output up to 20 ms ahead
    const double out_s = double(tx_done) * 544 / 48000, in_s = double(rx_done) * 480 / 48000;
    std::printf("threads: %.3f s: output %.3f s, input %.3f s, gaps %llu %llu\n", elapsed, out_s, in_s,
                static_cast<unsigned long long>(dev->counts(0).gaps), static_cast<unsigned long long>(dev->counts(1).gaps));
    // the device's own pacing: output at real time, input 20 ms ahead
    CHECK(out_s <= elapsed + 0.005 && out_s >= elapsed - 0.25);
    CHECK(in_s <= elapsed + 0.025 && in_s >= elapsed - 0.25);
    // teardown with messages in flight and the timer armed
    CHECK(dev->queued(0) > 0 || dev->queued(1) > 0);
    t.reset();
    CHECK_EQ(dev->queued(0), 0u);
    CHECK(!dev->running(0));
    device_loop.post([] {});
    std::this_thread::sleep_for(std::chrono::milliseconds(30));  // a timer firing without the transport
    dev.reset();
    virtio_loop.stop();
    device_loop.stop();
}
