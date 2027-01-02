// SPDX-License-Identifier: AGPL-3.0-only
// Controller API. No screen-capture or system input injection calls in this adapter.
#include "ctrl.h"
#include "frame_snapshot.h"
#include "oh_h264_dec.h"
#include "surface_renderer.h"
#include "yuv_rgba.h"
#include <hilog/log.h>
#include "../shared/perf_obs.h"
#include "../shared/role_api.h"
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

std::atomic<bool> running{false};
// Keep reference decoding alive while hidden, but skip Surface presentation,
// copying buffer output, and expanding pixels into the snapshot pool.
std::atomic<bool> previewVisible{true};
std::atomic<bool> checkNextRefresh{false};
std::atomic<int> decoderPref{0};
// 0 = none, 1 = H.264 HW, 2 = H.264 SW, 3 = VP8 SW
std::atomic<int> decoderKind{0};
std::atomic<uint64_t> decodedFrames{0};
std::atomic<uint64_t> decOverwrittenFrames{0};
std::atomic<int> decError{0};
hm_ctrl::SnapshotStore snapshotStore;
std::thread decoderThread;

// Observation state (strictly separated metrics: decoded, skipped, published, uiSubmitted).
std::mutex perfStateLock;
std::string perfRunId;
std::atomic<uint64_t> perfGen{0};
Clock::time_point perfOrigin{};
std::atomic<bool> perfFirstSubLogged{false};
std::atomic<uint64_t> perfVp8In{0};
std::atomic<uint64_t> perfVp8Decoded{0};
std::atomic<uint64_t> perfVp8Err{0};
std::atomic<uint64_t> perfDecSkip{0};
std::atomic<uint64_t> perfPublished{0};
std::atomic<uint64_t> perfRgbaCopyBytes{0};
std::atomic<uint64_t> perfReplacedBeforeRead{0};
std::atomic<uint64_t> perfUiSubmitted{0};
std::atomic<uint64_t> perfSurfaceSubmitted{0};
std::atomic<uint64_t> perfSurfaceSkipped{0};
std::atomic<uint64_t> perfSubmitError{0};
std::atomic<int> renderPathPref{HMDESK_RENDER_PATH};
hm_ctrl::RenderPathState renderPathState(HMDESK_RENDER_PATH);
std::atomic<bool> activeLowLatency{false};
std::atomic<int> activeStreamW{0};
std::atomic<int> activeStreamH{0};
std::atomic<uint64_t> surfaceChangeSeq{0};
hm_ctrl::SurfaceRenderer surfaceRenderer;

void emitRenderPathEvent(const std::string& runId, uint64_t gen, Clock::time_point origin,
                         const char* stage) {
#if HMDESK_PERF_OBS
    const auto rp = renderPathState.snapshot();
    char extra[192];
    std::snprintf(extra, sizeof(extra),
                  "\"stage\":\"%s\",\"requested\":\"%s\",\"active\":\"%s\",\"fallback\":\"%s\","
                  "\"low_latency\":%d",
                  stage, hm_ctrl::renderPathName(rp.requested), hm_ctrl::renderPathName(rp.active),
                  hm_ctrl::renderFallbackReasonName(rp.fallback), activeLowLatency.load() ? 1 : 0);
    perf::emitEvent(runId, "controller", "ui", gen, 0, "render_path_state", perf::nowUsSince(origin), extra);
#else
    (void)runId;
    (void)gen;
    (void)origin;
    (void)stage;
#endif
}
perf::Hist perfSnapshotHist{};
perf::Hist perfSubmitGapHist{};
bool perfHasPrevSubmit = false;
Clock::time_point perfPrevSubmitAt{};

void renderH264Frame(OhH264Decoder::DecodedFrame& f, uint64_t expectedGen, bool& layoutLogged, bool isHw) {
    if (!previewVisible.load(std::memory_order_relaxed)) {
        perfDecSkip.fetch_add(1);
        return;
    }
    const CtrlStatus st = ctrl_status();
    const int peerW = st.width;
    const int peerH = st.height;
    const int w = (peerW >= 64 && f.w > peerW && f.w <= peerW + 64) ? peerW : f.w;
    const int h = (peerH >= 64 && f.h > peerH && f.h <= peerH + 64) ? peerH : f.h;
    const int stride = f.stride >= f.w ? f.stride : (f.stride >= w ? f.stride : w);
    const int sliceH = f.sliceH >= f.h ? f.sliceH : (f.sliceH >= h ? f.sliceH : h);
    if (w < 64 || h < 64 || w > 7680 || h > 4320 || stride < 2 * ((w + 1) / 2) ||
        (f.fmt != AV_PIXEL_FORMAT_YUVI420 && f.fmt != AV_PIXEL_FORMAT_NV12 && f.fmt != AV_PIXEL_FORMAT_NV21)) {
        decError = -602;
        return;
    }
    if (!layoutLogged) {
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl",
                     "h264_stream=1 hw=%{public}d w=%{public}d h=%{public}d raw_w=%{public}d "
                     "raw_h=%{public}d stride=%{public}d slice_h=%{public}d fmt=%{public}d",
                     isHw ? 1 : 0, w, h, f.w, f.h, stride, sliceH, f.fmt);
        layoutLogged = true;
    }
    // Keep up to 1080p at full resolution; downsample 4K 2x for preview responsiveness.
    const bool half = w >= 128 && h >= 128 && (w > 1920 || h > 1080);
    const int pw = half ? (w / 2) : w;
    const int ph = half ? (h / 2) : h;
    const size_t yOffset = static_cast<size_t>(stride) * sliceH;
    const int chromaH = (h + 1) / 2;

    auto slot = snapshotStore.acquireWritableSlot(w, h, pw, ph);
    if (!slot) {
        // All three slots are held by previous readers. Drop a presentation,
        // not a reference picture, and report backpressure as a skip.
        perfDecSkip.fetch_add(1);
        return;
    }
    if (f.fmt == AV_PIXEL_FORMAT_YUVI420) {
        const int us = stride / 2;
        const size_t uSize = static_cast<size_t>(us) * ((static_cast<size_t>(sliceH) + 1) / 2);
        const size_t needed = yOffset + uSize + static_cast<size_t>(us) * chromaH;
        if (f.data.size() < needed) {
            decError = -603;
            return;
        }
        const uint8_t* yP = f.data.data();
        const uint8_t* uP = yP + yOffset;
        const uint8_t* vP = uP + uSize;
        if (half) {
            yuv_rgba::i420ToRgbaHalf(yP, stride, uP, us, vP, us, w, h, slot->rgba.data());
        } else {
            yuv_rgba::i420ToRgba(yP, stride, uP, us, vP, us, w, h, slot->rgba.data());
        }
    } else {
        const size_t needed = yOffset + static_cast<size_t>(stride) * chromaH;
        if (f.data.size() < needed) {
            decError = -604;
            return;
        }
        const bool swapUv = (f.fmt == AV_PIXEL_FORMAT_NV21);
        const uint8_t* yP = f.data.data();
        const uint8_t* uvP = yP + yOffset;
        if (half) {
            yuv_rgba::nv12ToRgbaHalf(yP, stride, uvP, stride, w, h, slot->rgba.data(), swapUv);
        } else {
            yuv_rgba::nv12ToRgba(yP, stride, uvP, stride, w, h, slot->rgba.data(), swapUv);
        }
    }
    decError = 0;
    decoderKind = isHw ? 1 : 2;
    uint64_t replaced = 0;
    if (snapshotStore.publish(expectedGen, std::move(slot), replaced)) {
        perfPublished.fetch_add(1);
        if (replaced > 0)
            perfReplacedBeforeRead.fetch_add(replaced);
    }
}

