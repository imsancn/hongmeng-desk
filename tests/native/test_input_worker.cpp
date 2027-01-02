// SPDX-License-Identifier: AGPL-3.0-only
// No OS input APIs. The monitor is deliberately idle while a drag arrives and
// the session ends. Both dispatch and release must run on the same consumer.
#include "../../ohos/entry/src/main/cpp/host/input_worker.h"
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace {
std::mutex gate;
std::condition_variable changed;
bool waiting = false, pending = false, terminal = false, held = false, released = false;
std::thread::id consumer;
} // namespace

extern "C" bool hm_wait_input(uint32_t timeoutMs) {
    std::unique_lock<std::mutex> lock(gate);
    waiting = true;
    changed.notify_all();
    changed.wait_for(lock, std::chrono::milliseconds(timeoutMs), [] { return pending || terminal; });
    waiting = false;
    return !terminal;
}

int main() {
    using namespace std::chrono_literals;
    const auto monitor = std::this_thread::get_id();
    {
        hm::InputWorker worker;
        assert(!worker.active());
        worker.start(
            [&] {
                std::lock_guard<std::mutex> lock(gate);
                assert(std::this_thread::get_id() != monitor);
                if (pending) {
                    consumer = std::this_thread::get_id();
                    held = true;
                    pending = false;
                    changed.notify_all();
                }
            },
            [] {
                std::lock_guard<std::mutex> lock(gate);
                assert(held && !released && consumer == std::this_thread::get_id());
                held = false;
                released = true;
                changed.notify_all();
            });
        assert(worker.active());
        worker.start([] { assert(false); }, [] { assert(false); });
        std::unique_lock<std::mutex> lock(gate);
        assert(changed.wait_for(lock, 2s, [] { return waiting; }));
        pending = true;
        changed.notify_all();
        assert(changed.wait_for(lock, 2s, [] { return held; }));
        terminal = true;
        changed.notify_all();
        assert(changed.wait_for(lock, 2s, [] { return released; }));
    }
    assert(released && !held && !waiting);

    // Destruction also joins a nonterminal, idle worker before the capture is reused.
    terminal = false;
    {
        hm::InputWorker worker;
        worker.start([] {}, [] { assert(false); });
        std::unique_lock<std::mutex> lock(gate);
        assert(changed.wait_for(lock, 2s, [] { return waiting; }));
    }
    assert(!waiting);
}
