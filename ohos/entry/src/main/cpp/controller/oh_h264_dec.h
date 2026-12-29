// SPDX-License-Identifier: AGPL-3.0-only
// Dynamic OH_AVCodec H.264 decoder wrapper (dlopen only; zero static DT_NEEDED).
// Handles Intel UHD 630 VA-API quirks (height=0 on stream change, alignment crop)
// and supports explicit software decoder selection / automatic HW->SW fallback.
#pragma once
#include <dlfcn.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avformat.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

class OhH264Decoder {
  public:
    struct DecodedFrame {
        std::vector<uint8_t> data;
        int w = 0;
        int h = 0;
        int stride = 0;
        int sliceH = 0;
        int fmt = AV_PIXEL_FORMAT_NV12;
    };

    ~OhH264Decoder() { close(); }

    bool open(int w, int h, bool preferHw = true) {
        close();
        if (w < 64 || h < 64 || w > 7680 || h > 4320) {
            lastError_ = -610;
            return false;
        }
        if (!loadSymbols()) {
            lastError_ = -611;
            return false;
        }
        configuredW_ = w;
        configuredH_ = h;
        const bool triedHw = preferHw;
        if (preferHw) {
            if (tryOpenByName("OMX.kaihong.video_decoder.avc", w, h, true)) {
                return true;
            }
            close();
        }
        if (tryOpenByName("OH.Media.Codec.Decoder.Video.AVC", w, h, false)) {
            return true;
        }
        if (triedHw && lastError_ == 0) {
            lastError_ = -612;
        }
        close();
        return false;
    }

    bool isOpen() const { return opened_; }
    bool isHw() const { return hwActive_; }
    bool isEos() const { return eos_.load(); }
    bool hasInFlight() const {
        return opened_ && !eos_.load() && pushedCount_.load() > decodedCount_.load();
    }
    int configuredW() const { return configuredW_; }
    int configuredH() const { return configuredH_; }
    int lastError() const { return lastError_.load(); }

    bool needsSwFallback() const {
        if (!opened_ || !hwActive_) {
            return false;
        }
        if (lastError_.load() != 0) {
            return true;
        }
        if (pushedCount_.load() >= 4 && decodedCount_.load() == 0 && firstPushSet_.load()) {
            const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count();
            const int64_t elapsed = nowMs - firstPushMs_.load();
            if (elapsed >= 800) {
                return true;
            }
        }
        return false;
    }

    bool push(const uint8_t* data, size_t len, bool key, int64_t ptsUs) {
        if (!opened_ || !data || len == 0) {
            return false;
        }
        InputItem item{};
        {
            std::unique_lock<std::mutex> lock(inMtx_);
            if (!inCv_.wait_for(lock, std::chrono::milliseconds(500),
                                [this]() { return closing_.load() || !inputs_.empty(); })) {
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
            lastError_ = rc;
            return false;
        }
        if (!firstPushSet_.exchange(true)) {
            const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count();
            firstPushMs_.store(nowMs);
        }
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

    struct Keys {
        const char* width = nullptr;
        const char* height = nullptr;
        const char* stride = nullptr;
        const char* sliceH = nullptr;
        const char* pixFmt = nullptr;
    };

    struct VdecApi {
        OH_AVCodec* (*createByName)(const char*) = nullptr;
        OH_AVErrCode (*destroy)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*regCb)(OH_AVCodec*, OH_AVCodecCallback, void*) = nullptr;
        OH_AVErrCode (*configure)(OH_AVCodec*, OH_AVFormat*) = nullptr;
        OH_AVErrCode (*prepare)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*start)(OH_AVCodec*) = nullptr;
        OH_AVErrCode (*stop)(OH_AVCodec*) = nullptr;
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

        symbolsLoaded_ = ok;
        return ok;
    }

