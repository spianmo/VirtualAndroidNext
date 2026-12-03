# images

Stock Android emulator system images: the catalog of Google's SDK repository,
the per-API profiles, the installer and the boot-input generator. The app
offers every arm64-v8a image and defaults to Android 17
(`system-images;android-37.0;default;arm64-v8a`).

## What this component owns

| Path | Contents |
|---|---|
| `include/van/images.h` | C API for Swift (version 8): profiles (with a profile's integer `[defaults]` entry, `van_img_profile_default()`, and whether a launch option changes its images' boot inputs, `van_img_profile_has_option()`), catalog, filters, default, licences, verify + install, image store, prepare, snapshots of an instance's storage (`van_img_snapshot*`), mkext4, the userdata disk's growth (`van_img_userdata_*`) |
| `include/van/images/*.hpp` | C++ API of the same functions, plus `BootInputs` (the boot.json reader for the runtime) |
| `src/` | `van_images`: XML reader, catalog, profiles, zip reader, SHA-1/CRC32C, installer, image store, ext4 writer, cpio/bootconfig writers, boot.json, JSON, the userdata disk's growth, snapshots (`snapshot.cpp`; the restore's swap and the sparse copy in `snapshot_swap.hpp`) |
| `profiles/` | one `api<level>.profile` per API level 28..37.0, plus the `*.inc` files they include |
| `tools/vanimg.cpp` | `vanimg`, the command-line front end (macOS, Linux) |
| `fixtures/` | synthetic SDK indexes in Google's schema, written for the tests |
| `tests/` | unit, tooling and integration tests |

`van_images` builds for macOS, Linux and iOS (device and Simulator). It does
no networking: the app downloads with URLSession, `vanimg` runs `curl`. It
depends only on zlib (the SDK's `libz` on Apple platforms; on Linux the
system's, or `-DVAN_ZLIB_ROOT=<prefix>` for an unpacked `zlib1g-dev`).

## Build and test

```sh
cmake --preset host -B .build/images -DVAN_ENABLE="images;tests"
cmake --build .build/images
ctest --test-dir .build/images -L unit --output-on-failure
ctest --test-dir .build/images -L tooling --output-on-failure
ctest --test-dir .build/images -L integration --output-on-failure
```

Integration tests: `images-live-catalog` reads the live repository, Google's
or the mirror named by `-DVAN_IMAGES_MIRROR_URL=<base>` (set it in
`CMakeUserPresets.json` where Google is not reachable; the test is skipped at
run time when the repository does not answer), `images-ext4-e2fsprogs` checks
the ext4 writer with `e2fsck -fn`,
`debugfs`, `mke2fs` and `tune2fs` (registered when e2fsprogs is installed), and
`images-real-install-prepare` installs and prepares every real image found in
`-DVAN_IMAGES_SAMPLES="<dir>;<dir>"` (SDK zips, or unpacked `arm64-v8a/`
directories); a zip the index lists must install verified. Each image is
prepared with the profile defaults and again with the B1 launch options; the
initrd is unpacked as the kernel's initramfs code does (gzip and LZ4-legacy
streams, aligned cpio), and the API 37.0 result must equal the B1 boot inputs
below, differing from the stock emulator's exactly as listed. With
`-DVAN_BOOTCONFIG_TOOL=<path>` the bootconfig trailer is also read by the
kernel's own `tools/bootconfig`.

## Catalog

- Site lists `addons_list-{7,6,5,4,3}.xml` (newest first) name the system-image
  indexes; only `sysImgSiteType` sites are used. Indexes are
  `sys-img/<dir>/sys-img2-{1..5}.xml`; all child elements are matched by local
  name and unknown elements are ignored.
- A package is `system-images;<platform>;<path tag>;<abi>`. Rules:
  - `api-level` is a string (`37.0`, `36.1`, `36x`); it is compared as
    (major, minor), a trailing `x` marks an extension image.
  - Tags come from `<tag>` elements, not from the path (`google_apis_ps16k` =
    tags `google_apis` + `page_size_16kb`); the primary tag is the first one
    that is not `page_size_16kb`.
  - Page size is 16 KiB with tag `page_size_16kb` (or a `_ps16k` path tag),
    else 4 KiB.
  - Preview = codename, canary number, beta fields, a `-beta`/`canary`
    platform, a preview licence or a channel other than `channel-0`; canaries
    are published on `channel-0`.
  - The same path may appear with several revisions; listings keep the
    highest one, `find(path, revision)` reaches the others.
  - Archive URLs are relative to the index's directory; a host-neutral archive
    is preferred, then `linux`, then `macosx` (they are identical where
    several exist). Only SHA-1 checksums are published.
  - A mirror has the repository's layout: `substitute_base()` rewrites URLs
    that start with `https://dl.google.com/android/repository/`.
  - A package that cannot be used (no type details, malformed API level, no
    complete archive with a well-formed SHA-1) is skipped and listed in
    `Catalog::skipped()` (`van_img_catalog_skipped`); the rest of the index is
    kept. A file that is not an index fails and leaves the catalog unchanged.
- Default image: the newest stable 4 KiB `default`-tag arm64-v8a image of API
  37.0; without it, the newest supported stable 4 KiB default-tag image, then
  the newest supported stable 4 KiB image of any phone tag.
