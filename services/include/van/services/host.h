/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The host side of the pipe services: what the embedder (the runtime, and
 * through it the iOS app) provides and pushes. Plain C, so the app's Swift
 * code can implement it. After the previous VirtualAndroid project's
 * host/include/va_host.h, reduced to what the pipe services need (battery,
 * input and audio are devices, not pipe services).
 *
 * Callbacks:
 *  - Every callback may be NULL; a NULL callback means "not available" and
 *    the services answer the guest as the stock emulator does without that
 *    hardware (no cameras, no location, the default sensor set, ...).
 *  - They run with the pipe lock held, on the thread that drove the pipe
 *    (a vCPU, the vsock executor) or on the services' scheduler thread. They
 *    must not block and must not wait for another thread that calls into the
 *    services; hop to your own queue. Calling the van_services_* functions
 *    below from inside a callback is allowed (the pipe lock is re-entrant).
 *
 * Pushes (van_services_*): thread-safe, any thread, never block on the
 * guest. A VanServices handle comes from the runtime
 * (van::services::Services::handle()) and is valid while it lives.
 *
 * Units follow Android: m/s^2, rad/s, uT, degrees, Celsius, cm, lux, hPa, %.
 */
#ifndef VAN_SERVICES_HOST_H
#define VAN_SERVICES_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_SERVICES_HOST_ABI_VERSION 1

/*
 * qemud:sensors ids: bit i of the "list-sensors" mask is sensor i (the
 * Android emulator's SENSORS_LIST order, the guest's kQemuSensorName[]).
 */
typedef enum VanSensor {
    VAN_SENSOR_ACCELERATION = 0,              /* x y z */
    VAN_SENSOR_GYROSCOPE = 1,                 /* x y z */
    VAN_SENSOR_MAGNETIC_FIELD = 2,            /* x y z */
    VAN_SENSOR_ORIENTATION = 3,               /* azimuth pitch roll */
    VAN_SENSOR_TEMPERATURE = 4,
    VAN_SENSOR_PROXIMITY = 5,
    VAN_SENSOR_LIGHT = 6,
    VAN_SENSOR_PRESSURE = 7,
    VAN_SENSOR_HUMIDITY = 8,
    VAN_SENSOR_MAGNETIC_FIELD_UNCALIBRATED = 9,
    VAN_SENSOR_GYROSCOPE_UNCALIBRATED = 10,
    VAN_SENSOR_HINGE_ANGLE0 = 11,
    VAN_SENSOR_HINGE_ANGLE1 = 12,
    VAN_SENSOR_HINGE_ANGLE2 = 13,
    VAN_SENSOR_HEART_RATE = 14,
    VAN_SENSOR_RGBC_LIGHT = 15,               /* r g b c */
    VAN_SENSOR_WRIST_TILT = 16,
    VAN_SENSOR_ACCELERATION_UNCALIBRATED = 17,
    VAN_SENSOR_HEADING = 18,                  /* degrees */
    VAN_SENSOR_LOW_LATENCY_OFFBODY_DETECT = 19,
    VAN_SENSOR_COUNT = 20
} VanSensor;

/* Guest milestones the services see. */
typedef enum VanGuestEvent {
    /* qemu-props read the boot properties: a (re)boot is under way. */
    VAN_GUEST_EVENT_BOOT_PROPERTIES = 1,
    /* qemu-props' QemuMiscPipe heartbeat (every 5 s, every 30 s after boot). */
    VAN_GUEST_EVENT_HEARTBEAT = 2,
    /* qemu-props-bootcomplete: dev.bootcomplete=1 (once per boot). */
    VAN_GUEST_EVENT_BOOT_COMPLETED = 3,
    /*
     * The guest's clipboard monitor connected (API 37: the system server's
     * EmulatorClipboardMonitor, at each start of the guest's framework, and
     * again after a failed read).
     */
    VAN_GUEST_EVENT_CLIPBOARD_CONNECTED = 4
} VanGuestEvent;

typedef struct VanLocation {
    double latitude_deg;
    double longitude_deg;
    double altitude_m;              /* NaN: 0 */
    double speed_mps;               /* NaN or < 0: 0 */
    double bearing_deg;             /* NaN or < 0: 0 */
    double horizontal_accuracy_m;   /* NaN or <= 0: HDOP 1 */
} VanLocation;

typedef enum VanCameraFacing {
    VAN_CAMERA_BACK = 0,
    VAN_CAMERA_FRONT = 1
} VanCameraFacing;

typedef struct VanCameraSize {
    int width;
    int height;
} VanCameraSize;

typedef struct VanCameraInfo {
    int facing;                     /* a VanCameraFacing */
    int orientation_deg;            /* 0, 90, 180, 270; anything else: 90 */
    VanCameraSize sizes[16];        /* ends at the first 0x0 entry */
} VanCameraInfo;

