# pack

Native-code packs: the Mach-O dylib a device generates for hot guest code,
its code signature, and the certificate and provisioning-profile facts the
signer and the renewal check need. A sideloaded app may `dlopen` a dylib in
its container that a certificate of its own provisioning profile signed; the
app signs packs on the device with the user's imported development identity.
This component writes and signs; loading, generation and registration belong
to the runtime, the identity and its key to the app.

Depends on the platform only. No Security.framework and no private key: the
RSA signature comes from the caller's callback (`SecKeyCreateSignature` in the
app). Written from public documentation (Apple's Mach-O reference; TN3125,
TN3126, TN3127, TN3161; RFC 5652, 5280, 8017; X.690; FIPS 180-4) and checked
against the output of Apple's tools; no third-party signer's code was used.

## What this component owns

| Path | Contents |
|---|---|
| `include/van/pack.h` | the C API (`van_pack_*`, `VAN_PACK_API_VERSION` 2) |
| `src/macho.*` | the dylib writer, the export trie, the Mach-O reader |
| `src/sign.*` | CodeDirectory, requirements, CMS SignedData, SuperBlob; `sign_macho`; the signature reader |
| `src/sha256.*`, `src/der.*`, `src/base64.*` | SHA-256 (A64 SHA-256 instructions where compiled for them, else portable), ASN.1 DER writer and BER/DER reader, base64 |
| `src/x509.*`, `src/profile.*`, `src/plist.*` | certificate fields, `embedded.mobileprovision`, XML property lists |
| `src/apple_ca.*`, `data/*.cer` | Apple's public CA certificates (below) |
| `src/native.*` | native-code packs, format 2: the writer (the code's layout), the validating reader, the header comparison |
| `src/probe.*` | the probe dylib: a device's self-check of the whole path |
| `tools/van-pack.cc` | `van-pack`: the library on the command line (tests, a Mac preparing device checks) |
| `tests/` | unit tests (`van_pack_unit_tests`) and the tooling tests |

## The dylib

`macho::write_dylib` makes a thin arm64 `MH_DYLIB` (flags NOUNDEFS,
DYLDLINK, TWOLEVEL, NO_REEXPORTED_DYLIBS) that imports no symbol and needs no
fixup:

- `__TEXT` (r-x, file offset 0): the header, the load commands, `__text`
  (code) and `__const` (read-only tables), 16-byte aligned; `__LINKEDIT`
  (r--): chained fixups (a header and one empty start per segment),
  the export trie, the symbol table (the exports, sorted), the strings;
  both segments 16 KiB aligned in the file and in memory, `__LINKEDIT`
  ending 16-byte aligned.
- Load commands: `LC_SEGMENT_64` x2, `LC_ID_DYLIB` (the install name),
  `LC_DYLD_CHAINED_FIXUPS`, `LC_DYLD_EXPORTS_TRIE`, `LC_SYMTAB`,
  `LC_DYSYMTAB`, `LC_UUID` (from the contents), `LC_BUILD_VERSION` (iOS or
  macOS, no tools), `LC_LOAD_DYLIB /usr/lib/libSystem.B.dylib` (as Apple's
  linker requires of a dylib; nothing is imported from it); at least 16
  bytes free after them for `LC_CODE_SIGNATURE`.
- Code addresses are file offsets (`__TEXT` at 0); exported names carry the
  Mach-O leading underscore.

## The code signature

`sign::sign_macho` (C: `van_pack_sign`) signs a thin arm64 `MH_DYLIB` or
`MH_BUNDLE` in place, as `codesign` does (a main executable, which
`codesign` gives the executable segment flag `CS_EXECSEG_MAIN_BINARY`, is
refused): it appends `LC_CODE_SIGNATURE` when there is none, puts
the signature at the end of `__LINKEDIT` (16-byte aligned), sets
`__LINKEDIT`'s file size and its 16 KiB-rounded memory size, and zero-pads
the reserved space (default: exactly what the signature needs, rounded to
16 bytes; a caller may reserve more). Signing a signed image replaces its
signature. The SuperBlob:

- CodeDirectory, version 0x20400: SHA-256; 16 KiB pages by default
  (`codesign`'s choice for arm64 on iOS and macOS; 4 KiB on request), the
  code limit at the signature; special slots -1 (no Info.plist: zero) and -2
  (the requirements); the identifier, then the Team ID; the executable
  segment (`__TEXT`'s offset and size, flags 0 for a dylib); flags 0x2 for
  ad hoc, 0 for an identity.
- Requirements: ad hoc and test identities none (`fade0c01`, count 0); a
  leaf whose issuer is Apple's WWDR G3 gets Xcode's designated requirement
  `identifier "<id>" and anchor apple generic and certificate leaf[subject.CN]
  = "<CN>" and certificate 1[field.1.2.840.113635.100.6.2.1] /* exists */`,
  nested to the right as `codesign` encodes it (`csreq -b` nests the same
  text to the left).
- CMS (`fade0b01`): empty for ad hoc; for an identity a DER SignedData,
  detached, digest SHA-256, the certificates leaf plus chain in DER order
  (by default Apple's WWDR G3 intermediate and Apple Root CA, matched by the
  leaf's issuer name, no signature verified; a leaf whose issuer is neither
  is refused, so no signature carries a Team ID without its chain; a C++
  caller, `van-pack sign --chain`, may give another chain), one SignerInfo by issuer
  and serial with the signed attributes content type, signing time
  (UTCTime), message digest (SHA-256 of the CodeDirectory),
  1.2.840.113635.100.9.2 (SHA-256 and the full CDHash) and
  1.2.840.113635.100.9.1 (the cdhashes property list with the 20-byte
  CDHash, byte for byte as `codesign` writes it), algorithm
  sha256WithRSAEncryption.
- The signing callback gets the DER of the signed attributes (a SET) and its
  SHA-256, and returns the RSASSA-PKCS1-v1_5 SHA-256 signature, exactly the
  key's size. RSA leaves only.

`codesign -s -` of the same unsigned dylib makes the same file byte for byte
given its reservation for the signature (`pack-codesign-equal`); `openssl
cms -verify` verifies an identity's CMS against the CodeDirectory
(`pack-cms-openssl`). macOS's policy, which iOS's resembles: ad hoc loads in
a process without the hardened runtime, and so does a signature by an
unknown chain without a Team ID; an unknown chain with a Team ID is refused
by `dlopen` ("code signature invalid"; `pack-load-darwin`). Whether iOS
loads a pack signed in the app with the user's development identity is the
device check of `app/README.md` (Native-code probe).

## Certificates and profiles

- `parse_certificate` (C: `van_pack_certificate_*`): subject and issuer
  (CN, OU, O, UID, C, the Name's DER), validity, serial, the RSA modulus
  size, basicConstraints, the SHA-256 of the DER. Apple puts the Team ID into
  the subject's OU. Nothing is verified.
- `parse_profile` (C: `van_pack_profile_*`): the CMS content (DER or BER,
  segmented or not) as a property list: `TeamIdentifier`, `ExpirationDate`,
  `CreationDate`, `DeveloperCertificates` (DER and SHA-256),
  `Entitlements.application-identifier` and `get-task-allow`, `Name`,
  `UUID`; the CMS signature is not verified (iOS did at install). A
  certificate whose SHA-256 is among the profile's may sign packs; its
  `NotAfter` and the profile's `ExpirationDate` bound a pack's life.
- `data/AppleWWDRCAG3.cer` (Apple Worldwide Developer Relations
  Certification Authority G3, SHA-256 `dcf21878…ac91601f`) and
  `data/AppleIncRootCertificate.cer` (Apple Root CA, `b0b1730e…1001f024`):
  Apple's public certificates as apple.com/certificateauthority publishes
  them; the build embeds them (`pack/CMakeLists.txt` generates
  `apple_ca.inc` in the build tree); `pack-unit-x509` checks the
  fingerprints.

## Native-code packs (format 2)

A pack holds native units (`engine/README.md`, Native units) for the code
of guest pages of one image: `van_pack_native_build` makes the unsigned
dylib, `van_pack_sign` signs it, the runtime `dlopen`s it and registers its
units (`runtime/README.md`, Native code). Units are matched by the bytes of
the page, so a pack never holds a guest byte; one image's packs are chosen
by its build fingerprint only, and an image may have several (each adds
pages; a compaction merges them).

- The dylib (The dylib): the units' code in `__TEXT,__text`, a unit's
  hot and cold part each 16-byte aligned, in segments of the units in the
  order the builder was given them (the hottest first) of at most 120 MiB:
  a segment's hot parts, then its cold parts, so the hot code of a pack is
  together and B and BL between a unit's parts reach; the builder links
  each unit's relocations (the B and BL between its parts) and its cold
  entries for where its parts are. In `__TEXT,__const` the header
  (exported as `_van_native_pack`), one 96-byte record per unit sorted by
  index and digest, and the tables (each unit's entry table, then its
  links, its exits and its relocations). Every offset is from the image's
  start (its Mach-O header, where `__TEXT` starts in the file and in
  memory), so nothing needs a fixup: the code is immutable and position
  independent and reads every address-dependent value from data at run
  time.
- A unit given to the builder (`van_pack_unit`) is linked for its cold
  part at `cold_delta` bytes from its hot part (as `van_codegen` makes it:
  right after; as a pack's reader gives it: where it is in that pack), so
  a pack's units can be built into another pack as they were read.
- Header (512 bytes, little endian): `0x00` magic `VANNPACK`; `0x08` format
  (2; a pack of another format is refused, so format 1's packs are made
  again); `0x0c` header size (512); `0x10` the units' `VAN_UNIT_ABI_VERSION`;
  `0x14` their register map; `0x18` the map's hash; `0x20` the CPU
  profile's hash (`van_unit_profile_hash()`); `0x28`-`0x48` `HWCAP`,
  `HWCAP2`, `MIDR`, `CTR_EL0`, `DCZID_EL0` (`cpu_profile.h`); `0x50` the
  creation time (Unix s); `0x58` the pack's sequence number; `0x60` the
  header's own offset; `0x68` the size of `__TEXT`; `0x70` the unit count
  (1 to 2^20); `0x74` flags (0); `0x78` the records' offset (right after
  the header); `0x80`/`0x88` the code area; `0x90`/`0x98` the tables area;
  `0xa0` the signing certificate's SHA-256 (zero: ad hoc); `0xc0` the
  generator's identity (64 bytes) and `0x100` the image's build
  fingerprint (256 bytes), each printable ASCII, NUL-terminated and
  NUL-padded.
- Record (96 bytes): `0x00` the page's `van_code_hash()` over its 1024
  words; `0x08` its digest (`van_unit_digest()`, 16 bytes); `0x18` the hot
  part's offset; `0x20` its size; `0x24`/`0x28`/`0x2c` the counts of links,
  inline-cache slots and exits; `0x30` the entry table's offset (1024
  `s32`: word i enters at hot part + 4 x entry, in either part, 0 = not
  covered); `0x38` the links' offset (`{s32 target, u32 exit}` each, then
  the exits, `{s32 target, u32 mode}` each: `engine.h`'s `van_unit_link`
  and `van_unit_exit`, then the relocations, `u32` word indexes, the hot
  part's words first, increasing); `0x40` the cold part's offset (0: none);
  `0x48` its size; `0x4c` the count of relocations; `0x50`-`0x5f` zero.
- The reader (`van_pack_native_read_file` on a file's bytes before
  `dlopen`, `van_pack_native_read_loaded` on the image `dyld` mapped: its
  Mach-O header from `dladdr`, `__TEXT`'s size from its load commands)
  checks everything before a unit is used: the magic, the format, the
  header's own offset and every area inside `__TEXT`; every record's two
  parts inside the code area at a word, its tables inside the tables area,
  its reserved bytes zero; each unit as the engine checks it (each part of
  whole words, at most 256 KiB; every entry inside a part, at least one;
  every relocation a B or BL into the other part; at most 4096 links,
  inline-cache slots and exits; exits of mode STEP or BLOCK with aligned
  targets; every link naming an exit of mode BLOCK with its target); the
  records strictly sorted (no unit twice); the strings. A refused pack
  gives a reason and nothing else.
- Before `dlopen` a reader needs only the header:
  `van_pack_native_header_offset` finds it from the file's first bytes (the
  Mach-O header and load commands: `__TEXT,__const`'s offset) and
  `van_pack_native_read_header` checks its 512 bytes alone (magic, format,
  sizes, strings, the records' place), so a pack of another image, ABI, CPU
  profile, generator or certificate is set aside without reading its units.
- `van_pack_native_compare` gives the first difference between a pack's
  header and what the running engine, image and identity expect: format,
  unit ABI, map (and its hash), CPU profile (hash, `HWCAP`, `HWCAP2`,
  `MIDR`, `CTR`, `DCZID`), fingerprint, generator, certificate. The
  sequence number, the time and the counts do not count.
- `van_pack_native_set_certificate` rewrites the header's certificate of a
  pack file, so a pack is signed again with a new identity without its
  units being made again (`van_pack_sign` replaces the signature).

## The probe dylib

`van_pack_probe_dylib(platform, seed, text_size, ...)` makes an unsigned
dylib that exports `uint64_t van_pack_probe(uint64_t x)` and `const uint64_t
van_pack_probe_table[4]` (magic `vckprobe`, seed, a, b). The function reads a
and b from the table (`ADRP`/`ADD`/`LDP`), returns `mix(x * a + b)` plus one
for every further 4 KiB of its code, which it runs through (`B` from chunk to
chunk), so a call executes code on every page; `van_pack_probe_expected`
computes the same in C. It names x9-x11 only (`pack-unit-probe` checks that
no instruction names x18 and runs the code in-process on arm64 hosts).

## Build and test

```sh
cmake --workflow --preset check-unit      # pack-unit-* among them
cmake --workflow --preset check-tooling   # pack-cms-openssl; on macOS pack-codesign-equal, pack-load-darwin(-identity)
```

The tests that need OpenSSL take the first `openssl` on `PATH` (then
Homebrew's `openssl@3`) that is OpenSSL, not LibreSSL (macOS's
`/usr/bin/openssl`); without one they are skipped, not passed.

| Test | Suite | Checks |
|---|---|---|
| `pack-unit-sha256` | unit | FIPS 180-4 vectors, streaming, the A64 path against the portable one |
| `pack-unit-der`, `-base64`, `-plist` | unit | encodings, BER forms, malformed input refused |
| `pack-unit-x509`, `-profile` | unit | the bundled Apple certificates' facts and fingerprints, synthetic leaves, Apple's chain by issuer; profiles in DER and segmented BER |
| `pack-unit-macho`, `-trie` | unit | the dylib's structure, alignment, exports, refusals; the trie with shared prefixes |
| `pack-unit-probe` | unit | the expected values, no x18, the code run in this process (arm64) |
| `pack-unit-native` | unit | native-code packs: built and read back (both platforms, unsigned and signed; the hot parts before the cold parts in the order given, the relocations and cold entries linked for where the parts are), every refusal of the writer and of the reader (each header field, format 1, each record field, unsorted records, a bad entry, relocation or link, a link to an exit of mode STEP with its target, cut files), the comparison's order, the certificate field, the C API, a pack's units built again as read (a merge); on arm64 Darwin an ad hoc signed pack loaded with `dlopen`, read where `dyld` mapped it and its units' code called through a branch from the hot to the cold part |
| `pack-unit-sign`, `-cms`, `-capi` | unit | ad hoc and identity signatures' every field, a changed byte of code in 4 KiB and 16 KiB pages, the requirement as `codesign` encodes it (`csreq -b`'s leaves; a fixed encoding), the cdhashes plist, the CMS's structure and attributes (the certificates in DER order, not the order given), refusals (a leaf of no bundled Apple CA without a chain, a main executable), the C API |
| `pack-unit-seckey` | unit (Darwin) | the callback through Security.framework (an in-memory RSA key; message and digest algorithms) verifies with `SecKeyVerifySignature` |
| `pack-codesign-equal` | tooling (Darwin) | equal to `codesign -s -`'s file, `codesign -v`, `-dvvvvvv`'s fields, a changed byte refused; the designated requirement (`van-pack requirement`) through `csreq -t` is Xcode's text |
| `pack-cms-openssl` | tooling (needs OpenSSL; skipped without) | `openssl cms -verify` with a throwaway CA and leaf made at test time; a changed CodeDirectory fails; the attributes, the signing time the one given; a changed byte of code fails `van-pack inspect` |
| `pack-load-darwin` | tooling (Darwin) | `dlopen` and call of ad hoc 4 KiB and 4 MiB probes; a changed byte fails `codesign -v` |
| `pack-load-darwin-identity` | tooling (Darwin; needs OpenSSL, skipped without) | test-identity signed probes: `codesign -v` valid, load without a Team ID, refused with one |

Test identities are made at test time (openssl, or an in-memory SecKey);
no certificate or key of a real identity is in a test, a fixture or a log.

## Limits

Thin arm64 images; one SHA-256 CodeDirectory (no SHA-1 alternate: arm64 never
needs it); no entitlements, Info.plist or resources in a pack's signature; RSA
identities only (Apple Development certificates are RSA 2048); images below
4 GiB.