- Support: 16 KiB pages, API below 28, non-phone form factors and other ABIs
  are unsupported (with a reason string); otherwise the profile of the API
  level gives the tier: 1 for 33-37, which boot with SELinux enforcing; 0
  (unsupported, the profile's `note` the reason) for 28-32: Android 12 and
  12L (31, 32) run corrupted on more than one vCPU, Android 11 (30) needs
  the kernel's ION allocator and adb over the goldfish pipe, and Android 9
  and 10 (28, 29) cannot run their SELinux policies enforcing on this
  kernel (tiers 2 and 3 are unused). A minor level without its own profile
  (36.1) uses the same major's profile. What the older tier-1 levels lack
  of 37's guest features (runtime/README.md and app/README.md say each):
  33 to 35 have no radio HAL on the modem port (no virtual SIM, no calls),
  33's fingerprint HAL tells the runtime nothing of its requests (no Face
  ID automatically)
  and no UWB port, and show Android's keyboard beside a hardware keyboard
  by their own default; 33 and 34 lay the virtio keyboard out without the
  copy, paste, cut, caret and forward delete keys (the runtime sends their
  shortcuts, the forward delete through the guest's shell; 33 has no Ctrl
  either: its copy, paste, cut and Ctrl with a letter through its shell) and
  name the vendor's `ranchu` Vulkan driver themselves.

## Licences

- The licence text comes from the index (`<license id>` referenced by
  `uses-license`). It is shown, and accepted, before every download; the
  acceptance is recorded as (licence id, SHA-1 of the text) in
  `<store>/licenses.json` and counts only for the same text, so a changed text
  is asked again (`record_license`/`license_accepted`,
  `van_img_license_record`/`van_img_license_accepted`; the manifest keeps the
  SHA-1).
- Images are never bundled with the app or the repository, and never
  redistributed; the user's device downloads from Google or a public mirror.
- `android-sdk-arm-dbt-license` (google_apis, playstore, ATD) restricts where
  ARM code may run (clause 4.7) and the preview licence forbids devices other
  than a personal computer: `license_warning()` returns the text to show.
  `default` images use the plain `android-sdk-license`.
- Previews are hidden unless the filter asks for them.

## Image store

```text
<store>/
  licenses.json                         accepted licences: {id: {text_sha1, accepted_at}}
  <store-id>-r<revision>/               e.g. android-37.0_default_arm64-v8a-r6
    manifest.json                       written last; its presence means "installed"
    system.img vendor.img ramdisk.img ...   the archive's files, "arm64-v8a/" removed
  .partial-<store-id>-r<revision>/      staging of an install in progress
```

