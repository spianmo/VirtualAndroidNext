// SPDX-License-Identifier: GPL-2.0-or-later
//
// gpuprobe: what a guest app sees of the renderer. A guest program (Android,
// bionic), built with the NDK:
//
//   <ndk>/toolchains/llvm/prebuilt/<host>/bin/aarch64-linux-android30-clang \
//       -O2 -o gpuprobe runtime/tests/guest/gpuprobe.c -ldl -lEGL -lGLESv3 \
//       -lmediandk -landroid -lnativewindow
//
// EGL: its version, vendor and extensions, then eglCreateContext with the
// attribute lists engines pass (EGL_CONTEXT_CLIENT_VERSION, the
// EGL_KHR_create_context versions with and without EGL_CONTEXT_FLAGS_KHR 0,
// as Unreal Engine 4 asks), each made current on a pbuffer with its
// GL_VERSION, GL_SHADING_LANGUAGE_VERSION and GL_MAJOR/MINOR_VERSION; on a
// context of ES 3.1 or later a compute shader fills a storage buffer that
// is read back and checked, and on ES 3.0 or later a flat output must take
// the last vertex's value (the provoking vertex).
// Vulkan: the loader's instance version, an instance, the physical devices
// (name, API version, driver), their memory types and queue families, a
// device with one queue, and on it: host-visible memory written by the CPU,
// copied and filled by the GPU into a second buffer, read back and checked;
// then 64 MiB allocated, mapped, written, unmapped and freed 8 times. Every
// Vulkan step runs on a thread of its own, given up after 20 s (a driver
// without its host answers nothing).
//
// Video (only when asked for): a video drawn as a SurfaceTexture's, through
// an external texture (below, before probe_video), within 180 s.
//
//   gpuprobe [egl|vulkan|es1|video [<decoder>]]
//
// "egl" or "vulkan" runs one half; "es1" makes an ES 1 context current and
// asks for its GL_VERSION (nothing else); "video" the video alone, with the
// decoder of that name (default: the first for video/avc; the image's
// c2.goldfish decoders accept only a client their service may share memory
// with: root, or an app). Lines are "gpuprobe: <key>: <value>"; a check that
// fails prints "gpuprobe: FAIL: ...". Exit status 0, 1 after a hang, 2
// after a failed check.
#define VK_NO_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
// after GLES3: it needs the GL types
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#ifndef EGL_CONTEXT_MAJOR_VERSION_KHR
#define EGL_CONTEXT_MAJOR_VERSION_KHR 0x3098
#endif
#ifndef EGL_CONTEXT_MINOR_VERSION_KHR
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#endif
#ifndef EGL_CONTEXT_FLAGS_KHR
#define EGL_CONTEXT_FLAGS_KHR 0x30FC
#endif
#ifndef EGL_CONTEXT_OPENGL_NO_ERROR_KHR
#define EGL_CONTEXT_OPENGL_NO_ERROR_KHR 0x31B3
#endif

static int hung, failed;

#define FAIL(...)                                                                                  \
    do {                                                                                           \
        printf("gpuprobe: FAIL: " __VA_ARGS__);                                                    \
        failed = 1;                                                                                \
    } while (0)

static const char *egl_error_name(EGLint e)
{
    switch (e) {
    case EGL_SUCCESS: return "EGL_SUCCESS";
    case EGL_BAD_ATTRIBUTE: return "EGL_BAD_ATTRIBUTE";
    case EGL_BAD_CONFIG: return "EGL_BAD_CONFIG";
    case EGL_BAD_MATCH: return "EGL_BAD_MATCH";
    case EGL_BAD_CONTEXT: return "EGL_BAD_CONTEXT";
    case EGL_BAD_ALLOC: return "EGL_BAD_ALLOC";
    default: return "other";
    }
}

// ES 3.1's compute: 1024 invocations write 3 * i + 1 into a storage buffer
static void check_compute(const char *name)
{
    static const char *src = "#version 310 es\n"
                             "layout(local_size_x = 64) in;\n"
                             "layout(std430, binding = 0) buffer B { uint v[]; };\n"
                             "void main() { uint i = gl_GlobalInvocationID.x; v[i] = 3u * i + 1u; }\n";
    GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        glGetShaderInfoLog(sh, sizeof log, NULL, log);
        FAIL("context %s: compute shader not compiled: %s\n", name, log);
        return;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, sh);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        FAIL("context %s: compute program not linked\n", name);
        return;
    }
    GLuint buf;
    glGenBuffers(1, &buf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 1024 * 4, NULL, GL_DYNAMIC_READ);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buf);
    glUseProgram(prog);
    glDispatchCompute(1024 / 64, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const uint32_t *v =
        (const uint32_t *)glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 1024 * 4, GL_MAP_READ_BIT);
    int bad = -1;
    if (v) {
        for (uint32_t i = 0; i < 1024 && bad < 0; i++)
            if (v[i] != 3u * i + 1u)
                bad = (int)i;
        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    }
    if (!v)
        FAIL("context %s: compute result not mapped (GL error 0x%x)\n", name, glGetError());
    else if (bad >= 0)
        FAIL("context %s: compute result wrong at %d\n", name, bad);
    else
        printf("gpuprobe: context %s: compute ok (1024 values)\n", name);
    glDeleteBuffers(1, &buf);
    glDeleteProgram(prog);
    glDeleteShader(sh);
}

static GLuint shader(GLenum type, const char *src)
{
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    return sh;
}

