// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "host.h"
#include <BasicServicesKit/oh_commonevent.h>
#include <BasicServicesKit/oh_commonevent_support.h>
#include <dlfcn.h>

namespace hm {
// The caller lives on the ArkUI thread, but lock notifications go directly to
// the native host. They must not wait for page timers or an active window.
// Load this optional system kit only for unattended invitations so ordinary
// assistance still works on devices that omit the kit.
class ScreenGuard {
    void* kit = nullptr;
    CommonEvent_Subscriber* subscriber = nullptr;
    decltype(&OH_CommonEvent_CreateSubscribeInfo) createInfo = nullptr;
    decltype(&OH_CommonEvent_DestroySubscribeInfo) freeInfo = nullptr;
    decltype(&OH_CommonEvent_CreateSubscriber) create = nullptr;
    decltype(&OH_CommonEvent_DestroySubscriber) destroy = nullptr;
    decltype(&OH_CommonEvent_Subscribe) subscribe = nullptr;
    decltype(&OH_CommonEvent_UnSubscribe) unsubscribe = nullptr;

    static void screenOff(const CommonEvent_RcvData*) { hm_screen_off(); }

    template <typename T> bool load(T& fn, const char* name) {
        fn = reinterpret_cast<T>(dlsym(kit, name));
        return fn != nullptr;
    }

    bool resolve() {
        if (!kit)
            kit = dlopen("libohcommonevent.so", RTLD_NOW | RTLD_LOCAL);
        return kit && load(createInfo, "OH_CommonEvent_CreateSubscribeInfo") &&
               load(freeInfo, "OH_CommonEvent_DestroySubscribeInfo") &&
               load(create, "OH_CommonEvent_CreateSubscriber") &&
               load(destroy, "OH_CommonEvent_DestroySubscriber") &&
               load(subscribe, "OH_CommonEvent_Subscribe") && load(unsubscribe, "OH_CommonEvent_UnSubscribe");
    }

  public:
    bool start() {
        if (subscriber)
            return true;
        if (!resolve())
            return false;
        const char* events[] = {COMMON_EVENT_SCREEN_LOCKED, COMMON_EVENT_SCREEN_OFF};
        auto* info = createInfo(events, 2);
        if (!info)
            return false;
        auto* current = create(info, screenOff);
        freeInfo(info);
        if (!current)
            return false;
        if (subscribe(current) != COMMONEVENT_ERR_OK) {
            destroy(current);
            return false;
        }
        subscriber = current;
        return true;
    }

    void stop() {
        if (subscriber) {
            unsubscribe(subscriber);
            destroy(subscriber);
            subscriber = nullptr;
        }
    }
};
} // namespace hm
