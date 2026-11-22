// SPDX-License-Identifier: GPL-2.0-or-later
//
// The AndroidPipe services of the stock emulator that are not graphics:
// "qemud" (boot-properties, sensors, gps, camera, fingerprintlisten,
// hw-control), "QemuMiscPipe", "clipboard" and "multidisplay", ported from
// the previous VirtualAndroid project's QEMU-free services to the pipe ABI
// of van/devices/android_pipe.h (services/README.md).
//
// One Services object serves one PipeCore: the core's pipe lock guards all
// of its state, so service callbacks, timer callbacks and host pushes are
// serialized on it. The runtime creates it with the core the transports use
// (RanchuBoard's pipe_core: vsock port 5000 on tier 1, the goldfish pipe on
// tiers 2 and 3) and installs the services of that transport.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/goldfish/address_space.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/services/host.h"

namespace van::services {

// Transports a pipe service is offered on (Services::install()).
inline constexpr unsigned kTransportVsock = 1u << 0;         // CID 2 port 5000
inline constexpr unsigned kTransportGoldfishPipe = 1u << 1;  // /dev/goldfish_pipe*

struct ServiceInfo {
    std::string_view name;  // the connector name: "pipe:<name>[:<args>]"
    unsigned transports;    // kTransport* bits
};

// The pipe services of this library, in registration order.
std::span<const ServiceInfo> pipe_services();
// The qemud sub-services ("pipe:qemud:<name>[:<param>]").
std::span<const std::string_view> qemud_services();

struct BootProperty {
    std::string name;
    std::string value;
};

struct DisplayConfig {
    uint32_t width = 1080;
    uint32_t height = 2340;
    uint32_t dpi = 440;
    uint32_t flags = 0;
};

// The stock emulator's sensor set on API 37 ("list-sensors" = 133119): ids
// 0..10 and acceleration-uncalibrated (17).
inline constexpr uint32_t kDefaultSensorsMask = 0x207ff;

struct Config {
    // qemud:boot-properties, in this order (then the host's provider).
    // Default: default_boot_properties().
    std::vector<BootProperty> boot_properties;
    bool use_default_boot_properties = true;
    // qemu.timezone ("Region/City"). Empty: the host's /etc/localtime link,
    // if any. The host provider may override it.
    std::string timezone;
    // qemu.sf.fake_camera: "none" when qemud:camera lists a host camera,
    // else "back" (older images show the guest's fake camera only when it is
    // "back").
    bool auto_fake_camera = true;

    // qemud:sensors "list-sensors". Empty: the host's sensor_available_mask,
    // else kDefaultSensorsMask.
    std::optional<uint32_t> sensors_mask;
    // Fastest report period the services honour (the guest may ask for
    // 1 ms). Raise it for slow guests.
    uint32_t sensors_min_period_ms = 10;

    // androidboot.qemu.camera_protocol_ver of the image profile: 0 sends
    // frames through the pipe, 1 writes them to goldfish_address_space.
    int camera_protocol = 1;
    // Bytes of the goldfish_address_space area (the board's
    // GoldfishAddressSpace::Options::area_size). Protocol 1 refuses a frame
    // outside [0, address_space_size) before address_space_write() sees it.
    uint64_t address_space_size = devices::goldfish::kAddressSpaceAreaSize;

    // multidisplay: display 0 as announced on QUERY (the stock host does).
    DisplayConfig primary_display;
};

// The stock emulator's list minus what qemu-props ignores (dalvik.vm.heapsize,
// ro.opengles.version): qemu.sf.fake_camera=back, qemu.hw.mainkeys=0,
// qemu.sf.lcd_density=440, net.wifi_mac_prefix=5554.
std::vector<BootProperty> default_boot_properties();
// What qemu-props accepts: a name without '=', blanks or controls, a value
// of at most 91 bytes, and name=value within its 125-byte receive buffer.
bool valid_boot_property(std::string_view name, std::string_view value);

// A host with no callbacks (headless runs, tests).
const VanServicesHost* null_host();

struct GuestStatus {
    unsigned boots = 0;        // boot-properties lists served
    unsigned heartbeats = 0;   // QemuMiscPipe heartbeats in this boot
    bool boot_completed = false;
};

class Services {
public:
    // `host` is copied (nullptr or a wrong abi_version: the null host).
    // `scheduler` drives the periodic sensor reports and the 1 Hz GPS fix
    // (null: sensors report only when the guest changes them, no GPS
    // repeat); its clock is the services' time base (null: a HostClock).
    // `core` and `scheduler` must outlive the object.
    Services(devices::goldfish::PipeCore& core, const VanServicesHost* host, Config config,
             devices::Scheduler* scheduler);
    // Every transport that uses the core must be gone (destroy the board
    // first): a live connection aborts the process. Registered names are
    // replaced by a stub that refuses connections.
    ~Services();
    Services(const Services&) = delete;
    Services& operator=(const Services&) = delete;

    // Registers every service offered on one of `transports` with the core.
    // Once; false if called again or a registration failed.
    bool install(unsigned transports);
    // Names registered by install().
    std::vector<std::string> installed() const;

    // Host pushes, any thread (the C functions of host.h call these).
    void sensor_event(int sensor, const float* values, int count);  // a VanSensor
    void location_update(const VanLocation& location);
    void clipboard_from_host(std::string_view utf8);
    // The guest's clipboard monitor is connected and has read every host
    // text queued for it (it sets the guest's clip right after the read;
    // it sends no echo of a host text)
    bool clipboard_delivered() const;
    void fingerprint_touch(int finger_id);
    bool set_boot_property(std::string_view name, const char* value);
    bool set_display(uint32_t id, const DisplayConfig& display);  // width 0 removes

    GuestStatus guest_status() const;
    // Guest pipes open on the installed services.
    size_t live_connections() const;

    // The handle for host.h's C functions.
    VanServices* handle();

    struct State;

private:
    std::unique_ptr<State> state_;
};

}  // namespace van::services
