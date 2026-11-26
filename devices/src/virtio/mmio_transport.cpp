// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/mmio_transport.h"

#include <chrono>
#include <cinttypes>
#include <cstdlib>
#include <cstring>

#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

constexpr uint64_t kTransportFeatures =
    feature_bit(kFeatureVersion1) | feature_bit(kFeatureRingIndirectDesc) |
    feature_bit(kFeatureRingEventIdx);

void set_low(uint64_t& r, uint32_t v) { r = (r & ~uint64_t{0xffffffff}) | v; }
void set_high(uint64_t& r, uint32_t v) { r = (r & uint64_t{0xffffffff}) | (uint64_t{v} << 32); }

}  // namespace

class VirtioMmioTransport::TaskToken {
public:
    explicit TaskToken(VirtioMmioTransport& transport) : transport_(transport)
    {
        std::lock_guard lock(transport_.idle_mutex_);
        transport_.tasks_in_flight_++;
    }
    ~TaskToken()
    {
        std::lock_guard lock(transport_.idle_mutex_);
        if (--transport_.tasks_in_flight_ == 0) {
            transport_.idle_cv_.notify_all();
        }
    }
    TaskToken(const TaskToken&) = delete;
    TaskToken& operator=(const TaskToken&) = delete;

private:
    VirtioMmioTransport& transport_;
};

VirtioMmioTransport::VirtioMmioTransport(const GuestMemory& memory, IrqLine irq,
                                         VirtioDevice* device, Options options)
    : memory_(memory), irq_(irq), device_(device), options_(options)
{
    if (device_) {
        queues_.resize(device_->num_queues());
        device_->bind(this);
    }
}

VirtioMmioTransport::~VirtioMmioTransport()
{
    // A task still alive would run on (or release its token into) freed
    // memory: abort rather than continue, as EventLoop::stop() does.
    if (!wait_idle(10 * kNsPerSec)) {
        log(LogLevel::Error, "virtio-mmio", "executor tasks still pending 10 s into destruction");
        std::abort();
    }
    if (device_) {
        device_->bind(nullptr);
    }
}

uint32_t VirtioMmioTransport::device_id() const { return device_ ? device_->device_id() : kDeviceIdNone; }

uint32_t VirtioMmioTransport::status() const
{
    std::lock_guard lock(mutex_);
    return status_;
}

uint32_t VirtioMmioTransport::interrupt_status() const
{
    std::lock_guard lock(mutex_);
    return interrupt_status_;
}

uint64_t VirtioMmioTransport::driver_features() const
{
    std::lock_guard lock(mutex_);
    return driver_features_;
}

uint32_t VirtioMmioTransport::config_generation() const
{
    std::lock_guard lock(mutex_);
    return config_generation_;
}

bool VirtioMmioTransport::wait_idle(uint64_t timeout_ns) const
{
    std::unique_lock lock(idle_mutex_);
    return idle_cv_.wait_for(lock, std::chrono::nanoseconds(timeout_ns),
                             [this] { return tasks_in_flight_ == 0; });
}

uint64_t VirtioMmioTransport::offered_features() const
{
    return device_ ? (device_->device_features() | kTransportFeatures) : 0;
}

bool VirtioMmioTransport::live() const
{
    return device_ && (status_ & kStatusDriverOk) && !(status_ & kStatusNeedsReset);
}

uint64_t VirtioMmioTransport::mmio_read(uint64_t offset, unsigned size)
{
    std::lock_guard lock(mutex_);
    if (offset >= mmio_reg::kConfig) {
        const uint32_t off = static_cast<uint32_t>(offset - mmio_reg::kConfig);
        if (!device_ || off >= device_->config_size() || size > device_->config_size() - off) {
            return 0;
        }
        uint8_t bytes[8] = {};
        device_->read_config(off, bytes, size);
        uint64_t v = 0;
        std::memcpy(&v, bytes, size);
        return v;
    }
    if (size != 4 || offset % 4) {
        log(LogLevel::GuestError, "virtio-mmio", "register read 0x%" PRIx64 " size %u", offset, size);
        return 0;
    }
    return read_register(static_cast<uint32_t>(offset));
}

void VirtioMmioTransport::mmio_write(uint64_t offset, unsigned size, uint64_t value)
{
    std::lock_guard lock(mutex_);
    if (offset >= mmio_reg::kConfig) {
        const uint32_t off = static_cast<uint32_t>(offset - mmio_reg::kConfig);
        if (!device_ || off >= device_->config_size() || size > device_->config_size() - off) {
            return;
        }
        uint8_t bytes[8];
        std::memcpy(bytes, &value, size);
        device_->write_config(off, bytes, size);
        return;
    }
    if (size != 4 || offset % 4) {
        log(LogLevel::GuestError, "virtio-mmio", "register write 0x%" PRIx64 " size %u", offset, size);
        return;
    }
    write_register(static_cast<uint32_t>(offset), static_cast<uint32_t>(value));
}

