// SPDX-License-Identifier: AGPL-3.0-only
// Dynamic OH_AVCodec H.264 NV12 buffer-mode encoder wrapper (dlopen only; zero static DT_NEEDED).
// Prefers Intel VA-API hardware encoder (OMX.kaihong.video_encoder.avc) and falls back
// to software AVC encoder (OH.Media.Codec.Encoder.Video.AVC).
// Avoids KaihongOS Surface RGBA->YUV encoder R/B channel swap by converting GL_RGBA -> NV12 first.
#pragma once
#include "../shared/perf_obs.h"
#include "bitrate_ctrl.h"
#include "capture_path.h"
#include "enc_watchdog.h"
#include "pixels.h"
#include <dlfcn.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videoencoder.h>
#include <multimedia/player_framework/native_avformat.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

class OhH264Encoder {
  public:
    using PacketCallback = void (*)(const uint8_t* data, size_t len, int64_t ptsUs, bool key, void* ud);
    using TaggedPacketCallback = void (*)(const uint8_t* data, size_t len, int64_t ptsUs, bool key,
                                          uint64_t captureGen, uint32_t sendEpoch, void* ud);

    struct EncPerf {
        uint64_t enc_in = 0;
        uint64_t enc_error = 0;
        uint64_t enc_fallback = 0;
        uint64_t busy_drop = 0;
        uint64_t enc_out = 0;
        uint64_t enc_bytes = 0;
        uint64_t key_out = 0;
        uint64_t key_bytes = 0;
        uint64_t stale_output = 0;
        perf::Hist slot_wait_us{};
        perf::Hist convert_us{};
        perf::Hist enc_delay_us{};
    };

    void resetPerf() {
        std::lock_guard<std::mutex> lock(perfMtx_);
        perf_ = {};
#if HMDESK_PERF_OBS
        for (auto& slot : ptsRing_)
            slot = {};
        ptsRingPos_ = 0;
#endif
    }

    EncPerf takePerfSnapshot(bool resetHist) {
        std::lock_guard<std::mutex> lock(perfMtx_);
        EncPerf out = perf_;
        if (resetHist) {
            perf_.slot_wait_us.reset();
            perf_.convert_us.reset();
            perf_.enc_delay_us.reset();
        }
        return out;
    }

    ~OhH264Encoder() { close(); }

    void setPacketCallback(PacketCallback cb, void* ud) {
        std::lock_guard<std::mutex> lock(cbMtx_);
        pktCb_ = cb;
        taggedCb_ = nullptr;
        pktUd_ = ud;
    }

    void setTaggedPacketCallback(TaggedPacketCallback cb, void* ud) {
        std::lock_guard<std::mutex> lock(cbMtx_);
        taggedCb_ = cb;
        pktCb_ = nullptr;
        pktUd_ = ud;
    }

    void setSessionTag(uint64_t captureGen, uint32_t sendEpoch) {
        sessionCaptureGen_.store(captureGen);
        sessionSendEpoch_.store(sendEpoch);
        if (!opened_)
            surfaceBarrier_.reset(captureGen, sendEpoch);
    }

