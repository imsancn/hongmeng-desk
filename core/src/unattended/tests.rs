// SPDX-License-Identifier: AGPL-3.0-only
use super::*;
use crate::{
    controller::{CtrlConfig, CtrlFailure, CtrlMode, CtrlPhase, CtrlSession},
    host::Identity,
    network::Mode,
    protocol,
};
use std::{net::TcpListener, sync::Arc, thread};

const SELECTOR: &str = "ctrl-aad00000ffee";

fn host(encrypted: bool) -> Host {
    Host::new(
        Mode::parse(i32::from(encrypted), "127.0.0.1", "", "").unwrap(),
        Identity::from_record(&[7; 52]),
        640,
        360,
        false,
    )
    .unwrap()
}

fn ready() -> (Host, Zeroizing<String>) {
    let h = host(true);
    h.prepare_unattended(SELECTOR, 30).unwrap();
    let pw = h.lock().password.clone();
    assert_eq!(pw.len(), 20);
    assert!(!h.approve());
    assert!(!h.activate(false));
    assert!(h.arm());
    assert!(h.lock().password.is_empty());
    assert!(!h.submit(Codec::H264, b"premature", 0, true));
    assert!(!h.activate(true));
    h.capture_started();
    assert!(!h.submit(Codec::Vp8, b"wrong codec", 0, true));
    assert!(!h.submit(Codec::H264, b"delta", 0, false));
    assert!(!h.activate(false));
    assert!(!h.submit(Codec::H264, b"probe", 0, true));
    assert_eq!(h.lock().phase, Phase::Ready);
    assert!(!h.submit(Codec::H264, b"ready", 1, true));
    assert!(h.lock().frames.is_empty());
    (h, pw)
}

#[test]
fn only_encrypted_desktop_with_a_valid_selector_and_finite_term() {
    assert_eq!(
        host(false).prepare_unattended(SELECTOR, 30),
        Err(Failure::AccessConfig)
    );
    let h = host(true);
    for id in [
        "",
        "peer@other",
        "one two",
        "中文",
        &h.identity.id,
        &"x".repeat(33),
    ] {
        assert_eq!(h.prepare_unattended(id, 30), Err(Failure::AccessConfig));
    }
    for minutes in [-1, 0, 31, 600] {
        assert_eq!(
            h.prepare_unattended(SELECTOR, minutes),
            Err(Failure::AccessConfig)
        );
    }
    for minutes in [30, 120, 480] {
        let h = host(true);
        h.prepare_unattended(SELECTOR, minutes).unwrap();
        assert_eq!(h.lock().phase, Phase::Setup);
        assert!(!h.lock().lease_active());
        assert!(!h.rotate());
    }
}

#[test]
fn id_and_fresh_response_required_failures_survive_reconnect() {
    let (h, pw) = ready();
    assert!(h.activate(false));
    assert!(!h.activate(true));
    let mut s = h.lock();
    let salt = s.lease.as_ref().unwrap().salt.clone();
    let old = crypto::hash_password(&pw, &salt, "first");
    let fresh = crypto::hash_password(&pw, &salt, "second");
    s.transition(Phase::Authenticating);
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "first", &old),
        Err(Failure::Handshake)
    );
    s.encrypted = true;
    assert_eq!(s.verify_login("unlisted", &salt, "first", &old), Ok(false));
    assert_eq!(s.verify_login(SELECTOR, &salt, "first", &old), Ok(true));
    assert_eq!(
        s.return_to_standby(Failure::Disconnected),
        Ok(Duration::from_secs(2))
    );
    assert!(!s.encrypted);
    s.transition(Phase::Authenticating);
    s.encrypted = true;
    assert_eq!(s.verify_login(SELECTOR, &salt, "second", &old), Ok(false));
    assert_eq!(s.verify_login(SELECTOR, &salt, "second", &fresh), Ok(true));
    for count in 3..MAX_DENIED {
        assert_eq!(s.verify_login(SELECTOR, &salt, "second", &[]), Ok(false));
        assert_eq!(s.lease.as_ref().unwrap().denied, count);
    }
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "second", &[]),
        Err(Failure::AccessLocked)
    );
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "second", &fresh),
        Err(Failure::AccessLocked)
    );
    assert_eq!(
        s.return_to_standby(Failure::Password),
        Err(Failure::AccessLocked)
    );
}

#[test]
fn wall_time_expiration_and_stop_invalidate_the_grant() {
    for elapsed in [1801, -30] {
        let (h, _) = ready();
        assert!(h.activate(true));
        {
            let mut s = h.lock();
            let clock = if elapsed > 0 {
                SystemTime::now() - Duration::from_secs(1801)
            } else {
                SystemTime::now() + Duration::from_secs(30)
            };
            s.lease.as_mut().unwrap().start = Some((Instant::now(), clock));
            s.transition(Phase::Waiting);
        }
        assert_eq!(h.check(), Err(Failure::LeaseExpired));
        assert_eq!(
            h.lock().return_to_standby(Failure::Network),
            Err(Failure::LeaseExpired)
        );
        h.finish(Failure::LeaseExpired);
        let s = h.lock();
        let lease = s.lease.as_ref().unwrap();
        assert!(s.terminal());
        assert!(lease.target.is_empty() && lease.verifier.is_none() && !lease.input_allowed);
        assert!(!lease.started() && !s.os_capture && s.frames.is_empty());
    }
}

