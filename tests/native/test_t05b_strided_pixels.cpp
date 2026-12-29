// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T05b strided RGBA/BGRA -> NV12 & I420 and Nv12Pool bounds validation.
#include "../../ohos/entry/src/main/cpp/host/pixels.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

static std::vector<uint8_t> makePattern(int w, int h, size_t strideBytes) {
    std::vector<uint8_t> buf(strideBytes * static_cast<size_t>(h), 0xAA);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = buf.data() + static_cast<size_t>(y) * strideBytes;
        for (int x = 0; x < w; ++x) {
            row[x * 4 + 0] = static_cast<uint8_t>((x * 7 + y * 3) & 0xFF);
            row[x * 4 + 1] = static_cast<uint8_t>((x * 5 + y * 11) & 0xFF);
            row[x * 4 + 2] = static_cast<uint8_t>((x * 13 + y * 2) & 0xFF);
            row[x * 4 + 3] = 255;
        }
    }
    return buf;
}

int main() {
    // 1. Even dimensions with padded source stride & padded destination stride/sliceH (RGBA & BGRA).
    {
        constexpr int w = 128;
        constexpr int h = 72;
        constexpr size_t packedStride = static_cast<size_t>(w) * 4;
        constexpr size_t paddedStride = packedStride + 256;
        constexpr int dstStride = 192;
        constexpr int dstSliceH = 80;
        const size_t dstSize =
            static_cast<size_t>(dstStride) * dstSliceH + static_cast<size_t>(dstStride) * (h / 2);

        const auto packed = makePattern(w, h, packedStride);
        const auto strided = makePattern(w, h, paddedStride);
        pixels::Nv12Pool pool;

        for (bool bgra : {false, true}) {
            std::vector<uint8_t> ref(dstSize, 0x11);
            std::vector<uint8_t> gotSeq(dstSize, 0x11);
            std::vector<uint8_t> gotPool(dstSize, 0x11);
            assert(pixels::nv12(packed.data(), w, h, packedStride, bgra, ref.data(), dstStride, dstSliceH,
                                ref.size()));
            assert(pixels::nv12(strided.data(), w, h, paddedStride, bgra, gotSeq.data(), dstStride,
                                dstSliceH, gotSeq.size()));
            assert(pool.convert(strided.data(), w, h, paddedStride, bgra, gotPool.data(), dstStride,
                                dstSliceH, gotPool.size()));
            assert(ref == gotSeq);
            assert(ref == gotPool);
        }
    }

    // 2. Odd dimensions (65x65) safe fallback equality.
    {
        constexpr int w = 65;
        constexpr int h = 65;
        constexpr size_t packedStride = static_cast<size_t>(w) * 4;
        constexpr size_t paddedStride = packedStride + 124;
        constexpr int dstStride = 80;
        constexpr int dstSliceH = 68;
        const size_t dstSize =
            static_cast<size_t>(dstStride) * dstSliceH + static_cast<size_t>(dstStride) * ((h + 1) / 2);
        const auto packed = makePattern(w, h, packedStride);
        const auto strided = makePattern(w, h, paddedStride);
        std::vector<uint8_t> ref(dstSize, 0);
        std::vector<uint8_t> got(dstSize, 0);
        assert(pixels::nv12(packed.data(), w, h, packedStride, true, ref.data(), dstStride, dstSliceH,
                            ref.size()));
        assert(pixels::nv12(strided.data(), w, h, paddedStride, true, got.data(), dstStride, dstSliceH,
                            got.size()));
        assert(ref == got);
    }

    // 3. Strided I420 equality.
    {
        constexpr int w = 64;
        constexpr int h = 64;
        constexpr size_t packedStride = static_cast<size_t>(w) * 4;
        constexpr size_t paddedStride = packedStride + 128;
        const auto packed = makePattern(w, h, packedStride);
        const auto strided = makePattern(w, h, paddedStride);
        std::vector<uint8_t> y1(w * h), u1((w / 2) * (h / 2)), v1((w / 2) * (h / 2));
        std::vector<uint8_t> y2(w * h), u2((w / 2) * (h / 2)), v2((w / 2) * (h / 2));
        uint8_t* p1[3] = {y1.data(), u1.data(), v1.data()};
        uint8_t* p2[3] = {y2.data(), u2.data(), v2.data()};
        const int s[3] = {w, w / 2, w / 2};
        assert(pixels::i420(packed.data(), w, h, packedStride, false, p1, s));
        assert(pixels::i420(strided.data(), w, h, paddedStride, false, p2, s));
        assert(y1 == y2 && u1 == u2 && v1 == v2);
    }

    // 4. Invalid stride, overflow, and under-capacity destination rejection.
    {
        std::vector<uint8_t> src(64 * 64 * 4, 0);
        std::vector<uint8_t> dst(64 * 64 * 2, 0);
        assert(!pixels::nv12(src.data(), 64, 64, 60 * 4, false, dst.data(), 64, 64, dst.size()));
        assert(!pixels::nv12(src.data(), 64, 64, 70000, false, dst.data(), 64, 64, dst.size()));
        assert(!pixels::nv12(src.data(), 64, 64, 64 * 4, false, dst.data(), 64, 64, 100));
        assert(!pixels::nv12(nullptr, 64, 64, 64 * 4, false, dst.data(), 64, 64, dst.size()));
    }

    return 0;
}
