// SPDX-License-Identifier: AGPL-3.0-only
//! Pure controller core mirroring the host's three modes and security boundaries:
//! LAN direct (compatible, unencrypted), pinned public-key direct (KX v1),
//! and self-hosted hbbs+hbbr relay (KX v1, fail-closed, never trusts peer relay URL).
use crate::{
    crypto,
    perf::PerfHist,
    transport::{self, Channel, IN_LIMIT, MAX_FRAME, MAX_TEXT, VERSION},
    wire::{
        message::{self as m, message::Union as Body, permission_info::Permission, Message},
        rendezvous as rz,
    },
};
use bytes::Bytes;
use std::{
    collections::VecDeque,
    io,
    net::{Shutdown, SocketAddr, SocketAddrV4, TcpStream},
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Condvar, Mutex, MutexGuard,
    },
    thread,
    time::{Duration, Instant},
};
use zeroize::{Zeroize, Zeroizing};

const CONNECT_TIMEOUT: Duration = Duration::from_secs(4);
const HANDSHAKE_TIMEOUT: Duration = Duration::from_secs(8);
const KEEPALIVE_INTERVAL: Duration = Duration::from_secs(5);
const NO_REPLY_TIMEOUT: Duration = Duration::from_secs(30);
const VIDEO_QUEUE_CAP: usize = 32;
const VIDEO_QUEUE_SOFT_CAP: usize = 10;
const UNATTENDED_CODE_LEN: usize = 6;
const OUT_QUEUE_CAP: usize = 128;

// Values are part of the native ABI.
#[allow(dead_code)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum CtrlPhase {
    Idle = 0,
    Connecting = 1,
    Handshaking = 2,
    Authenticating = 3,
    WaitingApproval = 4,
    Streaming = 5,
    Ended = 6,
    Failed = 7,
}

#[allow(dead_code)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum CtrlFailure {
    None = 0,
    Config = 1,
    Busy = 2,
    Tcp = 3,
    ServerKey = 4,
    ServerSig = 5,
    PeerSig = 6,
    PeerOffline = 7,
    RelayRefused = 8,
    Handshake = 9,
    Password = 10,
    Codec = 11,
    Login = 12,
    NoReply = 13,
    Disconnected = 14,
}