// ES 3.0's flat shading: a flat output takes the last vertex's value (the
// provoking vertex), whatever the back end (ANGLE on Vulkan needs
// VK_EXT_provoking_vertex, which MoltenVK gives through Metal's private
// API). One triangle over an 8x8 framebuffer, vertex values 1, 2, 3: every
// covered pixel must read 3
static void check_flat(const char *name)
{
    static const char *vs = "#version 300 es\n"
                            "layout(location = 0) in vec2 pos;\n"
                            "flat out uint id;\n"
                            "void main() { id = uint(gl_VertexID) + 1u; gl_Position = vec4(pos, 0.0, 1.0); }\n";
    static const char *fs = "#version 300 es\n"
                            "precision mediump float;\n"
                            "flat in uint id;\n"
                            "out vec4 color;\n"
                            "void main() { color = vec4(float(id) / 4.0, 0.0, 0.0, 1.0); }\n";
    GLuint prog = glCreateProgram();
    GLuint v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
    glAttachShader(prog, v);
    glAttachShader(prog, f);
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        FAIL("context %s: flat shading program not linked\n", name);
        return;
    }
    GLuint tex, fbo;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glViewport(0, 0, 8, 8);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    static const float tri[] = {-1, -1, 3, -1, -1, 3};  // covers the framebuffer
    GLuint vbo;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glUseProgram(prog);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    uint8_t px[8 * 8 * 4];
    glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, px);
    int last = 0, other = 0, first_value = px[0];
    for (int i = 0; i < 64; i++) {
        if (px[i * 4] >= 185 && px[i * 4] <= 197)  // 3 / 4 * 255 = 191
            last++;
        else
            other++;
    }
    if (other)
        FAIL("context %s: flat shading: %d of 64 pixels not the last vertex's (first pixel %d; "
             "first vertex 64, second 128, last 191)\n",
             name, other, first_value);
    else
        printf("gpuprobe: context %s: flat shading ok (last vertex provokes, %d pixels)\n", name, last);
    glDeleteBuffers(1, &vbo);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    glDeleteProgram(prog);
    glDeleteShader(v);
    glDeleteShader(f);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// query 0: made current only (an ES 1 context: the host's GLES 1 strings
// are not asked for, see the "es1" mode)
static void try_context(EGLDisplay dpy, EGLConfig cfg, EGLSurface pb, const char *name,
                        const EGLint *attribs, int query)
{
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, attribs);
    if (ctx == EGL_NO_CONTEXT) {
        EGLint e = eglGetError();
        printf("gpuprobe: context %s: refused 0x%04x %s\n", name, e, egl_error_name(e));
        return;
    }
    if (!eglMakeCurrent(dpy, pb, pb, ctx)) {
        printf("gpuprobe: context %s: made, not current 0x%04x\n", name, eglGetError());
        eglDestroyContext(dpy, ctx);
        return;
    }
    if (!query) {
        printf("gpuprobe: context %s: made current\n", name);
    } else {
        GLint major = -1, minor = -1;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        const char *v = (const char *)glGetString(GL_VERSION);
        const char *sl = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
        const char *r = (const char *)glGetString(GL_RENDERER);
        printf("gpuprobe: context %s: %s | %s | %d.%d | %s\n", name, v ? v : "(null)",
               sl ? sl : "(null)", major, minor, r ? r : "(null)");
        if (major > 3 || (major == 3 && minor >= 1))
            check_compute(name);
        if (major >= 3)
            check_flat(name);
    }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
}

