# Roadmap

Milestones in dependency order. Each one ends in tests that prove it; a
milestone is done when its acceptance check passes in the owning workflow.

| Id | Milestone | Acceptance |
|---|---|---|
| R0 | Repository, presets, test registry, repository checks | `check-unit` and `check-tooling` green on macOS and on the build server |
| I1 | Image catalog: parse every SDK index, list all arm64 images, default Android 17 | catalog unit tests; live listing through a mirror (integration) |
| I2 | Installer and boot inputs: verify, unpack every archive layout, create userdata ext4, kernel command line, ramdisk overlay, per-API profile | install of API 28-37 on the build server; `e2fsck -fn` clean |
| E1 | Engine core: integer, load/store, branches, system registers, TLB, block cache, chaining | differential tests against native execution on the build server and the Mac |
| E2 | FP/SIMD/crypto, exclusives and LSE atomics | differential corpus per instruction class |
| E3 | User-mode harness on Linux: static binaries and the image's own `toybox` through `linker64` | `toybox` from the API 37 image runs on the engine |
| K1 | arm64 UML subarch, ptrace mode, on Linux aarch64 | kernel boots to a static `busybox` init on the build server |
| K2 | Freestanding kernel with the host bridge; engine backend | the same boot with userspace on the engine |
| K3 | Android kernel features: binder, ashmem, BPF JIT facade, module sink, dm targets, goldfish drivers | Android first-stage init mounts `super` and starts second stage |
| D1 | Device models: MMIO-call bus, virtio-mmio, block, goldfish battery/sync/pipe/address space, RTC, device tree | unit tests with fake guest memory |
| B1 | Boot API 37 to `sys.boot_completed` on the build server | boot log check |
| P1 | Darwin host and macOS boot | API 37 boots on the Mac |
| P2 | iOS packaging: signed kernel section, entitlements | API 37 boots on an iPhone |
| G1 | Graphics: gfxstream renderer over the vsock pipe | home screen drawn |
| A1 | Application: image library (pick any version, default 17), VM screen, bridges | Simulator UI tests |
| S1 | SMP, performance work, older tiers | per-tier boot checks; optimization history |
