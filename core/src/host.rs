// SPDX-License-Identifier: AGPL-3.0-only
pub use crate::transport::{MAX_FRAME, MAX_TEXT};
use crate::{crypto, input::Input, network::Mode, perf::PerfHist, unattended::Lease};
use bytes::Bytes;
use ed25519_dalek::SigningKey;
use std::{
    collections::VecDeque,
    fs::{File, OpenOptions},
    io::{self, Read, Write},
    net::{Shutdown, TcpStream},
    path::Path,
    sync::{Condvar, Mutex, MutexGuard},
    time::{Duration, Instant},
};
use zeroize::{Zeroize, Zeroizing};

pub const INVITE: Duration = Duration::from_secs(300);
pub const APPROVAL: Duration = Duration::from_secs(60);
pub const CAPTURE: Duration = Duration::from_secs(60);
pub const SHARING: Duration = Duration::from_secs(1800);
const MAX_QUEUE: usize = 2;

// Values are part of the native ABI. Terminal phases never transition back to listening.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum Phase {
    Registering = 1,
    Waiting = 2,
    Authenticating = 3,
    Pending = 4,
    Capturing = 5,
    Sharing = 6,
    Ended = 7,
    Failed = 8,
    Setup = 9,
    Arming = 10,
    Ready = 11,
    Reconnecting = 12,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum Failure {
    None = 0,
    Config = 1,
    Busy = 2,
    Bind = 3,
    Identity = 4,
    Network = 5,
    Registration = 6,
    IdConflict = 7,
    Relay = 8,
    Handshake = 9,
    Password = 10,
    DesktopOnly = 11,
    Codec = 12,
    Expired = 13,
    NoReply = 14,
    Capture = 15,
    Disconnected = 16,
    Display = 17,
    NoVideo = 18,
    ServerKey = 19,
    PrivateScene = 20,
    AccessConfig = 21,
    AccessLocked = 22,
    LeaseExpired = 23,
    RetryLimit = 24,
    ScreenLocked = 25,
}

