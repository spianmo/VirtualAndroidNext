/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The few parts of GLib's API that libslirp (third_party/libslirp) uses,
 * so that it builds without GLib. Written for this project; only what the
 * pinned libslirp names (third_party/libslirp/README.md lists it), with
 * GLib's semantics where libslirp depends on them: allocation aborts on
 * failure, g_malloc(0) is NULL, g_assert() is never compiled out,
 * g_error() aborts, g_return_*_if_fail() log a critical message. Messages
 * go to van_slirp_glib_set_log()'s function (stderr without one).
 * Processes are never spawned: g_shell_parse_argv() and
 * g_spawn_async_with_fds() fail, so libslirp's exec forwards (unused here)
 * fail cleanly.
 */
#ifndef VAN_SLIRP_GLIB_H
#define VAN_SLIRP_GLIB_H

#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "van_slirp_glib.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- types ---- */
typedef char gchar;
typedef unsigned char guchar;
typedef int gint;
typedef unsigned int guint;
typedef int gboolean;
typedef void *gpointer;
typedef const void *gconstpointer;
typedef size_t gsize;
typedef ssize_t gssize;
typedef int8_t gint8;
typedef uint8_t guint8;
typedef int16_t gint16;
typedef uint16_t guint16;
typedef int32_t gint32;
typedef uint32_t guint32;
typedef int64_t gint64;
typedef uint64_t guint64;
typedef long glong;
typedef unsigned long gulong;
typedef uint32_t GQuark;
typedef gchar **GStrv;
typedef int GPid;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

/* ---- compiler and platform ---- */
#define GLIB_MAJOR_VERSION 2
#define GLIB_MINOR_VERSION 58
#define GLIB_MICRO_VERSION 0
#define GLIB_CHECK_VERSION(major, minor, micro)                                                   \
    (GLIB_MAJOR_VERSION > (major) || (GLIB_MAJOR_VERSION == (major) && GLIB_MINOR_VERSION > (minor)) || \
     (GLIB_MAJOR_VERSION == (major) && GLIB_MINOR_VERSION == (minor) && GLIB_MICRO_VERSION >= (micro)))

#if UINTPTR_MAX == 0xffffffffffffffffu
#define GLIB_SIZEOF_VOID_P 8
#else
#define GLIB_SIZEOF_VOID_P 4
#endif

#define G_LITTLE_ENDIAN 1234
#define G_BIG_ENDIAN 4321
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define G_BYTE_ORDER G_BIG_ENDIAN
#else
#define G_BYTE_ORDER G_LITTLE_ENDIAN
#endif

#define G_OS_UNIX 1

#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#endif

#if G_BYTE_ORDER == G_LITTLE_ENDIAN
#define GUINT16_TO_BE(val) ((guint16)__builtin_bswap16((guint16)(val)))
#define GUINT32_TO_BE(val) ((guint32)__builtin_bswap32((guint32)(val)))
#else
#define GUINT16_TO_BE(val) ((guint16)(val))
#define GUINT32_TO_BE(val) ((guint32)(val))
#endif
#define GUINT16_FROM_BE(val) GUINT16_TO_BE(val)
#define GUINT32_FROM_BE(val) GUINT32_TO_BE(val)
#define GINT16_TO_BE(val) ((gint16)GUINT16_TO_BE((guint16)(val)))
#define GINT32_TO_BE(val) ((gint32)GUINT32_TO_BE((guint32)(val)))
#define GINT16_FROM_BE(val) GINT16_TO_BE(val)
#define GINT32_FROM_BE(val) GINT32_TO_BE(val)

#define G_LIKELY(expr) (__builtin_expect(!!(expr), 1))
#define G_UNLIKELY(expr) (__builtin_expect(!!(expr), 0))
#define G_GNUC_PRINTF(format_idx, arg_idx) __attribute__((__format__(__printf__, format_idx, arg_idx)))
#define G_STATIC_ASSERT(expr) _Static_assert(expr, #expr)
#define G_N_ELEMENTS(arr) (sizeof(arr) / sizeof((arr)[0]))
#ifndef G_LOG_DOMAIN
#define G_LOG_DOMAIN NULL
#endif

/* ---- memory ---- */
gpointer g_malloc(gsize n_bytes);
gpointer g_malloc0(gsize n_bytes);
gpointer g_realloc(gpointer mem, gsize n_bytes);
gpointer g_malloc_n(gsize n_structs, gsize struct_size);
gpointer g_malloc0_n(gsize n_structs, gsize struct_size);
void g_free(gpointer mem);
#define g_new(struct_type, n_structs) ((struct_type *)g_malloc_n((n_structs), sizeof(struct_type)))
#define g_new0(struct_type, n_structs) ((struct_type *)g_malloc0_n((n_structs), sizeof(struct_type)))

/* ---- strings ---- */
gchar *g_strdup(const gchar *str);
const gchar *g_strerror(gint errnum);
gint g_snprintf(gchar *string, gulong n, const gchar *format, ...) G_GNUC_PRINTF(3, 4);
gint g_vsnprintf(gchar *string, gulong n, const gchar *format, va_list args) G_GNUC_PRINTF(3, 0);
gboolean g_str_has_prefix(const gchar *str, const gchar *prefix);
gchar *g_strstr_len(const gchar *haystack, gssize haystack_len, const gchar *needle);
gsize g_strlcpy(gchar *dest, const gchar *src, gsize dest_size);
gint g_ascii_strcasecmp(const gchar *s1, const gchar *s2);
guint g_strv_length(gchar **str_array);
void g_strfreev(gchar **str_array);
const gchar *g_getenv(const gchar *variable);

