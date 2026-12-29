// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 screen-capture max frame-rate hint state machine (no OHOS headers).
#pragma once
#include <cstdint>

#ifndef HMDESK_ENABLE_RATE_HINT
#define HMDESK_ENABLE_RATE_HINT 1
#endif

namespace hm {

enum class RateErrKind { Ok = 0, Unsupported = 1, RecoverableTransient = 2, Permanent = 3 };

// Matches OH_AVSCREEN_CAPTURE_ErrCode in native_avscreen_capture_errors.h:
// 0 = OK, 4 = IO, 5 = TIMEOUT, 8 = INVALID_STATE, 9 = UNSUPPORT.
inline RateErrKind classifyCaptureRateErr(int32_t rc) {
    switch (rc) {
    case 0:
        return RateErrKind::Ok;
    case 9:
        return RateErrKind::Unsupported;
    case 4:
    case 5:
    case 8:
        return RateErrKind::RecoverableTransient;
    default:
        return RateErrKind::Permanent;
    }
}

struct RateState {
    int applied = -1; // -1 = unknown
    int desired = 0;
    int attempts = 0;
    int64_t retryAtNs = 0; // 0 = no pending retry
    bool rejectedForTarget = false;
    bool unsupported = false;

    void resetForCapture() {
        applied = -1;
        desired = 0;
        attempts = 0;
        retryAtNs = 0;
        rejectedForTarget = false;
        unsupported = false;
    }

    bool shouldApply(int target, int64_t nowNs, bool enabled = (HMDESK_ENABLE_RATE_HINT != 0)) {
        if (target != desired) {
            desired = target;
            attempts = 0;
            retryAtNs = 0;
            rejectedForTarget = false;
            // Preserve `unsupported` for the entire capture generation.
        }
        if (!enabled || unsupported || target <= 0 || applied == target || rejectedForTarget)
            return false;
        return retryAtNs == 0 || nowNs >= retryAtNs;
    }

    void recordResult(int target, int32_t rc, int64_t nowNs, int64_t retryDelayNs = 50000000LL) {
        if (target != desired) {
            desired = target;
            attempts = 0;
            rejectedForTarget = false;
        }
        ++attempts;
        switch (classifyCaptureRateErr(rc)) {
        case RateErrKind::Ok:
            applied = target;
            retryAtNs = 0;
            rejectedForTarget = false;
            break;
        case RateErrKind::Unsupported:
            unsupported = true;
            retryAtNs = 0;
            break;
        case RateErrKind::RecoverableTransient:
            if (attempts == 1) {
                retryAtNs = nowNs + retryDelayNs;
            } else {
                rejectedForTarget = true;
                retryAtNs = 0;
            }
            break;
        case RateErrKind::Permanent:
            rejectedForTarget = true;
            retryAtNs = 0;
            break;
        }
    }

    void cancelPendingRetry() { retryAtNs = 0; }
};

} // namespace hm