void decodeLoop() {
    vpx_codec_ctx_t ctx{};
    vpx_codec_dec_cfg_t cfg{};
    cfg.threads = 4;
    const bool vpxOk = (vpx_codec_dec_init(&ctx, vpx_codec_vp8_dx(), &cfg, 0) == VPX_CODEC_OK);
    if (!vpxOk) {
        decError = -501;
    }

    OhH264Decoder h264Dec(previewVisible, perfDecSkip);
    bool h264Opened = false;
    bool h264PreferHw = (decoderPref.load() == 0);
    bool h264FallbackDone = !h264PreferHw;
    bool h264EosSent = false;
    bool h264LayoutLogged = false;
    int64_t h264PtsUs = 0;

    std::vector<uint8_t> packet(8 * 1024 * 1024);
    uint64_t h264ClosedDecoded = 0;
    uint64_t h264ClosedOverwritten = 0;
    uint64_t h264ClosedSurfaceRendered = 0;
    uint64_t h264ClosedSurfaceSkipped = 0;
    uint64_t h264ClosedSurfaceErrors = 0;
    bool h264SurfaceModeOpen = false;
    uint64_t h264ActiveSurfaceGen = 0;
    uint64_t failedSurfaceGen = 0;
    uint64_t seenSurfaceChange = surfaceChangeSeq.load();

    Clock::time_point lastPerfAt = Clock::now();
    Clock::time_point nextPerf = lastPerfAt + std::chrono::seconds(1);
#if HMDESK_PERF_OBS
    uint64_t perfIndex = 0;
    uint64_t prevRxIn = 0, prevRxBytes = 0, prevRxAcc = 0, prevDropExp = 0, prevWaitKey = 0;
    uint64_t prevRefWant = 0, prevRefQ = 0, prevRefRej = 0, prevRefW = 0;
    uint64_t prevDecIn = 0, prevDecoded = 0, prevDecErr = 0, prevDecOv = 0, prevDecSkip = 0;
    uint64_t prevPub = 0, prevCopyB = 0, prevRep = 0, prevSub = 0, prevSubErr = 0;
#endif
    const uint64_t myGen = perfGen.load();
    uint64_t mySnapGen = snapshotStore.currentGeneration();
    const std::string myRun = perfRunId;

    auto closeH264 = [&]() {
        if (h264Opened) {
            h264ClosedDecoded += h264Dec.decodedTotal();
            h264ClosedOverwritten += h264Dec.overwrittenTotal();
            h264ClosedSurfaceRendered += h264Dec.surfaceRenderedTotal();
            h264ClosedSurfaceSkipped += h264Dec.surfaceSkippedTotal();
            h264ClosedSurfaceErrors += h264Dec.surfaceErrorTotal();
            h264Dec.close();
        }
        h264Opened = false;
        h264LayoutLogged = false;
        h264EosSent = false;
        h264SurfaceModeOpen = false;
        h264ActiveSurfaceGen = 0;
        activeLowLatency.store(false);
    };

    auto syncCounters = [&]() {
        decodedFrames.store(perfVp8Decoded.load() + h264ClosedDecoded + h264Dec.decodedTotal());
        decOverwrittenFrames.store(h264ClosedOverwritten + h264Dec.overwrittenTotal());
        perfSurfaceSubmitted.store(h264ClosedSurfaceRendered + h264Dec.surfaceRenderedTotal());
        perfSurfaceSkipped.store(h264ClosedSurfaceSkipped + h264Dec.surfaceSkippedTotal());
        if (h264Opened) {
            activeStreamW.store(h264Dec.streamW());
            activeStreamH.store(h264Dec.streamH());
        }
    };

    auto emitCtrlWindow = [&](int64_t dtUs) {
#if HMDESK_PERF_OBS
        const int64_t tUs = perf::nowUsSince(perfOrigin);
        ++perfIndex;
        CtrlPerfSnapshotV1 rx{};
        rx.version = perf::kSnapshotVersion;
        rx.struct_size = sizeof(CtrlPerfSnapshotV1);
        if (ctrl_perf_snapshot(&rx, true)) {
            char nBuf[448];
            char gBuf[128];
            std::snprintf(
                nBuf, sizeof(nBuf),
                "\"rx_in\":%llu,\"rx_bytes\":%llu,\"rx_accepted\":%llu,\"drop_expired\":%llu,"
                "\"wait_key_drop\":%llu,\"refresh_wanted\":%llu,\"refresh_queued\":%llu,"
                "\"refresh_rejected\":%llu,\"refresh_written\":%llu",
                static_cast<unsigned long long>(rx.rx_in - prevRxIn),
                static_cast<unsigned long long>(rx.rx_bytes - prevRxBytes),
                static_cast<unsigned long long>(rx.rx_accepted - prevRxAcc),
                static_cast<unsigned long long>(rx.drop_expired - prevDropExp),
                static_cast<unsigned long long>(rx.wait_key_drop - prevWaitKey),
                static_cast<unsigned long long>(rx.refresh_wanted - prevRefWant),
                static_cast<unsigned long long>(rx.refresh_queued - prevRefQ),
                static_cast<unsigned long long>(rx.refresh_rejected - prevRefRej),
                static_cast<unsigned long long>(rx.refresh_written - prevRefW));
            std::snprintf(gBuf, sizeof(gBuf),
                          "\"queue_frames\":%u,\"queued_bytes\":%llu,\"oldest_us\":%llu",
                          rx.queue_frames, static_cast<unsigned long long>(rx.queued_bytes),
                          static_cast<unsigned long long>(rx.oldest_us));
            perf::Hist qHist{};
            for (size_t i = 0; i < perf::kTotalBuckets; ++i)
                qHist.buckets[i] = rx.rx_queue_hist[i];
            std::string hJson;
            bool comma = false;
            perf::appendHistField(hJson, comma, "rx_queue_us", qHist);
            perf::emitWindow(myRun, "controller", "rx", myGen, 0, "measure", perfIndex, tUs, dtUs, nBuf, gBuf,
                             hJson);
            prevRxIn = rx.rx_in;
            prevRxBytes = rx.rx_bytes;
            prevRxAcc = rx.rx_accepted;
            prevDropExp = rx.drop_expired;
            prevWaitKey = rx.wait_key_drop;
            prevRefWant = rx.refresh_wanted;
            prevRefQ = rx.refresh_queued;
            prevRefRej = rx.refresh_rejected;
            prevRefW = rx.refresh_written;
        }

        const auto hDec = h264Dec.takePerfSnapshot(true);
        const uint64_t decIn = hDec.dec_in + perfVp8In.load();
        const uint64_t decoded = hDec.decoded + perfVp8Decoded.load();
        const uint64_t decErr = hDec.dec_error + perfVp8Err.load();
        const uint64_t decSkip = perfDecSkip.load() + h264ClosedSurfaceSkipped + h264Dec.surfaceSkippedTotal();
        const uint64_t decOv = hDec.dec_out_overwrite;
        const uint64_t surfSub = h264ClosedSurfaceRendered + h264Dec.surfaceRenderedTotal();
        const uint64_t pub = perfPublished.load() + surfSub;
        const uint64_t copyB = perfRgbaCopyBytes.load();
        const uint64_t rep = perfReplacedBeforeRead.load();
        {
            char nBuf[384];
            std::snprintf(
                nBuf, sizeof(nBuf),
                "\"dec_in\":%llu,\"decoded\":%llu,\"dec_skip\":%llu,\"dec_error\":%llu,"
                "\"dec_out_overwrite\":%llu,\"published\":%llu,\"rgba_copy_bytes\":%llu,"
                "\"replaced_before_read\":%llu",
                static_cast<unsigned long long>(decIn - prevDecIn),
                static_cast<unsigned long long>(decoded - prevDecoded),
                static_cast<unsigned long long>(decSkip - prevDecSkip),
                static_cast<unsigned long long>(decErr - prevDecErr),
                static_cast<unsigned long long>(decOv - prevDecOv),
                static_cast<unsigned long long>(pub - prevPub),
                static_cast<unsigned long long>(copyB - prevCopyB),
                static_cast<unsigned long long>(rep - prevRep));
            std::string hJson;
            bool comma = false;
            perf::appendHistField(hJson, comma, "decode_us", hDec.decode_us);
            perf::emitWindow(myRun, "controller", "dec", myGen, 0, "measure", perfIndex, tUs, dtUs, nBuf, "",
                             hJson);
            prevDecIn = decIn;
            prevDecoded = decoded;
            prevDecSkip = decSkip;
            prevDecErr = decErr;
            prevDecOv = decOv;
            prevPub = pub;
            prevCopyB = copyB;
            prevRep = rep;
        }

        const uint64_t sub = perfUiSubmitted.load() + surfSub;
        const uint64_t subErr =
            perfSubmitError.load() + h264ClosedSurfaceErrors + h264Dec.surfaceErrorTotal();
        perf::Hist snapH{}, gapH{};
        {
            std::lock_guard<std::mutex> lock(perfStateLock);
            perfSnapshotHist.drainTo(snapH);
            perfSubmitGapHist.drainTo(gapH);
        }
        {
            const auto rp = renderPathState.snapshot();
            char nBuf[128];
            char gBuf[128];
            std::snprintf(nBuf, sizeof(nBuf), "\"ui_submitted\":%llu,\"submit_error\":%llu",
                          static_cast<unsigned long long>(sub - prevSub),
                          static_cast<unsigned long long>(subErr - prevSubErr));
            std::snprintf(gBuf, sizeof(gBuf), "\"req_path\":%d,\"active_path\":%d,\"fb_reason\":%d",
                          rp.requested, rp.active, static_cast<int>(rp.fallback));
            std::string hJson;
            bool comma = false;
            perf::appendHistField(hJson, comma, "snapshot_us", snapH);
            perf::appendHistField(hJson, comma, "submit_gap_us", gapH);
            perf::emitWindow(myRun, "controller", "ui", myGen, 0, "measure", perfIndex, tUs, dtUs, nBuf, gBuf,
                             hJson);
            prevSub = sub;
            prevSubErr = subErr;
        }
#else
        (void)dtUs;
        (void)h264ClosedSurfaceErrors;
#endif
    };

    auto lastPacket = Clock::now();
    while (running.load()) {
        const auto loopNow = Clock::now();
        if (loopNow >= nextPerf) {
            const int64_t dtUs =
                std::chrono::duration_cast<std::chrono::microseconds>(loopNow - lastPerfAt).count();
            emitCtrlWindow(dtUs);
            lastPerfAt = loopNow;
            nextPerf = loopNow + std::chrono::seconds(1);
        }
        const uint64_t curSurfChange = surfaceChangeSeq.load();
        if (curSurfChange != seenSurfaceChange) {
            seenSurfaceChange = curSurfChange;
            uint64_t nextGen = 0;
            auto nextWin = surfaceRenderer.acquireWindow(&nextGen);
            const bool wantSurf = (renderPathPref.load() == hm_ctrl::kRenderPathDecoderSurface) &&
                                  nextWin != nullptr && nextGen != failedSurfaceGen;
            if (h264Opened && (h264SurfaceModeOpen != wantSurf ||
                               (h264SurfaceModeOpen && h264ActiveSurfaceGen != nextGen))) {
                closeH264();
                renderPathState.deactivateToPixelMap();
                mySnapGen = snapshotStore.resetGeneration();
                ctrl_refresh();
            }
        }
        int32_t pktCodec = 0;
        int32_t pktKey = 0;
        const int n = ctrl_pop_video(packet.data(), packet.size(), &pktCodec, &pktKey);
        if (n > 0) {
            lastPacket = loopNow;
            const bool afterRefresh = checkNextRefresh.exchange(false);
            if (pktCodec == 8) {
                if (renderPathState.requested() == hm_ctrl::kRenderPathDecoderSurface) {
                    renderPathState.fallbackToPixelMap(hm_ctrl::RenderFallbackReason::Vp8Forced);
                }
                if (h264SurfaceModeOpen) {
                    closeH264();
                    mySnapGen = snapshotStore.resetGeneration();
                    emitRenderPathEvent(myRun, myGen, perfOrigin, "vp8_forced");
                }
                if (!vpxOk) {
                    decError = -501;
                } else if (vpx_codec_decode(&ctx, packet.data(), static_cast<unsigned int>(n), nullptr, 0) ==
                           VPX_CODEC_OK) {
                    perfVp8In.fetch_add(1);
                    vpx_codec_iter_t iter = nullptr;
                    while (vpx_image_t* img = vpx_codec_get_frame(&ctx, &iter)) {
                        const int w = static_cast<int>(img->d_w);
                        const int h = static_cast<int>(img->d_h);
                        if (w < 64 || h < 64 || w > 7680 || h > 4320 || img->fmt != VPX_IMG_FMT_I420) {
                            decError = -502;
                            perfVp8Err.fetch_add(1);
                            continue;
                        }
                        decodedFrames.fetch_add(1);
                        perfVp8Decoded.fetch_add(1);
                        decError = 0;
                        decoderKind = 3;
                        if (!previewVisible.load(std::memory_order_relaxed) || ctrl_pending_video() > 0) {
                            perfDecSkip.fetch_add(1);
                            continue;
                        }
                        const bool half = w >= 128 && h >= 128 && (w > 1920 || h > 1080);
                        const int pw = half ? (w / 2) : w;
                        const int ph = half ? (h / 2) : h;
                        auto slot = snapshotStore.acquireWritableSlot(w, h, pw, ph);
                        if (!slot) {
                            perfDecSkip.fetch_add(1);
                            continue;
                        }
                        if (half) {
                            yuv_rgba::i420ToRgbaHalf(img->planes[VPX_PLANE_Y], img->stride[VPX_PLANE_Y],
                                                     img->planes[VPX_PLANE_U], img->stride[VPX_PLANE_U],
                                                     img->planes[VPX_PLANE_V], img->stride[VPX_PLANE_V], w, h,
                                                     slot->rgba.data());
                        } else {
                            yuv_rgba::i420ToRgba(img->planes[VPX_PLANE_Y], img->stride[VPX_PLANE_Y],
                                                 img->planes[VPX_PLANE_U], img->stride[VPX_PLANE_U],
                                                 img->planes[VPX_PLANE_V], img->stride[VPX_PLANE_V], w, h,
                                                 slot->rgba.data());
                        }
                        uint64_t replaced = 0;
                        if (snapshotStore.publish(mySnapGen, std::move(slot), replaced)) {
                            perfPublished.fetch_add(1);
                            if (replaced > 0)
                                perfReplacedBeforeRead.fetch_add(replaced);
                        }
                    }
                } else {
                    decError = -503;
                    perfVp8Err.fetch_add(1);
                }
            } else if (pktCodec == 264) {
                const CtrlStatus st = ctrl_status();
                const int peerW = st.width > 0 ? st.width : 1280;
                const int peerH = st.height > 0 ? st.height : 720;
                uint64_t curSurfGen = 0;
                std::shared_ptr<hm_ctrl::SurfaceRenderer::WindowHandle> winHandle;
                if (renderPathPref.load() == hm_ctrl::kRenderPathDecoderSurface) {
                    winHandle = surfaceRenderer.acquireWindow(&curSurfGen);
                }
                const bool wantSurface =
                    (renderPathPref.load() == hm_ctrl::kRenderPathDecoderSurface) &&
                    winHandle != nullptr && curSurfGen != failedSurfaceGen;
                if (h264Opened &&
                    (h264Dec.configuredW() != peerW || h264Dec.configuredH() != peerH ||
                     h264SurfaceModeOpen != wantSurface ||
                     (h264SurfaceModeOpen && h264ActiveSurfaceGen != curSurfGen))) {
                    closeH264();
                    renderPathState.deactivateToPixelMap();
                    mySnapGen = snapshotStore.resetGeneration();
                    ctrl_refresh();
                }
                if (!h264Opened) {
                    if (wantSurface) {
                        mySnapGen = snapshotStore.resetGeneration();
                        h264Opened = h264Dec.openSurface(peerW, peerH, winHandle, curSurfGen,
                                                         &surfaceRenderer, h264PreferHw);
                        if (h264Opened) {
                            h264SurfaceModeOpen = true;
                            h264ActiveSurfaceGen = curSurfGen;
                            renderPathState.activateSurface();
                            activeLowLatency.store(h264Dec.isLowLatency());
                            activeStreamW.store(h264Dec.streamW());
                            activeStreamH.store(h264Dec.streamH());
                            emitRenderPathEvent(myRun, myGen, perfOrigin, "open_surface_ok");
                        } else {
                            failedSurfaceGen = curSurfGen;
                            renderPathState.fallbackToPixelMap(
                                hm_ctrl::RenderFallbackReason::DecoderOpenFailed);
                            perf::emitEvent(myRun, "controller", "dec", myGen, 0, "path_fallback",
                                            perf::nowUsSince(perfOrigin),
                                            "\"from\":\"surface\",\"to\":\"pixelmap\"");
                            emitRenderPathEvent(myRun, myGen, perfOrigin, "open_surface_fallback");
                            OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl",
                                         "h264_surface_fallback=1 err=%{public}d", h264Dec.lastError());
                            h264Opened = h264Dec.open(peerW, peerH, h264PreferHw);
                            h264SurfaceModeOpen = false;
                            h264ActiveSurfaceGen = 0;
                            activeLowLatency.store(h264Dec.isLowLatency());
                            mySnapGen = snapshotStore.resetGeneration();
                            ctrl_refresh();
                        }
                    } else {
                        h264Opened = h264Dec.open(peerW, peerH, h264PreferHw);
                        h264SurfaceModeOpen = false;
                        h264ActiveSurfaceGen = 0;
                        renderPathState.deactivateToPixelMap();
                        activeLowLatency.store(h264Dec.isLowLatency());
                        emitRenderPathEvent(myRun, myGen, perfOrigin, "open_pixelmap");
                    }
                    decoderKind = h264Opened ? (h264Dec.isHw() ? 1 : 2) : 0;
                    OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl",
                                 "h264_open=%{public}d surface=%{public}d hw=%{public}d "
                                 "low_lat=%{public}d ll_fb=%{public}d err=%{public}d w=%{public}d "
                                 "h=%{public}d",
                                 h264Opened ? 1 : 0, h264SurfaceModeOpen ? 1 : 0, h264Dec.isHw() ? 1 : 0,
                                 h264Dec.isLowLatency() ? 1 : 0, h264Dec.lowLatencyFallback() ? 1 : 0,
                                 h264Dec.lastError(), peerW, peerH);
                    if (!h264Opened) {
                        decError = -601;
                    }
                }
                if (h264Opened) {
                    if (!h264Dec.push(packet.data(), static_cast<size_t>(n), pktKey != 0, h264PtsUs,
                                      afterRefresh)) {
                        decError = h264Dec.lastError();
                    }
                    h264PtsUs += 16667;
                }
            }
        } else if (n < 0) {
            decError = -504;
        }

        bool renderedAny = false;
        if (h264Opened) {
            if (!h264SurfaceModeOpen) {
                OhH264Decoder::DecodedFrame f;
                const int waitMs = (n == 0 && previewVisible.load() && h264Dec.hasInFlight()) ? 2 : 0;
                if (h264Dec.pop(f, waitMs)) {
                    OhH264Decoder::DecodedFrame newer;
                    int skipped = 0;
                    while (h264Dec.pop(newer, 0)) {
                        f = std::move(newer);
                        ++skipped;
                    }
                    if (skipped > 0) {
                        perfDecSkip.fetch_add(static_cast<uint64_t>(skipped));
                    }
                    renderH264Frame(f, mySnapGen, h264LayoutLogged, h264Dec.isHw());
                    renderedAny = true;
                }
            } else if (h264Dec.needsSurfaceFallback()) {
                const bool renderErr = (h264Dec.surfaceErrorTotal() >= OhH264Decoder::kMaxSurfaceErrors);
                if (renderErr) {
                    failedSurfaceGen = h264ActiveSurfaceGen;
                }
                renderPathState.fallbackToPixelMap(
                    renderErr ? hm_ctrl::RenderFallbackReason::RuntimeError
                              : hm_ctrl::RenderFallbackReason::SurfaceDetached);
                perf::emitEvent(myRun, "controller", "dec", myGen, 0, "path_fallback",
                                perf::nowUsSince(perfOrigin),
                                renderErr ? "\"from\":\"surface_err\",\"to\":\"pixelmap\""
                                          : "\"from\":\"surface_detach\",\"to\":\"pixelmap\"");
                emitRenderPathEvent(myRun, myGen, perfOrigin, "runtime_fallback");
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl",
                             "h264_surface_runtime_fallback=1 err=%{public}d surf_errs=%{public}llu",
                             h264Dec.lastError(),
                             static_cast<unsigned long long>(h264Dec.surfaceErrorTotal()));
                closeH264();
                mySnapGen = snapshotStore.resetGeneration();
                ctrl_refresh();
            }
            if (h264Opened) {
                syncCounters();
            }
            const auto recovery = h264Dec.recoveryAction(renderPathPref.load() == hm_ctrl::kRenderPathDecoderSurface);
            if (recovery == hm_ctrl::StartupAction::RequestKey) {
                ctrl_refresh();
            }
            if (!h264FallbackDone && recovery == hm_ctrl::StartupAction::UseSoftware) {
                const int w = h264Dec.configuredW();
                const int h = h264Dec.configuredH();
                const bool wasSurface = h264SurfaceModeOpen;
                perf::emitEvent(myRun, "controller", "dec", myGen, 0, "path_fallback",
                                perf::nowUsSince(perfOrigin), "\"from\":\"hw_avc\",\"to\":\"sw_avc\"");
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl", "h264_sw_fallback=1 err=%{public}d",
                             h264Dec.lastError());
                closeH264();
                h264FallbackDone = true;
                h264PreferHw = false;
                uint64_t retryGen = 0;
                auto retryWin = wasSurface ? surfaceRenderer.acquireWindow(&retryGen) : nullptr;
                if (wasSurface && retryWin && retryGen != failedSurfaceGen) {
                    h264Opened =
                        h264Dec.openSurface(w, h, retryWin, retryGen, &surfaceRenderer, false);
                    if (h264Opened) {
                        h264SurfaceModeOpen = true;
                        h264ActiveSurfaceGen = retryGen;
                        renderPathState.activateSurface();
                        activeLowLatency.store(h264Dec.isLowLatency());
                    } else {
                        failedSurfaceGen = retryGen;
                        renderPathState.fallbackToPixelMap(
                            hm_ctrl::RenderFallbackReason::DecoderOpenFailed);
                        h264Opened = h264Dec.open(w, h, false);
                        activeLowLatency.store(h264Dec.isLowLatency());
                    }
                } else {
                    if (wasSurface) {
                        renderPathState.fallbackToPixelMap(hm_ctrl::RenderFallbackReason::SurfaceDetached);
                    }
                    h264Opened = h264Dec.open(w, h, false);
                    activeLowLatency.store(h264Dec.isLowLatency());
                }
                decoderKind = h264Opened ? 2 : 0;
                mySnapGen = snapshotStore.resetGeneration();
                if (!h264Opened) {
                    decError = -601;
                } else {
                    decError = 0;
                    ctrl_refresh();
                }
            }
            if (h264Opened && ctrl_status().phase >= 6 && ctrl_pending_video() == 0 && !h264EosSent) {
                h264Dec.pushEos();
                h264EosSent = true;
                const auto eosDeadline = Clock::now() + std::chrono::milliseconds(300);
                if (!h264SurfaceModeOpen) {
                    OhH264Decoder::DecodedFrame f;
                    while (!h264Dec.isEos() && Clock::now() < eosDeadline) {
                        if (h264Dec.pop(f, 20)) {
                            renderH264Frame(f, mySnapGen, h264LayoutLogged, h264Dec.isHw());
                        }
                    }
                    while (h264Dec.pop(f, 0)) {
                        renderH264Frame(f, mySnapGen, h264LayoutLogged, h264Dec.isHw());
                    }
                } else {
                    while (!h264Dec.isEos() && Clock::now() < eosDeadline) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                }
                syncCounters();
            }
        }
        if (n == 0 && !renderedAny) {
            const bool pending = h264Opened && !h264SurfaceModeOpen && h264Dec.hasInFlight();
            const auto quietMs = std::chrono::duration_cast<std::chrono::milliseconds>(loopNow - lastPacket).count();
            ctrl_wait_video(hm_ctrl::videoWaitMs(previewVisible.load(), pending, quietMs));
        }
    }

    const int64_t tailDt =
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - lastPerfAt).count();
    emitCtrlWindow(tailDt);
    perf::emitEvent(myRun, "controller", "session", myGen, 0, "session_end",
                    perf::nowUsSince(perfOrigin));

    closeH264();
    renderPathState.deactivateToPixelMap();
    activeLowLatency.store(false);
    if (vpxOk) {
        vpx_codec_destroy(&ctx);
    }
}

