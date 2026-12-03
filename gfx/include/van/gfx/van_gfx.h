/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * van_gfx: the host renderer behind the graphics pipes (gfx/README.md).
 *
 * libvan_gfx hosts the gfxstream renderer and serves the three goldfish
 * pipe services the stock guest's emulation EGL/GLES, gralloc and HWC open
 * on /dev/goldfish_pipe_dprctd: "opengles" (a RenderChannel per guest
 * connection), "GLProcessPipe" (per-process id and cleanup) and "refcount"
 * (color buffer lifetime). The runtime loads it with dlopen(), resolves the
 * functions below with dlsym() (the *Fn typedefs) and passes everything the
 * renderer needs from the board in VanGfxConfig; the library links nothing
 * of the runtime or of devices/.
 *
 * One renderer per process: van_gfx_init() succeeds once, and after
 * van_gfx_teardown() the process cannot create another one. Between two
 * guests (no guest connection open) van_gfx_set_display() gives the
 * renderer the next guest's display.
 *
 * Threading:
 *  - Pipe service callbacks (AndroidPipeFuncs) run with the pipe lock held,
 *    as devices/include/van/devices/android_pipe.h requires.
 *  - Wakes and host closes for the guest come either from inside such a
 *    callback (same thread, lock held) or from the library's waker thread,
 *    which takes the pipe lock with VanGfxPipeHost.lock() around them.
 *    Renderer threads never take the pipe lock.
 *  - Sync, DMA, memory, present and log callbacks run on renderer threads
 *    without the pipe lock; they must not block on the guest or call back
 *    into van_gfx.
 *
 * Frames come only after guest posts (rcFBPost, rcCompose): nothing is
 * presented while the guest posts nothing, and the guest's vsync stays at
 * refresh_hz.
 */
#ifndef VAN_GFX_VAN_GFX_H
#define VAN_GFX_VAN_GFX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_GFX_ABI_VERSION 5u
/* The largest display width and height van_gfx_init() and
 * van_gfx_set_display() take (both at least 1). */
#define VAN_GFX_MAX_DISPLAY 8192u

struct AndroidPipeFuncs; /* devices/include/van/devices/android_pipe.h */

/* The pipe transport that carries the graphics pipes (the goldfish pipe). */
typedef struct VanGfxPipeHost {
    void *opaque; /* passed to add_type, lock and unlock */
    /* Registers a service (devices: android_pipe_add_type). */
    void (*add_type)(void *opaque, const char *name, void *service_opaque,
                     const struct AndroidPipeFuncs *funcs);
    void (*host_close)(void *hwpipe);                     /* android_pipe_host_close */
    void (*host_signal_wake)(void *hwpipe, unsigned flags); /* android_pipe_host_signal_wake */
    /* The re-entrant pipe lock held around every service callback
     * (devices: PipeCore::lock/unlock). */
    void (*lock)(void *opaque);
    void (*unlock)(void *opaque);
} VanGfxPipeHost;

/* goldfish_sync's host side (devices: goldfish::GoldfishSync). */
typedef void (*VanGfxTriggerWaitFn)(uint64_t glsync, uint64_t thread, uint64_t timeline);
typedef struct VanGfxSyncHost {
    void *opaque;
    /* Block for the guest's reply (bounded by the device); renderer threads. */
    uint64_t (*create_timeline)(void *opaque);
    int (*create_fence)(void *opaque, uint64_t timeline, uint32_t point);
    /* Queue only; any thread. */
    void (*timeline_inc)(void *opaque, uint64_t timeline, uint32_t count);
    void (*destroy_timeline)(void *opaque, uint64_t timeline);
    /* The device calls fn (non-blocking) for each guest TRIGGER_HOST_WAIT;
     * fn == NULL unregisters (teardown). */
    void (*register_trigger_wait)(void *opaque, VanGfxTriggerWaitFn fn);
} VanGfxSyncHost;

/* A posted guest frame: RGBA8, row 0 = top of the guest display, display
 * size. Valid for the duration of the callback only. */
typedef struct VanGfxFrame {
    uint32_t display_id;
    uint32_t width;
    uint32_t height;
    uint32_t stride; /* bytes per row */
    const uint8_t *rgba;
    uint64_t frame_number; /* guest posts so far (posts during a readback coalesce) */
} VanGfxFrame;

/* A posted guest frame in a host surface (Apple hosts; gfx/README.md,
 * Frames): the library blits the posted color buffer on the GPU into one of
 * surface_count IOSurfaces of the color buffer's size, BGRA8 ('BGRA'), row
 * 0 = top, which it owns for the life of the process; the CPU never touches
 * the pixels. It writes a surface that is neither the last presented one
 * nor in use (IOSurfaceIsInUse(): a host that shows a surface increments
 * its use count), unless every other one is in use. */