typedef struct {
    gchar *str;
    gsize len;
    gsize allocated_len;
} GString;
GString *g_string_new(const gchar *init);
void g_string_append_printf(GString *string, const gchar *format, ...) G_GNUC_PRINTF(2, 3);
/* free_segment FALSE: returns the characters (the caller frees them) */
gchar *g_string_free(GString *string, gboolean free_segment);

typedef struct {
    const gchar *key;
    guint value;
} GDebugKey;
guint g_parse_debug_string(const gchar *string, const GDebugKey *keys, guint nkeys);

/* ---- random numbers (not for cryptography) ---- */
typedef struct GRand GRand;
GRand *g_rand_new(void);
void g_rand_free(GRand *rand_);
/* uniform in [begin, end) */
gint32 g_rand_int_range(GRand *rand_, gint32 begin, gint32 end);

/* ---- errors, shell and spawning (always fail) ---- */
typedef struct {
    GQuark domain;
    gint code;
    gchar *message;
} GError;
void g_error_free(GError *error);
gboolean g_shell_parse_argv(const gchar *command_line, gint *argcp, gchar ***argvp, GError **error);
typedef enum { G_SPAWN_DEFAULT = 0, G_SPAWN_SEARCH_PATH = 1 << 2 } GSpawnFlags;
typedef void (*GSpawnChildSetupFunc)(gpointer user_data);
gboolean g_spawn_async_with_fds(const gchar *working_directory, gchar **argv, gchar **envp, GSpawnFlags flags,
                                GSpawnChildSetupFunc child_setup, gpointer user_data, GPid *child_pid,
                                gint stdin_fd, gint stdout_fd, gint stderr_fd, GError **error);

/* ---- messages ---- */
void van_slirp_glib_log(int level, const char *domain, const char *format, ...) G_GNUC_PRINTF(3, 4);
_Noreturn void van_slirp_glib_abort(const char *domain, const char *file, int line, const char *what);

#define g_debug(...) van_slirp_glib_log(VAN_SLIRP_GLIB_DEBUG, G_LOG_DOMAIN, __VA_ARGS__)
#define g_info(...) van_slirp_glib_log(VAN_SLIRP_GLIB_INFO, G_LOG_DOMAIN, __VA_ARGS__)
#define g_message(...) van_slirp_glib_log(VAN_SLIRP_GLIB_INFO, G_LOG_DOMAIN, __VA_ARGS__)
#define g_warning(...) van_slirp_glib_log(VAN_SLIRP_GLIB_WARNING, G_LOG_DOMAIN, __VA_ARGS__)
#define g_critical(...) van_slirp_glib_log(VAN_SLIRP_GLIB_CRITICAL, G_LOG_DOMAIN, __VA_ARGS__)
#define g_error(...)                                                        \
    do {                                                                    \
        van_slirp_glib_log(VAN_SLIRP_GLIB_ERROR, G_LOG_DOMAIN, __VA_ARGS__); \
        van_slirp_glib_abort(G_LOG_DOMAIN, __FILE__, __LINE__, "g_error"); \
    } while (0)

#define g_assert(expr)                                                                  \
    do {                                                                                \
        if (G_UNLIKELY(!(expr))) van_slirp_glib_abort(G_LOG_DOMAIN, __FILE__, __LINE__, #expr); \
    } while (0)
#define g_assert_not_reached() van_slirp_glib_abort(G_LOG_DOMAIN, __FILE__, __LINE__, "code should not be reached")

#define g_return_if_fail(expr)                                                                        \
    do {                                                                                              \
        if (G_UNLIKELY(!(expr))) {                                                                    \
            van_slirp_glib_log(VAN_SLIRP_GLIB_CRITICAL, G_LOG_DOMAIN, "%s: assertion '%s' failed", __func__, #expr); \
            return;                                                                                   \
        }                                                                                             \
    } while (0)
#define g_return_val_if_fail(expr, val)                                                               \
    do {                                                                                              \
        if (G_UNLIKELY(!(expr))) {                                                                    \
            van_slirp_glib_log(VAN_SLIRP_GLIB_CRITICAL, G_LOG_DOMAIN, "%s: assertion '%s' failed", __func__, #expr); \
            return (val);                                                                             \
        }                                                                                             \
    } while (0)
#define g_warn_if_fail(expr)                                                                         \
    do {                                                                                             \
        if (G_UNLIKELY(!(expr)))                                                                     \
            van_slirp_glib_log(VAN_SLIRP_GLIB_WARNING, G_LOG_DOMAIN, "%s:%d: '%s' should not be false", __FILE__, \
                               __LINE__, #expr);                                                     \
    } while (0)
#define g_warn_if_reached() \
    van_slirp_glib_log(VAN_SLIRP_GLIB_WARNING, G_LOG_DOMAIN, "%s:%d: code should not be reached", __FILE__, __LINE__)

#ifdef __cplusplus
}
#endif

#endif /* VAN_SLIRP_GLIB_H */