    bool tryOpenByName(const char* name, int w, int h, bool isHw) {
        codec_ = vdec_.createByName(name);
        if (!codec_) {
            lastError_ = -612;
            return false;
        }
        outW_ = w;
        outH_ = h;
        outStride_ = w;
        outSliceH_ = h;
        outFmt_ = AV_PIXEL_FORMAT_NV12;
        eos_ = false;
        closing_ = false;
        pushedCount_ = 0;
        decodedCount_ = 0;
        firstPushSet_ = false;
        firstPushMs_ = 0;

        OH_AVCodecCallback cb{&OhH264Decoder::onError, &OhH264Decoder::onStreamChanged,
                              &OhH264Decoder::onNeedInput, &OhH264Decoder::onNewOutput};
        int rc = vdec_.regCb(codec_, cb, this);
        OH_AVFormat* fmt = core_.fmtCreate();
        if (!fmt) {
            lastError_ = -613;
            return false;
        }
        core_.fmtSetInt(fmt, keys_.width, w);
        core_.fmtSetInt(fmt, keys_.height, h);
        core_.fmtSetInt(fmt, keys_.pixFmt, AV_PIXEL_FORMAT_NV12);
        if (rc == AV_ERR_OK) {
            rc = vdec_.configure(codec_, fmt);
        }
        core_.fmtDestroy(fmt);
        if (rc == AV_ERR_OK) {
            rc = vdec_.prepare(codec_);
        }
        if (rc == AV_ERR_OK) {
            rc = vdec_.start(codec_);
        }
        if (rc != AV_ERR_OK) {
            lastError_ = rc;
            return false;
        }
        opened_ = true;
        hwActive_ = isHw;
        lastError_ = 0;
        return true;
    }

    static void onError(OH_AVCodec*, int32_t code, void* ud) {
        auto* self = static_cast<OhH264Decoder*>(ud);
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

    static void onNewOutput(OH_AVCodec* codec, uint32_t index, OH_AVBuffer* buffer, void* ud) {
        auto* self = static_cast<OhH264Decoder*>(ud);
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
                    DecodedFrame frame;
                    const int w = self->outW_.load() > 0 ? self->outW_.load() : self->configuredW_;
                    const int h = self->outH_.load() > 0 ? self->outH_.load() : self->configuredH_;
                    frame.w = w;
                    frame.h = h;
                    frame.stride = self->outStride_.load() >= w ? self->outStride_.load() : w;
                    frame.sliceH = self->outSliceH_.load() >= h ? self->outSliceH_.load() : h;
                    frame.fmt = self->outFmt_.load();
                    frame.data.assign(addr + attr.offset, addr + attr.offset + attr.size);
                    self->decodedCount_.fetch_add(1);
                    {
                        std::lock_guard<std::mutex> lock(self->outMtx_);
                        if (self->outputs_.size() >= 3) {
                            self->outputs_.pop_front();
                        }
                        self->outputs_.push_back(std::move(frame));
                    }
                    self->outCv_.notify_all();
                }
            }
        }
        self->vdec_.freeOut(codec, index);
    }

    bool symbolsLoaded_ = false;
    CoreApi core_{};
    Keys keys_{};
    VdecApi vdec_{};
    OH_AVCodec* codec_ = nullptr;
    bool opened_ = false;
    bool hwActive_ = false;
    int configuredW_ = 0;
    int configuredH_ = 0;
    std::atomic<bool> closing_{false};
    std::atomic<bool> eos_{false};
    std::atomic<int> lastError_{0};
    std::atomic<int> pushedCount_{0};
    std::atomic<int> decodedCount_{0};
    std::atomic<bool> firstPushSet_{false};
    std::atomic<int64_t> firstPushMs_{0};
    std::atomic<int> outW_{0}, outH_{0}, outStride_{0}, outSliceH_{0}, outFmt_{AV_PIXEL_FORMAT_NV12};

    std::mutex inMtx_;
    std::condition_variable inCv_;
    std::deque<InputItem> inputs_;

    std::mutex outMtx_;
    std::condition_variable outCv_;
    std::deque<DecodedFrame> outputs_;
};
