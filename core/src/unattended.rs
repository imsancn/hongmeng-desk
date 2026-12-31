// SPDX-License-Identifier: AGPL-3.0-only
//! A local, non-persistent authorization for one named peer on encrypted transport.
//! Setup -> Arming -> Ready is entirely local. Only Activate starts the network.
use crate::{
    crypto,
    host::{Codec, Failure, Host, Phase, Restriction, State},
};
use std::time::{Duration, Instant, SystemTime};
use zeroize::Zeroizing;

#[cfg(test)]
mod tests;

use crate::CODE_LEN;
const MAX_MINUTES: i32 = 7 * 24 * 60;
const PERMANENT_MINUTES: i32 = -1;
pub const MAX_DENIED: u32 = 5;
const MAX_RETRIES: u32 = 8;

pub struct Lease {
    pub target: String,
    pub salt: String,
    pub require_encrypted: bool,
    verifier: Option<Zeroizing<[u8; 32]>>,
    duration: Duration,
    start: Option<(Instant, SystemTime)>,
    pub input_allowed: bool,
    pub clipboard_allowed: bool,
    pub sessions: u32,
    pub denied: u32,
    pub last_issue: Failure,
    retries: u32,
}

impl Lease {
    fn new(target: &str, minutes: i32, require_encrypted: bool) -> Result<Self, Failure> {
        if !crate::transport::valid_peer_id(target) {
            return Err(Failure::AccessConfig);
        }
        let duration = match minutes {
            1..=MAX_MINUTES => Duration::from_secs(minutes as u64 * 60),
            PERMANENT_MINUTES => Duration::MAX,
            _ => return Err(Failure::AccessConfig),
        };
        Ok(Self {
            target: target.to_owned(),
            salt: format!("{:032x}", u128::from_le_bytes(crypto::random_bytes()?)),
            require_encrypted,
            verifier: None,
            duration,
            start: None,
            input_allowed: false,
            clipboard_allowed: true,
            sessions: 0,
            denied: 0,
            last_issue: Failure::None,
            retries: 0,
        })
    }

    pub fn started(&self) -> bool {
        self.start.is_some()
    }

    /// Use the shorter clock budget. Suspend or changing the clock must not
    /// extend a grant or resurrect one after revocation.
    pub fn remaining(&self) -> Duration {
        let Some((mono, wall)) = self.start else {
            return Duration::ZERO;
        };
        if self.duration == Duration::MAX {
            return Duration::MAX;
        }
        let elapsed = mono.elapsed().max(wall.elapsed().unwrap_or(self.duration));
        self.duration.saturating_sub(elapsed)
    }

    pub fn clear(&mut self) {
        self.verifier = None;
        self.target.clear();
        self.input_allowed = false;
        self.clipboard_allowed = false;
        self.start = None;
    }

    fn verify(&self, id: &str, challenge: &str, response: &[u8]) -> bool {
        // ID is only a selector, never a credential. Verify the same challenge
        // even if the ID doesn't match. Give the peer only a generic error.
        self.verifier
            .as_ref()
            .is_some_and(|v| crypto::verify_challenge(v, challenge, response) && self.target == id)
    }

    fn retry_delay(&mut self, reason: Failure, shared: bool) -> Result<Duration, Failure> {
        if self.remaining().is_zero() {
            return Err(Failure::LeaseExpired);
        }
        if self.denied >= MAX_DENIED {
            return Err(Failure::AccessLocked);
        }
        if !matches!(
            reason,
            Failure::None
                | Failure::Disconnected
                | Failure::NoReply
                | Failure::Network
                | Failure::Registration
                | Failure::Relay
                | Failure::Handshake
                | Failure::Password
                | Failure::DesktopOnly
                | Failure::Codec
                | Failure::Expired
        ) {
            return Err(reason);
        }
        self.last_issue = if reason == Failure::None && !shared {
            Failure::Disconnected
        } else {
            reason
        };
        if shared {
            self.retries = 0;
            return Ok(Duration::from_secs(1));
        }
        self.retries += 1;
        if self.retries >= MAX_RETRIES {
            return Err(Failure::RetryLimit);
        }
        Ok(Duration::from_secs(1 << self.retries.min(5)))
    }
}

