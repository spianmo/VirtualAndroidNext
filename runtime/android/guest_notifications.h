// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's notifications to the host (runtime/README.md, Host bridges
// and Guest settings): the notification helper, an app of ours
// (helpers/notifications/, its APK made by helpers/build-helper.py) that
// the runtime installs into the guest's /data as the shell user and allows
// as a notification listener (cmd notification allow_listener), passes
// every notification Android shows to the host over an abstract socket of
// the guest, which the runtime reaches through the guest's adbd
// (localabstract:, guest_adb.h); no root, no SELinux change, no permission
// of the helper's own (it has no uses-permission and no launcher activity:
// the launcher shows no icon for it). The guest's own state is the record:
// nothing is kept on the host.
//
// The protocol: frames of a 4-byte big-endian length (1..kMaxFrame) and
// that many bytes of fields, each a 2-byte big-endian length and its UTF-8
// bytes (an image's: its bytes); the first field names the message.
//   helper -> host: hello <protocol> <version>; posted <key> <package>
//   <app> <title> <text> <post time ms> <flags> [<image id> <image kind>
//   [<sender> <avatar id> <conversation> <group> <group icon id>
//   <conversation id> <participants>]] (helper version 2 on: the id of its
//   image, "" for none, and where it comes from: large, sender, app or
//   picture; version 6 on, a conversation's (Android's MessagingStyle; ""
//   each for another notification): the name of the sender of its last
//   message from another person, the id of that sender's avatar, the
//   conversation's title, 1 for a group (else 0), the id of the group's
//   icon, Android's id of the conversation (its shortcut's) and the other
//   senders' names, one per line, at most 8); image <id> <bytes> (a
//   PNG or JPEG of at most kMaxImage bytes, before the first post that
//   names it on the connection, as its image, avatar or group icon; later
//   posts name the id alone: the
//   helper remembers the last 16 ids it sent, the host keeps the last
//   kImageCache it was sent or named, so it has each); removed <key> <reason>;
//   synced <count> (the notifications Android showed at the connection
//   were sent, each posted with kFlagHistory); ready <key> (a ticket is
//   taken); opened <key> <result>.
//   host -> helper: open <key> <ticket>: the helper answers ready (then
//   the runtime starts the helper's OpenActivity with the ticket through
//   the guest's shell, which fires the notification's content intent as a
//   tap in the shade does, asking for the unlock first on a locked guest:
//   the activity claims the ticket at its start, within 30 s of the open,
//   and the unlock may take up to 120 s; opened's result then "locked"
//   where it did not come, "expired" for a ticket claimed late) or opened
//   with "gone" or "refused".
// The helper sends only what Android gives a listener and skips ongoing,
// foreground-service, local-only and group-summary notifications, media
// sessions, those without a title or text, and its own.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "guest_adb.h"

