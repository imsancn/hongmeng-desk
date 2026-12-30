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

    // 7. R1: Unified requireEncrypted policy (trusted LAN unattended vs encrypted attended/unattended).
    {
        AuthGateState gate;
        gate.resetSession(20, 1);

        AuthGateState::GateInput in{};
        in.pktCaptureGen = 20;
        in.pktSendEpoch = 1;
        in.liveSendEpoch = 1;
        in.started = true;
        in.discard = false;
        in.phaseAuthorized = true;
        in.isKey = true;
        in.isIndependentlyDecodable = true;

        // Attended encrypted mode without encryption must be dropped.
        in.unattended = false;
        in.requireEncrypted = true;
        in.encryptedOk = false;
        assert(gate.evaluate(in) == AuthGateState::GateResult::DropUnauth);

        // Trusted LAN unattended (requireEncrypted=false, encryptedOk=false, leaseOk=true) is allowed
        // without forging encryptedOk.
        in.unattended = true;
        in.requireEncrypted = false;
        in.encryptedOk = false;
        in.leaseOk = true;
        assert(gate.evaluate(in) == AuthGateState::GateResult::Allow);

        // Trusted LAN unattended with expired/inactive lease must still be dropped.
        in.leaseOk = false;
        assert(gate.evaluate(in) == AuthGateState::GateResult::DropUnauth);

        // Encrypted unattended requires both leaseOk and encryptedOk.
        in.requireEncrypted = true;
        in.leaseOk = true;
        in.encryptedOk = false;
        assert(gate.evaluate(in) == AuthGateState::GateResult::DropUnauth);
        in.encryptedOk = true;
        assert(gate.evaluate(in) == AuthGateState::GateResult::Allow);
    }

    // 8. R2: InFlightTagTracker preserves immutable input provenance and drops unattributable late outputs.
    {
        InFlightTagTracker tracker;
        AuthGateState gate;
        gate.resetSession(30, 1);

        tracker.recordInput(1000, 30, 1);
        tracker.recordInput(2000, 30, 1);
        tracker.recordInput(3000, 30, 1);
        assert(tracker.size() == 3);
        assert(tracker.cancelInput(3000));
        assert(tracker.size() == 2);

        // Epoch advances to 2 while epoch-1 buffers are still in flight.
        gate.onEpochChange(2);
        tracker.recordInput(4000, 30, 2);

        // Delayed output from epoch 1 keeps immutable (30, 1) and is rejected by AuthGateState.
        uint64_t outGen = 0;
        uint32_t outEpoch = 0;
        assert(tracker.consumeOutput(1000, outGen, outEpoch));
        assert(outGen == 30 && outEpoch == 1);
        AuthGateState::GateInput lateIn{};
        lateIn.pktCaptureGen = outGen;
        lateIn.pktSendEpoch = outEpoch;
        lateIn.liveSendEpoch = 2;
        lateIn.started = true;
        lateIn.phaseAuthorized = true;
        lateIn.requireEncrypted = true;
        lateIn.encryptedOk = true;
        lateIn.isKey = true;
        lateIn.isIndependentlyDecodable = true;
        assert(gate.evaluate(lateIn) == AuthGateState::GateResult::DropStaleEpoch);

        // Flush/clear drops remaining tags so late outputs fail lookup and are dropped.
        tracker.clear();
        assert(tracker.size() == 0);
        assert(!tracker.consumeOutput(2000, outGen, outEpoch));
        assert(tracker.unmatchedCount() == 1);

        // Fresh post-barrier input carries (30, 2) and opens the gate.
        tracker.recordInput(5000, 30, 2);
        assert(tracker.consumeOutput(5000, outGen, outEpoch));
        assert(outGen == 30 && outEpoch == 2);
        auto freshIn = lateIn;
        freshIn.pktCaptureGen = outGen;
        freshIn.pktSendEpoch = outEpoch;
        assert(gate.evaluate(freshIn) == AuthGateState::GateResult::Allow);
    }

    // 9. P1: SurfaceEpochBarrier halts output during flush and permanently after flush failure.
    {
        SurfaceEpochBarrier barrier;
        barrier.reset(40, 1);
        assert(barrier.state() == SurfaceEpochBarrier::State::WaitingKey);
        assert(barrier.activeCaptureGen() == 40 && barrier.activeSendEpoch() == 1);

        uint64_t outGen = 0;
        uint32_t outEpoch = 0;
        uint32_t csdEpoch = 0;

        // WaitingKey rejects non-keyframe, accepts CSD and full keyframe -> Open.
        assert(!barrier.evaluateOutput(false, outGen, outEpoch));
        assert(barrier.droppedWaitKeyCount() == 1);
        assert(barrier.acceptsCsd(csdEpoch) && csdEpoch == 1);
        assert(barrier.evaluateOutput(true, outGen, outEpoch));
        assert(outGen == 40 && outEpoch == 1);
        assert(barrier.state() == SurfaceEpochBarrier::State::Open);
        assert(barrier.evaluateOutput(false, outGen, outEpoch));

        // beginFlush halts all output and CSD immediately.
        barrier.beginFlush();
        assert(barrier.isHalted() && !barrier.isFailed());
        assert(!barrier.acceptsCsd(csdEpoch));
        assert(!barrier.evaluateOutput(false, outGen, outEpoch));
        assert(!barrier.evaluateOutput(true, outGen, outEpoch));
        assert(barrier.droppedBarrierCount() == 2);

        // markFailed permanently halts delivery even for full keyframes until rebuild reset().
        barrier.markFailed();
        assert(barrier.isHalted() && barrier.isFailed());
        assert(!barrier.acceptsCsd(csdEpoch));
        assert(!barrier.evaluateOutput(true, outGen, outEpoch));
        assert(!barrier.evaluateOutput(false, outGen, outEpoch));
        assert(barrier.droppedBarrierCount() == 4);

        // Rebuild resets barrier cleanly to WaitingKey for new epoch 2.
        barrier.reset(40, 2);
        assert(!barrier.isHalted() && !barrier.isFailed());
        assert(barrier.state() == SurfaceEpochBarrier::State::WaitingKey);
        assert(!barrier.evaluateOutput(false, outGen, outEpoch));
        assert(barrier.evaluateOutput(true, outGen, outEpoch));
        assert(outGen == 40 && outEpoch == 2);
        assert(barrier.state() == SurfaceEpochBarrier::State::Open);

        // Successful flush advances atomically to epoch 3 in WaitingKey.
        barrier.beginFlush();
        barrier.completeFlush(40, 3);
        assert(barrier.state() == SurfaceEpochBarrier::State::WaitingKey);
        assert(barrier.activeSendEpoch() == 3);
        assert(!barrier.evaluateOutput(false, outGen, outEpoch));
        assert(barrier.acceptsCsd(csdEpoch) && csdEpoch == 3);
        assert(barrier.evaluateOutput(true, outGen, outEpoch));
        assert(outGen == 40 && outEpoch == 3);
        assert(barrier.state() == SurfaceEpochBarrier::State::Open);
    }

    // 10. P1: GPU-blit detach/reattach teardown safety decisions prevent premature window destroy.
    {
        assert(decideGpuBlitAfterDetach(kGpuBlitSwapOk) ==
               GpuBlitDetachDecision::SafeToCloseAndRebuild);
        assert(decideGpuBlitAfterDetach(kGpuBlitSwapTimeout) ==
               GpuBlitDetachDecision::DeferCloseUntilGpuJoin);
        assert(decideGpuBlitAfterDetach(kGpuBlitSwapWorkerStopped) ==
               GpuBlitDetachDecision::DeferCloseUntilGpuJoin);
        assert(decideGpuBlitAfterDetach(kGpuBlitSwapEglFailed) ==
               GpuBlitDetachDecision::DeferCloseUntilGpuJoin);
        assert(decideGpuBlitAfterDetach(-999) ==
               GpuBlitDetachDecision::DeferCloseUntilGpuJoin);

        assert(decideGpuBlitAfterReattach(kGpuBlitSwapOk) ==
               GpuBlitReattachDecision::RebuildSucceeded);
        assert(decideGpuBlitAfterReattach(kGpuBlitSwapEglFailed) ==
               GpuBlitReattachDecision::SafeToCloseNowAndFail);
        assert(decideGpuBlitAfterReattach(kGpuBlitSwapTimeout) ==
               GpuBlitReattachDecision::DeferCloseUntilGpuJoinAndFail);
        assert(decideGpuBlitAfterReattach(kGpuBlitSwapWorkerStopped) ==
               GpuBlitReattachDecision::DeferCloseUntilGpuJoinAndFail);
        assert(decideGpuBlitAfterReattach(-999) ==
               GpuBlitReattachDecision::DeferCloseUntilGpuJoinAndFail);

        // Simulated teardown ordering: detach/reattach timeout must close encoder ONLY after GPU join.
        for (int failRc : {kGpuBlitSwapTimeout, kGpuBlitSwapWorkerStopped}) {
            bool gpuJoined = false;
            bool encClosed = false;
            if (decideGpuBlitAfterDetach(failRc) == GpuBlitDetachDecision::SafeToCloseAndRebuild) {
                encClosed = true;
            }
            assert(!encClosed);
            gpuJoined = true;
            assert(gpuJoined);
            encClosed = true;
            assert(encClosed);
        }
        {
            bool gpuJoined = false;
            bool encClosed = false;
            const auto d = decideGpuBlitAfterReattach(kGpuBlitSwapTimeout);
            if (d == GpuBlitReattachDecision::SafeToCloseNowAndFail) {
                encClosed = true;
            }
            assert(!encClosed);
            gpuJoined = true;
            assert(gpuJoined);
            encClosed = true;
            assert(encClosed);
        }
    }

    return 0;
}
