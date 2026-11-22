// SPDX-License-Identifier: GPL-2.0-or-later
//
// Internals of the pipe services: the shared context, the pipe instance base
// class behind AndroidPipeFuncs, the qemud multiplexer and the service
// classes. Everything here runs with the pipe lock (Context::core) held
// unless a comment says otherwise.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "van/devices/android_pipe.h"
#include "van/devices/clock.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/log.h"
#include "van/services/protocol.h"
#include "van/services/services.h"

namespace van::services {

namespace dev = van::devices;
using dev::LogLevel;
using dev::log;

// A growable byte FIFO (the previous project's svc_fifo.c).
class ByteFifo {
public:
    size_t size() const { return data_.size() - head_; }
    bool empty() const { return size() == 0; }
    void push(const void* p, size_t n);
    size_t pop(void* dst, size_t n);
    void clear()
    {
        data_.clear();
        head_ = 0;
    }

private:
    std::vector<uint8_t> data_;
    size_t head_ = 0;
};

// State shared by every service of one Services object.
struct Context {
    Context(dev::goldfish::PipeCore& core, const VanServicesHost* host, Config config,
            dev::Scheduler* scheduler);

    uint64_t now_ns() const { return clock->now_ns(); }
    // The guest's elapsedRealtime now, from the sensors HAL's "time:".
    int64_t guest_time_ns() const { return static_cast<int64_t>(now_ns()) + guest_time_offset_ns; }
    void guest_event(VanGuestEvent event);

    dev::goldfish::PipeCore& core;
    VanServicesHost host{};  // every callback NULL for the null host
    Config config;
    std::vector<BootProperty> boot_properties;  // the current list
    dev::Scheduler* scheduler;
    std::unique_ptr<dev::HostClock> own_clock;
    const dev::Clock* clock;
    GuestStatus status;
    int64_t guest_time_offset_ns = 0;  // guest elapsedRealtime - now_ns()
    size_t live = 0;                   // open pipe instances
};

inline constexpr size_t kDefaultMaxPending = 1u << 20;

// One guest pipe of a service: its output queue towards the guest and the
// wake bookkeeping of the AndroidPipe ABI.
class PipeInstance {
public:
    PipeInstance(Context& ctx, void* hwpipe, size_t max_pending = kDefaultMaxPending);
    virtual ~PipeInstance();
    PipeInstance(const PipeInstance&) = delete;
    PipeInstance& operator=(const PipeInstance&) = delete;

    // AndroidPipeFuncs.
    int send(const AndroidPipeBuffer* buffers, int count);
    int recv(AndroidPipeBuffer* buffers, int count);
    unsigned poll() const;
    void wake_on(int flags);

    // Host -> guest; false (dropped) beyond the queue bound.
    bool queue(std::string_view bytes);
    size_t pending() const { return out_.size(); }
    // The guest reads end of stream once the queued bytes are read. Safe
    // inside on_data(): the transport is told after it returns.
    void close_from_host();
    bool host_closed() const { return host_closed_; }
    void* hwpipe() const { return hwpipe_; }
    Context& context() const { return ctx_; }

protected:
    // Guest -> host bytes; every byte is consumed (writes never block).
    virtual void on_data(const uint8_t* data, size_t len) = 0;

    Context& ctx_;

private:
    void* const hwpipe_;
    const size_t max_pending_;
    ByteFifo out_;
    unsigned wanted_ = 0;
    int busy_ = 0;
    bool host_closed_ = false;
    bool close_pending_ = false;
    bool overflow_logged_ = false;
};

// One registered pipe service name.
class PipeService {
public:
    PipeService(Context& ctx, const char* name, unsigned transports)
        : ctx_(ctx), name_(name), transports_(transports)
    {
    }
    virtual ~PipeService() = default;
    PipeService(const PipeService&) = delete;
    PipeService& operator=(const PipeService&) = delete;

    const char* name() const { return name_; }
    unsigned transports() const { return transports_; }
    // A guest connected; args is the text after "<name>:" or null. Null
    // refuses the connection.
    virtual PipeInstance* open(void* hwpipe, const char* args) = 0;

protected:
    Context& ctx_;

private:
    const char* name_;
    unsigned transports_;
};

// The AndroidPipeFuncs of every PipeService (opaque = PipeService*, or null
// for a name that refuses connections).
extern const AndroidPipeFuncs kPipeFuncs;

// ---- qemud ----

class QemudClient;

// The per-client logic of a qemud service.
class QemudHandler {
public:
    virtual ~QemudHandler() = default;
    // One frame of a framed service (NUL after it), or a chunk of bytes.
    virtual void on_message(std::string_view message) = 0;
};

class QemudService {
public:
    QemudService(Context& ctx, const char* name, bool framed, size_t max_pending = kDefaultMaxPending)
        : ctx_(ctx), name_(name), framed_(framed), max_pending_(max_pending)
    {
    }
    virtual ~QemudService() = default;
    QemudService(const QemudService&) = delete;
    QemudService& operator=(const QemudService&) = delete;

    const char* name() const { return name_; }
    bool framed() const { return framed_; }
    size_t max_pending() const { return max_pending_; }
    // param: the text after "<name>:", or null. Null refuses the client.
    virtual std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) = 0;

protected:
    Context& ctx_;

private:
    const char* name_;
    bool framed_;
    size_t max_pending_;
};

