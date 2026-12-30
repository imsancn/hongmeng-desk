// SPDX-License-Identifier: AGPL-3.0-only
// Native compile/unit tests for T07 SurfaceRenderer lifecycle, viewport content-rect
// coordinate mapping, and RenderOutputBuffer vs FreeOutputBuffer single-dispose semantics.
#include "../../ohos/entry/src/main/cpp/controller/surface_renderer.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

struct MockWindowEnv {
    static inline int32_t nextHandle = 1;
    static inline int createCalls = 0;
    static inline int destroyCalls = 0;
    static inline bool failCreate = false;
    static inline std::vector<OHNativeWindow*> destroyed;

    static void reset() {
        nextHandle = 1;
        createCalls = 0;
        destroyCalls = 0;
        failCreate = false;
        destroyed.clear();
    }

    static int32_t create(uint64_t surfaceId, OHNativeWindow** out) {
        ++createCalls;
        if (failCreate || surfaceId == 0 || !out) {
            return -17;
        }
        const auto id = static_cast<uintptr_t>(nextHandle++);
        *out = reinterpret_cast<OHNativeWindow*>(id);
        return 0;
    }

    static void destroy(OHNativeWindow* win) {
        ++destroyCalls;
        destroyed.push_back(win);
    }

    static hm_ctrl::SurfaceRenderer::WindowOps ops() {
        return hm_ctrl::SurfaceRenderer::WindowOps{&create, &destroy};
    }
};