VirtioMmioTransport::QueueState* VirtioMmioTransport::selected_queue()
{
    return queue_sel_ < queues_.size() ? &queues_[queue_sel_] : nullptr;
}

uint32_t VirtioMmioTransport::read_register(uint32_t offset)
{
    using namespace mmio_reg;
    switch (offset) {
    case kMagicValue:
        return kMmioMagic;
    case kVersion:
        return kMmioVersion;
    case kDeviceId:
        return device_id();
    case kVendorId:
        return options_.vendor_id;
    case kDeviceFeatures: {
        const uint64_t f = offered_features();
        return device_features_sel_ == 0 ? static_cast<uint32_t>(f)
             : device_features_sel_ == 1 ? static_cast<uint32_t>(f >> 32)
                                         : 0;
    }
    case kQueueNumMax: {
        QueueState* q = selected_queue();
        return q ? device_->queue_max_size(queue_sel_) : 0;
    }
    case kQueueReady: {
        QueueState* q = selected_queue();
        return q && q->ready ? 1 : 0;
    }
    case kInterruptStatus:
        return interrupt_status_;
    case kStatus:
        return status_;
    case kShmLenLow:
    case kShmLenHigh:
        return 0xffffffff;  // no shared memory regions
    case kShmBaseLow:
    case kShmBaseHigh:
        return 0xffffffff;
    case kConfigGeneration:
        return config_generation_;
    default:
        // Write-only registers read as 0.
        return 0;
    }
}

void VirtioMmioTransport::write_register(uint32_t offset, uint32_t value)
{
    using namespace mmio_reg;
    if (!device_) {
        return;  // empty slot
    }
    QueueState* q = selected_queue();
    switch (offset) {
    case kDeviceFeaturesSel:
        device_features_sel_ = value;
        break;
    case kDriverFeaturesSel:
        driver_features_sel_ = value;
        break;
    case kDriverFeatures:
        if (status_ & kStatusFeaturesOk) break;  // frozen after FEATURES_OK
        if (driver_features_sel_ == 0) {
            set_low(driver_features_, value);
        } else if (driver_features_sel_ == 1) {
            set_high(driver_features_, value);
        }
        break;
    case kQueueSel:
        queue_sel_ = value;
        break;
    case kQueueNum:
        if (q && !q->ready) {
            q->num = value;  // range-checked by enable_queue()
        }
        break;
    case kQueueReady:
        if (!q) break;
        if (value == 1 && !q->ready) {
            enable_queue(queue_sel_);
        } else if (value == 0) {
            q->ready = false;
            q->ring.reset();
        }
        break;
    case kQueueNotify:
        if (value < queues_.size()) {
            kick(value);
        }
        break;
    case kInterruptAck:
        interrupt_status_ &= ~value;
        if (options_.trigger == IrqTrigger::Level) {
            irq_.set_level(interrupt_status_ != 0);
        }
        break;
    case kStatus:
        write_status(value);
        break;
    case kQueueDescLow:
        if (q && !q->ready) set_low(q->desc, value);
        break;
    case kQueueDescHigh:
        if (q && !q->ready) set_high(q->desc, value);
        break;
    case kQueueDriverLow:
        if (q && !q->ready) set_low(q->driver, value);
        break;
    case kQueueDriverHigh:
        if (q && !q->ready) set_high(q->driver, value);
        break;
    case kQueueDeviceLow:
        if (q && !q->ready) set_low(q->device, value);
        break;
    case kQueueDeviceHigh:
        if (q && !q->ready) set_high(q->device, value);
        break;
    case kShmSel:
        break;
    default:
        log(LogLevel::GuestError, "virtio-mmio", "write of register 0x%x", offset);
        break;
    }
}

void VirtioMmioTransport::write_status(uint32_t value)
{
    if (value == 0) {
        reset_locked();
        return;
    }
    const uint32_t added = value & ~status_;
    if (added & kStatusFeaturesOk) {
        const uint64_t offered = offered_features();
        const bool ok = (driver_features_ & ~offered) == 0 &&
                        (driver_features_ & feature_bit(kFeatureVersion1)) &&
                        device_->accept_features(driver_features_);
        if (!ok) {
            log(LogLevel::GuestError, "virtio-mmio", "features 0x%" PRIx64 " rejected (offered 0x%" PRIx64 ")",
                driver_features_, offered);
            value &= ~kStatusFeaturesOk;
        }
    }
    // NEEDS_RESET is the device's bit; the driver cannot set or clear it.
    status_ = (value & ~kStatusNeedsReset) | (status_ & kStatusNeedsReset);
    if ((added & kStatusDriverOk) && (status_ & kStatusFeaturesOk)) {
        device_->activate(*this);
    }
}