Every archive is verified against the SHA-1 of its index entry (the
catalog's package, or an expected SHA-1 the caller passes). Installing
without one, or importing an unpacked directory, fails unless the request sets
`allow_unverified` (developer tools: `vanimg install --unverified`); the
manifest then says `verified: false`. Installation checks the archive's size
and SHA-1 before reading it, streams every member
(stored or deflate, CRC-32 checked, zip64 supported, all-zero blocks left as
holes) into `<store>/.partial-<id>`, writes the manifest and renames the
directory into place; a failure or cancellation removes the staging
directory. Unsafe member names (absolute, `..`, backslashes) and symbolic
links are refused. An already unpacked SDK directory can be imported instead
of a zip. `install_target()` names the directory an install will create
without doing it.

Store functions (`store.hpp`, `van_img_store_*`): `list_installed` (newest
API first; unreadable manifests reported, not listed), `remove_installed`
(only a store subdirectory with a manifest; the manifest goes first),
`clean_partials` (removes the `.partial-*` directories a killed install left;
call it while no install into the store runs).

`manifest.json` (format 1) records: package identity (path, revision, API
level, extension, tags, ABI, page size, codename, preview, Android release),
licence id and accepted-text SHA-1, source (zip or directory, name, size,
SHA-1, verified), support (profile, tier, reason), the detected layout, every
file with size and CRC-32, `vbmeta` (from `VerifiedBootParams.textproto`),
selected `build.prop` keys, `source.properties`, the enabled
`advancedFeatures.ini` flags, `kernel_cmdline.txt` and notes (layout
differences from the profile, metadata mismatches such as unexpanded
variables in `source.properties`).

Archive layouts are detected from the files, not from the API level (the
API column lists the default images seen with each):

| Layout | APIs | system.img | userdata | vendor.img | encryptionkey.img |
|---|---|---|---|---|---|
| `bare-ext4` | 21, 24 | ext4 without a partition table | `userdata.img` seed | none | none |
| `gpt-system` | 27, 28 | GPT{system} | seed | GPT{vendor} | 1 MiB raw |
| `gpt-super` | 29-34 | GPT{vbmeta, super} | seed | GPT{vendor} | raw (29) / GPT{metadata} (30+) |
| `gpt-super` + `empty_data_disk` | 35-37.0 | GPT{vbmeta, super} | `data/empty_data_disk` | GPT{vendor} | GPT{metadata} |

## Profiles

A profile is a text file of sections:

```ini
# A comment is a whole line.
# include: before the first section, a file in the same directory.
include = era-bootconfig.inc
[section]
# Replaces an inherited value.
key = value
# Appends to a space-separated list.
key += more words
```

A `#` after a value (preceded by whitespace) is an error, not a comment.
Keys are addressed as `section.key`. Values may reference `${name}` (an error
when unset) or `${name?}` (the entry is dropped when unset or empty); names
are the `[defaults]` keys plus `serial`, `avd_name`, `skin`, `lcd_density`,
`ram_mib`, `adb_pubkey`, `timezone`, `vbmeta.{size,hash_alg,digest}` and
`mmio.vda` .. `mmio.vde` (the disk slot's virtio-mmio address in lower-case
hex without `0x`, as Linux names the platform device: `a003600`). An
inherited entry is removed by setting it empty.

| Section | Keys |
|---|---|
| `profile` | `id` (`api<level>`), `api`, `android`, `tier` (0-3), `abi`, `page_size`, `tags` (supported tag ids), `note` |
| `boot` | `props` (`bootconfig` or `cmdline`), `initrd` (`ramdisk` or `none`), `root` (with `initrd = none`), `modules_overlay` (files the overlay creates empty), `dt_fstab` (`none` or `vendor`), `selinux` (`enforcing` or `permissive`), `debug_ramdisk` (`force_debuggable`: first-stage init honours `/force_debuggable`, needs an initrd; or `none`) |
| `kernel` | `cmdline` (words before the generated ones; 33 and 34 add `uts_release_suffix=-mainline`, a release their libvintf takes as a mainline kernel's, whose kernel requirements it skips, and 33 `binder.pending_frozen=0`, a oneway call to a frozen process completing as before Linux 6.7, as its libbinder knows no `BR_TRANSACTION_PENDING_FROZEN`: kernel/README.md), `features` (tokens below) |
| `props` | `androidboot.<key>` values |
| `cmdline_props` | plain `key=value` command-line words (API 28-30 `qemu.*`) |
| `qemud_props` | properties the host serves on the qemud `boot-properties` service |
| `options` | effect of each launch option, as `<target>:<key>=<value>` tokens with target `props`, `qemud_props` or `cmdline_props`, or `none` alone (no effect on the level): `no_boot_animation` (required; `none` on 33 and 34, whose composer crashes at the first frame without the boot animation), `host_codecs` (optional: only images whose goldfish decoders were checked; 37.0: `qemu.hwcodec.avcdec=2 qemu.hwcodec.hevcdec=2`), `vulkan` (optional: only images whose Vulkan driver and ANGLE were checked; 37.0: `hardware.vulkan=ranchu hardwareegl=angle hardware.angle_feature_overrides_disabled=enableMultisampledRenderToTexture`) |
| `transport` | `pipe_device` (`goldfish_pipe` or `goldfish_pipe_dprctd`: the guest's misc device), `graphics` (`goldfish_pipe`), `graphics_services` (service names), `services` (`vsock` or `goldfish_pipe`), `services_fallback` (`goldfish_pipe` or `none`), `adb` (`vsock` or `qemud`), `binder` (`binderfs` or `devices`), and the integers `vsock_guest_cid`, `vsock_host_cid`, `vsock_pipe_port`, `vsock_refused_port`, `adb_port`; no other keys |
| `devices` | board switches `rng net battery sync rtc pipe address_space vsock console keyboard goldfish_events` (`0`/`1`), `touchscreens` (0-11), `console_ports` (`hvc`, `hvc:<name>`, `port:<name>` tokens, `-` for an unused id; port id = position; set exactly when `console = 1`); optional (absent: `0`): `console2` (a second virtio-serial device after the first, as the stock board's) with `console2_ports` (`port:<name>` and `-` tokens, set exactly when `console2 = 1`; a port name on one console only; set from 36, Per API level), `sound` (virtio-snd: 1 from API 33 on, with the kernel feature `virtio_snd`, as the stock emulator gives those images a sound card) and `wifi` (virtio mac80211_hwsim, the radio of the host's access point), on in every profile from 31 (`era-bootconfig.inc`) with `androidboot.qemu.virtiowifi=1` |
| `disks` | `vda` .. `vde` = `system cache userdata metadata vendor` (fixed) |
| `defaults` | `ram_mib`, `userdata_mib`, `cache_mib`, `lcd_density`, `skin`, `vsync`, `dalvik_heap`, `opengles_version` (196608: GLES 3.0 from gfxstream over ANGLE), `vulkan` (empty: no `hardware.vulkan` by default; the renderer has Vulkan only for an instance with the `vulkan` launch option), `logcat` (filter of the host log stream), `wifi`, `first_stage_console` |
| `archive` | expected layout: `system`, `userdata`, `vendor`, `metadata` |
| `board` | `hardware` (`/firmware/android/hardware`), `disk_mmio_base` and `disk_mmio_stride` (`0x...`: slot n of vda..vde is at base + n * stride; `common.inc` has `0xa003600` and `0x200`, the table in docs/architecture.md) |
| `dt_fstab` | `<partition>.<property>` nodes under `/firmware/android/fstab` (API 28) |

Kernel feature tokens: `ashmem binder_devices binderfs bootconfig
bpf_jit_sysctl bpf_jited_len cgroup1_memory cgroup1_cpuset cgroup2_freezer
devicetree_fstab dm_bow dm_crypt dm_default_key dm_linear dm_verity dma_heap
erofs_lz4 ext4 fscrypt fsverity fuse goldfish_address_space goldfish_battery
goldfish_events goldfish_pipe goldfish_sync loop mac80211_hwsim module_sink
quota selinux unicode userfaultfd virtio_console virtio_input virtio_snd
vsock` (meanings in `src/profile.cpp`).

`Profile::validate()` (and `vanimg profiles --check`) checks required keys,
enumerations, the disk order and addresses, the transport keys and their
combinations (a goldfish-pipe service transport has no fallback, `adb = qemud`
needs it, vsock transports need `devices.vsock`, the graphics pipes need
`devices.pipe`), that every device switch agrees with its kernel feature
(`pipe`/`goldfish_pipe`, `sync`, `battery`, `address_space`, `vsock`,
`console`/`virtio_console`, `goldfish_events`, touchscreens or keyboard /
`virtio_input`; `console2`, `sound` and `wifi` need `virtio_console`,
`virtio_snd` and `mac80211_hwsim`), that `binder = devices` comes with `binder.misc_devices=1` on
the command line and `binderfs` without it, the `[options]` tokens, known
features and placeholders. The tooling test `images-profiles`
(`tests/tooling/check_profiles.py`) reads every profile again on its own
against the per-API contract, which includes no guest Vulkan driver in
any profile by default (`defaults.vulkan` empty, `hardware.vulkan` only as
the empty `${vulkan?}`; API 33 and 34's vendor `build.prop` names `ranchu` itself, a driver
that answers without the host's Vulkan: the Android boot test's probe)
and the `vulkan` launch option on 37.0 alone,
and checks that its rules refuse a profile that breaks them
(a trailing comment; `vulkan = ranchu` in one profile's defaults).

### Per API level

Pipe transport as each image's `libqemupipe` (`qemu_pipe_open_ns`) opens it:
the graphics services `opengles`, `GLProcessPipe` and `refcount` open only the
goldfish pipe device on every level (`/dev/<pipe_device>`: the kernel's pipe
driver takes that name from prepare's `goldfish_pipe_dprctd.device_name=` on
28-33); the other services:

| API | `pipe_device` | `services` | `services_fallback` | `adb` | binder | console ports |
|---|---|---|---|---|---|---|
| 28-30 | `goldfish_pipe` | `goldfish_pipe` (no vsock client) | `none` | `qemud` (`qemud:adb`) | 28, 29: `devices` + `binder.misc_devices=1`; 30: `binderfs` | none |
| 31-33 | `goldfish_pipe` | `vsock` CID 2 port 5000 | `goldfish_pipe` when the connect fails | `vsock` 5555 | `binderfs` | `hvc hvc port:bluetooth` |
| 34, 35 | `goldfish_pipe_dprctd` | `vsock` | `none` | `vsock` | `binderfs` | as 31 |
| 36, 37.0 | `goldfish_pipe_dprctd` | `vsock` | `none` | `vsock` | `binderfs` | `hvc hvc hvc:uwb port:bluetooth`; the second console `- port:modem` |

Devices: rng, net, battery, sync, rtc and the goldfish pipe on every level;
goldfish_address_space, one touchscreen and the keyboard from 29;
goldfish_events instead on 28; vsock and the console from 31, and from 31
the Wi-Fi (`wifi`, kernel feature `mac80211_hwsim`,
`androidboot.qemu.virtiowifi=1`: every image from 31 makes its radio in
`ranchu-net` with that property, as its `advancedFeatures.ini` has
`VirtioWifi`); the second console with the radio HAL's `modem` port
(vport9p1: `android.hardware.radio-service.ranchu` opens it; 30-35 have
`libgoldfish-rild`) from 36. The debug
ramdisk exists from 32: first-stage init of 29-31 sets
`INIT_FORCE_DEBUGGABLE` only when it can also copy
`/userdebug_plat_sepolicy.cil`, which second-stage init would then compile
instead of the image's platform policy, and prepare provides none (28 has no
initrd). The bootconfig levels
add `cgroup_disable=pressure` (31/32 also `cgroup.memory=nokmem`), the stock
kernels' built-in words. Defaults for interpreter runs: skin 720x1280 at
320 dpi, logcat `*:I`.

## Boot inputs (`prepare`)

`prepare(<installed dir>, <instance dir>, profiles, settings)` classifies the
image with the profiles it is given (not the classification stored at
install time), refuses an unsupported image with the reason, and writes into
the instance directory:

| File | Contents |
|---|---|
| `initrd.img` | stock `ramdisk.img`, then (with `boot.modules_overlay` or the debug ramdisk) at least 4 zero bytes up to a 4-byte boundary and an uncompressed newc cpio that creates `lib/modules/modules.load` empty and/or `force_debuggable` (empty) and `adb_debug.prop`, then (with `boot.props = bootconfig`) the bootconfig: `key="value"` lines, NUL padding to a 4-byte total, le32 size, le32 byte-sum checksum, `#BOOTCONFIG\n` |
| `cmdline.txt` | the kernel command line: `kernel.cmdline`, the archive's `kernel_cmdline.txt`, `goldfish_pipe_dprctd.device_name=<transport.pipe_device>` where the profile's pipe device is not the kernel driver's own name (`goldfish_pipe` on 28-33: kernel/README.md), `root=` for `initrd = none`, `cmdline_props`, then `androidboot.*` (cmdline delivery) or the word `bootconfig` |
| `bootconfig.txt` | the bootconfig text (bootconfig delivery) |
| `userdata.img` | empty ext4 (our writer), `userdata_mib` sparse; vold encrypts it in place |
| `cache.img` | empty ext4, volume name `cache` |
| `metadata.img` | sparse copy of `encryptionkey.img` |
| `vendor-placeholder.img` | 1 MiB, only when the archive has no `vendor.img` |
| `instance.json` | `{"format": 1, "serial": "VAN<12 hex>"}`: the instance's serial number, generated at the first prepare and kept |
| `userdata-grow.json`, `userdata.img.before-grow` | a pending grow of the userdata disk and the disk's clone from before it (below); a new `userdata.img` (a data reset, or a missing one made again) deletes both |
| `boot.json` | the runtime's input, below |

`system.img` and `vendor.img` are referenced in place, read-only. Instance
data (userdata, cache, metadata) is kept across runs unless `reset_data` is
set; the serial number (`instance.json`) is always kept, so a moved instance
directory keeps its `androidboot.serialno`, and `settings.serial` overrides it
for one run. The runtime adds its own console and memory arguments to the
command line, which must stay below 4096 bytes. `reset_data` leaves the
instance's snapshots; `snapshots/` and `instance.lock` belong to Snapshots
(below). Prepare holds the instance's lock while it works and refuses
(`InUse`, `VAN_IMG_ERR_BUSY`, vanimg exit 4) while another holder has it
(a running guest, a snapshot taken or restored, a grow of the userdata
disk); it first completes a snapshot restore that a crash interrupted.

Launch options (`PrepareSettings`, `van_img_prepare_args`, `vanimg prepare`),
applied in this order; they are not stored, so each prepare delivers only the
ones it is given:

| Option | Effect |
|---|---|
| `ram_mib`, `userdata_mib` | guest RAM, size of a new userdata |
| `skin` (`WxH`), `lcd_density` | `qemu.skin`, `qemu.sf.lcd_density` and `display` |
| `serial`, `avd_name`, `adb_pubkey`, `timezone` | as named |
| `selinux` | `permissive` adds `androidboot.selinux=permissive` (userdebug images honour it); `enforcing` drops it; empty: `boot.selinux` |
| `no_boot_animation` | the profile's `options.no_boot_animation` (bootconfig `debug.sf.nobootanimation=1`; on 28-30 the qemud property `qemu.android.bootanim=0`; on 33 and 34 `none`: the boot animation stays, boot.json's `boot_animation` true) |
| `vulkan` | the profile's `options.vulkan` (37.0: bootconfig `hardware.vulkan=ranchu`: the image's Vulkan driver on the renderer's Vulkan; `hardwareegl=angle`: the image's ANGLE, OpenGL ES 3.1 on that Vulkan, as every process's GLES, `ro.hardware.egl`; `hardware.angle_feature_overrides_disabled=enableMultisampledRenderToTexture`: ANGLE's MSAA render-to-texture emulation off, which draws antialiased paths as noise on MoltenVK); nothing for a profile without it. Only for a renderer with Vulkan (runtime/README.md, Vulkan), whose run refuses such an instance otherwise |
| `host_codecs` | the profile's `options.host_codecs` (37.0: bootconfig `qemu.hwcodec.avcdec=2`, `qemu.hwcodec.hevcdec=2`: the image's `c2.goldfish` H.264 and HEVC decoders decode on the host); nothing for a profile without it. Only for a runtime that serves them (runtime/README.md, Host video decoding): without the host's media sub-device the guest's codec service faults |
| `hw_timeout_multiplier`, `debug_props` | the debug ramdisk: `adb_debug.prop` with `ro.hw_timeout_multiplier=<n>` (1-1000) and the given lines, `/force_debuggable`, and `androidboot.verifiedbootstate=orange`. First-stage init copies the file to `/debug_ramdisk` when `/force_debuggable` exists; second-stage init loads it last only on an unlocked device (`verifiedbootstate` not `green`), so `ro.*` values there override the image's. Refused where `boot.debug_ramdisk = none` (28-31) |
| `props` | `androidboot.*` overrides, applied last (`""` removes one) |
| `unsupported_level` | developers only (`vanimg prepare --unsupported-level`; never the app): an image of a level its profile marks unsupported (tier 0, the reason its profile's note) is prepared with that profile all the same; boot.json's `tier` stays 0. Any other unsupported image is refused as without it |

### Growing the userdata disk

`grow_userdata(<instance>, size)` (`userdata.hpp`, `van_img_userdata_grow`,
`vanimg grow`) grows `userdata.img`, whose size is otherwise fixed at the
first prepare; the runtime grows the guest's filesystem online at the next
boot (runtime/README.md, Growing the userdata filesystem). The disk:

- only while no run holds it: the runtime keeps an exclusive `flock()` on
  each read-write disk while a run has it open, and the grow takes the same
  lock without waiting (`Busy`, `VAN_IMG_ERR_BUSY`: "Android is running on
  this device"; a start holds the instance's lock as well, whose refusal
  comes first);
- only while no one else holds the instance's lock (Snapshots: a start, also
  before and between its runs, prepare, a snapshot taken or restored): the
  grow takes it first, then the disk's, without waiting (`Busy`,
  `VAN_IMG_ERR_BUSY`: "the device is in use"), so no snapshot operation or
  prepare runs, or replaces the disk, while it grows; under the lock it
  first completes a snapshot restore that a crash interrupted, as prepare
  does, so the record is of the restored disk;
