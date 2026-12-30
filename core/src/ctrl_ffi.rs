// SPDX-License-Identifier: AGPL-3.0-only
//! Controller ABI. The unified build serializes session starts across the two roles.
use crate::{
    controller::{CtrlConfig, CtrlFailure, CtrlMode, CtrlSession},
    crypto,
    perf::{PerfHist, PERF_SNAPSHOT_VERSION},
    transport::MAX_TEXT,
};
use std::{
    ffi::{c_char, CStr},
    sync::{Arc, Mutex},
};
use zeroize::Zeroizing;

static ACTIVE_CTRL: Mutex<Option<Arc<CtrlSession>>> = Mutex::new(None);

#[cfg(feature = "host")]
pub(crate) fn has_controller() -> bool {
    ACTIVE_CTRL.lock().unwrap().is_some()
}

fn current() -> Option<Arc<CtrlSession>> {
    ACTIVE_CTRL.lock().unwrap().clone()
}

#[derive(Default)]
#[repr(C)]
pub struct CtrlStatus {
    pub phase: i32,
    pub error: i32,
    pub codec: i32,
    pub encrypted: i32,
    pub kx_version: i32,
    pub relay: i32,
    pub width: i32,
    pub height: i32,
    pub origin_x: i32,
    pub origin_y: i32,
    pub rx: u32,
    pub dropped: u32,
    pub tx: u32,
    pub video_bytes: u64,
    pub rtt_ms: i32,
    pub kb_perm: i32,
    pub clip_perm: i32,
    pub read_only: i32,
    pub clipboard: i32,
    pub text: i32,
}

unsafe fn read_cstr(p: *const c_char, max_len: usize) -> Result<String, CtrlFailure> {
    if p.is_null() {
        return Ok(String::new());
    }
    let text = unsafe { CStr::from_ptr(p) }
        .to_str()
        .map_err(|_| CtrlFailure::Config)?;
    if text.len() > max_len {
        return Err(CtrlFailure::Config);
    }
    Ok(text.to_owned())
}

/// # Safety
/// All non-null strings must be NUL-terminated UTF-8.
#[no_mangle]
pub unsafe extern "C" fn ctrl_validate_server(
    hbbs: *const c_char,
    hbbr: *const c_char,
    key: *const c_char,
) -> i32 {
    let parse = || {
        let h = read_cstr(hbbs, 270)?;
        let r = read_cstr(hbbr, 270)?;
        let k = read_cstr(key, 64)?;
        CtrlMode::parse(2, &h, &r, &k, "validation-id")
    };
    parse().err().unwrap_or(CtrlFailure::None) as i32
}

/// # Safety
/// String must be NUL-terminated UTF-8.
#[no_mangle]
pub unsafe extern "C" fn ctrl_validate_key(key: *const c_char) -> i32 {
    let Ok(k) = read_cstr(key, 64) else {
        return CtrlFailure::ServerKey as i32;
    };
    if crypto::decode_rs_pk(&k).is_some() {
        CtrlFailure::None as i32
    } else {
        CtrlFailure::ServerKey as i32
    }
}

/// # Safety
/// All non-null strings must be NUL-terminated UTF-8.
#[no_mangle]
pub unsafe extern "C" fn ctrl_connect(
    method: i32,
    address: *const c_char,
    relay: *const c_char,
    key: *const c_char,
    peer_id: *const c_char,
    password: *const c_char,
    selector: *const c_char,
    decoder_pref: i32,
    read_only: bool,
    clip_enabled: bool,
) -> i32 {
    let start = || -> Result<(), CtrlFailure> {
        #[cfg(feature = "host")]
        let _start = crate::START_SESSION.lock().unwrap();
        #[cfg(feature = "host")]
        if crate::ffi::has_host() {
            return Err(CtrlFailure::Busy);
        }
        let addr = read_cstr(address, 270)?;
        let rly = read_cstr(relay, 270)?;
        let k = read_cstr(key, 64)?;
        let id = read_cstr(peer_id, 64)?;
        let pw = Zeroizing::new(read_cstr(password, 128)?);
        let selector = read_cstr(selector, 32)?;
        let mode = CtrlMode::parse(method, &addr, &rly, &k, &id)?;
        let old = ACTIVE_CTRL.lock().unwrap().take();
        if let Some(prev) = old {
            prev.disconnect();
        }
        let session = CtrlSession::connect_as(
            CtrlConfig {
                mode,
                password: pw,
                decoder_pref,
                read_only,
                clip_enabled,
            },
            &selector,
        )?;
        *ACTIVE_CTRL.lock().unwrap() = Some(session);
        Ok(())
    };
    start().err().unwrap_or(CtrlFailure::None) as i32
}

