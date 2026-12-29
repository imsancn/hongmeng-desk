// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "display_surface.h"
#include "host.h"
#include "input.h"
#include "oh_h264_enc.h"
#include "pixels.h"
#include <hilog/log.h>
#include <multimedia/player_framework/native_avscreen_capture.h>
#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <window_manager/oh_display_manager.h>
#include <atomic>
#include <chrono>
#include <thread>

namespace hm {
using Clock = std::chrono::steady_clock;

struct Display {
    uint64_t id = 0;
    int32_t width = 0;
    int32_t height = 0;
    NativeDisplayManager_Rotation rotation{};

    bool read() {
        return OH_NativeDisplayManager_GetDefaultDisplayId(&id) == DISPLAY_MANAGER_OK &&
               OH_NativeDisplayManager_GetDefaultDisplayWidth(&width) == DISPLAY_MANAGER_OK &&
               OH_NativeDisplayManager_GetDefaultDisplayHeight(&height) == DISPLAY_MANAGER_OK &&
               OH_NativeDisplayManager_GetDefaultDisplayRotation(&rotation) == DISPLAY_MANAGER_OK &&
               id <= INT32_MAX && width >= 64 && height >= 64 && width <= 4096 && height <= 4096;
    }

    bool matches() const {
        Display actual;
        return actual.read() && id == actual.id && width == actual.width && height == actual.height &&
               rotation == actual.rotation;
    }
};

class Vp8 {
    vpx_codec_ctx_t codec{};
    vpx_image_t image{};
    bool open = false;
    Clock::time_point start{};

  public:
    bool init(int w, int h) {
        vpx_codec_enc_cfg_t cfg{};
        auto* vp8 = vpx_codec_vp8_cx();
        if (vpx_codec_enc_config_default(vp8, &cfg, 0))
            return false;
        cfg.g_w = w;
        cfg.g_h = h;
        cfg.g_threads = 3;
        cfg.g_timebase = {1, 1000};
        cfg.g_lag_in_frames = 0;
        cfg.rc_target_bitrate = 2500;
        cfg.rc_end_usage = VPX_CBR;
        cfg.kf_mode = VPX_KF_AUTO;
        cfg.kf_max_dist = 30;
        if (vpx_codec_enc_init(&codec, vp8, &cfg, 0))
            return false;
        open = true;
        vpx_codec_control(&codec, VP8E_SET_CPUUSED, 8);
        start = Clock::now();
        return vpx_img_alloc(&image, VPX_IMG_FMT_I420, w, h, 16) != nullptr;
    }

    // Called by the surface reader thread alone.
    bool encode(const uint8_t* pixels, int w, int h, bool bgra) {
        if (!open || !pixels || int(image.d_w) != w || int(image.d_h) != h)
            return false;
        pixels::i420(pixels, w, h, bgra, image.planes, image.stride);
        const int64_t pts =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        if (vpx_codec_encode(&codec, &image, pts, 67, hm_need_key() ? VPX_EFLAG_FORCE_KF : 0,
                             VPX_DL_REALTIME)) {
            return false;
        }
        vpx_codec_iter_t iter = nullptr;
        while (const auto* packet = vpx_codec_get_cx_data(&codec, &iter)) {
            if (packet->kind != VPX_CODEC_CX_FRAME_PKT)
                continue;
            const auto& frame = packet->data.frame;
            hm_frame(8, static_cast<const uint8_t*>(frame.buf), frame.sz, frame.pts,
                     (frame.flags & VPX_FRAME_IS_KEY) != 0);
        }
        return true;
    }

