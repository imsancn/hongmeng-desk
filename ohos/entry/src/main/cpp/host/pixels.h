// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#ifndef HMDESK_NV12_WAYS
#define HMDESK_NV12_WAYS 4
#endif

namespace pixels {
inline uint8_t clamp8(int x) { return static_cast<uint8_t>(x < 0 ? 0 : (x > 255 ? 255 : x)); }

inline bool validateStridedInput(const uint8_t* src, int width, int height, size_t srcStrideBytes,
                                 size_t& outTotalBytes) {
    if (!src || width <= 0 || height <= 0 || width > 7680 || height > 4320)
        return false;
    const size_t minRow = static_cast<size_t>(width) * 4;
    if (srcStrideBytes < minRow || srcStrideBytes > 65536)
        return false;
    const uint64_t total =
        static_cast<uint64_t>(srcStrideBytes) * static_cast<uint64_t>(height);
    if (total == 0 || total > (1ULL << 30) || total > std::numeric_limits<size_t>::max())
        return false;
    outTotalBytes = static_cast<size_t>(total);
    return true;
}

inline bool validateNv12Dst(const uint8_t* dst, int width, int height, int dstStride, int dstSliceH,
                            size_t dstCapBytes) {
    if (!dst || width <= 0 || height <= 0 || dstStride < width || dstSliceH < height)
        return false;
    const uint64_t yBytes = static_cast<uint64_t>(dstStride) * static_cast<uint64_t>(dstSliceH);
    const uint64_t chromaRows = static_cast<uint64_t>((height + 1) / 2);
    const uint64_t uvBytes = static_cast<uint64_t>(dstStride) * chromaRows;
    if (yBytes > std::numeric_limits<size_t>::max() - uvBytes)
        return false;
    return (yBytes + uvBytes) <= dstCapBytes;
}

// Limited-range BT.601 RGBA/BGRA (row-strided) -> I420.
inline bool i420(const uint8_t* p, int width, int height, size_t srcStrideBytes, bool bgra,
                 uint8_t** planes, const int* strides) {
    size_t srcBytes = 0;
    if (!validateStridedInput(p, width, height, srcStrideBytes, srcBytes) || !planes || !strides ||
        !planes[0] || !planes[1] || !planes[2] || strides[0] < width ||
        strides[1] < (width + 1) / 2 || strides[2] < (width + 1) / 2) {
        return false;
    }
    const int ri = bgra ? 2 : 0;
    const int bi = bgra ? 0 : 2;
    for (int y = 0; y < height; y += 2) {
        for (int x = 0; x < width; x += 2) {
            int sumR = 0, sumG = 0, sumB = 0, n = 0;
            for (int j = y; j < y + 2 && j < height; ++j) {
                const uint8_t* row = p + static_cast<size_t>(j) * srcStrideBytes;
                for (int i = x; i < x + 2 && i < width; ++i) {
                    const uint8_t* px = row + static_cast<size_t>(i) * 4;
                    const int r = px[ri], g = px[1], b = px[bi];
                    planes[0][static_cast<size_t>(j) * strides[0] + i] =
                        clamp8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
                    sumR += r;
                    sumG += g;
                    sumB += b;
                    n++;
                }
            }
            int r = sumR / n, g = sumG / n, b = sumB / n;
            planes[1][static_cast<size_t>(y / 2) * strides[1] + x / 2] =
                clamp8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            planes[2][static_cast<size_t>(y / 2) * strides[2] + x / 2] =
                clamp8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
    return true;
}

// Compatibility overload for tightly-packed inputs.
inline void i420(const uint8_t* p, int width, int height, bool bgra, uint8_t** planes, const int* strides) {
    (void)i420(p, width, height, static_cast<size_t>(width) * 4, bgra, planes, strides);
}

inline void nv12Strip(const uint8_t* p, int width, size_t srcStrideBytes, int yStart, int yEnd, bool bgra,
                      uint8_t* dst, int stride, int sliceH) {
    const int ri = bgra ? 2 : 0;
    const int bi = bgra ? 0 : 2;
    uint8_t* yPlane = dst;
    uint8_t* uvPlane = dst + static_cast<size_t>(stride) * sliceH;
    for (int y = yStart; y < yEnd; y += 2) {
        const uint8_t* r0 = p + static_cast<size_t>(y) * srcStrideBytes;
        const uint8_t* r1 = r0 + srcStrideBytes;
        uint8_t* yRow0 = yPlane + static_cast<size_t>(y) * stride;
        uint8_t* yRow1 = yRow0 + stride;
        uint8_t* uvRow = uvPlane + static_cast<size_t>(y >> 1) * stride;
        for (int x = 0; x < width; x += 2) {
            const uint8_t* p00 = r0 + static_cast<size_t>(x) * 4;
            const uint8_t* p01 = p00 + 4;
            const uint8_t* p10 = r1 + static_cast<size_t>(x) * 4;
            const uint8_t* p11 = p10 + 4;
            const int r00 = p00[ri], g00 = p00[1], b00 = p00[bi];
            const int r01 = p01[ri], g01 = p01[1], b01 = p01[bi];
            const int r10 = p10[ri], g10 = p10[1], b10 = p10[bi];
            const int r11 = p11[ri], g11 = p11[1], b11 = p11[bi];
            yRow0[x] = clamp8(((66 * r00 + 129 * g00 + 25 * b00 + 128) >> 8) + 16);
            yRow0[x + 1] = clamp8(((66 * r01 + 129 * g01 + 25 * b01 + 128) >> 8) + 16);
            yRow1[x] = clamp8(((66 * r10 + 129 * g10 + 25 * b10 + 128) >> 8) + 16);
            yRow1[x + 1] = clamp8(((66 * r11 + 129 * g11 + 25 * b11 + 128) >> 8) + 16);
            const int r = (r00 + r01 + r10 + r11) >> 2;
            const int g = (g00 + g01 + g10 + g11) >> 2;
            const int b = (b00 + b01 + b10 + b11) >> 2;
            uvRow[x] = clamp8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            uvRow[x + 1] = clamp8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
}

// Limited-range BT.601 RGBA/BGRA (row-strided) -> NV12 (Y [0..height), interleaved UV at stride * sliceH).
inline bool nv12(const uint8_t* p, int width, int height, size_t srcStrideBytes, bool bgra, uint8_t* dst,
                 int stride, int sliceH, size_t dstCapBytes) {
    size_t srcBytes = 0;
    if (!validateStridedInput(p, width, height, srcStrideBytes, srcBytes) ||
        !validateNv12Dst(dst, width, height, stride, sliceH, dstCapBytes)) {
        return false;
    }
    if ((width & 1) == 0 && (height & 1) == 0) {
        nv12Strip(p, width, srcStrideBytes, 0, height, bgra, dst, stride, sliceH);
        return true;
    }
    const int ri = bgra ? 2 : 0;
    const int bi = bgra ? 0 : 2;
    uint8_t* yPlane = dst;
    uint8_t* uvPlane = dst + static_cast<size_t>(stride) * sliceH;
    for (int y = 0; y < height; y += 2) {
        for (int x = 0; x < width; x += 2) {
            int sumR = 0, sumG = 0, sumB = 0, n = 0;
            for (int j = y; j < y + 2 && j < height; ++j) {
                const uint8_t* row = p + static_cast<size_t>(j) * srcStrideBytes;
                for (int i = x; i < x + 2 && i < width; ++i) {
                    const uint8_t* px = row + static_cast<size_t>(i) * 4;
                    const int r = px[ri], g = px[1], b = px[bi];
                    yPlane[static_cast<size_t>(j) * stride + i] =
                        clamp8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
                    sumR += r;
                    sumG += g;
                    sumB += b;
                    n++;
                }
            }
            const int r = sumR / n, g = sumG / n, b = sumB / n;
            const size_t uvIdx = static_cast<size_t>(y / 2) * stride + static_cast<size_t>(x & ~1);
            uvPlane[uvIdx] = clamp8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            uvPlane[uvIdx + 1] = clamp8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
    return true;
}

// Configurable 1 / 2 / 4-way parallel strided RGBA/BGRA -> NV12 converter.
class Nv12Pool {
  public:
    static constexpr int kTotalWays = (HMDESK_NV12_WAYS <= 1) ? 1 : ((HMDESK_NV12_WAYS == 2) ? 2 : 4);
    static constexpr int kWorkers = kTotalWays - 1;

    Nv12Pool() {
        workers_.reserve(kWorkers);
        for (int i = 0; i < kWorkers; ++i) {
            workers_.emplace_back([this, i]() { runWorker(i); });
        }
    }
    ~Nv12Pool() {
        if (workers_.empty())
            return;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            stop_ = true;
            ++gen_;
        }
        cvStart_.notify_all();
        for (auto& w : workers_) {
            if (w.joinable())
                w.join();
        }
    }
    Nv12Pool(const Nv12Pool&) = delete;
    Nv12Pool& operator=(const Nv12Pool&) = delete;

    bool convert(const uint8_t* p, int w, int h, size_t srcStrideBytes, bool bgra, uint8_t* dst, int stride,
                 int sliceH, size_t dstCapBytes) {
        size_t srcBytes = 0;
        if (!validateStridedInput(p, w, h, srcStrideBytes, srcBytes) ||
            !validateNv12Dst(dst, w, h, stride, sliceH, dstCapBytes)) {
            return false;
        }
        if ((w & 1) != 0 || (h & 1) != 0 || h < 64 || kWorkers == 0) {
            return nv12(p, w, h, srcStrideBytes, bgra, dst, stride, sliceH, dstCapBytes);
        }
        const int bands = kTotalWays;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            src_ = p;
            dst_ = dst;
            w_ = w;
            h_ = h;
            srcStrideBytes_ = srcStrideBytes;
            stride_ = stride;
            sliceH_ = sliceH;
            bgra_ = bgra;
            remaining_ = kWorkers;
            ++gen_;
        }
        cvStart_.notify_all();
        // Caller converts the last band.
        const int y0 = ((h * (bands - 1)) / bands) & ~1;
        nv12Strip(p, w, srcStrideBytes, y0, h, bgra, dst, stride, sliceH);
        {
            std::unique_lock<std::mutex> lock(mtx_);
            cvDone_.wait(lock, [this]() { return remaining_ == 0; });
            // Clear raw pointers before returning so no worker can retain a mapped buffer address.
            src_ = nullptr;
            dst_ = nullptr;
        }
        return true;
    }

  private:
    void runWorker(int idx) {
        uint64_t seen = 0;
        const int bands = kTotalWays;
        for (;;) {
            const uint8_t* p = nullptr;
            uint8_t* dst = nullptr;
            int w = 0, h = 0, stride = 0, sliceH = 0;
            size_t srcStrideBytes = 0;
            bool bgra = false;
            {
                std::unique_lock<std::mutex> lock(mtx_);
                cvStart_.wait(lock, [this, seen]() { return stop_ || gen_ != seen; });
                if (stop_)
                    return;
                seen = gen_;
                p = src_;
                dst = dst_;
                w = w_;
                h = h_;
                srcStrideBytes = srcStrideBytes_;
                stride = stride_;
                sliceH = sliceH_;
                bgra = bgra_;
            }
            const int y0 = ((h * idx) / bands) & ~1;
            const int y1 = ((h * (idx + 1)) / bands) & ~1;
            nv12Strip(p, w, srcStrideBytes, y0, y1, bgra, dst, stride, sliceH);
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (--remaining_ == 0)
                    cvDone_.notify_one();
            }
        }
    }

    std::mutex mtx_;
    std::condition_variable cvStart_;
    std::condition_variable cvDone_;
    std::vector<std::thread> workers_;
    bool stop_ = false;
    uint64_t gen_ = 0;
    int remaining_ = 0;
    const uint8_t* src_ = nullptr;
    uint8_t* dst_ = nullptr;
    int w_ = 0, h_ = 0, stride_ = 0, sliceH_ = 0;
    size_t srcStrideBytes_ = 0;
    bool bgra_ = false;
};

} // namespace pixels
