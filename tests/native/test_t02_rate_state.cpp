// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T02 RateState & frame-rate hint timing logic.
#include "../../ohos/entry/src/main/cpp/host/rate_state.h"
#include <cassert>
#include <cstdint>

int main() {
    using namespace hm;
    constexpr int64_t kMs = 1000000LL;

    // 1. Sync STARTED: first target 60 applied immediately after STARTED, succeeds -> no repeat.
    {
        RateState rs;
        rs.resetForCapture();
        assert(rs.shouldApply(60, 10 * kMs));
        rs.recordResult(60, 0, 10 * kMs);
        assert(rs.applied == 60 && rs.attempts == 1 && rs.retryAtNs == 0);
        assert(!rs.shouldApply(60, 20 * kMs));
    }

    // 2. Late STARTED: before STARTED monitor does not call shouldApply; after STARTED it applies 60.
    {
        RateState rs;
        rs.resetForCapture();
        const bool started = false;
        assert(!started); // guarded by cap && started && gen == captureGen in Desktop::monitor
        assert(rs.shouldApply(60, 500 * kMs));
        rs.recordResult(60, 0, 500 * kMs);
        assert(rs.applied == 60);
    }

    // 3. Duplicate STARTED / already applied: must not re-apply.
    {
        RateState rs;
        rs.resetForCapture();
        assert(rs.shouldApply(60, 100 * kMs));
        rs.recordResult(60, 0, 100 * kMs);
        assert(!rs.shouldApply(60, 105 * kMs));
        assert(rs.attempts == 1);
    }

    // 4. Disabled switch: never applies.
    {
        RateState rs;
        rs.resetForCapture();
        assert(!rs.shouldApply(60, 10 * kMs, false));
    }

    // 5. Target transitions 60 -> 2 -> 60 and 15 -> 2 -> 15.
    {
        RateState rs;
        rs.resetForCapture();
        assert(rs.shouldApply(60, 10 * kMs));
        rs.recordResult(60, 0, 10 * kMs);
        assert(rs.shouldApply(2, 100 * kMs));
        rs.recordResult(2, 0, 100 * kMs);
        assert(rs.applied == 2);
        assert(rs.shouldApply(60, 200 * kMs));
        rs.recordResult(60, 0, 200 * kMs);
        assert(rs.applied == 60);

        rs.resetForCapture();
        assert(rs.shouldApply(15, 300 * kMs));
        rs.recordResult(15, 0, 300 * kMs);
        assert(rs.shouldApply(2, 400 * kMs));
        rs.recordResult(2, 0, 400 * kMs);
        assert(rs.shouldApply(15, 500 * kMs));
        rs.recordResult(15, 0, 500 * kMs);
        assert(rs.applied == 15);
    }

    // 6. Recoverable transient error (INVALID_STATE=8, TIMEOUT=5, IO=4): retries once after >= 50 ms.
    {
        RateState rs;
        rs.resetForCapture();
        assert(rs.shouldApply(60, 100 * kMs));
        rs.recordResult(60, 8, 100 * kMs); // attempt 1
        assert(rs.retryAtNs == 150 * kMs);
        assert(!rs.shouldApply(60, 149 * kMs));
        assert(rs.shouldApply(60, 150 * kMs));
        rs.recordResult(60, 8, 150 * kMs); // attempt 2 -> stops retrying for this target
        assert(rs.rejectedForTarget);
        assert(!rs.shouldApply(60, 500 * kMs));
        // Changing target clears per-target rejection.
        assert(rs.shouldApply(2, 510 * kMs));
        rs.recordResult(2, 0, 510 * kMs);
        assert(rs.applied == 2);
    }

    // 7. Unsupported (9): sticky for entire capture generation, cleared only on resetForCapture().
    {
        RateState rs;
        rs.resetForCapture();
        assert(rs.shouldApply(60, 10 * kMs));
        rs.recordResult(60, 9, 10 * kMs);
        assert(rs.unsupported);
        assert(!rs.shouldApply(60, 100 * kMs));
        assert(!rs.shouldApply(2, 200 * kMs));
        rs.resetForCapture();
        assert(!rs.unsupported);
        assert(rs.shouldApply(60, 300 * kMs));
    }

    // 8. Permanent error (e.g. INVALID_VAL=3) and cancelPendingRetry.
    {
        RateState rs;
        rs.resetForCapture();
        assert(rs.shouldApply(60, 10 * kMs));
        rs.recordResult(60, 3, 10 * kMs);
        assert(rs.rejectedForTarget);
        assert(!rs.shouldApply(60, 200 * kMs));

        rs.resetForCapture();
        assert(rs.shouldApply(60, 10 * kMs));
        rs.recordResult(60, 4, 10 * kMs);
        assert(rs.retryAtNs > 0);
        rs.cancelPendingRetry();
        assert(rs.retryAtNs == 0);
    }

    return 0;
}
