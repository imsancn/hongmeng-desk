// SPDX-License-Identifier: AGPL-3.0-only
// Pure C++17 bounded immutable frame snapshot pool (no OHOS/N-API headers).
#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace hm_ctrl {

struct FrameSnapshot {
    uint64_t generation = 0;
    uint64_t seq = 0;
    int width = 0;
    int height = 0;
    int previewW = 0;
    int previewH = 0;
    std::vector<uint8_t> rgba;
};

inline bool calcRgbaBytes(int w, int h, size_t& outBytes) {
    if (w < 64 || h < 64 || w > 7680 || h > 4320)
        return false;
    const uint64_t pixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    if (pixels > std::numeric_limits<size_t>::max() / 4)
        return false;
    const uint64_t bytes = pixels * 4;
    if (bytes == 0 || bytes > (256ULL * 1024ULL * 1024ULL))
        return false;
    outBytes = static_cast<size_t>(bytes);
    return true;
}

class SnapshotStore {
  public:
    static constexpr size_t kMaxPoolSlots = 3;

    // Resets session generation, clears latest snapshot, seq, and pool reuse state.
    uint64_t resetGeneration() {
        std::lock_guard<std::mutex> lock(mtx_);
        ++generation_;
        seq_ = 0;
        lastReadSeq_ = 0;
        latest_.reset();
        pool_.clear();
        return generation_;
    }

    uint64_t currentGeneration() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return generation_;
    }

    // Returns a writable slot not currently referenced by any reader or latest_.
    // Reuses an idle slot from the bounded 3-slot pool or allocates a fresh one.
    std::shared_ptr<FrameSnapshot> acquireWritableSlot(int width, int height, int previewW, int previewH) {
        size_t expected = 0;
        if (!calcRgbaBytes(width, height, expected) || !calcRgbaBytes(previewW, previewH, expected))
            return nullptr;
        std::shared_ptr<FrameSnapshot> slot;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (auto& candidate : pool_) {
                if (candidate && candidate.use_count() == 1 && candidate != latest_) {
                    slot = candidate;
                    break;
                }
            }
            if (!slot) {
                if (pool_.size() >= kMaxPoolSlots)
                    return nullptr;
                slot = std::make_shared<FrameSnapshot>();
                pool_.push_back(slot);
            }
        }
        slot->width = width;
        slot->height = height;
        slot->previewW = previewW;
        slot->previewH = previewH;
        slot->rgba.resize(expected);
        return slot;
    }

    // Publishes `slot` atomically under lock if `expectedGen` still matches.
    // Returns true if published, false if stale/invalid.
    bool publish(uint64_t expectedGen, std::shared_ptr<FrameSnapshot> slot, uint64_t& replacedBeforeRead) {
        if (!slot)
            return false;
        size_t expected = 0;
        if (!calcRgbaBytes(slot->previewW, slot->previewH, expected) || slot->rgba.size() != expected)
            return false;
        std::lock_guard<std::mutex> lock(mtx_);
        if (expectedGen != generation_)
            return false;
        if (latest_ && latest_->seq > lastReadSeq_)
            ++replacedBeforeRead;
        slot->generation = generation_;
        slot->seq = ++seq_;
        latest_ = std::move(slot);
        return true;
    }

    // O(1) under lock: returns nullptr if empty or not newer than (afterGen, afterSeq).
    std::shared_ptr<const FrameSnapshot> readLatest(uint64_t afterGen, uint64_t afterSeq) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!latest_ || latest_->generation == 0)
            return nullptr;
        if (latest_->generation == afterGen && latest_->seq <= afterSeq)
            return nullptr;
        lastReadSeq_ = latest_->seq;
        return latest_;
    }

    std::shared_ptr<const FrameSnapshot> readLatestAny() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!latest_ || latest_->generation == 0)
            return nullptr;
        lastReadSeq_ = latest_->seq;
        return latest_;
    }

    struct Meta {
        uint64_t generation = 0;
        uint64_t seq = 0;
        int width = 0;
        int height = 0;
        int previewW = 0;
        int previewH = 0;
    };

    Meta latestMeta() const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!latest_)
            return {generation_, 0, 0, 0, 0, 0};
        return {latest_->generation, latest_->seq, latest_->width,
                latest_->height,     latest_->previewW, latest_->previewH};
    }

  private:
    mutable std::mutex mtx_;
    uint64_t generation_ = 0;
    uint64_t seq_ = 0;
    uint64_t lastReadSeq_ = 0;
    std::shared_ptr<FrameSnapshot> latest_;
    std::vector<std::shared_ptr<FrameSnapshot>> pool_;
};

} // namespace hm_ctrl
