# images

Stock Android emulator system images: the catalog of Google's SDK repository,
the per-API profiles, the installer and the boot-input generator. The app
offers every arm64-v8a image and defaults to Android 17
(`system-images;android-37.0;default;arm64-v8a`).

## What this component owns

| Path | Contents |
|---|---|
| `include/van/images.h` | C API for Swift: catalog, filters, default, licences, verify + install, image store, prepare, mkext4 |
| `include/van/images/*.hpp` | C++ API of the same functions, plus `BootInputs` (the boot.json reader for the runtime) |
| `src/` | `van_images`: XML reader, catalog, profiles, zip reader, SHA-1/CRC32C, installer, image store, ext4 writer, cpio/bootconfig writers, boot.json, JSON |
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
directories); a zip the index lists must install verified. With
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
  level gives the tier (1 = 33-37, 2 = 30-32, 3 = 28-29). A minor level
  without its own profile (36.1) uses the same major's profile.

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
| `boot` | `props` (`bootconfig` or `cmdline`), `initrd` (`ramdisk` or `none`), `root` (with `initrd = none`), `modules_overlay` (files the overlay creates empty), `dt_fstab` (`none` or `vendor`), `selinux` (`enforcing` or `permissive`) |
| `kernel` | `cmdline` (words before the generated ones), `features` (tokens below) |
| `props` | `androidboot.<key>` values |
| `cmdline_props` | plain `key=value` command-line words (API 28-30 `qemu.*`) |
| `qemud_props` | properties the host serves on the qemud `boot-properties` service |
| `transport` | `pipe` (`vsock` or `goldfish_pipe`), `pipe_device` (`goldfish_pipe`, `goldfish_pipe_dprctd`, `none`), `adb` (`vsock` or `qemud`), `binder` (`binderfs` or `devices`), and the integers `vsock_guest_cid`, `vsock_host_cid`, `vsock_pipe_port`, `vsock_refused_port`, `adb_port`; no other keys |
| `disks` | `vda` .. `vde` = `system cache userdata metadata vendor` (fixed) |
| `defaults` | `ram_mib`, `userdata_mib`, `cache_mib`, `lcd_density`, `skin`, `dalvik_heap`, `opengles_version` (196608: GLES 3.0 from gfxstream over ANGLE), `cpuvulkan_version`, `vulkan`, `virtiowifi`, `wifi`, `first_stage_console` |
| `archive` | expected layout: `system`, `userdata`, `vendor`, `metadata` |
| `board` | `hardware` (`/firmware/android/hardware`), `disk_mmio_base` and `disk_mmio_stride` (`0x...`: slot n of vda..vde is at base + n * stride; `common.inc` has `0xa003600` and `0x200`, the table in docs/architecture.md) |
| `dt_fstab` | `<partition>.<property>` nodes under `/firmware/android/fstab` (API 28) |

Kernel feature tokens: `ashmem binder_devices binderfs bootconfig
bpf_jit_sysctl bpf_jited_len cgroup1_memory cgroup1_cpuset cgroup2_freezer
devicetree_fstab dm_bow dm_crypt dm_default_key dm_linear dm_verity dma_heap
erofs_lz4 ext4 fscrypt fsverity fuse goldfish_address_space goldfish_battery
goldfish_events goldfish_pipe goldfish_sync loop module_sink quota selinux
unicode userfaultfd virtio_console virtio_input vsock` (meanings in
`src/profile.cpp`).

`Profile::validate()` (and `vanimg profiles --check`) checks required keys,
enumerations, the disk order and addresses, the transport keys, known
features and placeholders.

## Boot inputs (`prepare`)

`prepare(<installed dir>, <instance dir>, profiles, settings)` classifies the
image with the profiles it is given (not the classification stored at
install time), refuses an unsupported image with the reason, and writes into
the instance directory:

| File | Contents |
|---|---|
| `initrd.img` | stock `ramdisk.img`, then (with `boot.modules_overlay`) at least 4 zero bytes up to a 4-byte boundary and an uncompressed newc cpio that creates `lib/modules/modules.load` empty, then (with `boot.props = bootconfig`) the bootconfig: `key="value"` lines, NUL padding to a 4-byte total, le32 size, le32 byte-sum checksum, `#BOOTCONFIG\n` |
| `cmdline.txt` | the kernel command line: `kernel.cmdline`, the archive's `kernel_cmdline.txt`, `root=` for `initrd = none`, `cmdline_props`, then `androidboot.*` (cmdline delivery) or the word `bootconfig` |
| `bootconfig.txt` | the bootconfig text (bootconfig delivery) |
| `userdata.img` | empty ext4 (our writer), `userdata_mib` sparse; vold encrypts it in place |
| `cache.img` | empty ext4, volume name `cache` |
| `metadata.img` | sparse copy of `encryptionkey.img` |
| `vendor-placeholder.img` | 1 MiB, only when the archive has no `vendor.img` |
| `instance.json` | `{"format": 1, "serial": "VAN<12 hex>"}`: the instance's serial number, generated at the first prepare and kept |
| `boot.json` | the runtime's input, below |

`system.img` and `vendor.img` are referenced in place, read-only. Instance
data (userdata, cache, metadata) is kept across runs unless `reset_data` is
set; the serial number (`instance.json`) is always kept, so a moved instance
directory keeps its `androidboot.serialno`, and `settings.serial` overrides it
for one run. The runtime adds its own console and memory arguments to the
command line, which must stay below 4096 bytes.

### boot.json

Read it with `BootInputs::load()` (`prepare.hpp`), which checks the format.
Paths are absolute, so the app runs `prepare` before every launch (instance
data is kept). Format 1:

| Key | Type | Contents |
|---|---|---|
| `format` | int | 1 |
| `profile`, `tier` | string, int | profile id (`api37.0`), support tier 1..3 |
| `api_level`, `android` | string | as published (`37.0`), release name (`17`) |
| `image` | object | `dir` (string, the installed image), `package`, `revision` (int), `store_id`, `license` |
| `serial` | string | `androidboot.serialno` |
| `ram_mib` | int | guest RAM |
| `kernel_cmdline` | string | the command line above |
| `initrd` | object or null | `path`, `size`, `ramdisk_size`, `overlay_offset`, `overlay_size`, `bootconfig_offset`, `bootconfig_size` (ints; size 0: absent); null when the kernel mounts `root=` itself |
| `props_delivery` | string | `bootconfig` or `cmdline` |
| `androidboot` | object of strings | `androidboot.<key>` values, sorted by key |
| `qemud_props` | object of strings | properties served on the qemud `boot-properties` service |
| `disks` | array of objects | in slot order vda..vde: `slot`, `role` (`system cache userdata metadata vendor`), `path`, `read_only` (bool), `mmio` (int, the slot's virtio-mmio base from `board.disk_mmio_*`) |
| `device_tree` | object | `hardware` (string), `fstab` (object of strings `<partition>.<property>`, empty without a DT fstab) |
| `transport` | object | `pipe`, `pipe_device`, `adb`, `binder` (strings, values as in the profile), `vsock_guest_cid`, `vsock_host_cid`, `vsock_pipe_port`, `vsock_refused_port`, `adb_port` (ints) |
| `kernel_features` | array of strings | the profile's feature tokens |
| `selinux` | string | `enforcing` or `permissive` |

The ext4 writer makes 4 KiB blocks, 256-byte inodes, one inode per 16 KiB,
flex groups of 16, sparse_super backups without reserved GDT blocks, an empty
jbd2 journal of mke2fs's default size, the root directory and lost+found, with
`has_journal ext_attr dir_index filetype extent 64bit flex_bg sparse_super
large_file huge_file dir_nlink extra_isize metadata_csum`; Android's fs_mgr
adds quota, project, encrypt and verity with tune2fs at mount.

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
vanimg prepare <installed-dir> --out DIR [--ram MiB] [--userdata-size GiB] [--prop k=v]...
vanimg mkext4 <file> <size>
vanimg profiles [--check]
```

The cache is `--cache`, `VAN_IMAGES_CACHE` or `~/.cache/vanimg`; the mirror is
`--mirror` or `VAN_IMAGES_MIRROR`; curl honours `https_proxy`. Every curl call
has a connect timeout and a maximum time. `fetch` resumes a partial download
(`<store>/downloads/*.part`) and verifies size and SHA-1 before installing; a
partial file that is larger than the archive, cannot be resumed or fails
verification is deleted and the archive downloaded once more from the start.
