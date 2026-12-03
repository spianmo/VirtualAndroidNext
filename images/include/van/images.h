/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * C API of the images component (for Swift): catalog of Google's SDK system
 * images, per-API profiles, verify + install, boot inputs, snapshots of an
 * instance's storage and the ext4 formatter. The library does no networking: the caller downloads the index
 * files and archives (URLSession on iOS) and hands over bytes or paths.
 *
 * Conventions:
 * - Functions returning int return VAN_IMG_OK (0) or an error code and fill
 *   *err (which may be NULL) with a message.
 * - Strings returned by the library are UTF-8 and owned by the handle they
 *   came from; each function says how long they stay valid. Copy them when
 *   in doubt.
 * - Progress callbacks return false to cancel; the operation then fails with
 *   VAN_IMG_ERR_CANCELLED and leaves no partial result.
 * - Handles are not thread-safe; use one per thread or lock around calls.
 */
#ifndef VAN_IMAGES_H
#define VAN_IMAGES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 4: van_img_profile_default
 * 6: the userdata disk's growth (van_img_userdata_get, van_img_userdata_grow,
 *    _grow_retry, _grow_cancel; VAN_IMG_ERR_BUSY, VAN_IMG_ERR_NO_SPACE)
 * 7: snapshots of an instance's storage (van_img_snapshots_*, van_img_snapshot_*;
 *    VAN_IMG_ERR_OTHER_IMAGE)
 * 8: van_img_prepare_args.host_codecs, van_img_profile_has_option
 * 9: van_img_prepare_args.vulkan */
#define VAN_IMG_API_VERSION 9

enum {
    VAN_IMG_OK = 0,
    VAN_IMG_ERR_FAILED = 1,     /* I/O, format or verification failure */
    VAN_IMG_ERR_CANCELLED = 2,  /* a progress callback returned false */
    VAN_IMG_ERR_ARGUMENT = 3,   /* invalid argument, or a request the instance refuses
                                   (a snapshot id that does not exist, a snapshot while
                                   a storage resize is pending) */
    VAN_IMG_ERR_SPACE = 4,      /* the output buffer is too small (checked before any work) */
    VAN_IMG_ERR_BUSY = 5,       /* in use: a run holds the disk or the instance's lock
                                   (Android is running), or another snapshot operation,
                                   a prepare or a storage resize holds the lock */
    VAN_IMG_ERR_NO_SPACE = 6,   /* the volume has too little free space, or none left */
    VAN_IMG_ERR_OTHER_IMAGE = 7 /* the snapshot is of another image or revision than the instance */
};

typedef struct van_img_error {
    int code;
    char message[512];
} van_img_error;

typedef bool (*van_img_progress_fn)(void *ctx, const char *stage, uint64_t done,
                                    uint64_t total);

int van_img_api_version(void);

/* "17" for 37, "12L" for 32, "5.0" for 21; "" when unknown. Static storage. */
const char *van_img_android_release_name(int api_major);

/* Lower-case hex SHA-1 of a buffer (e.g. a licence text the user accepted). */
void van_img_sha1_hex(const void *data, size_t len, char out[41]);

/* ---- Profiles ------------------------------------------------------------ */

typedef struct van_img_profiles van_img_profiles;

/* Loads every *.profile file of `dir` (the app bundles images/profiles). */
van_img_profiles *van_img_profiles_load(const char *dir, van_img_error *err);
void van_img_profiles_free(van_img_profiles *profiles);
/* The [defaults] entry `key` ("ram_mib", "userdata_mib", "lcd_density", ...)
 * of the profile with id `profile_id` as an integer, in *out. False when the
 * profile or the key is missing or the value is not an integer. */
bool van_img_profile_default(const van_img_profiles *profiles, const char *profile_id, const char *key,
                             int64_t *out);
/* Whether the launch option `option` ("host_codecs", "no_boot_animation", "vulkan")
 * changes the boot inputs of the profile's images: the profile has its
 * [options] entry with an effect. False for an unknown profile. */
