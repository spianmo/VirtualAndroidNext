/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Where the GLib shim (glib.h beside this file) sends libslirp's messages.
 * Shared by the shim and its embedder (src/net_slirp.cpp).
 */
#ifndef VAN_SLIRP_GLIB_LOG_H
#define VAN_SLIRP_GLIB_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    VAN_SLIRP_GLIB_DEBUG = 0,
    VAN_SLIRP_GLIB_INFO = 1,
    VAN_SLIRP_GLIB_WARNING = 2,
    VAN_SLIRP_GLIB_CRITICAL = 3,
    VAN_SLIRP_GLIB_ERROR = 4, /* the process aborts after it */
};

/* fn gets every message (one line, no newline) from any thread; null:
 * stderr, debug messages dropped. Process-wide; set it before the first
 * libslirp call. */
typedef void (*van_slirp_glib_log_fn)(int level, const char *domain, const char *message);
void van_slirp_glib_set_log(van_slirp_glib_log_fn fn);

#ifdef __cplusplus
}
#endif

#endif /* VAN_SLIRP_GLIB_LOG_H */
