// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 adaptive bitrate controller with hysteresis (no OHOS headers).
// Disabled by default (HMDESK_ADAPT_BITRATE=0).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#ifndef HMDESK_ADAPT_BITRATE
#define HMDESK_ADAPT_BITRATE 0
#endif

#ifndef HMDESK_ENC_BITRATE_BPS
#define HMDESK_ENC_BITRATE_BPS 5000000LL
#endif

#ifndef HMDESK_ENC_GOP_MS
#define HMDESK_ENC_GOP_MS 5000
#endif

namespace hm {

struct BitrateSignals {
    uint64_t txRejectedDelta = 0;
    uint64_t writeErrDelta = 0;
    uint32_t queueFrames = 0;
    uint64_t txBytesDelta = 0;
    int64_t writeP95Us = 0; // 0 if unavailable
    int64_t dtUs = 1000000;
};

class BitrateCtrl {
  public:
    static constexpr std::array<int64_t, 5> kLevels = {
        2000000LL, 3000000LL, 5000000LL, 8000000LL, 12000000LL,
    };
    static constexpr int kDownThreshold = 3;
    static constexpr int kUpThreshold = 10;

    void reset(int64_t initialBps = HMDESK_ENC_BITRATE_BPS, bool enabled = (HMDESK_ADAPT_BITRATE != 0)) {
        enabled_ = enabled;
        unsupported_ = false;
        lastUnsupportedRc_ = 0;
        congestedStreak_ = 0;
        healthyStreak_ = 0;
        changes_ = 0;
        currentIdx_ = nearestLevelIndex(initialBps);
        currentBps_ = kLevels[currentIdx_];
        lastProposedBps_ = currentBps_;
    }

    bool enabled() const { return enabled_; }
    bool isUnsupported() const { return unsupported_; }
    int32_t lastUnsupportedRc() const { return lastUnsupportedRc_; }
    int64_t currentBps() const { return currentBps_; }
    size_t currentLevelIndex() const { return currentIdx_; }
    int congestedStreak() const { return congestedStreak_; }
    int healthyStreak() const { return healthyStreak_; }
    uint64_t changeCount() const { return changes_; }

    static size_t nearestLevelIndex(int64_t bps) {
        if (bps <= kLevels.front())
            return 0;
        if (bps >= kLevels.back())
            return kLevels.size() - 1;
        size_t best = 0;
        int64_t bestDiff = bps - kLevels[0];
        if (bestDiff < 0)
            bestDiff = -bestDiff;
        for (size_t i = 1; i < kLevels.size(); ++i) {
            int64_t diff = bps - kLevels[i];
            if (diff < 0)
                diff = -diff;
            if (diff < bestDiff) {
                bestDiff = diff;
                best = i;
            }
        }
        return best;
    }

    // Combines write/queue/reject/bandwidth signals so a single isolated spike
    // does not trigger false congestion.
    static bool isCongested(const BitrateSignals& sig, int64_t targetBps) {
        if (sig.writeErrDelta > 0)
            return true;
        if (sig.queueFrames >= 2 && sig.txRejectedDelta >= 2)
            return true;
        if (sig.txRejectedDelta >= 5)
            return true;
        if (sig.writeP95Us >= 50000 && sig.queueFrames >= 1)
            return true;
        if (targetBps > 0 && sig.dtUs >= 500000) {
            const double actualBps = (static_cast<double>(sig.txBytesDelta) * 8.0 * 1000000.0) /
                                     static_cast<double>(sig.dtUs);
            if (actualBps < static_cast<double>(targetBps) * 0.4 &&
                (sig.txRejectedDelta >= 1 || sig.queueFrames >= 2)) {
                return true;
            }
        }
        return false;
    }

    static bool isHealthy(const BitrateSignals& sig) {
        if (sig.txBytesDelta == 0)
            return false; // Idle window does not prove higher bitrate headroom.
        if (sig.writeErrDelta != 0 || sig.txRejectedDelta != 0)
            return false;
        if (sig.queueFrames > 1)
            return false;
        if (sig.writeP95Us > 0 && sig.writeP95Us >= 25000)
            return false;
        return true;
    }

    // Evaluates one ~1 s window. Returns true and sets outNewBps when a dynamic
    // SetParameter bitrate step is recommended. Call commitApplied() on success
    // or markUnsupported() on codec failure.
    bool evaluateWindow(const BitrateSignals& sig, int64_t& outNewBps) {
        outNewBps = currentBps_;
        if (!enabled_ || unsupported_)
            return false;

        if (isCongested(sig, currentBps_)) {
            healthyStreak_ = 0;
            ++congestedStreak_;
            if (congestedStreak_ >= kDownThreshold) {
                congestedStreak_ = 0;
                if (currentIdx_ > 0) {
                    lastProposedBps_ = kLevels[currentIdx_ - 1];
                    outNewBps = lastProposedBps_;
                    return true;
                }
            }
            return false;
        }

        congestedStreak_ = 0;
        if (isHealthy(sig)) {
            ++healthyStreak_;
            if (healthyStreak_ >= kUpThreshold) {
                healthyStreak_ = 0;
                if (currentIdx_ + 1 < kLevels.size()) {
                    lastProposedBps_ = kLevels[currentIdx_ + 1];
                    outNewBps = lastProposedBps_;
                    return true;
                }
            }
        } else {
            healthyStreak_ = 0;
        }
        return false;
    }

    void commitApplied(int64_t bps) {
        currentIdx_ = nearestLevelIndex(bps);
        currentBps_ = kLevels[currentIdx_];
        lastProposedBps_ = currentBps_;
        congestedStreak_ = 0;
        healthyStreak_ = 0;
        ++changes_;
    }

    void markUnsupported(int32_t rc = -1) {
        unsupported_ = true;
        lastUnsupportedRc_ = rc;
        lastProposedBps_ = currentBps_;
        congestedStreak_ = 0;
        healthyStreak_ = 0;
    }

  private:
    bool enabled_ = (HMDESK_ADAPT_BITRATE != 0);
    bool unsupported_ = false;
    int32_t lastUnsupportedRc_ = 0;
    size_t currentIdx_ = 2; // 5 Mbps default
    int64_t currentBps_ = HMDESK_ENC_BITRATE_BPS;
    int64_t lastProposedBps_ = HMDESK_ENC_BITRATE_BPS;
    int congestedStreak_ = 0;
    int healthyStreak_ = 0;
    uint64_t changes_ = 0;
};

} // namespace hm