bool van_img_profile_has_option(const van_img_profiles *profiles, const char *profile_id, const char *option);

/* ---- Catalog ------------------------------------------------------------- */

typedef struct van_img_catalog van_img_catalog;

van_img_catalog *van_img_catalog_new(void);
void van_img_catalog_free(van_img_catalog *cat);

/* The site list to fetch first, newest first: "addons_list-7.xml", ... ;
 * NULL past the end. Relative to the repository base URL. */
const char *van_img_site_list_name(size_t i);
/* "https://dl.google.com/android/repository/" */
const char *van_img_default_base_url(void);

/* Parses addons_list-N.xml fetched from list_url; afterwards the system-image
 * index URLs are available through van_img_catalog_site_url. */
int van_img_catalog_add_site_list(van_img_catalog *cat, const char *list_url,
                                  const void *xml, size_t len, van_img_error *err);
size_t van_img_catalog_site_count(const van_img_catalog *cat);
const char *van_img_catalog_site_url(const van_img_catalog *cat, size_t i);

/* Adds a sys-img2-N.xml fetched from index_url (relative archive URLs are
 * resolved against it). A file that is not an index fails and leaves the
 * catalog unchanged; a package without a usable archive (no complete
 * archive with a well-formed SHA-1) is skipped and listed below. */
int van_img_catalog_add_index(van_img_catalog *cat, const char *index_url, const void *xml,
                              size_t len, van_img_error *err);
/* Skipped packages: "<path> r<revision> (<index url>): <reason>". Valid until
 * the catalog is freed. */
size_t van_img_catalog_skipped_count(const van_img_catalog *cat);
const char *van_img_catalog_skipped(const van_img_catalog *cat, size_t i);

/* Rewrites archive URLs from Google's base to a mirror with the same layout;
 * call after adding indexes fetched from Google. */
void van_img_catalog_substitute_base(van_img_catalog *cat, const char *mirror_base_url);

/* Borrowed: must outlive the catalog's use of it. Enables tiers. */
void van_img_catalog_set_profiles(van_img_catalog *cat, const van_img_profiles *profiles);

typedef struct van_img_filter {
    const char *abi;          /* NULL or "": any ABI */
    uint32_t page_size;       /* 4096 or 16384; 0: any */
    bool include_previews;
    int max_channel;          /* 0 stable .. 3 canary */
    const char *tag;          /* NULL: any tag */
    const char *api;          /* "37.0" exact, "37" any minor; NULL: any */
    bool latest_only;         /* newest revision per package path */
    bool supported_only;      /* tier > 0 (needs profiles) */
} van_img_filter;

/* Defaults: arm64-v8a, 4 KiB pages, no previews, all channels, latest only. */
void van_img_filter_init(van_img_filter *f);

typedef struct van_img_package_info {
    const char *path;          /* "system-images;android-37.0;default;arm64-v8a" */
    const char *platform;      /* "android-37.0" */
    const char *tag;           /* primary tag id ("default") */
    const char *tag_display;
    const char *abi;
    const char *api_level;     /* as published ("37.0", "36x") */
    const char *android;       /* release name ("17") */
    const char *codename;
    const char *display_name;
    const char *vendor;
    const char *license_id;
    const char *channel;       /* "channel-0" */
    const char *site;          /* "sys-img/android" */
    const char *url;           /* preferred archive */
    const char *sha1;
    const char *store_id;      /* "android-37.0_default_arm64-v8a" */
    int api_major;
    int api_minor;
    int extension_level;
    int revision;
    int channel_index;
    uint32_t page_size;
    uint64_t size;             /* archive bytes */
    bool preview;
    bool license_warning;      /* see van_img_license_warning */
    int tier;                  /* 1..3, 0 unsupported */
    const char *profile_id;
    const char *support_reason;
} van_img_package_info;

