// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../shared/perf_obs.h"
#include "bitrate_ctrl.h"
#include "capture_path.h"
#include "display_surface.h"
#include "host.h"
#include "idle_throttle.h"
#include "input.h"
#include "input_worker.h"
#include "oh_h264_enc.h"
#include "pixels.h"
#include "rate_state.h"
#include <hilog/log.h>
#include <multimedia/player_framework/native_avscreen_capture.h>
#include <vpx/vp8cx.h>
#include <vpx/vpx_encoder.h>
#include <window_manager/oh_display_manager.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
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

    using TaggedCb = void (*)(const uint8_t* data, size_t len, int64_t ptsMs, bool key, uint64_t pktGen,
                              uint32_t pktEpoch, void* ud);

    // Called by the surface reader thread alone.
    bool encode(const uint8_t* pixels, int w, int h, size_t srcStrideBytes, bool bgra, uint64_t pktGen,
                uint32_t pktEpoch, TaggedCb cb, void* ud, std::atomic<uint64_t>* encIn = nullptr,
                std::atomic<uint64_t>* encOut = nullptr, std::atomic<uint64_t>* encBytes = nullptr,
                std::atomic<uint64_t>* keyOut = nullptr, std::atomic<uint64_t>* keyBytes = nullptr,
                std::atomic<uint64_t>* encErr = nullptr) {
        if (!open || !pixels || int(image.d_w) != w || int(image.d_h) != h)
            return false;
        if (!pixels::i420(pixels, w, h, srcStrideBytes, bgra, image.planes, image.stride))
            return false;
        const int64_t pts =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        if (vpx_codec_encode(&codec, &image, pts, 67, hm_need_key() ? VPX_EFLAG_FORCE_KF : 0,
                             VPX_DL_REALTIME)) {
            if (encErr)
                encErr->fetch_add(1);
            return false;
        }
        if (encIn)
            encIn->fetch_add(1);
        vpx_codec_iter_t iter = nullptr;
        while (const auto* packet = vpx_codec_get_cx_data(&codec, &iter)) {
            if (packet->kind != VPX_CODEC_CX_FRAME_PKT)
                continue;
            const auto& frame = packet->data.frame;
            const bool isKey = (frame.flags & VPX_FRAME_IS_KEY) != 0;
            if (encOut)
                encOut->fetch_add(1);
            if (encBytes)
                encBytes->fetch_add(frame.sz);
            if (isKey) {
                if (keyOut)
                    keyOut->fetch_add(1);
                if (keyBytes)
                    keyBytes->fetch_add(frame.sz);
            }
            if (cb)
                cb(static_cast<const uint8_t*>(frame.buf), frame.sz, frame.pts, isKey, pktGen, pktEpoch, ud);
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
    CapturePathState pathState;
    BitrateCtrl bitrateCtrl;
    IdleThrottle idleThrottle;
    AuthGateState authGate;
    bool useH264 = false;
    std::atomic<bool> surfaceCaptureActive{false};
    std::atomic<bool> h264FallbackDone{false};
    std::atomic<bool> avcAccepting{false};
    std::atomic<bool> avcFatalFlag{false};
    std::atomic<int> avcInFlight{0};
    std::mutex avcDrainMtx;
    std::condition_variable avcDrainCv;
    Clock::time_point h264Start{};
    int preference = 0;
    std::string runId;
    std::atomic<uint64_t> captureGen{0};
    std::atomic<uint32_t> sendEpoch{1};
    std::atomic<int64_t> lastSurfaceKeyReqMs{0};
    Clock::time_point sessionOrigin{};
    std::atomic<int64_t> startedAtUs{-1};
    std::atomic<int64_t> startedAtNs{-1};
    std::mutex stateMtx;
    std::condition_variable stateCv;
    struct CaptureToken {
        Desktop* self = nullptr;
        uint64_t gen = 0;
    };
    std::atomic<bool> firstEncLogged{false};
    std::atomic<uint32_t> lastFirstAdmittedEpoch{0};
    std::atomic<uint32_t> lastFirstTxEpoch{0};
    std::atomic<uint64_t> encFallbackCount{0};
    std::atomic<uint64_t> vp8EncIn{0};
    std::atomic<uint64_t> vp8EncOut{0};
    std::atomic<uint64_t> vp8EncBytes{0};
    std::atomic<uint64_t> vp8KeyOut{0};
    std::atomic<uint64_t> vp8KeyBytes{0};
    std::atomic<uint64_t> vp8EncErr{0};
    inline static Desktop* instance = nullptr; // Reader callbacks have no context parameter.

    static int64_t steadyNowMs() {
        const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               Clock::now().time_since_epoch())
                               .count();
        return ms > 0 ? ms : 1;
    }

#if HMDESK_ADAPT_BITRATE
    static int64_t histP95Us(const uint32_t buckets[perf::kTotalBuckets]) {
        uint64_t total = 0;
        for (size_t i = 0; i < perf::kTotalBuckets; ++i)
            total += buckets[i];
        if (total == 0)
            return 0;
        const uint64_t target = (total * 95 + 99) / 100;
        uint64_t acc = 0;
        for (size_t i = 0; i < perf::kFiniteBuckets; ++i) {
            acc += buckets[i];
            if (acc >= target)
                return static_cast<int64_t>(perf::kHistBoundsUs[i]);
        }
        return 2000001LL;
    }
#endif

    void emitHostWindow(const char* segment, uint64_t winIndex, int64_t tUs, int64_t dtUs,
                        display_surface::CaptureCounters& prevCap, OhH264Encoder::EncPerf& prevEnc,
                        uint64_t& prevTxAdmitted, uint64_t& prevTxRejected, uint64_t& prevTxAttempts,
                        uint64_t& prevTxOk, uint64_t& prevTxBytes, uint64_t& prevWriteErr,
                        uint64_t& prevUnauthTx, uint64_t& prevVp8In, uint64_t& prevVp8Out,
                        uint64_t& prevVp8Bytes, uint64_t& prevVp8KeyOut, uint64_t& prevVp8KeyBytes,
                        uint64_t& prevVp8Err, uint64_t& prevFb, uint64_t& prevAuthDrop, bool isStandby) {
        HostPerfSnapshotV1 tx{};
        tx.version = perf::kSnapshotVersion;
        tx.struct_size = sizeof(HostPerfSnapshotV1);
        const bool hasTx = hm_perf_snapshot(&tx, true);

#if HMDESK_ADAPT_BITRATE
        if (useH264 && !isStandby && hasTx && bitrateCtrl.enabled() && !bitrateCtrl.isUnsupported()) {
            BitrateSignals sig{};
            sig.txRejectedDelta = tx.tx_rejected >= prevTxRejected ? (tx.tx_rejected - prevTxRejected) : 0;
            sig.writeErrDelta = tx.write_error >= prevWriteErr ? (tx.write_error - prevWriteErr) : 0;
            sig.queueFrames = tx.queue_frames;
            sig.txBytesDelta = tx.tx_bytes >= prevTxBytes ? (tx.tx_bytes - prevTxBytes) : 0;
            sig.writeP95Us = histP95Us(tx.write_hist);
            sig.dtUs = dtUs > 0 ? dtUs : 1000000;
            int64_t nextBps = bitrateCtrl.currentBps();
            if (bitrateCtrl.evaluateWindow(sig, nextBps)) {
                int32_t rc = -1;
                if (avc.setDynamicBitrate(nextBps, &rc)) {
                    bitrateCtrl.commitApplied(nextBps);
#if HMDESK_PERF_OBS
                    char extra[128];
                    std::snprintf(extra, sizeof(extra), "\"bitrate_bps\":%lld,\"rc\":0",
                                  static_cast<long long>(nextBps));
                    perf::emitEvent(runId, "host", "enc", captureGen.load(), sendEpoch.load(),
                                    "bitrate_change", tUs, extra);
#endif
                } else {
                    bitrateCtrl.markUnsupported(rc);
#if HMDESK_PERF_OBS
                    char extra[128];
                    std::snprintf(extra, sizeof(extra), "\"bitrate_bps\":%lld,\"rc\":%d",
                                  static_cast<long long>(bitrateCtrl.currentBps()), rc);
                    perf::emitEvent(runId, "host", "enc", captureGen.load(), sendEpoch.load(),
                                    "bitrate_unsupported", tUs, extra);
#endif
                }
            }
        }
#if !HMDESK_PERF_OBS
        if (hasTx) {
            prevTxRejected = tx.tx_rejected;
            prevWriteErr = tx.write_error;
            prevTxBytes = tx.tx_bytes;
        }
#endif
#else
        (void)isStandby;
#endif

#if HMDESK_PERF_OBS
        const uint64_t gen = captureGen.load();
        const uint32_t epoch = hasTx ? tx.epoch : sendEpoch.load();
        const uint64_t authDrop = authGate.totalDropped();
        const auto pd = pathState.decision();

        const auto pointer = input.takePointerPerf();
        if (pointer.moves) {
            char counts[112];
            std::snprintf(counts, sizeof(counts), "\"moves\":%llu,\"merged\":%llu",
                          static_cast<unsigned long long>(pointer.moves),
                          static_cast<unsigned long long>(pointer.merged));
            std::string hJson;
            bool comma = false;
            perf::appendHistField(hJson, comma, "move_queue_us", pointer.queueUs);
            perf::appendHistField(hJson, comma, "move_apply_us", pointer.applyUs);
            perf::emitWindow(runId, "host", "input", gen, epoch, segment, winIndex, tUs, dtUs,
                             counts, "", hJson);
        }

        const display_surface::CaptureCounters cap = gpu.takePerfSnapshot(true);
        {
            char nBuf[512];
            std::snprintf(
                nBuf, sizeof(nBuf),
                "\"notify\":%llu,\"coalesced\":%llu,\"acquired\":%llu,\"no_buffer\":%llu,"
                "\"acquire_error\":%llu,\"released\":%llu,\"skip_standby\":%llu,\"skip_rate\":%llu,"
                "\"skip_stop\":%llu,\"fence_timeout\":%llu,\"fence_error\":%llu,\"mapped\":%llu,"
                "\"unmapped\":%llu,\"map_error\":%llu,\"format_error\":%llu,\"packed_bytes\":%llu",
                static_cast<unsigned long long>(cap.notify - prevCap.notify),
                static_cast<unsigned long long>(cap.coalesced - prevCap.coalesced),
                static_cast<unsigned long long>(cap.acquired - prevCap.acquired),
                static_cast<unsigned long long>(cap.no_buffer - prevCap.no_buffer),
                static_cast<unsigned long long>(cap.acquire_error - prevCap.acquire_error),
                static_cast<unsigned long long>(cap.released - prevCap.released),
                static_cast<unsigned long long>(cap.skip_standby - prevCap.skip_standby),
                static_cast<unsigned long long>(cap.skip_rate - prevCap.skip_rate),
                static_cast<unsigned long long>(cap.skip_stop - prevCap.skip_stop),
                static_cast<unsigned long long>(cap.fence_timeout - prevCap.fence_timeout),
                static_cast<unsigned long long>(cap.fence_error - prevCap.fence_error),
                static_cast<unsigned long long>(cap.mapped - prevCap.mapped),
                static_cast<unsigned long long>(cap.unmapped - prevCap.unmapped),
                static_cast<unsigned long long>(cap.map_error - prevCap.map_error),
                static_cast<unsigned long long>(cap.format_error - prevCap.format_error),
                static_cast<unsigned long long>(cap.packed_bytes - prevCap.packed_bytes));
            char gBuf[128];
            std::snprintf(gBuf, sizeof(gBuf), "\"path\":%d,\"fb_reason\":%d,\"idle_tier\":%d",
                          static_cast<int>(pd.active), static_cast<int>(pd.reason),
                          static_cast<int>(idleThrottle.currentTier(steadyNowMs())));
            std::string hJson;
            bool comma = false;
            perf::appendHistField(hJson, comma, "fence_wait_us", cap.fence_wait_us);
            perf::appendHistField(hJson, comma, "map_us", cap.map_us);
            perf::appendHistField(hJson, comma, "mapped_hold_us", cap.mapped_hold_us);
            perf::emitWindow(runId, "host", "capture", gen, epoch, segment, winIndex, tUs, dtUs, nBuf, gBuf,
                             hJson);
            prevCap = cap;
        }

        {
            const uint64_t fb = encFallbackCount.load();
            char nBuf[448];
            char gBuf[128];
            std::string hJson;
            bool comma = false;
            std::snprintf(gBuf, sizeof(gBuf), "\"bitrate_bps\":%lld,\"adapt_unsup\":%d",
                          static_cast<long long>(bitrateCtrl.currentBps()),
                          bitrateCtrl.isUnsupported() ? 1 : 0);
            if (useH264) {
                const auto enc = avc.takePerfSnapshot(true);
                std::snprintf(
                    nBuf, sizeof(nBuf),
                    "\"enc_in\":%llu,\"enc_error\":%llu,\"enc_fallback\":%llu,\"busy_drop\":%llu,"
                    "\"enc_out\":%llu,\"enc_bytes\":%llu,\"key_out\":%llu,\"key_bytes\":%llu,"
                    "\"stale_output\":%llu,\"auth_drop\":%llu",
                    static_cast<unsigned long long>(enc.enc_in - prevEnc.enc_in),
                    static_cast<unsigned long long>(enc.enc_error - prevEnc.enc_error),
                    static_cast<unsigned long long>(fb - prevFb),
                    static_cast<unsigned long long>(enc.busy_drop - prevEnc.busy_drop),
                    static_cast<unsigned long long>(enc.enc_out - prevEnc.enc_out),
                    static_cast<unsigned long long>(enc.enc_bytes - prevEnc.enc_bytes),
                    static_cast<unsigned long long>(enc.key_out - prevEnc.key_out),
                    static_cast<unsigned long long>(enc.key_bytes - prevEnc.key_bytes),
                    static_cast<unsigned long long>(enc.stale_output - prevEnc.stale_output),
                    static_cast<unsigned long long>(authDrop - prevAuthDrop));
                perf::appendHistField(hJson, comma, "slot_wait_us", enc.slot_wait_us);
                perf::appendHistField(hJson, comma, "convert_us", enc.convert_us);
                perf::appendHistField(hJson, comma, "enc_delay_us", enc.enc_delay_us);
                prevEnc = enc;
            } else {
                const uint64_t vi = vp8EncIn.load(), vo = vp8EncOut.load(), vb = vp8EncBytes.load(),
                               vko = vp8KeyOut.load(), vkb = vp8KeyBytes.load(), ve = vp8EncErr.load();
                std::snprintf(
                    nBuf, sizeof(nBuf),
                    "\"enc_in\":%llu,\"enc_error\":%llu,\"enc_fallback\":%llu,\"enc_out\":%llu,"
                    "\"enc_bytes\":%llu,\"key_out\":%llu,\"key_bytes\":%llu",
                    static_cast<unsigned long long>(vi - prevVp8In),
                    static_cast<unsigned long long>(ve - prevVp8Err),
                    static_cast<unsigned long long>(fb - prevFb),
                    static_cast<unsigned long long>(vo - prevVp8Out),
                    static_cast<unsigned long long>(vb - prevVp8Bytes),
                    static_cast<unsigned long long>(vko - prevVp8KeyOut),
                    static_cast<unsigned long long>(vkb - prevVp8KeyBytes));
                prevVp8In = vi;
                prevVp8Out = vo;
                prevVp8Bytes = vb;
                prevVp8KeyOut = vko;
                prevVp8KeyBytes = vkb;
                prevVp8Err = ve;
            }
            prevFb = fb;
            prevAuthDrop = authDrop;
            perf::emitWindow(runId, "host", "enc", gen, epoch, segment, winIndex, tUs, dtUs, nBuf, gBuf,
                             hJson);
        }

        if (hasTx) {
            char nBuf[384];
            char gBuf[64];
            std::snprintf(
                nBuf, sizeof(nBuf),
                "\"tx_admitted\":%llu,\"tx_rejected\":%llu,\"tx_attempts\":%llu,\"tx_ok\":%llu,"
                "\"tx_bytes\":%llu,\"write_error\":%llu,\"unauthorized_tx\":%llu",
                static_cast<unsigned long long>(tx.tx_admitted - prevTxAdmitted),
                static_cast<unsigned long long>(tx.tx_rejected - prevTxRejected),
                static_cast<unsigned long long>(tx.tx_attempts - prevTxAttempts),
                static_cast<unsigned long long>(tx.tx_ok - prevTxOk),
                static_cast<unsigned long long>(tx.tx_bytes - prevTxBytes),
                static_cast<unsigned long long>(tx.write_error - prevWriteErr),
                static_cast<unsigned long long>(tx.unauthorized_tx - prevUnauthTx));
            std::snprintf(gBuf, sizeof(gBuf), "\"queue_frames\":%u", tx.queue_frames);
            perf::Hist qHist{}, wHist{};
            for (size_t i = 0; i < perf::kTotalBuckets; ++i) {
                qHist.buckets[i] = tx.tx_queue_hist[i];
                wHist.buckets[i] = tx.write_hist[i];
            }
            std::string hJson;
            bool comma = false;
            perf::appendHistField(hJson, comma, "tx_queue_us", qHist);
            perf::appendHistField(hJson, comma, "write_us", wHist);
            perf::emitWindow(runId, "host", "tx", gen, epoch, segment, winIndex, tUs, dtUs, nBuf, gBuf, hJson);
            prevTxAdmitted = tx.tx_admitted;
            prevTxRejected = tx.tx_rejected;
            prevTxAttempts = tx.tx_attempts;
            prevTxOk = tx.tx_ok;
            prevTxBytes = tx.tx_bytes;
            prevWriteErr = tx.write_error;
            prevUnauthTx = tx.unauthorized_tx;
        }
#else
        (void)hasTx;
        (void)segment;
        (void)winIndex;
        (void)tUs;
        (void)dtUs;
        (void)prevCap;
        (void)prevEnc;
        (void)prevTxAdmitted;
        (void)prevTxRejected;
        (void)prevTxAttempts;
        (void)prevTxOk;
        (void)prevTxBytes;
        (void)prevWriteErr;
        (void)prevUnauthTx;
        (void)prevVp8In;
        (void)prevVp8Out;
        (void)prevVp8Bytes;
        (void)prevVp8KeyOut;
        (void)prevVp8KeyBytes;
        (void)prevVp8Err;
        (void)prevFb;
        (void)prevAuthDrop;
#endif
    }

    static void state(OH_AVScreenCapture* cap, OH_AVScreenCaptureStateCode status, void* user) {
        auto* tok = static_cast<CaptureToken*>(user);
        if (!tok || !tok->self)
            return;
        auto* self = tok->self;
        if (cap != self->source.load() || tok->gen != self->captureGen.load())
            return;
        switch (status) {
        case OH_SCREEN_CAPTURE_STATE_STARTED:
            // Ignore duplicate STARTED callbacks; initialize exactly once per generation.
            if (!self->started.exchange(true)) {
                const auto now = Clock::now();
                const int64_t nowNs =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
                const int64_t tUs =
                    std::chrono::duration_cast<std::chrono::microseconds>(now - self->sessionOrigin).count();
                self->startedAtNs.store(nowNs);
                self->startedAtUs.store(tUs);
                self->avc.notifySurfaceCaptureStarted();
                hm_started();
                perf::emitEvent(self->runId, "host", "capture", tok->gen, 0, "started", tUs);
                {
                    std::lock_guard<std::mutex> lock(self->stateMtx);
                }
                self->stateCv.notify_all();
            }
            break;
        case OH_SCREEN_CAPTURE_STATE_MIC_UNAVAILABLE:
        case OH_SCREEN_CAPTURE_STATE_MIC_MUTED_BY_USER:
        case OH_SCREEN_CAPTURE_STATE_MIC_UNMUTED_BY_USER:
            break;
        case OH_SCREEN_CAPTURE_STATE_CANCELED:
        case OH_SCREEN_CAPTURE_STATE_STOPPED_BY_USER:
            hm_end(0);
            self->stateCv.notify_all();
            break;
        case OH_SCREEN_CAPTURE_STATE_ENTER_PRIVATE_SCENE:
        case OH_SCREEN_CAPTURE_STATE_EXIT_PRIVATE_SCENE:
            hm_end(PRIVATE_SCENE);
            self->stateCv.notify_all();
            break;
        default:
            self->error = static_cast<int>(status);
            hm_end(CAPTURE_FAILED);
            self->stateCv.notify_all();
            break;
        }
    }

    static void content(OH_AVScreenCapture* cap, OH_AVScreenCaptureContentChangedEvent event, OH_Rect*,
                        void* user) {
        auto* tok = static_cast<CaptureToken*>(user);
        if (!tok || !tok->self)
            return;
        auto* self = tok->self;
        if (cap == self->source.load() && tok->gen == self->captureGen.load() &&
            event == OH_SCREEN_CAPTURE_CONTENT_UNAVAILABLE) {
            hm_end(CAPTURE_FAILED);
            self->stateCv.notify_all();
        }
    }

    static void failed(OH_AVScreenCapture* cap, int32_t code, void* user) {
        auto* tok = static_cast<CaptureToken*>(user);
        if (!tok || !tok->self)
            return;
        auto* self = tok->self;
        if (cap != self->source.load() || tok->gen != self->captureGen.load())
            return;
        self->error = code;
        hm_end(CAPTURE_FAILED);
        self->stateCv.notify_all();
    }

    static void gpuError(int code) {
        instance->error = code;
        hm_end(CAPTURE_FAILED);
    }

    struct AvcInFlightGuard {
        Desktop* self;
        explicit AvcInFlightGuard(Desktop* s) : self(s) { self->avcInFlight.fetch_add(1); }
        ~AvcInFlightGuard() {
            if (self->avcInFlight.fetch_sub(1) == 1) {
                std::lock_guard<std::mutex> lock(self->avcDrainMtx);
                self->avcDrainCv.notify_all();
            }
        }
    };

    void waitAvcIdle() {
        std::unique_lock<std::mutex> lock(avcDrainMtx);
        avcDrainCv.wait(lock, [this] { return avcInFlight.load() == 0; });
    }

    static void rgba(const uint8_t* data, int w, int h, int stride, bool bgra, int) {
        if (!instance->started || instance->discard)
            return;
        if (!data || w < 64 || h < 64 || stride < w * 4 || stride > 65536) {
            gpuError(-201);
            return;
        }
        const size_t srcStrideBytes = static_cast<size_t>(stride);
        const uint64_t inGen = instance->captureGen.load();
        const uint32_t inEpoch = instance->sendEpoch.load();
        if (instance->useH264) {
            if (instance->surfaceCaptureActive.load() || !instance->avcAccepting.load())
                return;
            AvcInFlightGuard inflight(instance);
            if (!instance->avcAccepting.load())
                return;
            const int64_t ptsUs =
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - instance->h264Start)
                    .count();
            const EncodeResult er = instance->avc.encodeRgba(data, w, h, srcStrideBytes, bgra, ptsUs,
                                                             hm_need_key(), inGen, inEpoch);
            if (er == EncodeResult::Fatal) {
                // Do NOT rebuild/close encoder on capture callback while buffer is mapped.
                // monitor() owns encoder lifecycle and performs the single safe fallback.
                instance->avcFatalFlag.store(true);
                instance->stateCv.notify_all();
            }
        } else if (!instance->vp8.encode(data, w, h, srcStrideBytes, bgra, inGen, inEpoch, encodedVp8,
                                         instance, &instance->vp8EncIn, &instance->vp8EncOut,
                                         &instance->vp8EncBytes, &instance->vp8KeyOut, &instance->vp8KeyBytes,
                                         &instance->vp8EncErr)) {
            gpuError(-201);
        }
    }

    static void onTxWritten(uint32_t epoch, uint64_t txOk, uint64_t bytes, void* user) {
        auto* self = static_cast<Desktop*>(user);
        if (!self)
            return;
        uint32_t prev = self->lastFirstTxEpoch.load();
        if (epoch != 0 && prev != epoch && self->lastFirstTxEpoch.compare_exchange_strong(prev, epoch)) {
            char extra[96];
            std::snprintf(extra, sizeof(extra), "\"tx_ok\":%llu,\"bytes\":%llu",
                          static_cast<unsigned long long>(txOk), static_cast<unsigned long long>(bytes));
            perf::emitEvent(self->runId, "host", "tx", self->captureGen.load(), epoch, "first_tx",
                            perf::nowUsSince(self->sessionOrigin), extra);
        }
    }

    static void submitEncodedFrame(Desktop* self, int codecId, const uint8_t* data, size_t size,
                                   int64_t ptsMs, bool key, uint64_t pktGen, uint32_t pktEpoch) {
        if (!self || !data || size == 0)
            return;
        if (!self->firstEncLogged.exchange(true)) {
            char extra[64];
            std::snprintf(extra, sizeof(extra), "\"codec\":%d,\"key\":%s", codecId, key ? "true" : "false");
            perf::emitEvent(self->runId, "host", "enc", self->captureGen.load(), pktEpoch, "first_enc",
                            perf::nowUsSince(self->sessionOrigin), extra);
        }
        HostAuthSnapshotV1 auth{};
        auth.version = perf::kSnapshotVersion;
        auth.struct_size = sizeof(HostAuthSnapshotV1);
        if (!hm_auth_snapshot(&auth))
            return;
        const bool isIndepKey =
            (codecId == 264) ? (key && AuthGateState::hasH264SpsPpsAndIdr(data, size)) : key;
        // Unattended ARMING probe: allow only a fresh independently-decodable keyframe
        // belonging to the current captureGen to advance Arming -> Ready in Rust
        // (Rust guarantees zero bytes are queued/sent during ARMING).
        if (auth.unattended && auth.phase == ARMING) {
            if (self->started.load() && !self->discard.load() && pktGen == self->captureGen.load() &&
                isIndepKey) {
                (void)hm_frame_tagged(codecId, data, size, ptsMs, true, pktGen, pktEpoch);
            }
            return;
        }
        AuthGateState::GateInput gateIn{};
        gateIn.pktCaptureGen = pktGen;
        gateIn.pktSendEpoch = pktEpoch;
        gateIn.liveSendEpoch = auth.epoch;
        gateIn.started = self->started.load();
        gateIn.discard = self->discard.load();
        gateIn.phaseAuthorized =
            (auth.phase == CAPTURING || auth.phase == SHARING) && auth.os_capture != 0 &&
            auth.codec == codecId;
        gateIn.unattended = (auth.unattended != 0);
        gateIn.requireEncrypted = (auth.require_encrypted != 0);
        gateIn.leaseOk = (auth.lease_active != 0 && auth.peer_present != 0);
        gateIn.encryptedOk = (auth.encrypted != 0);
        gateIn.isKey = key;
        gateIn.isIndependentlyDecodable = isIndepKey;
        if (self->authGate.evaluate(gateIn) != AuthGateState::GateResult::Allow)
            return;
        const bool admitted = hm_frame_tagged(codecId, data, size, ptsMs, key, pktGen, pktEpoch);
        if (admitted && pktEpoch != 0) {
            uint32_t prev = self->lastFirstAdmittedEpoch.load();
            if (prev != pktEpoch && self->lastFirstAdmittedEpoch.compare_exchange_strong(prev, pktEpoch)) {
                char extra[64];
                std::snprintf(extra, sizeof(extra), "\"codec\":%d", codecId);
                perf::emitEvent(self->runId, "host", "tx", self->captureGen.load(), pktEpoch,
                                "first_admitted", perf::nowUsSince(self->sessionOrigin), extra);
            }
        }
    }

    static void encodedVp8(const uint8_t* data, size_t size, int64_t ptsMs, bool key, uint64_t pktGen,
                           uint32_t pktEpoch, void* user) {
        submitEncodedFrame(static_cast<Desktop*>(user), 8, data, size, ptsMs, key, pktGen, pktEpoch);
    }

    static void encodedTagged(const uint8_t* data, size_t size, int64_t ptsUs, bool key, uint64_t pktGen,
                              uint32_t pktEpoch, void* user) {
        submitEncodedFrame(static_cast<Desktop*>(user), 264, data, size, ptsUs / 1000, key, pktGen,
                           pktEpoch);
    }

    static void encoded(const uint8_t* data, size_t size, int64_t ptsUs, bool key, void* user) {
        auto* self = static_cast<Desktop*>(user);
        encodedTagged(data, size, ptsUs, key, self->captureGen.load(), self->sendEpoch.load(), user);
    }

    void logPathMeta() const {
        const auto pd = pathState.decision();
        const auto meta = avc.colorFormatMeta();
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                     "capture_path req=%{public}s active=%{public}s fb=%{public}s pix=%{public}s "
                     "bitrate=%{public}lld gop=%{public}d mode=%{public}d bframe=%{public}d "
                     "matrix=%{public}s range=%{public}s swap_rb=%{public}d",
                     capturePathName(pd.requested), capturePathName(pd.active),
                     captureFallbackReasonName(pd.reason), meta.pixFmt,
                     static_cast<long long>(meta.configuredBitrateBps), meta.configuredGopMs,
                     meta.bitrateMode, meta.bFrameEnabled, meta.matrix, meta.range, HMDESK_GPUBLIT_SWAP_RB);
