// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio mac80211_hwsim (device ID 29) with a built-in access point: the
// stock emulator's Wi-Fi ("virtiowifi"). The image creates one hwsim radio
// (wlan0) when ro.boot.qemu.virtiowifi=1 (init.ranchu.rc's ranchu-net,
// mac80211_create_radios; the kernel has mac80211_hwsim.radios=0), and
// Linux's drivers/net/wireless/virtual/mac80211_hwsim.c, once it finds this
// device, sends every 802.11 frame of its radios here instead of looping
// them through the kernel. The device answers as the emulator's AP does,
// and bridges the station's data to a NetBackend (the uplink) as Ethernet.
// The access point's logic is ported from the earlier VirtualAndroid
// project's QEMU device va_wifi.c (GPL-2.0-or-later); the hwsim message
// numbers are facts of the Linux driver's interface, defined here.
//
//  - Queue 0 (tx, guest -> host): one generic netlink message per buffer,
//    as the driver would multicast it to wmediumd: HWSIM_CMD_FRAME (an
//    802.11 frame of radio ADDR_TRANSMITTER on FREQ, with FLAGS, TX_INFO
//    and a COOKIE), HWSIM_CMD_ADD_MAC_ADDR / DEL_MAC_ADDR (ignored).
//  - Queue 1 (rx, host -> guest): HWSIM_CMD_TX_INFO_FRAME (the status of
//    each transmitted frame, acknowledged or not, sent before any reply)
//    and HWSIM_CMD_FRAME (a frame for radio ADDR_RECEIVER), one message per
//    buffer. The driver parses them strictly (NL_VALIDATE_STRICT): only
//    attributes of its policy, exact sizes, nothing after the last one.
//
// The access point: an open 802.11g network, by default SSID "AndroidWifi"
// on channel 6 with BSSID 02:15:b2:00:00:01, which the image's first-boot
// setup (SdkSetup) saves as a known network, so the guest joins it on its
// own. It sends beacons every beacon_interval (102.4 ms, on the Scheduler;
// none without one) once the radio has sent a frame, answers probe
// requests on its channel, accepts open-system authentication and
// association of one station, and bridges data frames (802.11 + LLC/SNAP
// <-> Ethernet II) to the uplink. Frames the radio sends on another
// channel are not acknowledged (it is scanning). Power save is ignored:
// frames are delivered at once, beacons never announce buffered traffic.
// With access_point off the radio hears nothing (no network in range):
// every frame's status is "not acknowledged", nothing else arrives.
//
// Threads: queue work under the transport lock (the device's callbacks);
// the uplink's NetReceiver::receive() from any thread and the beacon timer
// on the Scheduler's thread take the transport lock through the host link.
// Guest frames go to NetBackend::send() under the transport lock. The
// uplink is attached when the transport binds the device and detached
// (before the host link) when it unbinds it or the device goes, as
// VirtioNet does. on_station runs under the transport lock: it must not
// block or call the device.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/virtio/net.h"
#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace hwsim {
// Linux drivers/net/wireless/virtual/mac80211_hwsim.h (enum hwsim_commands,
// enum hwsim_attrs, enum hwsim_tx_control_flags, enum hwsim_vqs)
inline constexpr uint8_t kCmdFrame = 2;
inline constexpr uint8_t kCmdTxInfoFrame = 3;
inline constexpr uint8_t kCmdAddMacAddr = 7;
inline constexpr uint8_t kCmdDelMacAddr = 8;
inline constexpr uint16_t kAttrAddrReceiver = 1;
inline constexpr uint16_t kAttrAddrTransmitter = 2;
inline constexpr uint16_t kAttrFrame = 3;
inline constexpr uint16_t kAttrFlags = 4;
inline constexpr uint16_t kAttrRxRate = 5;
inline constexpr uint16_t kAttrSignal = 6;
inline constexpr uint16_t kAttrTxInfo = 7;
inline constexpr uint16_t kAttrCookie = 8;
inline constexpr uint16_t kAttrFreq = 19;
inline constexpr uint16_t kAttrTxInfoFlags = 21;
inline constexpr uint16_t kAttrMax = 31;  // the attributes the parser keeps (types above are skipped)
inline constexpr uint32_t kTxCtlReqTxStatus = 1u << 0;
inline constexpr uint32_t kTxCtlNoAck = 1u << 1;
inline constexpr uint32_t kTxStatAck = 1u << 2;
inline constexpr uint32_t kTxInfoSize = 8;  // IEEE80211_TX_MAX_RATES x struct hwsim_tx_rate {s8 idx; u8 count;}
inline constexpr unsigned kQueueTx = 0;
inline constexpr unsigned kQueueRx = 1;
// include/uapi/linux/netlink.h, genetlink.h
inline constexpr uint32_t kNlmsgHeader = 16;
inline constexpr uint32_t kGenlHeader = 4;
inline constexpr uint32_t kNlaHeader = 4;
inline constexpr size_t kMaxFrame = 2304;          // IEEE80211_MAX_DATA_LEN
inline constexpr size_t kMaxTxMessage = 16384;     // larger tx buffers are cut
inline constexpr uint8_t kRateIndex1M = 0;         // the 2.4 GHz band's rate table
inline constexpr uint8_t kRateIndex54M = 11;

// One generic netlink message of the hwsim family, as the driver reads it
inline uint32_t align4(uint32_t n) { return (n + 3) & ~3u; }

