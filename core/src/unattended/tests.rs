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
    ready_for(30)
}

fn ready_for(minutes: i32) -> (Host, Zeroizing<String>) {
    let h = host(true);
    h.prepare_unattended(SELECTOR, minutes).unwrap();
    let pw = h.lock().password.clone();
    assert_eq!(pw.len(), CODE_LEN);
    assert!(pw.bytes().all(|byte| byte.is_ascii_digit()));
    assert!(!h.approve());
    assert!(!h.activate(false));
    assert!(h.arm());
    assert_eq!(h.lock().password.as_str(), pw.as_str());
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
fn valid_selector_and_supported_term_required_for_lan_and_encrypted() {
    for encrypted in [false, true] {
        let h = host(encrypted);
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
        for minutes in [-2, 0, 10081, i32::MAX] {
            assert_eq!(
                h.prepare_unattended(SELECTOR, minutes),
                Err(Failure::AccessConfig)
            );
        }
        for minutes in [1, 30, 31, 120, 480, 600, 1440, 10080, PERMANENT_MINUTES] {
            let h = host(encrypted);
            h.prepare_unattended(SELECTOR, minutes).unwrap();
            assert_eq!(h.lock().phase, Phase::Setup);
            assert!(!h.lock().lease_active());
            assert!(!h.rotate());
        }
    }
}

#[test]
fn extended_terms_expire_at_the_selected_deadline_and_permanent_survives_reconnect() {
    for minutes in [1, 31, 600, 1440, 10080] {
        let (h, _) = ready_for(minutes);
        assert!(h.activate(false));
        let mut s = h.lock();
        let lease = s.lease.as_mut().unwrap();
        let term = Duration::from_secs(minutes as u64 * 60);
        assert_eq!(lease.duration, term);
        lease.start = Some((Instant::now(), SystemTime::now() - term));
        drop(s);
        assert_eq!(h.check(), Err(Failure::LeaseExpired));
    }

    let (h, _) = ready_for(PERMANENT_MINUTES);
    assert!(h.activate(false));
    let mut s = h.lock();
    s.transition(Phase::Waiting);
    s.lease.as_mut().unwrap().start =
        Some((Instant::now(), SystemTime::now() - Duration::from_secs(365 * 86400)));
    assert_eq!(s.remaining(), Duration::MAX);
    assert!(s.return_to_standby(Failure::Disconnected).is_ok());
    assert_eq!(s.remaining(), Duration::MAX);
    drop(s);
    h.finish(Failure::None);
    assert!(h.lock().remaining().is_zero());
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
        s.verify_login(SELECTOR, &salt, "first", &old, true),
        Err(Failure::Handshake)
    );
    s.encrypted = true;
    assert_eq!(
        s.verify_login("unlisted", &salt, "first", &old, true),
        Ok(false)
    );
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "first", &old, true),
        Ok(true)
    );
    assert_eq!(
        s.return_to_standby(Failure::Disconnected),
        Ok(Duration::from_secs(2))
    );
    assert!(!s.encrypted);
    s.transition(Phase::Authenticating);
    s.encrypted = true;
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "second", &old, true),
        Ok(false)
    );
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "second", &fresh, true),
        Ok(true)
    );
    for count in 3..MAX_DENIED {
        assert_eq!(
            s.verify_login(SELECTOR, &salt, "second", &[], true),
            Ok(false)
        );
        assert_eq!(s.lease.as_ref().unwrap().denied, count);
    }
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "second", &[], true),
        Err(Failure::AccessLocked)
    );
    assert_eq!(
        s.verify_login(SELECTOR, &salt, "second", &fresh, true),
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
fn invalid_unattended_access_codes_rejected() {
    for code in ["", "12345", "1234567", "12345678", "12345678901234567890", "12a456", "123 45"] {
        let cfg = CtrlConfig {
            mode: CtrlMode::parse(0, "127.0.0.1", "", "", "").unwrap(),
            password: Zeroizing::new(code.to_owned()),
            decoder_pref: 0,
            read_only: true,
            clip_enabled: false,
        };
        assert!(matches!(
            CtrlSession::connect_as(cfg, SELECTOR),
            Err(CtrlFailure::Config)
        ));
    }
}

#[test]
fn trusted_lan_unattended_accepts_rustdesk_id_and_reconnects() {
    const RUSTDESK_ID: &str = "1427234037";
    let h = Arc::new(host(false));
    h.prepare_unattended(RUSTDESK_ID, 30).unwrap();
    let pw = h.lock().password.clone();
    assert_eq!(pw.len(), CODE_LEN);
    assert!(pw.bytes().all(|byte| byte.is_ascii_digit()));
    assert!(h.arm());
    h.capture_started();
    assert!(!h.submit(Codec::H264, b"probe", 0, true));
    assert_eq!(h.lock().phase, Phase::Ready);
    assert!(h.lock().authorize_clipboard(true));
    assert!(!h.lock().clipboard);
    assert!(h.activate(true));

    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let addr = listener.local_addr().unwrap().to_string();
    for n in 1..=2 {
        h.lock().transition(Phase::Waiting);
        let incoming = listener.try_clone().unwrap();
        let worker = h.clone();
        let server = thread::spawn(move || {
            let (stream, _) = incoming.accept().unwrap();
            protocol::serve(&worker, stream, "127.0.0.1".to_string())
        });
        let ctrl = CtrlSession::connect_as(
            CtrlConfig {
                mode: CtrlMode::parse(0, &addr, "", "", "").unwrap(),
                password: pw.clone(),
                decoder_pref: 0,
                read_only: false,
                clip_enabled: false,
            },
            RUSTDESK_ID,
        )
        .unwrap();
        until("lan unattended authenticated", || {
            h.lock().phase == Phase::Capturing
        });
        assert!(h.submit(Codec::H264, b"lan-key", 2, true));
        until("lan unattended streaming", || {
            let st = ctrl.status();
            st.phase == CtrlPhase::Streaming as i32 && st.rx == 1 && h.lock().sent == 1
        });
        assert_eq!(ctrl.status().encrypted, 0);
        assert!(!h.lock().clipboard);
        assert!(!ctrl.send_clipboard("未开启"));
        assert!(ctrl.set_options(false, true));
        until("LAN clipboard authorized", || ctrl.status().clip_perm == 1);
        assert!(!ctrl.send_clipboard(&"中".repeat(2731)));
        assert!(ctrl.send_clipboard("局域网"));
        until("LAN clipboard received", || h.lock().incoming.is_some());
        assert_eq!(h.lock().incoming.as_deref().unwrap().as_str(), "局域网");
        h.lock().outgoing = Some(Zeroizing::new("回复".to_owned()));
        h.tx_cv.notify_one();
        until("LAN clipboard reply", || ctrl.status().text == 1);
        assert_eq!(ctrl.take_incoming_text().unwrap().as_str(), "回复");
        if n == 2 {
            assert!(h.lock().authorize_clipboard(false));
            until("LAN clipboard revoked", || ctrl.status().clip_perm == 0);
            assert!(!ctrl.send_clipboard("已撤销"));
        }
        assert_eq!(h.lock().lease.as_ref().unwrap().sessions, n);
        if n == 1 {
            assert!(h.lock().set_input(true));
            until("input permitted", || ctrl.status().kb_perm == 1);
            h.lock().revoke_input();
            until("input revoked", || ctrl.status().kb_perm == 0);
        }
        ctrl.disconnect();
        assert_eq!(server.join().unwrap(), Ok(()));
        assert_eq!(
            h.lock().return_to_standby(Failure::None),
            Ok(Duration::from_secs(1))
        );
        let s = h.lock();
        assert!(!s.clipboard && s.incoming.is_none() && s.outgoing.is_none());
    }

    // Wrong peer ID with valid password must fail and increment denied.
    h.lock().transition(Phase::Waiting);
    let incoming = listener.try_clone().unwrap();
    let worker = h.clone();
    let server = thread::spawn(move || {
        let (stream, _) = incoming.accept().unwrap();
        protocol::serve(&worker, stream, "127.0.0.1".to_string())
    });
    let bad = CtrlSession::connect_as(
        CtrlConfig {
            mode: CtrlMode::parse(0, &addr, "", "", "").unwrap(),
            password: pw,
            decoder_pref: 0,
            read_only: true,
            clip_enabled: false,
        },
        "9999999999",
    )
    .unwrap();
    until("wrong id denied", || {
        h.lock().lease.as_ref().unwrap().denied >= 1
    });
    bad.disconnect();
    let _ = server.join().unwrap();
    h.finish(Failure::None);
}

#[test]
fn encrypted_reconnect_has_no_prior_pixels_or_input_after_revocation() {
    let (h, pw) = ready();
    let h = Arc::new(h);
    assert!(h.lock().authorize_clipboard(true));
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
                clip_enabled: false,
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
        assert!(!h.lock().clipboard);
        assert!(!ctrl.send_clipboard("未开启"));
        assert!(ctrl.set_options(false, true));
        until("clipboard permitted", || ctrl.status().clip_perm == 1);
        assert!(ctrl.send_clipboard("你好"));
        until("host received clipboard", || h.lock().incoming.is_some());
        assert_eq!(h.lock().incoming.as_deref().unwrap().as_str(), "你好");
        h.lock().outgoing = Some(Zeroizing::new("回复".to_owned()));
        h.tx_cv.notify_one();
        until("controller received clipboard", || ctrl.status().text == 1);
        assert_eq!(ctrl.take_incoming_text().unwrap().as_str(), "回复");
        assert!(!ctrl.send_clipboard(&"a".repeat(crate::host::MAX_TEXT + 1)));
        if n == 2 {
            h.lock().outgoing = Some(Zeroizing::new("待清除".to_owned()));
            h.tx_cv.notify_one();
            until("pending clipboard", || ctrl.status().text == 1);
            assert!(ctrl.set_options(false, false));
            until("controller disabled clipboard", || {
                let s = h.lock();
                s.clip_limit == Restriction::Peer && !s.clipboard
            });
            assert!(ctrl.take_incoming_text().is_none());
            assert!(h.lock().incoming.is_none());
            assert!(ctrl.set_options(false, true));
            until("controller requested clipboard again", || {
                h.lock().clip_limit == Restriction::None
            });
            assert!(!h.lock().clipboard);
            assert!(h.lock().authorize_clipboard(true));
            until("clipboard authorized locally", || ctrl.status().clip_perm == 1);
            assert!(ctrl.send_clipboard("待撤销"));
            until("pending host clipboard", || h.lock().incoming.is_some());
            assert!(h.lock().authorize_clipboard(false));
            until("clipboard revoked", || ctrl.status().clip_perm == 0);
            assert!(h.lock().incoming.is_none());
            assert!(!ctrl.send_clipboard("已撤销"));
            assert!(!h.lock().lease.as_ref().unwrap().clipboard_allowed);
        }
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
        assert!(s.incoming.is_none() && s.outgoing.is_none());
        assert_eq!(s.sent, 0);
    }
    h.finish(Failure::None);
}

