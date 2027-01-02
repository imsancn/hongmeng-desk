// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace hm_ctrl {

enum class StartupAction { Wait, RequestKey, UseSoftware };

// Decoder-thread only. A static desktop may send one IDR and nothing else.
// Count successful pushes, not network traffic, and never keep packet data.
class DecoderStartup {
  public:
    void onPush(int64_t nowMs, bool key) {
        if (firstInput_ < 0)
            firstInput_ = nowMs;
        if (key && firstKey_ < 0)
            firstKey_ = nowMs;
        if (inputs_ < 4)
            ++inputs_;
        if (firstKey_ >= 0 && sinceKey_ < 8)
            ++sinceKey_;
    }

    StartupAction check(int64_t nowMs, bool hardware, bool preferSurface, bool decoded, bool visible) {
        if (decoded || firstInput_ < 0 || !visible)
            return StartupAction::Wait;
        const int64_t elapsed = nowMs - firstInput_;
        // Allow a real key frame and its successors time to decode. A pending
        // XComponent must get its normal warm-up budget, even in buffer mode.
        if (hardware && !preferSurface && sinceKey_ >= 8 && nowMs - firstKey_ >= 350)
            return StartupAction::UseSoftware;
        const bool stalled = firstKey_ >= 0 ? nowMs - firstKey_ >= 800 : (inputs_ >= 4 && elapsed >= 800);
        if (hardware && stalled)
            return StartupAction::UseSoftware;
        // Some decoders need another input to release the first picture.
        // One request per decoder open is enough. Never keep a still peer busy.
        if (!requested_ && inputs_ < 4 && elapsed >= 300) {
            requested_ = true;
            return StartupAction::RequestKey;
        }
        return StartupAction::Wait;
    }

  private:
    int64_t firstInput_ = -1;
    int64_t firstKey_ = -1;
    int inputs_ = 0;
    int sinceKey_ = 0;
    bool requested_ = false;
};

// A decoder with one frame of delay can emit the picture BEFORE a manual
// refresh and then hold the new picture until its next input. Track only
// the first packet after an explicit refresh. Any later input already gives
// the decoder that opportunity, so it cancels the check.
class RefreshCheck {
  public:
    void onPush(bool requested, int64_t ptsUs, int64_t nowMs) {
        targetPts_ = requested ? ptsUs : -1;
        since_ = nowMs;
    }

    bool requestAnother(int64_t nowMs, int64_t outputPts, bool visible) {
        if (targetPts_ < 0)
            return false;
        if (!visible || outputPts >= targetPts_) {
            targetPts_ = -1;
            return false;
        }
        if (nowMs - since_ < 300)
            return false;
        targetPts_ = -1;
        return true;
    }

  private:
    int64_t targetPts_ = -1;
    int64_t since_ = 0;
};

// ctrl_wait_video wakes on new packets or disconnect. Only poll quickly
// while awaiting a fresh CPU-buffer callback. Surface callbacks render
// independently and a reordered last frame may remain in flight indefinitely.
inline uint32_t videoWaitMs(bool visible, bool waitingForBuffer, int64_t sincePacketMs) {
    if (!visible)
        return 50;
    if (waitingForBuffer && sincePacketMs < 100)
        return 1;
    return sincePacketMs < 500 ? 12 : 32;
}

} // namespace hm_ctrl
