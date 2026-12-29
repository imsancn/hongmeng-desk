// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>

extern "C" {
struct CtrlStatus {
    int32_t phase;
    int32_t error;
    int32_t codec;
    int32_t encrypted;
    int32_t kx_version;
    int32_t relay;
    int32_t width;
    int32_t height;
    int32_t origin_x;
    int32_t origin_y;
    uint32_t rx;
    uint32_t dropped;
    uint32_t tx;
    uint64_t video_bytes;
    int32_t rtt_ms;
    int32_t kb_perm;
    int32_t clip_perm;
    int32_t read_only;
    int32_t clipboard;
    int32_t text;
};

int32_t ctrl_validate_server(const char* hbbs, const char* hbbr, const char* key);
int32_t ctrl_validate_key(const char* key);
int32_t ctrl_connect(
    int32_t method,
    const char* address,
    const char* relay,
    const char* key,
    const char* peer_id,
    const char* password,
    const char* selector,
    int32_t decoder_pref,
    bool read_only,
    bool clip_enabled);
void ctrl_disconnect();
CtrlStatus ctrl_status();
size_t ctrl_text(int32_t field, uint8_t* dst, size_t cap);
int32_t ctrl_pop_video(uint8_t* out, size_t cap, int32_t* out_codec, int32_t* out_key);
int32_t ctrl_pending_video();
int32_t ctrl_wait_video(uint32_t timeout_ms);
void ctrl_refresh();
bool ctrl_set_options(bool read_only, bool clip_enabled);
bool ctrl_send_clipboard(const uint8_t* data, size_t len);
bool ctrl_send_mouse(int32_t evt_type, int32_t buttons, int32_t x, int32_t y, uint32_t mod_mask);
bool ctrl_send_key_chr(uint32_t chr, bool down, uint32_t mod_mask);
bool ctrl_send_key_control(int32_t control_key, bool down, uint32_t mod_mask);
bool ctrl_send_text(const uint8_t* utf8, size_t len);
}
