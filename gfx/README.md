# gfx

The host renderer behind the graphics pipes. The stock guest's emulation
EGL/GLES (`libEGL_emulation`), gralloc and HWC3 open three goldfish pipe
services on `/dev/goldfish_pipe_dprctd`; `libvan_gfx` serves them with the
gfxstream host renderer:

| Service | Guest protocol | Host side |
|---|---|---|
| `opengles` | `QemuPipeStream`: 4-byte client flags, then renderControl / GLESv1 / GLESv2 packets | one gfxstream `RenderChannel` (and render thread) per connection |
| `GLProcessPipe` | writes the confirm code 100 (4 bytes), reads its 8-byte process id (puid), passes it to `rcSetPuid` | `onGuestGraphicsProcessCreate(puid)`; close = `cleanupProcGLObjects(puid)` |
| `refcount` | one pipe per gralloc buffer, writes the 4-byte color buffer handle, never reads | close = the buffer's last guest reference (`RefCountPipe` feature) |

Every other pipe service is on vsock port 5000 and is not this component's
(`docs/architecture.md`, Virtual hardware).

## Owns

| Path | What |
|---|---|
| `include/van/gfx/van_gfx.h` | the C API the runtime loads with `dlopen()` |
| `src/api.cpp` | API entry points, global state |
| `src/renderer.{h,cpp}` | gfxstream `RenderLib`/`Renderer` setup, features, goldfish_sync, DMA and VM-memory hooks, frames, bounded stop |
| `src/frame_pacing.h` | the frame thread's pacing (frames only after posts, coalesced) and the surface ring's choice |
| `src/present_surface.{h,cpp}` | the surface present path of Apple hosts: the post hook's GPU blit into IOSurfaces |
| `src/gpu_gate.h` | the GPU gate's bookkeeping (The GPU gate) |
| `src/gpu_probe.{h,cpp}` | the GPU probe of Apple hosts: the wait for the GPU at a close, the lost GPU context |
| `src/opengles_pipe.cpp` | the `opengles` service on a `RenderChannel` |
| `src/process_pipe.cpp` | `GLProcessPipe` and `refcount` |
| `src/waker.cpp`, `src/services.h` | delivery of wakes and host closes under the pipe lock; logging |
| `src/png.cpp` | `van_gfx_write_png()` (stored-deflate PNG, no zlib) |
| `source.env` | the pinned gfxstream revision and archive digest |
| `angle.env` | the pinned ANGLE (WebKit's ANGLE subset) for Apple hosts: revision, tree digest, the notices of what it compiles in |
| `moltenvk.env` | the pinned MoltenVK for the renderer's Vulkan on Apple hosts: revision, build settings, the notices of what it contains |
| `third_party/chromium/LICENSE` | Chromium's licence (BSD-3-Clause), unchanged from chromium/src, the notice of the zlib wrapper ANGLE compiles in |
| `cmake/VanGfxPrefix.cmake` | the check of a gfxstream prefix against the checkout's patch sets (gfxstream, ANGLE) |
| `patches/` | our patches to the pinned gfxstream (below), applied by the build script; `patches/apple/` on Apple hosts only; `patches/ios/` for iOS SDKs only; `patches/angle/` to ANGLE |
| `scripts/build-gfxstream.sh` | fetch, verify, patch, build gfxstream into a private prefix (with ANGLE beside it on Apple hosts; `--sdk` for iOS) |
| `scripts/build-angle.sh` | fetch, patch, build ANGLE (Metal) with xcodebuild into a private prefix (macOS; `--sdk` for iOS) |
| `scripts/build-moltenvk.sh` | fetch and build MoltenVK (Metal's private API on) into a private prefix (macOS; `--sdk` for iOS) |
| `src/van_gfx.map`, `src/van_gfx.exp` | the exported symbols (`van_gfx_*`): ELF version script, Mach-O list |
| `tests/` | `gfx-services`, `gfx-frame-pacing`, `gfx-gpu-gate` (unit), `gfx-source-pin`, `gfx-build-script`, `gfx-angle-script`, `gfx-moltenvk-script`, `gfx-prefix-check` (tooling), `gfx-protocol`, `gfx-gles1`, `gfx-read-color-buffer-yuv`, `gfx-vulkan`, `gfx-vulkan-missing`, `gfx-vulkan-without-memory`, `gfx-processes`, `gfx-display`, `gfx-compose`, `gfx-teardown-open`, `gfx-teardown-racing-opens`, `gfx-environment`, `gfx-dma`, `gfx-dma-bounds`, `gfx-dma-buffers`, `gfx-fault-signals`, `gfx-gpu-pause`, `gfx-gpu-refusal`, `gfx-gpu-refusal-teardown`, `gfx-gpu-lost` (integration); `metal_refuse.{h,mm}`: Metal refusing command buffers as iOS does (a test library of macOS) |

Targets: `van_gfx_services` (object library, every host), `van_gfx`
(`libvan_gfx.so` on Linux, `libvan_gfx.dylib` on macOS and iOS, when
`VAN_GFXSTREAM_PREFIX` names a built prefix). No third-party code is in the
repository (only Chromium's licence text); gfxstream and ANGLE are fetched
at build time and patched with `patches/`.

## Integration choice

Own glue on gfxstream's public renderer API (`render-utils/RenderLib.h`,
`Renderer.h`, `RenderChannel.h`), not libva_gfx's aemu shim, because:

- one glue for Linux (B1) and Apple (G1): the API is the same on every host,
  and only the EGL provider (Mesa/NVIDIA here, ANGLE Metal there) and the
  present path differ;
- no aemu: aemu's `AndroidPipe` services, `VmLock` and agents are Apache-2.0
  code the three services do not need, it is hosted only on
  android.googlesource.com (not reachable from the build server), and
  libva_gfx pins it with gfxstream at 2025-03-26 behind patches (gfxstream
  1,037 lines, aemu 77);
- the current gfxstream (GitHub, standalone CMake) builds and runs headless
  on Linux aarch64 as is, and the glue is about 1,400 lines with comments;
  the one patch we carry bounds the guest's DMA (below).

From libva_gfx it keeps the contracts that proved right on the API 37 guest:
the feature set, the waker (renderer threads never take the pipe lock), the
leaked-singleton lifetime, the bounded teardown, and the frame orientation.

## Building

```sh
gfx/scripts/build-gfxstream.sh --work <dir> [--jobs 16]   # -> <dir>/prefix
cmake --preset host -B <build> -DVAN_GFXSTREAM_PREFIX=<dir>/prefix
cmake --build <build> --target van_gfx
```

On macOS ANGLE and MoltenVK come first, and the gfxstream prefix carries
them (MoltenVK is optional: without it the renderer has no Vulkan):

```sh
gfx/scripts/build-angle.sh --work <angle dir> [--source <WebKit checkout>]   # -> <angle dir>/prefix-macosx
gfx/scripts/build-moltenvk.sh --work <mvk dir>                                # -> <mvk dir>/prefix-macosx
gfx/scripts/build-gfxstream.sh --work <dir> --angle <angle dir>/prefix-macosx --moltenvk <mvk dir>/prefix-macosx
cmake --preset host -B <build> -DVAN_GFXSTREAM_PREFIX=<dir>/prefix
```

For an iPhone (on a Mac) the same with the iOS SDK:

```sh
gfx/scripts/build-angle.sh --work <angle dir> --sdk iphoneos      # -> <angle dir>/prefix-iphoneos
gfx/scripts/build-moltenvk.sh --work <mvk dir> --sdk iphoneos     # -> <mvk dir>/prefix-iphoneos
gfx/scripts/build-gfxstream.sh --work <dir> --sdk iphoneos --angle <angle dir>/prefix-iphoneos \
    --moltenvk <mvk dir>/prefix-iphoneos                           # -> <dir>/prefix-iphoneos
cmake --preset ios-device -B <build> -DVAN_ENABLE="devices;gfx" -DVAN_GFXSTREAM_PREFIX=<dir>/prefix-iphoneos
```

and for the iOS Simulator with `--sdk iphonesimulator` (prefixes
`prefix-iphonesimulator`) and the `ios-simulator` preset.

`build-angle.sh` reads `angle.env`, fetches WebKit at that revision
(sparse and shallow: `Source/ThirdParty/ANGLE`, `Configurations`,
`Tools/ccache`; `--source` takes an existing tree), refuses a source whose
files differ from the revision's (`ANGLE_TREE_SHA256`: the SHA-256 of the
`shasum -a 256` lines of every file of those three directories, `.git`
aside, in byte order of the paths; a git checkout must also be at the
revision), applies `patches/angle/*.patch`, and
builds the `ANGLE` scheme with `xcodebuild archive` in a clean environment
(Release, arm64, unsigned, with ANGLE's share-group locks
`ANGLE_ENABLE_SHARE_CONTEXT_LOCK` and `ANGLE_ENABLE_CONTEXT_MUTEX`, which
WebKit leaves off and gfxstream's many render threads in one share group
need; deployment targets macOS 13 and iOS 15, below which WebKit's
configurations add `_LIBCPP_ENABLE_ASSERTIONS`, which Xcode 26 refuses).
It installs `<prefix>/lib/{libEGL,libGLESv2}.dylib`, the headers and
`<prefix>/share/angle/{LICENSE, third_party/<name>/, angle.env, build.env,
patches/}`: `third_party/` holds the notices of `ANGLE_NOTICES` (Licensing),
and `build.env` the commit, the tree digest, where the source came from
(`ANGLE_SOURCE`: `fetched` or `given`), the patch set (`ANGLE_PATCHES`) and
the SDK. A source the build compiles from a `third_party/` directory
outside `ANGLE_THIRD_PARTY_DIRS` (each with its notice) fails the build, as
does a build log that names no compiled source (`xcodebuild`'s `CompileC`
lines; `<work>/build-<sdk>.compiled` lists them). It needs Xcode's Metal
toolchain and runs the `xcodebuild` on `PATH`. `--sdk iphoneos|iphonesimulator` builds the
same scheme for iOS (arm64, the libraries' minimum iOS 15), into
`<work>/prefix-<sdk>`.

`build-moltenvk.sh` reads `moltenvk.env`, fetches KhronosGroup/MoltenVK at
that commit (shallow; a checkout at another commit is refused), runs its
`fetchDependencies` for the SDK (the dependencies at the revisions the
commit's `ExternalRevisions/` names; their clones kept in
`<work>/external-<commit>` for the next SDK, a failed run tried again, at
most 3 times) and its Makefile (`make macos|ios|iossim`) with
`MOLTENVK_SETTINGS`, each in a clean environment, and installs
`<prefix>/lib/libMoltenVK.dylib` (arm64, install name
`@rpath/libMoltenVK.dylib`, signed ad hoc) and
`<prefix>/share/moltenvk/{LICENSE, third_party/<name>/, moltenvk.env,
build.env}` (`MOLTENVK_NOTICES`; `build.env` the commit, version, settings
and `MOLTENVK_SDK`). It refuses a build that links static libraries other
than `MOLTENVK_EXTERNAL_LIBS` (each with its notice) or a library without
Metal's private API (the `setProvokingVertexMode:` selector). The fetch and
each build are bounded (`VAN_GFX_FETCH_TIMEOUT`, default 1800 s;
`VAN_GFX_BUILD_TIMEOUT`); `--check-pin` validates `moltenvk.env` only.

The script reads `source.env`, downloads GitHub's archive of the pinned
commit, checks its SHA-256 and the commit id recorded in the archive,
extracts it once per patch set and applies `patches/*.patch` in name order
(`patch -p1`; on macOS then `patches/apple/*.patch`, and for an iOS SDK
then `patches/ios/*.patch`), builds the `gfxstream_backend` target (CMake,
Ninja, clang when present, `-j` at most 16; on Linux with gfxstream's
bundled X11/xcb headers), and installs into the prefix. `--sdk
iphoneos|iphonesimulator` (on a Mac) cross-compiles for iOS arm64 with
CMake's iOS support and Apple's clang for that SDK, deployment target 17.4
(the application's), into `build-<type>-<sdk>-p<patches>/` and
`<work>/prefix-<sdk>`; its `--angle` must be ANGLE built for the same SDK
(`ANGLE_SDK` of its `build.env`; a macOS prefix may lack the key), and its
`--moltenvk` MoltenVK built for the same SDK (`MOLTENVK_SDK`):

```text
<prefix>/lib/libgfxstream_backend.so (Linux), libgfxstream_backend.dylib (macOS, iOS)
<prefix>/lib/libGLESv2.dylib (Apple hosts, --angle: ANGLE, which also implements EGL)
<prefix>/include/render-utils/, <prefix>/include/gfxstream/host/features.h
<prefix>/share/gfxstream/{LICENSE, third_party/<name>/LICENSE*, source.env, build.env, patches/}
<prefix>/share/angle/{LICENSE, third_party/<name>/, build.env} (Apple hosts, --angle)
<prefix>/lib/libMoltenVK.dylib, <prefix>/share/moltenvk/{LICENSE, third_party/<name>/, build.env}
                                                    (Apple hosts, --moltenvk)
```

`build.env` records the patch set (`GFXSTREAM_PATCHES`: the first 12 hex
digits of the SHA-256 of the patches' SHA-256 lines, in name order, on
macOS followed by those of `patches/apple/`, for iOS then by those of
`patches/ios/`) and the SDK (`GFXSTREAM_SDK`: `linux`, `macosx`,
`iphoneos`, `iphonesimulator`); CMake builds `libvan_gfx` (on iOS too:
`libvan_gfx.dylib` of the `ios-device` preset)
only on a prefix built for the platform's SDK (`GFXSTREAM_SDK`, and on
Apple platforms ANGLE's `ANGLE_SDK`: `iphoneos` for `ios`,
`iphonesimulator` for `ios-simulator`, which share a patch set; `macosx`
for `macos` and `linux` for `linux`, or for these two no key, as in
prefixes from before it) with the patch set of the checkout and, on
Apple platforms, with ANGLE and its notices in it whose `ANGLE_PATCHES`
(`share/angle/build.env`, the same kind of id of `patches/angle/*.patch`)
is the checkout's, and, where the prefix has MoltenVK, with its notices and
for the platform's SDK (`MOLTENVK_SDK`) (`cmake/VanGfxPrefix.cmake`), and
otherwise warns that the prefix needs rebuilding.

### Patches

- `0001-bound-guest-dma.patch` (Apache-2.0, as the files it changes): the
  DMA lookup (`gfxstream_dma_ops.get_host_addr`,
  `IOStream::getDmaForReading`) takes the size of the access and answers
  NULL unless guest memory backs all of it; `rcUpdateColorBufferDMA` and
  `rcReadColorBufferDMA` look up `pixels_size` bytes (decoder and its
  generator) and fail on NULL; the update reads at most `pixels_size`
  bytes (width x height x bytes per pixel, or the YUV planes the converter
  uploads), the read checks its size in 64 bits and is no larger than the
  color buffer; `glMapBufferRangeDMA` / `glUnmapBufferDMA` look up their
  `length`. Without it a guest process that opens `opengles` could make
  the renderer read and write host memory past its block.
- `0002-fence-sync-lifetime.patch` (Apache-2.0): an `EmulatedEglFenceSync`
  (a guest `EGLSyncKHR` on the host) lives until its last reference goes:
  every user of its handle takes one under the fence registry's lock
  (`acquireFromHandle()`, refused for a fence being destroyed; the
  destructor's removal from the registry waits for that lock) and drops it
  with `decRef()`, an atomic decrement (`rcClientWaitSyncKHR`,
  `rcWaitSyncKHR`, `rcIsSyncSignaled`, `rcDestroySyncKHR`, and
  `rcTriggerWait` / `asyncWaitForGpuWithCb`, whose reference the sync
  thread's wait drops at its end); the guest's reference is dropped once,
  by `rcDestroySyncKHR` or, for a fence destroyed when signaled, by the
  timeline's sweep 16 steps after a native fence's creation, whichever
  comes first (`releaseGuestRef()`); the timeline's own reference keeps a
  native fence alive until the sweep drops it. Without it the guest's
  reference of a native fence destroyed when signaled was dropped twice
  (the guest's `eglDestroySyncKHR` after duplicating the fd, then the
  sweep) when a wait for it was queued for the driver lock behind the sync
  thread's wait for a slow fence (llvmpipe under load): the fence was
  freed under the wait, whose `decRef()` then decremented the free-list
  pointer of the freed heap chunk, and a later allocation crashed the
  kernel process (`SIGSEGV` in `malloc_consolidate()` on a render thread,
  in 2 of 60 Android boots on the build server).
- `0003-composition-flag-past-output.patch` (Apache-2.0): `rcCreateSyncKHR`
  no longer sets the composition-fence flag through the address of its
  output cast to a fence (one byte past its 16 bytes of output, at times
  past the end of the render channel's write buffer); no fence is marked
  for vsync-gated signaling, as none was before.
- `0004-post-host-composition.patch` (Apache-2.0): host composition
  (`rcCompose`, `rcComposeAsync`, versions 1 and 2) posts the composed
  target of display 0 once the composition finished, as a guest
  `rcFBPost` of it would (post hook, readback, `FrameReady`); the
  `WithoutPost` variants do not post, and a failed post fails `rcCompose`
  (the composed frame is dropped; logged for the 1st, 2nd, 4th, 8th ...
  failure). Without it the standalone build (no `CONFIG_AEMU`) composed
  and showed nothing. The guest's compose buffer is refused (the call is
  not made; `rcCompose` answers 0) before anything reads it unless the
  packet carries every byte its `bufferSize` declares and the buffer's own
  size stays inside the packet (the decoder generator's new attrib flag
  `refuse_short_buffers` on the four `rcCompose*` calls: generator and
  generated decoder), and unless it holds its header and its `numLayers`
  layers (version 1 or 2). Without these checks the decoder passed the
  guest's `bufferSize` as it was and the renderer copied that many bytes
  and read the layers from host heap past the packet.
- `0005-gl-string-without-answer.patch` (Apache-2.0): `rcGetGLString`
  of a name the current context's translator does not answer (it returns
  NULL) answers an empty string: the GLES 1 translator's
  `GL_SHADING_LANGUAGE_VERSION`, which the guest's GLESv1 library asks the
  host for when an app on an ES 1 context asks for it, and any unknown
  name on any context; the context keeps the translator's
  `GL_INVALID_ENUM`. Without it `EmulationGl::getGlString()` copied the
  NULL into a string and the render thread faulted: the process ended
  (Linux), or the fault repeated at 100 % CPU with nothing reported and
  the guest's call never returned (`van-run` on macOS, as a thread with
  the fault signals blocked does).
- `0006-fault-signals-as-inherited.patch` (Apache-2.0): the threads of
  gfxstream's `Thread` class (`ThreadFlags::MaskSignals`, its default: the
  render threads and the sync thread; the render window's thread, unused
  here) block every signal at their start but those of the synchronous
  fault signals (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP) that the thread
  that started them left unblocked, so they and the threads they start
  (ANGLE's too) keep the runtime's choice (runtime/README.md, Lifecycle,
  threads and signals). Without it they blocked those too: a fault there
  ran no handler, so the runtime's report was missing, and on Darwin the
  thread took the fault again for ever (100 % CPU, the guest's call never
  answered; on Linux the process ended).
- `0007-tex-image-size-from-the-translator.patch` (Apache-2.0): the
  translator's `glGetTexImage` on a driver without one (a GLES driver),
  which reads the texture through a framebuffer, takes the level's size
  from its own record of the texture's level 0 instead of asking the
  driver with `glGetTexLevelParameteriv` (OpenGL ES 3.1); it asks the
  driver only for a texture it has no size of, and reads nothing without
  a size. Without it ANGLE's Metal back end (ES 3.0) refused the query and
  nothing was read: a YUV color buffer's planes, which the renderer reads
  this way for `rcReadColorBufferYUV` and for the copy into the color
  buffer's Vulkan image, came back as zeros, so a video decoded into a
  SurfaceTexture and drawn by the guest's ANGLE on Vulkan was one flat
  colour.
- `0008-ycbcr-of-goldfish-gralloc-as-bt601-limited.patch` (Apache-2.0):
  `vkCreateSamplerYcbcrConversion` of a guest on goldfish gralloc (the
  renderer's `GOLDFISH_GRALLOC`) turns a conversion of a 4:2:0 YUV format
  (`G8_B8_R8_3PLANE_420`, `G8_B8R8_2PLANE_420`, `G10X6_B10X6R10X6_2PLANE_420`)
  with BT.709 and full range into BT.601 and limited range, the convention
  of the renderer's YUV color buffers (`YUVConverter`'s default, the Vulkan
  compositor's conversion); other conversions pass as they are, and the
  first one turned is logged (info). The image's guest Vulkan driver
  (`vulkan.ranchu`) suggests a buffer's model and range from its dataspace,
  which goldfish gralloc's helper does not know (UNKNOWN, taken as sRGB):
  it suggests BT.709 full range for every YUV buffer, whatever the decoder
  tagged (BT.601 limited range, dataspace `0x10C40000`, for a stream without
  colour information). Without it a video drawn by the guest's ANGLE on
  Vulkan as a SurfaceTexture's read white as 235 and red as (255,36,10),
  while the emulation GLES drew it as sent. The host cannot tell that
  fallback from a request the guest meant, so a guest app that asks for
  BT.709 full range itself, and a stream whose bitstream tags it full
  range, get BT.601 limited range too (the emulation GLES draws such a
  stream that way already: `YUVConverter` has no BT.709 full-range path).
- `apple/0001-angle-next-to-the-renderer.patch` (Apache-2.0; Apple hosts
  only, its code is under `__APPLE__`), after the author's earlier
  libva_gfx: EGL and GLES come from ANGLE's `libGLESv2.dylib` (which
  implements EGL and exports `eglFoo` as `EGL_Foo`; ANGLE's `libEGL` loader
  looks for a `GLESv2.framework`), found first in the directory of the
  image that holds the renderer; the display is ANGLE's Metal backend
  (`EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE`; WebKit's ANGLE defaults to its
  OpenGL backend on macOS, which iOS lacks) unless `ANGLE_DEFAULT_PLATFORM`
  names one; the GL library resolves only its own symbols (`dlsym()` of
  its handle also finds names of the images it depends on, and a GL
  function ANGLE lacks, such as `glGetTexImage`, would bind to the
  system's desktop OpenGL and crash).
- `apple/0002-post-texture-hook.patch` (Apache-2.0; Apple hosts only),
  after the author's earlier libva_gfx: `FrameBuffer::Impl::postImpl()`
  calls the hook set with `gfxstream_set_post_texture_hook()` on the
  posting thread, with the FrameBuffer lock held, its pbuffer helper
  context current and the color buffer's sync waited, with the posted
  color buffer's texture as ANGLE names it (the translator's
  `glGetGlobalTexName`) and its size (Frames).
- `apple/0003-gpu-gate.patch` (Apache-2.0; Apple hosts only): the GPU
  gate's hooks (`host/gpu_gate.h`, `gfxstream_set_gpu_gate(enter, leave,
  ctx)`): gfxstream's threads call `enter(ctx, user)` before GPU work of
  theirs starts, at a point where they hold none of its locks, and
  `leave(ctx, user)` after it; `enter` may wait. The users: 0 a render
  thread's batch of the guest's commands (after the stream's read, before
  the decoders), 1 a render thread's end (its contexts unbound and
  destroyed, before `setFinished()`, so a join of a finished thread never
  waits for the gate), 2 the post worker's posts, viewports, compositions,
  clears and screenshots (not its block or exit), 3 the process cleanup's
  GL objects (after its wait for the process's render threads, before the
  FrameBuffer's lock). No gate: unchanged.
- `apple/0004-post-worker-thread.patch` (Apache-2.0; Apple hosts only):
  the post worker runs its tasks (host composition, clear, viewport) on
  its own thread with its pbuffer context, as on Linux, inside the GPU
  gate's user 2 (`apple/0003`); they went to the emulator's UI thread
  runner, whose default without the emulator drops them, so a guest's
  `rcCompose` waited forever and its render thread hung.
- `ios/0001-host-renderer-for-ios.patch` (Apache-2.0; iOS builds only,
  after the Apple ones): the backend builds for iOS, which has no AppKit,
  IOKit, libproc or desktop OpenGL: the executable's path from
  `_NSGetExecutablePath()`, no disk kind, the EGL translator's host engine
  is its EGL one (ANGLE) with the window functions for a `CALayer` or
  `UIView` (`ios_native.mm`) and no host video frames, no native
  sub-windows (the host presents the IOSurfaces), UIKit, QuartzCore and
  IOSurface linked, and every symbol resolved at link time (no flat
  namespace). macOS builds are unchanged.
- `apple/0005-vulkan-on-moltenvk.patch` (Apache-2.0; Apple hosts only):
  `gfxstream_set_vulkan_library(path)` names the library the renderer's
  Vulkan loads, MoltenVK itself (no loader): the dispatch loads it alone and
  reads or writes no environment variable (no ICD, loader, layer or
  `MVK_CONFIG_*` setting; MoltenVK's configuration is compiled in), and
  takes gfxstream's MoltenVK path (`VK_KHR_portability_subset`,
  `VK_EXT_metal_objects`, Metal external memory);
  `gfxstream_get_vulkan_device(name, size)` says whether the renderer has
  Vulkan and names the device; a Vulkan emulation that cannot be created
  leaves the renderer GLES-only (the guest is not offered
  `ANDROID_EMU_vulkan`) instead of failing it, as the emulator does; a
  direct-mapped `VkDeviceMemory` (host memory shown to the guest) is
  unmapped from the guest through the VM operations before the host frees
  it, also where gfxstream left the unmap to the guest's freeing of its
  address-space block (a guest that kept the block reached freed host
  memory).
- `angle/0001-metal-wait-for-committed-buffers-only.patch` (BSD-3-Clause,
  as the ANGLE file), from libva_gfx: before a CPU access ANGLE's Metal
  command queue waits only for committed command buffers up to the
  resource's serial, not for the first listed ones, which another context
  may still be recording while it waits for this one under the share-group
  lock.
- `angle/0002-metal-serial-complete-when-its-buffer-completed.patch`
  (BSD-3-Clause, as the ANGLE files): a command buffer's serial counts as
  complete once that buffer completed, not once any buffer with a higher
  serial did. The contexts of a share group make their buffers (and get
  their serials) in one order and commit them in another; the queue now
  lists each buffer until it completes and records its commit: a resource
  is in use while the last buffer that used it has not completed or a
  committed buffer with a lower serial runs, has pending work while that
  buffer is not committed, and a sync of a buffer is signaled once it
  completed. Without it a context's open buffer counted as complete when
  another context's newer one completed, so its `glReadPixels` neither
  flushed nor waited and read the texture as it was before: a video drawn
  as a SurfaceTexture's by the guest's emulation GLES read back black for
  its first 14 frames (until the context's 16th render pass flushed its
  buffer), while the renderer's helper context finished each frame's YUV
  conversion.

The download, the configure and the build are bounded
(`VAN_GFX_FETCH_TIMEOUT`, `VAN_GFX_CONFIGURE_TIMEOUT`,
`VAN_GFX_BUILD_TIMEOUT`); `--jobs` defaults to the CPU count and is capped
at 16. `--check-pin` validates `source.env` only (`build-angle.sh
--check-pin`: `angle.env`). Linux, macOS, iOS and the iOS Simulator
(`--sdk iphonesimulator` for both scripts, the `ios-simulator` preset;
ANGLE then renders on the Mac's GPU). `libvan_gfx`
exports `van_gfx_*` only (version script; on macOS an exported symbols
list), links `libgfxstream_backend` through its RUNPATH, and is built with
`van_target_defaults`.

## Runtime interface

```c
void *h = dlopen("libvan_gfx.so", RTLD_NOW | RTLD_LOCAL);
VanGfxConfig c = {sizeof c, VAN_GFX_ABI_VERSION, w, h, dpi, hz, api, ...};
((VanGfxInitFn)dlsym(h, "van_gfx_init"))(&c);                 /* 0 or -1 */
((VanGfxRegisterPipeServicesFn)dlsym(h, "van_gfx_register_pipe_services"))();
VanGfxInfo i = {sizeof i}; ((VanGfxGetInfoFn)dlsym(h, "van_gfx_get_info"))(&i);
/* bootconfig: androidboot.opengles.version = i.opengles_version */
...
/* between guests: the next guest's display */
((VanGfxSetDisplayFn)dlsym(h, "van_gfx_set_display"))(w2, h2, dpi2);
((VanGfxTeardownFn)dlsym(h, "van_gfx_teardown"))(5000);       /* bounded */
```

`VanGfxConfig` carries everything the renderer needs from the board:

| Field | From | Notes |
|---|---|---|
| `display_width/height/dpi`, `refresh_hz` | image profile, skin | `rcGetFBParam` and the HWC display config (`FB_FPS` is fixed at 60 by gfxstream) |
| `guest_api_level` | profile | |
| `pipe` | devices' pipe core | `add_type` = `android_pipe_add_type`, `host_close` / `host_signal_wake` = `android_pipe_host_close` / `_signal_wake`, `lock` / `unlock` = `PipeCore::global().lock()` / `unlock()` |
| `sync` | `goldfish::GoldfishSync` | `create_timeline`, `create_fence`, `timeline_inc`, `destroy_timeline`, `register_trigger_wait` (an `fn` of NULL unregisters); all NULL: no native sync |
| `dma_host_addr` | `goldfish::GoldfishAddressSpace::host_range(gpa, size)` | `(opaque, gpa, size)`: the host address of `size` bytes, NULL unless one allocation backs them all; `rcUpdateColorBufferDMA` / `rcReadColorBufferDMA` (and `glMapBufferRangeDMA` / `glUnmapBufferDMA`) read and write the guest's goldfish_address_space memory in place (mapper.ranchu's CPU copies of GPU buffers), never more than `size` bytes (`patches/`); gfxstream's `lookup_user_memory` (no size, unused at the pin) answers NULL |
| `shared_slots` | 1 when the board has goldfish_address_space (its shared-slots sub-device) | with `dma_host_addr`: `GlDirectMem` and `HasSharedSlotsHostMemoryAllocator` on, so the guest gets `ANDROID_EMU_read_color_buffer_dma` and gralloc allocates from shared slots |
| `map_user_memory`, `unmap_user_memory` | `goldfish::GoldfishAddressSpace::map_user_memory()` / `unmap_user_memory()` | gfxstream's VM operations: the renderer's own memory shown to the guest at a guest-physical address the guest reserved (Vulkan's `vkMapMemoryIntoAddressSpaceGOOGLE`; nothing calls them with Vulkan off) |
| `present` | runtime | RGBA frames read back (Frames); NULL: none |
| `present_surface` | runtime (Apple hosts) | IOSurface frames, no CPU copy (Frames); NULL: none; ignored elsewhere |
| `vulkan_library` | runtime (Apple hosts) | the renderer's Vulkan library (Vulkan): a path, or a file name beside `libgfxstream_backend`; NULL: no Vulkan; ignored elsewhere (logged) |
| `feature_overrides`, `log`, `min_log_level` | runtime | `VAN_GFX_FEATURES` (environment) is applied after `feature_overrides` |

Rules:

- One renderer per process. `van_gfx_init()` before the guest runs;
  `van_gfx_register_pipe_services()` after it. After `van_gfx_teardown()` no
  renderer can be created again in that process (gfxstream's and ANGLE's
  process-wide state is set up once).
- Between guests, with none of their connections open (the pipe counts of
  `van_gfx_get_info()` 0; refused otherwise),
  `van_gfx_set_display(width, height, dpi)` gives the renderer the next
  guest's display: gfxstream's display config 0 (what `rcGetFBParam` and
  the guest's HWC read) with its size and density, the active config
  (the framebuffer's size, display 0's pose) and the size of the readback
  (`present`, `van_gfx_read_screen()`); the surfaces follow the posted
  color buffers' size by themselves. The renderer, its threads and its
  surfaces stay.
- `van_gfx_update_color_buffer(handle, width, height, i420, size)` (optional,
  by `dlsym()`) writes a host video decoder's picture, tight I420, into the
  guest's YUV_420_888 color buffer (the image's `c2.goldfish` decoders on
  the host's decoders, services/README.md, Host media codecs) through
  gfxstream's bounded update of the guest's `rcUpdateColorBufferDMA`
  (`FrameBuffer::updateColorBufferDma`, patch 0001), which converts it as
  the guest's own YUV uploads and reads at most `size` bytes: a color
  buffer whose format needs more for width x height (any RGB format, YV12
  with padded strides, P010) or an unknown handle is refused (-1) with
  nothing read. The guest picks the handle and the size, so the call does
  no more than the guest's own bounded upload of that many bytes could;
  any thread but the library's callbacks, without the pipe lock,
  serialised with the readbacks.
- Environment: on Linux `van_gfx_init()` sets `ANDROID_EMU_HEADLESS=1`
  unless it is already 1, and `EGL_PLATFORM=surfaceless` unless
  `EGL_PLATFORM` is set. `setenv()` races `getenv()` on other threads: call
  it before other threads run, or set both first and the library writes
  nothing. On Apple hosts it does not write the environment.
- Service callbacks run with the pipe lock held and never block (a full or
  empty channel answers `PIPE_ERROR_AGAIN`, then `wakeOn()`).
- Wakes and host closes for the guest come from inside a callback (same
  thread, lock held) or from the library's waker thread, which takes the pipe
  lock. Renderer threads never take it. A closed pipe never receives a wake.
- `sync`, `dma_host_addr`, `map_user_memory`, `unmap_user_memory`,
  `present`, `present_surface` and `log` run on renderer threads without the pipe lock; they
  must not block on the guest (an unmap waits at most for the engine's
  current run, runtime/README.md). `create_timeline`
  and `create_fence` may wait for the guest's reply (goldfish_sync bounds it),
  so the guest must keep running while they wait.
- `van_gfx_teardown(timeout_ms)`: call it without the pipe lock. It refuses
  new connections, stops every channel (the guest's open pipes are closed
  from the host and then fail with `PIPE_ERROR_IO`), joins the render
  threads, destroys the renderer and stops the waker, all within the
  timeout; on timeout it returns -1 and leaves the stuck threads. It stops
  the renderer on a thread of its own (the bound), which inherits the
  caller's signal mask. The guest's later closes are still served.
  Idempotent.
- Nothing runs from static destructors; global state is never freed.

### Frames

Color buffers keep Android's layout: row 0 is the top of the screen (a GL
draw to the bottom-left quadrant lands in the lower rows). Frames come only
after guest posts (`rcFBPost`, or `rcCompose` / `rcComposeAsync`, whose
composed target of display 0 is posted when the composition finished:
`patches/0004`): gfxstream's `FrameReady` event
wakes the library's frame thread (`src/frame_pacing.h`), which hands out the
latest frame; posts made meanwhile coalesce into the next one, the last
post is always presented, and without posts nothing is presented (no
timer). The guest's vsync stays at `refresh_hz` (60).

- Surfaces (`present_surface`, Apple hosts; `src/present_surface.cpp`,
  after the author's earlier libva_gfx): the post hook
  (`patches/apple/0002-post-texture-hook.patch`) blits the posted color
  buffer's ANGLE texture on the posting thread, with ANGLE's own calls on
  the current context and every binding it changes restored, into one of
  three IOSurfaces of the color buffer's size (BGRA8, `'BGRA'`, row 0 =
  top) bound as ANGLE pbuffers (`EGL_ANGLE_iosurface_client_buffer`), and
  waits for the GPU (`glFinish`); the frame thread then passes the surface
  and the number of posts that reached a surface. The next post goes to
  the surface after the last one that is not in use (`IOSurfaceIsInUse()`;
  a host that shows a surface increments its use count), never to the last
  one, and to the one after the last when all others are in use. No pixel
  passes through the CPU. A post of another size (the next guest's
  display) releases the three surfaces and makes them anew at that size;
  the library retains the surface it passes until `present_surface`
  returns, and a host that keeps one retains it.
- Readback (`present`): RGBA8 frames of display size, row 0 = top: the
  frame thread reads the last posted color buffer synchronously after the
  surface. `van_gfx_read_screen()` does the same read on demand
  (screenshots). `van_gfx_write_png()` writes a frame as PNG.

### The GPU gate

An iOS application in the background may not submit GPU work: Metal
refuses its command buffers (`MTLCommandBufferErrorNotPermitted`), and
ANGLE counts a refused buffer as completed although nothing of it ran, its
fence signals included. A later GPU wait for such a fence (`glWaitSync`:
the translator's wait for an EGL image's fence, `eglWaitImageFenceANDROID`,
`rcWaitSyncKHR`) hangs the GPU, Metal times the buffer out and then ignores
the process's submissions, and ANGLE's Metal device is lost for the
process (it cannot be restored). The gate keeps the guest's GPU work away
from Metal while the host may not submit (Apple hosts; `van_gfx.h`,
optional by `dlsym()`):

- `van_gfx_set_gpu_paused(1, timeout_ms)` closes it: render threads take
  no further batch of the guest's commands (they wait at the batch's
  start, holding no lock of gfxstream's: the guest's pipes fill and answer
  `PIPE_ERROR_AGAIN`), a render thread's end waits, the post worker waits
  once no render thread is inside (a render thread inside may wait for the
  composition it asked for), the process cleanup's GL part waits; the
  library's own GPU users (`van_gfx_read_screen()`,
  `van_gfx_update_color_buffer()`, the readback for `present`) are refused
  (-1, counted) instead of waiting. It waits at most `timeout_ms` (0: 2000)
  for what passed the gate to leave it, then for the GPU to finish what
  was committed: the probe's clear and `glFinish` (ANGLE has one Metal
  queue per display, so the probe's buffer completes after every buffer
  committed before it). 0 when both happened in time (also before
  anything rendered, and, logged as `gpu: the gate is closed ... but the
  probe has no context: the GPU was not waited for`, while the probe has
  no context), `VAN_GFX_GPU_E_BUSY` when the gate is closed but the bound
  passed first (logged), -1 without a renderer or on a host without the
  gate.
- `van_gfx_set_gpu_paused(0, 0)` opens it: the waiting threads go on and
  the probe checks the GPU context at once.
- The probe (`src/gpu_probe.cpp`): a 1x1 pbuffer context of the library's
  own on the renderer's display (taken from the first render thread that
  passes the gate; a context that cannot be made is tried again each
  second, its first failure and each minute's logged), with
  `EGL_LOSE_CONTEXT_ON_RESET`, current on a thread of its own. Without it
  the closes do not wait for the GPU and no loss is found. It checks `glGetGraphicsResetStatusEXT` (and
  `GL_CONTEXT_LOST`) each second and after each close and open. A reset is
  a lost GPU context for the process: `van_gfx_get_gpu_state()` says
  `lost` with the reason, and the callback of
  `van_gfx_set_gpu_lost_callback()` runs once, on the probe's thread (at
  once on the caller's for a callback set afterwards).
- `van_gfx_get_gpu_state()`: whether the host has the gate, closed, lost,
  inside and waiting now, closes, waits at the gate, refusals, the last
  close's time and result, whether the probe has its context (`probe`),
  the probe's checks.
- Calls are serialized, from any thread but the library's callbacks,
  without the pipe lock. `van_gfx_teardown()` opens the gate for good
  (the renderer's threads must reach their end) and stops the probe.

The runtime closes the gate through `van_vm_gpu_pause()` (runtime/README.md,
The in-process guest), the app before its scene leaves the foreground
(app/README.md, Background).

What the Mac's tests show (Metal refusing as iOS does, `metal_refuse.mm`):
the batch gate (kind 0) and the render thread's end (kind 1) each keep
command buffers from Metal that reach it without them (`gfx-gpu-refusal`,
`gfx-gpu-refusal-teardown`), and the close's wait for the GPU returns only
after work already committed has finished (`gfx-gpu-pause`). The process
cleanup (kind 3) is held at the closed gate (counted), but on the Mac it
commits no command buffer even without the gate: defence no test shows to
be needed. Host composition's GPU work is the post worker's (kind 2,
`apple/0004`: the composition on its thread) and the render thread's that
asked for it (kind 0: the post of the composed target, its hook and
readback): no composition reaches Metal while closed in `gfx-gpu-refusal`
(every other round of its load composes), and one in a batch that a close
finds inside is composed and posted before the close returns
(`gfx-gpu-pause`). Whether iOS also fails buffers already committed when
the app goes to the background is not known.

## Renderer configuration

- gfxstream's "indirect" renderer (`SELECTED_RENDERER_ANGLE_INDIRECT`): EGL
  on EGL over a GLES driver. The `HOST` selection means desktop GL and makes
  core-profile contexts, which a GLES driver rejects.
- Linux: `ANDROID_EMU_HEADLESS=1` (gfxstream opens no X display) and
  `EGL_PLATFORM=surfaceless` unless already set (Rules); the glvnd vendor
  decides the driver (`__EGL_VENDOR_LIBRARY_FILENAMES`): Mesa llvmpipe (the
  default for tests: CPU, deterministic) or the NVIDIA EGL device.
- macOS: ANGLE on Metal from the prefix (`patches/apple/`), headless (no
  window: pbuffers and the readback); `GL_RENDERER` reads `ANGLE (Apple,
  ANGLE Metal Renderer: <GPU>, ...)`.
- Vulkan only with `vulkan_library` (Vulkan, below); otherwise GLES only.
  The guest's GLES version is the dispatch maximum
  (`van_gfx_get_info().opengles_version`: 3.1 = 196609 on llvmpipe and NVIDIA
  at the pinned revision, 3.0 = 196608 on ANGLE Metal, whose Metal back
  end's `kMaxSupportedGLVersion` is 3.0 at the pinned revision (and on
  ANGLE main as of 2026-11); the guest sees
  `ANDROID_EMU_gles_max_version_3_0` and its EGL refuses an ES 3.1 context
  with `EGL_BAD_CONFIG`). On ES 3.0 Android's WebView 143 to 145 ends an
  app's process when a page asks for a WebGPU adapter (its in-process GPU
  thread asks for ES 3.1 and aborts in `gl_version_info.cc`; fixed in
  Chromium M146); the runtime's workaround is a guest setting, WebView's
  command-line file with WebGPU off (runtime/README.md, Guest settings),
  not a renderer change: a 3.1 claim on a 3.0 context would give every
  guest context wrong limits. ES 3.1 reaches the guest through Vulkan
  instead (Vulkan, below).
- Features (`src/renderer.cpp`): on: `EglOnEgl`, `Surfaceless` (Linux),
  `GlesDynamicVersion`, `HostComposition`, `HwcMultiConfigs`, `RefCountPipe`,
  `YuvCache`, `GlAsyncSwap` (with goldfish_sync), `GlDirectMem` and
  `HasSharedSlotsHostMemoryAllocator` (with `shared_slots` and
  `dma_host_addr`: they make `ANDROID_EMU_read_color_buffer_dma`, which
  mapper.ranchu requires for CPU reads of GPU buffers, `screencap` among
  them). With Vulkan (`vulkan_library`, shared slots, DMA and the renderer
  memory hooks): `Vulkan` and what the stock image's driver negotiates
  (`VulkanNullOptionalStrings`, `VulkanIgnoredHandles`,
  `VulkanQueueSubmitWithCommands`, `VulkanBatchedDescriptorSetUpdate`,
  `VulkanVirtualQueue`). Off: `GlDma`, `GlDma2`, virtio-gpu features,
  `Yuv420888ToNv21`, `GlPipeChecksum`, `NoDelayCloseColorBuffer`. The guest
  sees `ANDROID_EMU_native_sync_v2` only (v3/v4 need `HOST`), host
  composition v1/v2, YUV cache, HWC multi-configs, color transform, power
  mode, `gles_max_version_3_1` (`_3_0` on ANGLE Metal), and with shared slots direct memory, the
  shared-slots allocator and read color buffer DMA.
  `VanGfxInfo.read_color_buffer_dma` says whether the guest is offered it
  (an override can turn it off), `VanGfxInfo.vulkan` whether the guest is
  offered Vulkan (`vulkan_device`: the device's name).

## Vulkan

Games that need more than OpenGL ES 3.0 get Vulkan and, through the
image's own ANGLE on it, OpenGL ES 3.1 (the image's `libEGL_emulation`
refuses `EGL_CONTEXT_FLAGS_KHR`, which Unreal Engine 4 passes to every
context, and ANGLE's Metal back end stops at ES 3.0, at ANGLE main too):

- The renderer's Vulkan runs on MoltenVK (`moltenvk.env`: v1.4.2 with
  Metal's private API, which gives `VK_EXT_provoking_vertex`; without it the
  guest's ANGLE stops at ES 2.0), loaded from `vulkan_library`
  (`apple/0005`). The guest's driver (`vulkan.ranchu`, its bootconfig's
  `hardware.vulkan=ranchu`) gets Vulkan 1.4 (`Goldfish GFXStream (<GPU>)`);
  its host-visible memory is the renderer's, shown to the guest at a
  guest-physical address through `map_user_memory` (one coherent memory
  type; on 16 KiB host pages).
- GL stays ANGLE on Metal: the compositor and the guest's emulation GLES.
  A color buffer gets a Vulkan image beside its GL texture; pixels pass
  between them through the CPU (no memory sharing between MoltenVK and
  ANGLE's Metal back end here): what the GL side was given (an upload, a
  host video decoder's picture, a frame the emulation GLES swapped) is
  copied into the Vulkan image when guest Vulkan work that uses the image
  is submitted or the image is imported; a YUV color buffer's planes
  (a video's buffers, sampled by the guest's ANGLE as an external
  texture) are read back for that through the translator
  (`patches/0007`), and the guest's sampler conversion of them is BT.601
  limited range, as the emulation GLES converts them (`patches/0008`).
- The guest's OpenGL ES 3.1: the image's ANGLE (`libGLESv2_angle.so`) on
  that Vulkan (runtime/README.md, Vulkan; images/README.md, the `vulkan`
  launch option), with its MSAA render-to-texture emulation off
  (antialiased paths come out as noise on MoltenVK).
- A renderer whose Vulkan does not start (no library, device or
  extension) goes on with GLES (logged, `VanGfxInfo.vulkan` 0); a guest
  whose driver waits for it is the runtime's to refuse.
- Every frame of an app on the guest's ANGLE: the guest's CPU records
  Vulkan, the renderer copies its window buffer from the Vulkan image to
  the GL color buffer through the CPU. On the Mac the Settings app scrolls
  as on the emulation GLES (p50 16 ms both).

## Tests

| Test | Suite | What |
|---|---|---|
| `gfx-frame-pacing` | unit (every host) | the frame thread's pacing without a renderer: no frame without a post, one frame per post when the thread keeps up, coalesced posts with the last one presented, none while idle, a prompt stop; the surface ring never picks the last written surface or one in use while another is free |
| `gfx-gpu-gate` | unit (every host) | the gate's bookkeeping without a renderer (`src/gpu_gate.h`): no work passes a closed gate (four kinds of user wait, none passes), a close waits for a user inside and returns once it left, a close is bounded (60 ms with a user inside: not quiet, the user still inside; later users wait), the post worker passes while a render thread is inside and waits once none is, the library's users are refused while closed and counted, 300 rapid closes and opens with four busy users let nothing through a closed gate and lose no thread, a retired gate lets the waiting through and never closes again |
| `gfx-services` | unit (every host) | GLProcessPipe and refcount protocols, the waker's delivery rules (direct inside a callback, else on its thread under the pipe lock, never to a closed pipe, bounded stop, a close/wake race stress), the PNG writer |
| `gfx-source-pin` | tooling | `source.env` is well formed |
| `gfx-build-script` | tooling | `scripts/build-gfxstream.sh` with stub tools: configure and build run under `timeout`, `-j` is at most 16 for every `--jobs`, a bad `--jobs` is refused; as a macOS host `--angle` installs ANGLE with its notices, and refuses an ANGLE prefix without them, `--sdk iphoneos` with ANGLE not built for it, and an unknown `--sdk` |
| `gfx-moltenvk-script` | tooling | `scripts/build-moltenvk.sh` with stub tools: `--check-pin`, a checkout at another commit refused, the settings passed to `make`, the prefix's library (arm64, its install name) and every notice of `MOLTENVK_NOTICES`, `build.env`; a build that links another static library, or a library without Metal's private API, fails; a failed `fetchDependencies` is tried again (3 times at most) |
| `gfx-angle-script` | tooling | `scripts/build-angle.sh` with stub tools on a made-up pinned tree: a `--source` tree with the pinned files builds, one with a changed file or without `Tools/ccache`, and a git checkout at another commit, are refused before the build; every notice is installed, `build.env` records the tree digest; a compiled third-party source without a notice, or a log naming no compiled source, fails |
| `gfx-prefix-check` | tooling | `cmake/VanGfxPrefix.cmake` on made-up prefixes: the checkout's ids pass on Linux, macOS, iOS and the iOS Simulator, on Linux and macOS also without a recorded SDK; on macOS a stale or missing ANGLE patch id, an ANGLE without its notices, no ANGLE, a gfxstream id without `patches/apple/`, an `iphoneos` prefix or ANGLE for `iphoneos` fail, on iOS a macOS prefix (no `patches/ios/`), no ANGLE, an `iphonesimulator` prefix (and the reverse for the Simulator), ANGLE for the other SDK or no recorded SDK; the ids are the shell scripts' |
| `gfx-protocol` | integration | no guest: `libvan_gfx` by `dlopen()`, devices' pipe core, hand-encoded renderControl/GLESv2 (from gfxstream's `renderControl.in`, `gles2.in`, checksums off). GLProcessPipe handshake, client flags, `rcSetPuid`, `rcGetRendererVersion`, `rcGetEGLVersion`, `rcGetGLString` (host features before a context; `GL_RENDERER` contains `VAN_GFX_EXPECT_RENDERER` with one current), `rcGetFBParam`, `rcChooseConfig`, context, window surface, color buffer, refcount pipe, a GLES2 clear with scissored quadrants, `rcReadColorBuffer` pixels, `rcUpdateColorBuffer` round trip, `rcFBPost` frames and `van_gfx_read_screen()` byte-identical, on macOS the surface of each post (`present_surface`: display size, three surfaces, `'BGRA'`, its pixels read on the CPU by the test equal to the upload and the GLES draw, the second post in another surface), no frame and no surface in 0.5 s without a post, native sync (`rcCreateSyncKHR`, trigger wait, timeline signal), orderly close, zero live pipes, teardown |
| `gfx-gles1` | integration | GL strings of an ES 1 context (`patches/0005`), its connection opened from a thread with the fault signals blocked (its render thread inherits the mask; a fault there repeats on macOS, as the render thread's did in `van-run`): each `rcGetGLString` asked as the guest's EGL does (its size without a buffer, then the string) is answered within 5 s; `GL_VERSION` reads `OpenGL ES-CM 1.1`, vendor, renderer and the GLES 1 extensions are there, `GL_SHADING_LANGUAGE_VERSION` and an unknown name are empty strings, the context's next `glGetError` (GLESv1) is `GL_INVALID_ENUM` once and it still answers `GL_VERSION`; on an ES 2 context `GL_SHADING_LANGUAGE_VERSION` is GLSL ES and an unknown name empty; the teardown joins the render thread. Without the patch the first empty answer never comes (macOS) or the process dies (Linux) |
| `gfx-read-color-buffer-yuv` | integration | a YUV color buffer's planes read back as the guest reads them (`rcReadColorBufferYUV`) and as the renderer copies them into the color buffer's Vulkan image (`patches/0007`): a host video decoder's I420 picture in a YUV_420_888 color buffer (`van_gfx_update_color_buffer()`) and the guest's upload of a YV12 picture (`rcUpdateColorBuffer`), 64x32, read back byte for byte, and again after a second picture. Without the patch every byte reads 0 on macOS (ANGLE Metal); Mesa answers the size query |
| `gfx-read-pixels-other-context` | integration | a context's `glReadPixels` of its own rendering after another context of the share group finished newer work (`patches/angle/0002`): A clears a texture it renders to (green before), B then clears and finishes (`glFinish`), and A's readback is A's clear, in 8 rounds of 8 colours. Without the patch every round after the first reads the first round's colour on macOS (ANGLE Metal); Mesa passes either way |
| `gfx-processes` | integration | 8 guest processes die with live contexts, surfaces and buffers (GLProcessPipe closed before or after the GL pipe); the renderer keeps serving |
| `gfx-display` | integration | `van_gfx_set_display()`: refused while a guest connection is open, for a display `van_gfx_init()` refuses and without a renderer; once the first guest's connections closed, the next guest's `rcGetFBParam` gives the new size and density, a post of a color buffer of that size reaches `present` (and on macOS a surface) at that size with the uploaded pixels, and `van_gfx_read_screen()` reads that size (a buffer of the old size is too small) |
| `gfx-compose` | integration | host composition (`patches/0004`, on Apple hosts `apple/0004`): the renderer offers `ANDROID_EMU_host_composition_v2`; `rcComposeWithoutPost` of a version 2 buffer (a device layer with a gradient over the display, a red solid colour layer over its right half) composes the target and posts nothing for 500 ms; `rcCompose` of the same buffer posts the target: a frame of display size whose readback equals the composed target, as does `van_gfx_read_screen()` and on macOS the surface; buffers whose `numLayers` run past their end, that hold less than their header, or of version 3 are refused (0) and post nothing, and so are packets that carry less than their `bufferSize` (a 16-byte header of 8 layers declared as 464 bytes through `rcCompose`, `rcComposeWithoutPost` and `rcComposeAsync`; 1 GiB declared) or whose buffer size runs past the packet (4096 in a 32-byte packet), answered at once; a composition onto a target the renderer does not know answers 0 and logs the failed post; afterwards a one-layer composition posts the source within 2 per channel, and the renderer stops (the test's exit) |
| `gfx-update-color-buffer-yuv` | integration | `van_gfx_update_color_buffer()` into a YUV_420_888 color buffer (`rcCreateColorBufferDMA` with framework format 2): `rcReadColorBuffer` reads white where Y was 235 and black where it was 16, red where the picture was red (Y 81, U 90, V 240) and blue where it was blue (Y 41, U 240, V 110), so the chroma planes are taken in I420's order; a zero handle, no pixels, a short size, an oversized width, an unknown handle and a stopped renderer are refused; an RGBA color buffer and a YV12 one of width 48 (padded chroma stride), each given a picture that ends right before an inaccessible page, are refused with nothing read past it (the RGBA one keeps its content) |
| `gfx-gpu-pause` | integration | the gate on a guest connection: on Linux refused (-1, no gate, no probe); on macOS no probe context before anything rendered and one after the first batch, closed at once while idle, `van_gfx_read_screen()` and `van_gfx_update_color_buffer()` refused and counted, a guest's clear and round trip wait at the gate (one thread held, none inside) and finish after the open with the clear drawn; a host composition (`rcCompose` of one device layer) waits there too (unanswered, no frame) and after the open answers 1 and posts the composed target as the frame; a close with a batch inside (a client wait for slow work calibrated to at least 250 ms: ten flushed full-screen draws, each a command buffer of its own, since one draw that long hangs the Mac's GPU when another process waits for it) answers `VAN_GFX_GPU_E_BUSY` within its 60 ms bound, a close with time enough then returns 0 after the batch ended; a close that finds a batch inside with an `rcCompose` behind its client wait (one write) returns 0 with both answered (the post worker composes for the render thread inside) and the composed target posted; a close right after slow work was committed (nothing inside) returns only after a quarter of the work's calibrated time, its fence signalled at the open (without the probe's drain: at once, the fence not signalled); the GPU context is not lost (after each close with work inside and at the end: two more probe checks without a reset, and no loss logged) |
| `gfx-gpu-refusal` | integration (macOS) | iOS's refusal of a background application's command buffers on the Mac (`metal_refuse.mm`, `MTLCommandBufferErrorNotPermitted`): with the gate open the guest's draws reach Metal while it refuses (thousands of buffers refused in 300 ms); a guest GPU load across two connections (A draws, fences and posts; B waits on the GPU for A's latest fence with `rcWaitSyncKHR` and draws) through five background stays with the gate closed first, every other round of A's posted through host composition (`rcCompose` of its color buffer into a target: the post worker's composition, the composed target's post): no buffer refused, no guest round and no composition while closed, the load goes on after each open, at least 10 compositions and none failed; afterwards no buffer failed on the GPU, the GPU context is not lost, no "Failed to create EGL fence sync", a fence signals and a clear lands |
| `gfx-gpu-refusal-teardown` | integration (macOS) | teardowns while the gate is closed and Metal refuses: a guest connection that goes with a draw it never flushed (its render thread's end unbinds and destroys its context) and a guest process whose cleanup comes after its render thread ended; no buffer refused while closed, both held at the gate, nothing failed afterwards, the GPU context kept, a fence signals; without the gate (`VAN_GFX_TEST_NO_GATE=1`) the connection's end commits a buffer while refused |
| `gfx-gpu-lost` | integration (macOS) | one command buffer failing on the GPU (`MTLCommandBufferErrorTimeout`, as a buffer that waits for a lost fence signal): the probe finds the GPU context lost within a second, the state says so with the reason, the lost callback runs once and at once for a callback set afterwards; a close and an open still answer, the loss stays |
| `gfx-teardown-open` | integration | teardown with the guest's pipes open: host close, `PIPE_ERROR_IO`, new connections refused, late guest closes served |
| `gfx-teardown-racing-opens` | integration | 4 guest threads connect `opengles` in a loop while the renderer stops: every connection is refused or closed from the host, none is served after the teardown, no pipe stays open |
| `gfx-environment` | integration | with `ANDROID_EMU_HEADLESS` and `EGL_PLATFORM` already set, `van_gfx_init()` leaves the environment untouched |
| `gfx-vulkan` | integration (macOS, a prefix with MoltenVK) | `vulkan_library` `libMoltenVK.dylib` (beside gfxstream) with shared slots: `VanGfxInfo.vulkan` 1 with the device's name, the guest offered `ANDROID_EMU_vulkan` with the stock driver's features, direct memory and read color buffer DMA, a color buffer (with its Vulkan image) round trips |
| `gfx-vulkan-missing` | integration | a `vulkan_library` that cannot be loaded (on Linux: any): the renderer starts and serves, no `ANDROID_EMU_vulkan`, `VanGfxInfo.vulkan` 0, "Vulkan is off" logged |
| `gfx-vulkan-without-memory` | integration | a `vulkan_library` without the board's shared slots and memory hooks: refused before it is tried (logged) |
| `gfx-dma` | integration | with `shared_slots` and a fake device memory behind `dma_host_addr`: the read color buffer DMA, direct memory and shared-slots extensions offered; `rcUpdateColorBufferDMA` reads and `rcReadColorBufferDMA` writes the guest memory in place (the stream carries only the results), each looking up `pixels_size` bytes; the `protocol` case checks they are absent without shared slots |
| `gfx-dma-bounds` | integration | the fake device memory followed by host memory that is not the guest's: pixels running past the block are refused both ways (-1, the memory after it untouched, the color buffer unchanged), as are addresses without memory; a `pixels_size` short of width x height x 4 makes the update read and the read write nothing; a read larger than the color buffer, whose size wraps in 32 bits, writes nothing |
| `gfx-dma-buffers` | integration | a GLES 3.0 context and a GL buffer: `glMapBufferRangeDMA` copies it into the fake device memory and `glUnmapBufferDMA` back, in place; a range past the block or without memory is refused (nothing written there or after it, `GL_FALSE`, the buffer unchanged) |
| `gfx-fault-signals` | integration | the fault signals of the renderer's threads (`patches/0006`), each in a child process killed after 60 s: from a thread with every signal blocked but the fault signals (the runtime's host threads), a render thread (it runs the test's probe in the DMA lookup of `rcUpdateColorBufferDMA`) blocks SIGALRM and none of them, and its fault runs the process's handler on that thread, which reports it and ends the process; from a thread with every signal blocked the render thread blocks them all |
| `gfx-sync-lifetime` | integration | fence lifetime against the sync thread (`patches/0002`): a native fence F destroyed by the host when signaled, which the guest destroys at once; 15 trigger waits move the sync thread's timeline; the sync thread's wait for a slow fence G (GLES 3 full-screen draws whose fragment shader loops, calibrated to at least 300 ms; on macOS ten flushed draws, as in `gfx-gpu-pause`) holds the driver lock while four guest connections wait for F (`rcClientWaitSyncKHR`) queued behind it; G's end is the timeline's 16th step. Every wait for F must return `EGL_CONDITION_SATISFIED_KHR`, and 64 fences on F's connection must follow, with glibc's per-thread heap caches off (`GLIBC_TUNABLES=glibc.malloc.tcache_count=0`; on macOS `MallocNanoZone=0`), so that a write to a freed fence corrupts the free list the next allocation of its size reads. Without the patch one wait returns `EGL_FALSE` and the process dies of `SIGSEGV` (10 of 10 runs on the build server) |

The integration tests need `VAN_GFXSTREAM_PREFIX` (`REQUIRES` the built
library) and an EGL driver; they run each case in its own process (one
renderer per process), on Linux with Mesa llvmpipe by default
(`VAN_GFX_EGL_VENDOR` names another glvnd vendor file), on macOS with ANGLE
on Metal; `VAN_GFX_EXPECT_RENDERER` is the expected `GL_RENDERER` part
(default `llvmpipe` on Linux, `ANGLE` on macOS; `Metal Renderer` checks
ANGLE's Metal backend). Under
`VAN_SANITIZE` they run with LeakSanitizer and `tests/lsan.supp`, which lists
only gfxstream's and Mesa's process-lifetime allocations. On the build server:

```sh
gfx/scripts/build-gfxstream.sh --work ../gfx-work --jobs 16
cmake --preset host -B ../build-gfx -DVAN_ENABLE="devices;gfx;tests" \
    -DVAN_GFXSTREAM_PREFIX=$(cd ../gfx-work/prefix && pwd)
cmake --build ../build-gfx -j 16 && ctest --test-dir ../build-gfx -R '^gfx-' --output-on-failure
```

ThreadSanitizer: the same configure with clang 18 and
`-fsanitize=thread` in `CMAKE_C_FLAGS`, `CMAKE_CXX_FLAGS`,
`CMAKE_EXE_LINKER_FLAGS` and `CMAKE_SHARED_LINKER_FLAGS`
(`services/README.md` has the full line). gfxstream is not instrumented:
TSan checks van_gfx's code and sees gfxstream's mutexes and frees only
through its interceptors, not its atomics; the integration tests then run
with `tests/tsan.supp`, which lists a lock order inside gfxstream and the
free of a channel whose last reference gfxstream drops.

## Licensing

- `gfx/` is GPL-2.0-or-later.
- `patches/` change Apache-2.0 files of gfxstream and are Apache-2.0
  (their header says so).
- gfxstream at the pinned revision is Apache-2.0: its `LICENSE` and file
  headers say so, and its build files declare Apache-2.0 (the
  `MIT OR Apache-2.0` declaration of 2025 builds was changed to Apache-2.0
  upstream in May 2025; no MIT grant applies to this revision). Of its
  `third_party/` tree the `gfxstream_backend` build compiles only stb
  (`stb_image`, `stb_image_write`: MIT or public domain) and includes
  headers of glm (MIT), Khronos (EGL: Apache-2.0, GLES: MIT, Vulkan:
  Apache-2.0 OR MIT), renderdoc's app API (MIT), x11/xcb and drm (MIT);
  ASTC goes through gfxstream's no-op CPU decompressor, so astc-encoder is
  not built. The build installs every `LICENSE` into
  `<prefix>/share/gfxstream/`.
- `libvan_gfx` stays a separately loaded library behind the C ABI of
  `van_gfx.h`; combining the Apache-2.0 renderer with the GPL-2.0-only kernel
  in one distributed process is the open decision in
  `docs/architecture.md` (Licensing).
- aemu is not used.
- ANGLE (macOS) is BSD-3-Clause (`Source/ThirdParty/ANGLE/LICENSE`);
  `patches/angle/` is BSD-3-Clause too. It is loaded by the renderer at
  run time. Its libraries also contain code of others, whose notices
  (`ANGLE_NOTICES`) are installed under `share/angle/third_party/`:
  xxHash (`src/common/third_party/xxhash`, BSD-2-Clause, Yann Collet;
  `xxhash/LICENSE`), Chromium's zlib wrapper
  (`third_party/zlib/google/compression_utils_portable.cc`, BSD-3-Clause
  under Chromium's `LICENSE`, which the tree does not have:
  `third_party/chromium/LICENSE` here; zlib itself is the system's
  `libz`), the RobotoMono font rendered into the overlay
  (`Overlay_font_autogen.cpp`, Apache-2.0; `roboto-mono/LICENSE.txt`) and
  WebKit's unified sources (`WebKit/Sources*`, BSD-2-Clause, Apple;
  `webkit/NOTICE`, the header of `WebKit/SourcesGL.cpp`). Its GLSL
  parsers are Bison output (under Bison's exception: no notice) and
  flex output. `build-angle.sh` installs ANGLE's `LICENSE` and these into
  `<prefix>/share/angle/`, and `build-gfxstream.sh --angle` copies them
  beside the renderer.
- MoltenVK (Apple hosts) is Apache-2.0 (its `LICENSE`), loaded by the
  renderer at run time. It links SPIRV-Cross and SPIRV-Tools (Apache-2.0)
  and compiles in the SPIRV-Headers (Khronos' MIT-style licence),
  Vulkan-Headers (Apache-2.0 OR MIT) and cereal (BSD-3-Clause); their
  notices (`MOLTENVK_NOTICES`) go to `<prefix>/share/moltenvk/third_party/`.
  Its build with Metal's private API cannot be distributed through Apple's
  App Store. Khronos deprecated MoltenVK for Apple Silicon Macs
  (KosmicKrisp) but keeps it the recommended Vulkan for iOS.

## G1 (macOS, iOS)

The same `van_gfx.h`, services and renderer glue. Done on macOS: gfxstream
from the same pin as a dylib with ANGLE (Metal) beside it (Building), the
surface present path (IOSurfaces by a GPU blit, Frames) and the readback
path; API 37.0 boots to its launcher with it (runtime's
`runtime-android-boot-darwin`). On iOS ANGLE, gfxstream and `libvan_gfx`
build for `iphoneos` and `iphonesimulator` (Building;
`app/scripts/build-core.sh --runtime` stages them for the app), and the
app draws API 37.0's launcher with them on an iPhone and in the iOS
Simulator (`app/README.md`). What remains:

1. Package `van_gfx` as a framework (today three loose dylibs in the app's
   `Frameworks`); the runtime resolves the same symbols.
2. Vulkan on the iPhone: built for `iphoneos` (Vulkan); its frame cost,
   MoltenVK's private Metal API on iOS 27 and the GPU gate with Vulkan work
   are to be seen on the device. Memory sharing between MoltenVK and ANGLE
   (no CPU copy per frame) is not done.