/* The strings of a van_img_package_info (from _result, _default or _find)
 * belong to the catalog, one copy per package however often it is asked
 * for. They stay valid until the next van_img_catalog_add_index,
 * van_img_catalog_substitute_base or van_img_catalog_set_profiles call, or
 * van_img_catalog_free; a selection does not invalidate them. */

/* Runs a selection; its result indexes stay valid until the next selection
 * or van_img_catalog_add_index. Returns the number of packages. */
size_t van_img_catalog_select(van_img_catalog *cat, const van_img_filter *f);
bool van_img_catalog_result(van_img_catalog *cat, size_t i, van_img_package_info *out);
/* Android 17 (API 37.0, default tag) or the documented fallback. */
bool van_img_catalog_default(van_img_catalog *cat, van_img_package_info *out);
/* revision 0: newest. */
bool van_img_catalog_find(van_img_catalog *cat, const char *path, int revision,
                          van_img_package_info *out);
/* The licence text to show before download; NULL when unknown. Valid until
 * the catalog is freed. */
const char *van_img_catalog_license_text(const van_img_catalog *cat, const char *license_id);

/* Writes the warning for licences that restrict where ARM code may run or
 * forbid devices (arm-dbt, preview); returns its length (0: no warning).
 * Truncates to buf_len - 1 bytes. */
size_t van_img_license_warning(const char *license_id, char *buf, size_t buf_len);

/* ---- Verify and install --------------------------------------------------- */

int van_img_verify_file(const char *path, const char *sha1_hex, uint64_t size,
                        van_img_progress_fn progress, void *ctx, van_img_error *err);

/* A zip is verified against the SHA-1 of its catalog entry (or
 * expected_sha1); without one, and for an unpacked directory, the install
 * fails unless allow_unverified is set (developer tools only). */
typedef struct van_img_install_args {
    const char *source;               /* downloaded zip, or an unpacked image directory */
    const char *store_dir;
    const van_img_catalog *catalog;   /* identity, SHA-1 and size */
    const char *package_path;         /* with catalog */
    int revision;                     /* with catalog; 0: newest */
    const char *expected_sha1;        /* optional override */
    uint64_t expected_size;           /* optional override */
    const char *license_sha1;         /* SHA-1 of the accepted licence text */
    const van_img_profiles *profiles; /* support classification recorded in the manifest */
    bool replace;
    bool allow_unverified;
} van_img_install_args;

/* On success writes the installed directory to out_dir (may be NULL). The
 * length is checked before any work: VAN_IMG_ERR_SPACE means nothing was
 * done. */
int van_img_install(const van_img_install_args *args, van_img_progress_fn progress, void *ctx,
                    char *out_dir, size_t out_dir_len, van_img_error *err);

/* ---- Image store ---------------------------------------------------------- */

/* Licence acceptance, recorded in <store>/licenses.json as (id, SHA-1 of the
 * text). A licence counts as accepted only with the same text. */
int van_img_license_record(const char *store_dir, const char *license_id,
                           const char *text_sha1, van_img_error *err);
bool van_img_license_accepted(const char *store_dir, const char *license_id,
                              const char *text_sha1);

typedef struct van_img_store van_img_store;

typedef struct van_img_installed_info {
    const char *dir;             /* the installed image (prepare's installed_dir) */
    const char *package_path;
    const char *store_id;
    const char *api_level;
    const char *android;
    const char *tag;
    const char *abi;
    const char *license_id;
    const char *license_sha1;    /* the accepted text */
    const char *source_kind;     /* "zip" or "directory" */
    const char *source_sha1;
    const char *profile_id;      /* support under the profiles given to _open */
    const char *support_reason;
    int revision;
    int api_major;
    int api_minor;
    uint32_t page_size;
    int tier;                    /* 0: unsupported */
    bool preview;
    bool verified;               /* the archive matched the index's SHA-1 */
    uint64_t source_size;
} van_img_installed_info;

