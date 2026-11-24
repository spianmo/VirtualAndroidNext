# libslirp

The user-mode TCP/IP stack of the slirp network backend
(`runtime/src/net_slirp.*`, runtime/README.md, The slirp network).
Nothing of libslirp is in the repository: `fetch.sh` downloads the release
pinned in `source.env` (GitLab's archive of the tag, checked against its
SHA-256) into an ignored cache and extracts it once:

```sh
third_party/libslirp/fetch.sh                  # .build/third_party/libslirp/libslirp-v<version>
third_party/libslirp/fetch.sh --dest <dir>     # elsewhere (pass -DVAN_LIBSLIRP_SOURCE=<dir>/libslirp-v<version>)
third_party/libslirp/fetch.sh --check-pin
```

`runtime/CMakeLists.txt` compiles the release's sources (the list of its
`meson.build`) as `van_slirp` when `VAN_LIBSLIRP_SOURCE` names a tree
extracted for the pin (it refuses another), with the upstream warning
flags and with `assert()` kept in every build type (meson's default), for
Linux, macOS, iOS and the iOS Simulator; `van-kernel`, `van-run`,
`van-run-bridges` and `libvan_vm` (`VanVM.framework`) link it.
`app/scripts/build-core.sh --runtime` fetches it for the application's
frameworks.
Licence: BSD-3-Clause (48 files) and MIT (9 files) by their SPDX headers,
`COPYRIGHT` and `LICENSE` of the tree, unchanged (LICENSES/README.md); the
application carries them, with the notice of each MIT file, in
`Acknowledgements/libslirp/` (`app/scripts/notices.py`).

## Without GLib

libslirp is written against GLib (LGPL-2.1-or-later). It is built against
`runtime/src/slirp_glib/glib.h` instead, a shim of this project's
(GPL-2.0-or-later) that provides exactly what the pinned release names, so
nothing of GLib is linked or shipped:

| Kind | Names |
|---|---|
| types | `gchar`, `gint`, `guint`, `gboolean`, `gpointer`, `gsize`, `gssize`, the sized integers, `GStrv`, `GPid`, `GString`, `GError`, `GRand`, `GDebugKey`, `GSpawnFlags`, `GSpawnChildSetupFunc` |
| macros | `TRUE`, `FALSE`, `MIN`, `MAX`, `G_N_ELEMENTS`, `G_LIKELY`, `G_UNLIKELY`, `G_GNUC_PRINTF`, `G_STATIC_ASSERT`, `G_BYTE_ORDER`, `G_LITTLE_ENDIAN`, `G_BIG_ENDIAN`, `G_OS_UNIX`, `GLIB_SIZEOF_VOID_P`, `GLIB_CHECK_VERSION` (2.58), `G{U,}INT{16,32}_{TO,FROM}_BE`, `g_new`, `g_new0` |
| memory | `g_malloc`, `g_malloc0`, `g_malloc_n`, `g_malloc0_n`, `g_realloc`, `g_free` (abort when out of memory; a 0-byte request is NULL) |
| strings | `g_strdup`, `g_strerror`, `g_snprintf`, `g_vsnprintf`, `g_str_has_prefix`, `g_strstr_len`, `g_strlcpy`, `g_ascii_strcasecmp`, `g_strv_length`, `g_strfreev`, `g_getenv`, `g_string_new`, `g_string_append_printf`, `g_string_free`, `g_parse_debug_string` |
| random | `g_rand_new`, `g_rand_free`, `g_rand_int_range` (not cryptographic: TCP/UDP source ports, IPv6 RA intervals) |
| messages | `g_debug`, `g_info`, `g_message`, `g_warning`, `g_critical`, `g_error` (aborts), `g_assert`, `g_assert_not_reached`, `g_return_if_fail`, `g_return_val_if_fail`, `g_warn_if_fail`, `g_warn_if_reached`; all to `van_slirp_glib_set_log()`'s function |
| always fail | `g_shell_parse_argv`, `g_spawn_async_with_fds`, `g_error_free`: libslirp's `-exec` forwards (`slirp_add_exec`), which the backend never sets up, cannot start a process |

A new release is pinned only after its GLib names are checked against this
list (`nm -u` of `libvan_slirp.a`: every `g_` symbol resolves to the shim).