typedef struct VanGfxSurfaceFrame {
    uint32_t display_id;
    uint32_t width;
    uint32_t height;
    uint32_t surface_index; /* 0 .. surface_count - 1 */
    uint32_t surface_count;
    uint32_t pixel_format;  /* 'BGRA' (0x42475241) */
    void *surface;          /* IOSurfaceRef; retained by the library */
    uint64_t frame_number;  /* posts that reached a surface so far */
} VanGfxSurfaceFrame;

enum VanGfxLogLevel {
    VAN_GFX_LOG_ERROR = 1,
    VAN_GFX_LOG_WARNING = 2,
    VAN_GFX_LOG_INFO = 3,
    VAN_GFX_LOG_DEBUG = 4,
};

typedef struct VanGfxConfig {
    uint32_t struct_size; /* sizeof(VanGfxConfig) */
    uint32_t abi_version; /* VAN_GFX_ABI_VERSION */
    /* Display 0 as the guest's HWC sees it (rcGetFBParam), from the profile. */
    uint32_t display_width;
    uint32_t display_height;
    uint32_t display_dpi;
    uint32_t refresh_hz;
    uint32_t guest_api_level; /* e.g. 37 */
    /* Comma-separated gfxstream feature overrides ("Name:enabled",
     * "Name:disabled"), applied after the defaults (README); NULL for none.
     * VAN_GFX_FEATURES in the environment is applied after this. */
    const char *feature_overrides;
    VanGfxPipeHost pipe;  /* required */
    VanGfxSyncHost sync;  /* all NULL: no goldfish_sync (no native sync) */
    /* The host pointer to the size bytes of guest memory at guest_paddr
     * for the guest's DMA commands (rcUpdateColorBufferDMA /
     * rcReadColorBufferDMA pixels, glMapBufferRangeDMA ranges): NULL unless
     * one allocation of goldfish_address_space memory, which the guest
     * maps, backs all of them. The renderer reads and writes it in place
     * and never touches more than size bytes from it (gfx/patches); a NULL
     * answer fails the command. NULL hook: no DMA (those commands fail). */
    void *(*dma_host_addr)(void *opaque, uint64_t guest_paddr, uint64_t size);
    void *dma_opaque;
    /* After guest posts on display 0 (rcFBPost, rcCompose), on the
     * library's frame thread, with the color buffer last posted read back
     * (a synchronous GPU readback per call; posts made meanwhile coalesce).
     * It must not block for long. NULL: no per-frame readback. */
    void (*present)(void *opaque, const VanGfxFrame *frame);
    void *present_opaque;
    /* Log sink; NULL: stderr. min_log_level drops less severe messages
     * (0: VAN_GFX_LOG_WARNING). */
    void (*log)(void *opaque, int level, const char *message);
    void *log_opaque;
    int min_log_level;
    /* Nonzero: goldfish_address_space serves the shared-slots host-memory
     * allocator (sub-device 6). With dma_host_addr the renderer then turns
     * on GlDirectMem and HasSharedSlotsHostMemoryAllocator, so the guest
     * gets ANDROID_EMU_read_color_buffer_dma (mapper.ranchu's CPU reads of
     * GPU buffers, screencap) and gralloc allocates from shared slots. */
    uint32_t shared_slots;
    /* Renderer memory shown to the guest without a copy (gfxstream's
     * map_user_memory / unmap_user_memory): host memory the renderer owns
     * at guest-physical gpa, inside a range the guest reserved in
     * goldfish_address_space; 0 or -1. gfxstream's lookup_user_memory
     * (no size; nothing calls it at the pinned revision) answers NULL.
     * NULL: none (gfxstream's map requests are dropped). */
    int (*map_user_memory)(void *opaque, uint64_t gpa, void *host, uint64_t size);
    void (*unmap_user_memory)(void *opaque, uint64_t gpa, uint64_t size);
    void *memory_opaque;
    /* Apple hosts: after guest posts on display 0, on the library's frame
     * thread, the surface the last post was blitted into (posts made since
     * the last call coalesce into the latest; called before present). It
     * must not block for long. NULL: no surfaces; ignored elsewhere. */
    void (*present_surface)(void *opaque, const VanGfxSurfaceFrame *frame);
    void *present_surface_opaque;
    /* Apple hosts: the Vulkan library the renderer's Vulkan runs on
     * (MoltenVK; gfx/README.md, Vulkan), loaded as it is: a path, or a file
     * name ("libMoltenVK.dylib") in the directory of libgfxstream_backend;
     * the guest is then offered ANDROID_EMU_vulkan (its Vulkan driver,
     * vulkan.ranchu) unless the library, its device or an extension the
     * renderer needs is missing (logged; the renderer goes on with GLES,
     * VanGfxInfo.vulkan 0). Needs shared_slots, dma_host_addr,
     * map_user_memory and unmap_user_memory (the guest maps host-visible
     * Vulkan memory), else refused (logged). NULL: no Vulkan. Ignored on
     * other hosts (logged). */
    const char *vulkan_library;
} VanGfxConfig;

