// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <cstddef>

// Keep in sync with core/src/{ffi,host,input}.rs.
extern "C" {
struct HostStatus {
    int32_t phase, error, codec, encrypted, remaining;
    uint32_t sent, dropped;
    int32_t control, overflow, clipboard, text;
    uint8_t inputLimit, clipLimit, unattended, pregranted;
    uint64_t videoBytes;
    int32_t leaseSeconds;
    uint32_t sessions, denied;
    int32_t lastIssue, retrySeconds;
};
struct InputEvent {
    int32_t kind, code, x, y;
};
int32_t hm_validate_server(const char*, const char*, const char*);
int32_t hm_begin(int32_t, const char*, const char*, const char*, const char*, int32_t, int32_t, bool,
                 const char*, int32_t);
HostStatus hm_status();
size_t hm_text(int32_t, uint8_t*, size_t);
bool hm_approve();
bool hm_arm();
bool hm_activate(bool);
bool hm_rotate();
void hm_started();
void hm_resume_active();
bool hm_control(bool);
bool hm_clipboard(bool);
bool hm_send_text(const uint8_t*, size_t);
int32_t hm_poll(InputEvent*);
bool hm_show_cursor();
void hm_wait_input(uint32_t);
bool hm_need_key();
bool hm_frame(int32_t, const uint8_t*, size_t, int64_t, bool);
void hm_end(int32_t);
void hm_close();
void hm_screen_off();
struct HostPerfSnapshotV1 {
    uint32_t version;
    uint32_t struct_size;
    uint32_t epoch;
    uint32_t queue_frames;
    uint64_t tx_admitted;
    uint64_t tx_rejected;
    uint64_t tx_ok;
    uint64_t tx_bytes;
    uint64_t write_error;
    uint64_t unauthorized_tx;
    uint32_t tx_queue_hist[215];
    uint32_t write_hist[215];
};
bool hm_perf_snapshot(HostPerfSnapshotV1* out, bool reset_hist);
}

static_assert(sizeof(HostStatus) == 80 && offsetof(HostStatus, videoBytes) == 48 &&
              offsetof(HostStatus, retrySeconds) == 72);
static_assert(sizeof(InputEvent) == 16);
static_assert(sizeof(HostPerfSnapshotV1) == 64 + 215 * sizeof(uint32_t) * 2 &&
              offsetof(HostPerfSnapshotV1, tx_admitted) == 16 &&
              offsetof(HostPerfSnapshotV1, tx_queue_hist) == 64 &&
              offsetof(HostPerfSnapshotV1, write_hist) == 64 + 215 * sizeof(uint32_t));
constexpr int CAPTURING = 5;
constexpr int SHARING = 6;
constexpr int LEASE_SETUP = 9;
constexpr int ARMING = 10;
constexpr int LEASE_READY = 11;
constexpr int RECONNECTING = 12;
constexpr int LEASE_EXPIRED = 23;
constexpr int GUARD_FAILED = 26;
constexpr int NO_VIDEO = 18;
constexpr int DISPLAY_CHANGED = 17;
constexpr int CAPTURE_FAILED = 15;
constexpr int PRIVATE_SCENE = 20;
