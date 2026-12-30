// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 host capture path selection, Surface progress watchdog,
// auth isolation gate, and color/format metadata (no OHOS headers).
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>

#ifndef HMDESK_CAPTURE_PATH
#define HMDESK_CAPTURE_PATH 0
#endif

#ifndef HMDESK_GPUBLIT_SWAP_RB
#define HMDESK_GPUBLIT_SWAP_RB 0
#endif

#ifndef HMDESK_SURFACE_STARTUP_STALL_MS
#define HMDESK_SURFACE_STARTUP_STALL_MS 2500
#endif

#ifndef HMDESK_SURFACE_RUNTIME_STALL_MS
#define HMDESK_SURFACE_RUNTIME_STALL_MS 3000
#endif

namespace hm {

enum class CapturePath : int {
    AutoCpu = 0,
    GlReadback = 1,
    EncoderSurface = 2,
    GpuBlit = 3,
};

inline const char* capturePathName(CapturePath path) {
    switch (path) {
    case CapturePath::AutoCpu:
        return "auto_cpu";
    case CapturePath::GlReadback:
        return "gl_readback";
    case CapturePath::EncoderSurface:
        return "encoder_surface";
    case CapturePath::GpuBlit:
        return "gpu_blit";
    default:
        return "auto_cpu";
    }
}

enum class CaptureFallbackReason : int {
    None = 0,
    Vp8Forced = 1,
    UnattendedForced = 2,
    InvalidRequested = 3,
    SymbolMissing = 4,
    EncoderOpenFailed = 5,
    SurfaceAcquireFailed = 6,
    GlBlitInitFailed = 7,
    RuntimeError = 8,
    HwUnavailable = 9,
};

inline const char* captureFallbackReasonName(CaptureFallbackReason reason) {
    switch (reason) {
    case CaptureFallbackReason::None:
        return "none";
    case CaptureFallbackReason::Vp8Forced:
        return "vp8_forced";
    case CaptureFallbackReason::UnattendedForced:
        return "unattended_forced";
    case CaptureFallbackReason::InvalidRequested:
        return "invalid_requested";
    case CaptureFallbackReason::SymbolMissing:
        return "symbol_missing";
    case CaptureFallbackReason::EncoderOpenFailed:
        return "encoder_open_failed";
    case CaptureFallbackReason::SurfaceAcquireFailed:
        return "surface_acquire_failed";
    case CaptureFallbackReason::GlBlitInitFailed:
        return "gpu_blit_init_failed";
    case CaptureFallbackReason::RuntimeError:
        return "runtime_error";
    case CaptureFallbackReason::HwUnavailable:
        return "hw_unavailable";
    default:
        return "unknown";
    }
}

struct CapturePathDecision {
    CapturePath requested = CapturePath::AutoCpu;
    CapturePath active = CapturePath::AutoCpu;
    CaptureFallbackReason reason = CaptureFallbackReason::None;
    bool frozen = false;
};

inline bool isValidCapturePath(int raw) {
    return raw >= static_cast<int>(CapturePath::AutoCpu) &&
           raw <= static_cast<int>(CapturePath::GpuBlit);
}

inline CapturePathDecision selectCapturePath(int requestedRaw, bool isH264, bool isUnattended) {
    CapturePathDecision d{};
    d.frozen = true;
    if (!isValidCapturePath(requestedRaw)) {
        d.requested = CapturePath::AutoCpu;
        d.active = CapturePath::AutoCpu;
        d.reason = CaptureFallbackReason::InvalidRequested;
        return d;
    }
    const auto req = static_cast<CapturePath>(requestedRaw);
    d.requested = req;
    if (!isH264) {
        d.active = CapturePath::AutoCpu;
        d.reason = (req != CapturePath::AutoCpu) ? CaptureFallbackReason::Vp8Forced
                                                 : CaptureFallbackReason::None;
        return d;
    }
    if (isUnattended) {
        d.active = CapturePath::AutoCpu;
        d.reason = (req != CapturePath::AutoCpu) ? CaptureFallbackReason::UnattendedForced
                                                 : CaptureFallbackReason::None;
        return d;
    }
    d.active = req;
    d.reason = CaptureFallbackReason::None;
    return d;
}

class CapturePathState {
  public:
    CapturePathDecision freeze(int requestedRaw, bool isH264, bool isUnattended) {
        std::lock_guard<std::mutex> lock(mtx_);
        decision_ = selectCapturePath(requestedRaw, isH264, isUnattended);
        return decision_;
    }

