// SPDX-License-Identifier: AGPL-3.0-only
//! Loopback unit & Host<->Controller E2E tests across all three modes and fail-closed paths.
use crate::{
    controller::{CtrlCodec, CtrlConfig, CtrlFailure, CtrlMode, CtrlPhase, CtrlSession},
    crypto,
    host::{Codec, Failure, Host, Identity, Phase, Restriction},
    network::Mode,
    protocol,
    transport::{self, Channel, IN_LIMIT},
    wire::{
        message::{self as m, message::Union as Body},
        rendezvous::{self as rz, rendezvous_message::Union as RzBody, RendezvousMessage},
    },
};
use bytes::Bytes;
use std::{
    net::TcpListener,
    sync::Arc,
    thread,
    time::{Duration, Instant},
};
use zeroize::Zeroizing;

fn wait_until(msg: &str, cond: impl Fn() -> bool) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while !cond() {
        assert!(Instant::now() < deadline, "timeout: {msg}");
        thread::sleep(Duration::from_millis(5));
    }
}

fn make_host(pinned: bool) -> Arc<Host> {
    let mode = Mode::parse(i32::from(pinned), "127.0.0.1", "", "").unwrap();
    let h = Arc::new(Host::new(mode, Identity::from_record(&[42u8; 52]), 1280, 720, false).unwrap());
    h.lock().transition(Phase::Waiting);
    h
}

#[test]
fn controller_config_validation() {
    let (_, pk) = crypto::ed25519_keypair().unwrap();
    let pk_b64 = crypto::encode_rs_pk(&pk);
    assert!(CtrlMode::parse(0, "192.168.1.10", "", "", "").is_ok());
    assert!(CtrlMode::parse(0, "0.0.0.0:21118", "", "", "").is_err());
    assert!(CtrlMode::parse(0, "bad-host", "", "", "").is_err());
    assert!(CtrlMode::parse(1, "127.0.0.1:21118", "", &pk_b64, "123456789").is_ok());
    assert!(CtrlMode::parse(1, "127.0.0.1:21118", "", "bad-key", "123456789").is_err());
    assert!(CtrlMode::parse(1, "127.0.0.1:21118", "", &pk_b64, "").is_err());
    let relay = CtrlMode::parse(2, "hbbs.example.test", "", &pk_b64, "peer_01").unwrap();
    match relay {
        CtrlMode::Relay { hbbs, hbbr, .. } => {
            assert_eq!(hbbs, "hbbs.example.test:21116");
            assert_eq!(hbbr, "hbbs.example.test:21117");
        }
        _ => panic!("expected relay mode"),
    }
    assert!(CtrlMode::parse(2, "hbbs.example.test", "", "not-b64", "peer_01").is_err());
    assert!(CtrlMode::parse(2, "hbbs.example.test", "", &pk_b64, "bad id!").is_err());
    assert!(CtrlMode::parse(9, "127.0.0.1", "", "", "").is_err());
}