impl From<io::Error> for Failure {
    fn from(error: io::Error) -> Self {
        match error.kind() {
            io::ErrorKind::UnexpectedEof
            | io::ErrorKind::ConnectionReset
            | io::ErrorKind::BrokenPipe => Self::Disconnected,
            _ => Self::Network,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum Codec {
    Undecided = 0,
    Vp8 = 8,
    H264 = 264,
}

pub struct Identity {
    pub id: String,
    pub pk: [u8; 32],
    pub seed: Zeroizing<[u8; 32]>,
    pub uuid: [u8; 16],
}

impl Identity {
    pub fn from_record(record: &[u8; 52]) -> Self {
        let seed = Zeroizing::new(<[u8; 32]>::try_from(&record[..32]).unwrap());
        let pk = SigningKey::from_bytes(&seed).verifying_key().to_bytes();
        let uuid = record[32..48].try_into().unwrap();
        let id = 100_000_000 + u32::from_le_bytes(record[48..].try_into().unwrap()) % 900_000_000;
        Self {
            id: id.to_string(),
            pk,
            seed,
            uuid,
        }
    }

    // The path is supplied only by the local UIAbilityContext, never by a network message.
    // A damaged record must not silently replace an identity that was already registered.
    pub fn load(files_dir: &Path) -> io::Result<Self> {
        let path = files_dir.join("host-v1.identity");
        let mut data = Zeroizing::new([0u8; 52]);
        match File::open(&path) {
            Ok(mut file) => {
                if file.metadata()?.len() != data.len() as u64 {
                    return Err(io::ErrorKind::InvalidData.into());
                }
                file.read_exact(data.as_mut())?;
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => {
                *data = crypto::random_bytes()?;
                let mut options = OpenOptions::new();
                options.write(true).create_new(true);
                #[cfg(unix)]
                {
                    use std::os::unix::fs::OpenOptionsExt;
                    options.mode(0o600);
                }
                let mut file = options.open(path)?;
                file.write_all(data.as_ref())?;
                file.sync_all()?;
            }
            Err(e) => return Err(e),
        }
        Ok(Self::from_record(&data))
    }
}

pub struct Frame {
    pub data: Bytes,
    pub key: bool,
    pub pts: i64,
    pub enqueued_at: Instant,
    pub capture_gen: u64,
    pub epoch: u32,
}

#[derive(Default)]
pub struct HostPerf {
    pub epoch: u32,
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

// Wire policy can only remove a local choice. Removing a peer restriction
// never restores an earlier input/clipboard grant.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum Restriction {
    #[default]
    None = 0,
    Server = 1,
    Peer = 2,
}

pub struct State {
    pub phase: Phase,
    pub error: Failure,
    pub since: Instant,
    invite_issued: Instant,
    pub password: Zeroizing<String>,
    pub lease: Option<Lease>,
    pub retry_delay: Duration,
    pub peer: String,
    pub peer_id: String,
    pub codec: Codec,
    pub encrypted: bool,
    pub os_capture: bool,
    pub frames: VecDeque<Frame>,
    pub key_needed: bool,
    pub sent: u32,
    pub bytes: u64,
    pub dropped: u32,
    pub input: Input,
    pub input_limit: Restriction,
    pub clip_limit: Restriction,
    pub clipboard: bool,
    pub incoming: Option<Zeroizing<String>>,
    pub outgoing: Option<Zeroizing<String>>,
    pub text_skipped: bool,
    pub show_remote_cursor: bool,
    pub pongs: VecDeque<crate::wire::message::TestDelay>,
    pub socket: Option<TcpStream>,
    pub capture_gen: u64,
    pub perf: HostPerf,
}

impl State {
    pub fn advance_epoch(&mut self) -> u32 {
        self.perf.epoch = self.perf.epoch.wrapping_add(1).max(1);
        self.perf.epoch
    }

    pub fn terminal(&self) -> bool {
        matches!(self.phase, Phase::Ended | Phase::Failed)
    }

    pub fn transition(&mut self, next: Phase) {
        self.phase = next;
        self.since = Instant::now();
        if next == Phase::Waiting {
            self.invite_issued = self.since;
        }
    }

    pub fn remaining(&self) -> Duration {
        if let Some(lease) = self.lease.as_ref() {
            if self.terminal() {
                return Duration::ZERO;
            }
            let limit = match self.phase {
                Phase::Setup => INVITE,
                Phase::Arming => CAPTURE,
                Phase::Ready => Duration::from_secs(120),
                Phase::Registering => Duration::from_secs(20),
                Phase::Authenticating => APPROVAL,
                Phase::Capturing => Duration::from_secs(8),
                Phase::Waiting | Phase::Sharing | Phase::Reconnecting => return lease.remaining(),
                _ => return Duration::ZERO,
            };
            let stage_left = limit.saturating_sub(self.since.elapsed());
            return if lease.started() {
                stage_left.min(lease.remaining())
            } else {
                stage_left
            };
        }
        let lifetime = match self.phase {
            Phase::Registering => Duration::from_secs(20),
            Phase::Waiting => INVITE,
            Phase::Authenticating | Phase::Pending => APPROVAL,
            Phase::Capturing => CAPTURE,
            Phase::Sharing => SHARING,
            _ => Duration::ZERO,
        };
        let remaining = lifetime.saturating_sub(self.since.elapsed());
        if self.phase == Phase::Authenticating {
            // Opening a connection must never extend the invitation's lifetime.
            remaining.min(INVITE.saturating_sub(self.invite_issued.elapsed()))
        } else {
            remaining
        }
    }

    pub fn set_input(&mut self, enabled: bool) -> bool {
        let ok = self.phase == Phase::Sharing
            && self
                .lease
                .as_ref()
                .is_none_or(|a| {
                    a.input_allowed
                        && (!a.require_encrypted || self.encrypted)
                        && self.lease_active()
                })
            && self.input_limit == Restriction::None
            && self.os_capture
            && self.sent > 0
            && !self.remaining().is_zero();
        self.input.set_enabled(enabled && ok);
        !enabled || ok
    }

    pub fn authorize_clipboard(&mut self, enabled: bool) -> bool {
        let live = self.can_exchange_clipboard();
        if let Some(lease) = self.lease.as_mut() {
            let preparing = self.phase == Phase::Ready && !lease.started() && self.os_capture;
            lease.clipboard_allowed = enabled && (preparing || live);
            if preparing {
                return !enabled || lease.clipboard_allowed;
            }
        }
        self.set_clipboard(enabled)
    }

    fn can_exchange_clipboard(&self) -> bool {
        // The first frame can only be sent after authentication and the mode's
        // transport checks. A trusted LAN session may be unencrypted.
        self.phase == Phase::Sharing
            && self.sent > 0
            && self.os_capture
            && self.lease.as_ref().is_none_or(|a| !a.require_encrypted || self.encrypted)
            && self.clip_limit == Restriction::None
            && !self.remaining().is_zero()
    }

    pub fn set_clipboard(&mut self, enabled: bool) -> bool {
        self.clipboard = enabled
            && self.can_exchange_clipboard()
            && self.lease.as_ref().is_none_or(|a| a.clipboard_allowed && a.started());
        if !self.clipboard {
            self.incoming = None;
            self.outgoing = None;
            self.text_skipped = false;
        }
        !enabled || self.clipboard
    }

    pub fn request_key(&mut self) {
        self.key_needed = true;
        self.dropped += self.frames.len() as u32;
        self.frames.clear();
    }

    pub fn release_peer(&mut self) {
        self.peer.clear();
        self.peer_id.clear();
        self.encrypted = false;
        self.show_remote_cursor = false;
        self.pongs.clear();
        self.set_input(false);
        self.set_clipboard(false);
        self.frames.clear();
        if let Some(socket) = self.socket.take() {
            let _ = socket.shutdown(Shutdown::Both);
        }
    }
}

pub struct Host {
    pub state: Mutex<State>,
    pub tx_cv: Condvar,
    pub input_cv: Condvar,
    pub mode: Mode,
    pub identity: Identity,
    pub width: i32,
    pub height: i32,
    pub force_vp8: bool,
}

impl Host {
    pub(crate) fn generate_code() -> Result<Zeroizing<String>, Failure> {
        let mut code = Zeroizing::new(String::with_capacity(crate::CODE_LEN));
        while code.len() < crate::CODE_LEN {
            let bytes = crypto::random_bytes::<{ crate::CODE_LEN }>().map_err(|_| Failure::Identity)?;
            let random = Zeroizing::new(bytes);
            let remaining = crate::CODE_LEN - code.len();
            // Only the first 250 byte values split evenly among ten digits.
            code.extend(
                random
                    .iter()
                    .copied()
                    .filter(|&byte| byte < 250)
                    .take(remaining)
                    .map(|byte| char::from(b'0' + byte % 10)),
            );
        }
        Ok(code)
    }

    pub fn rotate(&self) -> bool {
        let mut state = self.lock();
        if state.phase != Phase::Waiting || state.lease.is_some() || state.remaining().is_zero() {
            return false;
        }
        while let Ok(password) = Self::generate_code() {
            if password != state.password {
                state.password = password;
                state.transition(Phase::Waiting);
                return true;
            }
        }
        false
    }

    pub fn new(
        mode: Mode,
        identity: Identity,
        width: i32,
        height: i32,
        force_vp8: bool,
    ) -> Result<Self, Failure> {
        if !(64..=4096).contains(&width) || !(64..=4096).contains(&height) {
            return Err(Failure::Display);
        }
        let password = Self::generate_code()?;
        Ok(Self {
            mode,
            identity,
            width,
            height,
            force_vp8,
            state: Mutex::new(State {
                phase: Phase::Registering,
                error: Failure::None,
                since: Instant::now(),
                invite_issued: Instant::now(),
                password,
                lease: None,
                retry_delay: Duration::ZERO,
                peer: String::new(),
                peer_id: String::new(),
                codec: Codec::Undecided,
                encrypted: false,
                os_capture: false,
                frames: VecDeque::with_capacity(MAX_QUEUE),
                key_needed: true,
                sent: 0,
                bytes: 0,
                dropped: 0,
                input: Input::default(),
                input_limit: Restriction::None,
                clip_limit: Restriction::None,
                clipboard: false,
                incoming: None,
                outgoing: None,
                text_skipped: false,
                show_remote_cursor: false,
                pongs: VecDeque::new(),
                socket: None,
                capture_gen: 0,
                perf: HostPerf {
                    epoch: 1,
                    ..HostPerf::default()
                },
            }),
            tx_cv: Condvar::new(),
            input_cv: Condvar::new(),
        })
    }

    pub fn show_cursor(&self) -> bool {
        let s = self.lock();
        // This is the captured cursor. An explicit request may show the remote
        // position in addition to the controller's responsive local pointer.
        !s.input.enabled || s.show_remote_cursor
    }

    pub fn wait_input(&self, timeout: Duration) -> bool {
        let s = self.lock();
        let enabled = s.input.enabled;
        // Check under the queue lock so an arrival between poll and wait is never lost.
        let (s, _) = self
            .input_cv
            .wait_timeout_while(s, timeout, |s| {
                !s.terminal() && s.input.enabled == enabled && s.input.is_empty()
            })
            .unwrap();
        !s.terminal()
    }

    pub fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap()
    }

    pub fn check(&self) -> Result<(), Failure> {
        let s = self.lock();
        if s.terminal() {
            return Err(Failure::None);
        }
        if s.lease
            .as_ref()
            .is_some_and(|a| a.started() && a.remaining().is_zero())
        {
            return Err(Failure::LeaseExpired);
        }
        if s.remaining().is_zero() {
            return Err(Failure::Expired);
        }
        Ok(())
    }

    pub fn require_encrypted(&self, s: &State) -> bool {
        self.mode.encrypted() || s.lease.as_ref().is_some_and(|a| a.require_encrypted)
    }

    pub fn set_capture_gen(&self, capture_gen: u64) {
        let mut s = self.lock();
        s.capture_gen = capture_gen;
        s.request_key();
        if capture_gen != 0 {
            s.advance_epoch();
        }
    }

    pub fn approve(&self) -> bool {
        let mut s = self.lock();
        if s.phase != Phase::Pending || s.lease.is_some() || s.remaining().is_zero() {
            return false;
        }
        s.advance_epoch();
        s.transition(Phase::Capturing);
        true
    }

    pub fn capture_started(&self) {
        let mut s = self.lock();
        if matches!(s.phase, Phase::Capturing | Phase::Arming) && !s.remaining().is_zero() {
            s.os_capture = true;
        }
    }

    fn submit_locked(
        &self,
        s: &mut State,
        codec: Codec,
        data: &[u8],
        pts: i64,
        key: bool,
        capture_gen: u64,
        epoch: u32,
    ) -> bool {
        if s.phase == Phase::Arming && s.lease.is_some() {
            // Never queue the probe or any pixels from before authentication.
            let gen_ok = s.capture_gen == 0 || capture_gen == s.capture_gen;
            if s.os_capture
                && gen_ok
                && !s.remaining().is_zero()
                && codec == s.codec
                && key
                && !data.is_empty()
                && data.len() <= MAX_FRAME
            {
                s.key_needed = false;
                s.transition(Phase::Ready);
            } else if !s.os_capture || !gen_ok {
                s.perf.tx_rejected = s.perf.tx_rejected.saturating_add(1);
            }
            return false;
        }
        let req_enc = self.require_encrypted(s);
        let enc_ok = !req_enc || s.encrypted;
        let phase_ok = matches!(s.phase, Phase::Capturing | Phase::Sharing);
        let lease_ok = s.lease.is_none() || (s.lease_active() && !s.peer_id.is_empty());
        let gen_ok = s.capture_gen == 0 || (capture_gen != 0 && capture_gen == s.capture_gen);
        let epoch_ok = epoch != 0 && epoch == s.perf.epoch;
        if !s.os_capture
            || !phase_ok
            || !lease_ok
            || !enc_ok
            || s.remaining().is_zero()
            || !gen_ok
            || !epoch_ok
        {
            s.perf.tx_rejected = s.perf.tx_rejected.saturating_add(1);
            s.perf.unauthorized_tx = s.perf.unauthorized_tx.saturating_add(1);
            return false;
        }
        if codec != s.codec || data.is_empty() || data.len() > MAX_FRAME {
            if data.is_empty() || data.len() > MAX_FRAME {
                s.request_key();
                s.dropped += 1;
            }
            s.perf.tx_rejected = s.perf.tx_rejected.saturating_add(1);
            return false;
        }
        if s.frames.len() >= MAX_QUEUE {
            s.request_key();
        }
        if !key && s.key_needed {
            s.dropped += 1;
            s.perf.tx_rejected = s.perf.tx_rejected.saturating_add(1);
            return false;
        }
        s.frames.push_back(Frame {
            data: Bytes::copy_from_slice(data),
            key,
            pts,
            enqueued_at: Instant::now(),
            capture_gen,
            epoch,
        });
        s.perf.tx_admitted = s.perf.tx_admitted.saturating_add(1);
        s.key_needed = false;
        if s.phase == Phase::Capturing {
            s.transition(Phase::Sharing);
        }
        true
    }

    // Never block a codec callback on network I/O. A broken prediction chain must
    // resume on an IDR, not on the next P frame. First key frame commits the stream.
    pub fn submit_tagged(
        &self,
        codec: Codec,
        data: &[u8],
        pts: i64,
        key: bool,
        capture_gen: u64,
        epoch: u32,
    ) -> bool {
        let accepted = {
            let mut s = self.lock();
            self.submit_locked(&mut s, codec, data, pts, key, capture_gen, epoch)
        };
        if accepted {
            self.tx_cv.notify_one();
        }
        accepted
    }

    pub fn submit(&self, codec: Codec, data: &[u8], pts: i64, key: bool) -> bool {
        let accepted = {
            let mut s = self.lock();
            let capture_gen = s.capture_gen;
            let epoch = s.perf.epoch;
            self.submit_locked(&mut s, codec, data, pts, key, capture_gen, epoch)
        };
        if accepted {
            self.tx_cv.notify_one();
        }
        accepted
    }

    pub fn finish(&self, cause: Failure) {
        {
            let mut s = self.lock();
            if s.terminal() {
                return;
            }
            s.advance_epoch();
            s.transition(if cause == Failure::None {
                Phase::Ended
            } else {
                Phase::Failed
            });
            s.error = cause;
            s.password.zeroize();
            s.os_capture = false;
            s.release_peer();
            if let Some(lease) = s.lease.as_mut() {
                lease.clear();
            }
        }
        self.tx_cv.notify_all();
        self.input_cv.notify_all();
    }
}
