// SPDX-License-Identifier: AGPL-3.0-only
// Dynamic OH_AVCodec H.264 decoder wrapper (dlopen only; zero static DT_NEEDED).
// Handles Intel UHD 630 VA-API quirks (height=0 on stream change, alignment crop)
// and supports explicit software decoder selection / automatic HW->SW fallback.
#pragma once
#include "../shared/perf_obs.h"
#include "decoder_startup.h"
#include "surface_renderer.h"
#include <dlfcn.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcapability.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avformat.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

class OhH264Decoder {
  public:
    // Both references live for the entire decoder thread, including callbacks
    // that finish while close() drains the codec.
    OhH264Decoder(const std::atomic<bool>& visible, std::atomic<uint64_t>& skipped)
        : visible_(visible), bufferSkipped_(skipped) {}

    struct DecodedFrame {
        std::vector<uint8_t> data;
        int w = 0;
        int h = 0;
        int stride = 0;
        int sliceH = 0;
        int fmt = AV_PIXEL_FORMAT_NV12;
    };

    struct DecPerf {
        uint64_t dec_in = 0;
        uint64_t decoded = 0;
        uint64_t dec_error = 0;
        uint64_t dec_out_overwrite = 0;
        perf::Hist decode_us{};
    };

    DecPerf takePerfSnapshot(bool resetHist) {
        std::lock_guard<std::mutex> lock(perfMtx_);
        DecPerf out = perf_;
        if (resetHist)
            perf_.decode_us.reset();
        return out;
    }

    ~OhH264Decoder() { close(); }

    static constexpr uint64_t kMaxSurfaceErrors = 3;

    bool open(int w, int h, bool preferHw = true) {
        return openInternal(w, h, nullptr, 0, nullptr, preferHw);
    }

    // Strict Surface-mode open: Configure -> OH_VideoDecoder_SetSurface -> Prepare -> Start.
    // Retains a shared_ptr lease on surfaceWin until after OH_VideoDecoder_Destroy completes.
    bool openSurface(int w, int h, std::shared_ptr<hm_ctrl::SurfaceRenderer::WindowHandle> surfaceWin,
                     uint64_t surfaceGen, const hm_ctrl::SurfaceRenderer* renderer, bool preferHw = true) {
        if (!surfaceWin || !surfaceWin->window || surfaceGen == 0) {
            close();
            lastError_ = -614;
            return false;
        }
        return openInternal(w, h, std::move(surfaceWin), surfaceGen, renderer, preferHw);
    }

    bool isOpen() const { return opened_; }
    bool isHw() const { return hwActive_; }
    bool isSurfaceMode() const { return surfaceMode_; }
    bool isLowLatency() const { return lowLatencyActive_; }
    bool lowLatencyFallback() const { return lowLatencyFallback_; }
    bool isEos() const { return eos_.load(); }
    bool hasInFlight() const {
        return opened_ && !eos_.load() && pushedCount_.load() > decodedCount_.load();
    }
    int configuredW() const { return configuredW_; }
    int configuredH() const { return configuredH_; }
    int streamW() const { return outW_.load() > 0 ? outW_.load() : configuredW_; }
    int streamH() const { return outH_.load() > 0 ? outH_.load() : configuredH_; }
    uint64_t surfaceGen() const { return surfaceGen_; }
    int lastError() const { return lastError_.load(); }
    uint64_t decodedTotal() const { return static_cast<uint64_t>(decodedCount_.load()); }
    uint64_t surfaceRenderedTotal() const { return surfaceRenderedCount_.load(); }
    uint64_t surfaceSkippedTotal() const { return surfaceSkippedCount_.load(); }
    uint64_t surfaceErrorTotal() const { return surfaceErrorCount_.load(); }
    uint64_t overwrittenTotal() {
        std::lock_guard<std::mutex> lock(perfMtx_);
        return perf_.dec_out_overwrite;
    }

    bool needsSurfaceFallback() const {
        if (!opened_ || !surfaceMode_) {
            return false;
        }
        if (surfaceErrorCount_.load() >= kMaxSurfaceErrors) {
            return true;
        }
        if (surfaceRenderer_ && !surfaceRenderer_->isCurrent(surfaceGen_)) {
            return true;
        }
        return false;
    }

