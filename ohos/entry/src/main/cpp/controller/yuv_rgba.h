// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#if defined(__SSE2__) && !defined(HMDESK_YUV_SCALAR)
#include "yuv_sse2.h"
#endif

namespace yuv_rgba {
inline uint8_t clamp8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Limited-range BT.601 I420 -> packed RGBA8888 (A=255).
inline void i420ToRgba(const uint8_t* __restrict yPlane, int ys, const uint8_t* __restrict uPlane, int us,
                       const uint8_t* __restrict vPlane, int vs, int w, int h, uint8_t* __restrict out) {
    for (int y = 0; y < h; ++y) {
        const uint8_t* yr = yPlane + static_cast<size_t>(y) * ys;
        const uint8_t* ur = uPlane + static_cast<size_t>(y / 2) * us;
        const uint8_t* vr = vPlane + static_cast<size_t>(y / 2) * vs;
        uint8_t* dst = out + static_cast<size_t>(y) * w * 4;
        int x = 0;
#if defined(__SSE2__) && !defined(HMDESK_YUV_SCALAR)
        x = detail::i420Row<false>(yr, ur, vr, w, dst);
#endif
        for (; x + 1 < w; x += 2) {
            const int d = static_cast<int>(ur[x / 2]) - 128;
            const int e = static_cast<int>(vr[x / 2]) - 128;
            const int rOff = 409 * e + 128;
            const int gOff = -100 * d - 208 * e + 128;
            const int bOff = 516 * d + 128;

            const int yTerm0 = 298 * (static_cast<int>(yr[x]) - 16);
            dst[x * 4 + 0] = clamp8((yTerm0 + rOff) >> 8);
            dst[x * 4 + 1] = clamp8((yTerm0 + gOff) >> 8);
            dst[x * 4 + 2] = clamp8((yTerm0 + bOff) >> 8);
            dst[x * 4 + 3] = 255;

            const int yTerm1 = 298 * (static_cast<int>(yr[x + 1]) - 16);
            dst[x * 4 + 4] = clamp8((yTerm1 + rOff) >> 8);
            dst[x * 4 + 5] = clamp8((yTerm1 + gOff) >> 8);
            dst[x * 4 + 6] = clamp8((yTerm1 + bOff) >> 8);
            dst[x * 4 + 7] = 255;
        }
        if (x < w) {
            const int d = static_cast<int>(ur[x / 2]) - 128;
            const int e = static_cast<int>(vr[x / 2]) - 128;
            const int yTerm = 298 * (static_cast<int>(yr[x]) - 16);
            dst[x * 4 + 0] = clamp8((yTerm + 409 * e + 128) >> 8);
            dst[x * 4 + 1] = clamp8((yTerm - 100 * d - 208 * e + 128) >> 8);
            dst[x * 4 + 2] = clamp8((yTerm + 516 * d + 128) >> 8);
            dst[x * 4 + 3] = 255;
        }
    }
}

// 2x downsampled limited-range BT.601 I420 -> packed RGBA8888 (A=255).
inline void i420ToRgbaHalf(const uint8_t* yPlane, int ys, const uint8_t* uPlane, int us,
                           const uint8_t* vPlane, int vs, int srcW, int srcH, uint8_t* out) {
    const int pw = srcW / 2;
    const int ph = srcH / 2;
    for (int y = 0; y < ph; ++y) {
        const uint8_t* yr = yPlane + static_cast<size_t>(y * 2) * ys;
        const uint8_t* ur = uPlane + static_cast<size_t>(y) * us;
        const uint8_t* vr = vPlane + static_cast<size_t>(y) * vs;
        uint8_t* dst = out + static_cast<size_t>(y) * pw * 4;
        int x = 0;
#if defined(__SSE2__) && !defined(HMDESK_YUV_SCALAR)
        x = detail::i420Row<true>(yr, ur, vr, pw, dst);
#endif
        for (; x < pw; ++x) {
            const int c = static_cast<int>(yr[x * 2]) - 16;
            const int d = static_cast<int>(ur[x]) - 128;
            const int e = static_cast<int>(vr[x]) - 128;
            const int yTerm = 298 * c;
            dst[x * 4 + 0] = clamp8((yTerm + 409 * e + 128) >> 8);
            dst[x * 4 + 1] = clamp8((yTerm - 100 * d - 208 * e + 128) >> 8);
            dst[x * 4 + 2] = clamp8((yTerm + 516 * d + 128) >> 8);
            dst[x * 4 + 3] = 255;
        }
    }
}

// Limited-range BT.601 NV12 (or NV21 when swapUv=true) -> packed RGBA8888 (A=255).
inline void nv12ToRgba(const uint8_t* __restrict yPlane, int ys, const uint8_t* __restrict uvPlane, int uvs,
                       int w, int h, uint8_t* __restrict out, bool swapUv = false) {
    for (int y = 0; y < h; ++y) {
        const uint8_t* yr = yPlane + static_cast<size_t>(y) * ys;
        const uint8_t* uvr = uvPlane + static_cast<size_t>(y / 2) * uvs;
        uint8_t* dst = out + static_cast<size_t>(y) * w * 4;
        int x = 0;
#if defined(__SSE2__) && !defined(HMDESK_YUV_SCALAR)
        x = detail::nvRow<false>(yr, uvr, w, dst, swapUv);
#endif
        for (; x + 1 < w; x += 2) {
            const int d = static_cast<int>(uvr[swapUv ? (x + 1) : x]) - 128;
            const int e = static_cast<int>(uvr[swapUv ? x : (x + 1)]) - 128;
            const int rOff = 409 * e + 128;
            const int gOff = -100 * d - 208 * e + 128;
            const int bOff = 516 * d + 128;

            const int yTerm0 = 298 * (static_cast<int>(yr[x]) - 16);
            dst[x * 4 + 0] = clamp8((yTerm0 + rOff) >> 8);
            dst[x * 4 + 1] = clamp8((yTerm0 + gOff) >> 8);
            dst[x * 4 + 2] = clamp8((yTerm0 + bOff) >> 8);
            dst[x * 4 + 3] = 255;

            const int yTerm1 = 298 * (static_cast<int>(yr[x + 1]) - 16);
            dst[x * 4 + 4] = clamp8((yTerm1 + rOff) >> 8);
            dst[x * 4 + 5] = clamp8((yTerm1 + gOff) >> 8);
            dst[x * 4 + 6] = clamp8((yTerm1 + bOff) >> 8);
            dst[x * 4 + 7] = 255;
        }
        if (x < w) {
            const int ui = (x & ~1);
            const int d = static_cast<int>(uvr[swapUv ? (ui + 1) : ui]) - 128;
            const int e = static_cast<int>(uvr[swapUv ? ui : (ui + 1)]) - 128;
            const int yTerm = 298 * (static_cast<int>(yr[x]) - 16);
            dst[x * 4 + 0] = clamp8((yTerm + 409 * e + 128) >> 8);
            dst[x * 4 + 1] = clamp8((yTerm - 100 * d - 208 * e + 128) >> 8);
            dst[x * 4 + 2] = clamp8((yTerm + 516 * d + 128) >> 8);
            dst[x * 4 + 3] = 255;
        }
    }
}

// 2x downsampled limited-range BT.601 NV12/NV21 -> packed RGBA8888 (A=255).
inline void nv12ToRgbaHalf(const uint8_t* yPlane, int ys, const uint8_t* uvPlane, int uvs,
                           int srcW, int srcH, uint8_t* out, bool swapUv = false) {
    const int pw = srcW / 2;
    const int ph = srcH / 2;
    for (int y = 0; y < ph; ++y) {
        const uint8_t* yr = yPlane + static_cast<size_t>(y * 2) * ys;
        const uint8_t* uvr = uvPlane + static_cast<size_t>(y) * uvs;
        uint8_t* dst = out + static_cast<size_t>(y) * pw * 4;
        int x = 0;
#if defined(__SSE2__) && !defined(HMDESK_YUV_SCALAR)
        x = detail::nvRow<true>(yr, uvr, pw, dst, swapUv);
#endif
        for (; x < pw; ++x) {
            const int ui = x * 2;
            const int c = static_cast<int>(yr[x * 2]) - 16;
            const int d = static_cast<int>(uvr[swapUv ? (ui + 1) : ui]) - 128;
            const int e = static_cast<int>(uvr[swapUv ? ui : (ui + 1)]) - 128;
            const int yTerm = 298 * c;
            dst[x * 4 + 0] = clamp8((yTerm + 409 * e + 128) >> 8);
            dst[x * 4 + 1] = clamp8((yTerm - 100 * d - 208 * e + 128) >> 8);
            dst[x * 4 + 2] = clamp8((yTerm + 516 * d + 128) >> 8);
            dst[x * 4 + 3] = 255;
        }
    }
}
} // namespace yuv_rgba