- only larger: the size is rounded up to a whole MiB and must exceed the
  current one, at most 1 TiB (`Refused`, `VAN_IMG_ERR_ARGUMENT`); an
  instance whose boot.json has the kernel feature `dm_crypt` (API 28's
  full-disk encryption, whose footer fixes the size of /data) is refused,
  as is an image without root access for the runtime's `resize2fs` (a
  package tag naming `playstore`: the Play Store images are user builds
  without su; `no_root`) and an instance without a userdata disk;
- sparse: `ftruncate()` adds no allocated bytes;
- with free space: the volume must keep `kUserdataGrowMargin` (2 GiB) free
  once the guest wrote the whole disk, so the growth and the disk's
  unallocated part count (`NoSpace`, `VAN_IMG_ERR_NO_SPACE`);
  `userdata_state()` gives the largest size accepted now (`max_size`: the
  allocated bytes plus the free space less the margin, whole MiB, at most
  1 TiB, never below the size). Blocks the clone shares with the disk and
  the guest overwrites later are not counted;
- with a clone: the first grow of a record clones the disk
  (`clonefile()`, `FICLONE`) to `userdata.img.before-grow`, the state to go
  back to until the filesystem grew; where the file system cannot clone,
  the grow fails unless `no_backup` (`VAN_IMG_GROW_NO_BACKUP`, `vanimg grow
  --no-backup`).

