// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../shared/perf_obs.h"
#include "host.h"
#include <multimodalinput/oh_input_manager.h>
#include <multimodalinput/oh_key_code.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>
#include <time.h>

namespace hm {
#if HMDESK_PERF_OBS
struct PointerPerf {
    uint64_t moves = 0, merged = 0;
    perf::Hist queueUs{}, applyUs{};
};
#endif

static_assert(KEYCODE_A == 2017 && KEYCODE_0 == 2000 && KEYCODE_CTRL_LEFT == 2072 && KEYCODE_ENTER == 2054 &&
              KEYCODE_F12 == 2101 && KEYCODE_NUMPAD_EQUALS == 2120);

class Input {
    using Clock = std::chrono::steady_clock;
#if HMDESK_PERF_OBS
    // Separate from the injection gate: collecting a window never waits on an OS call.
    std::mutex perfGate;
    PointerPerf pointerPerf{};
#endif
    std::mutex gate;
    std::vector<int> heldKeys;
    int heldButtons = 0, x = 0, y = 0;
    int width = 0, height = 0, screen = 0;
    bool requested = false;
    uint32_t activeSession = 0;
    Clock::time_point queryAt{}, deadline{};
    // Callback has no user data in API 23. It cannot grant input by itself.
    inline static std::atomic<int> notification{-1};
    static void onGrant(Input_InjectionStatus value) { notification = static_cast<int>(value); }

    static int64_t nowUs() {
        struct timespec ts {};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
    }

    static int button(int mask) {
        if (mask & 1)
            return MOUSE_BUTTON_LEFT;
        if (mask & 2)
            return MOUSE_BUTTON_RIGHT;
        if (mask & 4)
            return MOUSE_BUTTON_MIDDLE;
        return MOUSE_BUTTON_NONE;
    }

    int mouse(int action, int mask, int axis = -1, float amount = 0) {
        auto* event = OH_Input_CreateMouseEvent();
        if (!event)
            return -302;
        OH_Input_SetMouseEventAction(event, action);
        if (mask)
            OH_Input_SetMouseEventButton(event, button(mask));
        if (axis >= 0) {
            OH_Input_SetMouseEventAxisType(event, axis);
            OH_Input_SetMouseEventAxisValue(event, amount);
        }
        OH_Input_SetMouseEventDisplayId(event, screen);
        OH_Input_SetMouseEventDisplayX(event, x);
        OH_Input_SetMouseEventDisplayY(event, y);
        OH_Input_SetMouseEventGlobalX(event, x);
        OH_Input_SetMouseEventGlobalY(event, y);
        OH_Input_SetMouseEventActionTime(event, nowUs());
        int rc = OH_Input_InjectMouseEventGlobal(event);
        OH_Input_DestroyMouseEvent(&event);
        return rc;
    }

    static int key(int code, bool down) {
        if (code < KEYCODE_0 || code > KEYCODE_NUMPAD_EQUALS)
            return -303;
        auto* event = OH_Input_CreateKeyEvent();
        if (!event)
            return -304;
        OH_Input_SetKeyEventKeyCode(event, code);
        OH_Input_SetKeyEventAction(event, down ? KEY_ACTION_DOWN : KEY_ACTION_UP);
        OH_Input_SetKeyEventActionTime(event, nowUs());
        int rc = OH_Input_InjectKeyEvent(event);
        OH_Input_DestroyKeyEvent(&event);
        return rc;
    }

    int wheel(int axis, int value) {
        if (!value)
            return INPUT_SUCCESS;
        int rc = mouse(MOUSE_ACTION_AXIS_BEGIN, 0, axis);
        const int steps = std::abs(std::clamp(value, -20, 20));
        for (int n = 0; n < steps && rc == INPUT_SUCCESS; ++n) {
            if (!hm_status().control)
                break;
            rc = mouse(MOUSE_ACTION_AXIS_UPDATE, 0, axis, value > 0 ? 45.f : -45.f);
        }
        const int end = mouse(MOUSE_ACTION_AXIS_END, 0, axis);
        return rc == INPUT_SUCCESS ? end : rc;
    }