#if HMDESK_PERF_OBS
        char extra[320];
        std::snprintf(extra, sizeof(extra),
                      "\"req\":\"%s\",\"active\":\"%s\",\"fb\":\"%s\",\"pix\":\"%s\","
                      "\"bitrate_bps\":%lld,\"gop_ms\":%d,\"bitrate_mode\":%d,\"bframe\":%d,"
                      "\"matrix\":\"%s\",\"range\":\"%s\",\"swap_rb\":%d",
                      capturePathName(pd.requested), capturePathName(pd.active),
                      captureFallbackReasonName(pd.reason), meta.pixFmt,
                      static_cast<long long>(meta.configuredBitrateBps), meta.configuredGopMs,
                      meta.bitrateMode, meta.bFrameEnabled, meta.matrix, meta.range, HMDESK_GPUBLIT_SWAP_RB);
        perf::emitEvent(runId, "host", "capture", captureGen.load(), sendEpoch.load(), "path_selected",
                        perf::nowUsSince(sessionOrigin), extra);
#endif
    }

    bool captureRequested() const {
        const int phase = hm_status().phase;
        return phase == CAPTURING || phase == ARMING;
    }

    int startCapture(bool h264, CaptureToken* tok) {
        const int w = display.width, h = display.height;
        const bool isUnattended = hm_status().unattended != 0;
        hm_set_capture_gen(tok->gen);
        const uint32_t curEpoch = hm_current_epoch();
        sendEpoch.store(curEpoch);
        pathState.freeze(HMDESK_CAPTURE_PATH, h264, isUnattended);
        idleThrottle.reset(h264 && !isUnattended && (HMDESK_IDLE_THROTTLE != 0), steadyNowMs());
        bitrateCtrl.reset(HMDESK_ENC_BITRATE_BPS, h264 && (HMDESK_ADAPT_BITRATE != 0));
        authGate.resetSession(tok->gen, curEpoch);
        gpu.setIdleThrottle((h264 && !isUnattended) ? &idleThrottle : nullptr);
        surfaceCaptureActive.store(false);
        OHNativeWindow* sink = nullptr;
        useH264 = h264;
        if (h264) {
            avc.setTaggedPacketCallback(encodedTagged, this);
            avc.setSessionTag(tok->gen, curEpoch);
            bool directReady = false;
            if (pathState.usesEncoderSurface()) {
                OHNativeWindow* encWin = nullptr;
                CaptureFallbackReason fb = CaptureFallbackReason::None;
                if (avc.openSurface(w, h, preference == 0, encWin, &fb) && encWin) {
                    sink = encWin;
                    surfaceCaptureActive.store(true);
                    h264FallbackDone = true;
                    avcFatalFlag = false;
                    avcAccepting = false;
                    h264Start = Clock::now();
                    encoder = avc.isHw() ? 1 : 2;
                    directReady = true;
                } else {
                    avc.close();
                    pathState.fallbackToAutoCpu(fb == CaptureFallbackReason::None
                                                    ? CaptureFallbackReason::EncoderOpenFailed
                                                    : fb);
                }
            } else if (pathState.usesGpuBlit()) {
                OHNativeWindow* encWin = nullptr;
                CaptureFallbackReason fb = CaptureFallbackReason::None;
                if (avc.openSurface(w, h, preference == 0, encWin, &fb) && encWin) {
                    const int blitRc = gpu.openGpuBlit(w, h, encWin, gpuError, sink, 16, 60);
                    if (blitRc == 0 && sink) {
                        surfaceCaptureActive.store(true);
                        h264FallbackDone = true;
                        avcFatalFlag = false;
                        avcAccepting = false;
                        h264Start = Clock::now();
                        encoder = avc.isHw() ? 1 : 2;
                        directReady = true;
                    } else {
                        gpu.close();
                        avc.close();
                        pathState.fallbackToAutoCpu(CaptureFallbackReason::GlBlitInitFailed);
                    }
                } else {
                    avc.close();
                    pathState.fallbackToAutoCpu(fb == CaptureFallbackReason::None
                                                    ? CaptureFallbackReason::EncoderOpenFailed
                                                    : fb);
                }
            }
            if (!directReady) {
                avc.setTaggedPacketCallback(encodedTagged, this);
                avc.setSessionTag(tok->gen, curEpoch);
                if (!avc.open(w, h, preference == 0))
                    return avc.lastError();
                h264FallbackDone = !avc.isHw();
                avcFatalFlag = false;
                avcAccepting = true;
                h264Start = Clock::now();
                encoder = avc.isHw() ? 1 : 2;
                const bool preferGl = pathState.usesGlReadback();
                const int rc = gpu.open(w, h, rgba, gpuError, sink, 16, 60, preferGl);
                if (rc)
                    return rc;
            }
            logPathMeta();
            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                         "h264_open hw=%{public}d surface=%{public}d err=%{public}d w=%{public}d h=%{public}d",
                         avc.isHw() ? 1 : 0, surfaceCaptureActive.load() ? 1 : 0, avc.lastError(), w, h);
        } else {
            h264FallbackDone = true;
            if (!vp8.init(w, h))
                return -200;
            encoder = 3;
            const int rc = gpu.open(w, h, rgba, gpuError, sink, 67, 15, false);
            if (rc)
                return rc;
        }
        if (!captureRequested())
            return -101;
        auto* cap = OH_AVScreenCapture_Create();
        if (!cap)
            return -102;
        source = cap;
        int rc = OH_AVScreenCapture_SetStateCallback(cap, state, tok);
        if (!rc)
            rc = OH_AVScreenCapture_SetErrorCallback(cap, failed, tok);
        if (!rc)
            rc = OH_AVScreenCapture_SetCaptureContentChangedCallback(cap, content, tok);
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
        // Do NOT call SetMaxVideoFrameRate before valid OH_SCREEN_CAPTURE_STATE_STARTED;
        // monitor() owns RateState and applies the target once STARTED has fired.
        return OH_AVScreenCapture_StartScreenCaptureWithSurface(cap, sink);
    }

    void pumpInput() {
        if (input.pump() <= 0 || !idleThrottle.enabled())
            return;
        const int64_t nowMs = steadyNowMs();
        const auto prevTier = idleThrottle.currentTier(nowMs);
        if (idleThrottle.onAuthorizedInput(nowMs, true, true) && prevTier != IdleTier::Active) {
            gpu.notifyIdleWake();
#if HMDESK_PERF_OBS
            char extra[128];
            std::snprintf(extra, sizeof(extra),
                          "\"reason\":\"input\",\"prev_tier\":\"%s\",\"new_tier\":\"active\"",
                          idleTierName(prevTier));
            perf::emitEvent(runId, "host", "capture", captureGen.load(), sendEpoch.load(),
                            "idle_wake", perf::nowUsSince(sessionOrigin), extra);
#endif
        }
    }

    void monitor(bool h264, uint64_t runGen) {
        using namespace std::chrono_literals;
        InputWorker inputWorker;
        Clock::time_point nextDisplay{}, firstFrameBy{};
        Clock::time_point nextPerf = Clock::now() + 1s;
        Clock::time_point lastPerfAt = Clock::now();
        uint64_t perfIndex = 0;
        display_surface::CaptureCounters prevCap{};
        OhH264Encoder::EncPerf prevEnc{};
        uint64_t prevTxAdmitted = 0, prevTxRejected = 0, prevTxAttempts = 0, prevTxOk = 0, prevTxBytes = 0,
                 prevWriteErr = 0, prevUnauthTx = 0;
        uint64_t prevVp8In = 0, prevVp8Out = 0, prevVp8Bytes = 0, prevVp8KeyOut = 0, prevVp8KeyBytes = 0,
                 prevVp8Err = 0, prevFb = 0, prevAuthDrop = 0;
        bool cursorShown = true;
        Clock::time_point retryCursor{};
        int lastCursorError = 0;
        RateState rate{};
        rate.resetForCapture();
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
                    idleThrottle.onActivity(steadyNowMs(), ActivityReason::DisplayChange);
                    hm_end(DISPLAY_CHANGED);
                    break;
                }
                nextDisplay = now + 500ms;
            }
            if (now >= nextPerf) {
                const int64_t dtUs =
                    std::chrono::duration_cast<std::chrono::microseconds>(now - lastPerfAt).count();
                emitHostWindow(standby ? "standby" : "measure", ++perfIndex,
                               perf::nowUsSince(sessionOrigin), dtUs, prevCap, prevEnc, prevTxAdmitted,
                               prevTxRejected, prevTxAttempts, prevTxOk, prevTxBytes, prevWriteErr,
                               prevUnauthTx, prevVp8In, prevVp8Out, prevVp8Bytes, prevVp8KeyOut,
                               prevVp8KeyBytes, prevVp8Err, prevFb, prevAuthDrop, standby);
                lastPerfAt = now;
                nextPerf = now + 1s;
            }
            auto* cap = source.load();
            if (cap && started.load() && runGen == captureGen.load()) {
                if ((status.phase == SHARING || status.unattended) && input.grant.load() != UNAUTHORIZED) {
                    inputWorker.start([this] { pumpInput(); }, [this] { input.revoke(); });
                    if (!inputWorker.active())
                        pumpInput();
                }
                const bool wantCursor = hm_show_cursor();
                if (wantCursor != cursorShown && now >= retryCursor) {
                    const int rc = OH_AVScreenCapture_ShowCursor(cap, wantCursor);
                    if (rc == AV_SCREEN_CAPTURE_ERR_OK) {
                        cursorShown = wantCursor;
                        lastCursorError = 0;
                    } else {
                        // Keep the last successful mode and retry a rejected change at a slow rate.
                        retryCursor = rc == AV_SCREEN_CAPTURE_ERR_UNSUPPORT ? Clock::time_point::max()
                                                                            : now + 500ms;
                        if (lastCursorError != rc)
                            OH_LOG_Print(LOG_APP, LOG_WARN, 0x3200, "HMDeskHost",
                                         "capture_cursor_failed rc=%{public}d", rc);
                        lastCursorError = rc;
                    }
                }
                auto advanceEncoderEpochBarrier = [&](uint32_t nextEpoch) {
                    sendEpoch.store(nextEpoch);
                    authGate.onEpochChange(nextEpoch);
                    if (!h264)
                        return;
                    if (surfaceCaptureActive.load()) {
                        if (avc.flushAndAdvanceEpoch(runGen, nextEpoch))
                            return;
                        // Flush failed or unsupported: immediately halt output delivery so old-epoch
                        // frames cannot be misattributed to nextEpoch.
                        const int flushRc = avc.lastError() ? avc.lastError() : -734;
                        avc.setTaggedPacketCallback(nullptr, nullptr);
                        authGate.onStandbyEnter();
                        if (pathState.usesGpuBlit()) {
                            const bool keepHw = avc.isHw();
                            const bool prevGpuDiscard = gpu.discard.load();
                            gpu.discard = true;
                            const int detachRc = gpu.detachGpuBlitTarget();
                            if (decideGpuBlitAfterDetach(detachRc) !=
                                GpuBlitDetachDecision::SafeToCloseAndRebuild) {
                                // Detach was not confirmed (e.g. timeout -472 or worker exit -471):
                                // never destroy OHNativeWindow while the GL thread may still use it.
                                // Defer avc.close() to Desktop::run() after gpu.close() joins the worker.
                                discard = true;
                                gpu.discard = true;
                                error = detachRc ? detachRc : flushRc;
#if HMDESK_PERF_OBS
                                char extra[192];
                                std::snprintf(extra, sizeof(extra),
                                              "\"path\":\"gpu_blit\",\"result\":\"defer_close\","
                                              "\"stage\":\"detach\",\"flush_rc\":%d,\"rc\":%d",
                                              flushRc, error.load());
                                perf::emitEvent(runId, "host", "enc", runGen, nextEpoch,
                                                "surface_epoch_rebuild",
                                                perf::nowUsSince(sessionOrigin), extra);
#endif
                                avcFatalFlag.store(true);
                                return;
                            }
                            avc.close();
                            OHNativeWindow* newEncWin = nullptr;
                            CaptureFallbackReason fb = CaptureFallbackReason::None;
                            avc.setTaggedPacketCallback(encodedTagged, this);
                            avc.setSessionTag(runGen, nextEpoch);
                            bool deferClose = false;
                            if (avc.openSurface(display.width, display.height, keepHw, newEncWin, &fb) &&
                                newEncWin) {
                                const int reRc = gpu.reattachGpuBlitTarget(newEncWin);
                                const auto reDecision = decideGpuBlitAfterReattach(reRc);
                                if (reDecision == GpuBlitReattachDecision::RebuildSucceeded) {
                                    encoder = avc.isHw() ? 1 : 2;
                                    avc.markForceKeyNext();
                                    gpu.discard = prevGpuDiscard;
#if HMDESK_PERF_OBS
                                    char extra[160];
                                    std::snprintf(extra, sizeof(extra),
                                                  "\"path\":\"gpu_blit\",\"result\":\"ok\",\"flush_rc\":%d",
                                                  flushRc);
                                    perf::emitEvent(runId, "host", "enc", runGen, nextEpoch,
                                                    "surface_epoch_rebuild",
                                                    perf::nowUsSince(sessionOrigin), extra);
#endif
                                    return;
                                }
                                error = reRc;
                                deferClose =
                                    (reDecision == GpuBlitReattachDecision::DeferCloseUntilGpuJoinAndFail);
                            } else {
                                error = avc.lastError() ? avc.lastError() : flushRc;
                            }
                            avc.setTaggedPacketCallback(nullptr, nullptr);
                            avc.failSurfaceBarrier();
                            if (!deferClose)
                                avc.close();
                            discard = true;
                            gpu.discard = true;
#if HMDESK_PERF_OBS
                            char extra[192];
                            std::snprintf(extra, sizeof(extra),
                                          "\"path\":\"gpu_blit\",\"result\":\"%s\","
                                          "\"stage\":\"reattach\",\"flush_rc\":%d,\"rc\":%d",
                                          deferClose ? "defer_close" : "failed", flushRc,
                                          error.load());
                            perf::emitEvent(runId, "host", "enc", runGen, nextEpoch,
                                            "surface_epoch_rebuild", perf::nowUsSince(sessionOrigin), extra);
#endif
                            avcFatalFlag.store(true);
                            return;
                        }
                        // EncoderSurface: capture producer is directly bound to the encoder window and
                        // cannot be swapped on an active capture session; stop delivery and end safely.
                        discard = true;
                        gpu.discard = true;
                        error = flushRc;
#if HMDESK_PERF_OBS
                        char extra[160];
                        std::snprintf(extra, sizeof(extra),
                                      "\"path\":\"encoder_surface\",\"action\":\"stop_and_end\",\"rc\":%d",
                                      flushRc);
                        perf::emitEvent(runId, "host", "enc", runGen, nextEpoch, "surface_flush_failed",
                                        perf::nowUsSince(sessionOrigin), extra);
#endif
                        avcFatalFlag.store(true);
                        return;
                    }
                    avcAccepting.store(false);
                    waitAvcIdle();
                    if (!avc.flushAndAdvanceEpoch(runGen, nextEpoch)) {
                        // Provable barrier fallback: rebuild encoder cleanly when flush is unavailable.
                        const bool keepHw = avc.isHw();
                        avc.setTaggedPacketCallback(nullptr, nullptr);
                        avc.cancelInputWait();
                        avc.close();
                        avc.setTaggedPacketCallback(encodedTagged, this);
                        avc.setSessionTag(runGen, nextEpoch);
                        if (!avc.open(display.width, display.height, keepHw)) {
                            avcFatalFlag.store(true);
                            return;
                        }
                        encoder = avc.isHw() ? 1 : 2;
                    }
                    avc.markForceKeyNext();
                    avcAccepting.store(true);
                };

                const bool wasDiscard = discard.load();
                if (wasDiscard != standby) {
                    if (standby) {
                        discard = true;
                        gpu.discard = true;
                        authGate.onStandbyEnter();
                        if (h264)
                            avc.notifyStandbyOrStop();
                        hm_resume_active();
                        advanceEncoderEpochBarrier(hm_current_epoch());
                    } else {
                        // Leaving standby: clear queued stale frames, advance epoch, flush/rebuild barrier, require fresh IDR.
                        hm_resume_active();
                        idleThrottle.onActivity(steadyNowMs(), ActivityReason::AuthOrResume);
                        advanceEncoderEpochBarrier(hm_current_epoch());
                        if (!avcFatalFlag.load()) {
                            gpu.discard = false;
                            discard = false;
                        }
                    }
                } else {
                    const uint32_t rustEpoch = hm_current_epoch();
                    if (rustEpoch != 0 && rustEpoch != sendEpoch.load()) {
                        advanceEncoderEpochBarrier(rustEpoch);
                    }
                }
                if (h264 && !standby && hm_need_key()) {
                    const int64_t nowMs = steadyNowMs();
                    idleThrottle.onActivity(nowMs, ActivityReason::KeyframeRequest);
                    if (surfaceCaptureActive.load()) {
                        int64_t prevReq = lastSurfaceKeyReqMs.load();
                        if (nowMs - prevReq >= 250 &&
                            lastSurfaceKeyReqMs.compare_exchange_strong(prevReq, nowMs)) {
                            avc.notifySurfaceDemand();
                            avc.requestKeyframe();
                        }
                    }
                }
                const int targetFps = standby ? 2 : (h264 ? 60 : 15);
                const int64_t nowNs =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
                if (rate.shouldApply(targetFps, nowNs)) {
                    const int32_t rateRc = OH_AVScreenCapture_SetMaxVideoFrameRate(cap, targetFps);
                    rate.recordResult(targetFps, rateRc, nowNs);
#if HMDESK_PERF_OBS
                    const int64_t sNs = startedAtNs.load();
                    const int64_t tUs = perf::nowUsSince(sessionOrigin);
                    char extra[192];
                    std::snprintf(extra, sizeof(extra),
                                  "\"target\":%d,\"attempt\":%d,\"rc\":%d,\"pre_started\":false,"
                                  "\"start_to_rate_us\":%lld",
                                  targetFps, rate.attempts, rateRc,
                                  static_cast<long long>(sNs < 0 ? -1 : (nowNs - sNs) / 1000));
                    perf::emitEvent(runId, "host", "capture", runGen, 0, "rate_apply", tUs, extra);
#endif
                }
                if (!active || status.sent)
                    firstFrameBy = {};
                else if (firstFrameBy == Clock::time_point{})
                    firstFrameBy = now + 6s;
                if (firstFrameBy != Clock::time_point{} && now >= firstFrameBy) {
                    hm_end(NO_VIDEO);
                    break;
                }
                if (h264) {
                    const StallReason stall = avc.stallReason(standby, false);
                    const bool encBad =
                        avcFatalFlag.load() || avc.fatalError() != 0 || stall != StallReason::None;
                    if (encBad) {
                        const int errCode = avc.fatalError() ? avc.fatalError() : avc.lastError();
                        if (surfaceCaptureActive.load()) {
                            const int reportRc = error.load() ? error.load() : (errCode ? errCode : -733);
                            // Capture producer is bound to the Surface window; do not swap mid-stream.
#if HMDESK_PERF_OBS
                            char extra[160];
                            std::snprintf(extra, sizeof(extra),
                                          "\"path\":\"%s\",\"reason\":\"%s\",\"rc\":%d",
                                          capturePathName(pathState.active()), stallReasonName(stall),
                                          reportRc);
                            perf::emitEvent(runId, "host", "enc", runGen, sendEpoch.load(),
                                            "surface_runtime_error", perf::nowUsSince(sessionOrigin), extra);
#endif
                            if (error.load() == 0)
                                error = reportRc;
                            hm_end(NO_VIDEO);
                            break;
                        }
                        if (!h264FallbackDone.load()) {
                            avcAccepting.store(false);
                            avc.setTaggedPacketCallback(nullptr, nullptr);
                            avc.cancelInputWait();
                            waitAvcIdle();
                            encFallbackCount.fetch_add(1);
#if HMDESK_PERF_OBS
                            char extra[160];
                            std::snprintf(extra, sizeof(extra),
                                          "\"from\":\"hw_avc\",\"to\":\"sw_avc\",\"reason\":\"%s\","
                                          "\"rc\":%d",
                                          stallReasonName(stall), errCode);
                            perf::emitEvent(runId, "host", "enc", runGen, sendEpoch.load(), "path_fallback",
                                            perf::nowUsSince(sessionOrigin), extra);
#endif
                            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                                         "h264_fallback err=%{public}d reason=%{public}s", errCode,
                                         stallReasonName(stall));
                            avc.close();
                            h264FallbackDone.store(true);
                            avcFatalFlag.store(false);
                            hm_resume_active();
                            const uint32_t nextEpoch = hm_current_epoch();
                            sendEpoch.store(nextEpoch);
                            authGate.onEpochChange(nextEpoch);
                            avc.setTaggedPacketCallback(encodedTagged, this);
                            avc.setSessionTag(runGen, nextEpoch);
                            if (!avc.open(display.width, display.height, false)) {
                                error = avc.lastError() ? avc.lastError() : -722;
                                hm_end(NO_VIDEO);
                                break;
                            }
                            encoder = 2;
                            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3200, "HMDeskHost",
                                         "h264_open hw=0 err=%{public}d w=%{public}d h=%{public}d",
                                         avc.lastError(), display.width, display.height);
                            avc.markForceKeyNext();
                            avcAccepting.store(true);
                        } else {
                            error = errCode ? errCode : -722;
                            hm_end(NO_VIDEO);
                            break;
                        }
                    }
                }
            }
            if (status.control && !inputWorker.active()) {
                hm_wait_input(2);
            } else if (!started.load()) {
                std::unique_lock<std::mutex> lock(stateMtx);
                stateCv.wait_for(lock, 20ms, [this] { return started.load() || !source.load(); });
            } else {
                std::this_thread::sleep_for(status.control ? 8ms : 20ms);
            }
        }
        rate.cancelPendingRetry();
        const auto tailNow = Clock::now();
        const int64_t tailDtUs =
            std::chrono::duration_cast<std::chrono::microseconds>(tailNow - lastPerfAt).count();
        emitHostWindow("cooldown", ++perfIndex, perf::nowUsSince(sessionOrigin), tailDtUs, prevCap, prevEnc,
                       prevTxAdmitted, prevTxRejected, prevTxAttempts, prevTxOk, prevTxBytes, prevWriteErr,
                       prevUnauthTx, prevVp8In, prevVp8Out, prevVp8Bytes, prevVp8KeyOut, prevVp8KeyBytes,
                       prevVp8Err, prevFb, prevAuthDrop, true);
    }

    void run() {
        const bool h264 = hm_status().codec == 264;
        runId = perf::newRunId();
        const uint64_t gen = captureGen.fetch_add(1) + 1;
        CaptureToken token{this, gen};
        sessionOrigin = Clock::now();
        started = false;
        startedAtUs = -1;
        startedAtNs = -1;
        firstEncLogged = false;
        lastFirstAdmittedEpoch = 0;
        lastFirstTxEpoch = 0;
        encFallbackCount = 0;
        hm_set_tx_observer(&Desktop::onTxWritten, this);
        avc.resetPerf();
        vp8EncIn = 0;
        vp8EncOut = 0;
        vp8EncBytes = 0;
        vp8KeyOut = 0;
        vp8KeyBytes = 0;
        vp8EncErr = 0;
        perf::emitEvent(runId, "host", "capture", gen, 0, "capture_start_requested", 0,
                        h264 ? "\"codec\":264" : "\"codec\":8");
        int rc = -104;
        try {
            rc = startCapture(h264, &token);
        } catch (...) {
            rc = -104;
        }
        if (rc) {
            error = rc;
            hm_end(CAPTURE_FAILED);
        } else {
            monitor(h264, gen);
        }
        perf::emitEvent(runId, "host", "capture", gen, 0, "stop_requested",
                        perf::nowUsSince(sessionOrigin));
        started = false;
        avcAccepting.store(false);
        avc.notifyStandbyOrStop();
        input.revoke();
        avc.cancelInputWait();
        if (auto* cap = source.exchange(nullptr)) {
            OH_AVScreenCapture_StopScreenCapture(cap);
            OH_AVScreenCapture_Release(cap);
        }
        gpu.close();
        waitAvcIdle();
        const display_surface::CaptureCounters finalCap = gpu.takePerfSnapshot(false);
        vp8.close();
        avc.setTaggedPacketCallback(nullptr, nullptr);
        avc.setPacketCallback(nullptr, nullptr);
        avc.close();
        hm_set_tx_observer(nullptr, nullptr);
        surfaceCaptureActive.store(false);
#if HMDESK_PERF_OBS
        {
            char extra[192];
            std::snprintf(extra, sizeof(extra),
                          "\"acquired\":%llu,\"released\":%llu,\"mapped\":%llu,\"unmapped\":%llu,"
                          "\"rc\":%d",
                          static_cast<unsigned long long>(finalCap.acquired),
                          static_cast<unsigned long long>(finalCap.released),
                          static_cast<unsigned long long>(finalCap.mapped),
                          static_cast<unsigned long long>(finalCap.unmapped), rc);
            perf::emitEvent(runId, "host", "capture", gen, 0, "stopped", perf::nowUsSince(sessionOrigin),
                            extra);
            perf::emitEvent(runId, "host", "session", gen, 0, "session_end", perf::nowUsSince(sessionOrigin),
                            extra);
        }
#else
        (void)finalCap;
#endif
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