    // Advances the session tag and clears parameter-set cache and in-flight input
    // provenance so late pre-barrier callbacks cannot be misattributed to newEpoch.
    // Never advances sessionCaptureGen_/sessionSendEpoch_ until flush+start succeed.
    // On Surface flush failure, latches surfaceBarrier_ into Failed (halting all
    // delivery until the caller stops or rebuilds the encoder cleanly).
    bool flushAndAdvanceEpoch(uint64_t captureGen, uint32_t newEpoch) {
        const bool isSurface = surfaceMode_.load();
        if (isSurface)
            surfaceBarrier_.beginFlush();
        {
            std::lock_guard<std::mutex> lock(outMtx_);
            csd_.clear();
            csdEpoch_ = 0;
        }
        tagTracker_.clear();
        const uint64_t curEncGen = encGen_.load();
        if (curEncGen != 0)
            pendingKeyGen_.store(curEncGen);
        if (isSurface) {
            if (!opened_ || !codec_ || !venc_.flush || !venc_.start) {
                lastError_ = -734;
                surfaceBarrier_.markFailed();
                return false;
            }
            OH_AVErrCode rc = venc_.flush(codec_);
            if (rc != AV_ERR_OK) {
                lastError_ = rc;
                surfaceBarrier_.markFailed();
                return false;
            }
            rc = venc_.start(codec_);
            if (rc != AV_ERR_OK) {
                lastError_ = rc;
                surfaceBarrier_.markFailed();
                return false;
            }
            sessionCaptureGen_.store(captureGen);
            sessionSendEpoch_.store(newEpoch);
            surfaceBarrier_.completeFlush(captureGen, newEpoch);
            requestKeyframe();
            return true;
        }
        if (!opened_ || !codec_ || !venc_.flush || !venc_.start) {
            lastError_ = -734;
            return false;
        }
        OH_AVErrCode rc = venc_.flush(codec_);
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(inMtx_);
            inputs_.clear();
        }
        rc = venc_.start(codec_);
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            return false;
        }
        sessionCaptureGen_.store(captureGen);
        sessionSendEpoch_.store(newEpoch);
        requestKeyframe();
        return true;
    }

    bool isSurfaceBarrierFailed() const { return surfaceBarrier_.isFailed(); }

    void failSurfaceBarrier() { surfaceBarrier_.markFailed(); }

    uint64_t unmatchedTagCount() const { return tagTracker_.unmatchedCount(); }

    bool isHw() const { return hwActive_; }
    bool isSurfaceMode() const { return surfaceMode_.load(); }
    int lastError() const { return lastError_.load(); }
    int fatalError() const { return fatalError_.load(); }

    hm::ColorFormatMeta colorFormatMeta() const {
        std::lock_guard<std::mutex> lock(metaMtx_);
        return meta_;
    }

    void notifySurfaceCaptureStarted() {
        if (surfaceMode_.load())
            surfaceWatchdog_.onCaptureStarted(steadyNowMs());
    }

    void notifySurfaceDemand() {
        if (surfaceMode_.load())
            surfaceWatchdog_.onDemand(steadyNowMs());
    }

    hm::SurfaceStall surfaceStallReason(bool isStandby, bool isStopping) const {
        if (!opened_ || closing_.load() || !surfaceMode_.load())
            return hm::SurfaceStall::None;
        return surfaceWatchdog_.checkStall(steadyNowMs(), isStandby, isStopping);
    }

    const hm::SurfaceProgressWatchdog& surfaceProgress() const { return surfaceWatchdog_; }

    void markForceKeyNext() {
        const uint64_t gen = encGen_.load();
        if (gen != 0)
            pendingKeyGen_.store(gen);
        if (surfaceMode_.load())
            requestKeyframe();
    }

    void notifyStandbyOrStop() {
        watchdog_.onStandbyOrStop();
        surfaceWatchdog_.onStandbyOrStop();
    }

    StallReason stallReason(bool isStandby, bool isStopping) const {
        if (!opened_ || closing_.load())
            return StallReason::None;
        if (surfaceMode_.load()) {
            const auto s = surfaceWatchdog_.checkStall(steadyNowMs(), isStandby, isStopping);
            if (s == hm::SurfaceStall::StartupNoOutput)
                return StallReason::StartupStall;
            if (s == hm::SurfaceStall::RuntimeNoOutput)
                return StallReason::RuntimeStall;
            return StallReason::None;
        }
        return watchdog_.checkStall(steadyNowMs(), isStandby, isStopping);
    }

    bool hasFatalOrStall(bool isStandby = false, bool isStopping = false) const {
        if (!opened_ || closing_.load())
            return false;
        return fatalError_.load() != 0 || stallReason(isStandby, isStopping) != StallReason::None;
    }

    bool openSurface(int w, int h, bool preferHw, OHNativeWindow*& outWindow,
                     hm::CaptureFallbackReason* outFailReason = nullptr) {
        close();
        outWindow = nullptr;
        if (outFailReason)
            *outFailReason = hm::CaptureFallbackReason::None;
        if (w < 64 || h < 64 || w > 4096 || h > 4096) {
            lastError_ = -710;
            if (outFailReason)
                *outFailReason = hm::CaptureFallbackReason::EncoderOpenFailed;
            return false;
        }
        if (!loadSymbols()) {
            lastError_ = -711;
            if (outFailReason)
                *outFailReason = hm::CaptureFallbackReason::SymbolMissing;
            return false;
        }
        if (!venc_.getSurface || !win_.destroyNativeWindow) {
            lastError_ = -730;
            if (outFailReason)
                *outFailReason = hm::CaptureFallbackReason::SymbolMissing;
            return false;
        }
        width_ = w;
        height_ = h;
        if (preferHw) {
            hm::CaptureFallbackReason hwFail = hm::CaptureFallbackReason::None;
            if (tryOpenSurfaceByName("OMX.kaihong.video_encoder.avc", w, h, true, outWindow, hwFail))
                return true;
            close();
        }
        hm::CaptureFallbackReason swFail = hm::CaptureFallbackReason::None;
        if (tryOpenSurfaceByName("OH.Media.Codec.Encoder.Video.AVC", w, h, false, outWindow, swFail))
            return true;
        close();
        if (outFailReason)
            *outFailReason = swFail == hm::CaptureFallbackReason::None
                                 ? hm::CaptureFallbackReason::EncoderOpenFailed
                                 : swFail;
        if (lastError_ == 0)
            lastError_ = -731;
        return false;
    }

    bool setDynamicBitrate(int64_t bps, int32_t* outRc = nullptr) {
        if (outRc)
            *outRc = -1;
        if (!opened_ || !codec_ || !venc_.setParam || !keys_.bitrate || !core_.fmtSetLong || bps <= 0)
            return false;
        OH_AVFormat* fmt = core_.fmtCreate();
        if (!fmt)
            return false;
        core_.fmtSetLong(fmt, keys_.bitrate, bps);
        const OH_AVErrCode rc = venc_.setParam(codec_, fmt);
        core_.fmtDestroy(fmt);
        if (outRc)
            *outRc = rc;
        if (rc == AV_ERR_OK) {
            std::lock_guard<std::mutex> lock(metaMtx_);
            meta_.configuredBitrateBps = bps;
            return true;
        }
        return false;
    }

    void notifyEndOfStream() {
        if (opened_ && codec_ && surfaceMode_.load() && venc_.notifyEos)
            (void)venc_.notifyEos(codec_);
    }

    bool open(int w, int h, bool preferHw = true) {
        close();
        if (w < 64 || h < 64 || w > 4096 || h > 4096) {
            lastError_ = -710;
            return false;
        }
        if (!loadSymbols()) {
            lastError_ = -711;
            return false;
        }
        width_ = w;
        height_ = h;
        if (preferHw) {
            if (tryOpenByName("OMX.kaihong.video_encoder.avc", w, h, true))
                return true;
            close();
        }
        if (tryOpenByName("OH.Media.Codec.Encoder.Video.AVC", w, h, false))
            return true;
        close();
        if (lastError_ == 0)
            lastError_ = -712;
        return false;
    }

    EncodeResult encodeRgba(const uint8_t* rgba, int w, int h, size_t srcStrideBytes, bool bgra,
                            int64_t ptsUs, bool forceKey, uint64_t inputCaptureGen = 0,
                            uint32_t inputSendEpoch = 0) {
        if (!opened_ || closing_.load() || surfaceMode_.load())
            return EncodeResult::Closing;
        if (fatalError_.load() != 0)
            return EncodeResult::Fatal;
        if (!rgba || w != width_ || h != height_ || srcStrideBytes < static_cast<size_t>(w) * 4 ||
            srcStrideBytes > 65536) {
            fatalError_ = -710;
            lastError_ = -710;
            return EncodeResult::Fatal;
        }
        const uint64_t curGen = encGen_.load();
        if (forceKey)
            pendingKeyGen_.store(curGen);
        watchdog_.onInputAttempt(steadyNowMs());

        const bool priorityKey = (pushedCount_.load() == 0) || (pendingKeyGen_.load() == curGen);
        const int waitMs = priorityKey ? HMDESK_ENC_KEY_WAIT_MS : HMDESK_ENC_WAIT_MS;

        InputItem item{};
#if HMDESK_PERF_OBS
        const auto waitStart = std::chrono::steady_clock::now();
#endif
        {
            std::unique_lock<std::mutex> lock(inMtx_);
            if (!inCv_.wait_for(lock, std::chrono::milliseconds(waitMs), [this]() {
                    return closing_.load() || fatalError_.load() != 0 || !inputs_.empty();
                })) {
#if HMDESK_PERF_OBS
                const int64_t waitUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                           std::chrono::steady_clock::now() - waitStart)
                                           .count();
                std::lock_guard<std::mutex> pl(perfMtx_);
                perf_.slot_wait_us.record(waitUs);
                ++perf_.busy_drop;
#endif
                // Transient backpressure only: do NOT set fatalError_/lastError_,
                // do NOT clear pendingKeyGen_, and do NOT trigger fallback.
                return EncodeResult::Busy;
            }
            if (closing_.load())
                return EncodeResult::Closing;
            if (fatalError_.load() != 0)
                return EncodeResult::Fatal;
            if (inputs_.empty())
                return EncodeResult::Busy;
            item = inputs_.front();
            inputs_.pop_front();
            if (ptsUs <= lastInputPtsUs_)
                ptsUs = lastInputPtsUs_ + 1;
            lastInputPtsUs_ = ptsUs;
        }
        const uint64_t tagGen = inputCaptureGen != 0 ? inputCaptureGen : sessionCaptureGen_.load();
        const uint32_t tagEpoch = inputSendEpoch != 0 ? inputSendEpoch : sessionSendEpoch_.load();