    int apply(const InputEvent& e, bool& effective) {
        effective = false;
        if (e.kind >= 1 && e.kind <= 3) {
            if (e.x >= 0 && e.y >= 0 && e.x < width && e.y < height) {
                x = std::max(e.x, 1);
                y = std::max(e.y, 1);
            } else if (e.kind != 3)
                return -305;
            if (e.kind == 1) {
                const int rc = mouse(MOUSE_ACTION_MOVE, heldButtons);
                effective = (rc == INPUT_SUCCESS);
                return rc;
            }
            if (e.code != 1 && e.code != 2 && e.code != 4)
                return -306;
            const bool down = e.kind == 2;
            if (bool(heldButtons & e.code) == down)
                return INPUT_SUCCESS;
            const int rc = mouse(down ? MOUSE_ACTION_BUTTON_DOWN : MOUSE_ACTION_BUTTON_UP, e.code);
            if (rc == INPUT_SUCCESS) {
                heldButtons ^= e.code;
                effective = true;
            }
            return rc;
        }
        if (e.kind == 4) {
            if (e.x == 0 && e.y == 0)
                return INPUT_SUCCESS;
            const int rc = wheel(MOUSE_AXIS_SCROLL_VERTICAL, e.y);
            const int out = rc == INPUT_SUCCESS ? wheel(MOUSE_AXIS_SCROLL_HORIZONTAL, e.x) : rc;
            effective = (out == INPUT_SUCCESS);
            return out;
        }
        if (e.kind != 5 && e.kind != 6)
            return -307;
        const bool down = e.kind == 5;
        auto held = std::find(heldKeys.begin(), heldKeys.end(), e.code);
        if (!down && held == heldKeys.end())
            return INPUT_SUCCESS;
        const int rc = key(e.code, down);
        if (rc == INPUT_SUCCESS) {
            if (down && held == heldKeys.end())
                heldKeys.push_back(e.code);
            else if (!down)
                heldKeys.erase(held);
            effective = true;
        }
        return rc;
    }

    void releaseHeldLocked() {
        activeSession = 0;
        for (int mask : {1, 2, 4}) {
            if (heldButtons & mask)
                mouse(MOUSE_ACTION_BUTTON_UP, mask);
        }
        heldButtons = 0;
        for (auto it = heldKeys.rbegin(); it != heldKeys.rend(); ++it)
            key(*it, false);
        heldKeys.clear();
    }

    void revokeLocked() {
        hm_control(false);
        grant = UNAUTHORIZED;
        releaseHeldLocked();
        if (requested)
            OH_Input_CancelInjection();
        requested = false;
        notification = -1;
    }

  public:
    std::atomic<int> grant{UNAUTHORIZED}, error{0};

#if HMDESK_PERF_OBS
    PointerPerf takePointerPerf() {
        std::lock_guard<std::mutex> lock(perfGate);
        const auto out = pointerPerf;
        pointerPerf = {};
        return out;
    }
#endif

    void reset(int w, int h, int displayId) {
        std::lock_guard<std::mutex> lock(gate);
        width = w;
        height = h;
        screen = displayId;
        x = w / 2;
        y = h / 2;
        error = 0;
        activeSession = 0;
#if HMDESK_PERF_OBS
        takePointerPerf();
#endif
    }

    void revoke() {
        std::lock_guard<std::mutex> lock(gate);
        revokeLocked();
    }

    int request() {
        std::lock_guard<std::mutex> lock(gate);
        const auto status = hm_status();
        const bool canRequest =
            status.unattended ? status.phase == LEASE_READY : status.phase == SHARING && status.sent > 0;
        if (requested || !canRequest || status.inputLimit || !status.remaining)
            return -308;
        notification = -1;
        error = 0;
        grant = AUTHORIZING;
        requested = true;
        queryAt = {};
        deadline = Clock::now() + std::chrono::seconds(30);
        const int rc = OH_Input_RequestInjection(onGrant);
        if (rc == INPUT_SUCCESS || rc == INPUT_INJECTION_AUTHORIZING || rc == INPUT_INJECTION_AUTHORIZED)
            return 0;
        requested = false;
        grant = UNAUTHORIZED;
        error = rc;
        return rc;
    }

