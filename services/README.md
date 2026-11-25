# services

The AndroidPipe services of the stock emulator other than graphics, ported
from the previous VirtualAndroid project's QEMU-free services to the pipe ABI
of `devices` (`van/devices/android_pipe.h`, `goldfish/pipe_core.h`). They are
what the image's `libqemupipe` clients talk to: `qemu-props`, the sensors,
camera, GNSS and fingerprint HALs, `MultiDisplayProvider` and the framework's
clipboard monitor. Graphics (`opengles`, `GLProcessPipe`, `refcount`) belong
to `gfx`.

## Owns

| Path | What |
|---|---|
| `include/van/services/host.h` | the host interface (C): `VanServicesHost` callbacks and the `van_services_*` pushes |
| `include/van/services/services.h` | `Services` (registry, configuration, pushes), `Config`, service lists |
| `include/van/services/protocol.h` | wire formats as pure functions (qemud framing, le32 messages, multidisplay, sensor reports, NMEA, camera replies) |
| `src/` | the services; `internal.h` is the shared plumbing |
| `tests/` | unit tests per protocol and the end-to-end test over virtio-vsock |

Target: `van::services` (static library, `-fno-exceptions`, RTTI on), on
`van::devices`.

## Transport and registry

On tier 1 (API 33-37) the guest opens every non-graphics pipe on vsock CID 2
port 5000 and never on the goldfish pipe; on tiers 2 and 3 everything goes
through `/dev/goldfish_pipe` (`docs/architecture.md`). One `Services` object
serves one `PipeCore`; `install(transports)` registers the services offered on
those transports:

| Pipe name | Transports | Guest client (API 37) |
|---|---|---|
| `qemud` | vsock, goldfish pipe | `qemud_channel_open("<service>")` = `pipe:qemud:<service>[:<param>]` |
| `QemuMiscPipe` | vsock, goldfish pipe | `qemu-props` |
| `clipboard` | vsock, goldfish pipe | `EmulatorClipboardMonitor` (system_server): vsock on API 31+, `/dev/qemu_pipe` on 29-30 |
| `multidisplay` | vsock, goldfish pipe | `MultiDisplayProvider` (`libemulator_multidisplay_jni`) |

The runtime constructs `Services` with the board's `pipe_core`, its host
callbacks, a `Config` from the image profile and a `Scheduler` (the board's
`EventLoop`), calls `install()` before the vCPUs start, and destroys it
after the board: a live guest pipe at destruction aborts the process, and the
registered names are left as stubs that refuse connections (`PipeCore` has no
removal).

## Services and messages

Framed qemud services use `%04x` + payload both ways (the guest sends a
binary length with bit 31 set for 64 KiB and more); the le32 services use a
32-bit little-endian length + payload. Messages below are payloads.