#if HMDESK_PERF_OBS
        {
            const int64_t waitUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                       std::chrono::steady_clock::now() - waitStart)
                                       .count();
            std::lock_guard<std::mutex> pl(perfMtx_);
            perf_.slot_wait_us.record(waitUs);
        }
#endif
        // Issue forced keyframe parameter ONLY after acquiring an input slot.
        const bool wantKey = (pendingKeyGen_.load() == curGen);
        if (wantKey)
            requestKeyframe();

        uint8_t* addr = core_.bufGetAddr(item.buffer);
        const int32_t cap = core_.bufGetCap(item.buffer);
        const int64_t needed64 = static_cast<int64_t>(inStride_) * inSliceH_ * 3 / 2;
        const int32_t needed = static_cast<int32_t>(needed64);
        if (!addr || needed64 <= 0 || needed64 > INT32_MAX || cap < needed) {
            fatalError_ = -721;
            lastError_ = -721;
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.enc_error;
            }
#endif
            OH_AVCodecBufferAttr attr{};
            attr.pts = ptsUs;
            attr.size = 0;
            attr.offset = 0;
            attr.flags = 0;
            core_.bufSetAttr(item.buffer, &attr);
            (void)venc_.pushIn(codec_, item.index);
            return EncodeResult::Fatal;
        }
#if HMDESK_PERF_OBS
        const auto convStart = std::chrono::steady_clock::now();
#endif
        const bool converted = nv12Pool_.convert(rgba, w, h, srcStrideBytes, bgra, addr, inStride_,
                                                 inSliceH_, static_cast<size_t>(cap));
#if HMDESK_PERF_OBS
        const auto convEnd = std::chrono::steady_clock::now();
#endif
        if (!converted) {
            fatalError_ = -721;
            lastError_ = -721;
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.enc_error;
            }
#endif
            OH_AVCodecBufferAttr emptyAttr{};
            emptyAttr.pts = ptsUs;
            emptyAttr.size = 0;
            emptyAttr.offset = 0;
            emptyAttr.flags = 0;
            core_.bufSetAttr(item.buffer, &emptyAttr);
            (void)venc_.pushIn(codec_, item.index);
            return EncodeResult::Fatal;
        }
        OH_AVCodecBufferAttr attr{};
        attr.pts = ptsUs;
        attr.size = needed;
        attr.offset = 0;
        attr.flags = wantKey ? AVCODEC_BUFFER_FLAGS_SYNC_FRAME : 0;
        const OH_AVErrCode attrRc = core_.bufSetAttr(item.buffer, &attr);
        if (attrRc != AV_ERR_OK) {
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.enc_error;
            }
#endif
            fatalError_ = attrRc;
            lastError_ = attrRc;
            (void)venc_.pushIn(codec_, item.index);
            return EncodeResult::Fatal;
        }
        tagTracker_.recordInput(ptsUs, tagGen, tagEpoch);
        const OH_AVErrCode rc = venc_.pushIn(codec_, item.index);
        if (rc != AV_ERR_OK) {
            tagTracker_.cancelInput(ptsUs);
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.enc_error;
            }
#endif
            fatalError_ = rc;
            lastError_ = rc;
            return EncodeResult::Fatal;
        }
#if HMDESK_PERF_OBS
        {
            const int64_t convUs =
                std::chrono::duration_cast<std::chrono::microseconds>(convEnd - convStart).count();
            std::lock_guard<std::mutex> pl(perfMtx_);
            perf_.convert_us.record(convUs);
            ++perf_.enc_in;
            ptsRing_[ptsRingPos_ & 31] = {ptsUs, convEnd, true};
            ++ptsRingPos_;
        }
