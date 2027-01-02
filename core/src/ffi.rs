// SPDX-License-Identifier: AGPL-3.0-only
//! The process owns at most one invitation or lease. Only the ArkUI thread replaces ACTIVE;
//! native callbacks are stopped and joined before it can start another invitation.
use crate::{
    crypto,
    host::{Codec, Failure, Host, Identity, Phase, MAX_FRAME, MAX_TEXT},
    input::Event,
    network::{self, Mode},
    perf::{PerfHist, PERF_SNAPSHOT_VERSION},
};
use std::{
    ffi::{c_char, c_void, CStr},
    path::Path,
    sync::{Arc, Mutex},
    thread,
    time::Duration,
};
use zeroize::Zeroizing;

static ACTIVE: Mutex<Option<Arc<Host>>> = Mutex::new(None);

pub type TxObserverFn = extern "C" fn(epoch: u32, tx_ok: u64, bytes: u64, ud: *mut c_void);

struct TxObserver {
    cb: TxObserverFn,
    ud: usize,
}

static TX_OBSERVER: Mutex<Option<TxObserver>> = Mutex::new(None);

pub(crate) fn notify_tx_written(host: &Host, epoch: u32, tx_ok: u64, bytes: u64) {
    // An old writer can finish after its invitation has closed. Only the active
    // host owns the native observer. Unregister must also wait for an in-flight
    // callback before its user data can be freed.
    let slot = TX_OBSERVER.lock().unwrap();
    let Some(obs) = slot.as_ref() else { return };
    if current().is_some_and(|active| std::ptr::eq(active.as_ref(), host)) {
        (obs.cb)(epoch, tx_ok, bytes, obs.ud as *mut c_void);
    }
}

/// # Safety
/// When `cb` is `Some`, `ud` must stay valid until `hm_set_tx_observer(None, null)` returns.
/// The callback must not register or unregister an observer itself.
#[no_mangle]
pub unsafe extern "C" fn hm_set_tx_observer(cb: Option<TxObserverFn>, ud: *mut c_void) {
    let mut slot = TX_OBSERVER.lock().unwrap();
    *slot = cb.map(|f| TxObserver {
        cb: f,
        ud: ud as usize,
    });
}

#[cfg(feature = "controller")]
pub(crate) fn has_host() -> bool {
    ACTIVE.lock().unwrap().is_some()
}

fn current() -> Option<Arc<Host>> {
    ACTIVE.lock().unwrap().clone()
}

#[derive(Default)]
#[repr(C)]
pub struct Status {
    pub phase: i32,
    pub error: i32,
    pub codec: i32,
    pub encrypted: i32,
    pub remaining: i32,
    pub sent: u32,
    pub dropped: u32,
    pub control: i32,
    pub overflow: i32,
    pub clipboard: i32,
    pub text: i32,
    pub input_limit: u8,
    pub clip_limit: u8,
    pub unattended: u8,
    pub pregranted: u8,
    pub video_bytes: u64,
    pub lease_seconds: i32,
    pub sessions: u32,
    pub denied: u32,
    pub last_issue: i32,
    pub retry_seconds: i32,
    pub clipboard_pregranted: u8,
}

unsafe fn read(p: *const c_char) -> Result<String, Failure> {
    if p.is_null() {
        return Err(Failure::Config);
    }
    let value = unsafe { CStr::from_ptr(p) }
        .to_str()
        .map_err(|_| Failure::Config)?;
    if value.len() > 1024 {
        return Err(Failure::Config);
    }
    Ok(value.to_owned())
}

/// Validate a saved profile without creating a device identity or contacting a server.
/// # Safety
/// Strings are NUL-terminated UTF-8 from the local native adapter.
#[no_mangle]
pub unsafe extern "C" fn hm_validate_server(
    address: *const c_char,
    relay: *const c_char,
    key: *const c_char,
) -> i32 {
    let parse = || Mode::parse(2, &read(address)?, &read(relay)?, &read(key)?);
    parse().err().unwrap_or(Failure::None) as i32
}

