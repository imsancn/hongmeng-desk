// SPDX-License-Identifier: AGPL-3.0-only
// Controller H.264 XComponent Surface lifecycle manager, shared viewport mapping,
// and single-dispose output decision helpers.
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>

#ifndef HMDESK_RENDER_PATH
#define HMDESK_RENDER_PATH 0
#endif

#ifndef HMDESK_DEC_LOW_LATENCY
#define HMDESK_DEC_LOW_LATENCY 0
#endif

#ifndef HMDESK_SURFACE_NO_NATIVE_WINDOW
#include <native_window/external_window.h>
#else
struct NativeWindow;
typedef struct NativeWindow OHNativeWindow;
#endif

namespace hm_ctrl {

inline constexpr int kRenderPathPixelMap = 0;
inline constexpr int kRenderPathDecoderSurface = 1;
inline constexpr int32_t kMaxSurfaceDim = 16384;

enum class RenderFallbackReason : int {
    None = 0,
    AttachFailed = 1,
    DecoderOpenFailed = 2,
    RuntimeError = 3,
    SurfaceDetached = 4,
    Vp8Forced = 5,
    InvalidRequested = 6,
};

inline const char* renderPathName(int path) {
    return (path == kRenderPathDecoderSurface) ? "decoder_surface" : "pixelmap";
}

inline const char* renderFallbackReasonName(RenderFallbackReason reason) {
    switch (reason) {
    case RenderFallbackReason::None:
        return "none";
    case RenderFallbackReason::AttachFailed:
        return "attach_failed";
    case RenderFallbackReason::DecoderOpenFailed:
        return "decoder_open_failed";
    case RenderFallbackReason::RuntimeError:
        return "runtime_error";
    case RenderFallbackReason::SurfaceDetached:
        return "surface_detached";
    case RenderFallbackReason::Vp8Forced:
        return "vp8_forced";
    case RenderFallbackReason::InvalidRequested:
        return "invalid_requested";
    default:
        return "unknown";
    }
}

// Tracks requested vs active render path and fallback reason without losing `requested`
// when a candidate falls back to PixelMap.
class RenderPathState {
  public:
    struct Snapshot {
        int requested = kRenderPathPixelMap;
        int active = kRenderPathPixelMap;
        RenderFallbackReason fallback = RenderFallbackReason::None;
    };

    explicit RenderPathState(int initialRequested = HMDESK_RENDER_PATH) { reset(initialRequested); }

    void reset(int requestedRaw) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (requestedRaw == kRenderPathPixelMap || requestedRaw == kRenderPathDecoderSurface) {
            requested_ = requestedRaw;
            fallback_ = RenderFallbackReason::None;
        } else {
            requested_ = kRenderPathPixelMap;
            fallback_ = RenderFallbackReason::InvalidRequested;
        }
        active_ = kRenderPathPixelMap;
    }

    bool setRequested(int requestedRaw) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (requestedRaw != kRenderPathPixelMap && requestedRaw != kRenderPathDecoderSurface) {
            fallback_ = RenderFallbackReason::InvalidRequested;
            return false;
        }
        requested_ = requestedRaw;
        if (requested_ == kRenderPathPixelMap) {
            active_ = kRenderPathPixelMap;
        }
        fallback_ = RenderFallbackReason::None;
        return true;
    }

    void activateSurface() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (requested_ == kRenderPathDecoderSurface) {
            active_ = kRenderPathDecoderSurface;
            fallback_ = RenderFallbackReason::None;
        }
    }

    void fallbackToPixelMap(RenderFallbackReason reason) {
        std::lock_guard<std::mutex> lock(mtx_);
        active_ = kRenderPathPixelMap;
        if (fallback_ == RenderFallbackReason::None) {
            fallback_ = reason;
        }
    }

    void deactivateToPixelMap() {
        std::lock_guard<std::mutex> lock(mtx_);
        active_ = kRenderPathPixelMap;
    }

    Snapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return Snapshot{requested_, active_, fallback_};
    }

    int requested() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return requested_;
    }

    int active() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return active_;
    }

    RenderFallbackReason fallback() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return fallback_;
    }

  private:
    mutable std::mutex mtx_;
    int requested_ = kRenderPathPixelMap;
    int active_ = kRenderPathPixelMap;
    RenderFallbackReason fallback_ = RenderFallbackReason::None;
};

struct ContentRect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    double scale = 0.0;

    bool valid() const { return w > 0.0 && h > 0.0 && scale > 0.0; }
};

struct RemotePoint {
    int x = 0;
    int y = 0;
    bool valid = false;
};