#[test]
fn host_controller_lan_e2e_video_and_input() {
    let h = make_host(false);
    let pw = Zeroizing::new(h.lock().password.to_string());
    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let addr = listener.local_addr().unwrap();
    let h_worker = Arc::clone(&h);
    let server = thread::spawn(move || {
        let (stream, _) = listener.accept().unwrap();
        let res = protocol::serve(&h_worker, stream, "loopback".into());
        h_worker.finish(res.err().unwrap_or(Failure::None));
        res
    });

    let ctrl = CtrlSession::connect(CtrlConfig {
        mode: CtrlMode::parse(0, &addr.to_string(), "", "", "").unwrap(),
        password: pw,
        decoder_pref: 2,
        read_only: false,
        clip_enabled: true, // must stay disabled on unencrypted LAN
    })
    .unwrap();

    wait_until("host pending", || h.lock().phase == Phase::Pending);
    wait_until("ctrl waiting approval", || {
        ctrl.status().phase == CtrlPhase::WaitingApproval as i32
    });
    assert!(ctrl.approve_unused_check());
    assert!(h.approve());
    h.capture_started();
    assert!(h.submit(Codec::Vp8, b"vp8-keyframe", 1, true));

    wait_until("ctrl streaming & got video", || {
        let s = ctrl.status();
        s.phase == CtrlPhase::Streaming as i32 && s.rx == 1
    });
    let st = ctrl.status();
    assert_eq!(st.encrypted, 0);
    assert_eq!(st.clipboard, 0);
    assert_eq!(st.codec, CtrlCodec::Vp8 as i32);
    let pkt = ctrl.pop_video().unwrap();
    assert_eq!(pkt.data, b"vp8-keyframe");
    assert!(pkt.key);

    // Host must grant keyboard permission before controller sends input.
    wait_until("host sent=1 & ctrl sees kb_perm=0", || {
        h.lock().sent == 1 && ctrl.status().kb_perm == 0
    });
    assert!(!ctrl.send_key_chr(b'6' as u32, true, 0));
    assert!(h.lock().set_input(true));
    wait_until("ctrl sees kb_perm=1", || ctrl.status().kb_perm == 1);

    assert!(ctrl.send_mouse(0, 0, 100, 200, 0));
    assert!(ctrl.send_mouse(1, 1, 100, 200, 0));
    assert!(ctrl.send_mouse(2, 1, 100, 200, 0));
    assert!(ctrl.send_key_chr(b'6' as u32, true, 0));
    assert!(ctrl.send_key_chr(b'6' as u32, false, 0));

    wait_until("host received mouse & key", || {
        let mut s = h.lock();
        let mut got = false;
        while let Some(ev) = s.input.pop() {
            if ev.kind == 5 && ev.code == 2006 {
                got = true;
            }
        }
        got
    });

    ctrl.disconnect();
    assert_eq!(server.join().unwrap(), Ok(()));
    assert_eq!(h.lock().phase, Phase::Ended);
}

impl CtrlSession {
    fn approve_unused_check(&self) -> bool {
        self.status().phase == CtrlPhase::WaitingApproval as i32
    }
}

#[test]
fn host_controller_pinned_kx_v1_h264_clipboard_and_options() {
    let h = make_host(true);
    let pw = Zeroizing::new(h.lock().password.to_string());
    let peer_id = h.identity.id.clone();
    let peer_pk_b64 = crypto::encode_rs_pk(&h.identity.pk);

    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let addr = listener.local_addr().unwrap();
    let h_worker = Arc::clone(&h);
    let server = thread::spawn(move || {
        let (stream, _) = listener.accept().unwrap();
        let res = protocol::serve(&h_worker, stream, "loopback".into());
        h_worker.finish(res.err().unwrap_or(Failure::None));
        res
    });

    let ctrl = CtrlSession::connect(CtrlConfig {
        mode: CtrlMode::parse(1, &addr.to_string(), "", &peer_pk_b64, &peer_id).unwrap(),
        password: pw,
        decoder_pref: 0,
        read_only: false,
        clip_enabled: true,
    })
    .unwrap();

    wait_until("host pending", || h.lock().phase == Phase::Pending);
    assert!(h.approve());
    h.capture_started();
    assert!(h.submit(Codec::H264, b"\x00\x00\x00\x01\x65idr", 10, true));

    wait_until("ctrl streaming encrypted h264", || {
        let s = ctrl.status();
        s.phase == CtrlPhase::Streaming as i32 && s.rx == 1 && s.clip_perm == 0
    });
    let st = ctrl.status();
    assert_eq!(st.encrypted, 1);
    assert_eq!(st.kx_version, 1);
    assert_eq!(st.codec, CtrlCodec::H264 as i32);
    assert_eq!(ctrl.pop_video().unwrap().codec, CtrlCodec::H264);

    // Enable clipboard and input on host; verify bidirectional UTF-8 clipboard.
    assert!(h.show_cursor());
    assert!(h.lock().set_input(true));
    assert!(h.lock().set_clipboard(true));
    assert!(!h.show_cursor());
    wait_until("ctrl sees perm=1", || {
        let s = ctrl.status();
        s.kb_perm == 1 && s.clip_perm == 1
    });
    assert!(ctrl.send_clipboard("你好 KaihongOS"));
    wait_until("host got clipboard", || h.lock().incoming.is_some());
    assert_eq!(h.lock().incoming.as_deref().map(String::as_str), Some("你好 KaihongOS"));

    h.lock().outgoing = Some(Zeroizing::new("来自被控端".into()));
    wait_until("ctrl got clipboard", || ctrl.status().text == 1);
    assert_eq!(
        ctrl.take_incoming_text().as_deref().map(String::as_str),
        Some("来自被控端")
    );

    // Controller turns on read-only & disables clipboard -> host applies Restriction::Peer.
    assert!(ctrl.set_options(true, false));
    wait_until("host enforces peer restrictions", || {
        let s = h.lock();
        s.input_limit == Restriction::Peer && s.clip_limit == Restriction::Peer
    });
    assert!(!h.lock().input.enabled);
    assert!(!h.lock().clipboard);
    assert!(h.show_cursor());

    ctrl.disconnect();
    assert_eq!(server.join().unwrap(), Ok(()));
}