void resetStats() {
    previewVisible = true;
    checkNextRefresh = false;
    decoderKind = 0;
    decodedFrames = 0;
    decOverwrittenFrames = 0;
    decError = 0;
    snapshotStore.resetGeneration();
    perfVp8In = 0;
    perfVp8Decoded = 0;
    perfVp8Err = 0;
    perfDecSkip = 0;
    perfPublished = 0;
    perfRgbaCopyBytes = 0;
    perfReplacedBeforeRead = 0;
    perfUiSubmitted = 0;
    perfSurfaceSubmitted = 0;
    perfSurfaceSkipped = 0;
    perfSubmitError = 0;
    renderPathState.reset(renderPathPref.load());
    activeLowLatency = false;
    activeStreamW = 0;
    activeStreamH = 0;
    perfFirstSubLogged = false;
    {
        std::lock_guard<std::mutex> lock(perfStateLock);
        perfSnapshotHist.reset();
        perfSubmitGapHist.reset();
        perfHasPrevSubmit = false;
        perfPrevSubmitAt = {};
    }
}

void stopAll() {
    running = false;
    snapshotStore.resetGeneration();
    ctrl_disconnect();
    if (decoderThread.joinable()) {
        decoderThread.join();
    }
}

bool readString(napi_env env, napi_value val, std::string& out, size_t limit) {
    size_t len = 0;
    size_t written = 0;
    if (napi_get_value_string_utf8(env, val, nullptr, 0, &len) != napi_ok || len > limit) {
        return false;
    }
    out.resize(len);
    return napi_get_value_string_utf8(env, val, out.data(), len + 1, &written) == napi_ok && written == len &&
           out.find('\0') == std::string::npos;
}