/* A snapshot of the installed images of store_dir, newest API first;
 * profiles (optional, borrowed for the call) classify support. The strings
 * of a van_img_installed_info stay valid until the snapshot is freed. */
van_img_store *van_img_store_open(const char *store_dir, const van_img_profiles *profiles,
                                  van_img_error *err);
void van_img_store_free(van_img_store *store);
size_t van_img_store_count(const van_img_store *store);
/* false past the end and for an image removed through this snapshot. */
bool van_img_store_image(const van_img_store *store, size_t i, van_img_installed_info *out);
/* Deletes image i from disk. */
int van_img_store_remove(van_img_store *store, size_t i, van_img_error *err);
/* Deletes the staging directories of installs that did not finish; call
 * while no install into this store runs. *removed (may be NULL) gets the
 * count. */
int van_img_store_clean_partials(const char *store_dir, size_t *removed, van_img_error *err);

/* ---- Boot inputs ---------------------------------------------------------- */

/* Writes the boot inputs of one instance (images/README.md, "Boot
 * inputs"). Support is decided with these profiles, not the ones present at
 * install time. Paths in boot.json are absolute: prepare before every launch. */
typedef struct van_img_prepare_args {
    const char *installed_dir;
    const char *out_dir;               /* the instance directory */
    const van_img_profiles *profiles;
    uint32_t ram_mib;                  /* 0: profile default */
    uint64_t userdata_mib;             /* 0: profile default */
    const char *serial;                /* NULL: the instance's own (instance.json) */
    const char *skin;                  /* "WxH"; NULL: default */
    uint32_t lcd_density;              /* 0: default */
    const char *adb_pubkey;            /* NULL: none */
    const char *avd_name;              /* NULL: instance directory name */
    const char *timezone;              /* NULL: none */
    const char *const *prop_keys;      /* androidboot.* overrides, applied last */
    const char *const *prop_values;    /* "" removes a property */
    size_t prop_count;
    bool reset_data;                   /* recreate userdata, cache, metadata */
    /* Launch options (zero: the profile's defaults). */
    const char *selinux;               /* "enforcing" or "permissive"; NULL: profile */
    bool no_boot_animation;
    uint32_t hw_timeout_multiplier;    /* > 0: debug ramdisk with ro.hw_timeout_multiplier */
    const char *const *debug_prop_keys;   /* more adb_debug.prop lines (debug ramdisk) */
    const char *const *debug_prop_values;
    size_t debug_prop_count;
    /* The host decodes video for the guest (the profile's options.host_codecs;
     * nothing for a profile without it): set it only where the host serves
     * the guest's decoders (runtime/README.md, Host video decoding). */
    bool host_codecs;
    /* The guest's Vulkan driver, and its ANGLE (OpenGL ES 3.1 on that
     * Vulkan) as the system's GLES (the profile's options.vulkan; nothing
     * for a profile without it): set it only for a renderer with Vulkan
     * (runtime/README.md, Vulkan), whose run refuses such a guest
     * otherwise. */
    bool vulkan;
} van_img_prepare_args;

/* On success writes the path of boot.json (the runtime's input; may be
 * NULL). The length is checked before any work. */
int van_img_prepare(const van_img_prepare_args *args, van_img_progress_fn progress, void *ctx,
                    char *boot_json, size_t boot_json_len, van_img_error *err);

/* ---- Snapshots of an instance's storage ----------------------------------- */

/* images/README.md, "Snapshots": the instance's writable disks and serial
 * number (userdata.img, cache.img, metadata.img, instance.json), taken while
 * its guest is stopped, as clones (APFS) in <instance>/snapshots/<id>/.
 * Create and restore refuse while the instance is in use
 * (VAN_IMG_ERR_BUSY: the lock <instance>/instance.lock is held, by the
 * runtime while a guest runs; van_img_prepare refuses then too); restore
 * refuses a snapshot of another image or revision (VAN_IMG_ERR_OTHER_IMAGE).
 * Create, restore and _check refuse while a grow of the userdata disk is
 * pending (VAN_IMG_ERR_ARGUMENT, "a storage resize is pending":
 * <instance>/userdata-grow.json exists; a start finishes the grow, or
 * van_img_userdata_grow_cancel drops it). Rename and delete work while the
 * guest runs. */

