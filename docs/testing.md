# Testing

CTest is the registry; `cmake/VanTesting.cmake` is the only way to register a
test. Every test has exactly one suite and a timeout.

| Suite | What it covers | Default timeout |
|---|---|---|
| `unit` | first-party code in-process, a built target | 120 s |
| `tooling` | scripts, generators, repository checks | 300 s |
| `integration` | whole components, real images, the build server | 1800 s |

The `perf` label marks benchmarks; they are never correctness gates and their
conclusions go to [`optimization-history.md`](optimization-history.md).

## Workflows

```sh
cmake --workflow --preset check-unit        # host build, unit suite
cmake --workflow --preset check-tooling     # repository checks, generators
cmake --workflow --preset check-integration # needs the inputs it names
cmake --workflow --preset check-asan        # unit suite under ASan + UBSan
cmake --workflow --preset check-perf        # optimized build, perf label
```

On the build server: `tools/dev/dgx --sync 'cmake --workflow --preset check-unit'`.

An integration test that needs an input (an image, a kernel build) declares it
with `REQUIRES` and is skipped at configure time, with a message, when the
input is absent.

## Oracles

Expected results come from the architecture or from native hardware, never
from the engine under test. The engine's differential tests run the same
instruction sequence natively on the host (both hosts are arm64) and compare
registers, flags and memory.

## Repository checks (`tooling`)

- `repository-license-headers`: SPDX header by location (`LICENSES/README.md`).
- `repository-environment-portability`: no personal or site values
  (`--list-rules` describes them).
- `repository-cmake-tests`: no raw `add_test`.