napi_value num(napi_env env, double v) {
    napi_value out = nullptr;
    napi_create_double(env, v, &out);
    return out;
}

napi_value boolean(napi_env env, bool v) {
    napi_value out = nullptr;
    napi_get_boolean(env, v, &out);
    return out;
}

napi_value str(napi_env env, const char* data, size_t len) {
    napi_value out = nullptr;
    napi_create_string_utf8(env, data, len, &out);
    return out;
}

napi_value nil(napi_env env) {
    napi_value out = nullptr;
    napi_get_undefined(env, &out);
    return out;
}

napi_value ValidateServer(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value a[3]{};
    std::string hbbs, hbbr, key;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    if (argc != 3 || !readString(env, a[0], hbbs, 270) || !readString(env, a[1], hbbr, 270) ||
        !readString(env, a[2], key, 64)) {
        return num(env, 1);
    }
    return num(env, ctrl_validate_server(hbbs.c_str(), hbbr.c_str(), key.c_str()));
}

napi_value ValidateKey(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value a[1]{};
    std::string key;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    if (argc != 1 || !readString(env, a[0], key, 64)) {
        return num(env, 4);
    }
    return num(env, ctrl_validate_key(key.c_str()));
}

napi_value Connect(napi_env env, napi_callback_info info) {
    size_t argc = 10;
    napi_value a[10]{};
    int32_t method = 0;
    int32_t pref = 0;
    bool readOnly = false;
    bool clipEnabled = false;
    std::string address, relay, key, peerId, password, selector;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    if (argc != 10 || napi_get_value_int32(env, a[0], &method) != napi_ok ||
        !readString(env, a[1], address, 270) || !readString(env, a[2], relay, 270) ||
        !readString(env, a[3], key, 64) || !readString(env, a[4], peerId, 64) ||
        !readString(env, a[5], password, 128) || !readString(env, a[6], selector, 32) ||
        napi_get_value_int32(env, a[7], &pref) != napi_ok ||
        napi_get_value_bool(env, a[8], &readOnly) != napi_ok ||
        napi_get_value_bool(env, a[9], &clipEnabled) != napi_ok) {
        return num(env, 1);
    }
    stopAll();
    resetStats();
    perfRunId = perf::newRunId();
    perfGen.fetch_add(1);
    perfOrigin = Clock::now();
    decoderPref = pref;
    const int rc = ctrl_connect(method, address.c_str(), relay.c_str(), key.c_str(), peerId.c_str(),
                                password.c_str(), selector.c_str(), pref, readOnly, clipEnabled);
    if (rc != 0) {
        return num(env, rc);
    }
    const char* qAge = ctrl_queue_age_enabled() ? "\"queue_age\":1" : "\"queue_age\":0";
    perf::emitEvent(perfRunId, "controller", "session", perfGen.load(), 0, "connect_started", 0, qAge);
    emitRenderPathEvent(perfRunId, perfGen.load(), perfOrigin, "connect_started");
    running = true;
    decoderThread = std::thread(decodeLoop);
    return num(env, 0);
}