class Message {
public:
    explicit Message(uint8_t cmd);
    void put(uint16_t type, std::span<const uint8_t> payload);
    void put_u32(uint16_t type, uint32_t value);
    // The message with its length set
    std::vector<uint8_t> finish();

private:
    std::vector<uint8_t> data_;
};

// A parsed message: the command and the attributes up to kAttrMax (the
// last of a type wins); false for a malformed one
struct Parsed {
    uint8_t cmd = 0;
    std::array<std::span<const uint8_t>, kAttrMax + 1> attrs{};
    bool has(uint16_t type) const { return type <= kAttrMax && attrs[type].data() != nullptr; }
};
bool parse(std::span<const uint8_t> message, Parsed& out);
}  // namespace hwsim

using MacAddress = std::array<uint8_t, 6>;

class VirtioWifi final : public VirtioDevice, private NetReceiver {
public:
    struct Config {
        std::string ssid = "AndroidWifi";  // 1..32 bytes
        uint8_t channel = 6;               // 2.4 GHz, 1..13
        MacAddress bssid{0x02, 0x15, 0xb2, 0x00, 0x00, 0x01};
        bool access_point = true;          // false: no network in range
        uint64_t beacon_interval_ns = 102'400'000;  // 100 TU
        int32_t signal_dbm = -50;
        uint16_t queue_size = 256;
        size_t max_rx_messages = 256;      // waiting for the guest's rx buffers; more are dropped
        // A station joined (true) or left (false) the network
        std::function<void(bool joined, const MacAddress& station)> on_station;
    };

    struct Stats {
        uint64_t tx_messages = 0;     // messages from the driver
        uint64_t tx_frames = 0;       // HWSIM_CMD_FRAME among them
        uint64_t tx_acked = 0;        // ... acknowledged
        uint64_t tx_malformed = 0;    // unparsable messages, frames without the needed attributes
        uint64_t rx_messages = 0;     // messages delivered to the guest
        uint64_t rx_dropped = 0;      // no driver, full queue, too big for a buffer
        uint64_t beacons = 0;
        uint64_t to_uplink = 0;       // Ethernet frames from the station to the uplink
        uint64_t from_uplink = 0;     // Ethernet frames from the uplink to the station
        uint64_t uplink_dropped = 0;  // uplink frames with no station to take them, or too big
        bool associated = false;
        MacAddress station{};
        MacAddress radio{};           // the guest radio's hwsim address (ADDR_TRANSMITTER)
    };

    // `uplink` (may be null: data frames go nowhere) and `scheduler` (may be
    // null: no beacons) must outlive the device.
    VirtioWifi(NetBackend* uplink, Scheduler* scheduler, Config config);
    explicit VirtioWifi(NetBackend* uplink = nullptr, Scheduler* scheduler = nullptr)
        : VirtioWifi(uplink, scheduler, Config{}) {}
    ~VirtioWifi() override;
    VirtioWifi(const VirtioWifi&) = delete;
    VirtioWifi& operator=(const VirtioWifi&) = delete;

    uint32_t device_id() const override { return kDeviceIdMac80211Hwsim; }
    uint64_t device_features() const override { return 0; }
    unsigned num_queues() const override { return 2; }
    uint16_t queue_max_size(unsigned index) const override;
    void activate(VirtioTransport& transport) override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;
    void reset() override;
    void bind(VirtioHost* host) override;

    const Config& config() const { return config_; }
    uint32_t frequency_mhz() const { return freq_; }
    Stats stats() const;

private:
    bool receive(std::span<const uint8_t> frame) override;  // the uplink's Ethernet frames
    void beacon_tick();
    void flush_rx(VirtioTransport& t);
    void queue_message(VirtioTransport& t, std::vector<uint8_t> message);
    void handle_tx(VirtioTransport& t);
    void handle_message(VirtioTransport& t, std::span<const uint8_t> message);
    void handle_frame(VirtioTransport& t, std::span<const uint8_t> f);
    void handle_mgmt(VirtioTransport& t, unsigned subtype, std::span<const uint8_t> f);
    void handle_probe_req(VirtioTransport& t, std::span<const uint8_t> f);
    void handle_auth(VirtioTransport& t, std::span<const uint8_t> f);
    void handle_assoc(VirtioTransport& t, std::span<const uint8_t> f, bool reassoc);
    void handle_data(VirtioTransport& t, unsigned subtype, std::span<const uint8_t> f);
    void station_left(const char* how);
    void rx_frame(VirtioTransport& t, std::span<const uint8_t> frame, uint8_t rate);
    size_t mgmt_header(uint8_t* f, unsigned subtype, const uint8_t* da);
    size_t bss_info(uint8_t* f, size_t off, bool beacon) const;
    void send_simple_mgmt(VirtioTransport& t, unsigned subtype, const uint8_t* da, uint16_t reason);
    bool ssid_matches(std::span<const uint8_t> ies) const;

    NetBackend* uplink_;
    Config config_;
    const Clock* clock_;  // the scheduler's: beacon timestamps
    uint32_t freq_;
    VirtioHostLink link_;
    // Under the transport lock.
    std::deque<std::vector<uint8_t>> rx_messages_;
    bool have_radio_ = false;
    MacAddress radio_{};
    bool authenticated_ = false;
    bool associated_ = false;
    MacAddress station_{};
    uint16_t seq_ = 0;
    Stats stats_;
    Timer beacon_;  // last: destroyed first
};

}  // namespace van::devices::virtio
