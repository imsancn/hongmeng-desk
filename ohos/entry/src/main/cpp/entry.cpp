// SPDX-License-Identifier: AGPL-3.0-only
#include "shared/role_api.h"

namespace {
napi_value init(napi_env env, napi_value exports) {
    napi_value host = nullptr;
    napi_value controller = nullptr;
    if (napi_create_object(env, &host) != napi_ok || napi_create_object(env, &controller) != napi_ok ||
        !hm::bindHost(env, host) || !hm::bindController(env, controller) ||
        napi_set_named_property(env, exports, "host", host) != napi_ok ||
        napi_set_named_property(env, exports, "controller", controller) != napi_ok) {
        napi_throw_error(env, nullptr, "HMDesk native initialization failed");
        return nullptr;
    }
    return exports;
}

napi_module module = {1, 0, nullptr, init, "entry", nullptr, {nullptr}};
} // namespace

extern "C" __attribute__((constructor)) void RegisterEntry() { napi_module_register(&module); }