napi_value Disconnect(napi_env env, napi_callback_info) {
    perf::emitEvent(perfRunId, "controller", "session", perfGen.load(), 0, "stop_requested",
                    perf::nowUsSince(perfOrigin));
    stopAll();
    perf::emitEvent(perfRunId, "controller", "session", perfGen.load(), 0, "stopped",
                    perf::nowUsSince(perfOrigin));
    return nil(env);
}

napi_value Status(napi_env env, napi_callback_info) {
    const CtrlStatus s = ctrl_status();
    napi_value obj = nullptr;
    napi_create_object(env, &obj);
    auto put = [&](const char* name, double val) { napi_set_named_property(env, obj, name, num(env, val)); };
    const auto meta = snapshotStore.latestMeta();
    const int w = meta.width > 0 ? meta.width : s.width;
    const int h = meta.height > 0 ? meta.height : s.height;
    put("phase", s.phase);
    put("error", s.error);
    put("codec", s.codec);
    put("encrypted", s.encrypted);
    put("kxVersion", s.kx_version);
    put("relay", s.relay);
    put("width", w);
    put("height", h);
    put("originX", s.origin_x);
    put("originY", s.origin_y);
    put("rx", s.rx);
    put("dec", static_cast<double>(decodedFrames.load()));
    put("dropped", s.dropped);
    put("decError", decError.load());
    put("tx", s.tx);
    put("bytes", static_cast<double>(s.video_bytes));
    put("rttMs", s.rtt_ms);
    put("kbPerm", s.kb_perm);
    put("clipPerm", s.clip_perm);
    put("readOnly", s.read_only);
    put("clipboard", s.clipboard);
    put("text", s.text);
    put("decoder", decoderKind.load());
    put("frameSeq", static_cast<double>(meta.seq));
    put("previewW", meta.previewW);
    put("previewH", meta.previewH);
    put("generation", static_cast<double>(meta.generation));
    put("published", static_cast<double>(perfPublished.load() + perfSurfaceSubmitted.load()));
    put("decSkipped", static_cast<double>(perfDecSkip.load() + perfSurfaceSkipped.load()));
    put("decOverwritten", static_cast<double>(decOverwrittenFrames.load()));
    put("uiSubmitted", static_cast<double>(perfUiSubmitted.load() + perfSurfaceSubmitted.load()));
    const auto rp = renderPathState.snapshot();
    put("requestedRenderPath", rp.requested);
    put("renderPath", rp.active);
    put("renderFallback", static_cast<int>(rp.fallback));
    put("lowLatency", activeLowLatency.load() ? 1 : 0);
    put("streamW", activeStreamW.load() > 0 ? activeStreamW.load() : w);
    put("streamH", activeStreamH.load() > 0 ? activeStreamH.load() : h);
    return obj;
}

