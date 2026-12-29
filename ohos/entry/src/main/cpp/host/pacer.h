// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 drift-free rational frame pacer (no OHOS headers).
#pragma once
#include <cstdint>

#ifndef HMDESK_RATIONAL_PACING
#define HMDESK_RATIONAL_PACING 1
#endif

#ifndef HMDESK_PACER_TOLERANCE_US
#define HMDESK_PACER_TOLERANCE_US 1500
#endif

namespace display_surface {

class RationalPacer {
  public:
    explicit RationalPacer(int fps = 60, int64_t earlyTolUs = HMDESK_PACER_TOLERANCE_US)
        : fps_(fps > 0 ? fps : 60), earlyTolNs_(earlyTolUs > 0 ? earlyTolUs * 1000LL : 0) {}

    void setFps(int fps) {
        fps_ = fps > 0 ? fps : 60;
        reset();
    }

    int fps() const { return fps_; }

    void reset() {
        initialized_ = false;
        originNs_ = 0;
        frameIndex_ = 0;
    }

    bool isDue(int64_t nowNs) const {
        if (!initialized_)
            return true;
        return nowNs + earlyTolNs_ >= targetNs(frameIndex_);
    }

    // Call ONLY after a valid frame was acquired and handed to encoding/processing.
    // Empty wakeups or fence timeouts must NOT advance the tick.
    void onConsumed(int64_t nowNs) {
        if (!initialized_) {
            initialized_ = true;
            originNs_ = nowNs;
            frameIndex_ = 1;
            return;
        }
        // Skip missed periods rather than bursting catch-up frames.
        const int64_t threshold = nowNs + earlyTolNs_;
        if (targetNs(frameIndex_) > threshold)
            return;
        const int64_t elapsed = threshold - originNs_;
        if (elapsed <= 0) {
            ++frameIndex_;
            return;
        }
        const int64_t nextIdx = (elapsed * fps_) / 1000000000LL + 1;
        frameIndex_ = nextIdx > frameIndex_ ? nextIdx : (frameIndex_ + 1);
    }

    int64_t nextDeadlineNs() const { return initialized_ ? targetNs(frameIndex_) : 0; }

  private:
    int64_t targetNs(int64_t idx) const {
        return originNs_ + (idx * 1000000000LL) / fps_;
    }

    int fps_ = 60;
    int64_t earlyTolNs_ = 1500000LL;
    bool initialized_ = false;
    int64_t originNs_ = 0;
    int64_t frameIndex_ = 0;
};

} // namespace display_surface