    // This is called by the local "Activate" button, never by a peer.
    bool activate(bool expectedInput) {
        std::lock_guard<std::mutex> lock(gate);
        if (hm_status().phase != LEASE_READY || grant == AUTHORIZING)
            return false;
        const bool allow = requested && grant == AUTHORIZED;
        // The local owner must confirm precisely the rights shown on the button.
        if (allow != expectedInput)
            return false;
        if (allow) {
            Input_InjectionStatus status = UNAUTHORIZED;
            if (notification.load() == UNAUTHORIZED ||
                OH_Input_QueryAuthorizedStatus(&status) != INPUT_SUCCESS || status != AUTHORIZED) {
                revokeLocked();
                return false;
            }
        }
        return hm_activate(allow);
    }

    // Returns the count of authorized, valid, effective input events injected.
    // Returns 0 whenever unauthorized, revoked, error, or no effective event occurred.
    int pump() {
        std::lock_guard<std::mutex> lock(gate);
        if (!requested)
            return 0;
        const auto session = hm_status();
        const bool preparing = session.unattended && session.phase == LEASE_READY;
        const bool live = session.phase == SHARING && session.sent > 0;
        const bool attach = session.unattended && live && activeSession != session.sessions;
        const auto now = Clock::now();
        const int reported = notification.exchange(-1);
        if (reported == UNAUTHORIZED || (live && session.inputLimit) ||
            (session.overflow && grant == AUTHORIZED) ||
            (session.unattended && !preparing && !session.pregranted) ||
            (grant != AUTHORIZED && now >= deadline)) {
            revokeLocked();
            return 0;
        }
        if (session.unattended && (!live || attach) && (activeSession || !heldKeys.empty() || heldButtons)) {
            releaseHeldLocked();
            x = width / 2;
            y = height / 2;
        }
        if (now >= queryAt || reported != -1 || attach) {
            queryAt = now + std::chrono::milliseconds(500);
            Input_InjectionStatus status = UNAUTHORIZED;
            const int rc = OH_Input_QueryAuthorizedStatus(&status);
            if (rc != INPUT_SUCCESS || (grant == AUTHORIZED && status != AUTHORIZED)) {
                error = rc;
                revokeLocked();
                return 0;
            }
            if (status == AUTHORIZED) {
                if (preparing) {
                    grant = AUTHORIZED;
                } else if (attach && grant == AUTHORIZED && hm_control(true)) {
                    activeSession = session.sessions;
                } else if (!session.unattended && grant != AUTHORIZED && hm_control(true)) {
                    grant = AUTHORIZED;
                }
            }
        }
        if (grant != AUTHORIZED || !live || (session.unattended && activeSession != session.sessions))
            return 0;
        // Bound each batch so local Stop and Revoke cannot starve.
        int appliedCount = 0;
        for (int n = 0; n < 32; ++n) {
            InputEvent event{};
#if HMDESK_PERF_OBS
            uint64_t queueUs = 0;
            uint32_t merged = 0;
            const int got = hm_poll_timed(&event, &queueUs, &merged);
#else
            const int got = hm_poll(&event);
#endif
            if (got < 0 && session.unattended && notification.load() != UNAUTHORIZED) {
                const auto current = hm_status();
                if (current.pregranted && current.phase != SHARING) {
                    releaseHeldLocked();
                    return appliedCount;
                }
            }
            if (got < 0 || notification.load() == UNAUTHORIZED) {
                revokeLocked();
                return 0;
            }
            if (!got)
                return appliedCount;
            bool effective = false;
#if HMDESK_PERF_OBS
            const int64_t startUs = event.kind == 1 ? nowUs() : 0;
#endif
            if (const int rc = apply(event, effective); rc != INPUT_SUCCESS) {
                error = rc;
                revokeLocked();
                return 0;
            }
#if HMDESK_PERF_OBS
            if (event.kind == 1 && effective) {
                const int64_t applyUs = nowUs() - startUs;
                std::lock_guard<std::mutex> stats(perfGate);
                ++pointerPerf.moves;
                pointerPerf.merged += merged;
                pointerPerf.queueUs.record(static_cast<int64_t>(queueUs));
                pointerPerf.applyUs.record(applyUs);
            }
#endif
            if (effective)
                ++appliedCount;
        }
        return appliedCount;
    }
};
} // namespace hm