bool approx(double a, double b, double eps = 1e-6) {
    return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
    using namespace hm_ctrl;

    // 1. Default render path constants and parseSurfaceId validation.
    {
        static_assert(kRenderPathPixelMap == 0);
        static_assert(kRenderPathDecoderSurface == 1);
        uint64_t id = 0;
        assert(!parseSurfaceId(nullptr, id));
        assert(!parseSurfaceId("", id));
        assert(!parseSurfaceId("0", id));
        assert(!parseSurfaceId("000", id));
        assert(!parseSurfaceId("-1", id));
        assert(!parseSurfaceId(" 123", id));
        assert(!parseSurfaceId("123a", id));
        assert(!parseSurfaceId("999999999999999999999999999", id));
        assert(parseSurfaceId("4294967299", id) && id == 4294967299ULL);
    }

    // 2. SurfaceRenderer generation lifecycle, zero-size rejection, stale detach.
    {
        MockWindowEnv::reset();
        SurfaceRenderer sr(MockWindowEnv::ops());
        assert(!sr.state().attached);
        assert(sr.state().gen == 0);
        assert(!sr.acquireWindow());

        // Reject zero/negative/oversized dimensions and zero surfaceId without creating window.
        assert(!sr.attach(0, 1280, 720));
        assert(!sr.attach(101, 0, 720));
        assert(!sr.attach(101, 1280, 0));
        assert(!sr.attach(101, -10, 720));
        assert(!sr.attach(101, 1280, kMaxSurfaceDim + 1));
        assert(MockWindowEnv::createCalls == 0);

        // Attach valid surface.
        uint64_t g1 = 0;
        bool replaced = false;
        assert(sr.attach(101, 1280, 720, &g1, &replaced));
        assert(g1 == 1 && replaced);
        assert(sr.isCurrent(g1));
        assert(MockWindowEnv::createCalls == 1 && MockWindowEnv::destroyCalls == 0);

        // Resize same surfaceId keeps same generation and window handle.
        uint64_t g1Resize = 0;
        bool replacedResize = true;
        assert(sr.attach(101, 1920, 1080, &g1Resize, &replacedResize));
        assert(g1Resize == g1 && !replacedResize);
        assert(sr.state().width == 1920 && sr.state().height == 1080);
        assert(MockWindowEnv::createCalls == 1 && MockWindowEnv::destroyCalls == 0);

        // Decoder lease keeps old handle alive across surface replacement.
        uint64_t leaseGen = 0;
        int32_t leaseW = 0, leaseH = 0;
        auto lease1 = sr.acquireWindow(&leaseGen, &leaseW, &leaseH);
        assert(lease1 && leaseGen == g1 && leaseW == 1920 && leaseH == 1080);

        uint64_t g2 = 0;
        assert(sr.attach(202, 1600, 900, &g2, &replaced));
        assert(g2 > g1 && replaced);
        assert(!sr.isCurrent(g1));
        assert(sr.isCurrent(g2));
        assert(MockWindowEnv::destroyCalls == 0); // old handle held by lease1
        lease1.reset();
        assert(MockWindowEnv::destroyCalls == 1); // old handle freed only after last ref dropped

        // Stale detach must be rejected and leave g2 intact.
        assert(!sr.detach(g1));
        assert(sr.isCurrent(g2));
        assert(MockWindowEnv::destroyCalls == 1);

        // Attach failure detaches current window cleanly and reports false.
        MockWindowEnv::failCreate = true;
        assert(!sr.attach(303, 1280, 720));
        assert(!sr.state().attached);
        assert(!sr.isCurrent(g2));
        assert(MockWindowEnv::destroyCalls == 2);
        assert(sr.lastError() == -17);
    }

    // 3. Shared viewport content-rect coordinate mapping.
    {
        // Invalid inputs.
        assert(!computeContentRect(0, 720, 1920, 1080).valid());
        assert(!computeContentRect(1280, 720, 0, 1080).valid());
        assert(!mapViewportToRemote(10, 10, 0, 720, 1920, 1080).valid);

        // 1080p in exact 16:9 viewport (1920x1080).
        const auto r1 = computeContentRect(1920, 1080, 1920, 1080);
        assert(r1.valid() && approx(r1.x, 0.0) && approx(r1.y, 0.0) && approx(r1.w, 1920.0) &&
               approx(r1.h, 1080.0));
        const auto p1c = mapViewportToRemote(960, 540, 1920, 1080, 1920, 1080);
        assert(p1c.valid && p1c.x == 960 && p1c.y == 540);
        const auto p1e = mapViewportToRemote(1920, 1080, 1920, 1080, 1920, 1080);
        assert(p1e.valid && p1e.x == 1919 && p1e.y == 1079);

        // Letterboxed narrow window: 1920x1080 stream in 800x1000 viewport.
        // scale = 800/1920, drawH = 450, offY = 275.
        const auto r2 = computeContentRect(800, 1000, 1920, 1080);
        assert(r2.valid() && approx(r2.x, 0.0) && approx(r2.w, 800.0) && approx(r2.h, 450.0) &&
               approx(r2.y, 275.0));
        assert(!mapViewportToRemote(400, 100, 800, 1000, 1920, 1080).valid); // top letterbox bar
        assert(!mapViewportToRemote(400, 900, 800, 1000, 1920, 1080).valid); // bottom letterbox bar
        const auto p2Top = mapViewportToRemote(0, 275, 800, 1000, 1920, 1080);
        assert(p2Top.valid && p2Top.x == 0 && p2Top.y == 0);
        const auto p2Mid = mapViewportToRemote(400, 500, 800, 1000, 1920, 1080);
        assert(p2Mid.valid && p2Mid.x == 960 && p2Mid.y == 540);

        // Pillarbox ultrawide window: 1920x1080 stream in 2560x720 viewport.
        // drawW = 1280, offX = 640.
        const auto r3 = computeContentRect(2560, 720, 1920, 1080);
        assert(r3.valid() && approx(r3.x, 640.0) && approx(r3.w, 1280.0) && approx(r3.h, 720.0));
        assert(!mapViewportToRemote(100, 360, 2560, 720, 1920, 1080).valid);  // left bar
        assert(!mapViewportToRemote(2400, 360, 2560, 720, 1920, 1080).valid); // right bar

        // 4K stream (3840x2160) in 1920x1080 viewport.
        const auto p4k = mapViewportToRemote(960, 540, 1920, 1080, 3840, 2160);
        assert(p4k.valid && p4k.x == 1920 && p4k.y == 1080);

        // 150% DPI logical viewport: 1920x1080 stream in 1280x720 vp.
        const auto r150 = computeContentRect(1280, 720, 1920, 1080);
        assert(r150.valid() && approx(r150.scale, 1280.0 / 1920.0));
        const auto p150 = mapViewportToRemote(640, 360, 1280, 720, 1920, 1080);
        assert(p150.valid && p150.x == 960 && p150.y == 540);
    }

    // 4. Single-dispose state machine (RenderOutputBuffer vs FreeOutputBuffer).
    {
        uint64_t decoded = 0;
        uint64_t rendered = 0;
        uint64_t freed = 0;
        uint64_t skipped = 0;
        uint64_t eosSeen = 0;

        auto dispatch = [&](const SurfaceOutputDecision& d) {
            if (d.setEos) {
                ++eosSeen;
            }
            if (d.countDecoded) {
                ++decoded;
            }
            if (d.countSkipped) {
                ++skipped;
            }
            if (d.action == OutputDispose::Render) {
                ++rendered;
            } else {
                ++freed;
            }
        };

        // Normal surface frame (no attr.size check required).
        const auto dNormal = decideSurfaceOutput(true, true, false, false, false, false, true, false);
        assert(dNormal.action == OutputDispose::Render && dNormal.countDecoded && dNormal.countPublished &&
               !dNormal.countSkipped);
        dispatch(dNormal);

        // Actively skipped frame: Free, countDecoded + countSkipped, NOT published.
        const auto dSkip = decideSurfaceOutput(true, true, false, false, false, false, true, true);
        assert(dSkip.action == OutputDispose::Free && dSkip.countDecoded && !dSkip.countPublished &&
               dSkip.countSkipped);
        dispatch(dSkip);

        // EOS: Free + setEos.
        const auto dEos = decideSurfaceOutput(true, true, true, false, false, false, true, false);
        assert(dEos.action == OutputDispose::Free && dEos.setEos && !dEos.countDecoded);
        dispatch(dEos);

        // Codec config data (CSD): Free, not decoded.
        const auto dCsd = decideSurfaceOutput(true, true, false, true, false, false, true, false);
        assert(dCsd.action == OutputDispose::Free && !dCsd.countDecoded);
        dispatch(dCsd);

        // Closing / stale generation / inactive surface / null buffer / bad attr: all Free.
        dispatch(decideSurfaceOutput(true, true, false, false, true, false, true, false));
        dispatch(decideSurfaceOutput(true, true, false, false, false, true, true, false));
        dispatch(decideSurfaceOutput(true, true, false, false, false, false, false, false));
        dispatch(decideSurfaceOutput(false, false, false, false, false, false, true, false));
        dispatch(decideSurfaceOutput(true, false, false, false, false, false, true, false));

        assert(rendered == 1);
        assert(skipped == 1);
        assert(decoded == 2);
        assert(decoded == rendered + skipped);
        assert(freed == 8);
        assert(rendered + freed == 9);
        assert(eosSeen == 1);
    }

    // 5. R4: RenderPathState preserves requested path across fallbacks and deactivation.
    {
        RenderPathState rp(kRenderPathPixelMap);
        assert(rp.requested() == kRenderPathPixelMap);
        assert(rp.active() == kRenderPathPixelMap);
        assert(rp.fallback() == RenderFallbackReason::None);

        assert(!rp.setRequested(99));
        assert(rp.fallback() == RenderFallbackReason::InvalidRequested);

        assert(rp.setRequested(kRenderPathDecoderSurface));
        assert(rp.requested() == kRenderPathDecoderSurface);
        assert(rp.active() == kRenderPathPixelMap);
        assert(rp.fallback() == RenderFallbackReason::None);

        rp.activateSurface();
        assert(rp.requested() == kRenderPathDecoderSurface);
        assert(rp.active() == kRenderPathDecoderSurface);

        // Open/runtime fallback switches active to PixelMap while preserving requested=DecoderSurface.
        rp.fallbackToPixelMap(RenderFallbackReason::DecoderOpenFailed);
        assert(rp.requested() == kRenderPathDecoderSurface);
        assert(rp.active() == kRenderPathPixelMap);
        assert(rp.fallback() == RenderFallbackReason::DecoderOpenFailed);

        // Subsequent fallback reason does not overwrite the root cause.
        rp.fallbackToPixelMap(RenderFallbackReason::SurfaceDetached);
        assert(rp.fallback() == RenderFallbackReason::DecoderOpenFailed);

        // Reset restores clean requested state.
        rp.reset(kRenderPathDecoderSurface);
        assert(rp.requested() == kRenderPathDecoderSurface);
        assert(rp.active() == kRenderPathPixelMap);
        assert(rp.fallback() == RenderFallbackReason::None);
    }

    return 0;
}