#endif
        const int64_t pushedMs = steadyNowMs();
        watchdog_.onInputPushed(pushedMs);
        if (!firstPushSet_.exchange(true))
            firstPushMs_.store(pushedMs);
        pushedCount_.fetch_add(1);
        return EncodeResult::Queued;
    }

    bool needsSwFallback(bool isStandby = false, bool isStopping = false) const {
        if (!opened_ || !hwActive_)
            return false;
        return hasFatalOrStall(isStandby, isStopping);
    }

    void requestKeyframe() {
        if (!opened_ || !codec_ || !venc_.setParam || !keys_.reqIFrame)
            return;
        OH_AVFormat* fmt = core_.fmtCreate();
        if (!fmt)
            return;
        core_.fmtSetInt(fmt, keys_.reqIFrame, 1);
        venc_.setParam(codec_, fmt);
        core_.fmtDestroy(fmt);
    }

    void cancelInputWait() {
        closing_ = true;
        inCv_.notify_all();
    }

    void close() {
        closing_ = true;
        watchdog_.onStandbyOrStop();
        surfaceWatchdog_.onStandbyOrStop();
        inCv_.notify_all();
        if (codec_) {
            if (opened_ && surfaceMode_.load() && venc_.notifyEos)
                (void)venc_.notifyEos(codec_);
            if (opened_ && venc_.stop)
                venc_.stop(codec_);
        }
        // Strict teardown order: capture stopped/released -> EGL torn down ->
        // encoder window destroyed -> encoder destroyed.
        if (inputWindow_) {
            if (win_.destroyNativeWindow)
                win_.destroyNativeWindow(inputWindow_);
            inputWindow_ = nullptr;
        }
        if (codec_) {
            if (venc_.destroy)
                venc_.destroy(codec_);
            codec_ = nullptr;
        }
        opened_ = false;
        hwActive_ = false;
        surfaceMode_.store(false);
        {
            std::lock_guard<std::mutex> lock(inMtx_);
            inputs_.clear();
            lastInputPtsUs_ = 0;
        }
        {
            std::lock_guard<std::mutex> lock(outMtx_);
            csd_.clear();
            csdEpoch_ = 0;
        }
        tagTracker_.clear();
        surfaceBarrier_.markFailed();
    }

  private:
    struct CoreApi {
        OH_AVFormat* (*fmtCreate)() = nullptr;
        void (*fmtDestroy)(OH_AVFormat*) = nullptr;
        bool (*fmtSetInt)(OH_AVFormat*, const char*, int32_t) = nullptr;
        bool (*fmtSetLong)(OH_AVFormat*, const char*, int64_t) = nullptr;
        bool (*fmtSetDouble)(OH_AVFormat*, const char*, double) = nullptr;
        bool (*fmtGetInt)(OH_AVFormat*, const char*, int32_t*) = nullptr;
        bool (*fmtGetLong)(OH_AVFormat*, const char*, int64_t*) = nullptr;
        bool (*fmtGetDouble)(OH_AVFormat*, const char*, double*) = nullptr;
        uint8_t* (*bufGetAddr)(OH_AVBuffer*) = nullptr;
        int32_t (*bufGetCap)(OH_AVBuffer*) = nullptr;
        OH_AVErrCode (*bufGetAttr)(OH_AVBuffer*, OH_AVCodecBufferAttr*) = nullptr;
        OH_AVErrCode (*bufSetAttr)(OH_AVBuffer*, const OH_AVCodecBufferAttr*) = nullptr;
    };

    struct Keys {
        const char* width = nullptr;
        const char* height = nullptr;
        const char* stride = nullptr;
        const char* sliceH = nullptr;
        const char* pixFmt = nullptr;
        const char* bitrate = nullptr;
        const char* fps = nullptr;
        const char* iInterval = nullptr;
        const char* reqIFrame = nullptr;
        const char* bitrateMode = nullptr;
        const char* enableBFrame = nullptr;
        const char* rangeFlag = nullptr;
        const char* colorPrimaries = nullptr;
        const char* transferChars = nullptr;
        const char* matrixCoeff = nullptr;
    };

    struct WinApi {
        void (*destroyNativeWindow)(OHNativeWindow*) = nullptr;
    };

    struct VencApi {
        OH_AVCodec* (*createByName)(const char*) = nullptr;
        OH_AVErrCode (*destroy)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*regCb)(OH_AVCodec*, OH_AVCodecCallback, void*) = nullptr;
        OH_AVErrCode (*configure)(OH_AVCodec*, OH_AVFormat*) = nullptr;
        OH_AVErrCode (*prepare)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*start)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*stop)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*flush)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*setParam)(OH_AVCodec*, OH_AVFormat*) = nullptr;
        OH_AVFormat* (*getInDesc)(OH_AVCodec*) = nullptr;
        OH_AVFormat* (*getOutDesc)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*getSurface)(OH_AVCodec*, OHNativeWindow**) = nullptr;
        OH_AVErrCode (*notifyEos)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*pushIn)(OH_AVCodec*, uint32_t) = nullptr;
        OH_AVErrCode (*freeOut)(OH_AVCodec*, uint32_t) = nullptr;
    };

    struct InputItem {
        uint32_t index = 0;
        OH_AVBuffer* buffer = nullptr;
    };

    template <typename T> static bool sym(void* lib, const char* name, T& out) {
        out = reinterpret_cast<T>(dlsym(lib, name));
        return out != nullptr;
    }

    static const char* keySym(void* lib, const char* name, const char* fallback) {
        auto* p = reinterpret_cast<const char* const*>(dlsym(lib, name));
        return (p && *p) ? *p : fallback;
    }

    static bool hasNalType(const uint8_t* data, size_t len, uint8_t target) {
        size_t i = 0;
        while (i + 3 < len) {
            size_t sc = 0;
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
                sc = 3;
            else if (i + 4 < len && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1)
                sc = 4;
            if (sc > 0) {
                const size_t p = i + sc;
                if (p < len && (data[p] & 0x1F) == target)
                    return true;
                i = p;
                continue;
            }
            ++i;
        }
        return false;
    }

    bool loadSymbols() {
        if (symbolsLoaded_)
            return true;
        void* hCore = dlopen("libnative_media_core.so", RTLD_NOW);
        void* hCb = dlopen("libnative_media_codecbase.so", RTLD_NOW);
        void* hVenc = dlopen("libnative_media_venc.so", RTLD_NOW);
        if (!hCore || !hCb || !hVenc)
            return false;

        keys_.width = keySym(hCb, "OH_MD_KEY_WIDTH", "width");
        keys_.height = keySym(hCb, "OH_MD_KEY_HEIGHT", "height");
        keys_.stride = keySym(hCb, "OH_MD_KEY_VIDEO_STRIDE", "stride");
        keys_.sliceH = keySym(hCb, "OH_MD_KEY_VIDEO_SLICE_HEIGHT", "slice_height");
        keys_.pixFmt = keySym(hCb, "OH_MD_KEY_PIXEL_FORMAT", "pixel_format");
        keys_.bitrate = keySym(hCb, "OH_MD_KEY_BITRATE", "bitrate");
        keys_.fps = keySym(hCb, "OH_MD_KEY_FRAME_RATE", "frame_rate");
        keys_.iInterval = keySym(hCb, "OH_MD_KEY_I_FRAME_INTERVAL", "i_frame_interval");
        keys_.reqIFrame = keySym(hCb, "OH_MD_KEY_REQUEST_I_FRAME", "request_i_frame");
        keys_.bitrateMode = keySym(hCb, "OH_MD_KEY_VIDEO_ENCODE_BITRATE_MODE", "video_encode_bitrate_mode");
        keys_.enableBFrame =
            keySym(hCb, "OH_MD_KEY_VIDEO_ENCODER_ENABLE_B_FRAME", "video_encoder_enable_b_frame");
        keys_.rangeFlag = keySym(hCb, "OH_MD_KEY_RANGE_FLAG", "range_flag");
        keys_.colorPrimaries = keySym(hCb, "OH_MD_KEY_COLOR_PRIMARIES", "color_primaries");
        keys_.transferChars =
            keySym(hCb, "OH_MD_KEY_TRANSFER_CHARACTERISTICS", "transfer_characteristics");
        keys_.matrixCoeff = keySym(hCb, "OH_MD_KEY_MATRIX_COEFFICIENTS", "matrix_coefficients");

        bool ok = true;
        ok = sym(hCore, "OH_AVFormat_Create", core_.fmtCreate) && ok;
        ok = sym(hCore, "OH_AVFormat_Destroy", core_.fmtDestroy) && ok;
        ok = sym(hCore, "OH_AVFormat_SetIntValue", core_.fmtSetInt) && ok;
        sym(hCore, "OH_AVFormat_SetLongValue", core_.fmtSetLong);
        sym(hCore, "OH_AVFormat_SetDoubleValue", core_.fmtSetDouble);
        ok = sym(hCore, "OH_AVFormat_GetIntValue", core_.fmtGetInt) && ok;
        sym(hCore, "OH_AVFormat_GetLongValue", core_.fmtGetLong);
        sym(hCore, "OH_AVFormat_GetDoubleValue", core_.fmtGetDouble);
        ok = sym(hCore, "OH_AVBuffer_GetAddr", core_.bufGetAddr) && ok;
        ok = sym(hCore, "OH_AVBuffer_GetCapacity", core_.bufGetCap) && ok;
        ok = sym(hCore, "OH_AVBuffer_GetBufferAttr", core_.bufGetAttr) && ok;
        ok = sym(hCore, "OH_AVBuffer_SetBufferAttr", core_.bufSetAttr) && ok;

        ok = sym(hVenc, "OH_VideoEncoder_CreateByName", venc_.createByName) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_Destroy", venc_.destroy) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_RegisterCallback", venc_.regCb) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_Configure", venc_.configure) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_Prepare", venc_.prepare) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_Start", venc_.start) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_Stop", venc_.stop) && ok;
        sym(hVenc, "OH_VideoEncoder_Flush", venc_.flush);
        sym(hVenc, "OH_VideoEncoder_SetParameter", venc_.setParam);
        sym(hVenc, "OH_VideoEncoder_GetInputDescription", venc_.getInDesc);
        sym(hVenc, "OH_VideoEncoder_GetOutputDescription", venc_.getOutDesc);
        sym(hVenc, "OH_VideoEncoder_GetSurface", venc_.getSurface);
        sym(hVenc, "OH_VideoEncoder_NotifyEndOfStream", venc_.notifyEos);
        ok = sym(hVenc, "OH_VideoEncoder_PushInputBuffer", venc_.pushIn) && ok;
        ok = sym(hVenc, "OH_VideoEncoder_FreeOutputBuffer", venc_.freeOut) && ok;

        // Optional window destructor for Surface encoder modes.
        if (void* hWin = dlopen("libnative_window.so", RTLD_NOW))
            sym(hWin, "OH_NativeWindow_DestroyNativeWindow", win_.destroyNativeWindow);

        symbolsLoaded_ = ok;
        return ok;
    }

    static int64_t steadyNowMs() {
        const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
        return ms > 0 ? ms : 1;
    }

    void refreshColorMeta(const char* pixFmtLabel, int64_t bitrate, int32_t gopMs, int32_t bitrateMode,
                          int32_t bFrameEnabled) {
        hm::ColorFormatMeta m{};
        m.pixFmt = pixFmtLabel;
        m.configuredBitrateBps = bitrate;
        m.configuredGopMs = gopMs;
        m.bitrateMode = bitrateMode;
        m.bFrameEnabled = bFrameEnabled;
        if (codec_ && venc_.getOutDesc) {
            if (OH_AVFormat* outDesc = venc_.getOutDesc(codec_)) {
                int32_t v = 0;
                if (keys_.rangeFlag && core_.fmtGetInt(outDesc, keys_.rangeFlag, &v)) {
                    m.range = v ? "full" : "limited";
                    m.colorKnown = true;
                }
                if (keys_.matrixCoeff && core_.fmtGetInt(outDesc, keys_.matrixCoeff, &v)) {
                    if (v == MATRIX_COEFFICIENT_BT709)
                        m.matrix = "bt709";
                    else if (v == MATRIX_COEFFICIENT_BT601_525 || v == MATRIX_COEFFICIENT_BT601_625)
                        m.matrix = "bt601";
                    m.colorKnown = true;
                }
                if (keys_.colorPrimaries && core_.fmtGetInt(outDesc, keys_.colorPrimaries, &v)) {
                    if (v == COLOR_PRIMARY_BT709)
                        m.primaries = "bt709";
                    else if (v == COLOR_PRIMARY_BT601_525 || v == COLOR_PRIMARY_BT601_625)
                        m.primaries = "bt601";
                    m.colorKnown = true;
                }
                if (keys_.transferChars && core_.fmtGetInt(outDesc, keys_.transferChars, &v)) {
                    if (v == TRANSFER_CHARACTERISTIC_BT709)
                        m.transfer = "bt709";
                    else if (v == TRANSFER_CHARACTERISTIC_BT601)
                        m.transfer = "bt601";
                    m.colorKnown = true;
                }
                core_.fmtDestroy(outDesc);
            }
        }
        std::lock_guard<std::mutex> lock(metaMtx_);
        meta_ = m;
    }

    bool tryOpenSurfaceByName(const char* name, int w, int h, bool isHw, OHNativeWindow*& outWindow,
                              hm::CaptureFallbackReason& failReason) {
        failReason = hm::CaptureFallbackReason::EncoderOpenFailed;
        codec_ = venc_.createByName(name);
        if (!codec_) {
            lastError_ = -712;
            return false;
        }
        inStride_ = w;
        inSliceH_ = h;
        surfaceMode_.store(true);
        closing_ = false;
        fatalError_ = 0;
        lastError_ = 0;
        pushedCount_ = 0;
        encodedCount_ = 0;
        firstPushSet_ = false;
        firstPushMs_ = 0;
        encGen_.fetch_add(1);
        pendingKeyGen_.store(0);
        watchdog_.reset(HMDESK_ENC_STALL_MS);
        surfaceWatchdog_.reset();
        {
            std::lock_guard<std::mutex> lock(inMtx_);
            inputs_.clear();
            lastInputPtsUs_ = 0;
        }
        {
            std::lock_guard<std::mutex> lock(outMtx_);
            csd_.clear();
            csdEpoch_ = 0;
        }
        tagTracker_.clear();
        surfaceBarrier_.reset(sessionCaptureGen_.load(), sessionSendEpoch_.load());
        OH_AVCodecCallback cb{&OhH264Encoder::onError, &OhH264Encoder::onStreamChanged,
                              &OhH264Encoder::onNeedInput, &OhH264Encoder::onNewOutput};
        int rc = venc_.regCb(codec_, cb, this);
        const bool registered = rc == AV_ERR_OK;
        OH_AVFormat* fmt = core_.fmtCreate();
        if (!fmt) {
            lastError_ = -713;
            return false;
        }
        const int64_t bitrate = HMDESK_ENC_BITRATE_BPS;
        const int32_t gopMs = HMDESK_ENC_GOP_MS;
        auto fillBaseFmt = [&](OH_AVFormat* f) {
            core_.fmtSetInt(f, keys_.width, w);
            core_.fmtSetInt(f, keys_.height, h);
            core_.fmtSetInt(f, keys_.pixFmt, AV_PIXEL_FORMAT_SURFACE_FORMAT);
            if (core_.fmtSetLong)
                core_.fmtSetLong(f, keys_.bitrate, bitrate);
            if (core_.fmtSetDouble)
                core_.fmtSetDouble(f, keys_.fps, 60.0);
            core_.fmtSetInt(f, keys_.iInterval, gopMs);
        };
        int32_t acceptedBitrateMode = -1;
        int32_t acceptedBFrame = -1;
        fillBaseFmt(fmt);
        if (keys_.bitrateMode) {
            core_.fmtSetInt(fmt, keys_.bitrateMode, BITRATE_MODE_VBR);
            acceptedBitrateMode = BITRATE_MODE_VBR;
        }
        if (keys_.enableBFrame) {
            core_.fmtSetInt(fmt, keys_.enableBFrame, 0);
            acceptedBFrame = 0;
        }
        // NOTE: Never set VIDEO_LOW_LATENCY / OH_MD_KEY_VIDEO_ENABLE_LOW_LATENCY on encoder (decoder-only).
        if (rc == AV_ERR_OK)
            rc = venc_.configure(codec_, fmt);
        core_.fmtDestroy(fmt);
        if (rc != AV_ERR_OK && registered) {
            OH_AVFormat* fmtRetry = core_.fmtCreate();
            if (fmtRetry) {
                fillBaseFmt(fmtRetry);
                acceptedBitrateMode = -1;
                acceptedBFrame = -1;
                rc = venc_.configure(codec_, fmtRetry);
                core_.fmtDestroy(fmtRetry);
            }
        }
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            failReason = hm::CaptureFallbackReason::EncoderOpenFailed;
            return false;
        }
        // API 23 order: RegisterCallback -> Configure -> GetSurface -> Prepare -> Start.
        OHNativeWindow* win = nullptr;
        rc = venc_.getSurface(codec_, &win);
        if (rc != AV_ERR_OK || !win) {
            lastError_ = rc != AV_ERR_OK ? rc : -732;
            failReason = hm::CaptureFallbackReason::SurfaceAcquireFailed;
            return false;
        }
        inputWindow_ = win;
        rc = venc_.prepare(codec_);
        if (rc == AV_ERR_OK)
            rc = venc_.start(codec_);
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            failReason = hm::CaptureFallbackReason::EncoderOpenFailed;
            return false;
        }
        opened_ = true;
        hwActive_ = isHw;
        lastError_ = 0;
        outWindow = inputWindow_;
        failReason = hm::CaptureFallbackReason::None;
        refreshColorMeta("surface", bitrate, gopMs, acceptedBitrateMode, acceptedBFrame);
        return true;
    }

    bool tryOpenByName(const char* name, int w, int h, bool isHw) {
        codec_ = venc_.createByName(name);
        if (!codec_) {
            lastError_ = -712;
            return false;
        }
        inStride_ = w;
        inSliceH_ = h;
        surfaceMode_.store(false);
        closing_ = false;
        fatalError_ = 0;
        lastError_ = 0;
        pushedCount_ = 0;
        encodedCount_ = 0;
        firstPushSet_ = false;
        firstPushMs_ = 0;
        encGen_.fetch_add(1);
        pendingKeyGen_.store(0);
        watchdog_.reset(HMDESK_ENC_STALL_MS);
        {
            std::lock_guard<std::mutex> lock(inMtx_);
            inputs_.clear();
            lastInputPtsUs_ = 0;
        }
        {
            std::lock_guard<std::mutex> lock(outMtx_);
            csd_.clear();
            csdEpoch_ = 0;
        }
        tagTracker_.clear();
        surfaceBarrier_.reset(sessionCaptureGen_.load(), sessionSendEpoch_.load());
        OH_AVCodecCallback cb{&OhH264Encoder::onError, &OhH264Encoder::onStreamChanged,
                              &OhH264Encoder::onNeedInput, &OhH264Encoder::onNewOutput};
        int rc = venc_.regCb(codec_, cb, this);
        const bool registered = rc == AV_ERR_OK;
        OH_AVFormat* fmt = core_.fmtCreate();
        if (!fmt) {
            lastError_ = -713;
            return false;
        }
#if HMDESK_ADAPT_BITRATE
        const int64_t bitrate = HMDESK_ENC_BITRATE_BPS;
#else
        const int64_t bitrate =
            (static_cast<int64_t>(w) * h >= 1920LL * 1080) ? HMDESK_ENC_BITRATE_BPS : 3000000LL;
#endif
        const int32_t gopMs = HMDESK_ENC_GOP_MS;
        auto fillBaseFmt = [&](OH_AVFormat* f) {
            core_.fmtSetInt(f, keys_.width, w);
            core_.fmtSetInt(f, keys_.height, h);
            core_.fmtSetInt(f, keys_.pixFmt, AV_PIXEL_FORMAT_NV12);
            if (core_.fmtSetLong)
                core_.fmtSetLong(f, keys_.bitrate, bitrate);
            if (core_.fmtSetDouble)
                core_.fmtSetDouble(f, keys_.fps, 60.0);
            core_.fmtSetInt(f, keys_.iInterval, gopMs);
        };
        int32_t acceptedBitrateMode = -1;
        int32_t acceptedBFrame = -1;
        fillBaseFmt(fmt);
        if (keys_.bitrateMode) {
            core_.fmtSetInt(fmt, keys_.bitrateMode, BITRATE_MODE_VBR);
            acceptedBitrateMode = BITRATE_MODE_VBR;
        }
        if (keys_.enableBFrame) {
            core_.fmtSetInt(fmt, keys_.enableBFrame, 0);
            acceptedBFrame = 0;
        }
        if (rc == AV_ERR_OK)
            rc = venc_.configure(codec_, fmt);
        core_.fmtDestroy(fmt);
        if (rc != AV_ERR_OK && registered) {
            // Retry once without optional VBR / B-frame keys if codec rejects them.
            OH_AVFormat* fmtRetry = core_.fmtCreate();
            if (fmtRetry) {
                fillBaseFmt(fmtRetry);
                acceptedBitrateMode = -1;
                acceptedBFrame = -1;
                rc = venc_.configure(codec_, fmtRetry);
                core_.fmtDestroy(fmtRetry);
            }
        }
        if (rc == AV_ERR_OK)
            rc = venc_.prepare(codec_);
        if (rc == AV_ERR_OK && venc_.getInDesc) {
            OH_AVFormat* inDesc = venc_.getInDesc(codec_);
            if (inDesc) {
                int32_t v = 0;
                if (core_.fmtGetInt(inDesc, keys_.stride, &v) && v >= w)
                    inStride_ = v;
                if (core_.fmtGetInt(inDesc, keys_.sliceH, &v) && v >= h)
                    inSliceH_ = v;
                core_.fmtDestroy(inDesc);
            }
        }
        if (rc == AV_ERR_OK)
            rc = venc_.start(codec_);
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            return false;
        }
        opened_ = true;
        hwActive_ = isHw;
        lastError_ = 0;
        refreshColorMeta("nv12", bitrate, gopMs, acceptedBitrateMode, acceptedBFrame);
        return true;
    }

    static void onError(OH_AVCodec*, int32_t code, void* ud) {
        auto* self = static_cast<OhH264Encoder*>(ud);
#if HMDESK_PERF_OBS
        {
            std::lock_guard<std::mutex> pl(self->perfMtx_);
            ++self->perf_.enc_error;
        }
#endif
        self->fatalError_.store(code);
        self->lastError_.store(code);
        self->inCv_.notify_all();
    }

    static void onStreamChanged(OH_AVCodec*, OH_AVFormat*, void*) {}

    static void onNeedInput(OH_AVCodec*, uint32_t index, OH_AVBuffer* buffer, void* ud) {
        auto* self = static_cast<OhH264Encoder*>(ud);
        if (self->surfaceMode_.load())
            return;
        if (buffer && !self->closing_.load()) {
            std::lock_guard<std::mutex> lock(self->inMtx_);
            self->inputs_.push_back({index, buffer});
        }
        self->inCv_.notify_all();
    }

    // OH_AVBuffer remains owned by the encoder until freeOut. Only merge data if
    // the hardware provided SPS/PPS in a separate buffer from the key frame.
    void packet(const uint8_t* data, size_t len, const OH_AVCodecBufferAttr& attr) {
        const bool config = (attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA) != 0;
        const bool idr = hasNalType(data, len, 5);
        const bool key = idr || (attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME) != 0;
        uint64_t outGen = 0;
        uint32_t outEpoch = 0;
        std::vector<uint8_t> merged;
        {
            std::lock_guard<std::mutex> lock(outMtx_);
            if (config && !idr) {
                uint32_t csdEp = sessionSendEpoch_.load();
                if (surfaceMode_.load() && !surfaceBarrier_.acceptsCsd(csdEp)) {
#if HMDESK_PERF_OBS
                    std::lock_guard<std::mutex> pl(perfMtx_);
                    ++perf_.stale_output;
#endif
                    return;
                }
                // Some encoders emit SPS and PPS as two consecutive codec buffers.
                if (hasNalType(data, len, 7) || !hasNalType(data, len, 8))
                    csd_.clear();
                if (csd_.size() + len > 65536) {
                    lastError_ = -715;
                    return;
                }
                csd_.insert(csd_.end(), data, data + len);
                csdEpoch_ = csdEp;
                return;
            }
            if (surfaceMode_.load()) {
                const bool hasFullKey =
                    key && ((hasNalType(data, len, 7) && hasNalType(data, len, 8) && idr) ||
                            (!csd_.empty() && csdEpoch_ == surfaceBarrier_.activeSendEpoch() && idr));
                if (!surfaceBarrier_.evaluateOutput(hasFullKey, outGen, outEpoch)) {
#if HMDESK_PERF_OBS
                    std::lock_guard<std::mutex> pl(perfMtx_);
                    ++perf_.stale_output;
#endif
                    return;
                }
            } else if (!tagTracker_.consumeOutput(attr.pts, outGen, outEpoch)) {
                // Cannot prove which (captureGen, sendEpoch) produced this output (e.g., late
                // pre-flush buffer). Deterministically drop instead of tagging with live epoch.
#if HMDESK_PERF_OBS
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.stale_output;
#endif
                return;
            }
            if (key && !csd_.empty() && csdEpoch_ == outEpoch && !hasNalType(data, len, 7)) {
                if (csd_.size() + len > 8 * 1024 * 1024) {
                    lastError_ = -716;
                    return;
                }
                merged.reserve(csd_.size() + len);
                merged.insert(merged.end(), csd_.begin(), csd_.end());
                merged.insert(merged.end(), data, data + len);
                data = merged.data();
                len = merged.size();
            }
            encodedCount_.fetch_add(1);
        }
#if HMDESK_PERF_OBS
        {
            const auto outNow = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> pl(perfMtx_);
            ++perf_.enc_out;
            perf_.enc_bytes += len;
            if (key) {
                ++perf_.key_out;
                perf_.key_bytes += len;
            }
            for (auto& slot : ptsRing_) {
                if (slot.valid && slot.ptsUs == attr.pts) {
                    const int64_t delayUs =
                        std::chrono::duration_cast<std::chrono::microseconds>(outNow - slot.t).count();
                    perf_.enc_delay_us.record(delayUs);
                    slot.valid = false;
                    break;
                }
            }
        }
#endif
        std::lock_guard<std::mutex> cbLock(cbMtx_);
        if ((pktCb_ || taggedCb_) && !closing_.load()) {
            const int64_t nowMs = steadyNowMs();
            if (surfaceMode_.load())
                surfaceWatchdog_.onValidOutput(nowMs, key);
            else
                watchdog_.onOutputProgress(nowMs);
            if (key) {
                uint64_t expectedGen = encGen_.load();
                pendingKeyGen_.compare_exchange_strong(expectedGen, 0);
            }
            if (taggedCb_) {
                taggedCb_(data, len, attr.pts, key, outGen, outEpoch, pktUd_);
            } else {
                pktCb_(data, len, attr.pts, key, pktUd_);
            }
        } else {
#if HMDESK_PERF_OBS
            std::lock_guard<std::mutex> pl(perfMtx_);
            ++perf_.stale_output;
#endif
        }
    }

    static void onNewOutput(OH_AVCodec* codec, uint32_t index, OH_AVBuffer* buffer, void* ud) {
        auto* self = static_cast<OhH264Encoder*>(ud);
        OH_AVCodecBufferAttr attr{};
        if (buffer && !self->closing_.load() && self->core_.bufGetAttr(buffer, &attr) == AV_ERR_OK &&
            attr.size > 0) {
            const uint8_t* addr = self->core_.bufGetAddr(buffer);
            const int32_t cap = self->core_.bufGetCap(buffer);
            if (addr && attr.offset >= 0 && attr.offset <= cap && attr.size <= cap - attr.offset &&
                attr.size <= 8 * 1024 * 1024) {
                try {
                    self->packet(addr + attr.offset, static_cast<size_t>(attr.size), attr);
                } catch (...) {
                    self->lastError_ = -717;
                }
            } else {
                self->lastError_ = -718;
            }
        }
        self->venc_.freeOut(codec, index);
    }

    bool symbolsLoaded_ = false;
    CoreApi core_{};
    Keys keys_{};
    WinApi win_{};
    VencApi venc_{};
    OH_AVCodec* codec_ = nullptr;
    OHNativeWindow* inputWindow_ = nullptr;
    bool opened_ = false;
    bool hwActive_ = false;
    std::atomic<bool> surfaceMode_{false};
    int width_ = 0;
    int height_ = 0;
    int inStride_ = 0;
    int inSliceH_ = 0;
    std::atomic<bool> closing_{false};
    std::atomic<int> lastError_{0};
    std::atomic<int> fatalError_{0};
    std::atomic<uint64_t> encGen_{0};
    std::atomic<uint64_t> pendingKeyGen_{0};
    std::atomic<uint64_t> sessionCaptureGen_{0};
    std::atomic<uint32_t> sessionSendEpoch_{1};
    std::atomic<int> pushedCount_{0};
    std::atomic<int> encodedCount_{0};
    std::atomic<bool> firstPushSet_{false};
    std::atomic<int64_t> firstPushMs_{0};
    EncWatchdog watchdog_{};
    hm::SurfaceProgressWatchdog surfaceWatchdog_{};

    mutable std::mutex metaMtx_;
    hm::ColorFormatMeta meta_{};

    std::mutex inMtx_;
    std::condition_variable inCv_;
    std::deque<InputItem> inputs_;
    int64_t lastInputPtsUs_ = 0;

    std::mutex outMtx_;
    std::vector<uint8_t> csd_;
    uint32_t csdEpoch_ = 0;
    hm::InFlightTagTracker tagTracker_;
    hm::SurfaceEpochBarrier surfaceBarrier_;

    std::mutex cbMtx_;
    PacketCallback pktCb_ = nullptr;
    TaggedPacketCallback taggedCb_ = nullptr;
    void* pktUd_ = nullptr;

    pixels::Nv12Pool nv12Pool_;

    struct PtsEntry {
        int64_t ptsUs = 0;
        std::chrono::steady_clock::time_point t{};
        bool valid = false;
    };
    std::mutex perfMtx_;
    EncPerf perf_{};
#if HMDESK_PERF_OBS
    PtsEntry ptsRing_[32]{};
    size_t ptsRingPos_ = 0;
#endif
};
