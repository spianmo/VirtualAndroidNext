// SPDX-License-Identifier: GPL-2.0-or-later
//
// AndroidPipe services over virtio-vsock, the tier-1 pipe transport (the
// previous project's va_vsock.c "pipe-port"): every guest pipe client
// (libqemupipe, qemu-props, EGL/Vulkan, sensors, camera, the clipboard)
// connects to CID 2 port 5000 and writes the connector string
// "pipe:<service>[:<args>]\0"; the bytes that follow are the service's
// stream. The same PipeCore registry as goldfish_pipe serves both, through
// android_pipe.h unchanged.
//
//  - Unknown service, a refused init() or a service I/O error: RST (the
//    guest falls back to /dev/goldfish_pipe*).
//  - Guest -> service: on_data -> sendBuffers, repeated on the rest after a
//    short count (as the goldfish_pipe guest driver retries); once the
//    service takes nothing (PIPE_ERROR_AGAIN or 0) the rest stays buffered
//    in the stream (vsock credit backpressure) until PIPE_WAKE_WRITE.
//  - Service -> guest: recvBuffers within the guest's credit; AGAIN waits for
//    PIPE_WAKE_READ.
//  - android_pipe_host_close(): once the service has nothing more to read,
//    SHUTDOWN(both), which the guest reads as end of stream.
//  - The guest closing its socket closes the service instance (Graceful).
//
// Lock order: transport lock, then pipe lock. A service's wake or close from
// any thread only sets flags and calls VsockStream::notify(), so it never
// waits for the transport lock while holding the pipe lock; the device's
// executor (VirtioVsock::Options::executor) then runs the transfer.
#pragma once

#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/virtio/vsock.h"

namespace van::devices::virtio {

// The acceptor for VirtioVsock::listen(vsock::kPipePort, ...). `core` must
// outlive the device.
VsockAcceptFn vsock_pipe_acceptor(goldfish::PipeCore& core);

}  // namespace van::devices::virtio