namespace van::runtime::android {

inline constexpr const char* kNotificationHelper = "org.virtualandroidnext.notifications";
// The listener's component, as cmd notification takes it, and as Android's
// notification service names it in its dump
inline constexpr const char* kNotificationListener = "org.virtualandroidnext.notifications/.NotificationsListener";
inline constexpr const char* kNotificationListenerFull =
    "org.virtualandroidnext.notifications/org.virtualandroidnext.notifications.NotificationsListener";
inline constexpr const char* kNotificationOpenActivity = "org.virtualandroidnext.notifications/.OpenActivity";
// The helper's abstract socket (adbd's localabstract: service)
inline constexpr const char* kNotificationSocket = "virtualandroidnext.notifications";
// The helper's versionCode (its manifest's). The guest's helper is the
// runtime's when its one APK file is the embedded APK byte for byte (its
// SHA-256); any other (a newer versionCode, another signer's, other bytes
// or splits) is replaced by it
inline constexpr unsigned kNotificationHelperVersion = 6;
inline constexpr const char* kNotificationProtocol = "1";
inline constexpr size_t kMaxFrame = 262144;
inline constexpr size_t kMaxField = 65535;
// An image is one field; the images a channel keeps (the helper's
// ImageRules: it remembers half as many as sent)
inline constexpr size_t kMaxImage = kMaxField;
inline constexpr size_t kImageCache = 32;
// A conversation's other senders a post names at most (the helper's
// ConversationRules.MAX_PARTICIPANTS)
inline constexpr size_t kMaxParticipants = 8;
// posted's flags
inline constexpr uint32_t kFlagSilent = 1;     // Android shows it without alerting
inline constexpr uint32_t kFlagHistory = 2;    // it was there when the host connected
inline constexpr uint32_t kFlagAlertOnce = 4;  // an update of it alerts once only

// The helper's APK (helpers/notification_helper_apk.inc): its base64, size
// and SHA-256 (64 hex digits)
std::string_view notification_helper_apk_base64();
size_t notification_helper_apk_size();
std::string_view notification_helper_apk_sha256();

// A notification's key for a log line: its package (the key's second
// '|' field, "?" without one) and "#" with 8 hex digits of the key's FNV-1a
// (32-bit, of its UTF-8 bytes; the helper's and the app's logs give the
// same), never the key, whose tag is the posting app's own string
std::string notification_key_label(std::string_view key);

// Where a post's image comes from (van/vm.h, enum van_vm_notification_image)
enum class ImageKind : uint32_t { none = 0, large = 1, sender = 2, app = 3, picture = 4 };
// posted's name of it (large, sender, app, picture); nullopt for another
std::optional<ImageKind> image_kind_from(std::string_view name);

// An image's format and size from its bytes: a PNG's IHDR or a JPEG's
// frame header (SOFn); nullopt for other bytes or a side of 0 or past 4096
struct ImageInfo {
    enum class Format { png, jpeg };
    Format format = Format::png;
    uint32_t width = 0, height = 0;
};
std::optional<ImageInfo> image_info(std::string_view bytes);

// The images of one channel by id, the least recently put or got dropped
// past max
class ImageCache {
public:
    explicit ImageCache(size_t max = kImageCache) : max_(max) {}
    void put(const std::string& id, std::string bytes);
    // the id's bytes, now the most recently used; nullptr where not kept
    const std::string* get(const std::string& id);
    size_t size() const { return order_.size(); }

private:
    size_t max_;
    std::deque<std::string> order_;  // ids, least recently used first
    std::map<std::string, std::string> bytes_;
    void touch(const std::string& id);
};

// ---- frames ----

// A frame of the fields (each cut to kMaxField bytes at a UTF-8
// character's start); empty when they would not fit kMaxFrame
std::string encode_frame(const std::vector<std::string>& fields);

// The helper's byte stream as frames, in order
class FrameReader {
public:
    void feed(std::string_view bytes);
    // The next whole frame's fields; false when none is complete yet or the
    // stream is bad (a length of 0 or past kMaxFrame, a field past its
    // frame), which bad() then says
    bool next(std::vector<std::string>& fields);
    bool bad() const { return !error_.empty(); }
    const std::string& error() const { return error_; }

private:
    std::string buf_;
    size_t at_ = 0;
    std::string error_;
};

// One message of the helper, checked
struct HelperMessage {
    enum class Kind { Hello, Posted, Removed, Synced, Ready, Opened, Image };
    Kind kind = Kind::Hello;
    std::string key;
    // Hello: protocol and version; Posted: package, app, title, text
    std::string protocol;
    unsigned version = 0;
    std::string package, app, title, text;
    int64_t post_time_ms = 0;
    uint32_t flags = 0;
    int32_t reason = 0;   // Removed
    uint32_t count = 0;   // Synced
    std::string result;   // Opened
    // Posted (helper version 2 on): its image's id ("" none) and kind;
    // Image: id and its bytes (a PNG or JPEG)
    std::string image_id;
    ImageKind image_kind = ImageKind::none;
    std::string data;
    // Posted (helper version 6 on), a conversation's: its sender's name,
    // avatar id, title, group flag, group icon id, Android's id of it and
    // the other senders' names ("" none; an id that is no id: none)
    std::string sender, avatar_id, conversation, group_icon_id, conversation_id;
    bool group = false;
    std::vector<std::string> participants;
};
// The frame's message; nullopt (with why) for an unknown one or one whose
// fields are missing or not numbers where numbers belong, or an image
// whose id is no hex id (16 to 64 digits) or whose bytes are no PNG or
// JPEG of 1..kMaxImage bytes (extra trailing fields are a later protocol's
// and ignored; a post's image fields that are not an id and a kind: the
// post without an image; its conversation's fields are read only when all
// seven are there, a group flag other than 0 or 1 is not one, and an
// avatar or group icon id that is no id is none; at most kMaxParticipants
// names, empty ones dropped)
std::optional<HelperMessage> parse_helper_message(const std::vector<std::string>& fields, std::string* why);

// ---- the helper in the guest ----

// The guest's state of the helper: `pm list packages --show-versioncode`,
// the notification service's listener lines (dumpsys notification) and
// the SHA-256 of each of the package's files (`pm path`, sha256sum), in
// three sections that a line "~" ends
std::string helper_state_command();
struct HelperState {
    std::optional<unsigned> version;  // installed; its versionCode
    bool allowed = false;             // among the allowed listeners of user 0
    bool user_set = false;            // user 0 set its access (allowed or not)
    std::vector<std::string> files;   // the package's files' SHA-256, in pm path's order
    std::string unread;               // a file's line that is no SHA-256 ("" none)
    // installed, its one file the embedded APK
    bool ours() const;
};
// false (with why) for an answer that is not the three sections, a version
// that is no number, or a dump without the listeners' lines
bool parse_helper_state(const std::string& output, HelperState* out, std::string* why);

std::string helper_install_command();   // pm install -r from the base64 APK on its standard input
std::string helper_uninstall_command();
std::string helper_allow_command();     // cmd notification allow_listener, then the state again
std::string helper_disallow_command();  // cmd notification disallow_listener, then the state again
// The tap: the guest woken (KEYCODE_WAKEUP wakes a sleeping guest and does
// nothing to an awake one) and OpenActivity started with the ticket
std::string helper_open_command(const std::string& ticket);
// am start's answer to it: started
bool helper_open_started(const std::string& output);

struct HelperOutcome {
    enum class Outcome {
        Installed,  // installed (or replaced) and allowed: detail the version replaced ("" for none)
        Allowed,    // installed already, allowed now
        Kept,       // installed and allowed already
        Revoked,    // installed, its access turned off in Android's Settings: kept so (detail: a
                    // version replaced, "" for none)
        Removed,    // uninstalled (off)
        Absent,     // not installed (off)
        Skipped,    // cannot run in this guest: detail why
        Failed,     // detail why; a later try may do it
    };
    Outcome outcome = Outcome::Failed;
    std::string detail;
    std::optional<unsigned> version;  // installed after it (Installed, Allowed, Kept, Revoked)
};
// One try. on: installed where the guest's data has none or another APK
// than the embedded one (HelperState::ours(); pm install -r, which keeps
// Android's record of its access; refused for another signer's or a
// higher versionCode: uninstalled and installed anew, the helper keeps no
// data), read back (ours, else a failure: nothing else is ever allowed;
// a file that cannot be hashed fails the try), then allowed where its
// access is not set; one whose access is set and off (the user turned it
// off in Android's Settings: Android records the shell's allow_listener
// and Settings' toggle alike as the user's choice, so "set, not allowed"
// is the user's turn-off) is kept so, also across an uninstall that
// dropped the record (disallow_listener once ours is installed records it
// again; *keep_off, where given, carries it to the caller's next try).
// A helper installed where the guest's data had none whose access is set
// and off is allowed: that is the record Android 13 and 14 keep of an
// uninstalled helper (from Android 15 on the uninstall drops it), not a
// user's turn-off, which needs the helper installed.
// off: pm uninstall alone (which drops Android's record of its access;
// Android 13 and 14 keep its user-set record), read back: still installed
// is a failure with its access untouched (no user-set turn-off left
// behind).
HelperOutcome ensure_notification_helper(const GuestShell& shell, bool on, bool* keep_off = nullptr);

// ---- the worker ----

// What reaches the host (van/vm.h, van_vm_notification)
struct HostNotification {
    enum class Kind { Posted = 1, Removed = 2, Synced = 3, Opened = 4, State = 5 };
    Kind kind = Kind::Posted;
    std::string key, package, app, title, text, detail;
    int64_t post_time_ms = 0;
    uint32_t flags = 0;
    int32_t reason = 0;
    uint32_t count = 0;
    // State: van/vm.h's enum van_vm_notifications_state
    int32_t state = 0;
    // Posted: its image's bytes ("" none), id and kind (the channel's
    // cache resolves the post's id)
    std::string image, image_id;
    ImageKind image_kind = ImageKind::none;
    // Posted, a conversation's: its sender, title, Android's id of it, the
    // other senders (one per line), the group flag, and the sender's avatar
    // and the group's icon with their ids (resolved as the image)
    std::string sender, conversation, conversation_id, participants;
    bool group = false;
    std::string avatar, avatar_id, group_icon, group_icon_id;
};

// The mode a run applies (van/vm.h, enum van_vm_notifications)
enum class NotificationMode { untouched = 0, off = 1, on = 2 };
std::optional<NotificationMode> notification_mode_from(uint32_t value);

// The helper's states (van/vm.h, enum van_vm_notifications_state)
enum class HelperLink {
    off = 0,           // no helper (off, or removed)
    connected = 1,     // the channel is up: notifications come
    connecting = 2,    // installed and allowed, the channel not (yet, or again) up
    revoked = 3,       // its access turned off in Android's Settings
    unavailable = 4,   // could not be installed or allowed (detail)
};

// One worker per run, as the guest's keyboard's (guest_keyboard.h):
// started once the guest's boot completed (ready()); set() changes the
// mode (coalesced, the last one wins); open() asks for a tap. Every call
// but stop() returns at once. The worker applies the mode
// (ensure_notification_helper(), each with tries), then while on and
// allowed keeps the channel to the helper open (made again after it ends:
// 1 s, doubling up to 30 s; the guest's state read again then, so a
// turn-off in Android's Settings is told and a helper that is no longer
// the embedded APK is replaced, the mode applied again, before the next
// connection) and delivers its messages, each
// post with its image, avatar and group icon from the channel's
// ImageCache (one the cache does not have: the post without it, logged
// once per id; each image received
// logged with its id, format, sides and size, never its pixels; a tap's
// outcome logged with notification_key_label(), never the key).
class GuestNotifications {
public:
    using Shell = std::function<bool(const std::string& command, std::chrono::milliseconds timeout,
                                     const std::atomic<bool>& cancel, std::string* output, std::string* why)>;
    // The channel: the service's stream (guest_service_stream()) until it
    // ends; false with the reason
    using Stream = std::function<bool(const std::string& service, const ServiceStream& stream,
                                      const std::atomic<bool>& cancel, std::string* why)>;
    struct Options {
        Shell shell;
        Stream stream;
        std::function<void(const HostNotification&)> deliver;           // on the worker's thread
        std::function<void(const std::string& line)> log;               // lines of the runtime log
        std::function<std::thread(std::function<void()>)> start_thread;  // the worker's
        // a ticket's bytes (16 random bytes as 32 hex digits)
        std::function<std::string()> ticket;
        int tries = 3;
        std::chrono::milliseconds timeout{60000};
        std::chrono::milliseconds retry{5000};
        std::chrono::milliseconds reconnect{1000};
        std::chrono::milliseconds reconnect_max{30000};
        // an open whose answer did not come (past the helper's own bound
        // of the guest's unlock, 120 s)
        std::chrono::milliseconds open_timeout{180000};
        std::chrono::milliseconds slice{100};
    };

