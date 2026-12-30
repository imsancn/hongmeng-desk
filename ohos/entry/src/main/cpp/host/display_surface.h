// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../shared/perf_obs.h"
#include "capture_path.h"
#include "idle_throttle.h"
#include "pacer.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <dlfcn.h>
#include <hilog/log.h>
#include <native_buffer/graphic_error_code.h>
#include <native_buffer/native_buffer.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>
#include <poll.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <mutex>
#include <thread>
#include <vector>

#ifndef HMDESK_FENCE_TIMEOUT_MS
#define HMDESK_FENCE_TIMEOUT_MS 100
#endif

#ifndef HMDESK_ZERO_REPACK
#define HMDESK_ZERO_REPACK 1
#endif

// Alternative output for the same OS-controlled AVScreenCapture. No framebuffer,
// privileged services or window enumeration. The only producer is the OS capture API.
namespace display_surface {
// Resolve the public entry points against the current EGL context. A valid
// eglMakeCurrent alone does not guarantee that the linked GLES dispatch works.
#define HMDESK_GL_FUNCTIONS(X)                                                                               \
    X(glGetString)                                                                                           \
    X(glGetError)                                                                                            \
    X(glCreateProgram)                                                                                       \
    X(glDeleteProgram)                                                                                       \
    X(glCreateShader) X(glShaderSource) X(glCompileShader) X(glGetShaderiv) X(glGetShaderInfoLog)            \
        X(glAttachShader) X(glDeleteShader) X(glBindAttribLocation) X(glLinkProgram) X(glGetProgramiv)       \
            X(glGetUniformLocation) X(glUseProgram) X(glUniform1i) X(glUniformMatrix4fv) X(glViewport)       \
                X(glActiveTexture) X(glGenTextures) X(glBindTexture) X(glTexParameteri) X(glDeleteTextures)  \
                    X(glVertexAttribPointer) X(glEnableVertexAttribArray) X(glDrawArrays) X(glReadPixels)
struct Context {
#define HMDESK_GL_DECLARE(name) decltype(&::name) name = &::name;
    HMDESK_GL_FUNCTIONS(HMDESK_GL_DECLARE)
#undef HMDESK_GL_DECLARE
    void resolve() {
#define HMDESK_GL_LOAD(name)                                                                                 \
    if (auto proc = eglGetProcAddress(#name))                                                                \
        name = reinterpret_cast<decltype(name)>(proc);
        HMDESK_GL_FUNCTIONS(HMDESK_GL_LOAD)
#undef HMDESK_GL_LOAD
    }
#undef HMDESK_GL_FUNCTIONS
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig eglConfig = nullptr;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface target = EGL_NO_SURFACE;
    OH_NativeImage* image = nullptr;
    OHNativeWindow* window = nullptr; // owned by OH_NativeImage
    GLuint tex = 0, program = 0;
    GLenum textureTarget = GL_TEXTURE_2D;
    GLint matrix = -1;
    int width = 0, height = 0;
    bool current = false;
    std::vector<unsigned char> rgba;

    Context() = default;
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    ~Context() {
        if (image) {
            OH_NativeImage_UnsetOnFrameAvailableListener(image);
            OH_NativeImage_Destroy(&image);
        }
        if (current) {
            if (program)
                glDeleteProgram(program);
            if (tex)
                glDeleteTextures(1, &tex);
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (target != EGL_NO_SURFACE)
            eglDestroySurface(display, target);
        if (ctx != EGL_NO_CONTEXT)
            eglDestroyContext(display, ctx);
        // The default EGL display is shared with ArkUI. Release only our thread.
        eglReleaseThread();
    }

    bool shader(GLuint program, GLenum type, const char* source) {
        GLuint id = glCreateShader(type);
        if (!id)
            return false;
        glShaderSource(id, 1, &source, nullptr);
        glCompileShader(id);
        GLint ok = 0;
        glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
        if (ok) {
            glAttachShader(program, id);
        } else {
            char info[240]{};
            glGetShaderInfoLog(id, sizeof(info), nullptr, info);
            // Only built-in GLSL programs are compiled, never peer-provided text.
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0x3200, "HMDeskHost",
                         "builtin shader type=%{public}d failed %{public}s", int(type), info);
        }
        glDeleteShader(id);
        return ok != 0;
    }

    int init(int w, int h, OH_OnFrameAvailableListener listener) {
        width = w;
        height = h;
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) ||
            !eglBindAPI(EGL_OPENGL_ES_API))
            return -401;
        EGLConfig config = nullptr;
        EGLint count = 0;
        const EGLint attrs[] = {EGL_SURFACE_TYPE,
                                EGL_PBUFFER_BIT,
                                EGL_RENDERABLE_TYPE,
                                EGL_OPENGL_ES3_BIT,
                                EGL_RED_SIZE,
                                8,
                                EGL_GREEN_SIZE,
                                8,
                                EGL_BLUE_SIZE,
                                8,
                                EGL_ALPHA_SIZE,
                                8,
                                EGL_NONE};
        if (!eglChooseConfig(display, attrs, &config, 1, &count) || count < 1)
            return -402;
        const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        ctx = eglCreateContext(display, config, EGL_NO_CONTEXT, ctxAttrs);
        if (ctx == EGL_NO_CONTEXT)
            return -403;
        const EGLint pb[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE};
        target = eglCreatePbufferSurface(display, config, pb);
        if (target == EGL_NO_SURFACE || !eglMakeCurrent(display, target, target, ctx))
            return -404;
        current = true;
        resolve();
        if (!glGetString(GL_VERSION))
            return -417;
        // GL readback starts on the lower row. Request the top row there and
        // use the native transform (including its texture convention) exactly once.
        const char* vertex = R"GL(
            attribute vec2 p;
            uniform mat4 m;
            varying vec2 uv;
            void main() {
                gl_Position=vec4(p,0.0,1.0);
                uv=(m*vec4(0.5+p.x*0.5,0.5-p.y*0.5,0.0,1.0)).xy;
            }
        )GL";
        const char* externalFragment = R"GL(
            #extension GL_OES_EGL_image_external : require
            precision mediump float;
            varying vec2 uv;
            uniform samplerExternalOES screen;
            void main() { gl_FragColor=texture2D(screen,uv); }
        )GL";
        // With a packed RGB producer, OH_NativeImage can bind a 2D texture
        // on renderers that expose EGL images but no external OES sampler.
        const char* regularFragment = R"GL(
            precision mediump float;
            varying vec2 uv;
            uniform sampler2D frame;
            void main() { gl_FragColor=texture2D(frame,uv); }
        )GL";
        const auto* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        const auto has = [extensions](std::string_view name) {
            std::string_view list = extensions ? extensions : "";
            while (!list.empty()) {
                auto end = list.find(' ');
                if (list.substr(0, end) == name)
                    return true;
                if (end == list.npos)
                    break;
                list.remove_prefix(end + 1);
            }
            return false;
        };
        const bool external = has("GL_OES_EGL_image_external");
        const bool imageSupport = has("GL_OES_EGL_image");
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost", "imageSupport=%{public}d external=%{public}d",
                     int(imageSupport), int(external));
        program = glCreateProgram();
        if (!program)
            return -405;
        if (!shader(program, GL_VERTEX_SHADER, vertex))
            return -418;
        if (external && shader(program, GL_FRAGMENT_SHADER, externalFragment)) {
            textureTarget = GL_TEXTURE_EXTERNAL_OES;
        } else if (!imageSupport || !shader(program, GL_FRAGMENT_SHADER, regularFragment)) {
            return -416;
        }
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost", "texture=%{public}d", int(textureTarget));
        glBindAttribLocation(program, 0, "p");
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked)
            return -406;
        matrix = glGetUniformLocation(program, "m");
        glUseProgram(program);
        glUniform1i(glGetUniformLocation(program, textureTarget == GL_TEXTURE_2D ? "frame" : "screen"), 0);
        glViewport(0, 0, w, h);
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &tex);
        glBindTexture(textureTarget, tex);
        glTexParameteri(textureTarget, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(textureTarget, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (!tex || matrix < 0 || glGetError() != GL_NO_ERROR)
            return -407;
        image = OH_NativeImage_Create(tex, textureTarget);
        if (!image)
            return -408;
        window = OH_NativeImage_AcquireNativeWindow(image);
        if (!window || OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, w, h))
            return -409;
        if (OH_NativeImage_SetOnFrameAvailableListener(image, listener))
            return -410;
        rgba.resize(static_cast<size_t>(w) * h * 4);
        return 0;
    }

    int read() {
        GLfloat transform[16]{};
        if (OH_NativeImage_GetTransformMatrixV2(image, transform))
            return -411;
        static constexpr GLfloat corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
        glBindTexture(textureTarget, tex);
        glUniformMatrix4fv(matrix, 1, GL_FALSE, transform);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
        glEnableVertexAttribArray(0);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (glGetError() != GL_NO_ERROR)
            return -412;
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        return glGetError() == GL_NO_ERROR ? 0 : -413;
    }
};