    // Allowed ONLY before capture starts.
    bool fallbackToAutoCpu(CaptureFallbackReason reason) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (decision_.active == CapturePath::AutoCpu)
            return false;
        decision_.active = CapturePath::AutoCpu;
        decision_.reason = reason;
        return true;
    }

    CapturePathDecision decision() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return decision_;
    }

    CapturePath requested() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return decision_.requested;
    }

    CapturePath active() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return decision_.active;
    }

    CaptureFallbackReason reason() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return decision_.reason;
    }

    bool isFrozen() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return decision_.frozen;
    }

    bool usesEncoderSurface() const { return active() == CapturePath::EncoderSurface; }
    bool usesGpuBlit() const { return active() == CapturePath::GpuBlit; }
    bool isDirectSurface() const {
        const auto a = active();
        return a == CapturePath::EncoderSurface || a == CapturePath::GpuBlit;
    }
    bool usesGlReadback() const { return active() == CapturePath::GlReadback; }

  private:
    mutable std::mutex mtx_;
    CapturePathDecision decision_{};
};

// Lightweight color/format metadata (no secrets, IDs, or addresses).
struct ColorFormatMeta {
    const char* pixFmt = "unknown";
    const char* matrix = "unknown";
    const char* range = "unknown";
    const char* transfer = "unknown";
    const char* primaries = "unknown";
    int64_t configuredBitrateBps = 0;
    int32_t configuredGopMs = 0;
    int32_t bitrateMode = -1;
    int32_t bFrameEnabled = -1;
    bool colorKnown = false;
};

enum class SurfaceStall : int {
    None = 0,
    StartupNoOutput = 1,
    RuntimeNoOutput = 2,
};

inline const char* surfaceStallName(SurfaceStall s) {
    switch (s) {
    case SurfaceStall::StartupNoOutput:
        return "surface_startup_no_output";
    case SurfaceStall::RuntimeNoOutput:
        return "surface_runtime_no_output";
    default:
        return "none";
    }
}

// Progress watchdog for Surface paths (EncoderSurface / GpuBlit).
// Does NOT reuse CPU pushedCount or WaitInput stall counters.
class SurfaceProgressWatchdog {
  public:
    void reset(int64_t startupStallMs = HMDESK_SURFACE_STARTUP_STALL_MS,
               int64_t runtimeStallMs = HMDESK_SURFACE_RUNTIME_STALL_MS) {
        std::lock_guard<std::mutex> lock(mtx_);
        captureStarted_ = false;
        captureStartMs_ = 0;
        firstOutputSeen_ = false;
        firstOutputMs_ = 0;
        lastOutputMs_ = 0;
        validOutputCount_ = 0;
        keyOutputCount_ = 0;
        demandActive_ = false;
        demandSinceMs_ = 0;
        startupStallMs_ = startupStallMs > 0 ? startupStallMs : HMDESK_SURFACE_STARTUP_STALL_MS;
        runtimeStallMs_ = runtimeStallMs > 0 ? runtimeStallMs : HMDESK_SURFACE_RUNTIME_STALL_MS;
    }

