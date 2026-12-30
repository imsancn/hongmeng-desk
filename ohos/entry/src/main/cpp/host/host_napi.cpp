// SPDX-License-Identifier: AGPL-3.0-only
#include "capture.h"
#include "screen_guard.h"
#include "../shared/role_api.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <array>
#include <cstring>
#include <set>
#include <string>
#include <utility>

namespace {
hm::Desktop desktop;
hm::ScreenGuard screenGuard;

napi_value number(napi_env env, double value) {
    napi_value out = nullptr;
    napi_create_double(env, value, &out);
    return out;
}
napi_value boolean(napi_env env, bool value) {
    napi_value out = nullptr;
    napi_get_boolean(env, value, &out);
    return out;
}
napi_value string(napi_env env, const char* text, size_t n) {
    napi_value out = nullptr;
    napi_create_string_utf8(env, text, n, &out);
    return out;
}
napi_value none(napi_env env) {
    napi_value out = nullptr;
    napi_get_undefined(env, &out);
    return out;
}
bool readString(napi_env env, napi_value value, std::string& text, size_t limit) {
    size_t size = 0, written = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &size) != napi_ok || size > limit)
        return false;
    text.resize(size);
    return napi_get_value_string_utf8(env, value, text.data(), size + 1, &written) == napi_ok &&
           written == size && text.find('\0') == std::string::npos;
}

bool isVirtualIfName(const char* name) {
    if (!name || !name[0])
        return true;
    static constexpr const char* kPrefixes[] = {
        "docker", "br-", "veth", "virbr", "cni", "flannel", "podman", "kube",
        "tun",    "tap", "wg",   "utun",  "tailscale", "dummy", "lo",
    };
    for (const char* prefix : kPrefixes) {
        if (std::strncmp(name, prefix, std::strlen(prefix)) == 0)
            return true;
    }
    return false;
}

int privateIpRank(uint32_t ip) {
    if ((ip >> 16) == 0xc0a8)
        return 0; // 192.168.0.0/16
    if ((ip >> 24) == 10)
        return 1; // 10.0.0.0/8
    return 2;     // 172.16.0.0/12
}

napi_value Addresses(napi_env env, napi_callback_info) {
    std::set<std::pair<int, std::string>> preferred;
    std::set<std::pair<int, std::string>> fallback;
    ifaddrs* list = nullptr;
    if (!getifaddrs(&list)) {
        for (const ifaddrs* i = list; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET)
                continue;
            if ((i->ifa_flags & IFF_UP) == 0 || (i->ifa_flags & IFF_LOOPBACK) != 0)
                continue;
            const auto addr = reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr;
            const uint32_t ip = ntohl(addr.s_addr);
            if ((ip >> 24) != 10 && (ip >> 20) != 0xac1 && (ip >> 16) != 0xc0a8)
                continue;
            char value[INET_ADDRSTRLEN]{};
            if (!inet_ntop(AF_INET, &addr, value, sizeof(value)))
                continue;
            const bool running = (i->ifa_flags & IFF_RUNNING) != 0;
            const bool virt = isVirtualIfName(i->ifa_name);
            auto entry = std::make_pair(privateIpRank(ip), std::string(value));
            if (running && !virt)
                preferred.insert(std::move(entry));
            else
                fallback.insert(std::move(entry));
        }
        freeifaddrs(list);
    }
    const auto& chosen = preferred.empty() ? fallback : preferred;
    napi_value out = nullptr;
    napi_create_array_with_length(env, chosen.size(), &out);
    uint32_t idx = 0;
    for (const auto& entry : chosen)
        napi_set_element(env, out, idx++, string(env, entry.second.data(), entry.second.size()));
    return out;
}

napi_value ValidateServer(napi_env env, napi_callback_info info) {
    size_t count = 3;
    napi_value a[3]{};
    std::string address, relay, key;
    napi_get_cb_info(env, info, &count, a, nullptr, nullptr);
    if (count != 3 || !readString(env, a[0], address, 270) || !readString(env, a[1], relay, 270) ||
        !readString(env, a[2], key, 64))
        return number(env, 1);
    return number(env, hm_validate_server(address.c_str(), relay.c_str(), key.c_str()));
}

napi_value Begin(napi_env env, napi_callback_info info) {
    size_t count = 8;
    napi_value a[8]{};
    int32_t mode = 0, encoder = 0, minutes = 0;
    std::string address, relay, key, dir, target;
    napi_get_cb_info(env, info, &count, a, nullptr, nullptr);
    if (count != 8 || napi_get_value_int32(env, a[0], &mode) != napi_ok ||
        !readString(env, a[1], address, 270) || !readString(env, a[2], relay, 270) ||
        !readString(env, a[3], key, 64) || !readString(env, a[4], dir, 1024) ||
        napi_get_value_int32(env, a[5], &encoder) != napi_ok || encoder < 0 || encoder > 2 ||
        !readString(env, a[6], target, 32) || napi_get_value_int32(env, a[7], &minutes) != napi_ok)
        return number(env, 1);
    if (hm_status().phase != 0 || !desktop.ready())
        return number(env, 2);
    if (!desktop.display.read())
        return number(env, DISPLAY_CHANGED);
    if (minutes != 0 && !screenGuard.start())
        return number(env, GUARD_FAILED);
    desktop.prepare(encoder);
    const int rc =
        hm_begin(mode, address.c_str(), relay.c_str(), key.c_str(), dir.c_str(), desktop.display.width,
                 desktop.display.height, encoder == 2, target.c_str(), minutes);
    if (rc)
        screenGuard.stop();
    return number(env, rc);
}

