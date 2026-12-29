// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <dlfcn.h>
#include <hilog/log.h>
#include <native_buffer/native_buffer.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>
#include <poll.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <mutex>
#include <thread>
#include <vector>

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

    int consume(bool skipFrame, Send send) {
        OHNativeWindowBuffer* nwb = nullptr;
        int fenceFd = -1;
        const int32_t rc = OH_NativeImage_AcquireLatestNativeWindowBuffer(image, &nwb, &fenceFd);
        if (rc == 40601000 || !nwb) {
            if (fenceFd >= 0)
                close(fenceFd);
            return 0;
        }
        if (rc != 0) {
            if (fenceFd >= 0)
                close(fenceFd);
            return -414;
        }
        if (skipFrame || !send) {
            if (fenceFd >= 0)
                close(fenceFd);
            OH_NativeImage_ReleaseNativeWindowBuffer(image, nwb, -1);
            return 0;
        }
        if (fenceFd >= 0) {
            struct pollfd pfd {};
            pfd.fd = fenceFd;
            pfd.events = POLLIN;
            poll(&pfd, 1, 100);
            close(fenceFd);
            fenceFd = -1;
        }
        OH_NativeBuffer* nb = nullptr;
        if (fromNwb(nwb, &nb) != 0 || !nb) {
            OH_NativeImage_ReleaseNativeWindowBuffer(image, nwb, -1);
            return -419;
        }
        OH_NativeBuffer_Config cfg{};
        getConfig(nb, &cfg);
        const bool isBgra = cfg.format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888 ||
                            cfg.format == NATIVEBUFFER_PIXEL_FMT_BGRX_8888;
        const bool isRgba = cfg.format == NATIVEBUFFER_PIXEL_FMT_RGBA_8888 ||
                            cfg.format == NATIVEBUFFER_PIXEL_FMT_RGBX_8888;
        if (cfg.width != width || cfg.height != height || cfg.stride < width * 4 || cfg.stride > 65536 ||
            (!isRgba && !isBgra)) {
            OH_NativeImage_ReleaseNativeWindowBuffer(image, nwb, -1);
            return -419;
        }
        void* virAddr = nullptr;
        if (map(nb, &virAddr) != 0 || !virAddr) {
            OH_NativeImage_ReleaseNativeWindowBuffer(image, nwb, -1);
            return -420;
        }
        if (!logged) {
            logged = true;
            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                         "cpu_surface fmt=%{public}d bgra=%{public}d w=%{public}d h=%{public}d "
                         "stride=%{public}d",
                         cfg.format, isBgra ? 1 : 0, cfg.width, cfg.height, cfg.stride);
        }
        const auto* src = static_cast<const uint8_t*>(virAddr);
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
            send(packed.data(), width, height, width * 4, isBgra, cfg.format);
        }
        unmap(nb);
        OH_NativeImage_ReleaseNativeWindowBuffer(image, nwb, -1);
        return 0;
    }
};

class Reader {
    using Clock = std::chrono::steady_clock;
    using Fail = void (*)(int);
    std::thread worker;
    std::mutex gate;
    std::condition_variable changed;
    bool done = true, ready = false;
    int error = 0;
    OHNativeWindow* sink = nullptr;
    uint32_t pending = 0;
    static void signal(void* ptr) {
        auto& self = *static_cast<Reader*>(ptr);
        std::lock_guard<std::mutex> lock(self.gate);
        if (!self.done && self.pending < 16) {
            ++self.pending;
            self.changed.notify_one();
        }
    }
    void runCpu(CpuContext& cpu, Send send, Fail fail, int intervalMs) {
        Clock::time_point next{};
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(gate);
                changed.wait(lock, [this] { return done || pending; });
                if (done)
                    break;
                --pending;
            }
            const auto now = Clock::now();
            const bool skip = discard.load() || now < next;
            if (!skip)
                next = now + std::chrono::milliseconds(intervalMs);
            const int rc = cpu.consume(skip, skip ? nullptr : send);
            if (rc) {
                fail(rc);
                break;
            }
        }
        // Keep the producer valid until AVScreenCapture has stopped and released it.
        std::unique_lock<std::mutex> lock(gate);
        changed.wait(lock, [this] { return done; });
    }
    void run(int w, int h, Send send, Fail fail, int intervalMs) {
        {
            CpuContext cpu;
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
                runCpu(cpu, send, fail, intervalMs);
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
                --pending;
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

  public:
    // Drain the producer in standby, but avoid GPU readback of idle pixels.
    std::atomic<bool> discard{false};
    ~Reader() { close(); }
    int open(int w, int h, Send send, Fail fail, OHNativeWindow*& out, int intervalMs = 165) {
        close();
        std::unique_lock<std::mutex> lock(gate);
        pending = 0;
        ready = false;
        done = false;
        error = 0;
        sink = nullptr;
        worker = std::thread([this, w, h, send, fail, intervalMs] { run(w, h, send, fail, intervalMs); });
        if (!changed.wait_for(lock, std::chrono::seconds(4), [this] { return ready; }))
            return -415;
        out = sink;
        return error;
    }
    void close() {
        {
            std::lock_guard<std::mutex> lock(gate);
            done = true;
            changed.notify_all();
        }
        if (worker.joinable())
            worker.join();
    }
};
} // namespace display_surface