/// # Safety
/// Strings are non-null, NUL-terminated UTF-8 from the local native adapter.
#[no_mangle]
pub unsafe extern "C" fn hm_begin(
    method: i32,
    address: *const c_char,
    relay: *const c_char,
    key: *const c_char,
    dir: *const c_char,
    w: i32,
    h: i32,
    force_vp8: bool,
    target: *const c_char,
    minutes: i32,
) -> i32 {
    let start = || -> Result<(), Failure> {
        #[cfg(feature = "controller")]
        let _start = crate::START_SESSION.lock().unwrap();
        #[cfg(feature = "controller")]
        if crate::ctrl_ffi::has_controller() {
            return Err(Failure::Busy);
        }
        let mut slot = ACTIVE.lock().unwrap();
        if slot.is_some() {
            return Err(Failure::Busy);
        }
        let mode = Mode::parse(method, &read(address)?, &read(relay)?, &read(key)?)?;
        let target = read(target)?;
        if (minutes == 0) != target.is_empty() {
            return Err(Failure::AccessConfig);
        }
        let identity = if mode.encrypted() {
            Identity::load(Path::new(&read(dir)?)).map_err(|_| Failure::Identity)?
        } else {
            Identity::from_record(&crypto::random_bytes().map_err(|_| Failure::Identity)?)
        };
        let host = Arc::new(Host::new(mode, identity, w, h, force_vp8)?);
        if minutes != 0 {
            host.prepare_unattended(&target, minutes)?;
        }
        let worker = host.clone();
        thread::Builder::new()
            .name("hm-session".into())
            .spawn(move || {
                let result = network::run(&worker);
                worker.finish(result.err().unwrap_or(Failure::None));
            })?;
        *slot = Some(host);
        Ok(())
    };
    start().err().unwrap_or(Failure::None) as i32
}

#[no_mangle]
pub extern "C" fn hm_close() {
    if let Some(host) = ACTIVE.lock().unwrap().take() {
        host.finish(Failure::None);
    }
}

#[no_mangle]
pub extern "C" fn hm_screen_off() {
    if let Some(host) = current() {
        let unattended = host.lock().lease.is_some();
        if unattended {
            host.finish(Failure::ScreenLocked);
        }
    }
}

#[no_mangle]
pub extern "C" fn hm_end(reason: i32) {
    let error = match reason {
        0 => Failure::None,
        17 => Failure::Display,
        18 => Failure::NoVideo,
        20 => Failure::PrivateScene,
        23 => Failure::LeaseExpired,
        _ => Failure::Capture,
    };
    if let Some(host) = current() {
        host.finish(error);
    }
}

// Zero means inactive or expired. A running grant without a deadline reports -1.
fn status_seconds(remaining: Duration) -> i32 {
    if remaining == Duration::MAX {
        return -1;
    }
    remaining.as_millis().div_ceil(1000) as i32
}

#[no_mangle]
pub extern "C" fn hm_status() -> Status {
    let Some(host) = current() else {
        return Status::default();
    };
    let s = host.lock();
    let lease = s.lease.as_ref();
    Status {
        phase: s.phase as i32,
        error: s.error as i32,
        codec: s.codec as i32,
        encrypted: s.encrypted as i32,
        remaining: status_seconds(s.remaining()),
        sent: s.sent,
        dropped: s.dropped,
        control: s.input.enabled.into(),
        overflow: s.input.overflow.into(),
        clipboard: s.clipboard.into(),
        text: if s.text_skipped {
            -1
        } else {
            s.incoming.is_some().into()
        },
        input_limit: s.input_limit as u8,
        clip_limit: s.clip_limit as u8,
        unattended: lease.is_some().into(),
        pregranted: lease.is_some_and(|a| a.input_allowed).into(),
        clipboard_pregranted: lease.is_some_and(|a| a.clipboard_allowed).into(),
        video_bytes: s.bytes,
        lease_seconds: lease.map_or(0, |a| status_seconds(a.remaining())),
        sessions: lease.map_or(0, |a| a.sessions),
        denied: lease.map_or(0, |a| a.denied),
        last_issue: lease.map_or(0, |a| a.last_issue as i32),
        retry_seconds: if s.phase == Phase::Reconnecting {
            s.retry_delay
                .saturating_sub(s.since.elapsed())
                .as_millis()
                .div_ceil(1000) as i32
        } else {
            0
        },
    }
}

