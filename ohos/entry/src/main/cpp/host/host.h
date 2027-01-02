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
    uint8_t clipboardPregranted;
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
void hm_set_capture_gen(uint64_t capture_gen);
uint32_t hm_current_epoch();
struct HostAuthSnapshotV1 {
    uint32_t version;
    uint32_t struct_size;
    int32_t phase;
    int32_t codec;
    uint32_t epoch;
    uint8_t unattended;
    uint8_t require_encrypted;
    uint8_t encrypted;
    uint8_t lease_active;
    uint8_t os_capture;
    uint8_t peer_present;
    uint8_t pad[2];
    uint32_t pad2;
    uint64_t capture_gen;
};
bool hm_auth_snapshot(HostAuthSnapshotV1* out);
using HostTxObserverFn = void (*)(uint32_t epoch, uint64_t tx_ok, uint64_t bytes, void* ud);
void hm_set_tx_observer(HostTxObserverFn cb, void* ud);
bool hm_control(bool);
bool hm_clipboard(bool);
bool hm_send_text(const uint8_t*, size_t);
int32_t hm_poll(InputEvent*);
int32_t hm_poll_timed(InputEvent*, uint64_t* queue_us, uint32_t* merged);
bool hm_show_cursor();
bool hm_wait_input(uint32_t);
bool hm_need_key();
bool hm_frame_tagged(int32_t, const uint8_t*, size_t, int64_t, bool, uint64_t, uint32_t);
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
    uint64_t tx_attempts;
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
static_assert(sizeof(HostAuthSnapshotV1) == 40 &&
              offsetof(HostAuthSnapshotV1, epoch) == 16 &&
              offsetof(HostAuthSnapshotV1, capture_gen) == 32);
static_assert(sizeof(HostPerfSnapshotV1) == 72 + 215 * sizeof(uint32_t) * 2 &&
              offsetof(HostPerfSnapshotV1, tx_admitted) == 16 &&
              offsetof(HostPerfSnapshotV1, tx_attempts) == 32 &&
              offsetof(HostPerfSnapshotV1, tx_ok) == 40 &&
              offsetof(HostPerfSnapshotV1, unauthorized_tx) == 64 &&
              offsetof(HostPerfSnapshotV1, tx_queue_hist) == 72 &&
              offsetof(HostPerfSnapshotV1, write_hist) == 72 + 215 * sizeof(uint32_t));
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
