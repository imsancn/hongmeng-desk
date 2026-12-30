// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T09a (BitrateCtrl) and T09b (IdleThrottle).
#include "../../ohos/entry/src/main/cpp/host/bitrate_ctrl.h"
#include "../../ohos/entry/src/main/cpp/host/idle_throttle.h"
#include "../../ohos/entry/src/main/cpp/host/pacer.h"
#include <cassert>
#include <cstdint>
#include <vector>

int main() {
    using namespace hm;

    // 1. BitrateCtrl disabled by default unless explicitly enabled.
    {
        BitrateCtrl bc;
        bc.reset(5000000LL, false);
        assert(!bc.enabled());
        assert(bc.currentBps() == 5000000LL);
        BitrateSignals bad{};
        bad.writeErrDelta = 2;
        int64_t next = 0;
        for (int i = 0; i < 5; ++i)
            assert(!bc.evaluateWindow(bad, next));
    }

    // 2. BitrateCtrl hysteresis: 3 consecutive congested windows step down one level.
    {
        BitrateCtrl bc;
        bc.reset(5000000LL, true);
        int64_t next = 0;
        BitrateSignals cong{};
        cong.queueFrames = 2;
        cong.txRejectedDelta = 2;
        cong.txBytesDelta = 100000;

        // Isolated single reject + healthy queue must NOT trigger congestion.
        BitrateSignals spike{};
        spike.queueFrames = 0;
        spike.txRejectedDelta = 1;
        spike.txBytesDelta = 400000;
        assert(!BitrateCtrl::isCongested(spike, 5000000LL));

        assert(!bc.evaluateWindow(cong, next));
        assert(!bc.evaluateWindow(cong, next));
        assert(bc.evaluateWindow(cong, next));
        assert(next == 3000000LL);
        bc.commitApplied(next);
        assert(bc.currentBps() == 3000000LL);

        // Next step down to lower bound 2 Mbps.
        assert(!bc.evaluateWindow(cong, next));
        assert(!bc.evaluateWindow(cong, next));
        assert(bc.evaluateWindow(cong, next));
        assert(next == 2000000LL);
        bc.commitApplied(next);
        assert(bc.currentBps() == 2000000LL);

        // Clamp at minimum level 2 Mbps.
        for (int i = 0; i < 5; ++i)
            assert(!bc.evaluateWindow(cong, next));
        assert(bc.currentBps() == 2000000LL);
    }

    // 3. BitrateCtrl hysteresis: 10 consecutive healthy active windows step up one level.
    {
        BitrateCtrl bc;
        bc.reset(5000000LL, true);
        int64_t next = 0;
        BitrateSignals ok{};
        ok.txBytesDelta = 500000;
        ok.queueFrames = 0;
        ok.writeP95Us = 5000;

        // Idle window (0 bytes) must NOT step up.
        BitrateSignals idle{};
        for (int i = 0; i < 15; ++i)
            assert(!bc.evaluateWindow(idle, next));

        for (int i = 0; i < 9; ++i)
            assert(!bc.evaluateWindow(ok, next));
        assert(bc.evaluateWindow(ok, next));
        assert(next == 8000000LL);
        bc.commitApplied(next);
        assert(bc.currentBps() == 8000000LL);

        for (int i = 0; i < 9; ++i)
            assert(!bc.evaluateWindow(ok, next));
        assert(bc.evaluateWindow(ok, next));
        assert(next == 12000000LL);
        bc.commitApplied(next);
        assert(bc.currentBps() == 12000000LL);

        // Clamp at maximum level 12 Mbps.
        for (int i = 0; i < 15; ++i)
            assert(!bc.evaluateWindow(ok, next));
        assert(bc.currentBps() == 12000000LL);
    }

    // 4. BitrateCtrl unsupported latch keeps previous value permanently for session.
    {
        BitrateCtrl bc;
        bc.reset(5000000LL, true);
        int64_t next = 0;
        BitrateSignals cong{};
        cong.writeErrDelta = 1;
        assert(!bc.evaluateWindow(cong, next));
        assert(!bc.evaluateWindow(cong, next));
        assert(bc.evaluateWindow(cong, next));
        assert(next == 3000000LL);
        bc.markUnsupported(-2);
        assert(bc.isUnsupported());
        assert(bc.currentBps() == 5000000LL);
        for (int i = 0; i < 10; ++i)
            assert(!bc.evaluateWindow(cong, next));
    }

    // 5. IdleThrottle: disabled mode preserves active FPS.
    {
        IdleThrottle it;
        it.reset(false, 1000);
        assert(!it.enabled());
        assert(it.targetFps(20000, 60) == 60);
        assert(it.currentTier(20000) == IdleTier::Active);
    }

    // 6. IdleThrottle: 2 s -> 6 fps, 10 s -> 2 fps, immediate wake on change signals.
    {
        IdleThrottle it;
        it.reset(true, 1000);
        assert(it.targetFps(2999, 60) == 60);
        assert(it.currentTier(2999) == IdleTier::Active);

        assert(it.targetFps(3000, 60) == 6);
        assert(it.currentTier(3000) == IdleTier::Idle6Fps);
        assert(it.targetFps(10999, 60) == 6);

        assert(it.targetFps(11000, 60) == 2);
        assert(it.currentTier(11000) == IdleTier::DeepIdle2Fps);

        // Input wakes immediately.
        it.onActivity(11050, ActivityReason::Input);
        assert(it.targetFps(11050, 60) == 60);
        assert(it.currentTier(11050) == IdleTier::Active);
        assert(it.lastReason() == ActivityReason::Input);

        // Keyframe request wakes from deep idle immediately.
        assert(it.targetFps(22000, 60) == 2);
        it.onActivity(22010, ActivityReason::KeyframeRequest);
        assert(it.targetFps(22010, 60) == 60);
        assert(it.lastReason() == ActivityReason::KeyframeRequest);
    }

    // 7. IdleThrottle sparse row-hash sampling on already-mapped CPU frame.
    {
        const int w = 128;
        const int h = 64;
        const size_t stride = static_cast<size_t>(w) * 4 + 32; // padded stride
        std::vector<uint8_t> buf(stride * static_cast<size_t>(h), 0x20);
        IdleThrottle it;
        it.reset(true, 1000);

        // First sample establishes baseline and wakes.
        assert(it.sampleMappedFrame(buf.data(), w, h, stride, 1000));
        // Identical content at +2.5s does NOT wake; stays at 6 fps.
        assert(!it.sampleMappedFrame(buf.data(), w, h, stride, 3500));
        assert(it.targetFps(3500, 60) == 6);

        // Alpha-only change must NOT falsely wake.
        buf[3] = 0xFF;
        assert(!it.sampleMappedFrame(buf.data(), w, h, stride, 4000));
        assert(it.targetFps(4000, 60) == 6);

        // RGB pixel change on a sampled row/col immediately wakes.
        buf[0] = 0x99;
        assert(it.sampleMappedFrame(buf.data(), w, h, stride, 12000));
        assert(it.targetFps(12000, 60) == 60);
        assert(it.lastReason() == ActivityReason::PixelChange);
    }

    // 8. R5: Authorized valid input wakes deep idle immediately and resets RationalPacer.
    {
        IdleThrottle it;
        it.reset(true, 1000);
        display_surface::RationalPacer pacer(60);
        pacer.onConsumed(1000LL * 1000000LL);
        // Enter 2 fps deep idle after 10 s without changes.
        assert(it.currentTier(11000) == IdleTier::DeepIdle2Fps);
        assert(it.targetFps(11000, 60) == 2);
        pacer.setFps(2);
        pacer.onConsumed(11000LL * 1000000LL);
        // Next frame at +1 ms is NOT due under 2 fps pacer.
        assert(!pacer.isDue(11001LL * 1000000LL));

        const uint64_t wakesBefore = it.wakeCount();
        // Unauthorized or invalid input must NOT wake or change state.
        assert(!it.onAuthorizedInput(11001, false, true));
        assert(!it.onAuthorizedInput(11001, true, false));
        assert(it.currentTier(11001) == IdleTier::DeepIdle2Fps);
        assert(it.wakeCount() == wakesBefore);

        // Authorized valid input wakes immediately to 60 fps and resets pacer so +1 ms is due.
        assert(it.onAuthorizedInput(11001, true, true));
        assert(it.currentTier(11001) == IdleTier::Active);
        assert(it.targetFps(11001, 60) == 60);
        assert(it.lastReason() == ActivityReason::Input);
        assert(it.wakeCount() == wakesBefore + 1);
        pacer.setFps(60);
        assert(pacer.isDue(11002LL * 1000000LL));
    }

    return 0;
}