/// # Safety
/// The caller owns a writable output buffer of at least capacity bytes.
/// Returns byte length, excluding any terminator. Never truncate a UTF-8 value.
#[no_mangle]
pub unsafe extern "C" fn hm_text(field: i32, dst: *mut u8, capacity: usize) -> usize {
    if dst.is_null() {
        return 0;
    }
    let Some(host) = current() else { return 0 };
    let mut s = host.lock();
    if s.remaining().is_zero() {
        return 0;
    }
    let copy = |value: &str| {
        if value.len() > capacity {
            return 0;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(value.as_ptr(), dst, value.len());
        }
        value.len()
    };
    match field {
        0 if (s.lease.is_some() && !s.terminal())
            || (s.lease.is_none() && matches!(s.phase, Phase::Waiting | Phase::Authenticating)) =>
        {
            copy(&s.password)
        }
        1 => copy(&host.identity.id),
        2 => copy(&s.peer),
        3 if matches!(host.mode, Mode::Lan { pinned: true, .. }) => {
            copy(&crypto::encode_rs_pk(&host.identity.pk))
        }
        4 if s.clipboard => s.incoming.take().map_or(0, |text| copy(&text)),
        5 => copy(&s.peer_id),
        _ => 0,
    }
}

#[no_mangle]
pub extern "C" fn hm_rotate() -> bool {
    current().is_some_and(|host| host.rotate())
}

#[no_mangle]
pub extern "C" fn hm_approve() -> bool {
    current().is_some_and(|host| host.approve())
}

#[no_mangle]
pub extern "C" fn hm_arm() -> bool {
    current().is_some_and(|host| host.arm())
}

#[no_mangle]
pub extern "C" fn hm_activate(input_authorized: bool) -> bool {
    current().is_some_and(|host| host.activate(input_authorized))
}

#[no_mangle]
pub extern "C" fn hm_started() {
    if let Some(host) = current() {
        host.capture_started();
    }
}

/// Clears any stale buffered frames, requires a fresh keyframe, and advances the
/// epoch counter when transitioning out of unattended standby back to active.
#[no_mangle]
pub extern "C" fn hm_resume_active() {
    if let Some(host) = current() {
        let mut s = host.lock();
        s.request_key();
        s.advance_epoch();
    }
}

#[no_mangle]
pub extern "C" fn hm_set_capture_gen(capture_gen: u64) {
    if let Some(host) = current() {
        host.set_capture_gen(capture_gen);
    }
}

#[no_mangle]
pub extern "C" fn hm_current_epoch() -> u32 {
    current().map_or(0, |host| host.lock().perf.epoch)
}

#[derive(Default)]
#[repr(C)]
pub struct HostAuthSnapshotV1 {
    pub version: u32,
    pub struct_size: u32,
    pub phase: i32,
    pub codec: i32,
    pub epoch: u32,
    pub unattended: u8,
    pub require_encrypted: u8,
    pub encrypted: u8,
    pub lease_active: u8,
    pub os_capture: u8,
    pub peer_present: u8,
    pub _pad: [u8; 2],
    pub _pad2: u32,
    pub capture_gen: u64,
}

/// # Safety
/// `out` must point to a writable, properly aligned `HostAuthSnapshotV1` initialized with
/// `version = PERF_SNAPSHOT_VERSION` and `struct_size = size_of::<HostAuthSnapshotV1>()`.
#[no_mangle]
pub unsafe extern "C" fn hm_auth_snapshot(out: *mut HostAuthSnapshotV1) -> bool {
    if out.is_null() {
        return false;
    }
    let dst = unsafe { &mut *out };
    if dst.version != PERF_SNAPSHOT_VERSION
        || dst.struct_size != std::mem::size_of::<HostAuthSnapshotV1>() as u32
    {
        return false;
    }
    let Some(host) = current() else {
        *dst = HostAuthSnapshotV1 {
            version: PERF_SNAPSHOT_VERSION,
            struct_size: std::mem::size_of::<HostAuthSnapshotV1>() as u32,
            ..Default::default()
        };
        return true;
    };
    let s = host.lock();
    *dst = HostAuthSnapshotV1 {
        version: PERF_SNAPSHOT_VERSION,
        struct_size: std::mem::size_of::<HostAuthSnapshotV1>() as u32,
        phase: s.phase as i32,
        codec: s.codec as i32,
        epoch: s.perf.epoch,
        unattended: u8::from(s.lease.is_some()),
        require_encrypted: u8::from(host.require_encrypted(&s)),
        encrypted: u8::from(s.encrypted),
        lease_active: u8::from(s.lease_active()),
        os_capture: u8::from(s.os_capture),
        peer_present: u8::from(!s.peer_id.is_empty()),
        _pad: [0; 2],
        _pad2: 0,
        capture_gen: s.capture_gen,
    };
    true
}

