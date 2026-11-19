# Licensing

The project is licensed under GPL-2.0-or-later (root [`LICENSE`](../LICENSE) is
the GPL-2.0 text), except where a file's SPDX header says otherwise.

| Location | Identifier |
| --- | --- |
| everything by default | `GPL-2.0-or-later` |
| `kernel/` patches and files derived from Linux | `GPL-2.0-only` |
| code derived from GPL-2.0-only originals (Android emulator goldfish devices) | `GPL-2.0-only` |
| `third_party/` | the upstream project's own licence, unchanged |

Every first-party source file starts with an `SPDX-License-Identifier` line;
`repository-license-headers` checks it.

Guest system images are not part of the project. They are downloaded by the
user under Google's Android SDK licence terms, which the application shows
before each download, and are never redistributed.
