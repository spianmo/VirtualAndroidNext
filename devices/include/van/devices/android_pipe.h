/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host-side goldfish pipe service ABI, from the previous VirtualAndroid
 * project (include/hw/android/android_pipe.h), unchanged in layout and
 * names. It is ABI-compatible with the Android emulator's AndroidPipeFuncs
 * (hardware/google/aemu host-common/android_pipe_host.h), so the old pipe
 * services and the renderer attach without changes.
 *
 * Threading: every callback runs with the pipe lock held (the old project's
 * BQL; van::devices::goldfish::PipeCore::lock()), on the thread that drove
 * the pipe transport. android_pipe_host_close() / _signal_wake() take the
 * pipe lock themselves when the calling thread does not hold it.
 */
#ifndef VAN_DEVICES_ANDROID_PIPE_H
#define VAN_DEVICES_ANDROID_PIPE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AndroidPipeBuffer {
    uint8_t *data;
    size_t size;
} AndroidPipeBuffer;

/* Status bits returned by AndroidPipeFuncs.poll */
enum PipePollFlags {
    PIPE_POLL_IN  = 1 << 0,
    PIPE_POLL_OUT = 1 << 1,
    PIPE_POLL_HUP = 1 << 2,
};

/* Negative return values of sendBuffers/recvBuffers */
enum PipeErrors {
    PIPE_ERROR_INVAL = -1,
    PIPE_ERROR_AGAIN = -2,
    PIPE_ERROR_NOMEM = -3,
    PIPE_ERROR_IO    = -4,
};

/* Flags for wakeOn() and android_pipe_host_signal_wake() */
enum PipeWakeFlags {
    PIPE_WAKE_CLOSED = 1 << 0,
    PIPE_WAKE_READ   = 1 << 1,
    PIPE_WAKE_WRITE  = 1 << 2,
};

/* Opaque snapshot stream; services serialize through these helpers. */
typedef struct AndroidPipeStream AndroidPipeStream;
void     android_pipe_stream_put_be32(AndroidPipeStream *s, uint32_t v);
uint32_t android_pipe_stream_get_be32(AndroidPipeStream *s);
void     android_pipe_stream_put_buffer(AndroidPipeStream *s, const void *buf, size_t len);
size_t   android_pipe_stream_get_buffer(AndroidPipeStream *s, void *buf, size_t len);

typedef struct AndroidPipeFuncs {
    /*
     * A guest connected to "pipe:<serviceName>[:<args>]".
     * hwpipe identifies the guest-side pipe for android_pipe_host_*().
     * Return the per-connection state, or NULL to refuse the connection.
     */
    void *(*init)(void *hwpipe, void *serviceOpaque, const char *args);
    /* Guest closed the pipe (or the VM is resetting). Free the state. */
    void (*close)(void *service_pipe);
    /*
     * Guest -> host. Return bytes consumed (>0), or PIPE_ERROR_AGAIN if
     * nothing can be accepted now (then wakeOn(PIPE_WAKE_WRITE) follows),
     * or another PIPE_ERROR_*.
     */
    int (*sendBuffers)(void *service_pipe, const AndroidPipeBuffer *buffers,
                       int numBuffers);
    /*
     * Host -> guest. Fill the buffers, return bytes written (>0), or
     * PIPE_ERROR_AGAIN if no data yet (then wakeOn(PIPE_WAKE_READ) follows).
     */
    int (*recvBuffers)(void *service_pipe, AndroidPipeBuffer *buffers,
                       int numBuffers);
    /* Current PIPE_POLL_* state. */
    unsigned (*poll)(void *service_pipe);
    /*
     * The guest wants to be woken when the PIPE_WAKE_* condition holds;
     * the service must later call android_pipe_host_signal_wake().
     */
    void (*wakeOn)(void *service_pipe, int flags);
    /* Snapshot support; both may be NULL (pipe is then closed on load). */
    void (*save)(void *service_pipe, AndroidPipeStream *file);
    void *(*load)(void *hwpipe, void *serviceOpaque, const char *args,
                  AndroidPipeStream *file);
} AndroidPipeFuncs;

/* Register a service with the process-wide pipe core. Any thread. */
void android_pipe_add_type(const char *serviceName, void *serviceOpaque,
                           const AndroidPipeFuncs *pipeFuncs);

/* Host side closes the guest pipe (guest reads then get EOF). */
void android_pipe_host_close(void *hwpipe);

/* Host side signals PIPE_WAKE_* to a guest waiting via wakeOn(). */
void android_pipe_host_signal_wake(void *hwpipe, unsigned flags);

#ifdef __cplusplus
}
#endif

#endif /* VAN_DEVICES_ANDROID_PIPE_H */