#[no_mangle]
pub extern "C" fn hm_control(enabled: bool) -> bool {
    let Some(host) = current() else { return false };
    let ok = {
        let mut s = host.lock();
        if enabled {
            s.set_input(true)
        } else {
            s.revoke_input();
            true
        }
    };
    if ok {
        host.tx_cv.notify_one();
        host.input_cv.notify_all();
    }
    ok
}

#[no_mangle]
pub extern "C" fn hm_clipboard(enabled: bool) -> bool {
    let Some(host) = current() else { return false };
    let ok = host.lock().authorize_clipboard(enabled);
    if ok {
        host.tx_cv.notify_one();
    }
    ok
}

/// # Safety
/// The local UI supplies a readable UTF-8 text buffer valid for this call.
#[no_mangle]
pub unsafe extern "C" fn hm_send_text(data: *const u8, len: usize) -> bool {
    if data.is_null() || len == 0 || len > MAX_TEXT {
        return false;
    }
    let Some(host) = current() else { return false };
    {
        let mut s = host.lock();
        if !s.clipboard || s.outgoing.is_some() || s.remaining().is_zero() {
            return false;
        }
        let Ok(text) = std::str::from_utf8(std::slice::from_raw_parts(data, len)) else {
            return false;
        };
        if text.contains('\0') {
            return false;
        }
        s.outgoing = Some(Zeroizing::new(text.to_owned()));
    }
    host.tx_cv.notify_one();
    true
}

#[no_mangle]
pub extern "C" fn hm_show_cursor() -> bool {
    current().is_none_or(|host| host.show_cursor())
}

#[no_mangle]
pub extern "C" fn hm_wait_input(timeout_ms: u32) -> bool {
    current().is_some_and(|host| host.wait_input(Duration::from_millis(timeout_ms.min(20) as u64)))
}

/// # Safety
/// Native provides an aligned writable event. A negative return means release held keys.
#[no_mangle]
pub unsafe extern "C" fn hm_poll(out: *mut Event) -> i32 {
    unsafe { hm_poll_timed(out, std::ptr::null_mut(), std::ptr::null_mut()) }
}

/// # Safety
/// As for hm_poll. Optional timing outputs must be writable when non-null.
/// Queue age is local to the host, measured from the most recent sample.
#[no_mangle]
pub unsafe extern "C" fn hm_poll_timed(
    out: *mut Event,
    queue_us: *mut u64,
    merged: *mut u32,
) -> i32 {
    if out.is_null() {
        return -1;
    }
    let Some(host) = current() else { return -1 };
    let mut s = host.lock();
    if !s.input.enabled || s.phase != Phase::Sharing || s.remaining().is_zero() {
        return -1;
    }
    if let Some(item) = s.input.pop_timed() {
        out.write(item.event);
        if !queue_us.is_null() {
            queue_us.write(item.arrived.elapsed().as_micros() as u64);
        }
        if !merged.is_null() {
            merged.write(item.merged);
        }
        1
    } else {
        0
    }
}

#[no_mangle]
pub extern "C" fn hm_need_key() -> bool {
    current().is_some_and(|host| {
        let s = host.lock();
        s.os_capture
            && s.key_needed
            && matches!(s.phase, Phase::Arming | Phase::Capturing | Phase::Sharing)
    })
}