    hm_ctrl::StartupAction recoveryAction(bool preferSurface) {
        if (!opened_ || eos_.load() || closing_.load())
            return hm_ctrl::StartupAction::Wait;
        if (hwActive_ && lastError_.load() != 0)
            return hm_ctrl::StartupAction::UseSoftware;
        const auto now = nowMs();
        const bool visible = visible_.load(std::memory_order_relaxed);
        if (refresh_.requestAnother(now, outputPts_.load(std::memory_order_relaxed), visible))
            return hm_ctrl::StartupAction::RequestKey;
        return startup_.check(now, hwActive_, preferSurface || surfaceMode_, decodedCount_.load() > 0, visible);
    }

    bool push(const uint8_t* data, size_t len, bool key, int64_t ptsUs, bool afterRefresh) {
        if (!opened_ || !data || len == 0) {
            return false;
        }
        InputItem item{};
        {
            std::unique_lock<std::mutex> lock(inMtx_);
            if (!inCv_.wait_for(lock, std::chrono::milliseconds(500),
                                [this]() { return closing_.load() || !inputs_.empty(); })) {
#if HMDESK_PERF_OBS
                {
                    std::lock_guard<std::mutex> pl(perfMtx_);
                    ++perf_.dec_error;
                }
#endif
                lastError_ = -620;
                return false;
            }
            if (closing_.load() || inputs_.empty()) {
                return false;
            }
            item = inputs_.front();
            inputs_.pop_front();
        }
        uint8_t* addr = core_.bufGetAddr(item.buffer);
        const int32_t cap = core_.bufGetCap(item.buffer);
        if (!addr || cap < static_cast<int32_t>(len)) {
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.dec_error;
            }
#endif
            lastError_ = -621;
            OH_AVCodecBufferAttr attr{};
            attr.pts = ptsUs;
            core_.bufSetAttr(item.buffer, &attr);
            vdec_.pushIn(codec_, item.index);
            return false;
        }
        std::memcpy(addr, data, len);
        OH_AVCodecBufferAttr attr{};
        attr.pts = ptsUs;
        attr.size = static_cast<int32_t>(len);
        attr.offset = 0;
        attr.flags = key ? AVCODEC_BUFFER_FLAGS_SYNC_FRAME : 0;
        core_.bufSetAttr(item.buffer, &attr);
        const OH_AVErrCode rc = vdec_.pushIn(codec_, item.index);
        if (rc != AV_ERR_OK) {
#if HMDESK_PERF_OBS
            {
                std::lock_guard<std::mutex> pl(perfMtx_);
                ++perf_.dec_error;
            }
#endif
            lastError_ = rc;
            return false;
        }
#if HMDESK_PERF_OBS
        {
            const auto pushNow = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> pl(perfMtx_);
            ++perf_.dec_in;
            ptsRing_[ptsRingPos_ & 31] = {ptsUs, pushNow, true};
            ++ptsRingPos_;
        }
#endif
        const auto pushedAt = nowMs();
        const bool starting = decodedCount_.load() == 0;
        if (starting)
            startup_.onPush(pushedAt, key);
        refresh_.onPush(afterRefresh && !starting, ptsUs, pushedAt);
        pushedCount_.fetch_add(1);
        return true;
    }

    void pushEos() {
        if (!opened_) {
            return;
        }
        InputItem item{};
        {
            std::unique_lock<std::mutex> lock(inMtx_);
            if (!inCv_.wait_for(lock, std::chrono::milliseconds(300),
                                [this]() { return closing_.load() || !inputs_.empty(); })) {
                return;
            }
            if (closing_.load() || inputs_.empty()) {
                return;
            }
            item = inputs_.front();
            inputs_.pop_front();
        }
        OH_AVCodecBufferAttr attr{};
        attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
        core_.bufSetAttr(item.buffer, &attr);
        vdec_.pushIn(codec_, item.index);
    }

    bool pop(DecodedFrame& out, int waitMs) {
        std::unique_lock<std::mutex> lock(outMtx_);
        if (outputs_.empty() && waitMs > 0) {
            outCv_.wait_for(lock, std::chrono::milliseconds(waitMs),
                            [this]() { return closing_.load() || !outputs_.empty(); });
        }
        if (outputs_.empty()) {
            return false;
        }
        out = std::move(outputs_.front());
        outputs_.pop_front();
        return true;
    }

    void close() {
        closing_ = true;
        inCv_.notify_all();
        outCv_.notify_all();
        if (codec_) {
            if (vdec_.stop) {
                vdec_.stop(codec_);
            }
            if (vdec_.destroy) {
                vdec_.destroy(codec_);
            }
            codec_ = nullptr;
        }
        // Release the window handle ONLY after the decoder has stopped and been destroyed.
        surfaceHandle_.reset();
        surfaceRenderer_ = nullptr;
        surfaceGen_ = 0;
        surfaceMode_ = false;
        lowLatencyActive_ = false;
        lowLatencyFallback_ = false;
        opened_ = false;
        hwActive_ = false;
        {
            std::lock_guard<std::mutex> lock(inMtx_);
            inputs_.clear();
        }
        {
            std::lock_guard<std::mutex> lock(outMtx_);
            outputs_.clear();
        }
    }

  private:
    static int64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    struct CoreApi {
        OH_AVFormat* (*fmtCreate)() = nullptr;
        void (*fmtDestroy)(OH_AVFormat*) = nullptr;
        bool (*fmtSetInt)(OH_AVFormat*, const char*, int32_t) = nullptr;
        bool (*fmtGetInt)(OH_AVFormat*, const char*, int32_t*) = nullptr;
        uint8_t* (*bufGetAddr)(OH_AVBuffer*) = nullptr;
        int32_t (*bufGetCap)(OH_AVBuffer*) = nullptr;
        OH_AVErrCode (*bufGetAttr)(OH_AVBuffer*, OH_AVCodecBufferAttr*) = nullptr;
        OH_AVErrCode (*bufSetAttr)(OH_AVBuffer*, const OH_AVCodecBufferAttr*) = nullptr;
    };

    struct CapApi {
        OH_AVCapability* (*getByCategory)(const char*, bool, OH_AVCodecCategory) = nullptr;
        bool (*isFeatureSupported)(OH_AVCapability*, OH_AVCapabilityFeature) = nullptr;
    };

    struct Keys {
        const char* width = nullptr;
        const char* height = nullptr;
        const char* stride = nullptr;
        const char* sliceH = nullptr;
        const char* pixFmt = nullptr;
        const char* lowLatency = nullptr;
        const char* avcMime = nullptr;
    };

    struct VdecApi {
        OH_AVCodec* (*createByName)(const char*) = nullptr;
        OH_AVErrCode (*destroy)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*regCb)(OH_AVCodec*, OH_AVCodecCallback, void*) = nullptr;
        OH_AVErrCode (*configure)(OH_AVCodec*, OH_AVFormat*) = nullptr;
        OH_AVErrCode (*setSurface)(OH_AVCodec*, OHNativeWindow*) = nullptr;
        OH_AVErrCode (*prepare)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*start)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*stop)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*pushIn)(OH_AVCodec*, uint32_t) = nullptr;
        OH_AVErrCode (*renderOut)(OH_AVCodec*, uint32_t) = nullptr;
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

    bool loadSymbols() {
        if (symbolsLoaded_) {
            return true;
        }
        void* hCore = dlopen("libnative_media_core.so", RTLD_NOW);
        void* hCb = dlopen("libnative_media_codecbase.so", RTLD_NOW);
        void* hVdec = dlopen("libnative_media_vdec.so", RTLD_NOW);
        if (!hCore || !hCb || !hVdec) {
            return false;
        }

        keys_.width = keySym(hCb, "OH_MD_KEY_WIDTH", "width");
        keys_.height = keySym(hCb, "OH_MD_KEY_HEIGHT", "height");
        keys_.stride = keySym(hCb, "OH_MD_KEY_VIDEO_STRIDE", "stride");
        keys_.sliceH = keySym(hCb, "OH_MD_KEY_VIDEO_SLICE_HEIGHT", "video_slice_height");
        keys_.pixFmt = keySym(hCb, "OH_MD_KEY_PIXEL_FORMAT", "pixel_format");
        keys_.lowLatency = keySym(hCb, "OH_MD_KEY_VIDEO_ENABLE_LOW_LATENCY", nullptr);
        keys_.avcMime = keySym(hCb, "OH_AVCODEC_MIMETYPE_VIDEO_AVC", "video/avc");

        sym(hCb, "OH_AVCodec_GetCapabilityByCategory", capApi_.getByCategory);
        sym(hCb, "OH_AVCapability_IsFeatureSupported", capApi_.isFeatureSupported);

        bool ok = true;
        ok = sym(hCore, "OH_AVFormat_Create", core_.fmtCreate) && ok;
        ok = sym(hCore, "OH_AVFormat_Destroy", core_.fmtDestroy) && ok;
        ok = sym(hCore, "OH_AVFormat_SetIntValue", core_.fmtSetInt) && ok;
        ok = sym(hCore, "OH_AVFormat_GetIntValue", core_.fmtGetInt) && ok;
        ok = sym(hCore, "OH_AVBuffer_GetAddr", core_.bufGetAddr) && ok;
        ok = sym(hCore, "OH_AVBuffer_GetCapacity", core_.bufGetCap) && ok;
        ok = sym(hCore, "OH_AVBuffer_GetBufferAttr", core_.bufGetAttr) && ok;
        ok = sym(hCore, "OH_AVBuffer_SetBufferAttr", core_.bufSetAttr) && ok;

        ok = sym(hVdec, "OH_VideoDecoder_CreateByName", vdec_.createByName) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_Destroy", vdec_.destroy) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_RegisterCallback", vdec_.regCb) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_Configure", vdec_.configure) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_Prepare", vdec_.prepare) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_Start", vdec_.start) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_Stop", vdec_.stop) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_PushInputBuffer", vdec_.pushIn) && ok;
        ok = sym(hVdec, "OH_VideoDecoder_FreeOutputBuffer", vdec_.freeOut) && ok;
        // Optional for Buffer mode; strictly required for openSurface().
        sym(hVdec, "OH_VideoDecoder_SetSurface", vdec_.setSurface);
        sym(hVdec, "OH_VideoDecoder_RenderOutputBuffer", vdec_.renderOut);

        symbolsLoaded_ = ok;
        return ok;
    }

    bool openInternal(int w, int h, std::shared_ptr<hm_ctrl::SurfaceRenderer::WindowHandle> surfaceWin,
                      uint64_t surfaceGen, const hm_ctrl::SurfaceRenderer* renderer, bool preferHw) {
        close();
        if (w < 64 || h < 64 || w > 7680 || h > 4320) {
            lastError_ = -610;
            return false;
        }
        if (!loadSymbols()) {
            lastError_ = -611;
            return false;
        }
        const bool wantSurface = (surfaceWin != nullptr && surfaceWin->window != nullptr);
        if (wantSurface && (!vdec_.setSurface || !vdec_.renderOut)) {
            lastError_ = -615;
            return false;
        }
        configuredW_ = w;
        configuredH_ = h;
        const bool triedHw = preferHw;
        if (preferHw) {
            if (tryOpenByName("OMX.kaihong.video_decoder.avc", w, h, true, surfaceWin, surfaceGen, renderer)) {
                return true;
            }
            close();
        }
        if (tryOpenByName("OH.Media.Codec.Decoder.Video.AVC", w, h, false, surfaceWin, surfaceGen, renderer)) {
            return true;
        }
        if (triedHw && lastError_ == 0) {
            lastError_ = -612;
        }
        close();
        return false;
    }

    bool decoderSupportsLowLatency([[maybe_unused]] bool isHw) const {
#if HMDESK_DEC_LOW_LATENCY
        if (!capApi_.getByCategory || !capApi_.isFeatureSupported || !keys_.lowLatency || !keys_.avcMime) {
            return false;
        }
        // Decoder-only (isEncoder = false). Never enable on encoder.
        OH_AVCapability* cap =
            capApi_.getByCategory(keys_.avcMime, false, isHw ? HARDWARE : SOFTWARE);
        return cap != nullptr && capApi_.isFeatureSupported(cap, VIDEO_LOW_LATENCY);
#else
        return false;
#endif
    }

    bool tryOpenByName(const char* name, int w, int h, bool isHw,
                       const std::shared_ptr<hm_ctrl::SurfaceRenderer::WindowHandle>& surfaceWin,
                       uint64_t surfaceGen, const hm_ctrl::SurfaceRenderer* renderer) {
        codec_ = vdec_.createByName(name);
        if (!codec_) {
            lastError_ = -612;
            return false;
        }
        const bool surfaceMode = (surfaceWin != nullptr && surfaceWin->window != nullptr);
        surfaceHandle_ = surfaceMode ? surfaceWin : nullptr;
        surfaceRenderer_ = surfaceMode ? renderer : nullptr;
        surfaceGen_ = surfaceMode ? surfaceGen : 0;
        surfaceMode_ = surfaceMode;
        lowLatencyActive_ = false;
        lowLatencyFallback_ = false;
        outW_ = w;
        outH_ = h;
        outStride_ = w;
        outSliceH_ = h;
        outFmt_ = AV_PIXEL_FORMAT_NV12;
        eos_ = false;
        closing_ = false;
        pushedCount_ = 0;
        decodedCount_ = 0;
        surfaceRenderedCount_ = 0;
        surfaceSkippedCount_ = 0;
        surfaceErrorCount_ = 0;
        startup_ = {};
        refresh_ = {};
        outputPts_ = -1;

        OH_AVCodecCallback cb{&OhH264Decoder::onError, &OhH264Decoder::onStreamChanged,
                              &OhH264Decoder::onNeedInput, &OhH264Decoder::onNewOutput};
        int rc = vdec_.regCb(codec_, cb, this);
        OH_AVFormat* fmt = core_.fmtCreate();
        if (!fmt) {
            lastError_ = -613;
            surfaceHandle_.reset();
            surfaceRenderer_ = nullptr;
            surfaceMode_ = false;
            return false;
        }
        core_.fmtSetInt(fmt, keys_.width, w);
        core_.fmtSetInt(fmt, keys_.height, h);
        core_.fmtSetInt(fmt, keys_.pixFmt, AV_PIXEL_FORMAT_NV12);
        bool triedLowLatency = false;
        if (decoderSupportsLowLatency(isHw)) {
            core_.fmtSetInt(fmt, keys_.lowLatency, 1);
            triedLowLatency = true;
        }
        if (rc == AV_ERR_OK) {
            rc = vdec_.configure(codec_, fmt);
        }
        core_.fmtDestroy(fmt);
        // If Configure failed with VIDEO_LOW_LATENCY enabled, retry once WITHOUT the key.
        if (rc != AV_ERR_OK && triedLowLatency) {
            lowLatencyFallback_ = true;
            OH_AVFormat* fallbackFmt = core_.fmtCreate();
            if (fallbackFmt) {
                core_.fmtSetInt(fallbackFmt, keys_.width, w);
                core_.fmtSetInt(fallbackFmt, keys_.height, h);
                core_.fmtSetInt(fallbackFmt, keys_.pixFmt, AV_PIXEL_FORMAT_NV12);
                rc = vdec_.configure(codec_, fallbackFmt);
                core_.fmtDestroy(fallbackFmt);
            }
        }
        if (rc == AV_ERR_OK && triedLowLatency && !lowLatencyFallback_) {
            lowLatencyActive_ = true;
        }
        // Strict Surface order: Configure -> OH_VideoDecoder_SetSurface -> Prepare -> Start.
        if (rc == AV_ERR_OK && surfaceMode) {
            rc = vdec_.setSurface(codec_, surfaceHandle_->window);
        }
        if (rc == AV_ERR_OK) {
            rc = vdec_.prepare(codec_);
        }
        if (rc == AV_ERR_OK) {
            rc = vdec_.start(codec_);
        }
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            surfaceHandle_.reset();
            surfaceRenderer_ = nullptr;
            surfaceGen_ = 0;
            surfaceMode_ = false;
            lowLatencyActive_ = false;
            return false;
        }
        opened_ = true;
        hwActive_ = isHw;
        lastError_ = 0;
        return true;
    }

    static void onError(OH_AVCodec*, int32_t code, void* ud) {
        auto* self = static_cast<OhH264Decoder*>(ud);
#if HMDESK_PERF_OBS
        {
            std::lock_guard<std::mutex> pl(self->perfMtx_);
            ++self->perf_.dec_error;
        }
#endif
        self->lastError_.store(code);
        self->inCv_.notify_all();
        self->outCv_.notify_all();
    }

    static void onStreamChanged(OH_AVCodec*, OH_AVFormat* fmt, void* ud) {
        auto* self = static_cast<OhH264Decoder*>(ud);
        int32_t v = 0;
        if (self->core_.fmtGetInt(fmt, self->keys_.width, &v) && v > 0) {
            self->outW_.store(v);
        }
        // Hardware VA-API decoder on Intel UHD 630 may report height=0 while slice_height=configured_h.
        // Never overwrite outH_ with 0; preserve configuredH_.
        if (self->core_.fmtGetInt(fmt, self->keys_.height, &v) && v > 0) {
            self->outH_.store(v);
        } else if (self->outH_.load() <= 0) {
            self->outH_.store(self->configuredH_);
        }
        if (self->core_.fmtGetInt(fmt, self->keys_.stride, &v) && v > 0) {
            self->outStride_.store(v);
        }
        if (self->core_.fmtGetInt(fmt, self->keys_.sliceH, &v) && v > 0) {
            self->outSliceH_.store(v);
        }
        if (self->core_.fmtGetInt(fmt, self->keys_.pixFmt, &v)) {
            self->outFmt_.store(v);
        }
    }

    static void onNeedInput(OH_AVCodec*, uint32_t index, OH_AVBuffer* buffer, void* ud) {
        auto* self = static_cast<OhH264Decoder*>(ud);
        {
            std::lock_guard<std::mutex> lock(self->inMtx_);
            self->inputs_.push_back({index, buffer});
        }
        self->inCv_.notify_all();
    }

    void recordDecoded(int64_t pts) {
        outputPts_.store(pts, std::memory_order_relaxed);
        decodedCount_.fetch_add(1);
#if HMDESK_PERF_OBS
        const auto outNow = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> pl(perfMtx_);
        ++perf_.decoded;
        for (auto& slot : ptsRing_) {
            if (slot.valid && slot.ptsUs == pts) {
                const auto dUs = std::chrono::duration_cast<std::chrono::microseconds>(outNow - slot.t);
                perf_.decode_us.record(dUs.count());
                slot.valid = false;
                break;
            }
        }
#else
        (void)pts;
#endif
    }

    static void onNewOutput(OH_AVCodec* codec, uint32_t index, OH_AVBuffer* buffer, void* ud) {
        auto* self = static_cast<OhH264Decoder*>(ud);
        // Early branch for Surface direct render vs CPU Buffer mode.
        if (self->surfaceMode_) {
            OH_AVCodecBufferAttr attr{};
            const bool attrOk = (buffer != nullptr) && (self->core_.bufGetAttr(buffer, &attr) == AV_ERR_OK);
            const bool isEos = attrOk && (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
            const bool isCodecData = attrOk && (attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA) != 0;
            const bool staleGen = (self->surfaceRenderer_ != nullptr) &&
                                  !self->surfaceRenderer_->isCurrent(self->surfaceGen_);
            const bool activeSurface =
                (self->surfaceHandle_ != nullptr && self->surfaceHandle_->window != nullptr) &&
                (self->surfaceErrorCount_.load() < kMaxSurfaceErrors);
            const auto decision = hm_ctrl::decideSurfaceOutput(
                buffer != nullptr, attrOk, isEos, isCodecData, self->closing_.load(), staleGen,
                activeSurface, !self->visible_.load(std::memory_order_relaxed));
            if (decision.setEos) {
                self->eos_.store(true);
            }
            if (decision.countDecoded) {
                self->recordDecoded(attr.pts);
            }
            if (decision.countSkipped) {
                self->surfaceSkippedCount_.fetch_add(1);
            }
            // Dispose of every output index EXACTLY once (Render OR Free, never both).
            if (decision.action == hm_ctrl::OutputDispose::Render && self->vdec_.renderOut) {
                const OH_AVErrCode rc = self->vdec_.renderOut(codec, index);
                if (rc == AV_ERR_OK) {
                    self->surfaceRenderedCount_.fetch_add(1);
                } else {
                    self->surfaceErrorCount_.fetch_add(1);
                    self->lastError_.store(rc);
#if HMDESK_PERF_OBS
                    {
                        std::lock_guard<std::mutex> pl(self->perfMtx_);
                        ++self->perf_.dec_error;
                    }
#endif
                }
            } else {
                self->vdec_.freeOut(codec, index);
            }
            return;
        }

        OH_AVCodecBufferAttr attr{};
        if (buffer && self->core_.bufGetAttr(buffer, &attr) == AV_ERR_OK) {
            if ((attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0) {
                self->eos_.store(true);
            }
            if (attr.size > 0 && !self->closing_.load()) {
                uint8_t* addr = self->core_.bufGetAddr(buffer);
                const int32_t cap = self->core_.bufGetCap(buffer);
                if (addr && attr.offset >= 0 && attr.offset <= cap &&
                    attr.size <= cap - attr.offset) {
                    // Keep reference decoding and the hardware watchdog alive,
                    // but don't allocate or copy an entire hidden YUV picture.
                    if (!self->visible_.load(std::memory_order_relaxed)) {
                        self->recordDecoded(attr.pts);
                        self->bufferSkipped_.fetch_add(1);
                        self->vdec_.freeOut(codec, index);
                        return;
                    }
                    DecodedFrame frame;
                    const int w = self->outW_.load() > 0 ? self->outW_.load() : self->configuredW_;
                    const int h = self->outH_.load() > 0 ? self->outH_.load() : self->configuredH_;
                    frame.w = w;
                    frame.h = h;
                    frame.stride = self->outStride_.load() >= w ? self->outStride_.load() : w;
                    frame.sliceH = self->outSliceH_.load() >= h ? self->outSliceH_.load() : h;
                    frame.fmt = self->outFmt_.load();
                    frame.data.assign(addr + attr.offset, addr + attr.offset + attr.size);
                    self->recordDecoded(attr.pts);
                    {
                        std::lock_guard<std::mutex> lock(self->outMtx_);
                        if (self->outputs_.size() >= 3) {
                            self->outputs_.pop_front();
#if HMDESK_PERF_OBS
                            {
                                std::lock_guard<std::mutex> pl(self->perfMtx_);
                                ++self->perf_.dec_out_overwrite;
                            }
#endif
                        }
                        self->outputs_.push_back(std::move(frame));
                    }
                    self->outCv_.notify_all();
                }
            }
        }
        self->vdec_.freeOut(codec, index);
    }

    const std::atomic<bool>& visible_;
    std::atomic<uint64_t>& bufferSkipped_;
    bool symbolsLoaded_ = false;
    CoreApi core_{};
    CapApi capApi_{};
    Keys keys_{};
    VdecApi vdec_{};
    OH_AVCodec* codec_ = nullptr;
    std::shared_ptr<hm_ctrl::SurfaceRenderer::WindowHandle> surfaceHandle_;
    const hm_ctrl::SurfaceRenderer* surfaceRenderer_ = nullptr;
    uint64_t surfaceGen_ = 0;
    bool surfaceMode_ = false;
    bool lowLatencyActive_ = false;
    bool lowLatencyFallback_ = false;
    bool opened_ = false;
    bool hwActive_ = false;
    int configuredW_ = 0;
    int configuredH_ = 0;
    std::atomic<bool> closing_{false};
    std::atomic<bool> eos_{false};
    std::atomic<int> lastError_{0};
    std::atomic<int> pushedCount_{0};
    std::atomic<int> decodedCount_{0};
    std::atomic<uint64_t> surfaceRenderedCount_{0};
    std::atomic<uint64_t> surfaceSkippedCount_{0};
    std::atomic<uint64_t> surfaceErrorCount_{0};
    hm_ctrl::DecoderStartup startup_;
    hm_ctrl::RefreshCheck refresh_;
    std::atomic<int64_t> outputPts_{-1};
    std::atomic<int> outW_{0}, outH_{0}, outStride_{0}, outSliceH_{0}, outFmt_{AV_PIXEL_FORMAT_NV12};

    std::mutex inMtx_;
    std::condition_variable inCv_;
    std::deque<InputItem> inputs_;

    std::mutex outMtx_;
    std::condition_variable outCv_;
    std::deque<DecodedFrame> outputs_;

    struct PtsEntry {
        int64_t ptsUs = 0;
        std::chrono::steady_clock::time_point t{};
        bool valid = false;
    };
    std::mutex perfMtx_;
    DecPerf perf_{};
#if HMDESK_PERF_OBS
    PtsEntry ptsRing_[32]{};
    size_t ptsRingPos_ = 0;
#endif
};