napi_value Text(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value a[1]{};
    int32_t field = -1;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    if (argc != 1 || napi_get_value_int32(env, a[0], &field) != napi_ok) {
        return str(env, "", 0);
    }
    std::array<uint8_t, 8192> buf{};
    const size_t n = ctrl_text(field, buf.data(), buf.size());
    return str(env, reinterpret_cast<const char*>(buf.data()), n);
}

napi_value copySnapshotToBuffer(napi_env env, const hm_ctrl::FrameSnapshot& snap, napi_value reuseArg,
                                 bool hasReuse) {
    size_t expected = 0;
    if (!hm_ctrl::calcRgbaBytes(snap.previewW, snap.previewH, expected) || snap.rgba.size() != expected) {
        return nil(env);
    }
    if (hasReuse) {
        bool isBuf = false;
        if (napi_is_arraybuffer(env, reuseArg, &isBuf) == napi_ok && isBuf) {
            void* reuseData = nullptr;
            size_t reuseLen = 0;
            if (napi_get_arraybuffer_info(env, reuseArg, &reuseData, &reuseLen) == napi_ok &&
                reuseData && reuseLen == expected) {
                std::memcpy(reuseData, snap.rgba.data(), expected);
                perfRgbaCopyBytes.fetch_add(expected);
                return reuseArg;
            }
        }
    }
    void* data = nullptr;
    napi_value buf = nullptr;
    if (napi_create_arraybuffer(env, expected, &data, &buf) != napi_ok || !data) {
        return nil(env);
    }
    std::memcpy(data, snap.rgba.data(), expected);
    perfRgbaCopyBytes.fetch_add(expected);
    return buf;
}

