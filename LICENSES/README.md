# Licensing

The project is licensed under GPL-2.0-or-later (root [`LICENSE`](../LICENSE) is
the GPL-2.0 text), except where a file's SPDX header says otherwise.

| Location | Identifier |
| --- | --- |
| everything by default | `GPL-2.0-or-later` |
| `kernel/` patches and files derived from Linux | `GPL-2.0-only` |
| code derived from GPL-2.0-only originals (Android emulator goldfish devices) | `GPL-2.0-only` |
| `third_party/` | the upstream project's own licence, unchanged; the fetch scripts and pins there are ours, with their own SPDX header |
| libslirp (fetched at build time by `third_party/libslirp/fetch.sh`, not in the repository; compiled into `van_slirp` for the slirp network, linked into `VanVM.framework`; its notices in the application's `Acknowledgements/libslirp/`) | `BSD-3-Clause` and `MIT`, by its files' SPDX headers |
| `runtime/src/slirp_glib/` (the GLib shim libslirp builds against; no GLib code) | `GPL-2.0-or-later` |
| `devices/src/virtio/wifi_hwsim.cpp` (its access point's logic ported from the earlier VirtualAndroid project's QEMU device `va_wifi.c`, the same author's) | `GPL-2.0-or-later`, as the original |

Every first-party source file starts with an `SPDX-License-Identifier` line;
`repository-license-headers` checks it.

Guest system images are not part of the project. They are downloaded by the
user under Google's Android SDK licence terms, which the application shows
before each download, and are never redistributed.