| Service | Guest -> host | Host -> guest |
|---|---|---|
| `qemud:boot-properties` (framed) | `list` | one `name=value` per property, then a frame of one NUL; `VAN_GUEST_EVENT_BOOT_PROPERTIES` |
| `qemud:sensors` (framed) | `list-sensors`; `time:<ns>`; `set-delay:<ms>`; `set:<name>:<0\|1>`; `wake` | the decimal mask; `<event>:<values>:<id>` per enabled sensor, `guest-sync:<ns>`, `sync:<us>` at once after `set:`/`set-delay:` and every period; `wake` |
| `qemud:gps` (raw) | ignored | `$GPGGA...` and `$GPRMC...` per host fix, repeated every second |
| `qemud:camera` (raw, NUL-terminated queries) | factory: `list`; `name=webcamN`: `connect`, `start [dim= pix=]`, `frame ...`, `stop`, `disconnect` | `%08x` + `ok`/`ko` + NUL, or `ok:`/`ko:` + data; `list` gives one line per host camera or `\n` |
| `qemud:fingerprintlisten` (framed) | `listen` | `on:<id>` / `off` with their NUL |
| `qemud:hw-control` (framed) | `power:light:brightness:<light>:<v>`, `power:light:get-brightness:<light>` | `%03u` with its NUL |
| `QemuMiscPipe` (le32) | `heartbeat`, `bootcomplete`, `get_random=<n>` (strings with their NUL) | `OK\0`, `KO\0` or n random bytes; `VAN_GUEST_EVENT_HEARTBEAT`, `..._BOOT_COMPLETED` |
| `clipboard` (le32, UTF-8 without NUL) | the guest clip changed (the guest's own copies; a host text it took is not sent back on API 37), passed to the host unless the host holds it (its own text, or that copy already) | a host text the guest does not hold (its clip is its last copy or the last host text sent to it); the current host text on connect, and `VAN_GUEST_EVENT_CLIPBOARD_CONNECTED` (API 37: the system server's monitor, at each start of the guest's framework); no echoes; `Services::clipboard_delivered()`: a monitor is connected and read every host text queued for it |
| `multidisplay` (le32) | `QUERY` (3); `BIND` (4) id, color buffer | `ADD` (1) id w h dpi flags for display 0 and every secondary display on `QUERY`; `ADD`/`DEL` (2) when the host changes one |

Behaviour that the stock image depends on:

- Boot properties: defaults `qemu.sf.fake_camera=back` (`none` when
  `qemud:camera` lists a host camera), `qemu.hw.mainkeys=0`,
  `qemu.sf.lcd_density=440`, `net.wifi_mac_prefix=5554`, then
  `qemu.timezone` (`Config::timezone`, else the host's `/etc/localtime`
  link), then the host's `boot_properties()` provider. `qemu-props`
  prefixes `vendor.` except to lcd_density and mainkeys, ignores
  `dalvik.vm.heapsize`/`ro.opengles.version`/`qemu.adb.secure`, and stops
  at a frame longer than 125 bytes, so `valid_boot_property()` rejects
  longer pairs.
- Sensors: without the service the sensors multihal aborts in a loop and boot
  never completes. The mask is `Config::sensors_mask`, else the host's, else
  `kDefaultSensorsMask` (`133119`, the stock answer: ids 0-10 and 17).
  Reports go in sensor id order, the values are the host's latest
  (`van_services_sensor_event()`; a calibrated sensor also sets its
  uncalibrated twin), defaults at rest otherwise. Periods are clamped to
  `Config::sensors_min_period_ms` (10 ms); a client with more than 8 KiB
  unread skips reports. The host hears the union of the clients' sensors
  and the fastest period through `sensor_set_enabled()`.
- Camera: `Config::camera_protocol` is the profile's
  `androidboot.qemu.camera_protocol_ver`. Protocol 1 (API 37's
  `GasQemuCamera`) writes frames into goldfish_address_space through the
  host's `address_space_write()`; without that callback protocol 1 lists no
  camera. The guest names the offset: a frame outside
  `[0, Config::address_space_size)` is refused before the callback, which
  must still check that one allocated block backs the whole range. Protocol
  0 returns frames through the pipe. Sizes are at most 1280x1280 (the list
  offers no larger one). The host's frames are NV21 in full range (JFIF):
  the YUV formats (NV12, NV21, YU12, YV12) pass its bytes, as the API 37
  HAL fills them into JFIF buffers (stills), and RGB32 (the preview) is
  their JFIF decode; black without a host frame is Y 0.
- GPS: the API 37 GNSS HAL (`android.hardware.gnss-service.ranchu`) makes
  a fix of `$GPGGA` and `$GPRMC` alone, which the framework's gps provider
  reports with 0 satellites (no `$GPGSV` is sent; the runtime's bridges
  boot test checks it end to end). The HAL gives every fix a 5 m accuracy
  (`horizontal_accuracy_m` sets only the GGA's HDOP, which it skips) and
  reports speed and bearing as measured (0 when the host's are unknown).
- multidisplay: without the service `MultiDisplayProvider` crashes and
  restarts forever (boot itself completes). `Config::primary_display` is
  display 0 as announced on `QUERY` (the guest ignores id 0).

## Threading

All state of one `Services` is guarded by its core's pipe lock (re-entrant).
Pipe callbacks run with it held on the transport's thread; the sensors and
GPS timers take it on the scheduler thread; host pushes take it on the
caller's thread. Host callbacks run with it held: they must not block or wait
for a thread that calls into the services. Service wakes only call
`android_pipe_host_signal_wake()`, which for vsock sets a flag and posts to
the device's executor (lock order: transport lock, then pipe lock). No
snapshot support: a restored guest pipe is closed and the guest reopens it.

## The host side (host.h)

The Android extension (`runtime/android/android_extension.cpp`) is the only
`VanServicesHost`; it takes the host's peripherals from the in-process
guest's `van_vm_host` (`runtime/include/van/vm.h`; runtime/README.md, Host
bridges), which the iOS app and the macOS viewer build from their host
bridges (`app/README.md`, Host bridges) at each start.

| Callback / push | The runtime | `van/vm.h` | The app today |
|---|---|---|---|
| `guest_event` | boot progress in its log, boot completion to the state callback; a clipboard connection after the boot completed is a restart of the guest's framework, whose display cutout is checked again (runtime/README.md, Display cutout) | `VAN_VM_RUNNING` | the session's state |
| `boot_properties`, `van_services_boot_property_set` | not set: the profile's qemud properties after `default_boot_properties()` | — | — |
| `sensor_available_mask`, `sensor_set_enabled`, `van_services_sensor_event` | `kDefaultSensorsMask` and the host's sensors; enables forwarded for the host's sensors only | `van_vm_host.sensors`, `sensor_enable`, `van_vm_sensor_event()` | `MotionBridge`: Core Motion's acceleration, gyroscope, magnetic field, orientation and pressure (iPhone); the gravity of the device's orientation (Simulator); none (macOS) |
| `location_set_enabled`, `van_services_location_update` | forwarded when the host has location | `van_vm_host.location`, `location_enable`, `van_vm_location_update()` | `LocationBridge`: Core Location, with When In Use settled before the boot |
| `clipboard_from_guest`, `van_services_clipboard_from_host` | both ways, kept for later runs | the clipboard callback, `van_vm_clipboard_set()`, `van_vm_text()`/`van_vm_paste()` | UIPasteboard |
| `camera_count`/`_info`/`_start`/`_stop` | the host's cameras; start and stop forwarded | `van_vm_host.cameras`, `camera_start`, `camera_stop` | `CameraBridge`: the iPhone's back and front cameras with the camera permission (none without it: the guest's own test scene); one synthetic camera (Simulator, macOS) |
| `camera_read_frame` | the camera's latest-frame buffer in the runtime | `van_vm_camera_frame()` (NV21, full range) | `AVCaptureSession` frames scaled and swapped to NV21; the synthetic camera's bars |
| `address_space_write` | checks that one allocated goldfish_address_space block backs `[offset, offset + len)` of the area, then copies into its host memory | — | — |
| `multidisplay_bind`, `van_services_display_set` | not set | — | — |
| `van_services_fingerprint_touch` | passed on to the run's services | `van_vm_fingerprint_touch()` | the guest screen's fingerprint button (Face ID or Touch ID first where set up), and the guest's requests answered by Face ID automatically (the requests come from the guest's log, not this channel: runtime/README.md, Host bridges) |
| (the board: goldfish battery) | boot.json's, then the host's | `van_vm_battery_set()` | `BatteryBridge`: `UIDevice`'s level and state; the Mac's power sources (viewer) |
| (the board's sound device, none yet) | the host's audio rings | `van_vm_host.audio`, `audio_stream`, `van_vm_audio_read()`/`_write()` | `AudioBridge`: `AVAudioEngine` speaker, microphone with its permission (a tone in the Simulator) |
| `lights_set_brightness` | not set (older images only) | — | — |
| `random_bytes` | not set: `std::random_device` | — | — |

## Build and test

```sh
cmake --preset host -B .build/services -DVAN_ENABLE="devices;services;tests"
cmake --build .build/services
ctest --test-dir .build/services -R '^services-' --output-on-failure
```

Unit tests drive each service through the devices' `PipeConnection` with a
fake transport (`tests/support/fake_pipe.h`) and a test-driven scheduler;
the sensors and boot-properties sequences and replies are those of the stock
emulator in a boot of the API 37 image. `services-vsock_e2e` runs the boot
sequence of the image through `VirtioVsock` and `vsock_pipe_acceptor()` with
the vsock guest of `devices/tests/support`, an `EventLoop` and host pushes
from other threads; run it under `host-asan` and ThreadSanitizer on the
build server too. ThreadSanitizer there, with clang 18, whose runtime
re-executes the test without ASLR when the kernel's mmap layout does not
fit it:

```sh
cmake --preset host -B ../build-services-tsan -DVAN_ENABLE="devices;services;tests" \
    -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
    -DCMAKE_C_FLAGS=-fsanitize=thread -DCMAKE_CXX_FLAGS=-fsanitize=thread \
    -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread
cmake --build ../build-services-tsan -j 16
ctest --test-dir ../build-services-tsan -R '^services-' --output-on-failure
```

gcc 13's TSan runtime aborts there at start ("unexpected memory mapping");
with it, run ctest under `setarch $(uname -m) -R`.