    void onCaptureStarted(int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!captureStarted_) {
            captureStarted_ = true;
            captureStartMs_ = nowMs;
        }
    }

    void onDemand(int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!demandActive_) {
            demandActive_ = true;
            demandSinceMs_ = nowMs;
        }
    }

    void onValidOutput(int64_t nowMs, bool isKey) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!firstOutputSeen_) {
            firstOutputSeen_ = true;
            firstOutputMs_ = nowMs;
        }
        lastOutputMs_ = nowMs;
        ++validOutputCount_;
        if (isKey)
            ++keyOutputCount_;
        demandActive_ = false;
        demandSinceMs_ = 0;
    }

    void onStandbyOrStop() {
        std::lock_guard<std::mutex> lock(mtx_);
        demandActive_ = false;
        demandSinceMs_ = 0;
    }

    SurfaceStall checkStall(int64_t nowMs, bool isStandby, bool isStopping) const {
        if (isStandby || isStopping)
            return SurfaceStall::None;
        std::lock_guard<std::mutex> lock(mtx_);
        if (!captureStarted_)
            return SurfaceStall::None;
        if (!firstOutputSeen_) {
            if (captureStartMs_ > 0 && (nowMs - captureStartMs_) >= startupStallMs_)
                return SurfaceStall::StartupNoOutput;
            return SurfaceStall::None;
        }
        if (demandActive_ && demandSinceMs_ > 0) {
            const int64_t anchor = (lastOutputMs_ > demandSinceMs_) ? lastOutputMs_ : demandSinceMs_;
            if (anchor > 0 && (nowMs - anchor) >= runtimeStallMs_)
                return SurfaceStall::RuntimeNoOutput;
        }
        return SurfaceStall::None;
    }

    bool captureStarted() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return captureStarted_;
    }

    bool firstOutputSeen() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return firstOutputSeen_;
    }

    int64_t firstOutputLatencyMs() const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!captureStarted_ || !firstOutputSeen_ || firstOutputMs_ < captureStartMs_)
            return -1;
        return firstOutputMs_ - captureStartMs_;
    }

    uint64_t validOutputCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return validOutputCount_;
    }

    uint64_t keyOutputCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return keyOutputCount_;
    }

    int64_t lastOutputMs() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return lastOutputMs_;
    }

  private:
    mutable std::mutex mtx_;
    bool captureStarted_ = false;
    int64_t captureStartMs_ = 0;
    bool firstOutputSeen_ = false;
    int64_t firstOutputMs_ = 0;
    int64_t lastOutputMs_ = 0;
    uint64_t validOutputCount_ = 0;
    uint64_t keyOutputCount_ = 0;
    bool demandActive_ = false;
    int64_t demandSinceMs_ = 0;
    int64_t startupStallMs_ = HMDESK_SURFACE_STARTUP_STALL_MS;
    int64_t runtimeStallMs_ = HMDESK_SURFACE_RUNTIME_STALL_MS;
};

// Hard auth isolation gate evaluated on every encoded output before hm_frame().
// Ensures no stale-generation, stale-epoch, standby, or unauthorized frames leak.
class AuthGateState {
  public:
    enum class GateResult : int {
        Allow = 0,
        DropStaleGen = 1,
        DropStaleEpoch = 2,
        DropUnauth = 3,
        DropWaitingKey = 4,
    };

    struct GateInput {
        uint64_t pktCaptureGen = 0;
        uint32_t pktSendEpoch = 0;
        uint32_t liveSendEpoch = 0;
        bool started = false;
        bool discard = false;
        bool phaseAuthorized = false;
        bool unattended = false;
        bool requireEncrypted = true;
        bool leaseOk = false;
        bool encryptedOk = false;
        bool isKey = false;
        bool isIndependentlyDecodable = false;
    };

    struct Stats {
        uint64_t accepted = 0;
        uint64_t droppedStaleGen = 0;
        uint64_t droppedStaleEpoch = 0;
        uint64_t droppedUnauth = 0;
        uint64_t droppedWaitKey = 0;
        uint64_t currentCaptureGen = 0;
        uint32_t currentSendEpoch = 0;
        bool sendEpochKeyAccepted = false;
    };

    static bool hasH264SpsPpsAndIdr(const uint8_t* data, size_t len) {
        if (!data || len < 4)
            return false;
        bool hasSps = false;
        bool hasPps = false;
        bool hasIdr = false;
        size_t i = 0;
        while (i + 3 < len) {
            size_t sc = 0;
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
                sc = 3;
            else if (i + 4 < len && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 &&
                     data[i + 3] == 1)
                sc = 4;
            if (sc > 0) {
                const size_t p = i + sc;
                if (p < len) {
                    const uint8_t nal = data[p] & 0x1F;
                    if (nal == 7)
                        hasSps = true;
                    else if (nal == 8)
                        hasPps = true;
                    else if (nal == 5)
                        hasIdr = true;
                    if (hasSps && hasPps && hasIdr)
                        return true;
                }
                i = p;
                continue;
            }
            ++i;
        }
        return hasSps && hasPps && hasIdr;
    }

    void resetSession(uint64_t captureGen, uint32_t sendEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        currentCaptureGen_ = captureGen;
        currentSendEpoch_ = sendEpoch;
        sendEpochKeyAccepted_ = false;
        accepted_ = 0;
        droppedStaleGen_ = 0;
        droppedStaleEpoch_ = 0;
        droppedUnauth_ = 0;
        droppedWaitKey_ = 0;
    }