typedef struct VanGfxInfo {
    uint32_t struct_size; /* sizeof(VanGfxInfo) */
    int gles_major;
    int gles_minor;
    /* androidboot.opengles.version: (major << 16) | minor */
    uint32_t opengles_version;
    char vendor[128];
    char renderer[256];
    char version[128];
    /* Live service instances (guest pipes not yet closed). */
    uint32_t opengles_pipes;
    uint32_t process_pipes;
    uint32_t refcount_pipes;
    /* 1: the guest is offered ANDROID_EMU_read_color_buffer_dma (shared
     * slots and DMA in VanGfxConfig, not turned off by an override). */
    uint32_t read_color_buffer_dma;
    /* 1: the renderer has Vulkan and the guest is offered ANDROID_EMU_vulkan
     * (VanGfxConfig.vulkan_library, or an override that turns Vulkan on) */
    uint32_t vulkan;
    /* the Vulkan device's name ("" without Vulkan, or where the host does
     * not name it) */
    char vulkan_device[128];
} VanGfxInfo;

/* Creates the renderer (EGL, GL threads). 0 on success, -1 on failure.
 * On Linux it sets ANDROID_EMU_HEADLESS=1 unless it is already 1, and
 * EGL_PLATFORM=surfaceless unless EGL_PLATFORM is set. setenv() is not safe
 * against getenv() on other threads: call it before other threads run, or
 * set both variables first (then it writes nothing). On Apple hosts it
 * does not write the environment. */
int van_gfx_init(const VanGfxConfig *config);
/* Registers "opengles", "GLProcessPipe" and "refcount" through
 * config->pipe.add_type. Call after van_gfx_init(), before the guest runs. */
int van_gfx_register_pipe_services(void);
/* Renderer strings, GLES version and live pipe counts. */
int van_gfx_get_info(VanGfxInfo *info);
/* Reads the color buffer last posted on display 0 now: RGBA8, display size,
 * row 0 = top, tightly packed. size must be at least width * height * 4.
 * 0 on success, -1 if nothing was posted yet, the buffer is too small or the
 * renderer is down (*width, *height are set to the display size). Any thread
 * except the library's callbacks. */
int van_gfx_read_screen(uint8_t *rgba, size_t size, uint32_t *width, uint32_t *height);
/* Stops the renderer: no new pipes, no more callbacks, render threads
 * joined, renderer destroyed. Guest pipes still open keep working as closed
 * channels (reads and writes fail) until the guest closes them. Waits at
 * most timeout_ms (0: 5000); returns 0, or -1 if it timed out (the stuck
 * threads are then left running and leaked). It stops the renderer on a
 * thread it starts, which inherits the caller's signal mask. Call without
 * the pipe lock. */
int van_gfx_teardown(uint32_t timeout_ms);
/* Writes an RGBA8 image (row 0 = top) as a PNG file. 0 on success. */
int van_gfx_write_png(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height,
                      uint32_t stride);
/* The display of the next guest: display 0's size and density as
 * rcGetFBParam and the HWC's display config give them, and the size of the
 * readback (van_gfx_read_screen(), present); surfaces follow the posted
 * color buffers' size. Between guests only: -1 while a guest connection is
 * open (van_gfx_get_info()'s pipe counts), without a renderer, or for a
 * display van_gfx_init() would refuse (dpi 0: 320); else 0. Call without
 * the pipe lock. */
int van_gfx_set_display(uint32_t width, uint32_t height, uint32_t dpi);

/* Writes a tight I420 image (width x height of Y, then width / 2 by
 * height / 2 of U and of V: size at least that) into the color buffer
 * `handle`, a guest YUV_420_888 buffer (a guest video decoder's output on the
 * host's decoders), converted as the renderer converts the guest's own YUV
 * uploads; returns once the color buffer holds it. No more than size bytes
 * of i420 are read: a color buffer whose format needs more for width x
 * height (any RGB format, YV12 with padded strides, P010) is refused with
 * nothing read, as the guest's own bounded upload (rcUpdateColorBufferDMA)
 * would be. width and height at most VAN_GFX_MAX_DISPLAY. 0 on success, -1
 * for a bad argument, an unknown handle, a refused color buffer or without
 * a renderer. Optional: resolve it with dlsym(). Any thread except the
 * library's callbacks, without the pipe lock. */
int van_gfx_update_color_buffer(uint32_t handle, uint32_t width, uint32_t height, const uint8_t *i420,
                                size_t size);