class QemudClient final : public PipeInstance {
public:
    QemudClient(Context& ctx, void* hwpipe, QemudService& service);
    ~QemudClient() override;
    bool attach(const char* param);
    // One message to the guest: framed ("%04x") if the service frames.
    void send_message(std::string_view message);
    QemudService& service() const { return service_; }

private:
    void on_data(const uint8_t* data, size_t len) override;

    QemudService& service_;
    std::unique_ptr<QemudHandler> handler_;
    protocol::QemudFrameParser parser_;
};

class Qemud final : public PipeService {
public:
    explicit Qemud(Context& ctx);
    void add(std::unique_ptr<QemudService> service);
    PipeInstance* open(void* hwpipe, const char* args) override;

private:
    std::vector<std::unique_ptr<QemudService>> services_;
};

// ---- qemud services ----

class CameraService;

class BootPropertiesService final : public QemudService {
public:
    // qemu.sf.fake_camera follows what `camera` lists (Config::auto_fake_camera).
    BootPropertiesService(Context& ctx, CameraService& camera)
        : QemudService(ctx, "boot-properties", true), camera_(camera)
    {
    }
    std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) override;
    // The list a "list" request gets now.
    std::vector<BootProperty> current_list();

private:
    CameraService& camera_;
};

class SensorsService final : public QemudService {
public:
    explicit SensorsService(Context& ctx);
    ~SensorsService() override;
    std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) override;
    void set_values(VanSensor sensor, const float* values, int count);
    uint32_t available_mask() const;

    struct Client;

private:
    friend struct Client;
    struct Value {
        float v[4] = {0, 0, 0, 0};
        long measurement_id = 0;
    };
    void tick(Client& client);
    void reschedule();
    void on_timer();
    void update_host();
    uint64_t period_ns(const Client& client) const;

    std::array<Value, VAN_SENSOR_COUNT> values_{};
    std::vector<Client*> clients_;
    uint32_t host_enabled_ = 0;
    std::array<uint32_t, VAN_SENSOR_COUNT> host_period_ms_{};
    dev::Timer timer_;  // last
};

class GpsService final : public QemudService {
public:
    explicit GpsService(Context& ctx);
    ~GpsService() override;
    std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) override;
    void update(const VanLocation& location);

    struct Client;

private:
    friend struct Client;
    void send_fix();
    void on_timer();
    void set_host_enabled(bool on);

    std::vector<Client*> clients_;
    VanLocation fix_{};
    bool have_fix_ = false;
    bool host_enabled_ = false;
    dev::Timer timer_;  // last
};

class CameraService final : public QemudService {
public:
    explicit CameraService(Context& ctx);
    std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) override;
    // Cameras the guest may open, webcam0..n-1 (0 for protocol 1 without
    // address_space_write).
    int visible_cameras();
    // The factory's "list" lines: one per visible camera with a size within
    // 1280x1280; empty when the guest sees no host camera.
    std::string list_lines();

private:
    bool warned_ = false;
};

class FingerprintService final : public QemudService {
public:
    explicit FingerprintService(Context& ctx) : QemudService(ctx, "fingerprintlisten", true) {}
    std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) override;
    void touch(int finger_id);

    struct Client;

private:
    friend struct Client;
    std::vector<Client*> clients_;
};

class HwControlService final : public QemudService {
public:
    explicit HwControlService(Context& ctx) : QemudService(ctx, "hw-control", true) {}
    std::unique_ptr<QemudHandler> connect(QemudClient& client, const char* param) override;

    std::array<unsigned, 3> brightness{255, 0, 0};
};

// ---- the other pipe services ----

class MiscPipeService final : public PipeService {
public:
    explicit MiscPipeService(Context& ctx)
        : PipeService(ctx, "QemuMiscPipe", kTransportVsock | kTransportGoldfishPipe)
    {
    }
    PipeInstance* open(void* hwpipe, const char* args) override;
};

class ClipboardService final : public PipeService {
public:
    explicit ClipboardService(Context& ctx)
        : PipeService(ctx, "clipboard", kTransportVsock | kTransportGoldfishPipe)
    {
    }
    PipeInstance* open(void* hwpipe, const char* args) override;
    void from_host(std::string_view text);
    // A guest monitor is connected and has read every host text queued
    // for it
    bool delivered() const;

    class Pipe;

private:
    friend class Pipe;
    void from_guest(std::string_view text);

    std::vector<Pipe*> pipes_;
    std::string host_text_;
    bool host_valid_ = false;
    std::string guest_text_;
    bool guest_valid_ = false;
};

class MultidisplayService final : public PipeService {
public:
    static constexpr uint32_t kMaxDisplays = 10;

    explicit MultidisplayService(Context& ctx)
        : PipeService(ctx, "multidisplay", kTransportVsock | kTransportGoldfishPipe)
    {
        displays_.fill(DisplayConfig{0, 0, 0, 0});
    }
    PipeInstance* open(void* hwpipe, const char* args) override;
    bool set_display(uint32_t id, const DisplayConfig& display);

    class Pipe;

private:
    friend class Pipe;
    std::vector<Pipe*> pipes_;
    std::array<DisplayConfig, kMaxDisplays + 1> displays_;  // [0] unused; width 0: none
};

}  // namespace van::services
