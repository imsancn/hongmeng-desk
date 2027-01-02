// SPDX-License-Identifier: AGPL-3.0-only
#include "../../ohos/entry/src/main/cpp/controller/decoder_startup.h"
#include <cassert>

using hm_ctrl::DecoderStartup;
using hm_ctrl::StartupAction;
using hm_ctrl::videoWaitMs;

int main() {
    using A = StartupAction;
    DecoderStartup start;
    assert(start.check(10000, true, false, false, true) == A::Wait);

    // A still source can send a single key frame and then wait for a request.
    start.onPush(0, true);
    assert(start.check(299, true, false, false, true) == A::Wait);
    assert(start.check(300, true, false, false, false) == A::Wait);
    assert(start.check(300, true, false, false, true) == A::RequestKey);
    assert(start.check(799, true, false, false, true) == A::Wait);
    assert(start.check(800, true, false, false, false) == A::Wait);
    assert(start.check(800, true, false, false, true) == A::UseSoftware);

    // After a reopen, the software decoder may also require one more input.
    start = {};
    start.onPush(900, true);
    assert(start.check(1200, false, false, false, true) == A::RequestKey);
    start.onPush(1240, true);
    assert(start.check(1900, false, false, false, true) == A::Wait);
    assert(start.check(8000, false, false, false, true) == A::Wait);

    // Eight inputs including the first key, with a minimum time budget.
    start = {};
    for (int i = 0; i < 7; ++i)
        start.onPush(100 + i * 33, i == 0);
    assert(start.check(450, true, false, false, true) == A::Wait);
    start.onPush(440, false);
    assert(start.check(449, true, false, false, true) == A::Wait);
    assert(start.check(450, true, false, false, true) == A::UseSoftware);
    assert(start.check(450, false, false, false, true) == A::Wait);
    assert(start.check(450, true, true, false, true) == A::Wait);
    assert(start.check(899, true, true, false, true) == A::Wait);
    assert(start.check(900, true, true, false, true) == A::UseSoftware);
    assert(start.check(900, true, true, true, true) == A::Wait);
    assert(start.check(5000, true, false, true, true) == A::Wait);

    // Missing key markers retain the original four-packet guard. A late IDR
    // gets its full decoding budget and cannot trigger an immediate fallback.
    start = {};
    for (int i = 0; i < 12; ++i)
        start.onPush(10 + i * 33, false);
    assert(start.check(809, true, false, false, true) == A::Wait);
    assert(start.check(810, true, false, false, true) == A::UseSoftware);
    start.onPush(809, true);
    assert(start.check(810, true, false, false, true) == A::Wait);
    assert(start.check(1609, true, false, false, true) == A::UseSoftware);

    // No request or fallback once the first picture has been decoded.
    start = {};
    start.onPush(1, true);
    assert(start.check(301, true, false, true, true) == A::Wait);
    assert(start.check(5000, true, false, true, true) == A::Wait);

    // The callback after resume can carry a frame queued BEFORE the request.
    hm_ctrl::RefreshCheck check;
    check.onPush(true, 50000, 50);
    assert(!check.requestAnother(349, 33333, true));
    assert(check.requestAnother(350, 33333, true));
    assert(!check.requestAnother(800, 33333, true));
    check.onPush(false, 66667, 900);
    assert(!check.requestAnother(1200, 50000, true));
    // Target frame received, regular playback, hidden window and decoder
    // recreation must all suppress a follow-up. Zero is a valid first PTS.
    check.onPush(true, 0, 1);
    assert(!check.requestAnother(301, 0, true));
    check.onPush(true, 50000, 1);
    assert(!check.requestAnother(301, 66667, true));
    check.onPush(true, 50000, 1);
    check.onPush(false, 66667, 34);
    assert(!check.requestAnother(350, 33333, true));
    check.onPush(true, 50000, 1);
    assert(!check.requestAnother(299, 33333, false));
    assert(!check.requestAnother(301, 33333, true));
    check.onPush(true, 50000, 1);
    check = {};
    assert(!check.requestAnother(350, -1, true));

    assert(videoWaitMs(true, true, 99) == 1);
    assert(videoWaitMs(true, true, 100) == 12);
    assert(videoWaitMs(true, false, 10) == 12);
    assert(videoWaitMs(true, true, 500) == 32);
    assert(videoWaitMs(false, true, 10) == 50);
    assert(videoWaitMs(false, false, 9000) == 50);
}
