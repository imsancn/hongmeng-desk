// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 encoder backpressure result & stall watchdog (no OHOS headers).
#pragma once
#include <cstdint>
#include <mutex>

#ifndef HMDESK_ENC_WAIT_MS
#define HMDESK_ENC_WAIT_MS 2
#endif

#ifndef HMDESK_ENC_KEY_WAIT_MS
#define HMDESK_ENC_KEY_WAIT_MS 12
#endif

#ifndef HMDESK_ENC_STALL_MS
#define HMDESK_ENC_STALL_MS 800
#endif

enum class EncodeResult { Queued = 0, Busy = 1, Closing = 2, Fatal = 3 };

enum class StallReason { None = 0, StartupStall = 1, NoInputSlotStall = 2, RuntimeStall = 3 };

inline const char* stallReasonName(StallReason reason) {
    switch (reason) {
    case StallReason::StartupStall:
        return "startup_stall";
    case StallReason::NoInputSlotStall:
        return "no_input_slot_stall";
    case StallReason::RuntimeStall:
        return "runtime_stall";
    default:
        return "none";
    }
}

class EncWatchdog {
  public:
    void reset(int64_t stallThresholdMs = HMDESK_ENC_STALL_MS) {
        std::lock_guard<std::mutex> lock(mtx_);
        pushedCount_ = 0;
        outputCount_ = 0;
        firstPushMs_ = 0;
        lastOutputMs_ = 0;
        demandActive_ = false;
        demandSinceMs_ = 0;
        lastDemandMs_ = 0;
        stallMs_ = stallThresholdMs > 0 ? stallThresholdMs : 800;
        const int64_t half = stallMs_ / 2;
        recentDemandWindowMs_ = half > 250 ? half : 250;
    }

    void onInputAttempt(int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mtx_);
        lastDemandMs_ = nowMs;
        if (!demandActive_) {
            demandActive_ = true;
            demandSinceMs_ = nowMs;
        }
    }

    void onInputPushed(int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (pushedCount_ == 0)
            firstPushMs_ = nowMs;
        ++pushedCount_;
    }

    void onOutputProgress(int64_t nowMs) {
        std::lock_guard<std::mutex> lock(mtx_);
        ++outputCount_;
        lastOutputMs_ = nowMs;
        demandActive_ = false;
        demandSinceMs_ = 0;
    }

    void onStandbyOrStop() {
        std::lock_guard<std::mutex> lock(mtx_);
        demandActive_ = false;
        demandSinceMs_ = 0;
        lastDemandMs_ = 0;
    }

    StallReason checkStall(int64_t nowMs, bool isStandby, bool isStopping) const {
        if (isStandby || isStopping)
            return StallReason::None;
        std::lock_guard<std::mutex> lock(mtx_);
        // 1. Existing startup guard: >=4 pushed and 0 output for >= stallMs since first push.
        if (pushedCount_ >= 4 && outputCount_ == 0 && firstPushMs_ > 0 &&
            (nowMs - firstPushMs_) >= stallMs_) {
            return StallReason::StartupStall;
        }
        // 2. Runtime/no-slot guard: only trips when there is continuous recent input demand
        //    and no output progress for >= stallMs. Static/idle streams do not false-trip.
        if (demandActive_ && lastDemandMs_ > 0 && (nowMs - lastDemandMs_) <= recentDemandWindowMs_) {
            const int64_t anchor = (lastOutputMs_ > demandSinceMs_) ? lastOutputMs_ : demandSinceMs_;
            if (anchor > 0 && (nowMs - anchor) >= stallMs_) {
                return (outputCount_ == 0 && pushedCount_ == 0) ? StallReason::NoInputSlotStall
                                                                : StallReason::RuntimeStall;
            }
        }
        return StallReason::None;
    }

  private:
    mutable std::mutex mtx_;
    int64_t pushedCount_ = 0;
    int64_t outputCount_ = 0;
    int64_t firstPushMs_ = 0;
    int64_t lastOutputMs_ = 0;
    bool demandActive_ = false;
    int64_t demandSinceMs_ = 0;
    int64_t lastDemandMs_ = 0;
    int64_t stallMs_ = HMDESK_ENC_STALL_MS;
    int64_t recentDemandWindowMs_ = 400;
};