static void probe_egl(int es1)
{
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) {
        printf("gpuprobe: egl: no display 0x%04x\n", eglGetError());
        return;
    }
    printf("gpuprobe: egl version: %d.%d %s\n", maj, min, eglQueryString(dpy, EGL_VERSION));
    printf("gpuprobe: egl vendor: %s\n", eglQueryString(dpy, EGL_VENDOR));
    printf("gpuprobe: egl extensions: %s\n", eglQueryString(dpy, EGL_EXTENSIONS));
    const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE,
                           EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE,
                           8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0, all = 0;
    eglGetConfigs(dpy, NULL, 0, &all);
    EGLSurface pb = EGL_NO_SURFACE;
    if (eglChooseConfig(dpy, want, &cfg, 1, &n) && n >= 1) {
        const EGLint pba[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        pb = eglCreatePbufferSurface(dpy, cfg, pba);
        if (pb == EGL_NO_SURFACE) {
            printf("gpuprobe: egl: no pbuffer 0x%04x\n", eglGetError());
            return;
        }
        printf("gpuprobe: egl configs: %d, contexts on a pbuffer\n", all);
    } else {
        // no ES 3 pbuffer config: any ES 3 config, contexts made current
        // without a surface (EGL_KHR_surfaceless_context)
        const EGLint any[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_NONE};
        const EGLint es2[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
        if (!eglChooseConfig(dpy, any, &cfg, 1, &n) || n < 1) {
            printf("gpuprobe: egl: no ES 3 config of %d\n", all);
            if (!eglChooseConfig(dpy, es2, &cfg, 1, &n) || n < 1) {
                printf("gpuprobe: egl: no ES 2 config either 0x%04x\n", eglGetError());
                return;
            }
        }
        printf("gpuprobe: egl configs: %d, no ES 3 pbuffer config: contexts without a surface\n",
               all);
    }
    const EGLint cv2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    const EGLint cv3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLint k30[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 0,
                          EGL_NONE};
    const EGLint k31[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 1,
                          EGL_NONE};
    const EGLint k32[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2,
                          EGL_NONE};
    const EGLint k30f[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 0,
                           EGL_CONTEXT_FLAGS_KHR, 0, EGL_NONE};
    const EGLint k31f[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 1,
                           EGL_CONTEXT_FLAGS_KHR, 0, EGL_NONE};
    const EGLint k32f[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2,
                           EGL_CONTEXT_FLAGS_KHR, 0, EGL_NONE};
    const EGLint k30d[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 0,
                           EGL_CONTEXT_FLAGS_KHR, EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR, EGL_NONE};
    const EGLint k30n[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 0,
                           EGL_CONTEXT_OPENGL_NO_ERROR_KHR, EGL_TRUE, EGL_NONE};
    try_context(dpy, cfg, pb, "none", NULL, es1);
    if (es1)
        goto done;
    try_context(dpy, cfg, pb, "client2", cv2, 1);
    try_context(dpy, cfg, pb, "client3", cv3, 1);
    try_context(dpy, cfg, pb, "khr3.0", k30, 1);
    try_context(dpy, cfg, pb, "khr3.1", k31, 1);
    try_context(dpy, cfg, pb, "khr3.2", k32, 1);
    try_context(dpy, cfg, pb, "khr3.0+flags0", k30f, 1);
    try_context(dpy, cfg, pb, "khr3.1+flags0", k31f, 1);
    try_context(dpy, cfg, pb, "khr3.2+flags0", k32f, 1);
    try_context(dpy, cfg, pb, "khr3.0+debug", k30d, 1);
    try_context(dpy, cfg, pb, "khr3.0+noerror", k30n, 1);
done:
    if (pb != EGL_NO_SURFACE)
        eglDestroySurface(dpy, pb);
    eglTerminate(dpy);
}

// Vulkan through the loader by dlopen()
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkInstance inst;
#define IFN(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
#define DFN(name) PFN_##name name = (PFN_##name)gdpa(dev, #name)

static int find_type(const VkPhysicalDeviceMemoryProperties *m, uint32_t bits, VkFlags want)
{
    for (uint32_t t = 0; t < m->memoryTypeCount; t++)
        if ((bits & (1u << t)) && (m->memoryTypes[t].propertyFlags & want) == want)
            return (int)t;
    return -1;
}

// Two host-visible buffers: A written by the CPU, copied to B by the GPU,
// B's second half then filled with 0xA5A5A5A5; B read back by the CPU
static void check_memory(VkPhysicalDevice pd, VkDevice dev, uint32_t family)
{
    IFN(vkGetPhysicalDeviceMemoryProperties);
    DFN(vkCreateBuffer);
    DFN(vkGetBufferMemoryRequirements);
    DFN(vkAllocateMemory);
    DFN(vkBindBufferMemory);
    DFN(vkMapMemory);
    DFN(vkUnmapMemory);
    DFN(vkFreeMemory);
    DFN(vkDestroyBuffer);
    DFN(vkCreateCommandPool);
    DFN(vkAllocateCommandBuffers);
    DFN(vkBeginCommandBuffer);
    DFN(vkCmdCopyBuffer);
    DFN(vkCmdFillBuffer);
    DFN(vkCmdPipelineBarrier);
    DFN(vkEndCommandBuffer);
    DFN(vkGetDeviceQueue);
    DFN(vkCreateFence);
    DFN(vkQueueSubmit);
    DFN(vkWaitForFences);
    DFN(vkDestroyFence);
    DFN(vkDestroyCommandPool);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    const VkDeviceSize size = 1 << 20;
    VkBuffer b[2];
    VkDeviceMemory m[2];
    uint32_t *p[2];
    for (int i = 0; i < 2; i++) {
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(dev, &bci, NULL, &b[i]) != VK_SUCCESS) {
            FAIL("vulkan: no buffer\n");
            return;
        }
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, b[i], &req);
        int t = find_type(&mp, req.memoryTypeBits,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (t < 0) {
            FAIL("vulkan: no host-visible coherent type for bits 0x%x\n", req.memoryTypeBits);
            return;
        }
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = (uint32_t)t;
        VkResult r = vkAllocateMemory(dev, &mai, NULL, &m[i]);
        if (r != VK_SUCCESS) {
            FAIL("vulkan: allocation %d\n", r);
            return;
        }
        vkBindBufferMemory(dev, b[i], m[i], 0);
        r = vkMapMemory(dev, m[i], 0, VK_WHOLE_SIZE, 0, (void **)&p[i]);
        if (r != VK_SUCCESS) {
            FAIL("vulkan: map %d\n", r);
            return;
        }
        printf("gpuprobe: vulkan memory %d: type %d, %llu bytes mapped at %p\n", i, t,
               (unsigned long long)req.size, (void *)p[i]);
    }
    for (uint32_t i = 0; i < size / 4; i++) {
        p[0][i] = i * 2654435761u;
        p[1][i] = 0;
    }
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.queueFamilyIndex = family;
    VkCommandPool pool;
    vkCreateCommandPool(dev, &cpi, NULL, &pool);
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb;
    vkAllocateCommandBuffers(dev, &cai, &cb);
    VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &cbi);
    VkBufferCopy copy = {0, 0, size};
    vkCmdCopyBuffer(cb, b[0], b[1], 1, &copy);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                         &mb, 0, NULL, 0, NULL);
    vkCmdFillBuffer(cb, b[1], size / 2, size / 2, 0xA5A5A5A5u);
    VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb,
                         0, NULL, 0, NULL);
    vkEndCommandBuffer(cb);
    VkQueue q;
    vkGetDeviceQueue(dev, family, 0, &q);
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    vkCreateFence(dev, &fci, NULL, &fence);
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    VkResult r = vkQueueSubmit(q, 1, &si, fence);
    if (r == VK_SUCCESS)
        r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
    if (r != VK_SUCCESS) {
        FAIL("vulkan: submit or fence %d\n", r);
    } else {
        int bad = -1;
        for (uint32_t i = 0; i < size / 4 && bad < 0; i++) {
            uint32_t want = i < size / 8 ? i * 2654435761u : 0xA5A5A5A5u;
            if (p[1][i] != want)
                bad = (int)i;
        }
        if (bad >= 0)
            FAIL("vulkan: copied memory wrong at word %d: 0x%08x\n", bad, p[1][bad]);
        else
            printf("gpuprobe: vulkan memory: GPU copy and fill of 1 MiB read back ok\n");
    }
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    for (int i = 0; i < 2; i++) {
        vkUnmapMemory(dev, m[i]);
        vkDestroyBuffer(dev, b[i], NULL);
        vkFreeMemory(dev, m[i], NULL);
    }
    // 64 MiB, eight times: the host maps and unmaps its memory in the guest
    int t = find_type(&mp, ~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    for (int round = 0; round < 8 && t >= 0; round++) {
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = 64u << 20;
        mai.memoryTypeIndex = (uint32_t)t;
        VkDeviceMemory big;
        r = vkAllocateMemory(dev, &mai, NULL, &big);
        if (r != VK_SUCCESS) {
            FAIL("vulkan: 64 MiB allocation %d in round %d\n", r, round);
            return;
        }
        uint8_t *bp;
        r = vkMapMemory(dev, big, 0, VK_WHOLE_SIZE, 0, (void **)&bp);
        if (r != VK_SUCCESS) {
            FAIL("vulkan: 64 MiB map %d in round %d\n", r, round);
            vkFreeMemory(dev, big, NULL);
            return;
        }
        for (size_t o = 0; o < (64u << 20); o += 4096)
            bp[o] = (uint8_t)(o >> 12) ^ (uint8_t)round;
        int bad = 0;
        for (size_t o = 0; o < (64u << 20); o += 4096)
            bad |= bp[o] != ((uint8_t)(o >> 12) ^ (uint8_t)round);
        vkUnmapMemory(dev, big);
        vkFreeMemory(dev, big, NULL);
        if (bad) {
            FAIL("vulkan: 64 MiB memory did not keep its writes in round %d\n", round);
            return;
        }
    }
    printf("gpuprobe: vulkan memory: 64 MiB mapped, written and freed 8 times\n");
    // Small and odd sizes, 16 of each alive at once: every byte written,
    // then read back after all were written (no two share host memory)
    static const VkDeviceSize sizes[] = {1, 256, 4096, 12288, 16384, 20480, 65536 + 4096};
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0] && t >= 0; s++) {
        VkDeviceMemory mem[16];
        uint8_t *ptr[16];
        int n = 0;
        for (; n < 16; n++) {
            VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = sizes[s];
            mai.memoryTypeIndex = (uint32_t)t;
            r = vkAllocateMemory(dev, &mai, NULL, &mem[n]);
            if (r != VK_SUCCESS) {
                FAIL("vulkan: %llu-byte allocation %d\n", (unsigned long long)sizes[s], r);
                break;
            }
            r = vkMapMemory(dev, mem[n], 0, VK_WHOLE_SIZE, 0, (void **)&ptr[n]);
            if (r != VK_SUCCESS) {
                FAIL("vulkan: %llu-byte map %d\n", (unsigned long long)sizes[s], r);
                vkFreeMemory(dev, mem[n], NULL);
                break;
            }
            for (VkDeviceSize o = 0; o < sizes[s]; o++)
                ptr[n][o] = (uint8_t)(o * 7 + (VkDeviceSize)n * 31 + s);
        }
        int bad = -1;
        for (int i = 0; i < n; i++) {
            for (VkDeviceSize o = 0; o < sizes[s] && bad < 0; o++)
                if (ptr[i][o] != (uint8_t)(o * 7 + (VkDeviceSize)i * 31 + s))
                    bad = i;
            vkUnmapMemory(dev, mem[i]);
            vkFreeMemory(dev, mem[i], NULL);
        }
        if (n < 16)
            return;
        if (bad >= 0) {
            FAIL("vulkan: %llu-byte allocation %d lost its bytes\n", (unsigned long long)sizes[s],
                 bad);
            return;
        }
    }
    printf("gpuprobe: vulkan memory: 16 allocations each of 1 B to 68 KiB mapped and kept apart\n");
}