typedef struct van_img_snapshots van_img_snapshots;

typedef struct van_img_snapshot_info {
    const char *id;            /* "20261126-093012-345-1a2b" (UTC time, ms) */
    const char *name;
    const char *store_id;      /* the image's ("android-37.0_default_arm64-v8a") */
    const char *package_path;
    const char *serial;        /* the instance's serial number when taken */
    const char *creator;       /* the creator text given to _create */
    int64_t created;           /* seconds since the epoch */
    int revision;
    bool cloned;               /* every file a clone: it shares its blocks with the
                                * device's files until either is written */
    uint64_t size;             /* the files' lengths */
    uint64_t allocated;        /* the files' allocated bytes when taken (sparse files) */
    size_t file_count;
} van_img_snapshot_info;

/* The instance's snapshots, newest first (none: an empty list). The strings
 * stay valid until the list is freed. */
van_img_snapshots *van_img_snapshots_open(const char *instance_dir, van_img_error *err);
void van_img_snapshots_free(van_img_snapshots *list);
size_t van_img_snapshots_count(const van_img_snapshots *list);
bool van_img_snapshots_get(const van_img_snapshots *list, size_t i, van_img_snapshot_info *out);
/* File j of snapshot i: its name and length. */
bool van_img_snapshots_file(const van_img_snapshots *list, size_t i, size_t j, const char **name,
                            uint64_t *size);
/* Snapshot directories whose manifest cannot be read (left out of the list). */
size_t van_img_snapshots_problem_count(const van_img_snapshots *list);
const char *van_img_snapshots_problem(const van_img_snapshots *list, size_t i);

/* The size of a buffer for a snapshot's id: at most 64 characters and the
 * NUL */
#define VAN_IMG_SNAPSHOT_ID_SIZE 65

/* Takes a snapshot of the stopped instance; name NULL or "": the id;
 * creator: who takes it (the application and its version). Progress stage
 * "snapshot". Writes the new id to id_out (checked before any work:
 * VAN_IMG_SNAPSHOT_ID_SIZE bytes suffice). A full volume:
 * VAN_IMG_ERR_NO_SPACE. */
int van_img_snapshot_create(const char *instance_dir, const char *name, const char *creator,
                            van_img_progress_fn progress, void *ctx, char *id_out, size_t id_out_len,
                            van_img_error *err);
/* Replaces the instance's files with the snapshot's, atomically; progress
 * stage "restore" (a cancel leaves the instance unchanged). */
int van_img_snapshot_restore(const char *instance_dir, const char *id, van_img_progress_fn progress,
                             void *ctx, van_img_error *err);
/* The checks of _restore that need no lock, for a caller to make before it
 * stops the guest: VAN_IMG_ERR_ARGUMENT (no such snapshot, a storage resize
 * pending),
 * VAN_IMG_ERR_OTHER_IMAGE, VAN_IMG_ERR_FAILED (damaged: a file missing or
 * of another length than the manifest's). */
int van_img_snapshot_check(const char *instance_dir, const char *id, van_img_error *err);
/* A name of 1 to 200 bytes of UTF-8 without control characters. */
int van_img_snapshot_rename(const char *instance_dir, const char *id, const char *name, van_img_error *err);
int van_img_snapshot_delete(const char *instance_dir, const char *id, van_img_error *err);
/* The space the snapshot's files take now: allocated bytes, and the bytes no
 * other file shares (what deleting it frees; -1 where the system cannot
 * tell). */
int van_img_snapshot_usage(const char *instance_dir, const char *id, uint64_t *allocated,
                           int64_t *private_bytes, van_img_error *err);

