/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The GLib shim for libslirp (glib.h). */
#include "glib.h"

#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <strings.h>
#include <unistd.h>

static _Atomic(van_slirp_glib_log_fn) log_fn;

void van_slirp_glib_set_log(van_slirp_glib_log_fn fn) { atomic_store(&log_fn, fn); }

static void emit(int level, const char *domain, const char *message)
{
    van_slirp_glib_log_fn fn = atomic_load(&log_fn);
    if (fn) {
        fn(level, domain, message);
        return;
    }
    if (level == VAN_SLIRP_GLIB_DEBUG) return;
    static const char *const names[] = {"debug", "info", "warning", "critical", "error"};
    fprintf(stderr, "%s: %s: %s\n", domain ? domain : "slirp", names[level < 0 || level > 4 ? 2 : level], message);
}

void van_slirp_glib_log(int level, const char *domain, const char *format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (n < 0) return;
    /* one line: libslirp's messages may end in a newline */
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    emit(level, domain, line);
}

_Noreturn void van_slirp_glib_abort(const char *domain, const char *file, int line, const char *what)
{
    char message[512];
    snprintf(message, sizeof(message), "%s:%d: %s", file, line, what);
    emit(VAN_SLIRP_GLIB_ERROR, domain, message);
    abort();
}

/* ---- memory ---- */

static _Noreturn void out_of_memory(gsize n)
{
    char message[96];
    snprintf(message, sizeof(message), "failed to allocate %zu bytes", (size_t)n);
    emit(VAN_SLIRP_GLIB_ERROR, "Slirp", message);
    abort();
}

gpointer g_malloc(gsize n_bytes)
{
    if (n_bytes == 0) return NULL;
    void *p = malloc(n_bytes);
    if (!p) out_of_memory(n_bytes);
    return p;
}

gpointer g_malloc0(gsize n_bytes)
{
    if (n_bytes == 0) return NULL;
    void *p = calloc(1, n_bytes);
    if (!p) out_of_memory(n_bytes);
    return p;
}

gpointer g_realloc(gpointer mem, gsize n_bytes)
{
    if (n_bytes == 0) {
        free(mem);
        return NULL;
    }
    void *p = realloc(mem, n_bytes);
    if (!p) out_of_memory(n_bytes);
    return p;
}

static gsize checked_product(gsize a, gsize b)
{
    gsize n;
    if (__builtin_mul_overflow(a, b, &n)) out_of_memory(SIZE_MAX);
    return n;
}

gpointer g_malloc_n(gsize n_structs, gsize struct_size) { return g_malloc(checked_product(n_structs, struct_size)); }

gpointer g_malloc0_n(gsize n_structs, gsize struct_size)
{
    return g_malloc0(checked_product(n_structs, struct_size));
}

void g_free(gpointer mem) { free(mem); }

/* ---- strings ---- */

gchar *g_strdup(const gchar *str)
{
    if (!str) return NULL;
    const size_t n = strlen(str) + 1;
    gchar *copy = g_malloc(n);
    memcpy(copy, str, n);
    return copy;
}

const gchar *g_strerror(gint errnum) { return strerror(errnum); }

gint g_vsnprintf(gchar *string, gulong n, const gchar *format, va_list args)
{
    return vsnprintf(string, n, format, args);
}

gint g_snprintf(gchar *string, gulong n, const gchar *format, ...)
{
    va_list args;
    va_start(args, format);
    const gint r = vsnprintf(string, n, format, args);
    va_end(args);
    return r;
}

gboolean g_str_has_prefix(const gchar *str, const gchar *prefix)
{
    return strncmp(str, prefix, strlen(prefix)) == 0;
}

gchar *g_strstr_len(const gchar *haystack, gssize haystack_len, const gchar *needle)
{
    if (haystack_len < 0) return strstr(haystack, needle);
    const size_t needle_len = strlen(needle);
    if (needle_len == 0) return (gchar *)haystack;
    const size_t len = (size_t)haystack_len;
    if (len < needle_len) return NULL;
    for (size_t i = 0; i + needle_len <= len; i++) {
        if (haystack[i] == '\0') return NULL;
        if (memcmp(haystack + i, needle, needle_len) == 0) return (gchar *)(haystack + i);
    }
    return NULL;
}

gsize g_strlcpy(gchar *dest, const gchar *src, gsize dest_size)
{
    const size_t len = strlen(src);
    if (dest_size > 0) {
        const size_t n = len < dest_size - 1 ? len : dest_size - 1;
        memcpy(dest, src, n);
        dest[n] = '\0';
    }
    return len;
}

gint g_ascii_strcasecmp(const gchar *s1, const gchar *s2)
{
    for (;; s1++, s2++) {
        int c1 = (unsigned char)*s1, c2 = (unsigned char)*s2;
        if (c1 >= 'A' && c1 <= 'Z') c1 += 'a' - 'A';
        if (c2 >= 'A' && c2 <= 'Z') c2 += 'a' - 'A';
        if (c1 != c2 || c1 == 0) return c1 - c2;
    }
}

