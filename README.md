# VirtualAndroidNext

Stock Android emulator system images, any API level (default Android 17),
running inside an iOS application. The Linux kernel runs as native code through
User-Mode Linux; only Android's userspace is emulated, by an A64 threaded
interpreter with a software MMU.

Status: early development. See [`docs/roadmap.md`](docs/roadmap.md).

- Architecture: [`docs/architecture.md`](docs/architecture.md)
- Building and testing: [`docs/testing.md`](docs/testing.md)
- Agent guide: [`AGENTS.md`](AGENTS.md)

Guest images are downloaded by the user from Google's Android SDK repository
under its licence terms; the project does not distribute them.

License: GPL-2.0-or-later, except where a file's SPDX header says otherwise
([`LICENSES/`](LICENSES/README.md)).