    void close() {
        if (!open)
            return;
        if (image.img_data)
            vpx_img_free(&image);
        vpx_codec_destroy(&codec);
        image = {};
        codec = {};
        open = false;
    }
};

// One adapter per process. The worker owns all media objects. The UI can cancel
// while in the background, and no ArkTS timer is required for device cleanup.
class Desktop {
    std::atomic<OH_AVScreenCapture*> source{nullptr};
    std::atomic<bool> started{false};
    std::atomic<bool> discard{false};
    std::atomic<bool> workerDone{true};
    std::thread worker;
    display_surface::Reader gpu;
    Vp8 vp8;
    OhH264Encoder avc;
    bool useH264 = false;
    std::atomic<bool> h264FallbackDone{false};
    Clock::time_point h264Start{};
    int preference = 0;
    inline static Desktop* instance = nullptr; // Reader callbacks have no context parameter.

    static void state(OH_AVScreenCapture* cap, OH_AVScreenCaptureStateCode status, void* user) {
        auto* self = static_cast<Desktop*>(user);
        if (cap != self->source.load())
            return;
        switch (status) {
        case OH_SCREEN_CAPTURE_STATE_STARTED:
            hm_started();
            self->started = true;
            break;
        case OH_SCREEN_CAPTURE_STATE_MIC_UNAVAILABLE:
        case OH_SCREEN_CAPTURE_STATE_MIC_MUTED_BY_USER:
        case OH_SCREEN_CAPTURE_STATE_MIC_UNMUTED_BY_USER:
            break;
        case OH_SCREEN_CAPTURE_STATE_CANCELED:
        case OH_SCREEN_CAPTURE_STATE_STOPPED_BY_USER:
            hm_end(0);
            break;
        case OH_SCREEN_CAPTURE_STATE_ENTER_PRIVATE_SCENE:
        case OH_SCREEN_CAPTURE_STATE_EXIT_PRIVATE_SCENE:
            hm_end(PRIVATE_SCENE);
            break;
        default:
            self->error = static_cast<int>(status);
            hm_end(CAPTURE_FAILED);
            break;
        }
    }

    static void content(OH_AVScreenCapture* cap, OH_AVScreenCaptureContentChangedEvent event, OH_Rect*,
                        void* user) {
        auto* self = static_cast<Desktop*>(user);
        if (cap == self->source.load() && event == OH_SCREEN_CAPTURE_CONTENT_UNAVAILABLE)
            hm_end(CAPTURE_FAILED);
    }

    static void failed(OH_AVScreenCapture* cap, int32_t code, void* user) {
        auto* self = static_cast<Desktop*>(user);
        if (cap != self->source.load())
            return;
        self->error = code;
        hm_end(CAPTURE_FAILED);
    }

    static void gpuError(int code) {
        instance->error = code;
        hm_end(CAPTURE_FAILED);
    }