    GuestNotifications(Options options, NotificationMode mode);
    ~GuestNotifications();
    GuestNotifications(const GuestNotifications&) = delete;
    GuestNotifications& operator=(const GuestNotifications&) = delete;

    void set(NotificationMode mode);
    // A tap of the host's copy: queued for the channel; false (nothing
    // queued) while the channel is not up or the key is empty
    bool open(const std::string& key);
    void ready();
    void stop();
    void cancel();

    // For the tests
    bool idle_within(std::chrono::milliseconds timeout);
    HelperLink link();
    struct Counts {
        unsigned commands = 0;   // shell commands (each try)
        unsigned streams = 0;    // channel connections tried
        unsigned delivered = 0;  // messages to the host
        unsigned opens = 0;      // taps sent to the helper
        unsigned images = 0;     // images received
        unsigned imaged = 0;     // posts delivered with their image
        unsigned unresolved = 0; // images a post named that the cache did not have
        unsigned avatars = 0;    // posts delivered with a conversation's avatar
    };
    Counts counts();

private:
    struct Pending {
        std::string ticket;
        std::chrono::steady_clock::time_point since;
    };
    void run();
    // the mode applied with its tries; false when superseded or stopped
    bool apply(NotificationMode mode, uint64_t generation);
    // the channel once; true when it was up
    bool channel(uint64_t generation);
    void report(HelperLink link, const std::string& detail);
    void deliver(const HostNotification& n);
    void log(const std::string& line);
    bool wait_for(std::chrono::milliseconds d, uint64_t generation);

    Options o_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool ready_ = false;
    bool stopping_ = false;
    bool busy_ = false;
    NotificationMode mode_;
    uint64_t generation_ = 1;
    uint64_t applied_ = 0;
    bool streaming_ = false;  // the channel is up (open() queues)
    std::deque<std::string> opens_;
    HelperLink link_ = HelperLink::off;
    std::string link_detail_;
    bool link_told_ = false;
    std::string mismatch_;  // the helper speaks another protocol: why (the worker's)
    std::atomic<bool> cancel_{false};
    std::atomic<bool> stream_cancel_{false};
    std::thread thread_;
    Counts counts_;
};

}  // namespace van::runtime::android