napi_value ReadFrame(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    const auto snapStart = Clock::now();
    // O(1) lock inside readLatestAny; memcpy and N-API allocations run completely outside lock.
    const auto snap = snapshotStore.readLatestAny();
    if (!snap)
        return nil(env);
    napi_value buf = copySnapshotToBuffer(env, *snap, args[0], argc >= 1);
#if HMDESK_PERF_OBS
    const int64_t sUs =
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - snapStart).count();
    std::lock_guard<std::mutex> pl(perfStateLock);
    perfSnapshotHist.record(sUs);
#else
    (void)snapStart;
#endif
    return buf;
}

napi_value ReadFrameSnapshot(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    double afterGenD = 0, afterSeqD = 0;
    if (argc < 2 || napi_get_value_double(env, args[0], &afterGenD) != napi_ok ||
        napi_get_value_double(env, args[1], &afterSeqD) != napi_ok || afterGenD < 0 || afterSeqD < 0) {
        return nil(env);
    }
    const auto snapStart = Clock::now();
    const uint64_t afterGen = static_cast<uint64_t>(afterGenD);
    const uint64_t afterSeq = static_cast<uint64_t>(afterSeqD);
    // Immutable shared_ptr retrieved under O(1) lock; copy + N-API object creation run lock-free.
    const auto snap = snapshotStore.readLatest(afterGen, afterSeq);
    if (!snap)
        return nil(env);
    napi_value rgba = copySnapshotToBuffer(env, *snap, args[2], argc >= 3);
    napi_valuetype rgbaType = napi_undefined;
    if (napi_typeof(env, rgba, &rgbaType) != napi_ok || rgbaType == napi_undefined)
        return nil(env);

    napi_value obj = nullptr;
    if (napi_create_object(env, &obj) != napi_ok || !obj)
        return nil(env);
    napi_set_named_property(env, obj, "generation", num(env, static_cast<double>(snap->generation)));
    napi_set_named_property(env, obj, "seq", num(env, static_cast<double>(snap->seq)));
    napi_set_named_property(env, obj, "width", num(env, snap->width));
    napi_set_named_property(env, obj, "height", num(env, snap->height));
    napi_set_named_property(env, obj, "previewW", num(env, snap->previewW));
    napi_set_named_property(env, obj, "previewH", num(env, snap->previewH));
    napi_set_named_property(env, obj, "rgba", rgba);
#if HMDESK_PERF_OBS
    const int64_t sUs =
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - snapStart).count();
    std::lock_guard<std::mutex> pl(perfStateLock);
    perfSnapshotHist.record(sUs);
#else
    (void)snapStart;
#endif
    return obj;
}

napi_value SetPreviewVisible(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value arg = nullptr;
    bool visible = false;
    if (napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr) == napi_ok && argc == 1 &&
        napi_get_value_bool(env, arg, &visible) == napi_ok) {
        const bool wasVisible = previewVisible.exchange(visible);
        if (!visible) {
            checkNextRefresh = false;
        } else if (!wasVisible && running.load()) {
            // A still desktop may never send another frame on its own.
            checkNextRefresh = true;
            ctrl_refresh();
        }
    }
    return nil(env);
}

napi_value ReportUiSubmit(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    bool ok = false;
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc == 1 && napi_get_value_bool(env, args[0], &ok) == napi_ok) {
        if (ok) {
            perfUiSubmitted.fetch_add(1);
            const auto now = Clock::now();
            if (!perfFirstSubLogged.exchange(true)) {
                perf::emitEvent(perfRunId, "controller", "ui", perfGen.load(), 0, "first_submitted",
                                perf::nowUsSince(perfOrigin));
            }
#if HMDESK_PERF_OBS
            std::lock_guard<std::mutex> pl(perfStateLock);
            if (perfHasPrevSubmit) {
                const int64_t gapUs =
                    std::chrono::duration_cast<std::chrono::microseconds>(now - perfPrevSubmitAt).count();
                perfSubmitGapHist.record(gapUs);
            }
            perfPrevSubmitAt = now;
            perfHasPrevSubmit = true;
#else
            (void)now;
#endif
        } else {
            perfSubmitError.fetch_add(1);
        }
    }
    return nil(env);
}