The record is written before the disk grows (a grown disk always has one),
atomically, and read by the runtime, which updates it after each try and
deletes it with the clone once the filesystem fills the disk.
`userdata-grow.json` (format 1):

| Key | Type | Contents |
|---|---|---|
| `format` | int | 1 |
| `from_bytes` | int | the disk's size before the record's first grow |
| `to_bytes` | int | the disk's size the filesystem grows to |
| `backup` | string | the clone's file name in the instance; empty: none |
| `requested_at` | int | seconds since the epoch of the last grow |
| `attempts` | int | the runtime's tries (`kUserdataGrowAttempts`, 3, then it gives up) |
| `fs_bytes` | int | the filesystem's size the runtime measured last; 0: not measured since its last `resize2fs` started |
| `resized` | bool | a `resize2fs` of the runtime started under this record; never cleared (a record without it: true after any try) |
| `error` | string | the last try's failure (English) |
| `reason` | string | its kind: `no_su`, `no_root`, `no_answer`, `unsupported`, `interrupted` (the run ended in `resize2fs`), `resize_failed`; empty: none |

A grow while one is pending raises `to_bytes`, keeps `from_bytes`, the
clone, `fs_bytes` and `resized` and starts the tries anew (`attempts` 0, no
error). `retry_userdata_grow()` starts them anew the same way.
`cancel_userdata_grow(restore)` drops the record: with `restore` the clone
replaces the disk (what the guest wrote since is lost) and the runtime's
record of the guest's overlays (`guest-cutout`, runtime/README.md), where it
named the replaced file, names the restored one; otherwise the disk shrinks
to what the filesystem can have used (`UserdataGrow::cancel_size()`,
`grow_cancel_size`: `from_bytes` while no `resize2fs` started; then the
measured `fs_bytes` rounded up to a MiB, never below `from_bytes`;
unchanged while the filesystem is unmeasured since a `resize2fs` started)
and the clone is deleted. Grow, retry and cancel take the instance's lock,
then the disk's (`Busy` while a start, prepare or a snapshot operation
holds the one, or a run the other), and each first completes an
interrupted snapshot restore. While a record exists, snapshots are
neither taken nor restored (Snapshots); the runtime's grow at the next
boot, or a cancel, ends it.