/* Empty ext4 in a sparse file of size_bytes (at least 16 MiB). */
int van_img_mkext4(const char *path, uint64_t size_bytes, const char *label, van_img_error *err);

/* ---- The userdata disk ---------------------------------------------------- */

/* An instance's userdata disk grows while no run holds it (the runtime's
 * lock on userdata.img); the runtime grows the guest's filesystem at the
 * next boot and then deletes the record (userdata-grow.json) and the copy
 * of the disk from before the grow (images/README.md, "Growing the
 * userdata disk"). */
typedef struct van_img_userdata_info {
    bool exists;              /* userdata.img exists (made at the first start) */
    bool grow_pending;        /* a grow waits for the runtime */
    bool grow_failed;         /* ... and the runtime gave up after its tries */
    bool backup;              /* the copy from before the grow exists */
    bool fixed;               /* the image cannot grow it (whole-disk encryption) */
    bool no_root;             /* the image has no root access for the runtime's resize2fs
                                 (a Google Play image): it cannot grow either */
    bool grow_resized;        /* a resize2fs of the runtime started for the pending grow */
    int32_t grow_attempts;    /* the runtime's tries of the pending grow */
    int32_t grow_max_attempts;
    uint64_t size;            /* userdata.img's length */
    uint64_t allocated;       /* its allocated bytes (sparse) */
    uint64_t grow_from;       /* the size before the pending grow */
    uint64_t grow_to;         /* the size the filesystem grows to */
    uint64_t grow_fs_bytes;   /* the filesystem's size the runtime measured last; 0: not measured */
    uint64_t grow_cancel_size;/* the size van_img_userdata_grow_cancel(restore false) leaves */
    int64_t grow_requested_at;/* seconds since the epoch */
    uint64_t available;       /* the volume's free bytes */
    uint64_t max_size;        /* the largest size van_img_userdata_grow() accepts now: the
                                 allocated bytes plus the free space less the margin */
    uint64_t margin;          /* the free space a grow leaves on the volume once the guest
                                 wrote the whole disk */
    char grow_error[256];     /* the runtime's last failure (English); "" without one */
    char grow_reason[32];     /* its kind: "no_su", "no_root", "no_answer", "unsupported",
                                 "interrupted", "resize_failed"; "" without one */
} van_img_userdata_info;

int van_img_userdata_get(const char *instance_dir, van_img_userdata_info *out, van_img_error *err);

/* Go on where the file system cannot keep a copy (a clone) of the disk */
#define VAN_IMG_GROW_NO_BACKUP 1u

/* Grows userdata.img to new_size rounded up to a whole MiB (*out_size, may
 * be NULL) and records the filesystem's grow. VAN_IMG_ERR_ARGUMENT: no
 * disk yet, not larger, over 1 TiB, or the image encrypts the whole disk
 * or has no root access; VAN_IMG_ERR_BUSY: a run holds the disk, or another
 * holder has the instance's lock (a start, a prepare, a snapshot operation;
 * _grow_retry and _grow_cancel too, which like the grow first complete a
 * snapshot restore a crash interrupted);
 * VAN_IMG_ERR_NO_SPACE: the volume would keep less than the margin free
 * once the guest wrote the whole disk. */
int van_img_userdata_grow(const char *instance_dir, uint64_t new_size, uint32_t flags, uint64_t *out_size,
                          van_img_error *err);
/* The pending grow's tries start anew */
int van_img_userdata_grow_retry(const char *instance_dir, van_img_error *err);
/* Drops the pending grow: restore puts the copy from before the grow back
 * (what the guest wrote since is lost); otherwise the disk shrinks back to
 * what the filesystem can have used (grow_cancel_size) and the copy is
 * deleted */
int van_img_userdata_grow_cancel(const char *instance_dir, bool restore, van_img_error *err);

#ifdef __cplusplus
}
#endif

#endif /* VAN_IMAGES_H */
