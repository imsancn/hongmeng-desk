// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 static idle capture throttling (no OHOS headers).
// Disabled by default (HMDESK_IDLE_THROTTLE=0).
// Separate from unattended standby zero-egress rules.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#ifndef HMDESK_IDLE_THROTTLE
#define HMDESK_IDLE_THROTTLE 0
#endif

namespace hm {

enum class ActivityReason : int {
    None = 0,
    Input = 1,
    KeyframeRequest = 2,
    AuthOrResume = 3,
    DisplayChange = 4,
    PixelChange = 5,
};

enum class IdleTier : int {
    Active = 0,
    Idle6Fps = 1,
    DeepIdle2Fps = 2,
};

inline const char* idleTierName(IdleTier t) {
    switch (t) {
    case IdleTier::Active:
        return "active";
    case IdleTier::Idle6Fps:
        return "idle_6fps";
    case IdleTier::DeepIdle2Fps:
        return "idle_2fps";
    default:
        return "active";
    }
}

class IdleThrottle {
  public:
    static constexpr int64_t kIdle6FpsMs = 2000;
    static constexpr int64_t kIdle2FpsMs = 10000;
    static constexpr int kTier6Fps = 6;
    static constexpr int kTier2Fps = 2;

    void reset(bool enabled = (HMDESK_IDLE_THROTTLE != 0), int64_t nowMs = 0) {
        enabled_.store(enabled);
        lastChangeMs_.store(nowMs);
        lastHash_.store(0);
        hasLastHash_.store(false);
        lastReason_.store(static_cast<int>(ActivityReason::None));
        wakeCount_.store(0);
    }

    bool enabled() const { return enabled_.load(); }

    void onActivity(int64_t nowMs, ActivityReason reason) {
        if (!enabled_.load())
            return;
        if (nowMs > 0)
            lastChangeMs_.store(nowMs);
        lastReason_.store(static_cast<int>(reason));
        wakeCount_.fetch_add(1);
    }

    // Wakes idle throttling strictly for authorized, valid, effective input events.
    // Unauthorized or invalid events leave throttle state completely untouched.
    bool onAuthorizedInput(int64_t nowMs, bool authorized, bool validEvent) {
        if (!enabled_.load() || !authorized || !validEvent)
            return false;
        onActivity(nowMs, ActivityReason::Input);
        return true;
    }

    // Sparse row-hash over an ALREADY-mapped CPU frame (16 rows x 32 pixels).
    // Never performs GPU readback or maps buffers itself.
    static uint64_t sparseRowHash(const uint8_t* data, int w, int h, size_t strideBytes) {
        if (!data || w <= 0 || h <= 0 || strideBytes < static_cast<size_t>(w) * 4)
            return 0;
        constexpr uint64_t kOffset = 14695981039346656037ULL;
        constexpr uint64_t kPrime = 1099511628211ULL;
        constexpr int kSampleRows = 16;
        constexpr int kSampleCols = 32;

        uint64_t hash = kOffset;
        const int rows = std::min(h, kSampleRows);
        const int cols = std::min(w, kSampleCols);
        for (int r = 0; r < rows; ++r) {
            const int y = (rows == 1) ? 0 : static_cast<int>((static_cast<int64_t>(r) * (h - 1)) / (rows - 1));
            const uint8_t* row = data + static_cast<size_t>(y) * strideBytes;
            for (int c = 0; c < cols; ++c) {
                const int x =
                    (cols == 1) ? 0 : static_cast<int>((static_cast<int64_t>(c) * (w - 1)) / (cols - 1));
                uint32_t px = 0;
                std::memcpy(&px, row + static_cast<size_t>(x) * 4, sizeof(px));
                // Ignore alpha byte noise when comparing RGB content.
                px &= 0x00FFFFFFu;
                hash ^= static_cast<uint64_t>(px);
                hash *= kPrime;
            }
        }
        return hash;
    }

    // Returns true if the sampled frame changed (and immediately wakes cadence).
    bool sampleMappedFrame(const uint8_t* data, int w, int h, size_t strideBytes, int64_t nowMs) {
        if (!enabled_.load() || !data || w <= 0 || h <= 0 || strideBytes < static_cast<size_t>(w) * 4)
            return false;
        const uint64_t hVal = sparseRowHash(data, w, h, strideBytes);
        const bool had = hasLastHash_.exchange(true);
        const uint64_t prev = lastHash_.exchange(hVal);
        if (!had || prev != hVal) {
            onActivity(nowMs, ActivityReason::PixelChange);
            return true;
        }
        return false;
    }

    IdleTier currentTier(int64_t nowMs) const {
        if (!enabled_.load())
            return IdleTier::Active;
        const int64_t last = lastChangeMs_.load();
        if (last <= 0 || nowMs <= last)
            return IdleTier::Active;
        const int64_t idleMs = nowMs - last;
        if (idleMs >= kIdle2FpsMs)
            return IdleTier::DeepIdle2Fps;
        if (idleMs >= kIdle6FpsMs)
            return IdleTier::Idle6Fps;
        return IdleTier::Active;
    }

    int targetFps(int64_t nowMs, int activeFps) const {
        const int base = activeFps > 0 ? activeFps : 60;
        switch (currentTier(nowMs)) {
        case IdleTier::DeepIdle2Fps:
            return std::min(base, kTier2Fps);
        case IdleTier::Idle6Fps:
            return std::min(base, kTier6Fps);
        case IdleTier::Active:
        default:
            return base;
        }
    }

    ActivityReason lastReason() const { return static_cast<ActivityReason>(lastReason_.load()); }
    uint64_t wakeCount() const { return wakeCount_.load(); }
    int64_t lastChangeMs() const { return lastChangeMs_.load(); }

  private:
    std::atomic<bool> enabled_{HMDESK_IDLE_THROTTLE != 0};
    std::atomic<int64_t> lastChangeMs_{0};
    std::atomic<uint64_t> lastHash_{0};
    std::atomic<bool> hasLastHash_{false};
    std::atomic<int> lastReason_{static_cast<int>(ActivityReason::None)};
    std::atomic<uint64_t> wakeCount_{0};
};

} // namespace hm