#[test]
fn controller_fails_closed_on_wrong_key_missing_signed_id_and_wrong_password() {
    // 1) Wrong pinned public key -> PeerSig
    {
        let h = make_host(true);
        let pw = Zeroizing::new(h.lock().password.to_string());
        let (_, wrong_pk) = crypto::ed25519_keypair().unwrap();
        let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let addr = listener.local_addr().unwrap();
        let h_worker = Arc::clone(&h);
        let server = thread::spawn(move || {
            let (stream, _) = listener.accept().unwrap();
            let _ = protocol::serve(&h_worker, stream, "loopback".into());
            h_worker.finish(Failure::Handshake);
        });
        let ctrl = CtrlSession::connect(CtrlConfig {
            mode: CtrlMode::parse(
                1,
                &addr.to_string(),
                "",
                &crypto::encode_rs_pk(&wrong_pk),
                &h.identity.id,
            )
            .unwrap(),
            password: pw,
            decoder_pref: 0,
            read_only: false,
            clip_enabled: false,
        })
        .unwrap();
        wait_until("ctrl failed PeerSig", || {
            ctrl.status().phase == CtrlPhase::Failed as i32
        });
        assert_eq!(ctrl.status().error, CtrlFailure::PeerSig as i32);
        assert_eq!(ctrl.status().encrypted, 0);
        ctrl.disconnect();
        let _ = server.join();
    }

    // 2) Missing SignedId on pinned mode (peer sends Hash directly) -> Handshake
    {
        let (_, pk) = crypto::ed25519_keypair().unwrap();
        let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let addr = listener.local_addr().unwrap();
        let server = thread::spawn(move || {
            let (stream, _) = listener.accept().unwrap();
            let mut ch = Channel::new(stream, IN_LIMIT).unwrap();
            let _ = ch.write(Body::Hash(m::Hash {
                salt: "s".into(),
                challenge: "c".into(),
                ..Default::default()
            }));
            thread::sleep(Duration::from_millis(200));
        });
        let ctrl = CtrlSession::connect(CtrlConfig {
            mode: CtrlMode::parse(
                1,
                &addr.to_string(),
                "",
                &crypto::encode_rs_pk(&pk),
                "peer123",
            )
            .unwrap(),
            password: Zeroizing::new("secret".into()),
            decoder_pref: 0,
            read_only: false,
            clip_enabled: false,
        })
        .unwrap();
        wait_until("ctrl failed Handshake", || {
            ctrl.status().phase == CtrlPhase::Failed as i32
        });
        assert_eq!(ctrl.status().error, CtrlFailure::Handshake as i32);
        ctrl.disconnect();
        let _ = server.join();
    }

    // 3) Wrong password -> Password
    {
        let h = make_host(true);
        let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let addr = listener.local_addr().unwrap();
        let h_worker = Arc::clone(&h);
        let server = thread::spawn(move || {
            let (stream, _) = listener.accept().unwrap();
            let _ = protocol::serve(&h_worker, stream, "loopback".into());
            h_worker.finish(Failure::Password);
        });
        let ctrl = CtrlSession::connect(CtrlConfig {
            mode: CtrlMode::parse(
                1,
                &addr.to_string(),
                "",
                &crypto::encode_rs_pk(&h.identity.pk),
                &h.identity.id,
            )
            .unwrap(),
            password: Zeroizing::new("wrongpass!".into()),
            decoder_pref: 0,
            read_only: false,
            clip_enabled: false,
        })
        .unwrap();
        wait_until("ctrl failed Password", || {
            ctrl.status().phase == CtrlPhase::Failed as i32
        });
        assert_eq!(ctrl.status().error, CtrlFailure::Password as i32);
        ctrl.disconnect();
        let _ = server.join();
    }
}

