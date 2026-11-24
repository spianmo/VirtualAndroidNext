# Licensing

The project is licensed under GPL-2.0-or-later (root [`LICENSE`](../LICENSE) is
the GPL-2.0 text), except where a file's SPDX header says otherwise.

| Location | Identifier |
| --- | --- |
| everything by default | `GPL-2.0-or-later` |
| `kernel/` patches and files derived from Linux | `GPL-2.0-only` |
| code derived from GPL-2.0-only originals (Android emulator goldfish devices) | `GPL-2.0-only` |
| `third_party/` | the upstream project's own licence, unchanged; the fetch scripts and pins there are ours, with their own SPDX header |
| libslirp (fetched at build time by `third_party/libslirp/fetch.sh`, not in the repository; compiled into `van_slirp` for the slirp network) | `BSD-3-Clause` and `MIT`, by its files' SPDX headers |
| `runtime/src/slirp_glib/` (the GLib shim libslirp builds against; no GLib code) | `GPL-2.0-or-later` |
| `app/VirtualAndroidNext/Bridges/`: the host bridges ported from the user's earlier VirtualAndroid app (`HostBridges`, `CameraBridge`, `MotionBridge`, `LocationBridge`, `BatteryBridge`, `AudioBridge`, `HapticsBridge`; Copyright 2026 The VirtualAndroid Authors, each file naming its original and what changed); the text: [`Apache-2.0.txt`](Apache-2.0.txt). The directory's other files are new and `GPL-2.0-or-later` | `Apache-2.0`, kept as the user decided (not relicensed) |

Every first-party source file starts with an `SPDX-License-Identifier` line;
`repository-license-headers` checks it.

Guest system images are not part of the project. They are downloaded by the
user under Google's Android SDK licence terms, which the application shows
before each download, and are never redistributed.