// Shared aspect-ratio-preserving fit rect (excludes letterbox/pillarbox black bars).
// Used for both rendering placement and pointer coordinate mapping.
inline ContentRect computeContentRect(double viewportW, double viewportH, int streamW, int streamH) {
    ContentRect out{};
    if (viewportW <= 0.0 || viewportH <= 0.0 || streamW <= 0 || streamH <= 0) {
        return out;
    }
    const double rw = static_cast<double>(streamW);
    const double rh = static_cast<double>(streamH);
    const double sx = viewportW / rw;
    const double sy = viewportH / rh;
    const double scale = sx < sy ? sx : sy;
    if (!(scale > 0.0)) {
        return out;
    }
    out.scale = scale;
    out.w = rw * scale;
    out.h = rh * scale;
    out.x = (viewportW - out.w) * 0.5;
    out.y = (viewportH - out.h) * 0.5;
    return out;
}

inline RemotePoint mapViewportToRemote(double localX, double localY, double viewportW, double viewportH,
                                       int streamW, int streamH) {
    RemotePoint out{};
    const ContentRect rect = computeContentRect(viewportW, viewportH, streamW, streamH);
    if (!rect.valid()) {
        return out;
    }
    const double u = (localX - rect.x) / rect.w;
    const double v = (localY - rect.y) / rect.h;
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
        return out;
    }
    int rx = static_cast<int>(std::llround(u * static_cast<double>(streamW)));
    int ry = static_cast<int>(std::llround(v * static_cast<double>(streamH)));
    if (rx < 0) {
        rx = 0;
    }
    if (rx > streamW - 1) {
        rx = streamW - 1;
    }
    if (ry < 0) {
        ry = 0;
    }
    if (ry > streamH - 1) {
        ry = streamH - 1;
    }
    out.x = rx;
    out.y = ry;
    out.valid = true;
    return out;
}

inline bool parseSurfaceId(const char* text, uint64_t& out) {
    if (!text || text[0] == '\0') {
        return false;
    }
    uint64_t val = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(*p - '0');
        if (val > (std::numeric_limits<uint64_t>::max() - digit) / 10ULL) {
            return false;
        }
        val = val * 10ULL + digit;
    }
    if (val == 0) {
        return false;
    }
    out = val;
    return true;
}

enum class OutputDispose : uint8_t {
    Free = 0,   // OH_VideoDecoder_FreeOutputBuffer
    Render = 1, // OH_VideoDecoder_RenderOutputBuffer
};

struct SurfaceOutputDecision {
    OutputDispose action = OutputDispose::Free;
    bool countDecoded = false;
    bool countPublished = false;
    bool countSkipped = false;
    bool setEos = false;
};

// Pure decision helper for Surface-mode onNewOutput.
// Surface output does NOT require attr.size > 0 or a CPU buffer address.
// Caller must execute EXACTLY one of RenderOutputBuffer or FreeOutputBuffer for the index.
inline SurfaceOutputDecision decideSurfaceOutput(bool hasBuffer, bool attrOk, bool isEos, bool isCodecData,
                                                 bool closing, bool staleGen, bool activeSurface,
                                                 bool skipOutput) {
    SurfaceOutputDecision d{};
    if (isEos) {
        d.setEos = true;
    }
    if (!hasBuffer || !attrOk || isEos || isCodecData || closing || staleGen || !activeSurface) {
        d.action = OutputDispose::Free;
        return d;
    }
    d.countDecoded = true;
    if (skipOutput) {
        d.action = OutputDispose::Free;
        d.countSkipped = true;
        return d;
    }
    d.action = OutputDispose::Render;
    d.countPublished = true;
    return d;
}

class SurfaceRenderer {
  public:
    using CreateFn = int32_t (*)(uint64_t surfaceId, OHNativeWindow** window);
    using DestroyFn = void (*)(OHNativeWindow* window);

    struct WindowOps {
        CreateFn create = nullptr;
        DestroyFn destroy = nullptr;
    };

    struct SurfaceState {
        uint64_t gen = 0;
        uint64_t surfaceId = 0;
        int32_t width = 0;
        int32_t height = 0;
        bool attached = false;
    };

    struct WindowHandle {
        OHNativeWindow* window = nullptr;
        DestroyFn destroyFn = nullptr;

        WindowHandle(OHNativeWindow* win, DestroyFn fn) : window(win), destroyFn(fn) {}
        WindowHandle(const WindowHandle&) = delete;
        WindowHandle& operator=(const WindowHandle&) = delete;
        ~WindowHandle() {
            if (window && destroyFn) {
                destroyFn(window);
            }
            window = nullptr;
        }
    };