static atomic_int vk_done;

static void *vk_thread(void *arg)
{
    (void)arg;
    PFN_vkEnumerateInstanceVersion enum_version =
        (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    uint32_t iv = 0;
    VkResult r = enum_version ? enum_version(&iv) : VK_ERROR_INITIALIZATION_FAILED;
    printf("gpuprobe: vulkan instance version: %d %u.%u.%u\n", r, VK_VERSION_MAJOR(iv),
           VK_VERSION_MINOR(iv), VK_VERSION_PATCH(iv));
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "gpuprobe";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    r = vkCreateInstance(&ici, NULL, &inst);
    printf("gpuprobe: vulkan instance: %d\n", r);
    if (r != VK_SUCCESS)
        goto out;
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    {
        IFN(vkEnumeratePhysicalDevices);
        IFN(vkGetPhysicalDeviceProperties);
        IFN(vkGetPhysicalDeviceMemoryProperties);
        IFN(vkGetPhysicalDeviceQueueFamilyProperties);
        IFN(vkGetPhysicalDeviceFeatures);
        IFN(vkEnumerateDeviceExtensionProperties);
        IFN(vkCreateDevice);
        IFN(vkDestroyInstance);
        uint32_t n = 0;
        r = vkEnumeratePhysicalDevices(inst, &n, NULL);
        printf("gpuprobe: vulkan physical devices: %d %u\n", r, n);
        VkPhysicalDevice pd[4];
        if (n > 4)
            n = 4;
        vkEnumeratePhysicalDevices(inst, &n, pd);
        for (uint32_t i = 0; i < n; i++) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(pd[i], &p);
            printf("gpuprobe: vulkan device %u: %s | api %u.%u.%u | driver 0x%x | vendor 0x%x | "
                   "type %d\n",
                   i, p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion),
                   VK_VERSION_PATCH(p.apiVersion), p.driverVersion, p.vendorID, p.deviceType);
            // what ANGLE's Vulkan back end weighs for its ES version
            VkPhysicalDeviceFeatures f;
            vkGetPhysicalDeviceFeatures(pd[i], &f);
            const VkPhysicalDeviceLimits *l = &p.limits;
            printf("gpuprobe: vulkan device %u features: standardSampleLocations %u "
                   "independentBlend %u vertexPipelineStoresAndAtomics %u "
                   "fragmentStoresAndAtomics %u geometryShader %u tessellationShader %u "
                   "imageCubeArray %u sampleRateShading %u shaderImageGatherExtended %u\n",
                   i, l->standardSampleLocations, f.independentBlend,
                   f.vertexPipelineStoresAndAtomics, f.fragmentStoresAndAtomics, f.geometryShader,
                   f.tessellationShader, f.imageCubeArray, f.sampleRateShading,
                   f.shaderImageGatherExtended);
            printf("gpuprobe: vulkan device %u limits: storage buffers %u, uniform buffers %u, "
                   "vertex output components %u, vertex attribute offset %u, "
                   "storage images %u, samplers %u, color attachments %u\n",
                   i, l->maxPerStageDescriptorStorageBuffers,
                   l->maxPerStageDescriptorUniformBuffers, l->maxVertexOutputComponents,
                   l->maxVertexInputAttributeOffset, l->maxPerStageDescriptorStorageImages,
                   l->maxPerStageDescriptorSamplers, l->maxColorAttachments);
            uint32_t en = 0;
            vkEnumerateDeviceExtensionProperties(pd[i], NULL, &en, NULL);
            static VkExtensionProperties ext[512];
            if (en > 512)
                en = 512;
            vkEnumerateDeviceExtensionProperties(pd[i], NULL, &en, ext);
            printf("gpuprobe: vulkan device %u extensions (%u):", i, en);
            for (uint32_t e = 0; e < en; e++)
                printf(" %s", ext[e].extensionName);
            printf("\n");
            VkPhysicalDeviceMemoryProperties m;
            vkGetPhysicalDeviceMemoryProperties(pd[i], &m);
            for (uint32_t t = 0; t < m.memoryTypeCount; t++)
                printf("gpuprobe: vulkan device %u memory type %u: flags 0x%x heap %u (%llu MiB)\n",
                       i, t, m.memoryTypes[t].propertyFlags, m.memoryTypes[t].heapIndex,
                       (unsigned long long)(m.memoryHeaps[m.memoryTypes[t].heapIndex].size >> 20));
            uint32_t qn = 0;
            VkQueueFamilyProperties q[8];
            vkGetPhysicalDeviceQueueFamilyProperties(pd[i], &qn, NULL);
            if (qn > 8)
                qn = 8;
            vkGetPhysicalDeviceQueueFamilyProperties(pd[i], &qn, q);
            for (uint32_t f = 0; f < qn; f++)
                printf("gpuprobe: vulkan device %u queue family %u: flags 0x%x count %u\n", i, f,
                       q[f].queueFlags, q[f].queueCount);
            float prio = 1.0f;
            VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            qci.queueFamilyIndex = 0;
            qci.queueCount = 1;
            qci.pQueuePriorities = &prio;
            VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            dci.queueCreateInfoCount = 1;
            dci.pQueueCreateInfos = &qci;
            VkDevice dev = VK_NULL_HANDLE;
            r = vkCreateDevice(pd[i], &dci, NULL, &dev);
            printf("gpuprobe: vulkan device %u create: %d\n", i, r);
            if (r == VK_SUCCESS) {
                if (i == 0)
                    check_memory(pd[i], dev, 0);
                DFN(vkDestroyDevice);
                vkDestroyDevice(dev, NULL);
            }
        }
        vkDestroyInstance(inst, NULL);
    }