void VirtioMmioTransport::enable_queue(unsigned index)
{
    QueueState& q = queues_[index];
    if (!(status_ & kStatusFeaturesOk)) {
        log(LogLevel::GuestError, "virtio-mmio", "queue %u enabled before FEATURES_OK", index);
    }
    if (q.num == 0 || q.num > device_->queue_max_size(index)) {
        log(LogLevel::GuestError, "virtio-mmio", "queue %u size %u (max %u)", index, q.num,
            unsigned{device_->queue_max_size(index)});
        device_error("queue size out of range");
        return;
    }
    auto ring = std::make_unique<SplitVirtqueue>(memory_, static_cast<uint16_t>(q.num), q.desc, q.driver,
                                                 q.device, driver_features_);
    if (!ring->valid()) {
        device_error(ring->error().c_str());
        return;
    }
    q.ring = std::move(ring);
    q.ready = true;
}

void VirtioMmioTransport::kick(unsigned index)
{
    QueueState& q = queues_[index];
    if (!q.ready || !q.ring || !live()) {
        return;
    }
    if (!options_.executor) {
        device_->queue_notify(*this, index);
        return;
    }
    device_->queue_notify_inline(*this, index);
    if (!q.kick_pending.expired()) {
        return;  // a posted task will see this notification's buffers
    }
    // The token lives as long as the task: destroying the task, run or not,
    // releases the count and expires kick_pending.
    auto token = std::make_shared<TaskToken>(*this);
    q.kick_pending = token;
    const uint64_t epoch = reset_epoch_;
    options_.executor->post([this, index, epoch, token] {
        std::lock_guard lock(mutex_);
        if (epoch != reset_epoch_) {
            return;  // the device was reset meanwhile
        }
        QueueState& state = queues_[index];
        state.kick_pending.reset();
        if (state.ready && state.ring && live()) {
            device_->queue_notify(*this, index);
        }
    });
}

void VirtioMmioTransport::reset_locked()
{
    for (QueueState& q : queues_) {
        q = QueueState{};
    }
    status_ = 0;
    device_features_sel_ = 0;
    driver_features_sel_ = 0;
    driver_features_ = 0;
    queue_sel_ = 0;
    interrupt_status_ = 0;
    reset_epoch_++;
    irq_.lower();
    if (device_) {
        device_->reset();
    }
}

void VirtioMmioTransport::raise_interrupt(uint32_t bits)
{
    const uint32_t added = bits & ~interrupt_status_;
    interrupt_status_ |= bits;
    if (options_.trigger == IrqTrigger::Level) {
        irq_.set_level(true);
    } else if (added) {
        irq_.pulse();
    }
}

SplitVirtqueue* VirtioMmioTransport::queue(unsigned index)
{
    if (index >= queues_.size() || !queues_[index].ready || broken()) {
        return nullptr;
    }
    return queues_[index].ring.get();
}

void VirtioMmioTransport::notify_used(unsigned index)
{
    if (index >= queues_.size() || !queues_[index].ring) return;
    if (queues_[index].ring->should_interrupt()) {
        raise_interrupt(kInterruptVring);
    }
}

void VirtioMmioTransport::notify_config()
{
    config_generation_++;
    if (status_ & kStatusDriverOk) {
        raise_interrupt(kInterruptConfig);
    }
}

void VirtioMmioTransport::device_error(const char* reason)
{
    log(LogLevel::GuestError, "virtio-mmio", "device %u needs reset: %s", device_id(), reason);
    if (status_ & kStatusNeedsReset) return;
    status_ |= kStatusNeedsReset;
    if (status_ & kStatusDriverOk) {
        raise_interrupt(kInterruptConfig);
    }
}

bool VirtioMmioTransport::run_locked(const std::function<void(VirtioTransport&)>& fn)
{
    std::lock_guard lock(mutex_);
    if (!live()) return false;
    fn(*this);
    return true;
}

void VirtioMmioTransport::run_host(const std::function<void(VirtioTransport&)>& fn)
{
    std::lock_guard lock(mutex_);
    fn(*this);
}

}  // namespace van::devices::virtio