/*
 * The GPU gate (gfx/README.md, The GPU gate; Apple hosts): an iOS
 * application in the background may not submit GPU work, and a command
 * buffer iOS refuses loses the fence signals in it, so the next GPU wait for
 * one of them hangs the GPU and the renderer's Metal device is lost for the
 * process. Optional, by dlsym().
 *
 * van_gfx_set_gpu_paused(1, timeout_ms) closes the gate: no render thread
 * starts another batch of the guest's commands, the compositor and the
 * process cleanup wait, and the library's own GPU users
 * (van_gfx_read_screen(), van_gfx_update_color_buffer(), the readback for
 * present) are refused (-1) while it is closed; the guest's pipes fill and
 * answer PIPE_ERROR_AGAIN. It waits at most timeout_ms (0: 2000) for what
 * already passed the gate to leave it, then for the GPU to finish what was
 * committed (a clear and glFinish of the library's own probe context on the
 * renderer's EGL display). 0 when both happened in time (also before
 * anything rendered, and, logged, while the probe has no context: the
 * state's probe 0, the GPU not waited for), VAN_GFX_GPU_E_BUSY when the
 * gate is closed but the bound passed first (logged), -1 without a renderer
 * or on a host without the gate (not Apple). Closed twice: waits again.
 * van_gfx_set_gpu_paused(0, 0) opens it (0; -1 without a renderer): the
 * waiting threads go on and the probe checks the GPU context at once.
 * Any thread but the library's callbacks, without the pipe lock, one call
 * at a time (they serialize). van_gfx_teardown() opens it for good.
 *
 * A lost GPU context (the probe's context reports a reset:
 * glGetGraphicsResetStatusEXT, each second and after every close and open;
 * ANGLE's Metal device lost after a command buffer failed) cannot be
 * restored in the process: the state's lost stays 1 with the reason, and
 * the callback of van_gfx_set_gpu_lost_callback() runs once, on the probe's
 * thread (at once on the caller's when it was lost already); it must not
 * block or call van_gfx_set_gpu_paused() or van_gfx_teardown().
 */
#define VAN_GFX_GPU_E_BUSY (-2)

typedef struct VanGfxGpuState {
    uint32_t struct_size; /* sizeof(VanGfxGpuState) */
    uint32_t gate;        /* 1: this host has the gate (Apple) */
    uint32_t closed;      /* the gate is closed */
    uint32_t lost;        /* the GPU context was lost (for the process) */
    uint32_t busy;        /* inside the gate now */
    uint32_t held;        /* threads waiting at the closed gate now */
    uint32_t last_close_ms; /* the last close's wait (gate and GPU) */
    uint32_t last_close_quiet; /* 1: the last close returned 0 */
    uint32_t probe;       /* 1: the probe has its context (closes wait for the GPU, a loss is found) */
    uint32_t reserved;
    uint64_t closes;      /* closes of an open gate */
    uint64_t held_total;  /* waits at a closed gate */
    uint64_t refused;     /* readbacks and uploads refused while closed */
    uint64_t checks;      /* the probe's checks of the GPU context */
    char reason[256];     /* why it was found lost ("" when not) */
} VanGfxGpuState;

typedef void (*VanGfxGpuLostFn)(void *opaque, const char *reason);

int van_gfx_set_gpu_paused(int paused, uint32_t timeout_ms);
/* The gate's and the GPU context's state; 0, -1 without a renderer or for
 * a short struct_size */
int van_gfx_get_gpu_state(VanGfxGpuState *state);
/* fn NULL: none. 0; -1 without a renderer */
int van_gfx_set_gpu_lost_callback(VanGfxGpuLostFn fn, void *opaque);

typedef int (*VanGfxInitFn)(const VanGfxConfig *);
typedef int (*VanGfxRegisterPipeServicesFn)(void);
typedef int (*VanGfxGetInfoFn)(VanGfxInfo *);
typedef int (*VanGfxReadScreenFn)(uint8_t *, size_t, uint32_t *, uint32_t *);
typedef int (*VanGfxTeardownFn)(uint32_t);
typedef int (*VanGfxWritePngFn)(const char *, const uint8_t *, uint32_t, uint32_t, uint32_t);
typedef int (*VanGfxSetDisplayFn)(uint32_t, uint32_t, uint32_t);
typedef int (*VanGfxUpdateColorBufferFn)(uint32_t, uint32_t, uint32_t, const uint8_t *, size_t);
typedef int (*VanGfxSetGpuPausedFn)(int, uint32_t);
typedef int (*VanGfxGetGpuStateFn)(VanGfxGpuState *);
typedef int (*VanGfxSetGpuLostCallbackFn)(VanGfxGpuLostFn, void *);

#ifdef __cplusplus
}
#endif

#endif /* VAN_GFX_VAN_GFX_H */