fn spawn_relay_test(scenario_a_direct_relay_resp: bool) {
    let h = make_host(true);
    let pw = Zeroizing::new(h.lock().password.to_string());
    let peer_id = h.identity.id.clone();
    let peer_pk = h.identity.pk;
    let (srv_seed, srv_pk) = crypto::ed25519_keypair().unwrap();
    let srv_pk_b64 = crypto::encode_rs_pk(&srv_pk);

    let hbbs_listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let hbbs_addr = hbbs_listener.local_addr().unwrap();
    let hbbr_listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let hbbr_addr = hbbr_listener.local_addr().unwrap();

    let hbbs_peer_id = peer_id.clone();
    let hbbs_thread = thread::spawn(move || {
        let (sock, _) = hbbs_listener.accept().unwrap();
        let mut ch = Channel::new(sock, IN_LIMIT).unwrap();
        let deadline = Instant::now() + Duration::from_secs(3);
        let msg = loop {
            assert!(Instant::now() < deadline);
            if let Some(m) = ch.read::<RendezvousMessage>().unwrap() {
                break m;
            }
        };
        let Some(RzBody::PunchHoleRequest(phr)) = msg.union else {
            panic!("expected PunchHoleRequest");
        };
        assert!(phr.force_relay);
        assert_eq!(phr.id, hbbs_peer_id);
        let signed = crypto::sign_id_pk(&hbbs_peer_id, &peer_pk, 1, &srv_seed);
        if scenario_a_direct_relay_resp {
            // Scenario A: RelayResponse carrying signed pk and uuid directly
            let mut out = RendezvousMessage::new();
            let mut rr = rz::RelayResponse {
                uuid: "relay-uuid-direct-a".into(),
                relay_server: "127.0.0.1:1".into(), // ignored by controller!
                ..Default::default()
            };
            rr.set_pk(Bytes::from(signed));
            out.set_relay_response(rr);
            transport::send(&mut ch.socket, None, &out).unwrap();
        } else {
            // Scenario B: PunchHoleResponse carrying signed pk, then RequestRelay -> RelayResponse
            let mut out = RendezvousMessage::new();
            out.set_punch_hole_response(rz::PunchHoleResponse {
                socket_addr: Bytes::from_static(b"opaque"),
                pk: Bytes::from(signed),
                relay_server: "127.0.0.1:1".into(), // ignored by controller!
                ..Default::default()
            });
            transport::send(&mut ch.socket, None, &out).unwrap();
            drop(ch);

            let (sock2, _) = hbbs_listener.accept().unwrap();
            let mut ch2 = Channel::new(sock2, IN_LIMIT).unwrap();
            let msg2 = loop {
                assert!(Instant::now() < deadline);
                if let Some(m) = ch2.read::<RendezvousMessage>().unwrap() {
                    break m;
                }
            };
            let Some(RzBody::RequestRelay(req)) = msg2.union else {
                panic!("expected RequestRelay");
            };
            assert!(req.secure);
            let mut ok_resp = RendezvousMessage::new();
            ok_resp.set_relay_response(rz::RelayResponse {
                uuid: req.uuid,
                ..Default::default()
            });
            transport::send(&mut ch2.socket, None, &ok_resp).unwrap();
        }
    });

    let h_worker = Arc::clone(&h);
    let hbbr_thread = thread::spawn(move || {
        let (sock, _) = hbbr_listener.accept().unwrap();
        let mut ch = Channel::new(sock, IN_LIMIT).unwrap();
        let deadline = Instant::now() + Duration::from_secs(3);
        let msg = loop {
            assert!(Instant::now() < deadline);
            if let Some(m) = ch.read::<RendezvousMessage>().unwrap() {
                break m;
            }
        };
        let Some(RzBody::RequestRelay(join)) = msg.union else {
            panic!("expected hbbr RequestRelay join");
        };
        if scenario_a_direct_relay_resp {
            assert_eq!(join.uuid, "relay-uuid-direct-a");
        } else {
            assert!(!join.uuid.is_empty());
        }
        let res = protocol::serve(&h_worker, ch.socket, "relay".into());
        h_worker.finish(res.err().unwrap_or(Failure::None));
        res
    });

    let ctrl = CtrlSession::connect(CtrlConfig {
        mode: CtrlMode::parse(
            2,
            &hbbs_addr.to_string(),
            &hbbr_addr.to_string(),
            &srv_pk_b64,
            &peer_id,
        )
        .unwrap(),
        password: pw,
        decoder_pref: 0,
        read_only: false,
        clip_enabled: true,
    })
    .unwrap();

    wait_until("relay host pending", || h.lock().phase == Phase::Pending);
    assert!(h.approve());
    h.capture_started();
    assert!(h.submit(Codec::H264, b"\x00\x00\x00\x01\x65relay-idr", 1, true));
    wait_until("relay ctrl streaming", || {
        let s = ctrl.status();
        s.phase == CtrlPhase::Streaming as i32 && s.rx == 1
    });
    assert_eq!(ctrl.status().relay, 1);
    assert_eq!(ctrl.status().encrypted, 1);
    assert_eq!(ctrl.status().kx_version, 1);
    ctrl.disconnect();
    hbbs_thread.join().unwrap();
    assert_eq!(hbbr_thread.join().unwrap(), Ok(()));
}