#[no_mangle]
pub extern "C" fn ctrl_disconnect() {
    let old = ACTIVE_CTRL.lock().unwrap().take();
    if let Some(session) = old {
        session.disconnect();
    }
}

#[no_mangle]
pub extern "C" fn ctrl_status() -> CtrlStatus {
    let Some(session) = current() else {
        return CtrlStatus::default();
    };
    let s = session.status();
    CtrlStatus {
        phase: s.phase,
        error: s.error,
        codec: s.codec,
        encrypted: s.encrypted,
        kx_version: s.kx_version,
        relay: s.relay,
        width: s.width,
        height: s.height,
        origin_x: s.origin_x,
        origin_y: s.origin_y,
        rx: s.rx,
        dropped: s.dropped,
        tx: s.tx,
        video_bytes: s.video_bytes,
        rtt_ms: s.rtt_ms,
        kb_perm: s.kb_perm,
        clip_perm: s.clip_perm,
        read_only: s.read_only,
        clipboard: s.clipboard,
        text: s.text,
    }
}

/// # Safety
/// Caller owns a writable buffer of at least `cap` bytes.
/// field 0 = peer_label, field 1 = received clipboard text (consumed on read).
#[no_mangle]
pub unsafe extern "C" fn ctrl_text(field: i32, dst: *mut u8, cap: usize) -> usize {
    if dst.is_null() {
        return 0;
    }
    let Some(session) = current() else { return 0 };
    let copy = |value: &str| {
        if value.len() > cap {
            return 0;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(value.as_ptr(), dst, value.len());
        }
        value.len()
    };
    match field {
        0 => copy(&session.lock().peer_label),
        1 => session.take_incoming_text().map_or(0, |t| copy(&t)),
        _ => 0,
    }
}

/// # Safety
/// Caller provides a writable buffer of `cap` bytes.
#[no_mangle]
pub unsafe extern "C" fn ctrl_pop_video(
    out: *mut u8,
    cap: usize,
    out_codec: *mut i32,
    out_key: *mut i32,
) -> i32 {
    if out.is_null() || cap == 0 {
        return -1;
    }
    let Some(session) = current() else { return 0 };
    let Some(pkt) = session.pop_video() else {
        return 0;
    };
    if pkt.data.len() > cap || pkt.data.len() > i32::MAX as usize {
        return -1;
    }
    unsafe {
        std::ptr::copy_nonoverlapping(pkt.data.as_ptr(), out, pkt.data.len());
        if !out_codec.is_null() {
            *out_codec = pkt.codec as i32;
        }
        if !out_key.is_null() {
            *out_key = i32::from(pkt.key);
        }
    }
    pkt.data.len() as i32
}

#[no_mangle]
pub extern "C" fn ctrl_pending_video() -> i32 {
    current().map_or(0, |s| s.pending_video() as i32)
}

#[no_mangle]
pub extern "C" fn ctrl_queue_age_enabled() -> bool {
    cfg!(feature = "queue-age-policy")
}

#[no_mangle]
pub extern "C" fn ctrl_wait_video(timeout_ms: u32) -> i32 {
    current().map_or(0, |s| {
        s.wait_video(std::time::Duration::from_millis(timeout_ms.min(50) as u64)) as i32
    })
}

#[no_mangle]
pub extern "C" fn ctrl_refresh() {
    if let Some(s) = current() {
        s.refresh();
    }
}

#[no_mangle]
pub extern "C" fn ctrl_set_options(read_only: bool, clip_enabled: bool) -> bool {
    current().is_some_and(|s| s.set_options(read_only, clip_enabled))
}

/// # Safety
/// Caller passes a readable UTF-8 buffer valid for this call.
#[no_mangle]
pub unsafe extern "C" fn ctrl_send_clipboard(data: *const u8, len: usize) -> bool {
    if data.is_null() || len == 0 || len > MAX_TEXT {
        return false;
    }
    let Ok(text) = std::str::from_utf8(unsafe { std::slice::from_raw_parts(data, len) }) else {
        return false;
    };
    current().is_some_and(|s| s.send_clipboard(text))
}