guint g_strv_length(gchar **str_array)
{
    guint n = 0;
    while (str_array && str_array[n]) n++;
    return n;
}

void g_strfreev(gchar **str_array)
{
    if (!str_array) return;
    for (gchar **p = str_array; *p; p++) free(*p);
    free(str_array);
}

const gchar *g_getenv(const gchar *variable) { return getenv(variable); }

GString *g_string_new(const gchar *init)
{
    GString *s = g_malloc(sizeof(GString));
    const size_t len = init ? strlen(init) : 0;
    s->allocated_len = len + 64;
    s->str = g_malloc(s->allocated_len);
    if (len) memcpy(s->str, init, len);
    s->str[len] = '\0';
    s->len = len;
    return s;
}

void g_string_append_printf(GString *string, const gchar *format, ...)
{
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int n = vsnprintf(string->str + string->len, string->allocated_len - string->len, format, args);
    va_end(args);
    if (n < 0) {
        va_end(again);
        return;
    }
    if ((size_t)n >= string->allocated_len - string->len) {
        string->allocated_len = checked_product(2, string->len + (size_t)n + 1);
        string->str = g_realloc(string->str, string->allocated_len);
        vsnprintf(string->str + string->len, string->allocated_len - string->len, format, again);
    }
    va_end(again);
    string->len += (size_t)n;
}

gchar *g_string_free(GString *string, gboolean free_segment)
{
    gchar *str = string->str;
    free(string);
    if (free_segment) {
        free(str);
        return NULL;
    }
    return str;
}

/* GLib's rules: keys separated by ':', ';', ',', ' ' or tabs, compared
 * without case; "all" sets every key's bits, "help" none. */
guint g_parse_debug_string(const gchar *string, const GDebugKey *keys, guint nkeys)
{
    if (!string) return 0;
    guint result = 0;
    const char *p = string;
    while (*p) {
        const size_t len = strcspn(p, ":;, \t");
        if (len == 3 && strncasecmp(p, "all", 3) == 0) {
            for (guint i = 0; i < nkeys; i++) result |= keys[i].value;
        } else {
            for (guint i = 0; i < nkeys; i++)
                if (strlen(keys[i].key) == len && strncasecmp(p, keys[i].key, len) == 0) result |= keys[i].value;
        }
        p += len;
        if (*p) p++;
    }
    return result;
}

/* ---- random numbers: splitmix64 seeded from the system's entropy ---- */

struct GRand {
    uint64_t state;
};

GRand *g_rand_new(void)
{
    GRand *r = g_malloc(sizeof(GRand));
    uint64_t seed = 0;
#if defined(__APPLE__)
    arc4random_buf(&seed, sizeof(seed));
#else
    if (getentropy(&seed, sizeof(seed)) != 0) seed = (uint64_t)(uintptr_t)r ^ (uint64_t)getpid() << 32;
#endif
    r->state = seed;
    return r;
}

void g_rand_free(GRand *rand_) { free(rand_); }

static uint64_t next64(GRand *r)
{
    uint64_t z = (r->state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

gint32 g_rand_int_range(GRand *rand_, gint32 begin, gint32 end)
{
    if (end <= begin) return begin;
    const uint64_t span = (uint64_t)((int64_t)end - (int64_t)begin);
    return (gint32)((int64_t)begin + (int64_t)(next64(rand_) % span));
}

/* ---- errors, shell and spawning ---- */

void g_error_free(GError *error)
{
    if (!error) return;
    free(error->message);
    free(error);
}

static void set_error(GError **error, const char *message)
{
    if (!error) return;
    GError *e = g_malloc0(sizeof(GError));
    e->message = g_strdup(message);
    *error = e;
}

gboolean g_shell_parse_argv(const gchar *command_line, gint *argcp, gchar ***argvp, GError **error)
{
    (void)command_line;
    if (argcp) *argcp = 0;
    if (argvp) *argvp = NULL;
    set_error(error, "running commands is not supported in this build");
    return FALSE;
}

gboolean g_spawn_async_with_fds(const gchar *working_directory, gchar **argv, gchar **envp, GSpawnFlags flags,
                                GSpawnChildSetupFunc child_setup, gpointer user_data, GPid *child_pid,
                                gint stdin_fd, gint stdout_fd, gint stderr_fd, GError **error)
{
    (void)working_directory;
    (void)argv;
    (void)envp;
    (void)flags;
    (void)child_setup;
    (void)user_data;
    (void)stdin_fd;
    (void)stdout_fd;
    (void)stderr_fd;
    if (child_pid) *child_pid = 0;
    set_error(error, "spawning processes is not supported in this build");
    return FALSE;
}