#[test]
fn host_controller_relay_scenario_a_and_b_kx_v1() {
    spawn_relay_test(true);
    spawn_relay_test(false);
}

#[test]
fn relay_rejects_wrong_server_signature() {
    let (_, peer_pk) = crypto::ed25519_keypair().unwrap();
    let (attacker_seed, _) = crypto::ed25519_keypair().unwrap();
    let (_, trusted_srv_pk) = crypto::ed25519_keypair().unwrap();
    let hbbs_listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let hbbs_addr = hbbs_listener.local_addr().unwrap();
    let hbbs_thread = thread::spawn(move || {
        let (sock, _) = hbbs_listener.accept().unwrap();
        let mut ch = Channel::new(sock, IN_LIMIT).unwrap();
        let deadline = Instant::now() + Duration::from_secs(3);
        while Instant::now() < deadline {
            if let Ok(Some(_)) = ch.read::<RendezvousMessage>() {
                break;
            }
        }
        let forged = crypto::sign_id_pk("peer-99", &peer_pk, 1, &attacker_seed);
        let mut out = RendezvousMessage::new();
        out.set_punch_hole_response(rz::PunchHoleResponse {
            socket_addr: Bytes::from_static(b"opaque"),
            pk: Bytes::from(forged),
            ..Default::default()
        });
        let _ = transport::send(&mut ch.socket, None, &out);
    });
    let ctrl = CtrlSession::connect(CtrlConfig {
        mode: CtrlMode::parse(
            2,
            &hbbs_addr.to_string(),
            "127.0.0.1:21117",
            &crypto::encode_rs_pk(&trusted_srv_pk),
            "peer-99",
        )
        .unwrap(),
        password: Zeroizing::new("secret".into()),
        decoder_pref: 0,
        read_only: false,
        clip_enabled: false,
    })
    .unwrap();
    wait_until("ctrl rejected forged server sig", || {
        ctrl.status().phase == CtrlPhase::Failed as i32
    });
    assert_eq!(ctrl.status().error, CtrlFailure::ServerSig as i32);
    ctrl.disconnect();
    let _ = hbbs_thread.join();
}