using Send = void (*)(const uint8_t*, int, int, int, bool, int);

enum class SkipReason { None = 0, Standby = 1, Rate = 2, Stop = 3 };

struct CaptureCounters {
    uint64_t notify = 0;
    uint64_t coalesced = 0;
    uint64_t acquired = 0;
    uint64_t no_buffer = 0;
    uint64_t acquire_error = 0;
    uint64_t released = 0;
    uint64_t release_error = 0;
    uint64_t skip_standby = 0;
    uint64_t skip_rate = 0;
    uint64_t skip_stop = 0;
    uint64_t fence_timeout = 0;
    uint64_t fence_error = 0;
    uint64_t mapped = 0;
    uint64_t unmapped = 0;
    uint64_t map_error = 0;
    uint64_t format_error = 0;
    uint64_t packed_bytes = 0;
    perf::Hist fence_wait_us{};
    perf::Hist map_us{};
    perf::Hist mapped_hold_us{};
};

// RAII ownership guards for acquire fence fd, NativeWindowBuffer, and mapped NativeBuffer.
struct UniqueFd {
    int fd = -1;
    explicit UniqueFd(int f = -1) : fd(f) {}
    ~UniqueFd() { reset(); }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd(other.fd) { other.fd = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset();
            fd = other.fd;
            other.fd = -1;
        }
        return *this;
    }
    int get() const { return fd; }
    int release() {
        const int out = fd;
        fd = -1;
        return out;
    }
    void reset(int next = -1) {
        if (fd >= 0)
            close(fd);
        fd = next;
    }
};

struct AcquiredBufferGuard {
    OH_NativeImage* image = nullptr;
    OHNativeWindowBuffer* nwb = nullptr;
    UniqueFd acquireFence;
    std::mutex* mtx = nullptr;
    CaptureCounters* counters = nullptr;

    AcquiredBufferGuard(OH_NativeImage* img, OHNativeWindowBuffer* buf, UniqueFd fence, std::mutex* m,
                        CaptureCounters* c)
        : image(img), nwb(buf), acquireFence(std::move(fence)), mtx(m), counters(c) {}
    ~AcquiredBufferGuard() { releaseWithFence(acquireFence.release()); }
    AcquiredBufferGuard(const AcquiredBufferGuard&) = delete;
    AcquiredBufferGuard& operator=(const AcquiredBufferGuard&) = delete;

    int fenceFd() const { return acquireFence.get(); }
    void closeFence() { acquireFence.reset(-1); }

    int32_t releaseWithFence(int releaseFd) {
        if (!nwb || !image) {
            if (releaseFd >= 0)
                close(releaseFd);
            return 0;
        }
        OHNativeWindowBuffer* toRelease = nwb;
        nwb = nullptr;
        const int32_t rc = OH_NativeImage_ReleaseNativeWindowBuffer(image, toRelease, releaseFd);
#if HMDESK_PERF_OBS
        if (mtx && counters) {
            std::lock_guard<std::mutex> lock(*mtx);
            if (rc == NATIVE_ERROR_OK)
                ++counters->released;
            else
                ++counters->release_error;
        }
#endif
        return rc;
    }
};

struct MappedBufferGuard {
    int32_t (*unmapFn)(OH_NativeBuffer*) = nullptr;
    OH_NativeBuffer* nb = nullptr;
    void* addr = nullptr;
    std::chrono::steady_clock::time_point mappedAt{};
    std::mutex* mtx = nullptr;
    CaptureCounters* counters = nullptr;

