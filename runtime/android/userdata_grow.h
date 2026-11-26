// SPDX-License-Identifier: GPL-2.0-or-later
//
// Growing the userdata filesystem (runtime/README.md, Growing the userdata
// filesystem). The images library grew the instance's userdata disk while
// no run held it and recorded the filesystem's grow in
// <instance>/userdata-grow.json (images/README.md, Growing the userdata
// disk). Once the guest's boot completed, the runtime grows /data online to
// the disk's size with the guest's own resize2fs (e2fsprogs in the image),
// as root through the image's su, over the guest's adbd (guest_adb.h):
//
//  1. a probe: /data's mount (device, type), the device's size, the
//     device-mapper layer under it (name, the disks beneath it, its table)
//     and the filesystem's block count, block size and blocks per group
//     (tune2fs -l), df /data;
//  2. the decision (probe_outcome()): /data must be ext4 on the userdata
//     disk itself, or on one dm-default-key target (metadata encryption,
//     which vold sets up at every boot with the disk's current size) over
//     it that maps the whole disk, and the guest must see the disk's whole
//     size; a filesystem as large as the device (to the block) is full
//     already;
//  3. the grow: resize2fs on the device (online: EXT4_IOC_RESIZE_FS, which
//     also turns a filesystem without reserved descriptor blocks into
//     meta_bg), then the block count and df /data again (resize_outcome()):
//     the filesystem must reach the device's last group and df must show
//     more than before; a resize2fs that succeeds without growing a
//     filesystem within one group of the device is full as well (resize2fs
//     leaves out a last group too small for its metadata).
//
// The record (run_job()): each try counts (attempts); before resize2fs runs
// the record says so (resized, kept by the images library's retry and new
// grows; reason "interrupted", the filesystem unmeasured), so a run that
// ends in it leaves a counted try; a failure keeps the record with its
// error, its kind (reason) and the filesystem's measured size, and after
// kMaxAttempts tries the runtime gives up (the app shows the error; a new
// grow or a retry starts again). Success deletes the clone from before the
// grow, then the record. The guest keeps running either way.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "json.h"

namespace van::runtime::android::grow {

inline constexpr const char* kRecordName = "userdata-grow.json";
inline constexpr int64_t kRecordFormat = 1;
inline constexpr int kMaxAttempts = 3;

// The probe once a try, up to kProbeTries tries kProbeRetry apart where the
// guest's adbd does not answer; resize2fs writes the new groups' inode
// tables (about 1/64 of the growth) through the guest's encryption, so it
// may take minutes
inline constexpr std::chrono::milliseconds kProbeTimeout{60000};
inline constexpr int kProbeTries = 3;
inline constexpr std::chrono::milliseconds kProbeRetry{5000};
inline constexpr std::chrono::milliseconds kResizeTimeout{15 * 60 * 1000};

// The kinds of a try's failure (the record's reason, images/README.md)
inline constexpr const char* kReasonNoSu = "no_su";              // the image has no su
inline constexpr const char* kReasonNoRoot = "no_root";          // su gave no root
inline constexpr const char* kReasonNoAnswer = "no_answer";      // the guest did not answer
inline constexpr const char* kReasonUnsupported = "unsupported"; // /data cannot grow there
inline constexpr const char* kReasonInterrupted = "interrupted"; // the run ended in resize2fs
inline constexpr const char* kReasonResize = "resize_failed";    // resize2fs failed

// The record (images/README.md): the values the runtime reads and writes;
// every other member is kept as it is
struct Record {
    json::Value doc;  // the whole object
    uint64_t from_bytes = 0;
    uint64_t to_bytes = 0;
    std::string backup;  // the clone's file name in the instance; empty: none
    int attempts = 0;
    uint64_t fs_bytes = 0;
    bool resized = false;  // a resize2fs started under this record (never cleared)
    std::string error;
    std::string reason;    // the error's kind (kReason*); empty: none
};

// False with why for a document that is not a record of kRecordFormat (or
// whose backup is not a plain file name)
bool parse_record(std::string_view text, Record* out, std::string* why);

// The record's document with attempts, fs_bytes, resized, error and reason
// set from r
std::string record_text(const Record& r);

enum class Plan {
    None,     // no record
    Grow,     // a try this boot
    GivenUp,  // kMaxAttempts tries failed: the record waits for the app
};
Plan plan(bool have_record, const Record& r);

// What the guest answered (key=value lines; the commands' "end=1" last)
struct Answer {
    bool complete = false;     // the last line came
    bool su_missing = false;   // the image has no su
    std::string su_error;      // su's own complaint (not root)
    std::string mount;         // /data's device as mounted
    std::string type;          // its filesystem type
    std::string device;        // the device's path, links resolved
    uint64_t device_bytes = 0;
    std::string dm_name;       // with a device-mapper device
    std::string dm_slaves;     // the disks beneath it, space-separated
    std::string dm_table;      // its table's lines after dmctl's header, "\n"-separated
    uint64_t block_size = 0;
    uint64_t blocks = 0;       // the filesystem's block count
    uint64_t blocks_per_group = 0;
    uint64_t df_kib = 0;       // df -k /data's size
    int resize_status = -1;    // resize2fs's exit status; -1: not run
    std::string resize_output; // its output's lines
};

// The probe and the grow, each one command for the guest's shell (the
// shell user, root through su); disk is the userdata disk's name in the
// guest ("vdc"), device the probe's device
std::string probe_command();
std::string resize_command(const std::string& device);

Answer parse_answer(std::string_view output);

struct Outcome {
    enum class Kind {
        Resize,  // the probe: go on with resize2fs
        Full,    // the filesystem fills the device: nothing to do
        Grew,    // resize2fs grew it
        Failed,
    };
    Kind kind = Kind::Failed;
    uint64_t fs_bytes = 0;  // the filesystem's size as measured; 0: not measured
    std::string detail;     // Full and Grew: the sizes; Failed: why
    std::string reason;     // Failed: its kind (kReason*)
};

// The probe's answer for a userdata disk of disk_bytes named disk in the
// guest
Outcome probe_outcome(const Answer& a, uint64_t disk_bytes, const std::string& disk);
// The grow's answer after the probe's
Outcome resize_outcome(const Answer& probe, const Answer& a);

// A device path the commands may name: /dev/block/ and the characters of
// device names
bool safe_device(const std::string& path);

// What the job needs of the run
struct JobHost {
    // a command for the guest's shell: false with why when it got no answer
    std::function<bool(const std::string& command, std::chrono::milliseconds timeout, std::string* out,
                       std::string* why)>
        shell;
    std::function<bool()> cancelled;                   // the run stops
    std::function<bool(std::chrono::milliseconds)> pause;  // false: the run stops
    std::function<bool(const std::string& text)> save;     // the record's new text
    // the filesystem fills the disk: the clone (backup, may be empty), then
    // the record, deleted
    std::function<void(const std::string& backup)> finish;
    std::function<void(const std::string& line)> log;
};

enum class JobResult {
    Cancelled,  // the run stopped first (a counted try stays counted)
    Failed,     // the try's failure recorded
    Grew,       // resize2fs grew the filesystem: record and clone deleted
    Full,       // it filled the disk already: record and clone deleted
    NotSaved,   // the record could not be written before resize2fs: nothing run
};

// One try of the grow for a record r read at the start, a userdata disk of
// disk_bytes named disk in the guest: the probe, the decision, resize2fs
// and the record's transitions (userdata_grow.h's head)
JobResult run_job(Record r, uint64_t disk_bytes, const std::string& disk, const JobHost& host);

}  // namespace van::runtime::android::grow
