# Repository agent guide

This file applies to the whole repository. A nested `AGENTS.md` may add rules
for its subtree. Direct user instructions take precedence.

## Start here

VirtualAndroidNext runs stock Android emulator images on iOS: a User-Mode Linux
kernel runs natively in the process and an A64 engine runs guest userspace.
Before changing a component read [`docs/architecture.md`](docs/architecture.md),
[`docs/testing.md`](docs/testing.md), [`docs/roadmap.md`](docs/roadmap.md) and
the component's README. Inspect `git status --short` first and preserve
unrelated changes.

## Ownership and boundaries

```text
app/      iOS application (Xcode project)        -> runtime, images
runtime/  kernel loader, host bridge, vCPUs      -> engine, devices, images, pack
engine/   A64 userspace engine                   -> (platform only)
devices/  ranchu board device models             -> (platform only)
images/   catalog, profiles, installer           -> (platform only)
pack/     native-code packs: dylib, code signing -> (platform only)
gfx/      gfxstream host renderer; ANGLE/MoltenVK -> (platform only)
services/ AndroidPipe services, host media decode -> (platform only)
kernel/   pinned Linux + generated patch series  (Kbuild, built on the build server)
tools/    developer tools; tools/lint repository checks
tests/    repository-wide checks
docs/     architecture, testing, roadmap, optimization history
```

- No dependency cycles and no edges between `engine`, `devices`, `images`,
  `pack`, `gfx` and `services`.
- Each component owns its CMake targets and source lists.
- Test-only hooks live in test targets, never in production targets.

## Build and test

- CMake 3.27+ with Ninja and the checked-in presets is the only first-party
  build manifest; `CMakeUserPresets.json` is local.
- Register tests only with `van_add_test`/`van_add_python_test`
  (`cmake/VanTesting.cmake`); every test has one suite (`unit`, `tooling`,
  `integration`) and a timeout. Unit tests run a built target, never a script.
- C++20, warning-clean under `-Wall -Wextra -Werror` (`van_target_defaults`).
- Run the narrowest test first, then the workflow that owns the change:

```sh
cmake --workflow --preset check-unit
cmake --workflow --preset check-tooling
```

## Hard rules

- **x18**: no host code, assembly or generated code names x18 outside a
  comment. Darwin reserves it.
- **Clean room**: do not read or copy source code of Kernarium (or any other
  project whose licence or provenance is not cleared). Reading its
  documentation for ideas is allowed. QEMU, AOSP and Linux code may be used
  only under their licences, with their SPDX identifier kept; the user's own
  earlier project may be ported with its headers.
- **Correctness first**: a guest `SIGILL`, a wrong flag or a missed fault is a
  blocker, never something to skip or route around.
- **Every wait is bounded**: `timeout` on processes (on macOS
  `tools/dev/timeout`, which has the GNU interface), deadlines in polling
  loops. Report commands never read stdin (`</dev/null`).
- **Generated output is never edited**: change the generator.

## The build server

`tools/dev/dgx '<cmd>'` runs a command on the aarch64 Linux build server
(settings in the ignored `tools/dev/dgx.local.env`), under `timeout` and
`nice`; `tools/dev/dgx --sync '<cmd>'` first copies this checkout to
`<workdir>/src` and runs there.

- The server is shared: write only below the project's work directory, never
  stop processes you did not start, keep `-j` at or below 16.
- `<workdir>/src` is a mirror that `--sync` overwrites: edit locally, never
  there. A second checkout (a git worktree) sets `VAN_DGX_SRC=<name>` so it
  mirrors into its own directory. Put large trees (kernel builds, images) in
  sibling directories of `src`.
- The mirror holds what git tracks or would track (untracked, not ignored)
  and `.git`; never what git ignores (build trees, caches, `*.local.*`
  settings; a path whose name holds a line break goes, with a warning), a
  `.claude/` directory or a nested git repository or worktree, which a
  sync also removes from the mirror with everything in them. Of a nested
  repository that holds a tracked file only its `.git` stays out; a
  `.claude/` that holds one is copied like any directory. The mirror's
  own `.build/`, `.local/`, `images/cache/` and caches stay.
- Docker Hub is not reachable from the server; fetch packages with
  `apt-get download` into the work directory.

## Privacy

The repository may become public. Tracked files and commit messages never
contain account names, home or volume paths, host names, private addresses,
device identifiers, Team IDs or signing identities; use placeholders such as
`/Users/<user>`. Site values come from ignored `*.local.*` files with a tracked
`.example`. `repository-environment-portability` enforces this with generic
rules plus a private denylist outside the repository.

## Documentation

- Documents state the current contract of what they own; rationale gets at
  most one clause. Investigation notes, logs and handoffs stay out of tracked
  files (`.local/` is ignored and holds research notes).
- Performance attempts, kept or rejected, go only to
  [`docs/optimization-history.md`](docs/optimization-history.md): hypothesis,
  disposition, lesson.
- Update the owning document in the same change as the behaviour.

## Commits

- Commit with the configured Git identity; no custom author or committer.
- A finished change ends in a green, bisectable local commit. Do not amend,
  rebase or push unless the user asks.
- Keep moves, behaviour changes and performance changes in separate commits
  when practical. Never commit build trees, images, logs or caches.