    MappedBufferGuard(int32_t (*fn)(OH_NativeBuffer*), OH_NativeBuffer* buf, void* a,
                      std::chrono::steady_clock::time_point at, std::mutex* m, CaptureCounters* c)
        : unmapFn(fn), nb(buf), addr(a), mappedAt(at), mtx(m), counters(c) {
#if HMDESK_PERF_OBS
        if (mtx && counters) {
            std::lock_guard<std::mutex> lock(*mtx);
            ++counters->mapped;
        }
#endif
    }
    ~MappedBufferGuard() {
        if (!unmapFn || !nb || !addr)
            return;
        unmapFn(nb);
        const int64_t holdUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now() - mappedAt)
                                   .count();
#if HMDESK_PERF_OBS
        if (mtx && counters) {
            std::lock_guard<std::mutex> lock(*mtx);
            ++counters->unmapped;
            counters->mapped_hold_us.record(holdUs);
        }
#else
        (void)holdUs;
#endif
        nb = nullptr;
        addr = nullptr;
    }
    MappedBufferGuard(const MappedBufferGuard&) = delete;
    MappedBufferGuard& operator=(const MappedBufferGuard&) = delete;
};

// Zero-EGL CPU consumer surface for OS-controlled AVScreenCapture.
// Avoids creating a second EGL context on EGL_DEFAULT_DISPLAY, which causes
// ArkUI RSRenderThread eglMakeCurrent errCode=300b on physical Kaihong PCs.
struct CpuContext {
    void* lib = nullptr;
    int32_t (*fromNwb)(OHNativeWindowBuffer*, OH_NativeBuffer**) = nullptr;
    void (*getConfig)(OH_NativeBuffer*, OH_NativeBuffer_Config*) = nullptr;
    int32_t (*map)(OH_NativeBuffer*, void**) = nullptr;
    int32_t (*unmap)(OH_NativeBuffer*) = nullptr;
    OH_NativeImage* image = nullptr;
    OHNativeWindow* window = nullptr; // owned by OH_NativeImage
    int width = 0, height = 0;
    bool logged = false;
    std::vector<uint8_t> packed;
    std::mutex* perfMtx = nullptr;
    CaptureCounters* perfCounters = nullptr;
    hm::IdleThrottle* idleThrottle = nullptr;
    std::chrono::steady_clock::time_point lastErrLog{};

    void logLimited(const char* tag, int32_t code, int32_t extra = 0) {
        const auto now = std::chrono::steady_clock::now();
        if (lastErrLog == std::chrono::steady_clock::time_point{} ||
            now - lastErrLog >= std::chrono::seconds(1)) {
            lastErrLog = now;
            OH_LOG_Print(LOG_APP, LOG_WARN, 0x3200, "HMDeskHost",
                         "cpu_surface %{public}s rc=%{public}d extra=%{public}d", tag, code, extra);
        }
    }

    CpuContext() = default;
    CpuContext(const CpuContext&) = delete;
    CpuContext& operator=(const CpuContext&) = delete;

    ~CpuContext() {
        if (image) {
            OH_NativeImage_UnsetOnFrameAvailableListener(image);
            OH_NativeImage_Destroy(&image);
        }
        if (lib)
            dlclose(lib);
    }