napi_value Approve(napi_env env, napi_callback_info) { return boolean(env, desktop.approve(false)); }
napi_value Arm(napi_env env, napi_callback_info) { return boolean(env, desktop.approve(true)); }
napi_value Activate(napi_env env, napi_callback_info info) {
    size_t count = 1;
    napi_value args[1]{};
    bool expectedInput = false;
    return boolean(env, napi_get_cb_info(env, info, &count, args, nullptr, nullptr) == napi_ok &&
                            count == 1 && napi_get_value_bool(env, args[0], &expectedInput) == napi_ok &&
                            desktop.input.activate(expectedInput));
}
napi_value Rotate(napi_env env, napi_callback_info) { return boolean(env, hm_rotate()); }
napi_value Stop(napi_env env, napi_callback_info) {
    desktop.stop();
    screenGuard.stop();
    return none(env);
}
napi_value Background(napi_env env, napi_callback_info) {
    const auto s = hm_status();
    // The OS consent dialog may temporarily take focus. Only a locally accepted
    // invitation may progress after leaving the app.
    if (s.phase == LEASE_SETUP || (!s.unattended && s.phase > 0 && s.phase < CAPTURING))
        hm_end(0);
    return none(env);
}
napi_value RequestInput(napi_env env, napi_callback_info) { return number(env, desktop.input.request()); }
napi_value Revoke(napi_env env, napi_callback_info) {
    desktop.input.revoke();
    return none(env);
}

napi_value Text(napi_env env, napi_callback_info info) {
    napi_value a[1]{};
    size_t n = 1;
    int32_t field = -1;
    napi_get_cb_info(env, info, &n, a, nullptr, nullptr);
    if (n != 1 || napi_get_value_int32(env, a[0], &field) != napi_ok)
        return string(env, "", 0);
    std::array<uint8_t, 8192> buffer{};
    const auto len = hm_text(field, buffer.data(), buffer.size());
    return string(env, reinterpret_cast<const char*>(buffer.data()), len);
}
napi_value Clipboard(napi_env env, napi_callback_info info) {
    napi_value a[1]{};
    size_t n = 1;
    bool enable = false;
    napi_get_cb_info(env, info, &n, a, nullptr, nullptr);
    return boolean(env, n == 1 && napi_get_value_bool(env, a[0], &enable) == napi_ok && hm_clipboard(enable));
}
napi_value SendText(napi_env env, napi_callback_info info) {
    napi_value a[1]{};
    size_t n = 1;
    std::string text;
    napi_get_cb_info(env, info, &n, a, nullptr, nullptr);
    return boolean(env, n == 1 && readString(env, a[0], text, 8192) &&
                            hm_send_text(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

napi_value Status(napi_env env, napi_callback_info) {
    const auto s = hm_status();
    napi_value object = nullptr;
    napi_create_object(env, &object);
    auto put = [&](const char* name, double value) {
        napi_set_named_property(env, object, name, number(env, value));
    };
    put("phase", s.phase);
    put("error", s.error);
    put("codec", s.codec);
    put("encrypted", s.encrypted);
    put("remaining", s.remaining);
    put("sent", s.sent);
    put("dropped", s.dropped);
    put("bytes", s.videoBytes);
    put("control", s.control);
    put("overflow", s.overflow);
    put("clipboard", s.clipboard);
    put("text", s.text);
    put("inputLimit", s.inputLimit);
    put("clipLimit", s.clipLimit);
    put("unattended", s.unattended);
    put("pregranted", s.pregranted);
    put("clipboardPregranted", s.clipboardPregranted);
    put("leaseSeconds", s.leaseSeconds);
    put("sessions", s.sessions);
    put("denied", s.denied);
    put("lastIssue", s.lastIssue);
    put("retrySeconds", s.retrySeconds);
    put("grant", desktop.input.grant.load());
    put("inputError", desktop.input.error.load());
    put("encoder", desktop.encoder.load());
    put("mediaError", desktop.error.load());
    put("width", desktop.display.width);
    put("height", desktop.display.height);
    return object;
}

} // namespace

bool hm::bindHost(napi_env env, napi_value exports) {
    const napi_property_descriptor methods[] = {
        {"addresses", nullptr, Addresses, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"validateServer", nullptr, ValidateServer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"begin", nullptr, Begin, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"approve", nullptr, Approve, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"arm", nullptr, Arm, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"activate", nullptr, Activate, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"rotate", nullptr, Rotate, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"background", nullptr, Background, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"requestInput", nullptr, RequestInput, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"revoke", nullptr, Revoke, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"text", nullptr, Text, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"clipboard", nullptr, Clipboard, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendText", nullptr, SendText, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"status", nullptr, Status, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    if (napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods) != napi_ok)
        return false;
    return napi_add_env_cleanup_hook(
               env,
               [](void*) {
                   desktop.stop(true);
                   screenGuard.stop();
               },
               &desktop) == napi_ok;
}