/* Adds or replaces one boot property (see boot_properties below). */
typedef void (*VanBootPropertyFn)(void *ctx, const char *name, const char *value);

typedef struct VanServicesHost {
    uint32_t abi_version;           /* VAN_SERVICES_HOST_ABI_VERSION */
    void *opaque;                   /* first argument of every callback */

    void (*guest_event)(void *opaque, VanGuestEvent event);

    /*
     * qemud:boot-properties: called on every "list" request after the
     * configured properties are collected; add(ctx, name, value) adds or
     * replaces one (value NULL removes it). Invalid pairs are dropped.
     */
    void (*boot_properties)(void *opaque, VanBootPropertyFn add, void *ctx);

    /* qemud:sensors. Bits of VanSensor the host has; NULL: the default set. */
    uint32_t (*sensor_available_mask)(void *opaque);
    /*
     * The guest started or stopped a sensor (the union of its clients);
     * period_ms is the fastest period asked for. Push values with
     * van_services_sensor_event().
     */
    void (*sensor_set_enabled)(void *opaque, VanSensor sensor, bool enabled, uint32_t period_ms);

    /* qemud:gps: start or stop pushing van_services_location_update(). */
    void (*location_set_enabled)(void *opaque, bool enabled);

    /* clipboard: the guest copied text (UTF-8, not NUL-terminated). */
    void (*clipboard_from_guest)(void *opaque, const char *utf8, size_t len);

    /* qemud:camera. camera_count returns 0 to show the guest no camera. */
    int (*camera_count)(void *opaque);
    bool (*camera_info)(void *opaque, int index, VanCameraInfo *out);
    bool (*camera_start)(void *opaque, int index, int width, int height);
    void (*camera_stop)(void *opaque, int index);
    /* The latest frame as NV21, full range (JFIF; AVFoundation's 420f with
     * U and V swapped), width * height * 3 / 2 bytes. */
    bool (*camera_read_frame)(void *opaque, int index, uint8_t *nv21, size_t len,
                              int64_t *timestamp_ns);
    /*
     * Camera protocol 1 (androidboot.qemu.camera_protocol_ver=1, API 30+):
     * the guest names an offset into the goldfish_address_space area (from
     * the driver's PHYS_START, the area base) and the frame goes there:
     * copy len bytes to the host memory backing that range. The offset is
     * the guest's: the services only check that [offset, offset + len) lies
     * inside the area (Config::address_space_size) and len is at most
     * 1280 * 1280 * 4; the callback must check that host memory backs the
     * whole range (one allocated block) and otherwise return false without
     * writing. Without this callback, protocol 1 lists no camera.
     */
    bool (*address_space_write)(void *opaque, uint64_t offset, const void *data, size_t len);

    /* multidisplay: the guest bound display_id to a host color buffer. */
    void (*multidisplay_bind)(void *opaque, uint32_t display_id, uint32_t color_buffer);

    /* qemud:hw-control (lights HAL of older images): light = "lcd_backlight", ... */
    void (*lights_set_brightness)(void *opaque, const char *light, unsigned value);

    /* QemuMiscPipe "get_random=<n>"; NULL: the OS entropy source. */
    void (*random_bytes)(void *opaque, void *buf, size_t len);
} VanServicesHost;

typedef struct VanServices VanServices;

/*
 * A sensor sample: sensor is a VanSensor (an int, so that a C or Swift caller
 * may pass any value; others are ignored), count values (the sensor's own
 * number at most). Setting a calibrated sensor also sets its uncalibrated
 * twin (acceleration, gyroscope, magnetic field). The guest sees the latest
 * values at its next report period.
 */
void van_services_sensor_event(VanServices *services, int sensor, const float *values, int count);
/* A location fix for qemud:gps (repeated once a second until the next). */
void van_services_location_update(VanServices *services, const VanLocation *location);
/* The host clipboard changed (UTF-8; NULL or len 0: empty). */
void van_services_clipboard_from_host(VanServices *services, const char *utf8, size_t len);
/* finger_id > 0 touches the fingerprint sensor, 0 lifts the finger. */
void van_services_fingerprint_touch(VanServices *services, int finger_id);
/* Adds, replaces (value != NULL) or removes a boot property; 0 or -1. */
int van_services_boot_property_set(VanServices *services, const char *name, const char *value);
/*
 * multidisplay: secondary display id 1..10 (width 0 removes it); the guest's
 * MultiDisplayProvider creates a virtual display for it. 0 or -1.
 */
int van_services_display_set(VanServices *services, uint32_t id, uint32_t width, uint32_t height,
                             uint32_t dpi, uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif /* VAN_SERVICES_HOST_H */