    static void rgba(const uint8_t* data, int w, int h, int stride, bool bgra, int) {
        if (!instance->started || instance->discard)
            return;
        if (stride != w * 4) {
            gpuError(-201);
            return;
        }
        if (instance->useH264) {
            const int64_t ptsUs =
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - instance->h264Start)
                    .count();
            instance->avc.encodeRgba(data, w, h, bgra, ptsUs, hm_need_key());
            if (!instance->h264FallbackDone.load() && instance->avc.needsSwFallback()) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost", "h264_fallback err=%{public}d",
                             instance->avc.lastError());
                instance->avc.setPacketCallback(nullptr, nullptr);
                instance->avc.close();
                instance->h264FallbackDone = true;
                instance->avc.setPacketCallback(encoded, instance);
                if (!instance->avc.open(w, h, false)) {
                    instance->error = instance->avc.lastError();
                    hm_end(NO_VIDEO);
                    return;
                }
                instance->encoder = 2;
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                             "h264_open hw=0 err=%{public}d w=%{public}d h=%{public}d",
                             instance->avc.lastError(), w, h);
                instance->avc.encodeRgba(data, w, h, bgra, ptsUs, true);
            }
        } else if (!instance->vp8.encode(data, w, h, bgra)) {
            gpuError(-201);
        }
    }

    static void encoded(const uint8_t* data, size_t size, int64_t ptsUs, bool key, void* user) {
        auto* self = static_cast<Desktop*>(user);
        if (self->started && !self->discard)
            hm_frame(264, data, size, ptsUs / 1000, key);
    }

    bool captureRequested() const {
        const int phase = hm_status().phase;
        return phase == CAPTURING || phase == ARMING;
    }

    int startCapture(bool h264) {
        const int w = display.width, h = display.height;
        OHNativeWindow* sink = nullptr;
        useH264 = h264;
        if (h264) {
            avc.setPacketCallback(encoded, this);
            if (!avc.open(w, h, preference == 0))
                return avc.lastError();
            h264FallbackDone = !avc.isHw();
            h264Start = Clock::now();
            encoder = avc.isHw() ? 1 : 2;
            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                         "h264_open hw=%{public}d err=%{public}d w=%{public}d h=%{public}d",
                         avc.isHw() ? 1 : 0, avc.lastError(), w, h);
        } else {
            h264FallbackDone = true;
            if (!vp8.init(w, h))
                return -200;
            encoder = 3;
        }
        int rc = gpu.open(w, h, rgba, gpuError, sink, h264 ? 16 : 67);
        if (rc)
            return rc;
        if (!captureRequested())
            return -101;
        auto* cap = OH_AVScreenCapture_Create();
        if (!cap)
            return -102;
        source = cap;
        rc = OH_AVScreenCapture_SetStateCallback(cap, state, this);
        if (!rc)
            rc = OH_AVScreenCapture_SetErrorCallback(cap, failed, this);
        if (!rc)
            rc = OH_AVScreenCapture_SetCaptureContentChangedCallback(cap, content, this);
        if (rc)
            return rc;
        // The OS still owns its consent sheet, privacy indicator and private-window mask.
        // No microphone, raw data callback, video buffer acquisition or display fallback.
        auto* strategy = OH_AVScreenCapture_CreateCaptureStrategy();
        if (!strategy)
            return -105;
        // Request a full black frame on privacy windows, even before the state
        // callback terminates the session.
        rc = OH_AVScreenCapture_StrategyForPrivacyMaskMode(strategy, 0);
        if (!rc)
            rc = OH_AVScreenCapture_SetCaptureStrategy(cap, strategy);
        OH_AVScreenCapture_ReleaseCaptureStrategy(strategy);
        if (rc)
            return rc;
        OH_AVScreenCaptureConfig cfg{};
        cfg.captureMode = OH_CAPTURE_SPECIFIED_SCREEN;
        cfg.dataType = OH_ORIGINAL_STREAM;
        cfg.videoInfo.videoCapInfo.displayId = display.id;
        cfg.videoInfo.videoCapInfo.videoFrameWidth = w;
        cfg.videoInfo.videoCapInfo.videoFrameHeight = h;
        cfg.videoInfo.videoCapInfo.videoSource = OH_VIDEO_SOURCE_SURFACE_RGBA;
        const int fps = h264 ? 60 : 15;
        cfg.videoInfo.videoEncInfo.videoFrameRate = fps;
        rc = OH_AVScreenCapture_Init(cap, cfg);
        if (!rc)
            rc = OH_AVScreenCapture_SetMicrophoneEnabled(cap, false);
        if (!rc)
            OH_AVScreenCapture_ShowCursor(cap, true);
        if (rc || !captureRequested())
            return rc ? rc : -103;
        rc = OH_AVScreenCapture_StartScreenCaptureWithSurface(cap, sink);
        if (!rc)
            OH_AVScreenCapture_SetMaxVideoFrameRate(cap, fps);
        return rc;
    }

    void monitor(bool h264) {
        using namespace std::chrono_literals;
        Clock::time_point nextDisplay{}, firstFrameBy{};
        bool cursorShown = true;
        for (;;) {
            const auto status = hm_status();
            const bool active =
                status.phase == ARMING || status.phase == CAPTURING || status.phase == SHARING;
            const bool standby =
                status.unattended && (status.phase == LEASE_READY || status.phase == RECONNECTING ||
                                      (status.phase >= 1 && status.phase <= 3));
            if (!active && !standby)
                break;
            if (status.unattended && status.phase != ARMING && status.phase != LEASE_READY &&
                !status.leaseSeconds) {
                hm_end(LEASE_EXPIRED);
                break;
            }
            auto now = Clock::now();
            if (now >= nextDisplay) {
                if (!display.matches()) {
                    hm_end(DISPLAY_CHANGED);
                    break;
                }
                nextDisplay = now + 500ms;
            }
            if (started) {
                const bool wantCursor = hm_show_cursor();
                if (wantCursor != cursorShown) {
                    OH_AVScreenCapture_ShowCursor(source.load(), wantCursor);
                    cursorShown = wantCursor;
                }
                if (discard.load() != standby) {
                    discard = standby;
                    gpu.discard = standby;
                    // Optional rate hint. Both output callbacks also discard unconditionally in standby.
                    OH_AVScreenCapture_SetMaxVideoFrameRate(source.load(), standby ? 2 : (h264 ? 60 : 15));
                }
                if (!active || status.sent)
                    firstFrameBy = {};
                else if (firstFrameBy == Clock::time_point{})
                    firstFrameBy = now + 6s;
                if (firstFrameBy != Clock::time_point{} && now >= firstFrameBy) {
                    hm_end(NO_VIDEO);
                    break;
                }
                if (h264 && h264FallbackDone.load() && avc.lastError()) {
                    error = avc.lastError();
                    hm_end(NO_VIDEO);
                    break;
                }
                if (status.phase == SHARING || status.unattended)
                    input.pump();
            }
            if (status.control)
                hm_wait_input(2);
            else
                std::this_thread::sleep_for(20ms);
        }
    }

    void run() {
        const bool h264 = hm_status().codec == 264;
        int rc = -104;
        try {
            rc = startCapture(h264);
        } catch (...) {
            rc = -104;
        }
        if (rc) {
            error = rc;
            hm_end(CAPTURE_FAILED);
        } else {
            monitor(h264);
        }
        started = false;
        input.revoke();
        avc.cancelInputWait();
        if (auto* cap = source.exchange(nullptr)) {
            OH_AVScreenCapture_StopScreenCapture(cap);
            OH_AVScreenCapture_Release(cap);
        }
        gpu.close();
        vp8.close();
        avc.setPacketCallback(nullptr, nullptr);
        avc.close();
        workerDone = true;
    }

  public:
    Display display;
    Input input;
    std::atomic<int> encoder{0}, error{0};

    bool ready() {
        if (!workerDone)
            return false;
        if (worker.joinable())
            worker.join();
        return true;
    }

    void prepare(int mode) {
        discard = false;
        gpu.discard = false;
        preference = mode;
        encoder = 0;
        error = 0;
        input.reset(display.width, display.height, static_cast<int>(display.id));
    }

    bool approve(bool unattended) {
        if (worker.joinable() || !(unattended ? hm_arm() : hm_approve()))
            return false;
        if (!display.matches()) {
            hm_end(DISPLAY_CHANGED);
            return false;
        }
        instance = this;
        workerDone = false;
        try {
            worker = std::thread(&Desktop::run, this);
        } catch (...) {
            workerDone = true;
            hm_end(CAPTURE_FAILED);
            return false;
        }
        return true;
    }

    void stop(bool unloading = false) {
        // Revoke network access immediately. The codec can take time to drain,
        // so keep that wait off the ArkUI thread except during module teardown.
        // ready() prevents an old callback from reaching a new invitation.
        hm_end(0);
        hm_close();
        if (unloading && worker.joinable())
            worker.join();
    }
};
} // namespace hm