out:
    fflush(stdout);
    atomic_store_explicit(&vk_done, 1, memory_order_release);
    return NULL;
}

static void probe_vulkan(void)
{
    void *lib = dlopen("libvulkan.so", RTLD_NOW);
    if (!lib) {
        printf("gpuprobe: vulkan: no loader: %s\n", dlerror());
        return;
    }
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) {
        printf("gpuprobe: vulkan: no vkGetInstanceProcAddr\n");
        return;
    }
    pthread_t t;
    if (pthread_create(&t, NULL, vk_thread, NULL) != 0) {
        printf("gpuprobe: vulkan: no thread\n");
        return;
    }
    for (int i = 0; i < 2000 && !atomic_load_explicit(&vk_done, memory_order_acquire); i++)
        usleep(10000);
    if (!atomic_load_explicit(&vk_done, memory_order_acquire)) {
        printf("gpuprobe: vulkan: HANG: no answer in 20 s\n");
        hung = 1;
        return;
    }
    pthread_join(t, NULL);
}

// Video through an external texture, as a SurfaceTexture shows it (a game's
// video background): an H.264 stream of VFRAMES frames of VW x VH (four
// solid quadrants, the second half of the frames with the colours moved one
// quadrant on, written here: make_stream), decoded by the given decoder
// (default: the first for video/avc) into the buffers of an AImageReader
// (GPU-sampled, as a SurfaceTexture's), each frame's buffer bound as an EGL
// image to a GL_TEXTURE_EXTERNAL_OES texture, drawn by a samplerExternalOES
// shader and read back. As SurfaceTexture's GLConsumer, one EGL image per
// buffer, made the first time the buffer comes and bound again each time
// it comes back. Every frame must show its own quadrants: at each
// quadrant's centre every channel within VTOLERANCE of the colour's as
// BT.601 limited range gives it (the stream carries no colour information
// and its decoders tag it so; another matrix or range is off by 20 or
// more). A line per frame (its buffer, the colours found and their
// pixels), then the decoder's buffers and the result. The codec services
// call back into this process (binder threads, from libbinder_ndk).
#define VW 320
#define VH 240
#define VFRAMES 24
#define VOUT 64
#define VFRAME_US 33333
#define VTOLERANCE 8

static const struct {
    uint8_t y, u, v;  // BT.601, limited range
    uint8_t r, g, b;
    const char *name;
} vcolors[4] = {
    {81, 90, 240, 255, 0, 0, "red"},
    {145, 54, 34, 0, 255, 0, "green"},
    {41, 240, 110, 0, 0, 255, "blue"},
    {235, 128, 128, 255, 255, 255, "white"},
};

// the colour of quadrant q (0 top left, 1 top right, 2 bottom left, 3 bottom
// right) of frame f
static int vcolor(int f, int q) { return f < VFRAMES / 2 ? q : (q + 1) % 4; }

static atomic_int video_done;

struct access_unit {
    uint8_t *data;
    size_t size;
    uint32_t flags;
    int64_t pts;
};
static const char *video_decoder;

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// The H.264 stream, written here: every frame an IDR picture whose
// macroblocks are all I_PCM (their samples carried as they are), so no
// encoder is needed and every decoder must give the samples back exactly.
// Baseline profile, CAVLC, pic_order_cnt_type 2 (output in decoding order).
struct bits {
    uint8_t *b;
    size_t n, cap;
    uint32_t acc;
    int nacc;
};

static void put(struct bits *w, uint32_t v, int count)
{
    for (int i = count - 1; i >= 0; i--) {
        w->acc = (w->acc << 1) | ((v >> i) & 1);
        if (++w->nacc == 8) {
            if (w->n == w->cap) {
                w->cap = w->cap ? 2 * w->cap : 4096;
                w->b = realloc(w->b, w->cap);
            }
            w->b[w->n++] = (uint8_t)w->acc;
            w->acc = 0;
            w->nacc = 0;
        }
    }
}

static void put_ue(struct bits *w, uint32_t v)
{
    int len = 0;
    while ((v + 1) >> (len + 1))
        len++;
    put(w, 0, len);
    put(w, v + 1, len + 1);
}

static void put_se(struct bits *w, int32_t v) { put_ue(w, v > 0 ? 2 * (uint32_t)v - 1 : 2 * (uint32_t)-v); }

static void put_trailing(struct bits *w)
{
    put(w, 1, 1);
    while (w->nacc)
        put(w, 0, 1);
}

// a NAL unit with its start code, the payload with emulation prevention
static void nal(struct access_unit *au, int ref_idc, int type, const struct bits *w)
{
    size_t cap = au->size + 5 + w->n + w->n / 2 + 1;
    au->data = realloc(au->data, cap);
    uint8_t *o = au->data + au->size;
    *o++ = 0, *o++ = 0, *o++ = 0, *o++ = 1;
    *o++ = (uint8_t)(ref_idc << 5 | type);
    int zeros = 0;
    for (size_t i = 0; i < w->n; i++) {
        if (zeros == 2 && w->b[i] <= 3) {
            *o++ = 3;
            zeros = 0;
        }
        *o++ = w->b[i];
        zeros = w->b[i] == 0 ? zeros + 1 : 0;
    }
    au->size = (size_t)(o - au->data);
}