/// # Safety
/// The encoder owns the indicated bytes until the call returns.
#[no_mangle]
pub unsafe extern "C" fn hm_frame_tagged(
    codec: i32,
    data: *const u8,
    len: usize,
    pts: i64,
    key: bool,
    capture_gen: u64,
    epoch: u32,
) -> bool {
    let codec = match codec {
        8 => Codec::Vp8,
        264 => Codec::H264,
        _ => return false,
    };
    if data.is_null() || len == 0 || len > MAX_FRAME {
        if let Some(host) = current() {
            let mut s = host.lock();
            if matches!(s.phase, Phase::Arming | Phase::Capturing | Phase::Sharing) {
                s.request_key();
            }
        }
        return false;
    }
    current().is_some_and(|host| {
        host.submit_tagged(
            codec,
            std::slice::from_raw_parts(data, len),
            pts,
            key,
            capture_gen,
            epoch,
        )
    })
}

/// # Safety
/// The encoder owns the indicated bytes until the call returns.
#[no_mangle]
pub unsafe extern "C" fn hm_frame(
    codec: i32,
    data: *const u8,
    len: usize,
    pts: i64,
    key: bool,
) -> bool {
    let codec = match codec {
        8 => Codec::Vp8,
        264 => Codec::H264,
        _ => return false,
    };
    if data.is_null() || len == 0 || len > MAX_FRAME {
        if let Some(host) = current() {
            let mut s = host.lock();
            if matches!(s.phase, Phase::Arming | Phase::Capturing | Phase::Sharing) {
                s.request_key();
            }
        }
        return false;
    }
    current()
        .is_some_and(|host| host.submit(codec, std::slice::from_raw_parts(data, len), pts, key))
}

#[derive(Default)]
#[repr(C)]
pub struct HostPerfSnapshotV1 {
    pub version: u32,
    pub struct_size: u32,
    pub epoch: u32,
    pub queue_frames: u32,
    pub tx_admitted: u64,
    pub tx_rejected: u64,
    pub tx_attempts: u64,
    pub tx_ok: u64,
    pub tx_bytes: u64,
    pub write_error: u64,
    pub unauthorized_tx: u64,
    pub tx_queue_hist: PerfHist,
    pub write_hist: PerfHist,
}

/// # Safety
/// `out` must point to a writable, properly aligned `HostPerfSnapshotV1` initialized with
/// `version = PERF_SNAPSHOT_VERSION` and `struct_size = size_of::<HostPerfSnapshotV1>()`.
#[no_mangle]
pub unsafe extern "C" fn hm_perf_snapshot(out: *mut HostPerfSnapshotV1, reset_hist: bool) -> bool {
    if out.is_null() {
        return false;
    }
    let dst = unsafe { &mut *out };
    if dst.version != PERF_SNAPSHOT_VERSION
        || dst.struct_size != std::mem::size_of::<HostPerfSnapshotV1>() as u32
    {
        return false;
    }
    let Some(host) = current() else {
        *dst = HostPerfSnapshotV1 {
            version: PERF_SNAPSHOT_VERSION,
            struct_size: std::mem::size_of::<HostPerfSnapshotV1>() as u32,
            ..Default::default()
        };
        return true;
    };
    let mut s = host.lock();
    let tx_queue_hist = if reset_hist {
        s.perf.tx_queue_hist.take()
    } else {
        s.perf.tx_queue_hist
    };
    let write_hist = if reset_hist {
        s.perf.write_hist.take()
    } else {
        s.perf.write_hist
    };
    *dst = HostPerfSnapshotV1 {
        version: PERF_SNAPSHOT_VERSION,
        struct_size: std::mem::size_of::<HostPerfSnapshotV1>() as u32,
        epoch: s.perf.epoch,
        queue_frames: s.frames.len() as u32,
        tx_admitted: s.perf.tx_admitted,
        tx_rejected: s.perf.tx_rejected,
        tx_attempts: s.perf.tx_attempts,
        tx_ok: s.perf.tx_ok,
        tx_bytes: s.perf.tx_bytes,
        write_error: s.perf.write_error,
        unauthorized_tx: s.perf.unauthorized_tx,
        tx_queue_hist,
        write_hist,
    };
    true
}