    void onEpochChange(uint32_t newEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (newEpoch > currentSendEpoch_) {
            currentSendEpoch_ = newEpoch;
            sendEpochKeyAccepted_ = false;
        }
    }

    void onStandbyEnter() {
        std::lock_guard<std::mutex> lock(mtx_);
        sendEpochKeyAccepted_ = false;
    }

    GateResult evaluate(const GateInput& in) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!in.started || in.discard || !in.phaseAuthorized) {
            ++droppedUnauth_;
            return GateResult::DropUnauth;
        }
        if (in.requireEncrypted && !in.encryptedOk) {
            ++droppedUnauth_;
            return GateResult::DropUnauth;
        }
        if (in.unattended && !in.leaseOk) {
            ++droppedUnauth_;
            return GateResult::DropUnauth;
        }
        if (in.pktCaptureGen == 0 || in.pktCaptureGen != currentCaptureGen_) {
            ++droppedStaleGen_;
            return GateResult::DropStaleGen;
        }
        if (in.liveSendEpoch > currentSendEpoch_) {
            currentSendEpoch_ = in.liveSendEpoch;
            sendEpochKeyAccepted_ = false;
        }
        if (in.pktSendEpoch == 0 || in.pktSendEpoch != currentSendEpoch_ ||
            in.liveSendEpoch < currentSendEpoch_) {
            ++droppedStaleEpoch_;
            return GateResult::DropStaleEpoch;
        }
        if (!sendEpochKeyAccepted_) {
            if (in.isKey && in.isIndependentlyDecodable) {
                sendEpochKeyAccepted_ = true;
                ++accepted_;
                return GateResult::Allow;
            }
            ++droppedWaitKey_;
            return GateResult::DropWaitingKey;
        }
        ++accepted_;
        return GateResult::Allow;
    }

    Stats stats() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return Stats{accepted_,
                     droppedStaleGen_,
                     droppedStaleEpoch_,
                     droppedUnauth_,
                     droppedWaitKey_,
                     currentCaptureGen_,
                     currentSendEpoch_,
                     sendEpochKeyAccepted_};
    }

    uint64_t totalDropped() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return droppedStaleGen_ + droppedStaleEpoch_ + droppedUnauth_ + droppedWaitKey_;
    }

    bool keyAcceptedForCurrentEpoch() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return sendEpochKeyAccepted_;
    }

  private:
    mutable std::mutex mtx_;
    uint64_t currentCaptureGen_ = 0;
    uint32_t currentSendEpoch_ = 0;
    bool sendEpochKeyAccepted_ = false;
    uint64_t accepted_ = 0;
    uint64_t droppedStaleGen_ = 0;
    uint64_t droppedStaleEpoch_ = 0;
    uint64_t droppedUnauth_ = 0;
    uint64_t droppedWaitKey_ = 0;
};

// Bounded input-to-output provenance tracker (R2).
// Associates each encoded input frame's unique PTS with its immutable (captureGen, sendEpoch).
// Late callbacks arriving after a barrier/clear or without a matching input record are rejected.
class InFlightTagTracker {
  public:
    static constexpr size_t kMaxEntries = 64;

    struct Entry {
        int64_t ptsUs = 0;
        uint64_t captureGen = 0;
        uint32_t sendEpoch = 0;
        bool valid = false;
    };

    void recordInput(int64_t ptsUs, uint64_t captureGen, uint32_t sendEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (entries_.size() >= kMaxEntries) {
            entries_.pop_front();
            ++evicted_;
        }
        entries_.push_back(Entry{ptsUs, captureGen, sendEpoch, true});
    }

    bool cancelInput(int64_t ptsUs) {
        std::lock_guard<std::mutex> lock(mtx_);
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->valid && it->ptsUs == ptsUs) {
                entries_.erase(it);
                return true;
            }
        }
        return false;
    }

    bool consumeOutput(int64_t ptsUs, uint64_t& outGen, uint32_t& outEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->valid && it->ptsUs == ptsUs) {
                outGen = it->captureGen;
                outEpoch = it->sendEpoch;
                entries_.erase(it);
                return true;
            }
        }
        ++unmatched_;
        return false;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mtx_);
        entries_.clear();
    }

    size_t size() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return entries_.size();
    }

    uint64_t unmatchedCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return unmatched_;
    }

    uint64_t evictedCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return evicted_;
    }

  private:
    mutable std::mutex mtx_;
    std::deque<Entry> entries_;
    uint64_t unmatched_ = 0;
    uint64_t evicted_ = 0;
};