    int init(int w, int h, OH_OnFrameAvailableListener listener) {
        width = w;
        height = h;
        lib = dlopen("libnative_buffer.so", RTLD_NOW);
        if (!lib)
            return -430;
        fromNwb = reinterpret_cast<decltype(fromNwb)>(dlsym(lib, "OH_NativeBuffer_FromNativeWindowBuffer"));
        getConfig = reinterpret_cast<decltype(getConfig)>(dlsym(lib, "OH_NativeBuffer_GetConfig"));
        map = reinterpret_cast<decltype(map)>(dlsym(lib, "OH_NativeBuffer_Map"));
        unmap = reinterpret_cast<decltype(unmap)>(dlsym(lib, "OH_NativeBuffer_Unmap"));
        if (!fromNwb || !getConfig || !map || !unmap)
            return -431;
        image = OH_ConsumerSurface_Create();
        if (!image)
            return -432;
        if (OH_ConsumerSurface_SetDefaultSize(image, w, h) != 0)
            return -433;
        const uint64_t usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_READ_OFTEN |
                               NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_MEM_DMA;
        OH_ConsumerSurface_SetDefaultUsage(image, usage);
        window = OH_NativeImage_AcquireNativeWindow(image);
        if (!window || OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, w, h) != 0)
            return -434;
        if (OH_NativeImage_SetOnFrameAvailableListener(image, listener) != 0)
            return -435;
        return 0;
    }

    int consume(bool skipFrame, Send send, SkipReason skipReason = SkipReason::None,
                const std::atomic<bool>* stopFlag = nullptr, bool* consumedValid = nullptr) {
        if (consumedValid)
            *consumedValid = false;
#if HMDESK_PERF_OBS
        auto addCounter = [this](auto fn) {
            if (perfMtx && perfCounters) {
                std::lock_guard<std::mutex> lock(*perfMtx);
                fn(*perfCounters);
            }
        };
#else
        auto addCounter = [](auto) {};
#endif
        OHNativeWindowBuffer* nwb = nullptr;
        int rawFenceFd = -1;
        const int32_t rc = OH_NativeImage_AcquireLatestNativeWindowBuffer(image, &nwb, &rawFenceFd);
        UniqueFd fence(rawFenceFd);
        if (rc == NATIVE_ERROR_NO_BUFFER) {
            addCounter([](CaptureCounters& c) { ++c.no_buffer; });
            return 0;
        }
        if (rc != NATIVE_ERROR_OK || !nwb) {
            addCounter([](CaptureCounters& c) { ++c.acquire_error; });
            logLimited("acquire_error", rc, nwb ? 1 : 0);
            if (nwb) {
                AcquiredBufferGuard badGuard(image, nwb, std::move(fence), perfMtx, perfCounters);
                (void)badGuard;
            }
            return -414;
        }
        AcquiredBufferGuard bufGuard(image, nwb, std::move(fence), perfMtx, perfCounters);
        addCounter([](CaptureCounters& c) { ++c.acquired; });

        const bool stopped = stopFlag && stopFlag->load();
        if (skipFrame || !send || stopped) {
            const SkipReason actualReason = stopped ? SkipReason::Stop : skipReason;
            addCounter([actualReason](CaptureCounters& c) {
                if (actualReason == SkipReason::Standby)
                    ++c.skip_standby;
                else if (actualReason == SkipReason::Stop)
                    ++c.skip_stop;
                else
                    ++c.skip_rate;
            });
            // Guard destructor releases the buffer WITH the unwaited acquire fence fd so
            // unfinished GPU work is never falsely marked complete.
            return 0;
        }

        if (bufGuard.fenceFd() >= 0) {
            const auto fenceStart = std::chrono::steady_clock::now();
            const auto deadline = fenceStart + std::chrono::milliseconds(HMDESK_FENCE_TIMEOUT_MS);
            bool ready = false;
            bool aborted = false;
            for (;;) {
                if (stopFlag && stopFlag->load()) {
                    addCounter([](CaptureCounters& c) { ++c.skip_stop; });
                    aborted = true;
                    break;
                }
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    addCounter([](CaptureCounters& c) { ++c.fence_timeout; });
                    logLimited("fence_timeout", HMDESK_FENCE_TIMEOUT_MS, bufGuard.fenceFd());
                    aborted = true;
                    break;
                }
                const int64_t remMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                const int sliceMs = remMs <= 0 ? 1 : static_cast<int>(remMs < 2 ? remMs : 2);
                struct pollfd pfd {};
                pfd.fd = bufGuard.fenceFd();
                pfd.events = POLLIN;
                const int prc = poll(&pfd, 1, sliceMs);
                if (prc < 0 && errno == EINTR)
                    continue;
                if (prc > 0) {
                    if ((pfd.revents & POLLIN) && !(pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                        ready = true;
                        break;
                    }
                    addCounter([](CaptureCounters& c) { ++c.fence_error; });
                    logLimited("fence_revents", pfd.revents, bufGuard.fenceFd());
                    aborted = true;
                    break;
                }
                if (prc < 0) {
                    addCounter([](CaptureCounters& c) { ++c.fence_error; });
                    logLimited("fence_poll_errno", errno, bufGuard.fenceFd());
                    aborted = true;
                    break;
                }
            }
            const int64_t waitUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                       std::chrono::steady_clock::now() - fenceStart)
                                       .count();
            addCounter([waitUs](CaptureCounters& c) { c.fence_wait_us.record(waitUs); });
            if (!ready || aborted) {
                // Never Map a buffer whose acquire fence timed out, errored, or was aborted.
                // Guard destructor hands the acquire fence fd back to ReleaseNativeWindowBuffer.
                return 0;
            }
            bufGuard.closeFence();
        }

        OH_NativeBuffer* nb = nullptr;
        const int32_t frc = fromNwb(bufGuard.nwb, &nb);
        if (frc != NATIVE_ERROR_OK || !nb) {
            addCounter([](CaptureCounters& c) { ++c.map_error; });
            logLimited("from_nwb_error", frc, nb ? 1 : 0);
            bufGuard.releaseWithFence(-1);
            return -419;
        }
        OH_NativeBuffer_Config cfg{};
        getConfig(nb, &cfg);
        const bool isBgra = cfg.format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888 ||
                            cfg.format == NATIVEBUFFER_PIXEL_FMT_BGRX_8888;
        const bool isRgba = cfg.format == NATIVEBUFFER_PIXEL_FMT_RGBA_8888 ||
                            cfg.format == NATIVEBUFFER_PIXEL_FMT_RGBX_8888;
        const uint64_t strideBytes = cfg.stride > 0 ? static_cast<uint64_t>(cfg.stride) : 0;
        const uint64_t minRowBytes = static_cast<uint64_t>(width) * 4;
        const uint64_t totalBytes =
            cfg.height > 0 ? strideBytes * static_cast<uint64_t>(cfg.height) : 0;
        if (cfg.width != width || cfg.height != height || strideBytes < minRowBytes ||
            strideBytes > 65536 || totalBytes == 0 || totalBytes > (1ULL << 30) ||
            (!isRgba && !isBgra)) {
            addCounter([](CaptureCounters& c) { ++c.format_error; });
            logLimited("format_error", cfg.format, cfg.stride);
            bufGuard.releaseWithFence(-1);
            return -419;
        }
        void* virAddr = nullptr;
        const auto mapStart = std::chrono::steady_clock::now();
        const int32_t mrc = map(nb, &virAddr);
        const auto mapEnd = std::chrono::steady_clock::now();
        if (mrc != NATIVE_ERROR_OK || !virAddr) {
            addCounter([](CaptureCounters& c) { ++c.map_error; });
            logLimited("map_error", mrc, virAddr ? 1 : 0);
            bufGuard.releaseWithFence(-1);
            return -420;
        }
        const int64_t mapUs =
            std::chrono::duration_cast<std::chrono::microseconds>(mapEnd - mapStart).count();
        addCounter([mapUs](CaptureCounters& c) { c.map_us.record(mapUs); });
        {
            MappedBufferGuard mapGuard(unmap, nb, virAddr, mapEnd, perfMtx, perfCounters);
            if (!logged) {
                logged = true;
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                             "cpu_surface fmt=%{public}d bgra=%{public}d w=%{public}d h=%{public}d "
                             "stride=%{public}d",
                             cfg.format, isBgra ? 1 : 0, cfg.width, cfg.height, cfg.stride);
            }
            const auto* src = static_cast<const uint8_t*>(virAddr);
#if HMDESK_IDLE_THROTTLE
            if (idleThrottle && idleThrottle->enabled()) {
                const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count();
                (void)idleThrottle->sampleMappedFrame(src, width, height, static_cast<size_t>(cfg.stride),
                                                      nowMs);
            }
#endif
#if HMDESK_ZERO_REPACK
            // Pass the mapped row stride directly; all workers finish strictly before mapGuard unmaps.
            send(src, width, height, cfg.stride, isBgra, cfg.format);
#else
            const size_t rowBytes = static_cast<size_t>(width) * 4;
            if (cfg.stride == width * 4) {
                send(src, width, height, width * 4, isBgra, cfg.format);
            } else {
                if (packed.size() != rowBytes * static_cast<size_t>(height))
                    packed.resize(rowBytes * static_cast<size_t>(height));
                for (int y = 0; y < height; ++y) {
                    std::memcpy(packed.data() + rowBytes * static_cast<size_t>(y),
                                src + static_cast<size_t>(cfg.stride) * static_cast<size_t>(y), rowBytes);
                }
                addCounter([bytes = rowBytes * static_cast<size_t>(height)](CaptureCounters& c) {
                    c.packed_bytes += bytes;
                });
                send(packed.data(), width, height, width * 4, isBgra, cfg.format);
            }
#endif
            if (consumedValid)
                *consumedValid = true;
        }
        // mapGuard has already unmapped; now release buffer once with fence -1.
        bufGuard.releaseWithFence(-1);
        return 0;
    }
};

