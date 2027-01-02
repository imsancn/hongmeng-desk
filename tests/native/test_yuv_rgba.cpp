// SPDX-License-Identifier: AGPL-3.0-only
// Build twice with -O2, with and without -DHMDESK_YUV_SCALAR. Pass --bench
// to time each branch on the target system (no capture or network needed).
#include "../../ohos/entry/src/main/cpp/controller/yuv_rgba.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using Bytes = std::vector<uint8_t>;
enum class Format { I420, NV12, NV21 };

static void reference(int y, int u, int v, uint8_t* dst) {
    auto rgb = [](int c) { return static_cast<uint8_t>(std::clamp(c / 256, 0, 255)); };
    const int luma = (y - 16) * 298 + 128;
    dst[0] = rgb(luma + 409 * (v - 128));
    dst[1] = rgb(luma - 100 * (u - 128) - 208 * (v - 128));
    dst[2] = rgb(luma + 516 * (u - 128));
    dst[3] = 255;
}

struct Picture {
    int w, h, ys, us, vs, uvs;
    Bytes y, u, v, uv, vu;

    Picture(int width, int height, int pad)
        : w(width), h(height), ys(w + pad), us((w + 1) / 2 + pad),
          vs((w + 1) / 2 + pad * 2), uvs((w + 1) / 2 * 2 + pad),
          y(ys * h + 1), u(us * ((h + 1) / 2) + 2), v(vs * ((h + 1) / 2) + 3),
          uv(uvs * ((h + 1) / 2) + 1), vu(uv.size()) {
        std::mt19937 generator(42 + w + 13 * h);
        for (auto& value : y) value = static_cast<uint8_t>(generator());
        for (int row = 0; row < (h + 1) / 2; ++row) {
            for (int col = 0; col < (w + 1) / 2; ++col) {
                const int i = row * uvs + 2 * col + 1;
                u[2 + row * us + col] = uv[i] = vu[i + 1] = static_cast<uint8_t>(generator());
                v[3 + row * vs + col] = uv[i + 1] = vu[i] = static_cast<uint8_t>(generator());
            }
        }
    }

    void render(Format fmt, bool half, uint8_t* out) const {
        if (fmt == Format::I420) {
            auto fn = half ? yuv_rgba::i420ToRgbaHalf : yuv_rgba::i420ToRgba;
            fn(y.data() + 1, ys, u.data() + 2, us, v.data() + 3, vs, w, h, out);
        } else {
            auto fn = half ? yuv_rgba::nv12ToRgbaHalf : yuv_rgba::nv12ToRgba;
            const bool swap = fmt == Format::NV21;
            fn(y.data() + 1, ys, (swap ? vu : uv).data() + 1, uvs, w, h, out, swap);
        }
    }

    void check(bool half) const {
        const int step = half ? 2 : 1;
        const int pw = w / step;
        Bytes expected(pw * (h / step) * 4 + 38, 0xa5);
        for (int row = 0; row < h / step; ++row) {
            for (int col = 0; col < pw; ++col) {
                const int x = col * step, r = row * step;
                reference(y[1 + r * ys + x], u[2 + r / 2 * us + x / 2], v[3 + r / 2 * vs + x / 2],
                          expected.data() + 3 + (row * pw + col) * 4);
            }
        }
        for (auto format : {Format::I420, Format::NV12, Format::NV21}) {
            Bytes actual(expected.size(), 0xa5);
            render(format, half, actual.data() + 3);
            // Prefix and suffix canaries also detect writes beyond odd tails.
            assert(actual == expected);
        }
    }
};

static void allColors() {
    // Every Y/U/V triple exactly once in the shared conversion kernel.
    Picture pic(512, 512, 0);
    Bytes out(256 * 256 * 4);
    for (int i = 0; i < 65536; ++i) {
        pic.u[2 + i] = static_cast<uint8_t>(i);
        pic.v[3 + i] = static_cast<uint8_t>(i >> 8);
    }
    for (int y = 0; y < 256; ++y) {
        std::fill(pic.y.begin(), pic.y.end(), y);
        pic.render(Format::I420, true, out.data());
        for (int i = 0; i < 65536; ++i) {
            uint8_t pixel[4];
            reference(y, i & 255, i >> 8, pixel);
            assert(std::memcmp(pixel, out.data() + 4 * i, 4) == 0);
        }
    }
}

static void bench(int w, int h, bool half) {
    using Clock = std::chrono::steady_clock;
    Picture pic(w, h, 0);
    Bytes out((w / (half ? 2 : 1)) * (h / (half ? 2 : 1)) * 4);
    for (auto format : {Format::I420, Format::NV12, Format::NV21}) {
        const char* name = format == Format::I420 ? "I420" : format == Format::NV12 ? "NV12" : "NV21";
        std::array<double, 9> samples{};
        for (int i = 0; i < 3; ++i) pic.render(format, half, out.data());
        for (auto& us : samples) {
            auto start = Clock::now();
            for (int repeat = 0; repeat < 5; ++repeat) {
                pic.render(format, half, out.data());
                // Keep every output observable without charging for checksum time.
                std::atomic_signal_fence(std::memory_order_seq_cst);
            }
            us = std::chrono::duration<double, std::micro>(Clock::now() - start).count() / 5;
        }
        std::sort(samples.begin(), samples.end());
        uint64_t sum = 0;
        for (auto value : out) sum += value;
        std::printf("%s %dx%d %s median_us=%.1f check=%llu\n", name, w, h, half ? "half" : "full",
                    samples[4], static_cast<unsigned long long>(sum));
    }
}

int main(int argc, char** argv) {
    for (int w = 1; w <= 69; ++w) {
        for (int h : {1, 2, 3, 7, 16, 31}) {
            for (int pad : {0, 3, 15}) {
                Picture pic(w, h, pad);
                pic.check(false);
                pic.check(true);
            }
        }
    }
    Picture(1919, 1079, 1).check(false);
    Picture(3841, 2161, 7).check(true);
    allColors();
    std::puts("PASS all 16777216 YUV triples, I420/NV12/NV21 odd tails, unaligned strides and half previews");
    if (argc == 2 && std::strcmp(argv[1], "--bench") == 0) {
        bench(1920, 1080, false);
        bench(3840, 2160, true);
    }
}
