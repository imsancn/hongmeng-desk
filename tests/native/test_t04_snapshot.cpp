// SPDX-License-Identifier: AGPL-3.0-only
// Native unit tests for T04 bounded immutable SnapshotStore.
#include "../../ohos/entry/src/main/cpp/controller/frame_snapshot.h"
#include <cassert>
#include <cstdint>

int main() {
    using namespace hm_ctrl;

    // 1. Overflow & invalid dimension rejection.
    {
        size_t bytes = 0;
        assert(!calcRgbaBytes(0, 720, bytes));
        assert(!calcRgbaBytes(1280, -1, bytes));
        assert(!calcRgbaBytes(10000, 10000, bytes));
        assert(calcRgbaBytes(1920, 1080, bytes));
        assert(bytes == 1920ULL * 1080ULL * 4ULL);
    }

    // 2. Empty store returns nullptr.
    {
        SnapshotStore store;
        assert(!store.readLatest(0, 0));
        assert(!store.readLatestAny());
        assert(!store.acquireWritableSlot(0, 0, 0, 0));
    }

    // 3. Same-seq dedup & immutable snapshot reading.
    {
        SnapshotStore store;
        const uint64_t gen = store.resetGeneration();
        auto slot = store.acquireWritableSlot(128, 72, 128, 72);
        assert(slot != nullptr);
        slot->rgba[0] = 42;
        uint64_t replaced = 0;
        assert(store.publish(gen, slot, replaced));
        assert(replaced == 0);

        auto r1 = store.readLatest(gen, 0);
        assert(r1 && r1->generation == gen && r1->seq == 1 && r1->rgba[0] == 42);
        // Same (gen, seq) must return nullptr (no redundant PixelMap creation).
        assert(!store.readLatest(r1->generation, r1->seq));
    }

    // 4. Slow UI: multiple publishes before read increment replacedBeforeRead.
    {
        SnapshotStore store;
        const uint64_t gen = store.resetGeneration();
        uint64_t replaced = 0;
        for (int i = 0; i < 4; ++i) {
            auto s = store.acquireWritableSlot(64, 64, 64, 64);
            s->rgba[0] = static_cast<uint8_t>(i + 1);
            assert(store.publish(gen, s, replaced));
        }
        assert(replaced == 3);
        auto latest = store.readLatest(gen, 0);
        assert(latest && latest->seq == 4 && latest->rgba[0] == 4);
    }

    // 5. Resolution switch updates dimensions atomically with the pixels.
    {
        SnapshotStore store;
        const uint64_t gen = store.resetGeneration();
        uint64_t replaced = 0;
        auto s1 = store.acquireWritableSlot(128, 72, 128, 72);
        assert(store.publish(gen, s1, replaced));
        auto s2 = store.acquireWritableSlot(320, 180, 320, 180);
        assert(store.publish(gen, s2, replaced));
        auto got = store.readLatest(gen, 0);
        assert(got && got->width == 320 && got->height == 180 &&
               got->rgba.size() == 320ULL * 180ULL * 4ULL);
    }

    // 6. Close / reconnect generation reset rejects stale late callback.
    {
        SnapshotStore store;
        const uint64_t g1 = store.resetGeneration();
        auto stale = store.acquireWritableSlot(64, 64, 64, 64);
        const uint64_t g2 = store.resetGeneration();
        assert(g2 > g1);
        uint64_t replaced = 0;
        assert(!store.publish(g1, stale, replaced));
        assert(!store.readLatest(0, 0));

        auto fresh = store.acquireWritableSlot(64, 64, 64, 64);
        assert(store.publish(g2, fresh, replaced));
        auto got = store.readLatest(g1, 999);
        assert(got && got->generation == g2 && got->seq == 1);
    }

    // 7. Busy readers must not turn the three-slot pool into unbounded
    // overflow allocations. The next publication can reuse a released slot.
    {
        SnapshotStore store;
        const auto generation = store.resetGeneration();
        uint64_t replaced = 0;
        std::shared_ptr<const FrameSnapshot> readers[SnapshotStore::kMaxPoolSlots];
        for (auto& reader : readers) {
            auto slot = store.acquireWritableSlot(128, 72, 128, 72);
            assert(slot && store.publish(generation, std::move(slot), replaced));
            reader = store.readLatestAny();
        }
        assert(!store.acquireWritableSlot(128, 72, 128, 72));
        readers[0].reset();
        auto fresh = store.acquireWritableSlot(320, 180, 320, 180);
        assert(fresh && store.publish(generation, std::move(fresh), replaced));
        assert(readers[1]->width == 128 && store.latestMeta().width == 320);
    }

    return 0;
}
