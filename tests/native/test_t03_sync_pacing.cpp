// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T03 RationalPacer & notification/sync state invariants.
#include "../../ohos/entry/src/main/cpp/host/pacer.h"
#include <cassert>
#include <cstdint>

int main() {
    using display_surface::RationalPacer;
    constexpr int64_t kMs = 1000000LL;
    constexpr int64_t kUs = 1000LL;

    // 1. 60 Hz drift-free schedule: exact 1/60s ticks accept slightly early arrivals (<= 1.5 ms)
    //    without halving to 30 fps.
    {
        RationalPacer p(60, 1500);
        int accepted = 0;
        // Simulate 120 frames arriving ~1.0 ms early on alternating frames (jitter around 60 Hz).
        for (int i = 0; i < 120; ++i) {
            const int64_t baseNs = (static_cast<int64_t>(i) * 1000000000LL) / 60;
            const int64_t arrivalNs = baseNs - (i > 0 && (i % 2) == 1 ? 1000 * kUs : 0);
            if (p.isDue(arrivalNs)) {
                ++accepted;
                p.onConsumed(arrivalNs);
            }
        }
        assert(accepted == 120);
    }

    // 2. Empty wakeup does not consume a tick.
    {
        RationalPacer p(60, 1500);
        assert(p.isDue(0));
        p.onConsumed(0);
        const int64_t deadlineAfterFirst = p.nextDeadlineNs();
        // Simulated empty wakeup (no_buffer / fence timeout): do NOT call onConsumed.
        assert(!p.isDue(5 * kMs));
        assert(p.nextDeadlineNs() == deadlineAfterFirst);
    }

    // 3. Missed periods are skipped without bursting catch-up frames.
    {
        RationalPacer p(60, 1500);
        assert(p.isDue(0));
        p.onConsumed(0);
        const int64_t jumpNs = 100 * kMs; // skipped ~6 frames
        assert(p.isDue(jumpNs));
        p.onConsumed(jumpNs);
        // Next frame must be in the future, not immediately due for catch-up!
        assert(!p.isDue(jumpNs + 1 * kMs));
        assert(p.nextDeadlineNs() > jumpNs + 1500 * kUs);
    }

    // 4. Standby reset restores immediate first frame on resume.
    {
        RationalPacer p(15, 1500);
        assert(p.isDue(0));
        p.onConsumed(0);
        assert(!p.isDue(10 * kMs));
        p.reset();
        assert(p.isDue(10 * kMs));
    }

    // 5. 15 Hz pacing rejects rapid 60 Hz duplicates while accepting ~66.67 ms ticks.
    {
        RationalPacer p(15, 1500);
        assert(p.isDue(0));
        p.onConsumed(0);
        assert(!p.isDue(16 * kMs));
        assert(!p.isDue(33 * kMs));
        assert(!p.isDue(50 * kMs));
        assert(p.isDue(66 * kMs));
        p.onConsumed(66 * kMs);
        assert(!p.isDue(80 * kMs));
    }

    return 0;
}