#[cfg(all(feature = "host", feature = "controller"))]
#[test]
fn ffi_unattended_r1_r2_r3_loopback_h264_and_vp8_matrix() {
    use crate::{
        ffi::{
            hm_activate, hm_arm, hm_auth_snapshot, hm_begin, hm_close, hm_current_epoch, hm_end,
            hm_frame_tagged, hm_perf_snapshot, hm_resume_active, hm_screen_off, hm_set_capture_gen,
            hm_set_tx_observer, hm_started, hm_status, hm_text, HostAuthSnapshotV1,
            HostPerfSnapshotV1,
        },
        perf::PERF_SNAPSHOT_VERSION,
        transport::{Channel, IN_LIMIT},
        wire::message::{self as m, message::Union as Body, supported_decoding::PreferCodec},
    };
    use bytes::Bytes;
    use std::{
        ffi::{c_void, CString},
        net::TcpStream,
        sync::atomic::{AtomicU32, AtomicU64, Ordering},
    };

    struct ObsState {
        calls: AtomicU32,
        last_epoch: AtomicU32,
        last_tx_ok: AtomicU64,
        last_bytes: AtomicU64,
    }
    extern "C" fn on_tx(epoch: u32, tx_ok: u64, bytes: u64, ud: *mut c_void) {
        let st = unsafe { &*(ud as *const ObsState) };
        st.last_epoch.store(epoch, Ordering::SeqCst);
        st.last_tx_ok.store(tx_ok, Ordering::SeqCst);
        st.last_bytes.store(bytes, Ordering::SeqCst);
        st.calls.fetch_add(1, Ordering::SeqCst);
    }
    struct CleanupGuard(std::path::PathBuf);
    impl Drop for CleanupGuard {
        fn drop(&mut self) {
            hm_close();
            unsafe { hm_set_tx_observer(None, std::ptr::null_mut()) };
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    fn auth_snap() -> HostAuthSnapshotV1 {
        let mut s = HostAuthSnapshotV1 {
            version: PERF_SNAPSHOT_VERSION,
            struct_size: std::mem::size_of::<HostAuthSnapshotV1>() as u32,
            ..Default::default()
        };
        assert!(unsafe { hm_auth_snapshot(&mut s) });
        s
    }

    fn perf_snap() -> HostPerfSnapshotV1 {
        let mut s = HostPerfSnapshotV1 {
            version: PERF_SNAPSHOT_VERSION,
            struct_size: std::mem::size_of::<HostPerfSnapshotV1>() as u32,
            ..Default::default()
        };
        assert!(unsafe { hm_perf_snapshot(&mut s, false) });
        s
    }

    fn read_text(field: i32) -> String {
        let mut buf = [0u8; 256];
        let n = unsafe { hm_text(field, buf.as_mut_ptr(), buf.len()) };
        String::from_utf8(buf[..n].to_vec()).unwrap()
    }

    fn next_msg(ch: &mut Channel) -> Body {
        let deadline = Instant::now() + Duration::from_secs(4);
        loop {
            assert!(Instant::now() < deadline, "timeout waiting for wire message");
            if let Some(msg) = ch.read::<m::Message>().unwrap() {
                match msg.union.unwrap() {
                    Body::TestDelay(t) => ch.write(Body::TestDelay(t)).unwrap(),
                    body => return body,
                }
            }
        }
    }

    fn extract_video_payload(body: Body, codec: i32) -> Vec<u8> {
        let Body::VideoFrame(vf) = body else {
            panic!("expected VideoFrame, got {body:?}");
        };
        if codec == 264 {
            vf.h264s().frames[0].data.to_vec()
        } else {
            vf.vp8s().frames[0].data.to_vec()
        }
    }

    fn connect_wire_client(
        addr: &str,
        encrypted: bool,
        expected_pk: Option<&[u8; 32]>,
        pw: &str,
        peer_id: &str,
        force_vp8: bool,
    ) -> Channel {
        let stream = TcpStream::connect(addr).unwrap();
        let mut ch = Channel::new(stream, IN_LIMIT).unwrap();
        if encrypted {
            let pk_bytes = expected_pk.unwrap();
            let Body::SignedId(signed) = next_msg(&mut ch) else {
                panic!("missing SignedId");
            };
            let (_id, x_pk, _, ver) = crypto::decode_id_pk(&signed.id, pk_bytes).unwrap();
            let (c_pk, sealed, key) = crypto::create_symmetric_key_msg(&x_pk).unwrap();
            ch.write(Body::PublicKey(m::PublicKey {
                asymmetric_value: Bytes::copy_from_slice(&c_pk),
                symmetric_value: sealed.into(),
                kx_version: 1,
                ..Default::default()
            }))
            .unwrap();
            ch.cipher = Some(
                crypto::StreamCipher::new_split(
                    key,
                    true,
                    &crypto::KxTranscript {
                        initiator_pk: &c_pk,
                        responder_pk: &x_pk,
                        advertised: ver,
                        picked: 1,
                    },
                )
                .unwrap(),
            );
        }
        let Body::Hash(hello) = next_msg(&mut ch) else {
            panic!("missing Hash challenge");
        };
        let d = m::SupportedDecoding {
            ability_h264: i32::from(!force_vp8),
            ability_vp8: i32::from(force_vp8),
            prefer: if force_vp8 {
                PreferCodec::VP8
            } else {
                PreferCodec::H264
            }
            .into(),
            ..Default::default()
        };
        let req = m::LoginRequest {
            my_id: peer_id.into(),
            password: crypto::hash_password(pw, &hello.salt, &hello.challenge).into(),
            option: Some(m::OptionMessage {
                supported_decoding: Some(d).into(),
                ..Default::default()
            })
            .into(),
            ..Default::default()
        };
        ch.write(Body::LoginRequest(req)).unwrap();
        ch
    }

    let _ffi_lock = crate::tests::FFI_TEST_LOCK
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let tmp_dir = std::env::temp_dir().join(format!("hmdesk-ffi-e2e-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&tmp_dir);
    std::fs::create_dir_all(&tmp_dir).unwrap();
    let _cleanup = CleanupGuard(tmp_dir.clone());
    let dir_c = CString::new(tmp_dir.to_str().unwrap()).unwrap();
    let sel_c = CString::new(SELECTOR).unwrap();
    let empty_c = c"";

    for (method, force_vp8, tag) in [
        (0, false, "LAN-H264"),
        (0, true, "LAN-VP8"),
        (1, false, "PIN-H264"),
        (1, true, "PIN-VP8"),
    ] {
        let obs = Box::new(ObsState {
            calls: AtomicU32::new(0),
            last_epoch: AtomicU32::new(0),
            last_tx_ok: AtomicU64::new(0),
            last_bytes: AtomicU64::new(0),
        });
        unsafe { hm_set_tx_observer(Some(on_tx), (&*obs as *const ObsState) as *mut c_void) };

        let probe = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let port = probe.local_addr().unwrap().port();
        drop(probe);
        let addr = format!("127.0.0.1:{port}");
        let addr_c = CString::new(addr.as_str()).unwrap();
        let codec_id = if force_vp8 { 8 } else { 264 };
        let capture_gen = if force_vp8 { 22 } else { 11 };

        let rc = unsafe {
            hm_begin(
                method,
                addr_c.as_ptr(),
                empty_c.as_ptr(),
                empty_c.as_ptr(),
                if method == 1 {
                    dir_c.as_ptr()
                } else {
                    empty_c.as_ptr()
                },
                640,
                360,
                force_vp8,
                sel_c.as_ptr(),
                30,
            )
        };
        assert_eq!(rc, 0, "{tag} hm_begin failed");
        // A completed write from another host (e.g. a closing invitation) must
        // never be counted as the first frame of this active capture.
        crate::ffi::notify_tx_written(&host(false), 2, 1, 42);
        assert_eq!(obs.calls.load(Ordering::SeqCst), 0);
        let pw = read_text(0);
        assert_eq!(pw.len(), CODE_LEN);
        let pk_bytes = if method == 1 {
            Some(crypto::decode_rs_pk(&read_text(3)).unwrap())
        } else {
            None
        };

        assert!(hm_arm());
        hm_set_capture_gen(capture_gen);
        hm_started();
        let arm_snap = auth_snap();
        assert_eq!(arm_snap.unattended, 1);
        assert_eq!(arm_snap.phase, Phase::Arming as i32);
        assert_eq!(arm_snap.require_encrypted, u8::from(method == 1));
        assert_eq!(arm_snap.capture_gen, capture_gen);

        // ARMING probe advances to Ready without queuing or sending.
        assert!(!unsafe {
            hm_frame_tagged(codec_id, b"PROBE".as_ptr(), 5, 0, true, capture_gen, arm_snap.epoch)
        });
        assert_eq!(auth_snap().phase, Phase::Ready as i32);
        assert_eq!(perf_snap().tx_admitted, 0);
        assert_eq!(obs.calls.load(Ordering::SeqCst), 0);

        // Positive unauthorized_tx case while READY (not authorized).
        assert!(!unsafe {
            hm_frame_tagged(codec_id, b"UNAUTH".as_ptr(), 6, 1, true, capture_gen, arm_snap.epoch)
        });
        assert_eq!(perf_snap().unauthorized_tx, 1);

        assert!(hm_activate(false));
        until("host waiting", || auth_snap().phase == Phase::Waiting as i32);

        // Mode mismatch: encrypted Pinned host rejects plaintext LAN connection before session.
        if method == 1 {
            let e_before = auth_snap().epoch;
            let s_before = hm_status();
            assert_eq!(s_before.last_issue, Failure::None as i32);
            assert_eq!(s_before.sessions, 0);

            let plain = TcpStream::connect(&addr).unwrap();
            let mut ch = Channel::new(plain, IN_LIMIT).unwrap();
            assert!(
                matches!(next_msg(&mut ch), Body::SignedId(_)),
                "encrypted host must send SignedId first"
            );
            // Match plaintext LAN controller behavior: send empty PublicKey without KX v1.
            ch.write(Body::PublicKey(m::PublicKey::new())).unwrap();

            // Prove host actively rejected the plaintext handshake BEFORE dropping ch.
            until("host recorded handshake rejection", || {
                hm_status().last_issue == Failure::Handshake as i32 && auth_snap().epoch > e_before
            });
            let close_deadline = Instant::now() + Duration::from_secs(1);
            let mut closed = false;
            while Instant::now() < close_deadline {
                match ch.read::<m::Message>() {
                    Ok(None) => continue,
                    Ok(Some(unexpected)) => {
                        panic!("host must not send message after handshake reject: {:?}", unexpected.union);
                    }
                    Err(_) => {
                        closed = true;
                        break;
                    }
                }
            }
            assert!(closed, "encrypted host must close rejected plaintext socket");
            let s_after = hm_status();
            let p_after = perf_snap();
            assert_eq!(s_after.last_issue, Failure::Handshake as i32);
            assert_eq!(s_after.sessions, 0);
            assert_eq!(p_after.tx_admitted, 0);
            assert_eq!(p_after.tx_ok, 0);
            assert_eq!(obs.calls.load(Ordering::SeqCst), 0);
            drop(ch);
            until("back to waiting after mode mismatch", || {
                auth_snap().phase == Phase::Waiting as i32
            });
        }

        let mut client = connect_wire_client(
            &addr,
            method == 1,
            pk_bytes.as_ref(),
            &pw,
            SELECTOR,
            force_vp8,
        );
        until("host capturing", || auth_snap().phase == Phase::Capturing as i32);
        let cap_snap = auth_snap();
        assert_eq!(cap_snap.encrypted, u8::from(method == 1));
        assert_eq!(cap_snap.require_encrypted, u8::from(method == 1));
        assert_eq!(cap_snap.lease_active, 1);
        assert_eq!(cap_snap.peer_present, 1);
        let e1 = cap_snap.epoch;
        assert!(e1 > arm_snap.epoch);

        // R2: Stale epoch and stale capture_gen frames rejected and counted as unauthorized_tx.
        let unauth_before = perf_snap().unauthorized_tx;
        assert!(!unsafe {
            hm_frame_tagged(codec_id, b"CARD-STALE-E0".as_ptr(), 13, 2, true, capture_gen, arm_snap.epoch)
        });
        assert!(!unsafe {
            hm_frame_tagged(codec_id, b"CARD-STALE-G0".as_ptr(), 13, 2, true, capture_gen - 1, e1)
        });
        assert_eq!(perf_snap().unauthorized_tx, unauth_before + 2);

        // R3: Valid epoch-1 keyframe admitted, written, observed via hm_set_tx_observer, and received.
        let card1 = format!("CARD-E1-{tag}");
        assert!(unsafe {
            hm_frame_tagged(codec_id, card1.as_bytes().as_ptr(), card1.len(), 3, true, capture_gen, e1)
        });
        until("first tx observer fired", || obs.calls.load(Ordering::SeqCst) >= 1);
        assert_eq!(obs.last_epoch.load(Ordering::SeqCst), e1);
        assert_eq!(obs.last_tx_ok.load(Ordering::SeqCst), 1);
        assert_eq!(obs.last_bytes.load(Ordering::SeqCst), card1.len() as u64);

        loop {
            match next_msg(&mut client) {
                Body::LoginResponse(_) | Body::Misc(_) => continue,
                video => {
                    assert_eq!(extract_video_payload(video, codec_id), card1.as_bytes());
                    break;
                }
            }
        }

        // R2: Resume/epoch advance barrier rejects late epoch-1 output and accepts epoch-2 keyframe.
        hm_resume_active();
        let e2 = hm_current_epoch();
        assert!(e2 > e1);
        let stale_e1 = format!("CARD-LATE-E1-{tag}");
        assert!(!unsafe {
            hm_frame_tagged(codec_id, stale_e1.as_bytes().as_ptr(), stale_e1.len(), 4, true, capture_gen, e1)
        });
        let card2 = format!("CARD-E2-{tag}");
        assert!(unsafe {
            hm_frame_tagged(codec_id, card2.as_bytes().as_ptr(), card2.len(), 5, true, capture_gen, e2)
        });
        until("second tx observer fired", || {
            obs.last_epoch.load(Ordering::SeqCst) == e2 && obs.last_tx_ok.load(Ordering::SeqCst) >= 2
        });
        loop {
            match next_msg(&mut client) {
                Body::Misc(_) => continue,
                video => {
                    assert_eq!(extract_video_payload(video, codec_id), card2.as_bytes());
                    break;
                }
            }
        }

        // Revocation via screen lock / lease expiry blocks further video writes.
        if method == 0 {
            hm_screen_off();
        } else {
            hm_end(Failure::LeaseExpired as i32);
        }
        let end_snap = auth_snap();
        assert!(matches!(end_snap.phase, 7 | 8));
        let unauth_end = perf_snap().unauthorized_tx;
        assert!(!unsafe {
            hm_frame_tagged(codec_id, card2.as_bytes().as_ptr(), card2.len(), 6, true, capture_gen, end_snap.epoch)
        });
        assert_eq!(perf_snap().unauthorized_tx, unauth_end + 1);

        hm_close();
        unsafe { hm_set_tx_observer(None, std::ptr::null_mut()) };
        assert_eq!(auth_snap().phase, 0);
    }
}

#[test]
fn unattended_mode_mismatch_bidirectional_handshake_rejection() {
    let wait_until = |label: &str, pred: &dyn Fn() -> bool| {
        let deadline = Instant::now() + Duration::from_secs(4);
        while Instant::now() < deadline {
            if pred() {
                return;
            }
            thread::sleep(Duration::from_millis(10));
        }
        panic!("timed out waiting for {label}");
    };

    // Direction A: plaintext LAN controller -> encrypted Pinned unattended host.
    let (pinned_id, pinned_pk) = {
        let probe = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let port = probe.local_addr().unwrap().port();
        drop(probe);
        let addr = format!("127.0.0.1:{port}");
        let id = Identity::from_record(&[9; 52]);
        let host_id = id.id.clone();
        let host_pk = crypto::encode_rs_pk(&id.pk);
        let h = Arc::new(
            Host::new(
                Mode::parse(1, &addr, "", "").unwrap(),
                id,
                640,
                360,
                false,
            )
            .unwrap(),
        );
        h.prepare_unattended(SELECTOR, 30).unwrap();
        let pw = h.lock().password.clone();
        assert!(h.arm());
        h.capture_started();
        assert!(!h.submit(Codec::H264, b"PROBE-A", 0, true));
        assert!(h.activate(false));
        let h_net = Arc::clone(&h);
        let server = thread::spawn(move || crate::network::run(&h_net));
        wait_until("pinned host waiting", &|| h.lock().phase == Phase::Waiting);

        let epoch_before = h.lock().perf.epoch;
        let ctrl = CtrlSession::connect_as(
            CtrlConfig {
                mode: CtrlMode::parse(0, &addr, "", "", "").unwrap(),
                password: pw,
                decoder_pref: 0,
                read_only: true,
                clip_enabled: false,
            },
            SELECTOR,
        )
        .unwrap();
        wait_until("LAN controller failed", &|| {
            matches!(ctrl.status().phase, p if p == CtrlPhase::Streaming as i32 || p == CtrlPhase::Ended as i32 || p == CtrlPhase::Failed as i32)
        });
        let cs = ctrl.status();
        ctrl.disconnect();
        assert_eq!(cs.phase, CtrlPhase::Failed as i32);
        assert_eq!(cs.error, CtrlFailure::Disconnected as i32);
        assert_eq!(cs.encrypted, 0);
        assert_eq!(cs.rx, 0);
        assert_eq!(cs.video_bytes, 0);

        wait_until("pinned host recorded handshake rejection", &|| {
            let s = h.lock();
            s.lease.as_ref().is_some_and(|l| l.last_issue == Failure::Handshake)
                && s.perf.epoch > epoch_before
        });
        {
            let s = h.lock();
            let lease = s.lease.as_ref().unwrap();
            assert_eq!(lease.last_issue, Failure::Handshake);
            assert_eq!(lease.sessions, 0);
            assert!(!s.encrypted);
            assert_eq!(s.perf.tx_admitted, 0);
            assert_eq!(s.perf.tx_ok, 0);
        }
        h.finish(Failure::None);
        let _ = server.join();
        (host_id, host_pk)
    };

    // Direction B: encrypted Pinned controller -> plaintext LAN unattended host.
    {
        let probe = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let port = probe.local_addr().unwrap().port();
        drop(probe);
        let addr = format!("127.0.0.1:{port}");
        let h = Arc::new(
            Host::new(
                Mode::parse(0, &addr, "", "").unwrap(),
                Identity::from_record(&[11; 52]),
                640,
                360,
                false,
            )
            .unwrap(),
        );
        h.prepare_unattended(SELECTOR, 30).unwrap();
        let pw = h.lock().password.clone();
        assert!(h.arm());
        h.capture_started();
        assert!(!h.submit(Codec::H264, b"PROBE-B", 0, true));
        assert!(h.activate(false));
        let h_net = Arc::clone(&h);
        let server = thread::spawn(move || crate::network::run(&h_net));
        wait_until("lan host waiting", &|| h.lock().phase == Phase::Waiting);

        let epoch_before = h.lock().perf.epoch;
        let ctrl = CtrlSession::connect_as(
            CtrlConfig {
                mode: CtrlMode::parse(1, &addr, "", &pinned_pk, &pinned_id).unwrap(),
                password: pw,
                decoder_pref: 0,
                read_only: true,
                clip_enabled: false,
            },
            SELECTOR,
        )
        .unwrap();
        wait_until("pinned controller failed", &|| {
            matches!(ctrl.status().phase, p if p == CtrlPhase::Streaming as i32 || p == CtrlPhase::Ended as i32 || p == CtrlPhase::Failed as i32)
        });
        let cs = ctrl.status();
        ctrl.disconnect();
        assert_eq!(cs.phase, CtrlPhase::Failed as i32);
        assert_eq!(cs.error, CtrlFailure::Handshake as i32);
        assert_eq!(cs.encrypted, 0);
        assert_eq!(cs.rx, 0);
        assert_eq!(cs.video_bytes, 0);

        wait_until("lan host observed rejected probe", &|| {
            let s = h.lock();
            s.lease
                .as_ref()
                .is_some_and(|l| l.last_issue == Failure::Disconnected)
                && s.perf.epoch > epoch_before
        });
        {
            let s = h.lock();
            let lease = s.lease.as_ref().unwrap();
            assert_eq!(lease.sessions, 0);
            assert!(!s.encrypted);
            assert_eq!(s.perf.tx_admitted, 0);
            assert_eq!(s.perf.tx_ok, 0);
        }
        h.finish(Failure::None);
        let _ = server.join();
    }
}