// Path C: GPU-only GLES3 blit from OH_NativeImage texture directly into encoder's
// OHNativeWindow via per-thread EGLSurface/EGLContext. Never calls glReadPixels or eglTerminate.
struct GpuBlitContext {
#define HMDESK_BLIT_GL_FUNCTIONS(X)                                                                          \
    X(glGetString)                                                                                           \
    X(glGetError)                                                                                            \
    X(glCreateProgram)                                                                                       \
    X(glDeleteProgram)                                                                                       \
    X(glCreateShader) X(glShaderSource) X(glCompileShader) X(glGetShaderiv) X(glGetShaderInfoLog)            \
        X(glAttachShader) X(glDeleteShader) X(glBindAttribLocation) X(glLinkProgram) X(glGetProgramiv)       \
            X(glGetUniformLocation) X(glUseProgram) X(glUniform1i) X(glUniformMatrix4fv) X(glViewport)       \
                X(glActiveTexture) X(glGenTextures) X(glBindTexture) X(glTexParameteri) X(glDeleteTextures)  \
                    X(glVertexAttribPointer) X(glEnableVertexAttribArray) X(glDrawArrays)
#define HMDESK_BLIT_GL_DECLARE(name) decltype(&::name) name = &::name;
    HMDESK_BLIT_GL_FUNCTIONS(HMDESK_BLIT_GL_DECLARE)
#undef HMDESK_BLIT_GL_DECLARE
    using PresentationTimeFn = EGLBoolean (*)(EGLDisplay, EGLSurface, int64_t);
    PresentationTimeFn presentationTime = nullptr;

    void resolve() {
#define HMDESK_BLIT_GL_LOAD(name)                                                                            \
    if (auto proc = eglGetProcAddress(#name))                                                                \
        name = reinterpret_cast<decltype(name)>(proc);
        HMDESK_BLIT_GL_FUNCTIONS(HMDESK_BLIT_GL_LOAD)
#undef HMDESK_BLIT_GL_LOAD
        if (auto p = eglGetProcAddress("eglPresentationTimeANDROID"))
            presentationTime = reinterpret_cast<PresentationTimeFn>(p);
    }
#undef HMDESK_BLIT_GL_FUNCTIONS

    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig eglConfig = nullptr;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface target = EGL_NO_SURFACE;
    OH_NativeImage* image = nullptr;
    OHNativeWindow* window = nullptr; // owned by OH_NativeImage (capture producer writes here)
    GLuint tex = 0, program = 0;
    GLenum textureTarget = GL_TEXTURE_2D;
    GLint matrix = -1;
    int width = 0, height = 0;
    bool current = false;

    GpuBlitContext() = default;
    GpuBlitContext(const GpuBlitContext&) = delete;
    GpuBlitContext& operator=(const GpuBlitContext&) = delete;

    ~GpuBlitContext() {
        // Strict teardown: destroy capture consumer image, GL objects, own EGLSurface,
        // own EGLContext, then release thread. NEVER call eglTerminate (shared with ArkUI)
        // and NEVER destroy encWindow (owned by encoder).
        if (image) {
            OH_NativeImage_UnsetOnFrameAvailableListener(image);
            OH_NativeImage_Destroy(&image);
        }
        if (current) {
            if (program)
                glDeleteProgram(program);
            if (tex)
                glDeleteTextures(1, &tex);
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (target != EGL_NO_SURFACE)
            eglDestroySurface(display, target);
        if (ctx != EGL_NO_CONTEXT)
            eglDestroyContext(display, ctx);
        eglReleaseThread();
    }

    bool compileShader(GLuint prog, GLenum type, const char* source) {
        GLuint id = glCreateShader(type);
        if (!id)
            return false;
        glShaderSource(id, 1, &source, nullptr);
        glCompileShader(id);
        GLint ok = 0;
        glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
        if (ok) {
            glAttachShader(prog, id);
        } else {
            char info[240]{};
            glGetShaderInfoLog(id, sizeof(info), nullptr, info);
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0x3200, "HMDeskHost",
                         "gpublit shader type=%{public}d failed %{public}s", int(type), info);
        }
        glDeleteShader(id);
        return ok != 0;
    }

    int init(int w, int h, OHNativeWindow* encWindow, OH_OnFrameAvailableListener listener) {
        if (!encWindow || w < 64 || h < 64)
            return -450;
        width = w;
        height = h;
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) ||
            !eglBindAPI(EGL_OPENGL_ES_API))
            return -451;
        EGLConfig config = nullptr;
        EGLint count = 0;
        const EGLint attrs[] = {EGL_SURFACE_TYPE,
                                EGL_WINDOW_BIT,
                                EGL_RENDERABLE_TYPE,
                                EGL_OPENGL_ES3_BIT,
                                EGL_RED_SIZE,
                                8,
                                EGL_GREEN_SIZE,
                                8,
                                EGL_BLUE_SIZE,
                                8,
                                EGL_ALPHA_SIZE,
                                8,
                                EGL_NONE};
        if (!eglChooseConfig(display, attrs, &config, 1, &count) || count < 1)
            return -452;
        eglConfig = config;
        const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        ctx = eglCreateContext(display, config, EGL_NO_CONTEXT, ctxAttrs);
        if (ctx == EGL_NO_CONTEXT)
            return -453;
        target = eglCreateWindowSurface(display, config,
                                        reinterpret_cast<EGLNativeWindowType>(encWindow), nullptr);
        if (target == EGL_NO_SURFACE || !eglMakeCurrent(display, target, target, ctx))
            return -454;
        current = true;
        resolve();
        if (!glGetString(GL_VERSION))
            return -455;
        const char* vertex = R"GL(
            attribute vec2 p;
            uniform mat4 m;
            varying vec2 uv;
            void main() {
                gl_Position=vec4(p,0.0,1.0);
                uv=(m*vec4(0.5+p.x*0.5,0.5+p.y*0.5,0.0,1.0)).xy;
            }
        )GL";
#if HMDESK_GPUBLIT_SWAP_RB
        const char* externalFragment = R"GL(
            #extension GL_OES_EGL_image_external : require
            precision mediump float;
            varying vec2 uv;
            uniform samplerExternalOES screen;
            void main() { vec4 c=texture2D(screen,uv); gl_FragColor=vec4(c.b,c.g,c.r,c.a); }
        )GL";
        const char* regularFragment = R"GL(
            precision mediump float;
            varying vec2 uv;
            uniform sampler2D frame;
            void main() { vec4 c=texture2D(frame,uv); gl_FragColor=vec4(c.b,c.g,c.r,c.a); }
        )GL";