### boot.json

Read it with `BootInputs::load()` (`prepare.hpp`), which accepts only the
current format. Paths are absolute, so the app runs `prepare` before every
launch (instance data is kept). Format 2 (format 1 had `transport.pipe` and
none of `display`, `devices`, `boot_animation`, `hw_timeout_multiplier`,
`debug_props`):

| Key | Type | Contents |
|---|---|---|
| `format` | int | 2 |
| `profile`, `tier` | string, int | profile id (`api37.0`), support tier 1..3 |
| `api_level`, `android` | string | as published (`37.0`), release name (`17`) |
| `image` | object | `dir` (string, the installed image), `package`, `revision` (int), `store_id`, `license` |
| `serial` | string | `androidboot.serialno` |
| `ram_mib` | int | guest RAM |
| `display` | object | `width`, `height` (the skin), `density` (dpi), `vsync` (Hz): what the host renderer reports as the framebuffer (HWC asks the host) |
| `devices` | object | the board's switches as booleans (`rng net battery sync rtc pipe address_space vsock console keyboard goldfish_events console2 sound wifi`), `touchscreens` (int), `console_ports` and `console2_ports` (arrays of `id` int, `name` string, `console` bool); the five disks are always present; readers take a missing `console2`, `sound`, `wifi` or `console2_ports` (older files) as off |
| `kernel_cmdline` | string | the command line above |
| `initrd` | object or null | `path`, `size`, `ramdisk_size`, `overlay_offset`, `overlay_size`, `bootconfig_offset`, `bootconfig_size` (ints; size 0: absent); null when the kernel mounts `root=` itself |
| `props_delivery` | string | `bootconfig` or `cmdline` |
| `androidboot` | object of strings | `androidboot.<key>` values, sorted by key |
| `qemud_props` | object of strings | properties served on the qemud `boot-properties` service |
| `disks` | array of objects | in slot order vda..vde: `slot`, `role` (`system cache userdata metadata vendor`), `path`, `read_only` (bool), `mmio` (int, the slot's virtio-mmio base from `board.disk_mmio_*`) |
| `device_tree` | object | `hardware` (string), `fstab` (object of strings `<partition>.<property>`, empty without a DT fstab) |
| `transport` | object | `pipe_device`, `graphics`, `services`, `services_fallback`, `adb`, `binder` (strings, values as in the profile), `graphics_services` (array of strings), `vsock_guest_cid`, `vsock_host_cid`, `vsock_pipe_port`, `vsock_refused_port`, `adb_port` (ints) |
| `kernel_features` | array of strings | the profile's feature tokens |
| `selinux` | string | `enforcing` or `permissive`, as delivered |
| `boot_animation` | bool | false with `no_boot_animation` |
| `hw_timeout_multiplier` | int | `ro.hw_timeout_multiplier` of the debug ramdisk; 0: not set |
| `debug_props` | object of strings | `adb_debug.prop`; empty: no debug ramdisk |

The ext4 writer makes 4 KiB blocks, 256-byte inodes, one inode per 16 KiB,
flex groups of 16, sparse_super backups without reserved GDT blocks, an empty
jbd2 journal of mke2fs's default size, the root directory and lost+found, with
`has_journal ext_attr dir_index filetype extent 64bit flex_bg sparse_super
large_file huge_file dir_nlink extra_isize metadata_csum`; Android's fs_mgr
adds quota, project, encrypt and verity with tune2fs at mount.

### API 37.0 B1 boot inputs

`vanimg prepare <image> --out <vm> --no-boot-anim --selinux permissive
--hw-timeout-multiplier 20` on `system-images;android-37.0;default;arm64-v8a`
r6 gives the command line `cgroup_disable=pressure 8250.nr_uarts=1
loop.max_part=7 printk.devkmsg=on mac80211_hwsim.radios=0 bootconfig` (plus
the runtime's console and memory words) and this bootconfig (`androidboot.`
omitted):

```text
boot_devices=a003600.virtio_mmio              dalvik.vm.heapsize=576m
debug.hwui.renderer=skiagl                    debug.sf.nobootanimation=1
hardware=ranchu                               hardware.gltransport=pipe
logcat=*:I                                    opengles.version=196608
qemu=1                                        qemu.camera_protocol_ver=1
qemu.gltransport.drawFlushInterval=800        qemu.gltransport.name=pipe
qemu.settings.system.screen_off_timeout=2147483647
qemu.skin=720x1280                            qemu.virtiowifi=1
qemu.vsync=60                                 selinux=permissive
serialno=<instance>                           vbmeta.digest=3f7c1a0d...d4ca84 (archive)
vbmeta.hash_alg=sha256                        vbmeta.size=6784
verifiedbootstate=orange                      veritymode=enforcing
```

Differences from the stock emulator 37.2.13 on the same image
(`/proc/bootconfig`, `/proc/cmdline`):

| Stock | Ours | Reason |
|---|---|---|
| `opengles.version=196609` | `196608` | gfxstream over ANGLE reports GLES 3.0 |
| `qemu.skin=1080x2340` | `720x1280` (320 dpi) | smaller frames for the interpreter; a launch option |
| `logcat=*:V` | `*:I` | the log stream costs guest CPU |
| `qemu.hwcodec.{avcdec,hevcdec}=2` | with the `host_codecs` launch option only (`--host-codecs`, the app where the iPhone decodes H.264 and HEVC in hardware) | the host's video decoders serve the image's `c2.goldfish` decoders (runtime/README.md, Host video decoding); without it the guest's software decoders |
| `qemu.hwcodec.vpxdec=2` | absent | no host VP8/VP9 decoder (VideoToolbox's VP9 is macOS-only); the guest's software VP8/VP9 |
| `hardware.vulkan=ranchu` | with the `vulkan` launch option only (`--vulkan`, the app's Graphics switch where it embeds MoltenVK) | the guest's Vulkan driver needs the renderer's Vulkan, or it waits forever (the stock emulator also sets it only with Vulkan on) |
| `hardwareegl` absent (`emulation`) | `angle` with the `vulkan` launch option | the image's emulation EGL refuses `EGL_CONTEXT_FLAGS_KHR` and offers ES 3.0; its ANGLE on the renderer's Vulkan offers ES 3.1 |
| `qemu.cpuvulkan.version=4210688` | absent | no CPU Vulkan (SwiftShader) on the host |
| `qemu.camera_hq_edge_processing=0` | absent | camera HAL tuning; the camera is a stub |
| `qemu.avd_name` | absent | no consumer in the image |
| `qemu.adb.pubkey` | absent | not needed with `ro.adb.secure=0`; the `adb_pubkey` launch option adds it |
| none | `debug.sf.nobootanimation=1`, `selinux=permissive` | B1 launch options |
| none | `verifiedbootstate=orange` | the debug ramdisk (`ro.hw_timeout_multiplier=20`) |
| `console=ttynull`, `console=ttyAMA0,38400`, `keep_bootcon`, `earlyprintk=ttyAMA0` | absent | no PL011; the runtime chooses the console |
| `stack_depot_disable=on`, `kasan.stacktrace=off`, `kvm-arm.mode=protected` | absent | GKI debug and KVM options our kernel does not have |
| `no_timer_check`, `ndns=2` | absent | not an arm64 option; no consumer of `ndns` in the image |
| `cgroup_disable=pressure` (built in) | on the command line | our kernel has no built-in command line |

## Snapshots

`snapshot.hpp` (`van_img_snapshot*`, `vanimg snapshot`): a snapshot is the
instance's own storage as its guest left it at a stop (a cold snapshot:
restored, the device boots Android from it as from any stop). It holds:

| File | Contents |
|---|---|
| `userdata.img`, `cache.img`, `metadata.img` | the writable disks (boot.json's `userdata`, `cache` and `metadata` roles); `metadata` holds the keys of userdata's metadata encryption, so the three go together |
| `instance.json` | the serial number |

Not in a snapshot: what prepare writes again before every launch
(`initrd.img`, `cmdline.txt`, `bootconfig.txt`, `boot.json`,
`vendor-placeholder.img`), the runtime's `working-set` (a read-ahead hint of
the read-only disks and of RAM), its `guest-cutout` (the overlays in effect
for a userdata, by the disk file's device and inode: a restore removes it,
and the runtime checks the overlays again at the next boot), the lock, and
the image's read-only disks in the store. The guest's RAM and the state of
the kernel, the engine and the device models are not saved
(docs/roadmap.md).

```text
<instance>/
  instance.lock                 the instance's lock
  snapshots/
    <id>/                       20261126-093012-345-1a2b: UTC time, milliseconds, 4 random hex digits
      manifest.json             written last
      userdata.img cache.img metadata.img instance.json
    .partial-<id>/              a snapshot being taken
    .restore-<id>/              a restore: the clones, journal.json, then the instance's old files
    .deleting-<id>-<n>/         a snapshot being deleted
```

`manifest.json` (format 1): `id`, `name` (1-200 bytes of UTF-8 without
control characters; the id when none is given), `created` (seconds since
the epoch), `image` (`store_id`, `revision`, `package`: boot.json's),
`serial`, `creator` (the caller's text: the application and its version;
vanimg's is `vanimg`), `images_api` (`VAN_IMG_API_VERSION`), `cloned`
(every file a clone) and `files` (`name`, `size`, `allocated`: the bytes
allocated when taken, the disks being sparse).

- The lock: `flock(2)` of `<instance>/instance.lock`, exclusive and never
  waiting; two holders in one process exclude each other too. The runtime
  holds it while a start's runs last (runtime/README.md, The instance's
  lock); prepare, create and restore hold it while they work and refuse
  (`InUse`, `VAN_IMG_ERR_BUSY`, vanimg exit 4) while it is held, as the
  userdata disk's grow, retry and cancel do (`Busy`, `VAN_IMG_ERR_BUSY`,
  vanimg exit 1; Growing the userdata disk). Rename, delete, list and usage
  take no lock: they work while the guest runs.
- A pending grow of the userdata disk (its record `userdata-grow.json`
  exists, Growing the userdata disk): create, restore and
  `check_snapshot()` refuse it before any work (`Refused`,
  `VAN_IMG_ERR_ARGUMENT`, vanimg exit 1: "a storage resize is pending";
  create and restore read the record under the instance's lock, which a
  grow holds while it writes it), the instance unchanged. The record and the clone are of the disk as it
  is: a snapshot would hold the grown disk without them (its filesystem
  never grown), and after a restore the next boot's grow and a cancel
  would act on the restored disk (cut to the old disk's size, or replaced
  by the old disk's clone). The code is the refusal's, not `BUSY`'s: no
  lock is held, and a boot that grows the filesystem or a cancel ends it.
- Create needs boot.json (the image's identity) and `userdata.img`. Each
  file is cloned (APFS `clonefile`, Linux `FICLONE`) or, where the file
  system cannot clone, copied sparsely (only the data regions `SEEK_DATA`
  reports, all-zero 4 KiB blocks left as holes) into `.partial-<id>/`; the
  manifest follows and the directory is renamed to `<id>`. A clone shares
  its blocks with the instance's file until either is written: `usage`
  (`van_img_snapshot_usage`) gives the snapshot's allocated bytes and the
  bytes only it holds, what deleting it frees (APFS,
  `ATTR_CMNEXT_PRIVATESIZE`: 0 right after it is taken, then growing as
  the device writes; a copy: its allocated bytes; a clone elsewhere: -1,
  unknown). Each clone and copy is synced before the manifest names it.
  Progress: stage `snapshot`; a cancel or a failure leaves nothing (a full
  volume, `ENOSPC` or `EDQUOT` from any write or directory of create,
  restore or rename: `DiskFull`, `VAN_IMG_ERR_NO_SPACE`). The new id fits
  `VAN_IMG_SNAPSHOT_ID_SIZE` (65) bytes.
- Restore refuses a snapshot of another store id or revision than the
  instance's boot.json (`OtherImage`, `VAN_IMG_ERR_OTHER_IMAGE`, vanimg exit
  5) and a damaged one (a file missing or of another length than its
  manifest's); `check_snapshot()` (`van_img_snapshot_check`) makes these
  checks without the lock, for a caller to make before it stops the guest.
  It clones the snapshot's files into `.restore-<id>/` (progress stage
  `restore`; until its last progress call a cancel or a failure removes the
  staging and leaves the instance unchanged), writes `journal.json` (format
  1: `snapshot`, `files`: the clones' `name`s, `remove`: `guest-cutout` and
  any snapshot file the snapshot lacks; other members, such as the device
  and inode numbers earlier journals held, are ignored) and then renames:
  each instance file to `<name>.old` in the staging, the clone into its
  place, `guest-cutout` to `removed-guest-cutout`. A rename that fails
  undoes the swap (the instance unchanged); one whose undo fails too
  (`SwapIncomplete`) and a crash leave the journal, and the next prepare
  or create or restore completes the swap. Where a file is in it follows
  from the files there are, not from their inode numbers (which a copy of
  the instance, as a backup restores, changes): the clone without a
  `<name>.old`: not begun; the clone and `<name>.old` without the
  instance's file: between the renames; no clone and the instance's file:
  done. Anything else (a file in neither place, or in all three) is
  refused before any rename, with the staging kept (it holds the device's
  earlier files), and the instance cannot be prepared until someone
  removes it. Then the old files, the journal and the staging are removed,
  in this order. The snapshot stays.
- Delete renames `<id>` to `.deleting-<id>-<n>` and removes it.
- The next prepare, create or restore removes what interrupted operations left
  (`.partial-*`, `.deleting-*`, a `.restore-*` without a journal), as do the
  userdata disk's grow, retry and cancel (Growing the userdata disk); a
  `.restore-*` without a journal that holds a `<name>.old` or `removed-*`
  file (no restore leaves one) is kept and refused.

## vanimg

```text
vanimg catalog                               fetch the index files (curl) into the cache
vanimg list [--api X] [--tag T] [--all] [--json]
vanimg show <package|api> [--license]
vanimg fetch <package|api> --store DIR --accept-license
vanimg install <zip|dir> --store DIR (--package PATH [--revision N] | --sha1 HEX | --unverified)
vanimg installed --store DIR [--json]
vanimg remove <installed-dir> --store DIR
vanimg clean --store DIR
vanimg prepare <installed-dir> --out DIR [--ram MiB] [--userdata-size GiB] [--serial S]
               [--skin WxH] [--density DPI] [--adb-pubkey FILE] [--avd-name N] [--timezone TZ]
               [--selinux enforcing|permissive] [--no-boot-anim] [--host-codecs] [--vulkan]
               [--hw-timeout-multiplier N] [--debug-prop k=v]... [--prop k=v]... [--reset-data]
               [--unsupported-level]
vanimg snapshot create <instance> [--name N] [--creator TEXT]
vanimg snapshot list <instance> [--json]
vanimg snapshot restore|delete|usage <instance> <id>
vanimg snapshot rename <instance> <id> <name>
vanimg mkext4 <file> <size>
vanimg userdata <instance-dir> [--json]
vanimg grow <instance-dir> <size> [--no-backup]
vanimg grow <instance-dir> (--retry | --cancel [--restore])
vanimg profiles [--check]
```

The cache is `--cache`, `VAN_IMAGES_CACHE` or `~/.cache/vanimg`; the mirror is
`--mirror` or `VAN_IMAGES_MIRROR`; curl honours `https_proxy`. Every curl call
has a connect timeout and a maximum time. `fetch` resumes a partial download
(`<store>/downloads/*.part`) and verifies size and SHA-1 before installing; a
partial file that is larger than the archive, cannot be resumed or fails
verification is deleted and the archive downloaded once more from the start.