    SurfaceRenderer() : ops_(defaultOps()) {}
    explicit SurfaceRenderer(WindowOps ops) : ops_(ops) {}
    SurfaceRenderer(const SurfaceRenderer&) = delete;
    SurfaceRenderer& operator=(const SurfaceRenderer&) = delete;

    ~SurfaceRenderer() { detach(0); }

    // Attach or update a surface. Rejects zero surfaceId or invalid/zero dimensions.
    // Resizing the same surfaceId keeps the same generation and OHNativeWindow handle.
    bool attach(uint64_t surfaceId, int32_t width, int32_t height, uint64_t* outGen = nullptr,
                bool* outReplaced = nullptr) {
        if (outReplaced) {
            *outReplaced = false;
        }
        if (surfaceId == 0 || width <= 0 || height <= 0 || width > kMaxSurfaceDim ||
            height > kMaxSurfaceDim) {
            std::lock_guard<std::mutex> lock(mtx_);
            lastError_ = -701;
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (attached_ && surfaceId_ == surfaceId && handle_) {
                width_ = width;
                height_ = height;
                lastError_ = 0;
                if (outGen) {
                    *outGen = gen_;
                }
                return true;
            }
        }

        if (!ops_.create || !ops_.destroy) {
            std::lock_guard<std::mutex> lock(mtx_);
            lastError_ = -702;
            return false;
        }

        OHNativeWindow* win = nullptr;
        const int32_t rc = ops_.create(surfaceId, &win);
        if (rc != 0 || !win) {
            std::shared_ptr<WindowHandle> old;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                old = std::move(handle_);
                attached_ = false;
                surfaceId_ = 0;
                width_ = 0;
                height_ = 0;
                ++gen_;
                lastError_ = (rc != 0) ? rc : -703;
            }
            old.reset();
            return false;
        }

        auto fresh = std::make_shared<WindowHandle>(win, ops_.destroy);
        std::shared_ptr<WindowHandle> old;
        uint64_t assignedGen = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            old = std::move(handle_);
            handle_ = std::move(fresh);
            surfaceId_ = surfaceId;
            width_ = width;
            height_ = height;
            attached_ = true;
            ++gen_;
            assignedGen = gen_;
            lastError_ = 0;
        }
        // Destroy old handle outside mutex once no decoder holds a shared_ptr ref.
        old.reset();
        if (outGen) {
            *outGen = assignedGen;
        }
        if (outReplaced) {
            *outReplaced = true;
        }
        return true;
    }

    // Detach current surface. If expectedGen != 0, stale detach requests are ignored.
    bool detach(uint64_t expectedGen = 0) {
        std::shared_ptr<WindowHandle> old;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (!attached_ && !handle_) {
                return false;
            }
            if (expectedGen != 0 && gen_ != expectedGen) {
                return false;
            }
            old = std::move(handle_);
            attached_ = false;
            surfaceId_ = 0;
            width_ = 0;
            height_ = 0;
            ++gen_;
        }
        old.reset();
        return true;
    }

    std::shared_ptr<WindowHandle> acquireWindow(uint64_t* outGen = nullptr, int32_t* outW = nullptr,
                                                int32_t* outH = nullptr) const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!attached_ || !handle_ || width_ <= 0 || height_ <= 0) {
            return nullptr;
        }
        if (outGen) {
            *outGen = gen_;
        }
        if (outW) {
            *outW = width_;
        }
        if (outH) {
            *outH = height_;
        }
        return handle_;
    }

    bool isCurrent(uint64_t gen) const {
        std::lock_guard<std::mutex> lock(mtx_);
        return attached_ && gen != 0 && gen_ == gen && handle_ != nullptr;
    }

    SurfaceState state() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return SurfaceState{gen_, surfaceId_, width_, height_, attached_};
    }

    int32_t lastError() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return lastError_;
    }

  private:
    static WindowOps defaultOps() {
#ifndef HMDESK_SURFACE_NO_NATIVE_WINDOW
        return WindowOps{&OH_NativeWindow_CreateNativeWindowFromSurfaceId,
                         &OH_NativeWindow_DestroyNativeWindow};
#else
        return WindowOps{nullptr, nullptr};
#endif
    }

    WindowOps ops_{};
    mutable std::mutex mtx_;
    std::shared_ptr<WindowHandle> handle_;
    uint64_t gen_ = 0;
    uint64_t surfaceId_ = 0;
    int32_t width_ = 0;
    int32_t height_ = 0;
    bool attached_ = false;
    int32_t lastError_ = 0;
};

} // namespace hm_ctrl