#[test]
fn controller_coalesces_consecutive_mouse_moves_and_keeps_clicks() {
    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let addr = listener.local_addr().unwrap();
    let server = thread::spawn(move || {
        let (sock, _) = listener.accept().unwrap();
        thread::sleep(Duration::from_millis(250));
        drop(sock);
    });
    let ctrl = CtrlSession::connect(CtrlConfig {
        mode: CtrlMode::parse(0, &addr.to_string(), "", "", "").unwrap(),
        password: Zeroizing::new(String::new()),
        decoder_pref: 0,
        read_only: false,
        clip_enabled: false,
    })
    .unwrap();

    {
        let mut st = ctrl.lock();
        st.stopped = false;
        st.outgoing.clear();
        for i in 0..5 {
            st.enqueue_mouse(m::MouseEvent {
                mask: 0,
                x: 10 + i,
                y: 20 + i,
                ..Default::default()
            });
        }
        st.enqueue_mouse(m::MouseEvent {
            mask: (1 << 3) | 1,
            x: 14,
            y: 24,
            ..Default::default()
        });
        for i in 0..4 {
            st.enqueue_mouse(m::MouseEvent {
                mask: 1 << 3,
                x: 50 + i,
                y: 60 + i,
                ..Default::default()
            });
        }
        st.enqueue_mouse(m::MouseEvent {
            mask: (1 << 3) | 2,
            x: 53,
            y: 63,
            ..Default::default()
        });
        // Expect exactly 4 queued items: coalesced hover move, down, coalesced drag move, up.
        assert_eq!(st.outgoing.len(), 4);
        let items: Vec<(i32, i32, i32)> = st
            .outgoing
            .iter()
            .map(|(_, b)| match b {
                Body::MouseEvent(ev) => (ev.mask, ev.x, ev.y),
                other => panic!("unexpected outgoing body: {other:?}"),
            })
            .collect();
        assert_eq!(
            items,
            vec![
                (0, 14, 24),
                ((1 << 3) | 1, 14, 24),
                (1 << 3, 53, 63),
                ((1 << 3) | 2, 53, 63),
            ]
        );
        st.outgoing.clear();
    }

    ctrl.disconnect();
    let _ = server.join();
}

#[test]
fn controller_video_queue_fast_forwards_on_keyframe_and_wakes_waiter() {
    let h = make_host(false);
    let pw = Zeroizing::new(h.lock().password.to_string());
    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let addr = listener.local_addr().unwrap();
    let h_worker = Arc::clone(&h);
    let server = thread::spawn(move || {
        let (stream, _) = listener.accept().unwrap();
        let res = protocol::serve(&h_worker, stream, "loopback".into());
        h_worker.finish(res.err().unwrap_or(Failure::None));
        res
    });

    let ctrl = CtrlSession::connect(CtrlConfig {
        mode: CtrlMode::parse(0, &addr.to_string(), "", "", "").unwrap(),
        password: pw,
        decoder_pref: 0,
        read_only: false,
        clip_enabled: false,
    })
    .unwrap();

    wait_until("host pending", || h.lock().phase == Phase::Pending);
    assert!(h.approve());
    h.capture_started();

    // Unit-check soft-cap refresh and keyframe fast-forward directly under lock.
    {
        let mut st = ctrl.lock();
        st.video_queue.clear();
        st.outgoing.clear();
        st.need_keyframe = false;
        st.refresh_pending = false;
        st.dropped = 0;

        let mut requested = false;
        for i in 0..11 {
            requested |= st.push_video(vec![i as u8], CtrlCodec::H264, false);
        }
        assert!(requested);
        assert!(st.refresh_pending);
        assert_eq!(st.video_queue.len(), 11);

        st.push_video(vec![99], CtrlCodec::H264, true);
        assert!(!st.refresh_pending);
        assert_eq!(st.video_queue.len(), 1);
        assert_eq!(st.dropped, 11);
        assert_eq!(st.video_queue.front().unwrap().data, vec![99]);
        st.video_queue.clear();
        st.outgoing.clear();
    }

    // Verify real loopback VideoFrame wakes wait_video promptly.
    let ctrl_waiter = Arc::clone(&ctrl);
    let waiter = thread::spawn(move || {
        let t0 = Instant::now();
        let n = ctrl_waiter.wait_video(Duration::from_secs(2));
        (n, t0.elapsed())
    });
    thread::sleep(Duration::from_millis(25));
    assert!(h.submit(Codec::H264, b"\x00\x00\x00\x01\x65wake", 1, true));
    let (n, elapsed) = waiter.join().unwrap();
    assert!(n >= 1);
    assert!(elapsed < Duration::from_millis(500), "wait_video took {elapsed:?}");

    ctrl.disconnect();
    assert_eq!(server.join().unwrap(), Ok(()));
}
