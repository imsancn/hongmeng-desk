// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T05a EncWatchdog (startup, no-slot, runtime stall, idle, standby).
#include "../../ohos/entry/src/main/cpp/host/enc_watchdog.h"
#include <cassert>

int main() {
    // 1. Startup stall: >= 4 pushed, 0 output, >= 800 ms since first push.
    {
        EncWatchdog wd;
        wd.reset(800);
        wd.onInputPushed(100);
        wd.onInputPushed(116);
        wd.onInputPushed(133);
        wd.onInputPushed(150);
        assert(wd.checkStall(899, false, false) == StallReason::None);
        assert(wd.checkStall(900, false, false) == StallReason::StartupStall);
        assert(wd.checkStall(950, true, false) == StallReason::None);  // standby suppresses
        assert(wd.checkStall(950, false, true) == StallReason::None);  // stopping suppresses
    }

    // 2. Never got an input slot: 0 pushed, 0 output, continuous demand >= 800 ms.
    {
        EncWatchdog wd;
        wd.reset(800);
        wd.onInputAttempt(100);
        wd.onInputAttempt(300);
        wd.onInputAttempt(600);
        assert(wd.checkStall(899, false, false) == StallReason::None);
        wd.onInputAttempt(900);
        assert(wd.checkStall(900, false, false) == StallReason::NoInputSlotStall);
    }

    // 3. Static / no new frames: single old attempt without continuous demand does NOT false-trip.
    {
        EncWatchdog wd;
        wd.reset(800);
        wd.onInputAttempt(100);
        wd.onInputPushed(100);
        wd.onOutputProgress(110);
        // No more input attempts for 2 seconds -> must stay None.
        assert(wd.checkStall(2100, false, false) == StallReason::None);
    }

    // 4. Runtime hang after prior valid outputs with continuous demand >= 800 ms.
    {
        EncWatchdog wd;
        wd.reset(800);
        wd.onInputAttempt(100);
        wd.onInputPushed(100);
        wd.onOutputProgress(115);
        // Demand resumes at 200 ms, output hangs.
        wd.onInputAttempt(200);
        wd.onInputAttempt(500);
        wd.onInputAttempt(800);
        assert(wd.checkStall(999, false, false) == StallReason::None);
        wd.onInputAttempt(1000);
        assert(wd.checkStall(1000, false, false) == StallReason::RuntimeStall);
    }

    // 5. Standby/stop clears demand; subsequent resume starts a fresh window.
    {
        EncWatchdog wd;
        wd.reset(800);
        wd.onInputAttempt(100);
        wd.onInputAttempt(700);
        wd.onStandbyOrStop();
        assert(wd.checkStall(950, false, false) == StallReason::None);
        wd.onInputAttempt(1000);
        assert(wd.checkStall(1799, false, false) == StallReason::None);
        wd.onInputAttempt(1800);
        assert(wd.checkStall(1800, false, false) == StallReason::NoInputSlotStall);
    }

    // 6. Normal output progress resets demand window.
    {
        EncWatchdog wd;
        wd.reset(800);
        wd.onInputAttempt(100);
        wd.onInputPushed(100);
        wd.onOutputProgress(600);
        wd.onInputAttempt(700);
        assert(wd.checkStall(1400, false, false) == StallReason::None);
    }

    return 0;
}