// Thread-safe epoch barrier for Surface encoder modes (P1).
// Prevents late pre-flush outputs or outputs after a failed flush from being
// misattributed to a newer epoch. Delivery is halted in Flushing and Failed states
// until either flush+start completes cleanly or the encoder is rebuilt and reset().
class SurfaceEpochBarrier {
  public:
    enum class State : int {
        WaitingKey = 0,
        Open = 1,
        Flushing = 2,
        Failed = 3,
    };

    void reset(uint64_t captureGen, uint32_t sendEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        state_ = State::WaitingKey;
        captureGen_ = captureGen;
        sendEpoch_ = sendEpoch;
    }

    void beginFlush() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (state_ != State::Failed)
            state_ = State::Flushing;
    }

    void completeFlush(uint64_t captureGen, uint32_t newEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        captureGen_ = captureGen;
        sendEpoch_ = newEpoch;
        state_ = State::WaitingKey;
    }

    void markFailed() {
        std::lock_guard<std::mutex> lock(mtx_);
        state_ = State::Failed;
    }

    bool acceptsCsd(uint32_t& outEpoch) const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (state_ == State::Flushing || state_ == State::Failed)
            return false;
        outEpoch = sendEpoch_;
        return true;
    }

    bool evaluateOutput(bool hasFullKey, uint64_t& outGen, uint32_t& outEpoch) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (state_ == State::Flushing || state_ == State::Failed) {
            ++droppedBarrier_;
            return false;
        }
        if (state_ == State::WaitingKey) {
            if (!hasFullKey) {
                ++droppedWaitKey_;
                return false;
            }
            state_ = State::Open;
        }
        outGen = captureGen_;
        outEpoch = sendEpoch_;
        return true;
    }

    State state() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return state_;
    }

    bool isFailed() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return state_ == State::Failed;
    }

    bool isHalted() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return state_ == State::Flushing || state_ == State::Failed;
    }

    uint64_t activeCaptureGen() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return captureGen_;
    }

    uint32_t activeSendEpoch() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return sendEpoch_;
    }

    uint64_t droppedBarrierCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return droppedBarrier_;
    }

    uint64_t droppedWaitKeyCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return droppedWaitKey_;
    }

  private:
    mutable std::mutex mtx_;
    State state_ = State::WaitingKey;
    uint64_t captureGen_ = 0;
    uint32_t sendEpoch_ = 0;
    uint64_t droppedBarrier_ = 0;
    uint64_t droppedWaitKey_ = 0;
};

// GPU-blit EGLSurface swap return codes shared between display_surface.h and capture.h.
constexpr int kGpuBlitSwapOk = 0;
constexpr int kGpuBlitSwapEglFailed = -470;
constexpr int kGpuBlitSwapWorkerStopped = -471;
constexpr int kGpuBlitSwapTimeout = -472;

enum class GpuBlitDetachDecision : int {
    SafeToCloseAndRebuild = 0,
    DeferCloseUntilGpuJoin = 1,
};

// Only close/destroy the encoder's OHNativeWindow immediately when the GL thread
// has proven it detached and destroyed its EGLSurface.
inline GpuBlitDetachDecision decideGpuBlitAfterDetach(int detachRc) {
    return detachRc == kGpuBlitSwapOk ? GpuBlitDetachDecision::SafeToCloseAndRebuild
                                      : GpuBlitDetachDecision::DeferCloseUntilGpuJoin;
}

enum class GpuBlitReattachDecision : int {
    RebuildSucceeded = 0,
    SafeToCloseNowAndFail = 1,
    DeferCloseUntilGpuJoinAndFail = 2,
};

// On synchronous EGL failure (-470), reattachTarget() already detached on the GL
// thread before returning. On timeout (-472) or worker exit (-471) or unknown codes,
// defer avc.close() until after gpu.close() joins the GL worker thread.
inline GpuBlitReattachDecision decideGpuBlitAfterReattach(int reattachRc) {
    if (reattachRc == kGpuBlitSwapOk)
        return GpuBlitReattachDecision::RebuildSucceeded;
    if (reattachRc == kGpuBlitSwapEglFailed)
        return GpuBlitReattachDecision::SafeToCloseNowAndFail;
    return GpuBlitReattachDecision::DeferCloseUntilGpuJoinAndFail;
}

} // namespace hm
