// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T06 (CapturePath selection, fallback reasons,
// SurfaceProgressWatchdog, and AuthGateState isolation barrier).
#include "../../ohos/entry/src/main/cpp/host/capture_path.h"
#include <cassert>
#include <cstdint>

int main() {
    using namespace hm;

    // 1. CapturePath selection: H.264 attended allows all valid paths.
    {
        auto d0 = selectCapturePath(0, true, false);
        assert(d0.requested == CapturePath::AutoCpu);
        assert(d0.active == CapturePath::AutoCpu);
        assert(d0.reason == CaptureFallbackReason::None);
        assert(d0.frozen);

        auto d1 = selectCapturePath(1, true, false);
        assert(d1.active == CapturePath::GlReadback);
        assert(d1.reason == CaptureFallbackReason::None);

        auto d2 = selectCapturePath(2, true, false);
        assert(d2.active == CapturePath::EncoderSurface);
        assert(d2.reason == CaptureFallbackReason::None);

        auto d3 = selectCapturePath(3, true, false);
        assert(d3.active == CapturePath::GpuBlit);
        assert(d3.reason == CaptureFallbackReason::None);
    }

    // 2. VP8 and unattended force AutoCpu cleanly.
    {
        auto vp8 = selectCapturePath(2, false, false);
        assert(vp8.requested == CapturePath::EncoderSurface);
        assert(vp8.active == CapturePath::AutoCpu);
        assert(vp8.reason == CaptureFallbackReason::Vp8Forced);

        auto unatt = selectCapturePath(3, true, true);
        assert(unatt.requested == CapturePath::GpuBlit);
        assert(unatt.active == CapturePath::AutoCpu);
        assert(unatt.reason == CaptureFallbackReason::UnattendedForced);

        auto vp8Default = selectCapturePath(0, false, false);
        assert(vp8Default.active == CapturePath::AutoCpu);
        assert(vp8Default.reason == CaptureFallbackReason::None);

        auto bad = selectCapturePath(99, true, false);
        assert(bad.active == CapturePath::AutoCpu);
        assert(bad.reason == CaptureFallbackReason::InvalidRequested);
    }

    // 3. CapturePathState freeze & pre-capture fallback reason tracking.
    {
        CapturePathState st;
        st.freeze(2, true, false);
        assert(st.isFrozen());
        assert(st.usesEncoderSurface());
        assert(st.isDirectSurface());
        assert(!st.usesGpuBlit());
        assert(st.fallbackToAutoCpu(CaptureFallbackReason::SymbolMissing));
        assert(st.active() == CapturePath::AutoCpu);
        assert(st.requested() == CapturePath::EncoderSurface);
        assert(st.reason() == CaptureFallbackReason::SymbolMissing);
        assert(!st.fallbackToAutoCpu(CaptureFallbackReason::EncoderOpenFailed));
        assert(st.reason() == CaptureFallbackReason::SymbolMissing);
    }

    // 4. SurfaceProgressWatchdog: independent from CPU pushedCount/WaitInput.
    {
        SurfaceProgressWatchdog sw;
        sw.reset(2000, 3000);
        // Before capture starts: never trips.
        assert(sw.checkStall(10000, false, false) == SurfaceStall::None);
        sw.onCaptureStarted(1000);
        assert(sw.captureStarted());
        assert(!sw.firstOutputSeen());
        assert(sw.checkStall(2999, false, false) == SurfaceStall::None);
        assert(sw.checkStall(3000, false, false) == SurfaceStall::StartupNoOutput);
        assert(sw.checkStall(3000, true, false) == SurfaceStall::None);
        assert(sw.checkStall(3000, false, true) == SurfaceStall::None);

        // First valid output clears startup stall and records latency.
        sw.onValidOutput(1350, true);
        assert(sw.firstOutputSeen());
        assert(sw.firstOutputLatencyMs() == 350);
        assert(sw.validOutputCount() == 1);
        assert(sw.keyOutputCount() == 1);
        // Static screen with no demand does not false-trip runtime stall.
        assert(sw.checkStall(20000, false, false) == SurfaceStall::None);

        // Active demand with no output trips runtime stall.
        sw.onDemand(21000);
        assert(sw.checkStall(23999, false, false) == SurfaceStall::None);
        assert(sw.checkStall(24000, false, false) == SurfaceStall::RuntimeNoOutput);
        sw.onValidOutput(24010, false);
        assert(sw.checkStall(24500, false, false) == SurfaceStall::None);
        sw.onStandbyOrStop();
        assert(sw.checkStall(30000, false, false) == SurfaceStall::None);
    }

    // 5. H.264 Annex-B SPS + PPS + IDR check for independent decodability.
    {
        const uint8_t fullKey[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0, 0, 1, 0x68, 0xCE, 0, 0, 1, 0x65, 0x88};
        const uint8_t idrOnly[] = {0, 0, 0, 1, 0x65, 0x88, 0x84};
        const uint8_t pFrame[] = {0, 0, 0, 1, 0x41, 0x9A, 0x22};
        assert(AuthGateState::hasH264SpsPpsAndIdr(fullKey, sizeof(fullKey)));
        assert(!AuthGateState::hasH264SpsPpsAndIdr(idrOnly, sizeof(idrOnly)));
        assert(!AuthGateState::hasH264SpsPpsAndIdr(pFrame, sizeof(pFrame)));
        assert(!AuthGateState::hasH264SpsPpsAndIdr(nullptr, 0));
    }

    // 6. AuthGateState hard barrier: gen, epoch, auth state, and keyframe barrier.
    {
        AuthGateState gate;
        gate.resetSession(10, 5);

        AuthGateState::GateInput base{};
        base.pktCaptureGen = 10;
        base.pktSendEpoch = 5;
        base.liveSendEpoch = 5;
        base.started = true;
        base.discard = false;
        base.phaseAuthorized = true;
        base.unattended = false;
        base.leaseOk = true;
        base.encryptedOk = true;
        base.isKey = false;
        base.isIndependentlyDecodable = false;

        // First packet cannot be a P-frame (waiting for new-epoch keyframe).
        assert(gate.evaluate(base) == AuthGateState::GateResult::DropWaitingKey);
        assert(!gate.keyAcceptedForCurrentEpoch());

        // Non-decodable IDR (missing SPS/PPS) must also be dropped.
        auto partialKey = base;
        partialKey.isKey = true;
        partialKey.isIndependentlyDecodable = false;
        assert(gate.evaluate(partialKey) == AuthGateState::GateResult::DropWaitingKey);

        // Unauthorized / standby / discarded rejected.
        auto unauth = base;
        unauth.phaseAuthorized = false;
        assert(gate.evaluate(unauth) == AuthGateState::GateResult::DropUnauth);
        auto inStandby = base;
        inStandby.discard = true;
        assert(gate.evaluate(inStandby) == AuthGateState::GateResult::DropUnauth);

        // Unattended requires valid lease and encryption.
        auto unattNoLease = base;
        unattNoLease.unattended = true;
        unattNoLease.leaseOk = false;
        unattNoLease.isKey = true;
        unattNoLease.isIndependentlyDecodable = true;
        assert(gate.evaluate(unattNoLease) == AuthGateState::GateResult::DropUnauth);
        auto unattNoEnc = unattNoLease;
        unattNoEnc.leaseOk = true;
        unattNoEnc.encryptedOk = false;
        assert(gate.evaluate(unattNoEnc) == AuthGateState::GateResult::DropUnauth);

        // Stale generation dropped.
        auto staleGen = base;
        staleGen.pktCaptureGen = 9;
        staleGen.isKey = true;
        staleGen.isIndependentlyDecodable = true;
        assert(gate.evaluate(staleGen) == AuthGateState::GateResult::DropStaleGen);

        // Valid independent keyframe opens the epoch barrier.
        auto goodKey = base;
        goodKey.isKey = true;
        goodKey.isIndependentlyDecodable = true;
        assert(gate.evaluate(goodKey) == AuthGateState::GateResult::Allow);
        assert(gate.keyAcceptedForCurrentEpoch());

        // Subsequent P-frames in the same epoch are allowed.
        assert(gate.evaluate(base) == AuthGateState::GateResult::Allow);

        // Epoch advance re-closes barrier and drops old-epoch frames.
        gate.onEpochChange(6);
        assert(!gate.keyAcceptedForCurrentEpoch());
        assert(gate.evaluate(base) == AuthGateState::GateResult::DropStaleEpoch);
        auto newEpochP = base;
        newEpochP.pktSendEpoch = 6;
        newEpochP.liveSendEpoch = 6;
        assert(gate.evaluate(newEpochP) == AuthGateState::GateResult::DropWaitingKey);
        auto newEpochKey = newEpochP;
        newEpochKey.isKey = true;
        newEpochKey.isIndependentlyDecodable = true;
        assert(gate.evaluate(newEpochKey) == AuthGateState::GateResult::Allow);
        assert(gate.stats().accepted == 3);
        assert(gate.stats().droppedUnauth == 4);
        assert(gate.stats().droppedStaleGen == 1);
        assert(gate.stats().droppedStaleEpoch == 1);
        assert(gate.stats().droppedWaitKey == 3);
        assert(gate.totalDropped() == 9);
    }

    return 0;
}