#[test]
fn repeated_unusable_connections_have_bounded_delays_and_no_extension() {
    let (h, _) = ready();
    assert!(h.activate(false));
    let mut s = h.lock();
    let start = s.lease.as_ref().unwrap().start;
    for seconds in [2, 4, 8, 16, 32, 32, 32] {
        assert_eq!(
            s.return_to_standby(Failure::Network),
            Ok(Duration::from_secs(seconds))
        );
        assert_eq!(s.lease.as_ref().unwrap().start, start);
        s.transition(Phase::Registering);
    }
    assert_eq!(
        s.return_to_standby(Failure::Network),
        Err(Failure::RetryLimit)
    );
}

#[test]
fn no_resume_after_screen_lock_or_system_capture_revocation() {
    for reason in [
        Failure::ScreenLocked,
        Failure::Capture,
        Failure::PrivateScene,
        Failure::None,
    ] {
        let (h, _) = ready();
        assert!(h.activate(true));
        h.finish(reason);
        assert!(!h.activate(true));
        assert!(!h.submit(Codec::H264, b"stale", 0, true));
        let mut s = h.lock();
        assert!(!s.lease_active());
        assert!(s.return_to_standby(Failure::Disconnected).is_err());
        assert!(!s.set_input(true));
        assert!(!s.set_clipboard(true));
        assert!(s.lease.as_ref().unwrap().verifier.is_none());
    }
}

fn until(message: &str, check: impl Fn() -> bool) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while !check() {
        assert!(Instant::now() < deadline, "timeout: {message}");
        thread::sleep(Duration::from_millis(5));
    }
}

#[test]
fn selector_cannot_be_sent_over_compatible_plaintext() {
    let cfg = CtrlConfig {
        mode: CtrlMode::parse(0, "127.0.0.1", "", "", "").unwrap(),
        password: Zeroizing::new("2".repeat(20)),
        decoder_pref: 0,
        read_only: true,
        clip_enabled: false,
    };
    assert!(matches!(
        CtrlSession::connect_as(cfg, SELECTOR),
        Err(CtrlFailure::Config)
    ));
}

#[test]
fn encrypted_reconnect_has_no_prior_pixels_or_input_after_revocation() {
    let (h, pw) = ready();
    let h = Arc::new(h);
    assert!(h.activate(true));
    let original = h.lock().lease.as_ref().unwrap().start;
    let public_key = crypto::encode_rs_pk(&h.identity.pk);
    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let addr = listener.local_addr().unwrap().to_string();
    for n in 1..=2 {
        h.lock().transition(Phase::Waiting);
        assert!(!h.submit(Codec::H264, b"standby", 0, true));
        let incoming = listener.try_clone().unwrap();
        let worker = h.clone();
        let server = thread::spawn(move || {
            let (stream, _) = incoming.accept().unwrap();
            protocol::serve(&worker, stream, "loopback".to_string())
        });
        let ctrl = CtrlSession::connect_as(
            CtrlConfig {
                mode: CtrlMode::parse(1, &addr, "", &public_key, &h.identity.id).unwrap(),
                password: pw.clone(),
                decoder_pref: 0,
                read_only: false,
                clip_enabled: true,
            },
            SELECTOR,
        )
        .unwrap();
        until("authenticated, awaiting new key frame", || {
            h.lock().phase == Phase::Capturing
        });
        assert!(!h.approve());
        assert!(!h.lock().set_input(true));
        assert!(!h.submit(Codec::H264, b"stale delta", 1, false));
        let picture = format!("key-{n}");
        assert!(h.submit(Codec::H264, picture.as_bytes(), 2, true));
        until("new encrypted video", || {
            let st = ctrl.status();
            st.phase == CtrlPhase::Streaming as i32
                && st.rx == 1
                && st.kb_perm == 0
                && h.lock().sent == 1
        });
        assert_eq!(ctrl.status().kx_version, 1);
        assert_eq!(ctrl.pop_video().unwrap().data, picture.as_bytes());
        assert!(!h.lock().set_clipboard(true));
        assert_eq!(h.lock().lease.as_ref().unwrap().sessions, n);
        if n == 1 {
            assert!(h.lock().set_input(true));
            until("input permitted", || ctrl.status().kb_perm == 1);
            h.lock().revoke_input();
            until("input revoked", || ctrl.status().kb_perm == 0);
        }
        assert!(!h.lock().set_input(true));
        ctrl.disconnect();
        assert_eq!(server.join().unwrap(), Ok(()));
        let mut s = h.lock();
        assert_eq!(
            s.return_to_standby(Failure::None),
            Ok(Duration::from_secs(1))
        );
        assert_eq!(s.phase, Phase::Reconnecting);
        assert_eq!(s.lease.as_ref().unwrap().start, original);
        assert!(s.frames.is_empty() && s.peer_id.is_empty() && s.socket.is_none());
        assert!(s.os_capture && !s.encrypted && !s.input.enabled && !s.clipboard);
        assert_eq!(s.sent, 0);
    }
    h.finish(Failure::None);
}
