// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <napi/native_api.h>

namespace hm {
bool bindHost(napi_env env, napi_value api);
bool bindController(napi_env env, napi_value api);
} // namespace hm