impl From<io::Error> for CtrlFailure {
    fn from(error: io::Error) -> Self {
        match error.kind() {
            io::ErrorKind::UnexpectedEof
            | io::ErrorKind::ConnectionReset
            | io::ErrorKind::BrokenPipe => Self::Disconnected,
            _ => Self::Tcp,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum CtrlCodec {
    Undecided = 0,
    Vp8 = 8,
    H264 = 264,
}

#[derive(Clone, Debug)]
pub enum CtrlMode {
    Lan {
        address: SocketAddrV4,
    },
    Pinned {
        address: SocketAddrV4,
        peer_id: String,
        peer_pk: [u8; 32],
    },
    Relay {
        hbbs: String,
        hbbr: String,
        server_key: String,
        server_pk: [u8; 32],
        peer_id: String,
    },
}

impl CtrlMode {
    pub fn parse(
        method: i32,
        address: &str,
        relay: &str,
        key: &str,
        peer_id: &str,
    ) -> Result<Self, CtrlFailure> {
        match method {
            0 => {
                let ep =
                    transport::parse_endpoint(address, 21118).map_err(|_| CtrlFailure::Config)?;
                let addr: SocketAddrV4 = ep.parse().map_err(|_| CtrlFailure::Config)?;
                let ip = *addr.ip();
                if ip.is_unspecified() || ip.is_broadcast() || ip.is_multicast() {
                    return Err(CtrlFailure::Config);
                }
                Ok(Self::Lan { address: addr })
            }
            1 => {
                let ep =
                    transport::parse_endpoint(address, 21118).map_err(|_| CtrlFailure::Config)?;
                let addr: SocketAddrV4 = ep.parse().map_err(|_| CtrlFailure::Config)?;
                let ip = *addr.ip();
                if ip.is_unspecified() || ip.is_broadcast() || ip.is_multicast() {
                    return Err(CtrlFailure::Config);
                }
                let id = peer_id.trim();
                if !transport::valid_peer_id(id) {
                    return Err(CtrlFailure::Config);
                }
                let peer_pk = crypto::decode_rs_pk(key).ok_or(CtrlFailure::ServerKey)?;
                Ok(Self::Pinned {
                    address: addr,
                    peer_id: id.to_owned(),
                    peer_pk,
                })
            }
            2 => {
                let server_pk = crypto::decode_rs_pk(key).ok_or(CtrlFailure::ServerKey)?;
                let hbbs =
                    transport::parse_endpoint(address, 21116).map_err(|_| CtrlFailure::Config)?;
                let hbbr = if relay.trim().is_empty() {
                    transport::parse_endpoint(hbbs.split(':').next().unwrap(), 21117)
                        .map_err(|_| CtrlFailure::Config)?
                } else {
                    transport::parse_endpoint(relay, 21117).map_err(|_| CtrlFailure::Config)?
                };
                let id = peer_id.trim();
                if !transport::valid_peer_id(id) {
                    return Err(CtrlFailure::Config);
                }
                Ok(Self::Relay {
                    hbbs,
                    hbbr,
                    server_key: crypto::encode_rs_pk(&server_pk),
                    server_pk,
                    peer_id: id.to_owned(),
                })
            }
            _ => Err(CtrlFailure::Config),
        }
    }

    pub fn encrypted(&self) -> bool {
        !matches!(self, Self::Lan { .. })
    }

    pub fn is_relay(&self) -> bool {
        matches!(self, Self::Relay { .. })
    }
}

pub struct CtrlConfig {
    pub mode: CtrlMode,
    pub password: Zeroizing<String>,
    /// 0 = Auto (HW H.264 -> SW H.264, VP8 fallback), 1 = SW H.264, 2 = VP8 only.
    pub decoder_pref: i32,
    pub read_only: bool,
    pub clip_enabled: bool,
}

/// Policy thresholds for controller video queue-age and byte-budget control.
/// Disabled by default (`enabled: false`) to preserve the legacy 10/32 frame baseline.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct QueueAgeConfig {
    pub enabled: bool,
    pub soft_ms: u64,
    pub hard_ms: u64,
    pub max_bytes: usize,
    pub refresh_cooldown_ms: u64,
    pub refresh_retry_ms: u64,
}

impl Default for QueueAgeConfig {
    fn default() -> Self {
        Self {
            enabled: false,
            soft_ms: 33,
            hard_ms: 80,
            max_bytes: 16 * 1024 * 1024,
            refresh_cooldown_ms: 250,
            refresh_retry_ms: 500,
        }
    }
}

impl QueueAgeConfig {
    /// Returns build-time defaults: disabled unless compiled with `--features queue-age-policy`.
    pub fn from_build_defaults() -> Self {
        Self {
            enabled: cfg!(feature = "queue-age-policy"),
            ..Self::default()
        }
    }

    #[inline]
    fn soft_age(&self) -> Duration {
        Duration::from_millis(self.soft_ms)
    }

    #[inline]
    fn hard_age(&self) -> Duration {
        Duration::from_millis(self.hard_ms)
    }

    #[inline]
    fn refresh_cooldown(&self) -> Duration {
        Duration::from_millis(self.refresh_cooldown_ms)
    }

    #[inline]
    fn refresh_retry(&self) -> Duration {
        Duration::from_millis(self.refresh_retry_ms)
    }
}

#[derive(Clone, Copy, Debug, Default)]
struct H264NalFlags {
    has_idr: bool,
    has_sps: bool,
    has_pps: bool,
}

/// Scans an Annex-B H.264 access unit for IDR (5), SPS (7), and PPS (8) NAL headers.
fn scan_h264_nals(data: &[u8]) -> H264NalFlags {
    let mut flags = H264NalFlags::default();
    let len = data.len();
    let mut i = 0;
    while i + 3 < len {
        if data[i] == 0 && data[i + 1] == 0 {
            let nal_pos = if data[i + 2] == 1 {
                i + 3
            } else if data[i + 2] == 0 && i + 4 < len && data[i + 3] == 1 {
                i + 4
            } else {
                i += 1;
                continue;
            };
            if nal_pos < len {
                match data[nal_pos] & 0x1F {
                    5 => flags.has_idr = true,
                    7 => flags.has_sps = true,
                    8 => flags.has_pps = true,
                    _ => {}
                }
                if flags.has_idr && flags.has_sps && flags.has_pps {
                    return flags;
                }
                i = nal_pos + 1;
                continue;
            }
        }
        i += 1;
    }
    flags
}

#[inline]
fn is_sync_point_with_csd(codec: CtrlCodec, data: &[u8], key: bool, decoder_has_csd: bool) -> bool {
    match codec {
        CtrlCodec::H264 => {
            let nal = scan_h264_nals(data);
            nal.has_idr && ((nal.has_sps && nal.has_pps) || decoder_has_csd)
        }
        CtrlCodec::Vp8 => key,
        CtrlCodec::Undecided => false,
    }
}

pub struct VideoPacket {
    pub data: Vec<u8>,
    pub codec: CtrlCodec,
    pub key: bool,
    pub received_at: Instant,
    pub stale: bool,
}

#[derive(Default)]
pub struct CtrlPerf {
    pub rx_in: u64,
    pub rx_bytes: u64,
    pub rx_accepted: u64,
    pub queued_bytes: u64,
    pub max_queued_bytes: u64,
    pub max_oldest_us: u64,
    pub drop_expired: u64,
    pub wait_key_drop: u64,
    pub refresh_wanted: u64,
    pub refresh_queued: u64,
    pub refresh_rejected: u64,
    pub refresh_written: u64,
    pub rx_queue_hist: PerfHist,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct CtrlSnapshot {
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

pub struct CtrlState {
    pub phase: CtrlPhase,
    pub error: CtrlFailure,
    pub codec: CtrlCodec,
    pub encrypted: bool,
    pub kx_version: i32,
    pub relay: bool,
    pub width: i32,
    pub height: i32,
    pub origin_x: i32,
    pub origin_y: i32,
    pub peer_label: String,
    pub rx: u32,
    pub dropped: u32,
    pub tx: u32,
    pub video_bytes: u64,
    pub rtt_ms: i32,
    /// -1 = unspecified by peer (allowed), 0 = denied by host, 1 = granted by host.
    pub kb_perm: i32,
    /// -1 = unspecified by peer, 0 = denied by host, 1 = granted by host.
    pub clip_perm: i32,
    pub read_only: bool,
    pub clipboard: bool,
    pub incoming: Option<Zeroizing<String>>,
    pub text_skipped: bool,
    pub password: Zeroizing<String>,
    pub queue_cfg: QueueAgeConfig,
    pub decoder_has_csd: bool,
    pub queue_gen: u64,
    pub need_keyframe: bool,
    pub allow_oversized_key_once: bool,
    pub refresh_pending: bool,
    pub last_refresh_enqueued_at: Option<Instant>,
    pub last_refresh_sent_at: Option<Instant>,
    pub refresh_retry_due_at: Option<Instant>,
    pub refresh_retried: bool,
    pub last_sync_received_at: Option<Instant>,
    pub last_recovered_at: Option<Instant>,
    pub close_requested: bool,
    pub stopped: bool,
    pub socket: Option<TcpStream>,
    pub outgoing: VecDeque<(Instant, Body)>,
    pub video_queue: VecDeque<VideoPacket>,
    pub perf: CtrlPerf,
}

impl CtrlState {
    fn terminal(&self) -> bool {
        matches!(self.phase, CtrlPhase::Ended | CtrlPhase::Failed)
    }

    fn enqueue(&mut self, body: Body) -> bool {
        self.enqueue_after(Duration::ZERO, body)
    }

    fn clear_clipboard_text(&mut self) {
        self.incoming = None;
        self.text_skipped = false;
        self.outgoing.retain(|(_, body)| !matches!(body, Body::Clipboard(_)));
    }

    pub(crate) fn enqueue_after(&mut self, delay: Duration, body: Body) -> bool {
        if self.stopped {
            return false;
        }
        if self.outgoing.len() < OUT_QUEUE_CAP {
            self.outgoing.push_back((Instant::now() + delay, body));
            return true;
        }
        // Never drop a key-up release because of queued coalescible mouse moves.
        let is_key_release = matches!(&body, Body::KeyEvent(k) if !k.down && !k.press);
        if is_key_release {
            if let Some(pos) = self
                .outgoing
                .iter()
                .position(|(_, b)| matches!(b, Body::MouseEvent(m) if (m.mask & 0x7) == 0))
            {
                self.outgoing.remove(pos);
                self.outgoing.push_back((Instant::now() + delay, body));
                return true;
            }
        }
        false
    }

    pub(crate) fn enqueue_refresh_at(&mut self, now: Instant, is_retry: bool) -> bool {
        if self.stopped {
            self.perf.refresh_wanted = self.perf.refresh_wanted.saturating_add(1);
            self.perf.refresh_rejected = self.perf.refresh_rejected.saturating_add(1);
            return false;
        }
        if self.queue_cfg.enabled && !is_retry {
            if let Some(last) = self.last_refresh_enqueued_at {
                if now.saturating_duration_since(last) < self.queue_cfg.refresh_cooldown() {
                    return false;
                }
            }
        }
        self.perf.refresh_wanted = self.perf.refresh_wanted.saturating_add(1);
        let mut misc = m::Misc::new();
        misc.set_refresh_video(true);
        if self.enqueue_after(Duration::ZERO, Body::Misc(misc)) {
            self.perf.refresh_queued = self.perf.refresh_queued.saturating_add(1);
            self.refresh_pending = true;
            self.last_refresh_enqueued_at = Some(now);
            if self.queue_cfg.enabled {
                if is_retry {
                    self.refresh_retry_due_at = None;
                    self.refresh_retried = true;
                } else {
                    self.refresh_retry_due_at = Some(now + self.queue_cfg.refresh_retry());
                    self.refresh_retried = false;
                }
            }
            true
        } else {
            self.perf.refresh_rejected = self.perf.refresh_rejected.saturating_add(1);
            self.refresh_pending = false;
            if is_retry {
                // Keep retryable once outbound queue space is available.
                self.refresh_retried = false;
            }
            false
        }
    }

    fn enqueue_refresh(&mut self) -> bool {
        self.enqueue_refresh_at(Instant::now(), false)
    }

    pub(crate) fn poll_refresh_retry_at(&mut self, now: Instant) -> bool {
        if self.stopped
            || self.phase != CtrlPhase::Streaming
            || !self.queue_cfg.enabled
            || !self.refresh_pending
            || self.refresh_retried
        {
            return false;
        }
        if self.refresh_retry_due_at.is_some_and(|due| now >= due) {
            return self.enqueue_refresh_at(now, true);
        }
        false
    }

    #[allow(dead_code)]
    pub(crate) fn set_decoder_has_csd(&mut self, has_csd: bool) {
        self.decoder_has_csd = has_csd;
    }

    #[inline]
    fn record_max_oldest_at(&mut self, now: Instant) {
        if let Some(front) = self.video_queue.front() {
            let age_us = now.saturating_duration_since(front.received_at).as_micros() as u64;
            self.perf.max_oldest_us = self.perf.max_oldest_us.max(age_us);
        }
    }

    fn clear_video_queue(&mut self, count_dropped: bool, count_expired: bool) {
        let n = self.video_queue.len();
        if n > 0 {
            if count_dropped {
                self.dropped = self.dropped.saturating_add(n as u32);
            }
            if count_expired {
                self.perf.drop_expired = self.perf.drop_expired.saturating_add(n as u64);
            }
            self.video_queue.clear();
        }
        self.perf.queued_bytes = 0;
    }

    fn drop_video_prefix(&mut self, count: usize, count_expired: bool) {
        let n = count.min(self.video_queue.len());
        for _ in 0..n {
            if let Some(pkt) = self.video_queue.pop_front() {
                self.perf.queued_bytes = self.perf.queued_bytes.saturating_sub(pkt.data.len() as u64);
                self.dropped = self.dropped.saturating_add(1);
                if count_expired {
                    self.perf.drop_expired = self.perf.drop_expired.saturating_add(1);
                }
            }
        }
        if self.video_queue.is_empty() {
            self.perf.queued_bytes = 0;
        }
    }

    pub(crate) fn reset_queue_state(&mut self) {
        self.clear_video_queue(false, false);
        self.need_keyframe = false;
        self.decoder_has_csd = false;
        self.allow_oversized_key_once = false;
        self.refresh_pending = false;
        self.last_refresh_enqueued_at = None;
        self.last_refresh_sent_at = None;
        self.refresh_retry_due_at = None;
        self.refresh_retried = false;
        self.last_sync_received_at = None;
        self.last_recovered_at = None;
        self.queue_gen = self.queue_gen.wrapping_add(1);
    }

    fn find_latest_fresh_sync(&self, now: Instant) -> Option<usize> {
        let hard = self.queue_cfg.hard_age();
        let has_csd = self.decoder_has_csd;
        self.video_queue.iter().rposition(|pkt| {
            now.saturating_duration_since(pkt.received_at) < hard
                && is_sync_point_with_csd(pkt.codec, &pkt.data, pkt.key, has_csd)
        })
    }

    fn mark_soft_stale(&mut self, now: Instant) {
        let soft = self.queue_cfg.soft_age();
        for pkt in &mut self.video_queue {
            if !pkt.stale && now.saturating_duration_since(pkt.received_at) >= soft {
                pkt.stale = true;
            }
        }
    }

    fn front_oversized_sync_excess(&self, now: Instant, max_bytes: u64) -> u64 {
        let hard = self.queue_cfg.hard_age();
        self.video_queue
            .front()
            .filter(|p| {
                now.saturating_duration_since(p.received_at) < hard
                    && is_sync_point_with_csd(p.codec, &p.data, p.key, self.decoder_has_csd)
                    && (p.data.len() as u64) > max_bytes
            })
            .map_or(0, |p| (p.data.len() as u64).saturating_sub(max_bytes))
    }

    pub(crate) fn enqueue_mouse(&mut self, ev: m::MouseEvent) {
        if self.stopped {
            return;
        }
        let is_move = (ev.mask & 0x7) == 0;
        if is_move {
            if let Some((_, Body::MouseEvent(prev))) = self.outgoing.back_mut() {
                if prev.mask == ev.mask && prev.modifiers == ev.modifiers {
                    prev.x = ev.x;
                    prev.y = ev.y;
                    return;
                }
            }
        }
        if self.outgoing.len() < OUT_QUEUE_CAP {
            self.outgoing
                .push_back((Instant::now(), Body::MouseEvent(ev)));
            return;
        }
        if !is_move {
            if let Some(pos) = self
                .outgoing
                .iter()
                .position(|(_, body)| matches!(body, Body::MouseEvent(m) if (m.mask & 0x7) == 0))
            {
                self.outgoing.remove(pos);
                self.outgoing
                    .push_back((Instant::now(), Body::MouseEvent(ev)));
            }
        }
    }

    pub(crate) fn push_video(&mut self, data: Vec<u8>, codec: CtrlCodec, key: bool) -> bool {
        self.push_video_at(data, codec, key, Instant::now())
    }

    pub(crate) fn push_video_at(
        &mut self,
        data: Vec<u8>,
        codec: CtrlCodec,
        key: bool,
        now: Instant,
    ) -> bool {
        if data.is_empty() || data.len() > MAX_FRAME {
            self.dropped = self.dropped.saturating_add(1);
            return false;
        }
        let pkt_bytes = data.len() as u64;
        self.perf.rx_in = self.perf.rx_in.saturating_add(1);
        self.perf.rx_bytes = self.perf.rx_bytes.saturating_add(pkt_bytes);

        if self.codec != CtrlCodec::Undecided && self.codec != codec {
            self.reset_queue_state();
        }
        self.codec = codec;

        if !self.queue_cfg.enabled {
            // Default legacy Group A behavior (10/32 frame caps).
            if self.need_keyframe {
                if !key {
                    self.dropped = self.dropped.saturating_add(1);
                    self.perf.wait_key_drop = self.perf.wait_key_drop.saturating_add(1);
                    return false;
                }
                self.need_keyframe = false;
                self.last_recovered_at = Some(now);
            }
            let mut requested_refresh = false;
            if key {
                self.last_sync_received_at = Some(now);
                if self.refresh_pending {
                    self.last_recovered_at = Some(now);
                }
                self.refresh_pending = false;
                self.refresh_retry_due_at = None;
                self.refresh_retried = false;
                if self.video_queue.len() >= 2 {
                    self.clear_video_queue(true, false);
                }
            } else if self.video_queue.len() >= VIDEO_QUEUE_CAP {
                self.clear_video_queue(true, false);
                self.need_keyframe = true;
                self.dropped = self.dropped.saturating_add(1);
                return self.enqueue_refresh_at(now, false);
            } else if self.video_queue.len() >= VIDEO_QUEUE_SOFT_CAP && !self.refresh_pending {
                requested_refresh = self.enqueue_refresh_at(now, false);
            }
            self.record_max_oldest_at(now);
            self.video_bytes = self.video_bytes.saturating_add(pkt_bytes);
            self.rx = self.rx.saturating_add(1);
            self.perf.rx_accepted = self.perf.rx_accepted.saturating_add(1);
            self.perf.queued_bytes = self.perf.queued_bytes.saturating_add(pkt_bytes);
            self.perf.max_queued_bytes = self.perf.max_queued_bytes.max(self.perf.queued_bytes);
            self.video_queue.push_back(VideoPacket {
                data,
                codec,
                key,
                received_at: now,
                stale: false,
            });
            return requested_refresh;
        }

        // Queue-age and byte-budget policy enabled.
        self.record_max_oldest_at(now);
        let is_sync = is_sync_point_with_csd(codec, &data, key, self.decoder_has_csd);
        if self.need_keyframe {
            if !is_sync {
                self.dropped = self.dropped.saturating_add(1);
                self.perf.wait_key_drop = self.perf.wait_key_drop.saturating_add(1);
                return false;
            }
        }

        self.mark_soft_stale(now);
        let hard = self.queue_cfg.hard_age();
        let max_bytes = self.queue_cfg.max_bytes as u64;
        let mut requested_refresh = false;

        if is_sync {
            let was_recovering = self.need_keyframe || self.refresh_pending;
            self.last_sync_received_at = Some(now);
            if was_recovering {
                self.last_recovered_at = Some(now);
            }
            self.need_keyframe = false;
            self.refresh_pending = false;
            self.refresh_retry_due_at = None;
            self.refresh_retried = false;

            let expired_front = self
                .video_queue
                .front()
                .is_some_and(|p| now.saturating_duration_since(p.received_at) >= hard);
            let over_bytes = self.perf.queued_bytes.saturating_add(pkt_bytes) > max_bytes;
            if self.video_queue.len() >= 2 || expired_front || over_bytes {
                self.clear_video_queue(true, expired_front || over_bytes);
            }
            // Allow a single legitimate large keyframe to enter after clear/fast-forward
            // even when its size exceeds `max_bytes`, preventing recovery deadlock.
            self.allow_oversized_key_once = false;
        } else {
            let hard_age_hit = self
                .video_queue
                .front()
                .is_some_and(|p| now.saturating_duration_since(p.received_at) >= hard);
            let excess = self.front_oversized_sync_excess(now, max_bytes);
            let byte_hit = self
                .perf
                .queued_bytes
                .saturating_add(pkt_bytes)
                .saturating_sub(excess)
                > max_bytes;
            let frame_cap_hit = self.video_queue.len() >= VIDEO_QUEUE_CAP;

            if hard_age_hit || byte_hit || frame_cap_hit {
                let mut recovered = false;
                if let Some(sync_idx) = self.find_latest_fresh_sync(now) {
                    self.drop_video_prefix(sync_idx, true);
                    let excess_after = self.front_oversized_sync_excess(now, max_bytes);
                    let fits_bytes = self
                        .perf
                        .queued_bytes
                        .saturating_add(pkt_bytes)
                        .saturating_sub(excess_after)
                        <= max_bytes;
                    if fits_bytes && self.video_queue.len() < VIDEO_QUEUE_CAP {
                        recovered = true;
                    }
                }
                if !recovered {
                    self.clear_video_queue(true, true);
                    self.need_keyframe = true;
                    self.allow_oversized_key_once = true;
                    self.dropped = self.dropped.saturating_add(1);
                    self.perf.wait_key_drop = self.perf.wait_key_drop.saturating_add(1);
                    return self.enqueue_refresh_at(now, false);
                }
            }

            if self.video_queue.len() >= VIDEO_QUEUE_SOFT_CAP && !self.refresh_pending {
                requested_refresh = self.enqueue_refresh_at(now, false);
            }
        }

        self.video_bytes = self.video_bytes.saturating_add(pkt_bytes);
        self.rx = self.rx.saturating_add(1);
        self.perf.rx_accepted = self.perf.rx_accepted.saturating_add(1);
        self.perf.queued_bytes = self.perf.queued_bytes.saturating_add(pkt_bytes);
        self.perf.max_queued_bytes = self.perf.max_queued_bytes.max(self.perf.queued_bytes);
        self.video_queue.push_back(VideoPacket {
            data,
            codec,
            key,
            received_at: now,
            stale: false,
        });
        requested_refresh
    }

    pub(crate) fn pop_video_state_at(&mut self, now: Instant) -> (Option<VideoPacket>, bool) {
        if self.video_queue.is_empty() {
            return (None, false);
        }
        self.record_max_oldest_at(now);
        let mut notify_out = false;
        if self.queue_cfg.enabled {
            let hard = self.queue_cfg.hard_age();
            let max_bytes = self.queue_cfg.max_bytes as u64;
            let hard_age_hit = self
                .video_queue
                .front()
                .is_some_and(|p| now.saturating_duration_since(p.received_at) >= hard);
            let excess = self.front_oversized_sync_excess(now, max_bytes);
            let byte_hit = self.perf.queued_bytes.saturating_sub(excess) > max_bytes;
            if hard_age_hit || byte_hit {
                let mut recovered = false;
                if let Some(sync_idx) = self.find_latest_fresh_sync(now) {
                    self.drop_video_prefix(sync_idx, true);
                    let excess_after = self.front_oversized_sync_excess(now, max_bytes);
                    if self.perf.queued_bytes.saturating_sub(excess_after) <= max_bytes {
                        recovered = true;
                    }
                }
                if !recovered {
                    self.clear_video_queue(true, true);
                    self.need_keyframe = true;
                    self.allow_oversized_key_once = true;
                    notify_out = self.enqueue_refresh_at(now, false);
                    return (None, notify_out);
                }
            }
            self.mark_soft_stale(now);
        }

        let Some(mut pkt) = self.video_queue.pop_front() else {
            return (None, notify_out);
        };
        self.perf.queued_bytes = self.perf.queued_bytes.saturating_sub(pkt.data.len() as u64);
        if self.video_queue.is_empty() {
            self.perf.queued_bytes = 0;
        }
        let q_dur = now.saturating_duration_since(pkt.received_at);
        let q_us = q_dur.as_micros() as u64;
        self.perf.max_oldest_us = self.perf.max_oldest_us.max(q_us);
        self.perf.rx_queue_hist.record(q_us);
        if self.queue_cfg.enabled {
            if q_dur >= self.queue_cfg.soft_age() {
                pkt.stale = true;
            }
            if pkt.codec == CtrlCodec::H264 {
                let nal = scan_h264_nals(&pkt.data);
                if nal.has_sps && nal.has_pps {
                    self.decoder_has_csd = true;
                }
            }
        }
        (Some(pkt), notify_out)
    }

    pub fn snapshot(&self) -> CtrlSnapshot {
        CtrlSnapshot {
            phase: self.phase as i32,
            error: self.error as i32,
            codec: self.codec as i32,
            encrypted: i32::from(self.encrypted),
            kx_version: self.kx_version,
            relay: i32::from(self.relay),
            width: self.width,
            height: self.height,
            origin_x: self.origin_x,
            origin_y: self.origin_y,
            rx: self.rx,
            dropped: self.dropped,
            tx: self.tx,
            video_bytes: self.video_bytes,
            rtt_ms: self.rtt_ms,
            kb_perm: self.kb_perm,
            clip_perm: self.clip_perm,
            read_only: i32::from(self.read_only),
            clipboard: i32::from(self.clipboard),
            text: if self.text_skipped {
                -1
            } else {
                i32::from(self.incoming.is_some())
            },
        }
    }
}

pub struct CtrlSession {
    pub state: Mutex<CtrlState>,
    out_cv: Condvar,
    video_cv: Condvar,
    pub mode: CtrlMode,
    pub decoder_pref: i32,
    client_id: String,
    unattended: bool,
    worker: Mutex<Option<thread::JoinHandle<()>>>,
}

impl CtrlSession {
    #[cfg(test)]
    pub fn connect(cfg: CtrlConfig) -> Result<Arc<Self>, CtrlFailure> {
        Self::connect_as(cfg, "")
    }

    pub fn connect_as(cfg: CtrlConfig, selector: &str) -> Result<Arc<Self>, CtrlFailure> {
        if !(0..=2).contains(&cfg.decoder_pref) {
            return Err(CtrlFailure::Config);
        }
        let encrypted_mode = cfg.mode.encrypted();
        let unattended = !selector.is_empty();
        // A stable label is opt-in for a preauthorized connection. Ordinary
        // invitations still use an ephemeral ID.
        let client_id = if selector.is_empty() {
            let rand_id = crypto::random_bytes::<4>().map_err(|_| CtrlFailure::Config)?;
            format!("ctrl-{:08x}", u32::from_le_bytes(rand_id))
        } else if transport::valid_peer_id(selector) && cfg.password.len() == UNATTENDED_CODE_LEN {
            selector.to_owned()
        } else {
            return Err(CtrlFailure::Config);
        };
        let relay_mode = cfg.mode.is_relay();
        let session = Arc::new(Self {
            state: Mutex::new(CtrlState {
                phase: CtrlPhase::Connecting,
                error: CtrlFailure::None,
                codec: CtrlCodec::Undecided,
                encrypted: false,
                kx_version: -1,
                relay: relay_mode,
                width: 0,
                height: 0,
                origin_x: 0,
                origin_y: 0,
                peer_label: String::new(),
                rx: 0,
                dropped: 0,
                tx: 0,
                video_bytes: 0,
                rtt_ms: -1,
                kb_perm: if unattended { 0 } else { -1 },
                clip_perm: if unattended { 0 } else { -1 },
                read_only: cfg.read_only,
                clipboard: cfg.clip_enabled && encrypted_mode,
                incoming: None,
                text_skipped: false,
                password: cfg.password,
                queue_cfg: QueueAgeConfig::from_build_defaults(),
                decoder_has_csd: false,
                queue_gen: 0,
                need_keyframe: false,
                allow_oversized_key_once: false,
                refresh_pending: false,
                last_refresh_enqueued_at: None,
                last_refresh_sent_at: None,
                refresh_retry_due_at: None,
                refresh_retried: false,
                last_sync_received_at: None,
                last_recovered_at: None,
                close_requested: false,
                stopped: false,
                socket: None,
                outgoing: VecDeque::new(),
                video_queue: VecDeque::new(),
                perf: CtrlPerf::default(),
            }),
            out_cv: Condvar::new(),
            video_cv: Condvar::new(),
            mode: cfg.mode,
            decoder_pref: cfg.decoder_pref,
            client_id,
            unattended,
            worker: Mutex::new(None),
        });
        let worker_s = Arc::clone(&session);
        let handle = thread::Builder::new()
            .name("hm-ctrl".into())
            .spawn(move || {
                let result = run_controller(&worker_s);
                worker_s.finish(result.err().unwrap_or(CtrlFailure::None));
            })
            .map_err(|_| CtrlFailure::Tcp)?;
        *session.worker.lock().unwrap() = Some(handle);
        Ok(session)
    }

    pub fn lock(&self) -> MutexGuard<'_, CtrlState> {
        self.state.lock().unwrap()
    }

    pub fn status(&self) -> CtrlSnapshot {
        self.lock().snapshot()
    }

    pub fn is_stopped(&self) -> bool {
        self.lock().stopped
    }

    pub fn finish(&self, cause: CtrlFailure) {
        {
            let mut s = self.lock();
            if s.terminal() {
                return;
            }
            s.phase = if cause == CtrlFailure::None {
                CtrlPhase::Ended
            } else {
                CtrlPhase::Failed
            };
            s.error = cause;
            s.stopped = true;
            s.password.zeroize();
            s.incoming = None;
            s.text_skipped = false;
            s.outgoing.clear();
            s.reset_queue_state();
            if let Some(sock) = s.socket.take() {
                let _ = sock.shutdown(Shutdown::Both);
            }
        }
        self.out_cv.notify_all();
        self.video_cv.notify_all();
    }

    pub fn disconnect(&self) {
        {
            let mut s = self.lock();
            s.close_requested = true;
            s.stopped = true;
            s.password.zeroize();
            s.incoming = None;
            s.text_skipped = false;
            s.reset_queue_state();
        }
        self.out_cv.notify_all();
        self.video_cv.notify_all();
        if let Some(h) = self.worker.lock().unwrap().take() {
            let _ = h.join();
        }
        self.finish(CtrlFailure::None);
    }

    pub fn pop_video(&self) -> Option<VideoPacket> {
        self.pop_video_at(Instant::now())
    }

    pub(crate) fn pop_video_at(&self, now: Instant) -> Option<VideoPacket> {
        let (pkt, notify_out) = self.lock().pop_video_state_at(now);
        if notify_out {
            self.out_cv.notify_one();
        }
        pkt
    }

    #[allow(dead_code)]
    pub(crate) fn poll_refresh_retry_at(&self, now: Instant) -> bool {
        let notify = self.lock().poll_refresh_retry_at(now);
        if notify {
            self.out_cv.notify_one();
        }
        notify
    }

    pub fn pending_video(&self) -> usize {
        self.lock().video_queue.len()
    }

    pub fn wait_video(&self, timeout: Duration) -> usize {
        let st = self.lock();
        if !st.video_queue.is_empty() || st.stopped || st.terminal() {
            return st.video_queue.len();
        }
        let (st, _) = self
            .video_cv
            .wait_timeout_while(st, timeout, |s| {
                s.video_queue.is_empty() && !s.stopped && !s.terminal()
            })
            .unwrap();
        st.video_queue.len()
    }

    pub fn refresh(&self) {
        let notify = {
            let mut s = self.lock();
            if s.stopped || s.phase != CtrlPhase::Streaming {
                return;
            }
            s.enqueue_refresh()
        };
        if notify {
            self.out_cv.notify_one();
        }
    }

    pub fn set_options(&self, read_only: bool, clip_enabled: bool) -> bool {
        let mut notify = false;
        {
            let mut s = self.lock();
            if s.stopped {
                return false;
            }
            let clip_effective = clip_enabled && s.encrypted;
            if !clip_effective {
                s.clear_clipboard_text();
            }
            if s.phase == CtrlPhase::Streaming {
                let mut misc = m::Misc::new();
                misc.set_option(m::OptionMessage {
                    disable_keyboard: if read_only {
                        m::option_message::BoolOption::Yes
                    } else {
                        m::option_message::BoolOption::No
                    }
                    .into(),
                    disable_clipboard: if clip_effective {
                        m::option_message::BoolOption::No
                    } else {
                        m::option_message::BoolOption::Yes
                    }
                    .into(),
                    show_remote_cursor: if read_only {
                        m::option_message::BoolOption::Yes
                    } else {
                        m::option_message::BoolOption::No
                    }
                    .into(),
                    ..Default::default()
                });
                if !s.enqueue(Body::Misc(misc)) {
                    return false;
                }
                notify = true;
            }
            s.read_only = read_only;
            s.clipboard = clip_effective;
        }
        if notify {
            self.out_cv.notify_one();
        }
        true
    }

    pub fn send_clipboard(&self, text: &str) -> bool {
        if text.is_empty() || text.len() > MAX_TEXT || text.contains('\0') {
            return false;
        }
        {
            let mut s = self.lock();
            if s.stopped
                || s.phase != CtrlPhase::Streaming
                || !s.encrypted
                || !s.clipboard
                || s.clip_perm == 0
            {
                return false;
            }
            if !s.enqueue(Body::Clipboard(m::Clipboard {
                format: m::ClipboardFormat::Text.into(),
                content: Bytes::copy_from_slice(text.as_bytes()),
                ..Default::default()
            })) {
                return false;
            }
        }
        self.out_cv.notify_one();
        true
    }

    pub fn take_incoming_text(&self) -> Option<Zeroizing<String>> {
        let mut s = self.lock();
        if !s.clipboard || s.clip_perm == 0 {
            return None;
        }
        let text = s.incoming.take();
        if text.is_some() {
            s.text_skipped = false;
        }
        text
    }

    pub fn send_mouse(&self, evt_type: i32, buttons: i32, x: i32, y: i32, mod_mask: u32) -> bool {
        if !(0..=4).contains(&evt_type) {
            return false;
        }
        {
            let mut s = self.lock();
            if s.stopped || s.phase != CtrlPhase::Streaming || s.read_only || s.kb_perm == 0 {
                return false;
            }
            let (ax, ay) = if evt_type == 3 || evt_type == 4 {
                (x.clamp(-100, 100), y.clamp(-100, 100))
            } else if s.width > 0
                && s.height > 0
                && (0..s.width).contains(&x)
                && (0..s.height).contains(&y)
            {
                (s.origin_x + x, s.origin_y + y)
            } else if evt_type == 0 {
                return false;
            } else {
                (x, y)
            };
            let mask = ((buttons & 0x1F) << 3) | (evt_type & 0x7);
            s.enqueue_mouse(m::MouseEvent {
                mask,
                x: ax,
                y: ay,
                modifiers: modifiers_from_mask(mod_mask),
                ..Default::default()
            });
            s.tx = s.tx.saturating_add(1);
        }
        self.out_cv.notify_one();
        true
    }

    pub fn send_key_chr(&self, chr: u32, down: bool, mod_mask: u32) -> bool {
        if chr == 0 || chr > 0x10_FFFF {
            return false;
        }
        {
            let mut s = self.lock();
            if s.stopped || s.phase != CtrlPhase::Streaming || s.read_only || s.kb_perm == 0 {
                return false;
            }
            let mut k = m::KeyEvent::new();
            k.down = down;
            k.mode = m::KeyboardMode::Legacy.into();
            k.modifiers = modifiers_from_mask(mod_mask);
            k.set_chr(chr);
            s.enqueue(Body::KeyEvent(k));
            if down {
                s.tx = s.tx.saturating_add(1);
            }
        }
        self.out_cv.notify_one();
        true
    }

    pub fn send_key_control(&self, control_key: i32, down: bool, mod_mask: u32) -> bool {
        use protobuf::Enum;
        let Some(ck) = m::ControlKey::from_i32(control_key) else {
            return false;
        };
        {
            let mut s = self.lock();
            if s.stopped || s.phase != CtrlPhase::Streaming || s.read_only || s.kb_perm == 0 {
                return false;
            }
            let mut k = m::KeyEvent::new();
            k.down = down;
            k.mode = m::KeyboardMode::Legacy.into();
            k.modifiers = modifiers_from_mask(mod_mask);
            k.set_control_key(ck);
            s.enqueue(Body::KeyEvent(k));
            if down {
                s.tx = s.tx.saturating_add(1);
            }
        }
        self.out_cv.notify_one();
        true
    }

    pub fn send_text(&self, text: &str) -> bool {
        if text.is_empty() || text.len() > 4096 || text.contains('\0') {
            return false;
        }
        {
            let mut s = self.lock();
            if s.stopped || s.phase != CtrlPhase::Streaming || s.read_only || s.kb_perm == 0 {
                return false;
            }
            let mut k = m::KeyEvent::new();
            k.press = true;
            k.mode = m::KeyboardMode::Legacy.into();
            k.set_seq(text.to_owned());
            s.enqueue(Body::KeyEvent(k));
            s.tx = s.tx.saturating_add(1);
        }
        self.out_cv.notify_one();
        true
    }
}

fn modifiers_from_mask(mod_mask: u32) -> Vec<protobuf::EnumOrUnknown<m::ControlKey>> {
    let mut mods = Vec::new();
    if (mod_mask & 1) != 0 {
        mods.push(m::ControlKey::Shift.into());
    }
    if (mod_mask & 2) != 0 {
        mods.push(m::ControlKey::Control.into());
    }
    if (mod_mask & 4) != 0 {
        mods.push(m::ControlKey::Alt.into());
    }
    if (mod_mask & 8) != 0 {
        mods.push(m::ControlKey::Meta.into());
    }
    mods
}

fn sanitize_label(value: &str) -> String {
    value
        .chars()
        .filter(|c| c.is_alphanumeric() || " ._-@".contains(*c))
        .take(48)
        .collect()
}

fn read_non_kx_rz(s: &CtrlSession, ch: &mut Channel) -> Result<rz::RendezvousMessage, CtrlFailure> {
    let deadline = Instant::now() + Duration::from_secs(6);
    loop {
        if s.is_stopped() {
            return Err(CtrlFailure::None);
        }
        if Instant::now() >= deadline {
            return Err(CtrlFailure::Tcp);
        }
        if let Some(msg) = ch.read::<rz::RendezvousMessage>()? {
            if matches!(
                msg.union,
                Some(rz::rendezvous_message::Union::KeyExchange(_))
            ) {
                continue;
            }
            return Ok(msg);
        }
    }
}

fn connect_tcp_v4(addr: &SocketAddr) -> Result<TcpStream, CtrlFailure> {
    let sock = TcpStream::connect_timeout(addr, CONNECT_TIMEOUT).map_err(|_| CtrlFailure::Tcp)?;
    let _ = sock.set_nodelay(true);
    Ok(sock)
}

fn open_relay_stream(
    s: &CtrlSession,
    hbbs_ep: &str,
    hbbr_ep: &str,
    key_b64: &str,
    server_pk: &[u8; 32],
    peer_id: &str,
) -> Result<(Channel, [u8; 32]), CtrlFailure> {
    let hbbs_addr = transport::resolve_ipv4(hbbs_ep).map_err(|_| CtrlFailure::Config)?;
    let hbbr_addr = transport::resolve_ipv4(hbbr_ep).map_err(|_| CtrlFailure::Config)?;
    if s.is_stopped() {
        return Err(CtrlFailure::None);
    }

    // 1) PunchHoleRequest(force_relay=true) to hbbs over TCP.
    let hbbs_sock = connect_tcp_v4(&hbbs_addr)?;
    let mut hbbs_ch = Channel::new(hbbs_sock, IN_LIMIT)?;
    let mut phr = rz::RendezvousMessage::new();
    phr.set_punch_hole_request(rz::PunchHoleRequest {
        id: peer_id.to_owned(),
        nat_type: rz::NatType::SYMMETRIC.into(),
        licence_key: key_b64.to_owned(),
        conn_type: rz::ConnType::DEFAULT_CONN.into(),
        version: VERSION.into(),
        force_relay: true,
        ..Default::default()
    });
    transport::send(&mut hbbs_ch.socket, None, &phr)?;
    let ph_msg = read_non_kx_rz(s, &mut hbbs_ch)?;
    drop(hbbs_ch);

    // Handle both real hbbs 1.1.16 flows:
    // - Scenario A (org.hmdesk.host style): hbbs returns RelayResponse with signed pk and uuid.
    // - Scenario B (stock Windows RustDesk 1.5.5 style): hbbs returns PunchHoleResponse with signed pk.
    let (peer_sign_pk, uuid) = match ph_msg.union {
        Some(rz::rendezvous_message::Union::RelayResponse(rr)) => {
            if !rr.refuse_reason.is_empty() {
                return Err(CtrlFailure::RelayRefused);
            }
            let (signed_id, sign_pk, _, _) =
                crypto::decode_id_pk(rr.pk(), server_pk).map_err(|_| CtrlFailure::ServerSig)?;
            if signed_id != peer_id {
                return Err(CtrlFailure::ServerSig);
            }
            if !rr.uuid.is_empty() {
                if !transport::valid_relay_uuid(&rr.uuid) {
                    return Err(CtrlFailure::RelayRefused);
                }
                (sign_pk, rr.uuid)
            } else {
                let uuid = request_relay_uuid(s, &hbbs_addr, hbbr_ep, key_b64, peer_id)?;
                (sign_pk, uuid)
            }
        }
        Some(rz::rendezvous_message::Union::PunchHoleResponse(ph)) => {
            if ph.socket_addr.is_empty() {
                if !ph.other_failure.is_empty() {
                    return Err(CtrlFailure::RelayRefused);
                }
                return Err(match ph.failure.enum_value() {
                    Ok(rz::punch_hole_response::Failure::LICENSE_MISMATCH) => {
                        CtrlFailure::ServerKey
                    }
                    Ok(rz::punch_hole_response::Failure::ID_NOT_EXIST)
                    | Ok(rz::punch_hole_response::Failure::OFFLINE) => CtrlFailure::PeerOffline,
                    _ => CtrlFailure::RelayRefused,
                });
            }
            let (signed_id, sign_pk, _, _) =
                crypto::decode_id_pk(&ph.pk, server_pk).map_err(|_| CtrlFailure::ServerSig)?;
            if signed_id != peer_id {
                return Err(CtrlFailure::ServerSig);
            }
            let uuid = request_relay_uuid(s, &hbbs_addr, hbbr_ep, key_b64, peer_id)?;
            (sign_pk, uuid)
        }
        _ => return Err(CtrlFailure::ServerSig),
    };

    if s.is_stopped() {
        return Err(CtrlFailure::None);
    }

    // 2) Always dial the user-configured hbbr (never a peer-reported relay address).
    let hbbr_sock = connect_tcp_v4(&hbbr_addr)?;
    let mut hbbr_ch = Channel::new(hbbr_sock, MAX_FRAME + 64 * 1024)?;
    let mut join = rz::RendezvousMessage::new();
    join.set_request_relay(rz::RequestRelay {
        id: peer_id.to_owned(),
        uuid,
        licence_key: key_b64.to_owned(),
        conn_type: rz::ConnType::DEFAULT_CONN.into(),
        ..Default::default()
    });
    transport::send(&mut hbbr_ch.socket, None, &join)?;
    Ok((hbbr_ch, peer_sign_pk))
}

fn request_relay_uuid(
    s: &CtrlSession,
    hbbs_addr: &SocketAddr,
    hbbr_ep: &str,
    key_b64: &str,
    peer_id: &str,
) -> Result<String, CtrlFailure> {
    let uuid = transport::uuid_v4().map_err(|_| CtrlFailure::Tcp)?;
    let hbbs_sock = connect_tcp_v4(hbbs_addr)?;
    let mut hbbs_ch = Channel::new(hbbs_sock, IN_LIMIT)?;
    let mut rr_req = rz::RendezvousMessage::new();
    rr_req.set_request_relay(rz::RequestRelay {
        id: peer_id.to_owned(),
        uuid: uuid.clone(),
        relay_server: hbbr_ep.to_owned(),
        secure: true,
        licence_key: key_b64.to_owned(),
        conn_type: rz::ConnType::DEFAULT_CONN.into(),
        ..Default::default()
    });
    transport::send(&mut hbbs_ch.socket, None, &rr_req)?;
    let resp = read_non_kx_rz(s, &mut hbbs_ch)?;
    match resp.union {
        Some(rz::rendezvous_message::Union::RelayResponse(rr)) if rr.refuse_reason.is_empty() => {
            Ok(uuid)
        }
        _ => Err(CtrlFailure::RelayRefused),
    }
}

fn kx_handshake(
    s: &CtrlSession,
    ch: &mut Channel,
    expected_peer_id: &str,
    expected_peer_pk: &[u8; 32],
) -> Result<(), CtrlFailure> {
    {
        let mut st = s.lock();
        if st.stopped {
            return Err(CtrlFailure::None);
        }
        st.phase = CtrlPhase::Handshaking;
    }
    let deadline = Instant::now() + HANDSHAKE_TIMEOUT;
    let signed_id_msg = loop {
        if s.is_stopped() {
            return Err(CtrlFailure::None);
        }
        if Instant::now() >= deadline {
            return Err(CtrlFailure::Handshake);
        }
        if let Some(msg) = ch.read::<Message>()? {
            match msg.union {
                Some(Body::SignedId(si)) => break si,
                // Fail closed: reject Hash or any unexpected plaintext message on encrypted modes.
                _ => return Err(CtrlFailure::Handshake),
            }
        }
    };
    let (hs_id, their_x25519_pk, _, advertised_kx) =
        crypto::decode_id_pk(&signed_id_msg.id, expected_peer_pk)
            .map_err(|_| CtrlFailure::PeerSig)?;
    if hs_id != expected_peer_id {
        return Err(CtrlFailure::PeerSig);
    }
    // Require KX v1; refuse downgrade to v0 or plaintext.
    if advertised_kx < crypto::KX_VERSION_LATEST {
        return Err(CtrlFailure::Handshake);
    }
    let (our_x25519_pk, sealed_key, sym_key) =
        crypto::create_symmetric_key_msg(&their_x25519_pk).map_err(|_| CtrlFailure::Handshake)?;
    let sym_key = Zeroizing::new(sym_key);
    let picked_kx = crypto::KX_VERSION_LATEST;
    ch.write(Body::PublicKey(m::PublicKey {
        asymmetric_value: Bytes::copy_from_slice(&our_x25519_pk),
        symmetric_value: Bytes::from(sealed_key),
        kx_version: picked_kx,
        ..Default::default()
    }))?;
    ch.cipher = Some(crypto::StreamCipher::new_split(
        *sym_key,
        true,
        &crypto::KxTranscript {
            initiator_pk: &our_x25519_pk,
            responder_pk: &their_x25519_pk,
            advertised: advertised_kx,
            picked: picked_kx,
        },
    )?);
    let mut st = s.lock();
    st.encrypted = true;
    st.kx_version = picked_kx as i32;
    Ok(())
}

fn apply_peer_display(st: &mut CtrlState, info: &m::PeerInfo) {
    let idx = info.current_display;
    let chosen = if idx >= 0 {
        info.displays.get(idx as usize)
    } else {
        None
    }
    .or_else(|| info.displays.first());
    if let Some(disp) = chosen {
        if (64..=7680).contains(&disp.width) && (64..=4320).contains(&disp.height) {
            let res_changed = st.width != 0
                && st.height != 0
                && (st.width != disp.width || st.height != disp.height);
            st.width = disp.width;
            st.height = disp.height;
            st.origin_x = disp.x;
            st.origin_y = disp.y;
            if res_changed {
                st.reset_queue_state();
            }
        }
    }
    let host = sanitize_label(&info.hostname);
    let user = sanitize_label(&info.username);
    st.peer_label = match (user.is_empty(), host.is_empty()) {
        (false, false) => format!("{user} @ {host}"),
        (false, true) => user,
        (true, false) => host,
        (true, true) => String::new(),
    };
}

fn build_login(s: &CtrlSession, st: &mut CtrlState, h: &m::Hash) -> Body {
    let (h264, vp8, prefer, fps) = match s.decoder_pref {
        2 => (0, 1, m::supported_decoding::PreferCodec::VP8, 15),
        _ => (1, 1, m::supported_decoding::PreferCodec::H264, 60),
    };
    let decoding = m::SupportedDecoding {
        ability_vp8: vp8,
        ability_vp9: 0,
        ability_h264: h264,
        ability_h265: 0,
        ability_av1: 0,
        prefer: prefer.into(),
        ..Default::default()
    };
    let opt = m::OptionMessage {
        supported_decoding: protobuf::MessageField::some(decoding),
        image_quality: m::ImageQuality::Best.into(),
        custom_fps: fps,
        disable_audio: m::option_message::BoolOption::Yes.into(),
        disable_keyboard: if st.read_only {
            m::option_message::BoolOption::Yes
        } else {
            m::option_message::BoolOption::No
        }
        .into(),
        disable_clipboard: if st.encrypted && st.clipboard {
            m::option_message::BoolOption::No
        } else {
            m::option_message::BoolOption::Yes
        }
        .into(),
        show_remote_cursor: if st.read_only {
            m::option_message::BoolOption::Yes
        } else {
            m::option_message::BoolOption::No
        }
        .into(),
        ..Default::default()
    };
    let pwd_hash = Zeroizing::new(crypto::hash_password(&st.password, &h.salt, &h.challenge));
    st.password.zeroize();
    let username = match &s.mode {
        CtrlMode::Lan { address } => address.ip().to_string(),
        CtrlMode::Pinned { peer_id, .. } | CtrlMode::Relay { peer_id, .. } => peer_id.clone(),
    };
    Body::LoginRequest(m::LoginRequest {
        username,
        password: Bytes::copy_from_slice(&pwd_hash),
        my_id: s.client_id.clone(),
        my_name: "KaihongOS".into(),
        my_platform: "Linux".into(),
        version: VERSION.into(),
        option: protobuf::MessageField::some(opt),
        ..Default::default()
    })
}

fn receive_clipboard(st: &mut CtrlState, clip: m::Clipboard) {
    if !st.encrypted
        || !st.clipboard
        || st.clip_perm == 0
        || clip.format.enum_value() != Ok(m::ClipboardFormat::Text)
    {
        return;
    }
    st.incoming = transport::decode_clipboard_text(&clip);
    st.text_skipped = st.incoming.is_none();
}

fn handle_message(
    s: &CtrlSession,
    msg: Message,
    start: Instant,
    encrypted_mode: bool,
    login_sent: &mut bool,
) -> Result<bool, CtrlFailure> {
    let mut notify_out = false;
    let mut notify_video = false;
    match msg.union {
        Some(Body::SignedId(_)) => {
            if encrypted_mode {
                return Err(CtrlFailure::Handshake);
            }
            // Compatible unencrypted direct mode (e.g. stock Windows RustDesk 1.5.5).
            s.lock().enqueue(Body::PublicKey(m::PublicKey::new()));
            notify_out = true;
        }
        Some(Body::Hash(h)) => {
            let mut st = s.lock();
            let body = build_login(s, &mut st, &h);
            st.enqueue(body);
            drop(st);
            *login_sent = true;
            notify_out = true;
        }
        Some(Body::LoginResponse(lr)) => {
            if lr.has_error() {
                let err = lr.error();
                if err == "No Password Access" {
                    s.lock().phase = CtrlPhase::WaitingApproval;
                } else if err == "Wrong Password" || err == "Empty Password" {
                    return Err(CtrlFailure::Password);
                } else if err == "No compatible video codec" {
                    return Err(CtrlFailure::Codec);
                } else if !err.is_empty() {
                    return Err(CtrlFailure::Login);
                }
            } else if lr.has_peer_info() {
                let mut st = s.lock();
                apply_peer_display(&mut st, lr.peer_info());
                st.phase = CtrlPhase::Streaming;
                let mut misc = m::Misc::new();
                misc.set_refresh_video(true);
                st.enqueue(Body::Misc(misc));
                notify_out = true;
            }
        }
        Some(Body::PeerInfo(info)) => {
            let mut st = s.lock();
            apply_peer_display(&mut st, &info);
        }
        Some(Body::VideoFrame(vf)) => {
            let mut st = s.lock();
            if st.phase == CtrlPhase::Streaming {
                if vf.has_h264s() {
                    if st.codec != CtrlCodec::Undecided && st.codec != CtrlCodec::H264 {
                        st.reset_queue_state();
                    }
                    st.codec = CtrlCodec::H264;
                    for f in &vf.h264s().frames {
                        notify_out |= st.push_video(f.data.to_vec(), CtrlCodec::H264, f.key);
                        notify_video = true;
                    }
                } else if vf.has_vp8s() {
                    if st.codec != CtrlCodec::Undecided && st.codec != CtrlCodec::Vp8 {
                        st.reset_queue_state();
                    }
                    st.codec = CtrlCodec::Vp8;
                    for f in &vf.vp8s().frames {
                        notify_out |= st.push_video(f.data.to_vec(), CtrlCodec::Vp8, f.key);
                        notify_video = true;
                    }
                }
            }
        }
        Some(Body::TestDelay(t)) => {
            if t.from_client {
                let now_ms = start.elapsed().as_millis() as i64;
                let rtt = now_ms.saturating_sub(t.time).clamp(0, 60_000) as i32;
                s.lock().rtt_ms = rtt;
            } else {
                let mut st = s.lock();
                if !s.unattended && *login_sent && st.phase == CtrlPhase::Authenticating {
                    st.phase = CtrlPhase::WaitingApproval;
                }
                st.enqueue(Body::TestDelay(t));
                notify_out = true;
            }
        }
        Some(Body::Misc(misc)) => {
            if misc.has_close_reason() {
                return Ok(false);
            } else if misc.has_permission_info() {
                let pi = misc.permission_info();
                let mut st = s.lock();
                match pi.permission.enum_value() {
                    Ok(Permission::Keyboard) => {
                        st.kb_perm = i32::from(pi.enabled);
                    }
                    Ok(Permission::Clipboard) => {
                        st.clip_perm = i32::from(pi.enabled && st.encrypted);
                        if st.clip_perm == 0 {
                            st.clear_clipboard_text();
                        }
                    }
                    _ => {}
                }
            } else if misc.has_switch_display() {
                let disp = misc.switch_display();
                if (64..=7680).contains(&disp.width) && (64..=4320).contains(&disp.height) {
                    let mut st = s.lock();
                    let res_changed = st.width != 0
                        && st.height != 0
                        && (st.width != disp.width || st.height != disp.height);
                    st.width = disp.width;
                    st.height = disp.height;
                    st.origin_x = disp.x;
                    st.origin_y = disp.y;
                    if res_changed {
                        st.reset_queue_state();
                    }
                }
            }
        }
        Some(Body::Clipboard(clip)) => {
            let mut st = s.lock();
            if st.phase == CtrlPhase::Streaming {
                receive_clipboard(&mut st, clip);
            }
        }
        Some(Body::MultiClipboards(multi)) => {
            let mut st = s.lock();
            if st.phase == CtrlPhase::Streaming {
                if let Some(clip) = multi
                    .clipboards
                    .into_iter()
                    .find(|c| c.format.enum_value() == Ok(m::ClipboardFormat::Text))
                {
                    receive_clipboard(&mut st, clip);
                }
            }
        }
        _ => {}
    }
    if notify_out {
        s.out_cv.notify_one();
    }
    if notify_video {
        s.video_cv.notify_one();
    }
    Ok(true)
}

fn run_session(s: &CtrlSession, ch: Channel) -> Result<(), CtrlFailure> {
    {
        let mut st = s.lock();
        if st.stopped {
            return Err(CtrlFailure::None);
        }
        st.socket = Some(ch.socket.try_clone()?);
        st.phase = CtrlPhase::Authenticating;
    }
    let (mut reader, mut writer) = ch.into_split()?;
    let start = Instant::now();
    let encrypted_mode = s.mode.encrypted();
    let tx_done = AtomicBool::new(false);
    let tx_err: Mutex<Option<CtrlFailure>> = Mutex::new(None);

    let read_res = thread::scope(|scope| {
        let tx_done_ref = &tx_done;
        let tx_err_ref = &tx_err;
        let _tx_handle = thread::Builder::new()
            .name("hm-ctrl-tx".into())
            .spawn_scoped(scope, move || {
                let mut last_ping = start;
                loop {
                    let now = Instant::now();
                    let mut batch = Vec::new();
                    let mut wait_dur = Duration::from_millis(50);
                    let mut stop_now = false;
                    let mut send_close = false;
                    {
                        let mut st = s.lock();
                        if st.stopped || tx_done_ref.load(Ordering::Acquire) {
                            stop_now = true;
                            send_close = st.close_requested;
                        } else {
                            let _ = st.poll_refresh_retry_at(now);
                            while batch.len() < 32 {
                                if st.outgoing.front().is_some_and(|(at, _)| *at <= now) {
                                    if let Some((_, body)) = st.outgoing.pop_front() {
                                        if matches!(&body, Body::Misc(m) if m.has_refresh_video()) {
                                            st.last_refresh_sent_at = Some(now);
                                        }
                                        batch.push(body);
                                    }
                                } else {
                                    break;
                                }
                            }
                            if batch.is_empty() && last_ping.elapsed() < KEEPALIVE_INTERVAL {
                                let next_ping = KEEPALIVE_INTERVAL.saturating_sub(last_ping.elapsed());
                                wait_dur = wait_dur.min(next_ping);
                                if let Some((at, _)) = st.outgoing.front() {
                                    wait_dur = wait_dur.min(at.saturating_duration_since(now));
                                }
                                if st.queue_cfg.enabled && st.refresh_pending && !st.refresh_retried {
                                    if let Some(due) = st.refresh_retry_due_at {
                                        wait_dur = wait_dur.min(due.saturating_duration_since(now));
                                    }
                                }
                                let (_st, _) = s.out_cv.wait_timeout(st, wait_dur).unwrap();
                                continue;
                            }
                        }
                    }
                    if stop_now {
                        if send_close {
                            let mut misc = m::Misc::new();
                            misc.set_close_reason("controller closed".into());
                            let _ = writer.write(Body::Misc(misc));
                            let _ = writer.socket.shutdown(Shutdown::Write);
                        }
                        break;
                    }
                    if !batch.is_empty() {
                        let refresh_count = batch
                            .iter()
                            .filter(|b| matches!(b, Body::Misc(m) if m.has_refresh_video()))
                            .count() as u64;
                        if let Err(e) = writer.write_batch(batch) {
                            *tx_err_ref.lock().unwrap() = Some(e.into());
                            tx_done_ref.store(true, Ordering::Release);
                            let _ = writer.socket.shutdown(Shutdown::Both);
                            break;
                        }
                        if refresh_count > 0 {
                            let mut st = s.lock();
                            st.perf.refresh_written =
                                st.perf.refresh_written.saturating_add(refresh_count);
                        }
                        continue;
                    }
                    if last_ping.elapsed() >= KEEPALIVE_INTERVAL {
                        if let Err(e) = writer.write(Body::TestDelay(m::TestDelay {
                            time: start.elapsed().as_millis() as i64,
                            from_client: true,
                            ..Default::default()
                        })) {
                            *tx_err_ref.lock().unwrap() = Some(e.into());
                            tx_done_ref.store(true, Ordering::Release);
                            let _ = writer.socket.shutdown(Shutdown::Both);
                            break;
                        }
                        last_ping = Instant::now();
                    }
                }
            })
            .map_err(|_| CtrlFailure::Tcp)?;

        let mut last_read = start;
        let mut login_sent = false;
        let res = (|| -> Result<(), CtrlFailure> {
            loop {
                if s.is_stopped() {
                    break;
                }
                if let Some(err) = tx_err_ref.lock().unwrap().take() {
                    return Err(err);
                }
                if last_read.elapsed() > NO_REPLY_TIMEOUT {
                    return Err(CtrlFailure::NoReply);
                }
                let first = match reader.read::<Message>() {
                    Ok(Some(msg)) => msg,
                    Ok(None) => continue,
                    Err(_) if s.is_stopped() => break,
                    Err(e) => return Err(e.into()),
                };
                last_read = Instant::now();
                if !handle_message(s, first, start, encrypted_mode, &mut login_sent)? {
                    break;
                }
                while let Some(more) = match reader.try_read_buffered::<Message>() {
                    Ok(m) => m,
                    Err(_) if s.is_stopped() => return Ok(()),
                    Err(e) => return Err(e.into()),
                } {
                    if !handle_message(s, more, start, encrypted_mode, &mut login_sent)? {
                        return Ok(());
                    }
                    if s.is_stopped() {
                        return Ok(());
                    }
                }
            }
            Ok(())
        })();

        tx_done_ref.store(true, Ordering::Release);
        s.out_cv.notify_all();
        res
    });

    read_res
}

fn run_controller(s: &CtrlSession) -> Result<(), CtrlFailure> {
    let ch = match &s.mode {
        CtrlMode::Lan { address } => {
            let sock = connect_tcp_v4(&SocketAddr::V4(*address))?;
            Channel::new(sock, MAX_FRAME + 64 * 1024)?
        }
        CtrlMode::Pinned {
            address,
            peer_id,
            peer_pk,
        } => {
            let sock = connect_tcp_v4(&SocketAddr::V4(*address))?;
            let mut ch = Channel::new(sock, MAX_FRAME + 64 * 1024)?;
            kx_handshake(s, &mut ch, peer_id, peer_pk)?;
            ch
        }
        CtrlMode::Relay {
            hbbs,
            hbbr,
            server_key,
            server_pk,
            peer_id,
        } => {
            let (mut ch, peer_sign_pk) =
                open_relay_stream(s, hbbs, hbbr, server_key, server_pk, peer_id)?;
            kx_handshake(s, &mut ch, peer_id, &peer_sign_pk)?;
            ch
        }
    };
    run_session(s, ch)
}