napi_value SetRenderSurface(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value a[3]{};
    std::string idStr;
    int32_t w = 0, h = 0;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    uint64_t surfaceId = 0;
    if (argc != 3 || !readString(env, a[0], idStr, 32) || !hm_ctrl::parseSurfaceId(idStr.c_str(), surfaceId) ||
        napi_get_value_int32(env, a[1], &w) != napi_ok || napi_get_value_int32(env, a[2], &h) != napi_ok) {
        surfaceRenderer.detach(0);
        renderPathState.fallbackToPixelMap(hm_ctrl::RenderFallbackReason::AttachFailed);
        activeLowLatency.store(false);
        surfaceChangeSeq.fetch_add(1);
        if (running.load()) {
            ctrl_refresh();
        }
        return boolean(env, false);
    }
    uint64_t gen = 0;
    bool replaced = false;
    const bool ok = surfaceRenderer.attach(surfaceId, w, h, &gen, &replaced);
    if (!ok) {
        renderPathState.fallbackToPixelMap(hm_ctrl::RenderFallbackReason::AttachFailed);
        activeLowLatency.store(false);
        surfaceChangeSeq.fetch_add(1);
        if (running.load()) {
            ctrl_refresh();
        }
        return boolean(env, false);
    }
    if (replaced) {
        surfaceChangeSeq.fetch_add(1);
    }
    return boolean(env, true);
}

napi_value ClearRenderSurface(napi_env env, napi_callback_info) {
    surfaceRenderer.detach(0);
    renderPathState.deactivateToPixelMap();
    activeLowLatency.store(false);
    surfaceChangeSeq.fetch_add(1);
    if (running.load()) {
        ctrl_refresh();
    }
    return nil(env);
}

napi_value SetRenderPath(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value a[1]{};
    int32_t path = 0;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    if (argc != 1 || napi_get_value_int32(env, a[0], &path) != napi_ok ||
        (path != hm_ctrl::kRenderPathPixelMap && path != hm_ctrl::kRenderPathDecoderSurface)) {
        return boolean(env, false);
    }
    renderPathPref.store(path);
    renderPathState.setRequested(path);
    if (path == hm_ctrl::kRenderPathPixelMap) {
        activeLowLatency.store(false);
    }
    surfaceChangeSeq.fetch_add(1);
    if (running.load()) {
        ctrl_refresh();
    }
    return boolean(env, true);
}

napi_value Refresh(napi_env env, napi_callback_info) {
    if (running.load() && previewVisible.load())
        checkNextRefresh = true;
    ctrl_refresh();
    return nil(env);
}

napi_value SetOptions(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value a[2]{};
    bool readOnly = false;
    bool clipEnabled = false;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    const bool ok = argc == 2 && napi_get_value_bool(env, a[0], &readOnly) == napi_ok &&
                    napi_get_value_bool(env, a[1], &clipEnabled) == napi_ok &&
                    ctrl_set_options(readOnly, clipEnabled);
    return boolean(env, ok);
}

napi_value SendClipboard(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value a[1]{};
    std::string text;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    const bool ok = argc == 1 && readString(env, a[0], text, 8192) && !text.empty() &&
                    ctrl_send_clipboard(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    return boolean(env, ok);
}

napi_value SendMouse(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value a[5]{};
    int32_t evtType = 0, buttons = 0, x = 0, y = 0;
    uint32_t modMask = 0;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    const bool ok = argc == 5 && napi_get_value_int32(env, a[0], &evtType) == napi_ok &&
                    napi_get_value_int32(env, a[1], &buttons) == napi_ok &&
                    napi_get_value_int32(env, a[2], &x) == napi_ok &&
                    napi_get_value_int32(env, a[3], &y) == napi_ok &&
                    napi_get_value_uint32(env, a[4], &modMask) == napi_ok &&
                    ctrl_send_mouse(evtType, buttons, x, y, modMask);
    return boolean(env, ok);
}

napi_value SendKeyChr(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value a[3]{};
    uint32_t chr = 0, modMask = 0;
    bool down = false;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    const bool ok = argc == 3 && napi_get_value_uint32(env, a[0], &chr) == napi_ok &&
                    napi_get_value_bool(env, a[1], &down) == napi_ok &&
                    napi_get_value_uint32(env, a[2], &modMask) == napi_ok &&
                    ctrl_send_key_chr(chr, down, modMask);
    return boolean(env, ok);
}

napi_value SendKeyControl(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value a[3]{};
    int32_t ck = 0;
    uint32_t modMask = 0;
    bool down = false;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    const bool ok = argc == 3 && napi_get_value_int32(env, a[0], &ck) == napi_ok &&
                    napi_get_value_bool(env, a[1], &down) == napi_ok &&
                    napi_get_value_uint32(env, a[2], &modMask) == napi_ok &&
                    ctrl_send_key_control(ck, down, modMask);
    return boolean(env, ok);
}

napi_value SendText(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value a[1]{};
    std::string text;
    napi_get_cb_info(env, info, &argc, a, nullptr, nullptr);
    const bool ok = argc == 1 && readString(env, a[0], text, 4096) && !text.empty() &&
                    ctrl_send_text(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    return boolean(env, ok);
}

} // namespace

bool hm::bindController(napi_env env, napi_value exports) {
    napi_property_descriptor methods[] = {
        {"validateServer", nullptr, ValidateServer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"validateKey", nullptr, ValidateKey, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"connect", nullptr, Connect, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"disconnect", nullptr, Disconnect, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"status", nullptr, Status, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"text", nullptr, Text, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"readFrame", nullptr, ReadFrame, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"readFrameSnapshot", nullptr, ReadFrameSnapshot, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setPreviewVisible", nullptr, SetPreviewVisible, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"reportUiSubmit", nullptr, ReportUiSubmit, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setRenderSurface", nullptr, SetRenderSurface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"clearRenderSurface", nullptr, ClearRenderSurface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setRenderPath", nullptr, SetRenderPath, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"refresh", nullptr, Refresh, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setOptions", nullptr, SetOptions, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendClipboard", nullptr, SendClipboard, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendMouse", nullptr, SendMouse, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendKeyChr", nullptr, SendKeyChr, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendKeyControl", nullptr, SendKeyControl, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendText", nullptr, SendText, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    if (napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods) != napi_ok)
        return false;
    return napi_add_env_cleanup_hook(
               env, [](void*) { stopAll(); }, &running) == napi_ok;
}