// aus[0]: SPS and PPS (codec config), aus[1 + f]: frame f
static int make_stream(struct access_unit *aus)
{
    memset(aus, 0, sizeof *aus * (VFRAMES + 1));
    struct bits w = {0};
    put(&w, 66, 8);  // profile_idc: Baseline
    put(&w, 0xc0, 8);  // constraint_set0 and 1
    put(&w, 30, 8);  // level_idc 3.0
    put_ue(&w, 0);  // seq_parameter_set_id
    put_ue(&w, 0);  // log2_max_frame_num_minus4
    put_ue(&w, 2);  // pic_order_cnt_type
    put_ue(&w, 1);  // max_num_ref_frames
    put(&w, 0, 1);  // gaps_in_frame_num_value_allowed_flag
    put_ue(&w, VW / 16 - 1);
    put_ue(&w, VH / 16 - 1);
    put(&w, 1, 1);  // frame_mbs_only_flag
    put(&w, 1, 1);  // direct_8x8_inference_flag
    put(&w, 0, 1);  // frame_cropping_flag
    put(&w, 0, 1);  // vui_parameters_present_flag
    put_trailing(&w);
    nal(&aus[0], 3, 7, &w);
    w.n = 0;
    put_ue(&w, 0);  // pic_parameter_set_id
    put_ue(&w, 0);  // seq_parameter_set_id
    put(&w, 0, 1);  // entropy_coding_mode_flag: CAVLC
    put(&w, 0, 1);  // bottom_field_pic_order_in_frame_present_flag
    put_ue(&w, 0);  // num_slice_groups_minus1
    put_ue(&w, 0);  // num_ref_idx_l0_default_active_minus1
    put_ue(&w, 0);  // num_ref_idx_l1_default_active_minus1
    put(&w, 0, 1);  // weighted_pred_flag
    put(&w, 0, 2);  // weighted_bipred_idc
    put_se(&w, 0);  // pic_init_qp_minus26
    put_se(&w, 0);  // pic_init_qs_minus26
    put_se(&w, 0);  // chroma_qp_index_offset
    put(&w, 1, 1);  // deblocking_filter_control_present_flag
    put(&w, 0, 1);  // constrained_intra_pred_flag
    put(&w, 0, 1);  // redundant_pic_cnt_present_flag
    put_trailing(&w);
    nal(&aus[0], 3, 8, &w);
    aus[0].flags = AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
    for (int f = 0; f < VFRAMES; f++) {
        w.n = 0;
        put_ue(&w, 0);  // first_mb_in_slice
        put_ue(&w, 7);  // slice_type: I (all slices of the picture)
        put_ue(&w, 0);  // pic_parameter_set_id
        put(&w, 0, 4);  // frame_num (IDR)
        put_ue(&w, (uint32_t)f & 1);  // idr_pic_id: differs from the last IDR's
        put(&w, 0, 1);  // no_output_of_prior_pics_flag
        put(&w, 0, 1);  // long_term_reference_flag
        put_se(&w, 0);  // slice_qp_delta
        put_ue(&w, 1);  // disable_deblocking_filter_idc
        for (int my = 0; my < VH / 16; my++)
            for (int mx = 0; mx < VW / 16; mx++) {
                put_ue(&w, 25);  // mb_type: I_PCM
                while (w.nacc)
                    put(&w, 0, 1);  // pcm_alignment_zero_bit
                for (int y = my * 16; y < my * 16 + 16; y++)
                    for (int x = mx * 16; x < mx * 16 + 16; x++)
                        put(&w, vcolors[vcolor(f, (y >= VH / 2) * 2 + (x >= VW / 2))].y, 8);
                for (int plane = 0; plane < 2; plane++)
                    for (int y = my * 8; y < my * 8 + 8; y++)
                        for (int x = mx * 8; x < mx * 8 + 8; x++) {
                            int c = vcolor(f, (y >= VH / 4) * 2 + (x >= VW / 4));
                            put(&w, plane ? vcolors[c].v : vcolors[c].u, 8);
                        }
            }
        put_trailing(&w);
        nal(&aus[1 + f], 3, 5, &w);
        aus[1 + f].pts = (int64_t)f * VFRAME_US;
    }
    free(w.b);
    size_t bytes = 0;
    for (int i = 0; i <= VFRAMES; i++)
        bytes += aus[i].size;
    printf("gpuprobe: video: %d frames of %dx%d (H.264 Baseline, I_PCM), %zu bytes\n", VFRAMES, VW,
           VH, bytes);
    return VFRAMES + 1;
}

struct video_gl {
    EGLDisplay dpy;
    GLuint prog, tex, fbo, out, vbo;
    struct {
        AHardwareBuffer *buffer;
        EGLImageKHR image;
    } images[32];
    int nimages;
};

static int buffer_index(struct video_gl *g, AHardwareBuffer *b)
{
    for (int i = 0; i < g->nimages; i++)
        if (g->images[i].buffer == b)
            return i;
    return -1;
}

static EGLImageKHR image_of(struct video_gl *g, AHardwareBuffer *b)
{
    for (int i = 0; i < g->nimages; i++)
        if (g->images[i].buffer == b)
            return g->images[i].image;
    if (g->nimages == 32)
        return EGL_NO_IMAGE_KHR;
    static PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC get_client_buffer;
    static PFNEGLCREATEIMAGEKHRPROC create_image;
    if (!get_client_buffer) {
        get_client_buffer = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)eglGetProcAddress(
            "eglGetNativeClientBufferANDROID");
        create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    }
    if (!get_client_buffer || !create_image)
        return EGL_NO_IMAGE_KHR;
    const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR img = create_image(g->dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                   get_client_buffer(b), attrs);
    if (img == EGL_NO_IMAGE_KHR)
        return img;
    AHardwareBuffer_acquire(b);
    g->images[g->nimages].buffer = b;
    g->images[g->nimages].image = img;
    g->nimages++;
    return img;
}