impl State {
    pub fn lease_active(&self) -> bool {
        self.lease
            .as_ref()
            .is_some_and(|a| !a.remaining().is_zero())
            && !self.terminal()
    }

    pub fn revoke_input(&mut self) {
        self.set_input(false);
        if let Some(a) = self.lease.as_mut() {
            a.input_allowed = false;
        }
    }

    pub fn verify_login(
        &mut self,
        id: &str,
        salt: &str,
        challenge: &str,
        response: &[u8],
        require_encrypted: bool,
    ) -> Result<bool, Failure> {
        if self.phase != Phase::Authenticating || self.remaining().is_zero() {
            return Err(Failure::Expired);
        }
        let Some(a) = self.lease.as_mut() else {
            return Ok(crypto::verify_password(
                &self.password,
                salt,
                challenge,
                response,
            ));
        };
        if ((require_encrypted || a.require_encrypted) && !self.encrypted)
            || !self.os_capture
            || !a.started()
            || a.salt != salt
        {
            return Err(Failure::Handshake);
        }
        if a.denied >= MAX_DENIED {
            return Err(Failure::AccessLocked);
        }
        if a.verify(id, challenge, response) {
            return Ok(true);
        }
        a.denied += 1;
        a.last_issue = Failure::Password;
        if a.denied == MAX_DENIED {
            return Err(Failure::AccessLocked);
        }
        Ok(false)
    }

    /// Called only after the previous socket has been dropped and the network
    /// worker is done with its per-connection cipher. Keep only local grants.
    pub fn return_to_standby(&mut self, reason: Failure) -> Result<Duration, Failure> {
        if self.terminal() {
            return Err(Failure::None);
        }
        if !self.os_capture {
            return Err(Failure::Capture);
        }
        let shared = self.phase == Phase::Sharing && self.sent > 0;
        let lease = self.lease.as_mut().ok_or(Failure::AccessConfig)?;
        let delay = lease.retry_delay(reason, shared)?;
        self.release_peer();
        self.input_limit = Restriction::None;
        self.clip_limit = Restriction::None;
        self.input.overflow = false;
        self.sent = 0;
        self.bytes = 0;
        self.dropped = 0;
        self.key_needed = false;
        self.retry_delay = delay;
        self.advance_epoch();
        self.transition(Phase::Reconnecting);
        Ok(delay)
    }
}

impl Host {
    pub fn prepare_unattended(&self, target: &str, minutes: i32) -> Result<(), Failure> {
        if target == self.identity.id {
            return Err(Failure::AccessConfig);
        }
        let lease = Lease::new(target, minutes, self.mode.encrypted())?;
        let mut s = self.lock();
        if s.phase != Phase::Registering || s.lease.is_some() {
            return Err(Failure::Busy);
        }
        s.password = Self::generate_code()?;
        s.lease = Some(lease);
        // A Surface is bound to one encoder when recording is authorized.
        s.codec = if self.force_vp8 {
            Codec::Vp8
        } else {
            Codec::H264
        };
        s.transition(Phase::Setup);
        Ok(())
    }

    /// Erase the setup text before asking the OS to start screen capture.
    pub fn arm(&self) -> bool {
        let mut s = self.lock();
        if s.phase != Phase::Setup || s.remaining().is_zero() || s.password.len() != CODE_LEN
        {
            return false;
        }
        let salt = match s.lease.as_ref() {
            Some(lease) => lease.salt.clone(),
            None => return false,
        };
        let verifier = crypto::password_verifier(&s.password, &salt);
        let Some(lease) = s.lease.as_mut() else {
            return false;
        };
        lease.verifier = Some(verifier);
        s.transition(Phase::Arming);
        true
    }

    /// Only the native UI action after OS capture and a discarded probe frame
    /// can make this invitation reachable. A network message cannot arm it.
    pub fn activate(&self, input_authorized: bool) -> bool {
        let mut s = self.lock();
        if s.phase != Phase::Ready || !s.os_capture || s.remaining().is_zero() {
            return false;
        }
        let Some(lease) = s.lease.as_mut() else {
            return false;
        };
        if lease.started() || lease.verifier.is_none() {
            return false;
        }
        lease.input_allowed = input_authorized;
        lease.start = Some((Instant::now(), SystemTime::now()));
        s.transition(Phase::Registering);
        true
    }
}