#else
        const char* externalFragment = R"GL(
            #extension GL_OES_EGL_image_external : require
            precision mediump float;
            varying vec2 uv;
            uniform samplerExternalOES screen;
            void main() { gl_FragColor=texture2D(screen,uv); }
        )GL";
        const char* regularFragment = R"GL(
            precision mediump float;
            varying vec2 uv;
            uniform sampler2D frame;
            void main() { gl_FragColor=texture2D(frame,uv); }
        )GL";
#endif
        const auto* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        const auto has = [extensions](std::string_view name) {
            std::string_view list = extensions ? extensions : "";
            while (!list.empty()) {
                auto end = list.find(' ');
                if (list.substr(0, end) == name)
                    return true;
                if (end == list.npos)
                    break;
                list.remove_prefix(end + 1);
            }
            return false;
        };
        const bool external = has("GL_OES_EGL_image_external");
        const bool imageSupport = has("GL_OES_EGL_image");
        program = glCreateProgram();
        if (!program)
            return -456;
        if (!compileShader(program, GL_VERTEX_SHADER, vertex))
            return -457;
        if (external && compileShader(program, GL_FRAGMENT_SHADER, externalFragment)) {
            textureTarget = GL_TEXTURE_EXTERNAL_OES;
        } else if (!imageSupport || !compileShader(program, GL_FRAGMENT_SHADER, regularFragment)) {
            return -458;
        }
        glBindAttribLocation(program, 0, "p");
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked)
            return -459;
        matrix = glGetUniformLocation(program, "m");
        glUseProgram(program);
        glUniform1i(glGetUniformLocation(program, textureTarget == GL_TEXTURE_2D ? "frame" : "screen"), 0);
        glViewport(0, 0, w, h);
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &tex);
        glBindTexture(textureTarget, tex);
        glTexParameteri(textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (!tex || matrix < 0 || glGetError() != GL_NO_ERROR)
            return -460;
        image = OH_NativeImage_Create(tex, textureTarget);
        if (!image)
            return -461;
        window = OH_NativeImage_AcquireNativeWindow(image);
        if (!window || OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, w, h))
            return -462;
        if (OH_NativeImage_SetOnFrameAvailableListener(image, listener))
            return -463;
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                     "gpublit_init=1 texture=%{public}d swap_rb=%{public}d", int(textureTarget),
                     HMDESK_GPUBLIT_SWAP_RB);
        return 0;
    }

    int drawAndSwap(int64_t ptsNs) {
        GLfloat transform[16]{};
        if (OH_NativeImage_GetTransformMatrixV2(image, transform))
            return -464;
        static constexpr GLfloat corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
        glBindTexture(textureTarget, tex);
        glUniformMatrix4fv(matrix, 1, GL_FALSE, transform);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
        glEnableVertexAttribArray(0);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (glGetError() != GL_NO_ERROR)
            return -465;
        if (presentationTime && ptsNs > 0)
            presentationTime(display, target, ptsNs);
        return eglSwapBuffers(display, target) == EGL_TRUE ? 0 : -466;
    }

    // Detaches and destroys only the window EGLSurface bound to the old encoder window.
    // Keeps EGLContext, OH_NativeImage, texture, and shader program alive on this thread.
    void detachTarget() {
        if (current) {
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            current = false;
        }
        if (target != EGL_NO_SURFACE) {
            eglDestroySurface(display, target);
            target = EGL_NO_SURFACE;
        }
    }

    // Rebinds this GL context to a newly created encoder window after an encoder rebuild.
    int reattachTarget(OHNativeWindow* encWindow) {
        detachTarget();
        if (!encWindow || display == EGL_NO_DISPLAY || !eglConfig || ctx == EGL_NO_CONTEXT || !program)
            return -470;
        target = eglCreateWindowSurface(display, eglConfig,
                                        reinterpret_cast<EGLNativeWindowType>(encWindow), nullptr);
        if (target == EGL_NO_SURFACE || !eglMakeCurrent(display, target, target, ctx)) {
            if (target != EGL_NO_SURFACE) {
                eglDestroySurface(display, target);
                target = EGL_NO_SURFACE;
            }
            return -470;
        }
        current = true;
        glUseProgram(program);
        glViewport(0, 0, width, height);
        glActiveTexture(GL_TEXTURE0);
        return glGetError() == GL_NO_ERROR ? 0 : -470;
    }
};

class Reader {
    using Clock = std::chrono::steady_clock;
    using Fail = void (*)(int);
    std::thread worker;
    std::mutex gate;
    std::condition_variable changed;
    bool done = true, ready = false;
    std::atomic<bool> stopFlag{true};
    std::atomic<bool> idleWakePending{false};
    bool blitSwapRequested = false;
    bool blitForceDetach = false;
    bool blitDetachedPermanently = false;
    bool blitTargetAttached = false;
    bool blitLoopExited = false;
    uint64_t blitSwapSeq = 0;
    uint64_t blitSwapAckSeq = 0;
    int blitSwapRc = 0;
    OHNativeWindow* blitSwapWin = nullptr;
    int error = 0;
    OHNativeWindow* sink = nullptr;
    bool pending = false;
    std::mutex perfMtx;
    CaptureCounters perfCounters{};
    hm::IdleThrottle* idleThrottle = nullptr;
    static void signal(void* ptr) {
        auto& self = *static_cast<Reader*>(ptr);
        std::lock_guard<std::mutex> lock(self.gate);
        if (!self.done) {
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(self.perfMtx);
                ++self.perfCounters.notify;
                if (self.pending)
                    ++self.perfCounters.coalesced;
            }
#endif
            self.pending = true;
            self.changed.notify_one();
        }
    }
    void runCpu(CpuContext& cpu, Send send, Fail fail, int intervalMs, int targetFps) {
        const int baseFps = targetFps > 0 ? targetFps : (intervalMs > 0 ? (1000 / intervalMs) : 60);
        int activePacerFps = baseFps;
        uint64_t seenWakeCount = idleThrottle ? idleThrottle->wakeCount() : 0;
        RationalPacer pacer(activePacerFps);
        Clock::time_point nextLegacy{};
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(gate);
                changed.wait(lock, [this] { return done || pending || idleWakePending.load(); });
                if (done)
                    break;
                // Take and clear pending BEFORE unlocking so notifications arriving
                // during consume() remain latched for the next iteration.
                pending = false;
                if (idleWakePending.exchange(false)) {
                    pacer.reset();
                    nextLegacy = {};
                }
            }
            const auto now = Clock::now();
            const int64_t nowNs =
                std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            const bool inDiscard = discard.load();
            bool consumedValid = false;
            if (inDiscard) {
                const int rc = cpu.consume(true, nullptr, SkipReason::Standby, &stopFlag, &consumedValid);
                pacer.reset();
                nextLegacy = {};
                if (rc) {
                    fail(rc);
                    break;
                }
                continue;
            }