// draws the buffer through an external texture, reads the quadrants'
// centres: the colour index of each, -1 for none
static int draw_frame(struct video_gl *g, AHardwareBuffer *b, int quad[4], uint8_t px[4][4])
{
    static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC target;
    if (!target)
        target = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress(
            "glEGLImageTargetTexture2DOES");
    EGLImageKHR img = image_of(g, b);
    if (img == EGL_NO_IMAGE_KHR || !target) {
        FAIL("video: no EGL image of the buffer (0x%04x)\n", eglGetError());
        return -1;
    }
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, g->tex);
    target(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES)img);
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glViewport(0, 0, VOUT, VOUT);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(g->prog);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    static uint8_t all[VOUT * VOUT * 4];
    glReadPixels(0, 0, VOUT, VOUT, GL_RGBA, GL_UNSIGNED_BYTE, all);
    GLenum e = glGetError();
    if (e != GL_NO_ERROR) {
        FAIL("video: GL error 0x%x drawing the frame\n", e);
        return -1;
    }
    for (int q = 0; q < 4; q++) {
        // row r of the readback is the image's row r * VH / VOUT: the
        // external texture's t = 0 is the buffer's first row (the top)
        int x = VOUT / 4 + (q & 1) * VOUT / 2, y = VOUT / 4 + (q >> 1) * VOUT / 2;
        const uint8_t *p = all + (y * VOUT + x) * 4;
        memcpy(px[q], p, 4);
        quad[q] = -1;
        for (int c = 0; c < 4; c++) {
            int dr = abs(p[0] - vcolors[c].r), dg = abs(p[1] - vcolors[c].g),
                db = abs(p[2] - vcolors[c].b);
            if (dr <= VTOLERANCE && dg <= VTOLERANCE && db <= VTOLERANCE)
                quad[q] = c;
        }
    }
    return 0;
}