#[no_mangle]
pub extern "C" fn ctrl_send_mouse(
    evt_type: i32,
    buttons: i32,
    x: i32,
    y: i32,
    mod_mask: u32,
) -> bool {
    current().is_some_and(|s| s.send_mouse(evt_type, buttons, x, y, mod_mask))
}

#[no_mangle]
pub extern "C" fn ctrl_send_key_chr(chr: u32, down: bool, mod_mask: u32) -> bool {
    current().is_some_and(|s| s.send_key_chr(chr, down, mod_mask))
}

#[no_mangle]
pub extern "C" fn ctrl_send_key_control(control_key: i32, down: bool, mod_mask: u32) -> bool {
    current().is_some_and(|s| s.send_key_control(control_key, down, mod_mask))
}

/// # Safety
/// Caller passes a readable UTF-8 buffer valid for this call.
#[no_mangle]
pub unsafe extern "C" fn ctrl_send_text(utf8: *const u8, len: usize) -> bool {
    if utf8.is_null() || len == 0 || len > 4096 {
        return false;
    }
    let Ok(text) = std::str::from_utf8(unsafe { std::slice::from_raw_parts(utf8, len) }) else {
        return false;
    };
    current().is_some_and(|s| s.send_text(text))
}

#[derive(Default)]
#[repr(C)]
pub struct CtrlPerfSnapshotV1 {
    pub version: u32,
    pub struct_size: u32,
    pub queue_frames: u32,
    pub _pad: u32,
    pub rx_in: u64,
    pub rx_bytes: u64,
    pub rx_accepted: u64,
    pub queued_bytes: u64,
    pub oldest_us: u64,
    pub drop_expired: u64,
    pub wait_key_drop: u64,
    pub refresh_wanted: u64,
    pub refresh_queued: u64,
    pub refresh_rejected: u64,
    pub refresh_written: u64,
    pub rx_queue_hist: PerfHist,
}

/// # Safety
/// `out` must point to a writable, properly aligned `CtrlPerfSnapshotV1` initialized with
/// `version = PERF_SNAPSHOT_VERSION` and `struct_size = size_of::<CtrlPerfSnapshotV1>()`.
#[no_mangle]
pub unsafe extern "C" fn ctrl_perf_snapshot(out: *mut CtrlPerfSnapshotV1, reset_hist: bool) -> bool {
    if out.is_null() {
        return false;
    }
    let dst = unsafe { &mut *out };
    if dst.version != PERF_SNAPSHOT_VERSION
        || dst.struct_size != std::mem::size_of::<CtrlPerfSnapshotV1>() as u32
    {
        return false;
    }
    let Some(session) = current() else {
        *dst = CtrlPerfSnapshotV1 {
            version: PERF_SNAPSHOT_VERSION,
            struct_size: std::mem::size_of::<CtrlPerfSnapshotV1>() as u32,
            ..Default::default()
        };
        return true;
    };
    let mut s = session.lock();
    let oldest_us = s
        .video_queue
        .front()
        .map_or(0, |p| p.received_at.elapsed().as_micros() as u64);
    let rx_queue_hist = if reset_hist {
        s.perf.rx_queue_hist.take()
    } else {
        s.perf.rx_queue_hist
    };
    *dst = CtrlPerfSnapshotV1 {
        version: PERF_SNAPSHOT_VERSION,
        struct_size: std::mem::size_of::<CtrlPerfSnapshotV1>() as u32,
        queue_frames: s.video_queue.len() as u32,
        _pad: 0,
        rx_in: s.perf.rx_in,
        rx_bytes: s.perf.rx_bytes,
        rx_accepted: s.perf.rx_accepted,
        queued_bytes: s.perf.queued_bytes,
        oldest_us,
        drop_expired: s.perf.drop_expired,
        wait_key_drop: s.perf.wait_key_drop,
        refresh_wanted: s.perf.refresh_wanted,
        refresh_queued: s.perf.refresh_queued,
        refresh_rejected: s.perf.refresh_rejected,
        refresh_written: s.perf.refresh_written,
        rx_queue_hist,
    };
    true
}