#if HMDESK_IDLE_THROTTLE
            if (idleThrottle && idleThrottle->enabled()) {
                const uint64_t curWake = idleThrottle->wakeCount();
                const int desiredFps = idleThrottle->targetFps(nowNs / 1000000LL, baseFps);
                if (curWake != seenWakeCount || desiredFps != activePacerFps) {
                    seenWakeCount = curWake;
                    activePacerFps = desiredFps;
                    pacer.setFps(activePacerFps);
                    nextLegacy = {};
                }
            }
#else
            (void)activePacerFps;
            (void)seenWakeCount;
#endif
#if HMDESK_RATIONAL_PACING
            const bool due = pacer.isDue(nowNs);
#else
            const bool due = now >= nextLegacy;
#endif
            if (!due) {
                const int rc = cpu.consume(true, nullptr, SkipReason::Rate, &stopFlag, &consumedValid);
                if (rc) {
                    fail(rc);
                    break;
                }
                continue;
            }
            const int rc = cpu.consume(false, send, SkipReason::None, &stopFlag, &consumedValid);
            if (consumedValid) {
#if HMDESK_RATIONAL_PACING
                pacer.onConsumed(nowNs);
#else
                nextLegacy = now + std::chrono::milliseconds(intervalMs);
#endif
            }
            if (rc) {
                fail(rc);
                break;
            }
        }
        // Keep the producer valid until AVScreenCapture has stopped and released it.
        std::unique_lock<std::mutex> lock(gate);
        changed.wait(lock, [this] { return done; });
    }
    void runGpuBlit(int w, int h, OHNativeWindow* encWindow, Fail fail, int intervalMs, int targetFps) {
        GpuBlitContext blit;
        int result = -467;
        try {
            result = blit.init(w, h, encWindow, {this, signal});
        } catch (...) {
            result = -467;
        }
        {
            std::lock_guard<std::mutex> lock(gate);
            sink = result ? nullptr : blit.window;
            error = result;
            blitTargetAttached = (result == 0 && blit.target != EGL_NO_SURFACE);
            blitLoopExited = (result != 0);
            ready = true;
            changed.notify_all();
        }
        if (result)
            return;
        const int baseFps = targetFps > 0 ? targetFps : (intervalMs > 0 ? (1000 / intervalMs) : 60);
        RationalPacer pacer(baseFps);
        const auto origin = Clock::now();
        int failures = 0;
        for (;;) {
            bool doSwap = false;
            OHNativeWindow* swapWin = nullptr;
            uint64_t swapSeq = 0;
            bool hadFrame = false;
            {
                std::unique_lock<std::mutex> lock(gate);
                changed.wait(lock, [this] {
                    return done || pending || blitSwapRequested ||
                           (blitForceDetach && blitTargetAttached);
                });
                if (done)
                    break;
                if (blitForceDetach) {
                    if (blitTargetAttached || blitSwapRequested) {
                        doSwap = true;
                        swapWin = nullptr;
                        swapSeq = blitSwapSeq;
                        blitSwapRequested = false;
                    }
                } else if (blitSwapRequested) {
                    doSwap = true;
                    swapWin = blitSwapWin;
                    swapSeq = blitSwapSeq;
                    blitSwapRequested = false;
                }
                if (pending) {
                    hadFrame = true;
                    pending = false;
                }
            }
            if (doSwap) {
                int swapRc = 0;
                if (swapWin == nullptr) {
                    blit.detachTarget();
                } else {
                    swapRc = blit.reattachTarget(swapWin);
                }
                pacer.reset();
                bool lateDetach = false;
                {
                    std::lock_guard<std::mutex> lock(gate);
                    if (blitForceDetach && blit.target != EGL_NO_SURFACE) {
                        lateDetach = true;
                    } else {
                        blitTargetAttached = (blit.target != EGL_NO_SURFACE);
                        if (!blitTargetAttached)
                            blitForceDetach = false;
                        blitSwapRc = swapRc;
                        if (swapSeq > blitSwapAckSeq)
                            blitSwapAckSeq = swapSeq;
                        changed.notify_all();
                    }
                }
                if (lateDetach) {
                    blit.detachTarget();
                    std::lock_guard<std::mutex> lock(gate);
                    blitTargetAttached = false;
                    blitForceDetach = false;
                    blitSwapRc = hm::kGpuBlitSwapTimeout;
                    if (swapSeq > blitSwapAckSeq)
                        blitSwapAckSeq = swapSeq;
                    changed.notify_all();
                }
                if (!hadFrame)
                    continue;
            }
            if (OH_NativeImage_UpdateSurfaceImage(blit.image)) {
                if (++failures < 8)
                    continue;
                fail(-468);
                break;
            }
            failures = 0;
            if (blit.target == EGL_NO_SURFACE)
                continue;
            const auto now = Clock::now();
            const int64_t nowNs =
                std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            if (discard.load()) {
                pacer.reset();
                continue;
            }
            if (!pacer.isDue(nowNs))
                continue;
            const int64_t ptsNs =
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - origin).count();
            const int rc = blit.drawAndSwap(ptsNs);
            if (rc) {
                fail(rc);
                break;
            }
            pacer.onConsumed(nowNs);
        }
        // Detach and destroy only the encoder EGLSurface before notifying exit; keep
        // blit.window/OH_NativeImage alive until AVScreenCapture has stopped and released it.
        blit.detachTarget();
        {
            std::lock_guard<std::mutex> lock(gate);
            blitTargetAttached = false;
            blitForceDetach = false;
            blitLoopExited = true;
            blitSwapRequested = false;
            blitSwapAckSeq = blitSwapSeq;
            changed.notify_all();
        }
        std::unique_lock<std::mutex> lock(gate);
        changed.wait(lock, [this] { return done; });
    }
    void run(int w, int h, Send send, Fail fail, int intervalMs, int targetFps, bool preferGlReadback) {
        if (!preferGlReadback) {
            CpuContext cpu;
            cpu.perfMtx = &perfMtx;
            cpu.perfCounters = &perfCounters;
            cpu.idleThrottle = idleThrottle;
            int cpuRc = -436;
            try {
                cpuRc = cpu.init(w, h, {this, signal});
            } catch (...) {
                cpuRc = -436;
            }
            if (cpuRc == 0) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost", "cpu_surface_init=1");
                {
                    std::lock_guard<std::mutex> lock(gate);
                    sink = cpu.window;
                    error = 0;
                    ready = true;
                    changed.notify_all();
                }
                runCpu(cpu, send, fail, intervalMs, targetFps);
                return;
            }
            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost", "cpu_surface_init=0 rc=%{public}d", cpuRc);
        }
        Context gl;
        int result = -418;
        try {
            result = gl.init(w, h, {this, signal});
        } catch (...) {
            // A large software-fallback texture may exhaust memory.
            result = -418;
        }
        {
            std::lock_guard<std::mutex> lock(gate);
            sink = result ? nullptr : gl.window;
            error = result;
            ready = true;
            changed.notify_all();
        }
        if (result)
            return;
        Clock::time_point next{};
        int failures = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(gate);
                changed.wait(lock, [this] { return done || pending; });
                if (done)
                    break;
                pending = false;
            }
            // Keep the producer moving even when only a fraction of the frames
            // are copied into the private CPU buffer.
            if (OH_NativeImage_UpdateSurfaceImage(gl.image)) {
                if (++failures < 8)
                    continue;
                fail(-414);
                break;
            }
            failures = 0;
            const auto now = Clock::now();
            if (discard.load() || now < next)
                continue;
            next = now + std::chrono::milliseconds(intervalMs);
            const int rc = gl.read();
            if (rc) {
                fail(rc);
                break;
            }
            send(gl.rgba.data(), w, h, w * 4, false, 3);
        }
        // Keep the producer valid until AVScreenCapture has stopped and released it.
        std::unique_lock<std::mutex> lock(gate);
        changed.wait(lock, [this] { return done; });
    }

    int swapGpuBlitTarget(OHNativeWindow* newEncWin) {
        std::unique_lock<std::mutex> lock(gate);
        if (done || blitLoopExited)
            return hm::kGpuBlitSwapWorkerStopped;
        if (blitDetachedPermanently)
            return hm::kGpuBlitSwapTimeout;
        if (newEncWin == nullptr && !blitTargetAttached && !blitSwapRequested)
            return hm::kGpuBlitSwapOk;
        const uint64_t reqSeq = ++blitSwapSeq;
        blitSwapWin = newEncWin;
        blitSwapRc = hm::kGpuBlitSwapWorkerStopped;
        blitSwapRequested = true;
        changed.notify_all();
        if (!changed.wait_for(lock, std::chrono::seconds(2), [this, reqSeq] {
                return done || blitLoopExited || blitSwapAckSeq >= reqSeq;
            })) {
            // Do not assume the GL thread stopped touching the current/requested window.
            // Latch force-detach so it tears down EGLSurface once unblocked and never reattaches.
            blitForceDetach = true;
            blitDetachedPermanently = true;
            blitSwapWin = nullptr;
            blitSwapRequested = false;
            discard.store(true);
            changed.notify_all();
            return hm::kGpuBlitSwapTimeout;
        }
        return (done || blitLoopExited) ? hm::kGpuBlitSwapWorkerStopped : blitSwapRc;
    }

  public:
    // Drain the producer in standby, but avoid GPU readback of idle pixels.
    std::atomic<bool> discard{false};
    ~Reader() { close(); }
    void resetPerfCounters() {
        std::lock_guard<std::mutex> lock(perfMtx);
        perfCounters = {};
    }
    CaptureCounters takePerfSnapshot(bool resetHist) {
        std::lock_guard<std::mutex> lock(perfMtx);
        CaptureCounters out = perfCounters;
        if (resetHist) {
            perfCounters.fence_wait_us.reset();
            perfCounters.map_us.reset();
            perfCounters.mapped_hold_us.reset();
        }
        return out;
    }
    void setIdleThrottle(hm::IdleThrottle* throttle) { idleThrottle = throttle; }
    void notifyIdleWake() {
        idleWakePending.store(true);
        changed.notify_one();
    }
    int open(int w, int h, Send send, Fail fail, OHNativeWindow*& out, int intervalMs = 165,
             int targetFps = 0, bool preferGlReadback = false) {
        close();
        resetPerfCounters();
        std::unique_lock<std::mutex> lock(gate);
        pending = false;
        ready = false;
        done = false;
        stopFlag.store(false);
        error = 0;
        sink = nullptr;
        worker = std::thread([this, w, h, send, fail, intervalMs, targetFps, preferGlReadback] {
            run(w, h, send, fail, intervalMs, targetFps, preferGlReadback);
        });
        if (!changed.wait_for(lock, std::chrono::seconds(4), [this] { return ready; }))
            return -415;
        out = sink;
        return error;
    }
    int openGpuBlit(int w, int h, OHNativeWindow* encWindow, Fail fail, OHNativeWindow*& out,
                    int intervalMs = 16, int targetFps = 60) {
        close();
        resetPerfCounters();
        std::unique_lock<std::mutex> lock(gate);
        pending = false;
        ready = false;
        done = false;
        stopFlag.store(false);
        blitSwapRequested = false;
        blitForceDetach = false;
        blitDetachedPermanently = false;
        blitTargetAttached = false;
        blitLoopExited = false;
        blitSwapSeq = 0;
        blitSwapAckSeq = 0;
        blitSwapRc = 0;
        blitSwapWin = nullptr;
        error = 0;
        sink = nullptr;
        worker = std::thread([this, w, h, encWindow, fail, intervalMs, targetFps] {
            runGpuBlit(w, h, encWindow, fail, intervalMs, targetFps);
        });
        if (!changed.wait_for(lock, std::chrono::seconds(4), [this] { return ready; }))
            return -469;
        out = sink;
        return error;
    }
    int reattachGpuBlitTarget(OHNativeWindow* newEncWin) { return swapGpuBlitTarget(newEncWin); }
    int detachGpuBlitTarget() { return swapGpuBlitTarget(nullptr); }
    void close() {
        {
            std::lock_guard<std::mutex> lock(gate);
            done = true;
            blitSwapRequested = false;
            blitForceDetach = false;
            stopFlag.store(true);
            changed.notify_all();
        }
        if (worker.joinable())
            worker.join();
    }
};
} // namespace display_surface
