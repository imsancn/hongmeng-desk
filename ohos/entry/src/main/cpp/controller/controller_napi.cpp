// SPDX-License-Identifier: AGPL-3.0-only
// Controller API. No screen-capture or system input injection calls in this adapter.
#include "ctrl.h"
#include "oh_h264_dec.h"
#include "yuv_rgba.h"
#include <hilog/log.h>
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
std::atomic<int> decoderPref{0};
// 0 = none, 1 = H.264 HW, 2 = H.264 SW, 3 = VP8 SW
std::atomic<int> decoderKind{0};
std::atomic<int> decFrames{0}, decError{0};
std::atomic<int> frameW{0}, frameH{0}, previewW{0}, previewH{0}, frameSeq{0};
std::mutex frameLock;
std::vector<uint8_t> latestRgba;
std::thread decoderThread;

void publishRgba(std::vector<uint8_t>& scratchRgba, int w, int h, int pw, int ph) {
    {
        std::lock_guard<std::mutex> lock(frameLock);
        latestRgba.swap(scratchRgba);
        frameW = w;
        frameH = h;
        previewW = pw;
        previewH = ph;
        ++frameSeq;
    }
}

void renderH264Frame(OhH264Decoder::DecodedFrame& f, std::vector<uint8_t>& scratchRgba, bool& layoutLogged,
                     bool isHw) {
    const CtrlStatus st = ctrl_status();
    const int peerW = st.width;
    const int peerH = st.height;
    const int w = (peerW >= 64 && f.w > peerW && f.w <= peerW + 64) ? peerW : f.w;
    const int h = (peerH >= 64 && f.h > peerH && f.h <= peerH + 64) ? peerH : f.h;
    const int stride = f.stride >= f.w ? f.stride : (f.stride >= w ? f.stride : w);
    const int sliceH = f.sliceH >= f.h ? f.sliceH : (f.sliceH >= h ? f.sliceH : h);
    if (w < 64 || h < 64 || w > 7680 || h > 4320) {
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
    const bool half = (w > 1920 || h > 1080);
    const int pw = half ? (w / 2) : w;
    const int ph = half ? (h / 2) : h;
    const size_t yOffset = static_cast<size_t>(stride) * sliceH;
    const int chromaH = (h + 1) / 2;

    if (f.fmt == AV_PIXEL_FORMAT_YUVI420) {
        const int us = stride / 2;
        const size_t uSize = static_cast<size_t>(us) * ((sliceH + 1) / 2);
        const size_t needed = yOffset + uSize + static_cast<size_t>(us) * chromaH;
        if (f.data.size() < needed) {
            decError = -603;
            return;
        }
        scratchRgba.resize(static_cast<size_t>(pw) * ph * 4);
        const uint8_t* yP = f.data.data();
        const uint8_t* uP = yP + yOffset;
        const uint8_t* vP = uP + uSize;
        if (half) {
            yuv_rgba::i420ToRgbaHalf(yP, stride, uP, us, vP, us, w, h, scratchRgba.data());
        } else {
            yuv_rgba::i420ToRgba(yP, stride, uP, us, vP, us, w, h, scratchRgba.data());
        }
    } else {
        const size_t needed = yOffset + static_cast<size_t>(stride) * chromaH;
        if (f.data.size() < needed) {
            decError = -604;
            return;
        }
        const bool swapUv = (f.fmt == AV_PIXEL_FORMAT_NV21);
        scratchRgba.resize(static_cast<size_t>(pw) * ph * 4);
        const uint8_t* yP = f.data.data();
        const uint8_t* uvP = yP + yOffset;
        if (half) {
            yuv_rgba::nv12ToRgbaHalf(yP, stride, uvP, stride, w, h, scratchRgba.data(), swapUv);
        } else {
            yuv_rgba::nv12ToRgba(yP, stride, uvP, stride, w, h, scratchRgba.data(), swapUv);
        }
    }
    ++decFrames;
    decError = 0;
    decoderKind = isHw ? 1 : 2;
    publishRgba(scratchRgba, w, h, pw, ph);
}

void decodeLoop() {
    vpx_codec_ctx_t ctx{};
    vpx_codec_dec_cfg_t cfg{};
    cfg.threads = 4;
    const bool vpxOk = (vpx_codec_dec_init(&ctx, vpx_codec_vp8_dx(), &cfg, 0) == VPX_CODEC_OK);
    if (!vpxOk) {
        decError = -501;
    }

    OhH264Decoder h264Dec;
    bool h264Opened = false;
    bool h264PreferHw = (decoderPref.load() == 0);
    bool h264FallbackDone = !h264PreferHw;
    bool h264EosSent = false;
    bool h264LayoutLogged = false;
    int64_t h264PtsUs = 0;

    std::vector<uint8_t> packet(8 * 1024 * 1024);
    std::vector<uint8_t> scratchRgba;

    while (running.load()) {
        int32_t pktCodec = 0;
        int32_t pktKey = 0;
        const int n = ctrl_pop_video(packet.data(), packet.size(), &pktCodec, &pktKey);
        if (n > 0) {
            if (pktCodec == 8) {
                if (!vpxOk) {
                    decError = -501;
                } else if (vpx_codec_decode(&ctx, packet.data(), static_cast<unsigned int>(n), nullptr, 0) ==
                           VPX_CODEC_OK) {
                    vpx_codec_iter_t iter = nullptr;
                    while (vpx_image_t* img = vpx_codec_get_frame(&ctx, &iter)) {
                        const int w = static_cast<int>(img->d_w);
                        const int h = static_cast<int>(img->d_h);
                        if (w < 64 || h < 64 || w > 7680 || h > 4320 || img->fmt != VPX_IMG_FMT_I420) {
                            decError = -502;
                            continue;
                        }
                        ++decFrames;
                        decError = 0;
                        decoderKind = 3;
                        if (ctrl_pending_video() > 0) {
                            continue;
                        }
                        const bool half = (w > 1920 || h > 1080);
                        const int pw = half ? (w / 2) : w;
                        const int ph = half ? (h / 2) : h;
                        scratchRgba.resize(static_cast<size_t>(pw) * ph * 4);
                        if (half) {
                            yuv_rgba::i420ToRgbaHalf(img->planes[VPX_PLANE_Y], img->stride[VPX_PLANE_Y],
                                                     img->planes[VPX_PLANE_U], img->stride[VPX_PLANE_U],
                                                     img->planes[VPX_PLANE_V], img->stride[VPX_PLANE_V], w, h,
                                                     scratchRgba.data());
                        } else {
                            yuv_rgba::i420ToRgba(img->planes[VPX_PLANE_Y], img->stride[VPX_PLANE_Y],
                                                 img->planes[VPX_PLANE_U], img->stride[VPX_PLANE_U],
                                                 img->planes[VPX_PLANE_V], img->stride[VPX_PLANE_V], w, h,
                                                 scratchRgba.data());
                        }
                        publishRgba(scratchRgba, w, h, pw, ph);
                    }
                } else {
                    decError = -503;
                }
            } else if (pktCodec == 264) {
                const CtrlStatus st = ctrl_status();
                const int peerW = st.width > 0 ? st.width : 1280;
                const int peerH = st.height > 0 ? st.height : 720;
                if (h264Opened && (h264Dec.configuredW() != peerW || h264Dec.configuredH() != peerH)) {
                    h264Dec.close();
                    h264Opened = false;
                    h264LayoutLogged = false;
                    h264EosSent = false;
                    ctrl_refresh();
                }
                if (!h264Opened) {
                    h264Opened = h264Dec.open(peerW, peerH, h264PreferHw);
                    decoderKind = h264Opened ? (h264Dec.isHw() ? 1 : 2) : 0;
                    OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl",
                                 "h264_open=%{public}d hw=%{public}d err=%{public}d w=%{public}d "
                                 "h=%{public}d",
                                 h264Opened ? 1 : 0, h264Dec.isHw() ? 1 : 0, h264Dec.lastError(), peerW,
                                 peerH);
                    if (!h264Opened) {
                        decError = -601;
                    }
                }
                if (h264Opened) {
                    if (!h264Dec.push(packet.data(), static_cast<size_t>(n), pktKey != 0, h264PtsUs)) {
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
            OhH264Decoder::DecodedFrame f;
            const int waitMs = (n == 0 && h264Dec.hasInFlight()) ? 2 : 0;
            if (h264Dec.pop(f, waitMs)) {
                OhH264Decoder::DecodedFrame newer;
                int skipped = 0;
                while (h264Dec.pop(newer, 0)) {
                    f = std::move(newer);
                    ++skipped;
                }
                if (skipped > 0) {
                    decFrames += skipped;
                }
                renderH264Frame(f, scratchRgba, h264LayoutLogged, h264Dec.isHw());
                renderedAny = true;
            }
            if (!h264FallbackDone && h264Dec.needsSwFallback()) {
                const int w = h264Dec.configuredW();
                const int h = h264Dec.configuredH();
                OH_LOG_Print(LOG_APP, LOG_INFO, 0x3301, "HMDeskCtrl", "h264_sw_fallback=1 err=%{public}d",
                             h264Dec.lastError());
                h264Dec.close();
                h264FallbackDone = true;
                h264PreferHw = false;
                h264LayoutLogged = false;
                h264Opened = h264Dec.open(w, h, false);
                decoderKind = h264Opened ? 2 : 0;
                if (!h264Opened) {
                    decError = -601;
                } else {
                    decError = 0;
                    ctrl_refresh();
                }
            }
            if (ctrl_status().phase >= 6 && ctrl_pending_video() == 0 && !h264EosSent) {
                h264Dec.pushEos();
                h264EosSent = true;
                const auto eosDeadline = Clock::now() + std::chrono::milliseconds(300);
                while (!h264Dec.isEos() && Clock::now() < eosDeadline) {
                    if (h264Dec.pop(f, 20)) {
                        renderH264Frame(f, scratchRgba, h264LayoutLogged, h264Dec.isHw());
                    }
                }
                while (h264Dec.pop(f, 0)) {
                    renderH264Frame(f, scratchRgba, h264LayoutLogged, h264Dec.isHw());
                }
            }
        }
        if (n == 0 && !renderedAny) {
            ctrl_wait_video((h264Opened && h264Dec.hasInFlight()) ? 1 : 12);
        }
    }

    h264Dec.close();
    if (vpxOk) {
        vpx_codec_destroy(&ctx);
    }
}

void resetStats() {
    decoderKind = 0;
    decFrames = 0;
    decError = 0;
    frameW = 0;
    frameH = 0;
    previewW = 0;
    previewH = 0;
    frameSeq = 0;
    {
        std::lock_guard<std::mutex> lock(frameLock);
        latestRgba.clear();
    }
}

void stopAll() {
    running = false;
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
    decoderPref = pref;
    const int rc = ctrl_connect(method, address.c_str(), relay.c_str(), key.c_str(), peerId.c_str(),
                                password.c_str(), selector.c_str(), pref, readOnly, clipEnabled);
    if (rc != 0) {
        return num(env, rc);
    }
    running = true;
    decoderThread = std::thread(decodeLoop);
    return num(env, 0);
}

napi_value Disconnect(napi_env env, napi_callback_info) {
    stopAll();
    return nil(env);
}

napi_value Status(napi_env env, napi_callback_info) {
    const CtrlStatus s = ctrl_status();
    napi_value obj = nullptr;
    napi_create_object(env, &obj);
    auto put = [&](const char* name, double val) { napi_set_named_property(env, obj, name, num(env, val)); };
    const int w = frameW.load() > 0 ? frameW.load() : s.width;
    const int h = frameH.load() > 0 ? frameH.load() : s.height;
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
    put("dec", decFrames.load());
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
    put("frameSeq", frameSeq.load());
    put("previewW", previewW.load());
    put("previewH", previewH.load());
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

napi_value ReadFrame(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    std::lock_guard<std::mutex> lock(frameLock);
    const int pw = previewW.load();
    const int ph = previewH.load();
    const size_t expected = static_cast<size_t>(pw) * ph * 4;
    if (pw <= 0 || ph <= 0 || frameSeq.load() <= 0 || latestRgba.size() != expected) {
        return nil(env);
    }
    if (argc >= 1) {
        bool isBuf = false;
        if (napi_is_arraybuffer(env, args[0], &isBuf) == napi_ok && isBuf) {
            void* reuseData = nullptr;
            size_t reuseLen = 0;
            if (napi_get_arraybuffer_info(env, args[0], &reuseData, &reuseLen) == napi_ok &&
                reuseData && reuseLen == expected) {
                std::memcpy(reuseData, latestRgba.data(), expected);
                return args[0];
            }
        }
    }
    void* data = nullptr;
    napi_value buf = nullptr;
    if (napi_create_arraybuffer(env, expected, &data, &buf) != napi_ok || !data) {
        return nil(env);
    }
    std::memcpy(data, latestRgba.data(), expected);
    return buf;
}

napi_value Refresh(napi_env env, napi_callback_info) {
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
