// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "host.h"
#include <atomic>
#include <system_error>
#include <thread>

namespace hm {
// Scoped to one capture. Start lazily on the first local request, never per peer
// or per event. The media monitor owns start/stop and is the only fallback consumer.
class InputWorker {
    std::atomic<bool> stopping{false};
    std::thread worker;
    bool attempted = false;

  public:
    template <class Pump, class Release> void start(Pump pump, Release release) {
        if (attempted)
            return;
        attempted = true;
        try {
            worker = std::thread([this, pump, release] {
                while (!stopping.load()) {
                    pump();
                    // Queued input wakes immediately. The timeout services OS authorization,
                    // unattended transitions and revocation even on an idle desktop.
                    if (!hm_wait_input(16)) {
                        // Release held buttons even if the media owner is still blocked.
                        release();
                        return;
                    }
                }
            });
        } catch (const std::system_error&) {
            // Resource pressure: continue servicing input on the monitor.
        }
    }

    bool active() const { return worker.joinable(); }
    ~InputWorker() {
        stopping.store(true);
        if (worker.joinable())
            worker.join();
    }
};
} // namespace hm