static int video_gl_init(struct video_gl *g)
{
    static const char *vs = "attribute vec2 pos;\n"
                            "varying vec2 tc;\n"
                            "void main() { tc = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";
    static const char *fs = "#extension GL_OES_EGL_image_external : require\n"
                            "precision mediump float;\n"
                            "uniform samplerExternalOES t;\n"
                            "varying vec2 tc;\n"
                            "void main() { gl_FragColor = texture2D(t, tc); }\n";
    GLuint v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
    g->prog = glCreateProgram();
    glAttachShader(g->prog, v);
    glAttachShader(g->prog, f);
    glBindAttribLocation(g->prog, 0, "pos");
    glLinkProgram(g->prog);
    GLint ok = 0;
    glGetProgramiv(g->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        glGetShaderInfoLog(f, sizeof log, NULL, log);
        FAIL("video: external texture program not linked: %s\n", log);
        return -1;
    }
    glGenTextures(1, &g->tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, g->tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenTextures(1, &g->out);
    glBindTexture(GL_TEXTURE_2D, g->out);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, VOUT, VOUT);
    glGenFramebuffers(1, &g->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->out, 0);
    static const float tri[] = {-1, -1, 3, -1, -1, 3};  // covers the framebuffer
    glGenBuffers(1, &g->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
    return 0;
}

static void quad_names(char *s, size_t n, const int quad[4], uint8_t px[4][4])
{
    s[0] = 0;
    for (int q = 0; q < 4; q++) {
        size_t l = strlen(s);
        snprintf(s + l, n - l, "%s%s (%u,%u,%u)", q ? ", " : "",
                 quad[q] >= 0 ? vcolors[quad[q]].name : "none", px[q][0], px[q][1], px[q][2]);
    }
}

static void decode_and_draw(struct video_gl *g, struct access_unit *aus, int n)
{
    AImageReader *reader = NULL;
    if (AImageReader_newWithUsage(VW, VH, AIMAGE_FORMAT_PRIVATE,
                                  AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 4, &reader) != AMEDIA_OK) {
        FAIL("video: no image reader\n");
        return;
    }
    ANativeWindow *win = NULL;
    AImageReader_getWindow(reader, &win);
    AMediaCodec *dec = video_decoder ? AMediaCodec_createCodecByName(video_decoder)
                                     : AMediaCodec_createDecoderByType("video/avc");
    if (!dec) {
        FAIL("video: no decoder %s\n", video_decoder ? video_decoder : "for video/avc");
        AImageReader_delete(reader);
        return;
    }
    char name[96] = "?", *got = NULL;
    if (AMediaCodec_getName(dec, &got) == AMEDIA_OK && got) {
        snprintf(name, sizeof name, "%s", got);
        AMediaCodec_releaseName(dec, got);
    }
    AMediaFormat *fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, "mime", "video/avc");
    AMediaFormat_setInt32(fmt, "width", VW);
    AMediaFormat_setInt32(fmt, "height", VH);
    AMediaFormat_setInt32(fmt, "max-input-size", VW * VH * 2);
    media_status_t st = AMediaCodec_configure(dec, fmt, win, NULL, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK || AMediaCodec_start(dec) != AMEDIA_OK) {
        FAIL("video: decoder %s not configured (%d)\n", name, st);
        AMediaCodec_delete(dec);
        AImageReader_delete(reader);
        return;
    }
    int fed = 0, drawn = 0, right = 0, eos = 0, first_wrong = -1, buffers_seen = 0;
    char first[200] = "", last[200] = "", wrong[200] = "";
    AHardwareBuffer_Desc desc = {0};
    int64_t deadline = now_ms() + 90000;
    while (!eos && now_ms() < deadline) {
        if (fed <= n) {
            ssize_t i = AMediaCodec_dequeueInputBuffer(dec, 0);
            if (i >= 0) {
                size_t size = 0;
                uint8_t *b = AMediaCodec_getInputBuffer(dec, (size_t)i, &size);
                if (fed < n && b && size >= aus[fed].size) {
                    memcpy(b, aus[fed].data, aus[fed].size);
                    AMediaCodec_queueInputBuffer(dec, (size_t)i, 0, aus[fed].size,
                                                 (uint64_t)aus[fed].pts, aus[fed].flags);
                } else {
                    AMediaCodec_queueInputBuffer(dec, (size_t)i, 0, 0, 0,
                                                 AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    fed = n;
                }
                fed++;
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t o = AMediaCodec_dequeueOutputBuffer(dec, &info, 0);
        if (o < 0) {
            usleep(5000);
            continue;
        }
        eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        int render = !eos || info.size > 0;
        AMediaCodec_releaseOutputBuffer(dec, (size_t)o, render);
        if (!render)
            continue;
        AImage *img = NULL;
        for (int64_t until = now_ms() + 2000; now_ms() < until;) {
            if (AImageReader_acquireNextImage(reader, &img) == AMEDIA_OK)
                break;
            img = NULL;
            usleep(2000);
        }
        if (!img) {
            if (!eos)
                FAIL("video: no image within 2 s of the decoder's frame at %lld us\n",
                     (long long)info.presentationTimeUs);
            continue;
        }
        int64_t ts = 0;
        AImage_getTimestamp(img, &ts);
        int f = (int)((ts / 1000 + VFRAME_US / 2) / VFRAME_US);
        AHardwareBuffer *hb = NULL;
        AImage_getHardwareBuffer(img, &hb);
        int quad[4];
        uint8_t px[4][4];
        if (hb && desc.format == 0)
            AHardwareBuffer_describe(hb, &desc);

        if (hb && draw_frame(g, hb, quad, px) == 0) {
            int ok = 1;
            for (int q = 0; q < 4; q++)
                ok &= quad[q] == vcolor(f, q);
            char s[200];
            quad_names(s, sizeof s, quad, px);
            printf("gpuprobe: video: frame %d (buffer %d)%s: %s\n", f, buffer_index(g, hb),
                   ok ? "" : " (wrong)", s);
            if (!drawn)
                snprintf(first, sizeof first, "frame %d: %s", f, s);
            snprintf(last, sizeof last, "frame %d: %s", f, s);
            if (!ok && first_wrong < 0) {
                first_wrong = f;
                snprintf(wrong, sizeof wrong, "%s", s);
            }
            drawn++;
            right += ok;
        }
        AImage_delete(img);
    }
    buffers_seen = g->nimages;
    printf("gpuprobe: video: decoder %s into %d buffers of format 0x%x (usage 0x%llx); first %s; "
           "last %s\n",
           name, buffers_seen, desc.format, (unsigned long long)desc.usage, first,
           last);
    if (!eos)
        FAIL("video: the decoder did not finish in 90 s (%d of %d units in, %d frames drawn)\n",
             fed, n, drawn);
    else if (drawn < VFRAMES)
        FAIL("video: %d of %d frames drawn\n", drawn, VFRAMES);
    if (first_wrong >= 0) {
        int want[4];
        for (int q = 0; q < 4; q++)
            want[q] = vcolor(first_wrong, q);
        FAIL("video: %d of %d frames drawn wrong; frame %d drawn %s, sent %s, %s, %s, %s\n",
             drawn - right, drawn, first_wrong, wrong, vcolors[want[0]].name,
             vcolors[want[1]].name, vcolors[want[2]].name, vcolors[want[3]].name);
    } else if (drawn == VFRAMES) {
        printf("gpuprobe: video: %d frames drawn through an external texture, each as sent\n",
               drawn);
    }
    AMediaCodec_stop(dec);
    AMediaCodec_delete(dec);
    AImageReader_delete(reader);
}

static void *video_thread(void *arg)
{
    (void)arg;
    struct video_gl g = {0};
    g.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE,
                           EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE,
                           8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    const EGLint pba[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    const EGLint cv3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    EGLSurface pb = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    struct access_unit aus[VFRAMES + 1];
    int naus = 0;
    if (!eglInitialize(g.dpy, &maj, &min) || !eglChooseConfig(g.dpy, want, &cfg, 1, &n) || n < 1 ||
        (pb = eglCreatePbufferSurface(g.dpy, cfg, pba)) == EGL_NO_SURFACE ||
        (ctx = eglCreateContext(g.dpy, cfg, EGL_NO_CONTEXT, cv3)) == EGL_NO_CONTEXT ||
        !eglMakeCurrent(g.dpy, pb, pb, ctx)) {
        FAIL("video: no ES 3 context on a pbuffer (0x%04x)\n", eglGetError());
        goto out;
    }
    printf("gpuprobe: video: context %s | %s\n", (const char *)glGetString(GL_VERSION),
           (const char *)glGetString(GL_RENDERER));
    if (video_gl_init(&g) != 0)
        goto out;
    naus = make_stream(aus);
    if (naus > 0)
        decode_and_draw(&g, aus, naus);
    for (int i = 0; i < naus; i++)
        free(aus[i].data);
out:
    fflush(stdout);
    atomic_store_explicit(&video_done, 1, memory_order_release);
    return NULL;
}

static void probe_video(void)
{
    // the codec services call back into this process (its buffers' pool,
    // the output buffers' allocator): binder threads to answer them, from
    // the platform's libbinder_ndk (not in the NDK's API)
    void *binder = dlopen("libbinder_ndk.so", RTLD_NOW);
    bool (*max_threads)(uint32_t) =
        binder ? (bool (*)(uint32_t))dlsym(binder, "ABinderProcess_setThreadPoolMaxThreadCount") : NULL;
    void (*start_pool)(void) =
        binder ? (void (*)(void))dlsym(binder, "ABinderProcess_startThreadPool") : NULL;
    if (!max_threads || !start_pool) {
        FAIL("video: no binder thread pool (libbinder_ndk: %s)\n", dlerror());
        return;
    }
    max_threads(4);
    start_pool();
    pthread_t t;
    if (pthread_create(&t, NULL, video_thread, NULL) != 0) {
        printf("gpuprobe: video: no thread\n");
        return;
    }
    for (int i = 0; i < 18000 && !atomic_load_explicit(&video_done, memory_order_acquire); i++)
        usleep(10000);
    if (!atomic_load_explicit(&video_done, memory_order_acquire)) {
        printf("gpuprobe: video: HANG: not done in 180 s\n");
        hung = 1;
        return;
    }
    pthread_join(t, NULL);
}

int main(int argc, char **argv)
{
    int egl = 1, vk = 1, es1 = 0, video = 0;
    if (argc > 1 && strcmp(argv[1], "egl") == 0)
        vk = 0;
    if (argc > 1 && strcmp(argv[1], "vulkan") == 0)
        egl = 0;
    if (argc > 1 && strcmp(argv[1], "es1") == 0) {
        vk = 0;
        es1 = 1;
    }
    if (argc > 1 && strcmp(argv[1], "video") == 0) {
        egl = vk = 0;
        video = 1;
        video_decoder = argc > 2 ? argv[2] : NULL;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (video)
        probe_video();
    if (egl)
        probe_egl(es1);
    if (vk)
        probe_vulkan();
    fflush(stdout);
    _exit(hung ? 1 : failed ? 2 : 0);
}
