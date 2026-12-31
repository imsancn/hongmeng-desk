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
fn host_controller_lan_e2e_video_input_and_clipboard() {
    let h = make_host(false);
    // A leading zero must survive the full login exchange.
    let pw = Zeroizing::new("012345".to_owned());
    h.lock().password = pw.clone();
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
        clip_enabled: false,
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
    assert_eq!(st.clip_perm, 0);
    assert!(!ctrl.send_clipboard("未开启"));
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

    assert!(ctrl.set_options(false, true));
    wait_until("controller opted in", || h.lock().clip_limit == Restriction::None);
    assert!(!ctrl.send_clipboard("等待被控端授权"));
    assert!(h.lock().authorize_clipboard(true));
    wait_until("LAN clipboard enabled", || ctrl.status().clip_perm == 1);
    exchange_clipboard(&h, &ctrl);
    assert!(ctrl.set_options(false, false));
    wait_until("LAN clipboard disabled", || !h.lock().clipboard && ctrl.status().clip_perm == 0);
    assert!(h.lock().incoming.is_none());
    assert!(!ctrl.send_clipboard("已关闭"));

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
    exchange_clipboard(&h, &ctrl);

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

fn exchange_clipboard(h: &Host, ctrl: &CtrlSession) {
    assert!(ctrl.send_clipboard("你好 KaihongOS"));
    wait_until("host got clipboard", || h.lock().incoming.is_some());
    assert_eq!(h.lock().incoming.as_deref().map(String::as_str), Some("你好 KaihongOS"));

    h.lock().outgoing = Some(Zeroizing::new("来自被控端".into()));
    h.tx_cv.notify_one();
    wait_until("ctrl got clipboard", || ctrl.status().text == 1);
    assert_eq!(
        ctrl.take_incoming_text().as_deref().map(String::as_str),
        Some("来自被控端")
    );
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
        st.queue_cfg = Default::default();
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

#[test]
fn controller_perf_snapshot_v1_validates_abi_and_tracks_queue() {
    use crate::{
        ctrl_ffi::{ctrl_perf_snapshot, CtrlPerfSnapshotV1},
        perf::PERF_SNAPSHOT_VERSION,
    };
    let mut bad = CtrlPerfSnapshotV1 {
        version: 0,
        struct_size: std::mem::size_of::<CtrlPerfSnapshotV1>() as u32,
        ..Default::default()
    };
    assert!(!unsafe { ctrl_perf_snapshot(&mut bad, false) });
    bad.version = PERF_SNAPSHOT_VERSION;
    bad.struct_size = 8;
    assert!(!unsafe { ctrl_perf_snapshot(&mut bad, false) });
    assert!(!unsafe { ctrl_perf_snapshot(std::ptr::null_mut(), false) });

    let mut ok = CtrlPerfSnapshotV1 {
        version: PERF_SNAPSHOT_VERSION,
        struct_size: std::mem::size_of::<CtrlPerfSnapshotV1>() as u32,
        ..Default::default()
    };
    assert!(unsafe { ctrl_perf_snapshot(&mut ok, true) });
    assert_eq!(ok.rx_in, 0);

    // Direct queue accounting checks for rx_in, rx_accepted, queued_bytes, wait_key_drop.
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
    {
        let mut st = ctrl.lock();
        st.queue_cfg = Default::default();
        st.video_queue.clear();
        st.perf = Default::default();
        st.need_keyframe = true;
        assert!(!st.push_video(vec![1; 10], CtrlCodec::H264, false));
        assert_eq!(st.perf.rx_in, 1);
        assert_eq!(st.perf.rx_bytes, 10);
        assert_eq!(st.perf.wait_key_drop, 1);
        assert_eq!(st.perf.rx_accepted, 0);
        assert_eq!(st.perf.queued_bytes, 0);
        st.push_video(vec![2; 25], CtrlCodec::H264, true);
        assert_eq!(st.perf.rx_in, 2);
        assert_eq!(st.perf.rx_accepted, 1);
        assert_eq!(st.perf.queued_bytes, 25);
        st.video_queue.clear();
        st.perf.queued_bytes = 0;
    }
    ctrl.disconnect();
    assert_eq!(server.join().unwrap(), Ok(()));
}

fn make_queue_test_state(cfg: crate::controller::QueueAgeConfig) -> crate::controller::CtrlState {
    use crate::controller::{CtrlPerf, CtrlState};
    use std::collections::VecDeque;
    CtrlState {
        phase: CtrlPhase::Streaming,
        error: CtrlFailure::None,
        codec: CtrlCodec::Undecided,
        encrypted: false,
        kx_version: -1,
        relay: false,
        width: 1280,
        height: 720,
        origin_x: 0,
        origin_y: 0,
        peer_label: String::new(),
        rx: 0,
        dropped: 0,
        tx: 0,
        video_bytes: 0,
        rtt_ms: -1,
        kb_perm: 1,
        clip_perm: 0,
        read_only: false,
        clipboard: false,
        incoming: None,
        text_skipped: false,
        password: Zeroizing::new(String::new()),
        queue_cfg: cfg,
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
    }
}

fn h264_sps_pps_idr(extra: usize) -> Vec<u8> {
    let mut v = vec![
        0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1e, // SPS (type 7)
        0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80, // PPS (type 8)
        0, 0, 0, 1, 0x65, 0x88, // IDR (type 5)
    ];
    v.resize(v.len() + extra, 0xAA);
    v
}

fn h264_idr_only(extra: usize) -> Vec<u8> {
    let mut v = vec![0, 0, 0, 1, 0x65, 0x88]; // IDR (type 5) without SPS/PPS
    v.resize(v.len() + extra, 0xBB);
    v
}

fn h264_p_frame(extra: usize) -> Vec<u8> {
    let mut v = vec![0, 0, 0, 1, 0x41, 0x9a]; // non-IDR slice (type 1)
    v.resize(v.len() + extra, 0xCC);
    v
}

#[test]
fn queue_age_default_config_is_off_and_preserves_legacy_caps() {
    use crate::controller::QueueAgeConfig;
    let cfg = QueueAgeConfig::default();
    assert!(!cfg.enabled);
    assert_eq!(cfg.soft_ms, 33);
    assert_eq!(cfg.hard_ms, 80);
    assert_eq!(cfg.max_bytes, 16 * 1024 * 1024);
    assert_eq!(cfg.refresh_cooldown_ms, 250);
    assert_eq!(cfg.refresh_retry_ms, 500);

    let mut st = make_queue_test_state(cfg);
    let t0 = Instant::now();
    // Even aged 500 ms, legacy mode does not mark stale or drop by age.
    st.push_video_at(h264_p_frame(10), CtrlCodec::H264, false, t0);
    for i in 1..10 {
        st.push_video_at(h264_p_frame(10), CtrlCodec::H264, false, t0 + Duration::from_millis(i * 5));
    }
    assert!(!st.refresh_pending);
    assert!(st.push_video_at(h264_p_frame(10), CtrlCodec::H264, false, t0 + Duration::from_millis(500)));
    assert!(st.refresh_pending);
    let (pkt, _) = st.pop_video_state_at(t0 + Duration::from_millis(500));
    let pkt = pkt.unwrap();
    assert!(!pkt.stale);
    assert_eq!(st.perf.drop_expired, 0);

    // Fill past 32-frame hard fallback cap -> clears and sets need_keyframe.
    for _ in 0..22 {
        st.push_video_at(h264_p_frame(10), CtrlCodec::H264, false, t0 + Duration::from_millis(510));
    }
    assert_eq!(st.video_queue.len(), 32);
    st.push_video_at(h264_p_frame(10), CtrlCodec::H264, false, t0 + Duration::from_millis(520));
    assert!(st.need_keyframe);
    assert_eq!(st.video_queue.len(), 0);
    assert_eq!(st.perf.queued_bytes, 0);
}

#[test]
fn queue_age_soft_threshold_marks_stale_and_preserves_chain() {
    use crate::controller::QueueAgeConfig;
    let cfg = QueueAgeConfig {
        enabled: true,
        ..Default::default()
    };
    let mut st = make_queue_test_state(cfg);
    let t0 = Instant::now();
    let p0 = h264_p_frame(100);
    let p1 = h264_p_frame(100);
    let p2 = h264_p_frame(100);
    st.push_video_at(p0.clone(), CtrlCodec::H264, false, t0);
    st.push_video_at(p1.clone(), CtrlCodec::H264, false, t0 + Duration::from_millis(20));
    // At t0 + 33 ms: p0 is >= soft_ms (33), p1 is 13 ms (fresh).
    st.push_video_at(p2.clone(), CtrlCodec::H264, false, t0 + Duration::from_millis(33));
    assert_eq!(st.video_queue.len(), 3);
    assert!(st.video_queue[0].stale);
    assert!(!st.video_queue[1].stale);
    assert!(!st.video_queue[2].stale);
    assert_eq!(st.perf.drop_expired, 0);

    let (popped, notify) = st.pop_video_state_at(t0 + Duration::from_millis(33));
    assert!(!notify);
    let popped = popped.unwrap();
    assert!(popped.stale);
    assert_eq!(popped.data, p0);

    // At t0 + 53 ms: p1 becomes stale on pop, p2 is still fresh (20 ms).
    let (popped2, _) = st.pop_video_state_at(t0 + Duration::from_millis(53));
    assert!(popped2.unwrap().stale);
    let (popped3, _) = st.pop_video_state_at(t0 + Duration::from_millis(53));
    assert!(!popped3.unwrap().stale);
    assert_eq!(st.perf.queued_bytes, 0);
}

#[test]
fn queue_age_hard_threshold_sync_point_fast_forward_and_clear() {
    use crate::controller::QueueAgeConfig;
    let cfg = QueueAgeConfig {
        enabled: true,
        ..Default::default()
    };
    let t0 = Instant::now();

    // 1a) Pop-time hard-threshold prefix fast-forward with H.264 IDR + in-band SPS/PPS.
    // Push only 1 P-frame before sync so push_video_at does not eagerly clear via len >= 2.
    {
        let mut st = make_queue_test_state(cfg);
        st.push_video_at(h264_p_frame(50), CtrlCodec::H264, false, t0);
        let sync = h264_sps_pps_idr(50);
        let tail = h264_p_frame(40);
        st.push_video_at(sync.clone(), CtrlCodec::H264, true, t0 + Duration::from_millis(60));
        st.push_video_at(tail.clone(), CtrlCodec::H264, false, t0 + Duration::from_millis(70));
        // At t0 + 80 ms, front is expired (>= 80 ms), sync is fresh (20 ms).
        let (pkt, notify) = st.pop_video_state_at(t0 + Duration::from_millis(80));
        assert!(!notify);
        let pkt = pkt.unwrap();
        assert_eq!(pkt.data, sync);
        assert!(!pkt.stale);
        assert!(st.decoder_has_csd);
        assert_eq!(st.video_queue.len(), 1);
        assert_eq!(st.perf.queued_bytes, tail.len() as u64);
        assert_eq!(st.perf.drop_expired, 1);
        assert_eq!(st.dropped, 1);
        assert!(!st.need_keyframe);
    }

    // 1b) Eager sync fast-forward on push_video_at when len >= 2 and front is not expired.
    {
        let mut st = make_queue_test_state(cfg);
        st.push_video_at(h264_p_frame(50), CtrlCodec::H264, false, t0);
        st.push_video_at(h264_p_frame(50), CtrlCodec::H264, false, t0 + Duration::from_millis(10));
        let sync = h264_sps_pps_idr(50);
        let tail = h264_p_frame(40);
        st.push_video_at(sync.clone(), CtrlCodec::H264, true, t0 + Duration::from_millis(60));
        st.push_video_at(tail.clone(), CtrlCodec::H264, false, t0 + Duration::from_millis(70));
        assert_eq!(st.dropped, 2);
        assert_eq!(st.perf.drop_expired, 0);
        let (pkt, notify) = st.pop_video_state_at(t0 + Duration::from_millis(80));
        assert!(!notify);
        let pkt = pkt.unwrap();
        assert_eq!(pkt.data, sync);
        assert!(!pkt.stale);
        assert_eq!(st.video_queue.len(), 1);
        assert_eq!(st.perf.queued_bytes, tail.len() as u64);
    }

    // 2) H.264 IDR without SPS/PPS rejected as sync when decoder_has_csd == false -> clears.
    {
        let mut st = make_queue_test_state(cfg);
        st.decoder_has_csd = false;
        st.push_video_at(h264_p_frame(50), CtrlCodec::H264, false, t0);
        st.push_video_at(h264_idr_only(50), CtrlCodec::H264, true, t0 + Duration::from_millis(60));
        let (pkt, notify) = st.pop_video_state_at(t0 + Duration::from_millis(80));
        assert!(pkt.is_none());
        assert!(notify);
        assert!(st.need_keyframe);
        assert!(st.refresh_pending);
        assert_eq!(st.video_queue.len(), 0);
        assert_eq!(st.perf.queued_bytes, 0);
        assert_eq!(st.perf.drop_expired, 2);

        // Predictive frame rejected while need_keyframe is set.
        assert!(!st.push_video_at(h264_p_frame(50), CtrlCodec::H264, false, t0 + Duration::from_millis(85)));
        assert_eq!(st.perf.wait_key_drop, 1);
        // IDR-only still rejected without CSD.
        assert!(!st.push_video_at(h264_idr_only(50), CtrlCodec::H264, true, t0 + Duration::from_millis(86)));
        assert!(st.need_keyframe);
        // IDR+SPS+PPS recovers!
        st.push_video_at(h264_sps_pps_idr(50), CtrlCodec::H264, true, t0 + Duration::from_millis(90));
        assert!(!st.need_keyframe);
        assert!(!st.refresh_pending);
        assert_eq!(st.last_recovered_at, Some(t0 + Duration::from_millis(90)));
        assert_eq!(st.video_queue.len(), 1);
    }

    // 3) H.264 IDR without SPS/PPS IS kept when decoder_has_csd == true.
    {
        let mut st = make_queue_test_state(cfg);
        st.decoder_has_csd = true;
        st.push_video_at(h264_p_frame(50), CtrlCodec::H264, false, t0);
        let idr = h264_idr_only(50);
        st.push_video_at(idr.clone(), CtrlCodec::H264, true, t0 + Duration::from_millis(60));
        let (pkt, notify) = st.pop_video_state_at(t0 + Duration::from_millis(80));
        assert!(!notify);
        assert_eq!(pkt.unwrap().data, idr);
        assert!(!st.need_keyframe);
    }

    // 4) VP8 keyframe IS kept on hard threshold without H.264 CSD.
    {
        let mut st = make_queue_test_state(cfg);
        st.push_video_at(vec![1; 32], CtrlCodec::Vp8, false, t0);
        let vp8_key = vec![2; 48];
        st.push_video_at(vp8_key.clone(), CtrlCodec::Vp8, true, t0 + Duration::from_millis(60));
        let (pkt, notify) = st.pop_video_state_at(t0 + Duration::from_millis(80));
        assert!(!notify);
        assert_eq!(pkt.unwrap().data, vp8_key);
        assert!(!st.need_keyframe);
    }
}

#[test]
fn queue_age_byte_budget_and_single_oversized_keyframe_and_telemetry() {
    use crate::controller::QueueAgeConfig;
    let t0 = Instant::now();

    // 1) Default 16 MiB budget across multiple frames (each <= MAX_FRAME = 8 MiB).
    {
        let cfg = QueueAgeConfig {
            enabled: true,
            ..Default::default()
        };
        let mut st = make_queue_test_state(cfg);
        let six_mib = 6 * 1024 * 1024;
        st.push_video_at(h264_p_frame(six_mib - 6), CtrlCodec::H264, false, t0);
        st.push_video_at(
            h264_p_frame(six_mib - 6),
            CtrlCodec::H264,
            false,
            t0 + Duration::from_millis(10),
        );
        assert_eq!(st.perf.queued_bytes, (2 * six_mib) as u64);
        assert_eq!(st.video_bytes, (2 * six_mib) as u64);
        assert_eq!(st.perf.max_queued_bytes, (2 * six_mib) as u64);

        // 3rd 6 MiB P-frame pushes total to 18 MiB > 16 MiB with no sync point -> clear.
        assert!(st.push_video_at(
            h264_p_frame(six_mib - 6),
            CtrlCodec::H264,
            false,
            t0 + Duration::from_millis(20),
        ));
        assert!(st.need_keyframe);
        assert_eq!(st.video_queue.len(), 0);
        assert_eq!(st.perf.queued_bytes, 0);
        assert_eq!(st.perf.max_queued_bytes, (2 * six_mib) as u64);
        assert_eq!(st.video_bytes, (2 * six_mib) as u64); // distinct from queued_bytes
        assert_eq!(st.perf.max_oldest_us, 20_000);
        assert_eq!(st.perf.drop_expired, 2);
    }

    // 2) Single legitimate oversized keyframe allowed after fast-forward/clear and poppable.
    {
        let cfg = QueueAgeConfig {
            enabled: true,
            max_bytes: 1024,
            ..Default::default()
        };
        let mut st = make_queue_test_state(cfg);
        st.push_video_at(h264_p_frame(600 - 6), CtrlCodec::H264, false, t0);
        assert!(st.push_video_at(
            h264_p_frame(600 - 6),
            CtrlCodec::H264,
            false,
            t0 + Duration::from_millis(5),
        ));
        assert!(st.need_keyframe);
        assert!(st.allow_oversized_key_once);

        let large_key = h264_sps_pps_idr(4096);
        let large_len = large_key.len() as u64;
        assert!(large_len > 1024);
        st.push_video_at(large_key.clone(), CtrlCodec::H264, true, t0 + Duration::from_millis(10));
        assert!(!st.need_keyframe);
        assert!(!st.allow_oversized_key_once);
        assert_eq!(st.video_queue.len(), 1);
        assert_eq!(st.perf.queued_bytes, large_len);
        assert_eq!(st.perf.max_queued_bytes, large_len);

        // Pop succeeds while fresh despite exceeding max_bytes.
        let (pkt, notify) = st.pop_video_state_at(t0 + Duration::from_millis(15));
        assert!(!notify);
        assert_eq!(pkt.unwrap().data, large_key);
        assert_eq!(st.perf.queued_bytes, 0);
        assert_eq!(st.perf.max_queued_bytes, large_len);
        assert_eq!(st.perf.max_oldest_us, 5_000);
    }

    // 3) Codec/resolution reset clears queued_bytes, need_keyframe, decoder_has_csd, retry state.
    {
        let cfg = QueueAgeConfig {
            enabled: true,
            ..Default::default()
        };
        let mut st = make_queue_test_state(cfg);
        st.decoder_has_csd = true;
        st.need_keyframe = true;
        st.refresh_pending = true;
        st.refresh_retry_due_at = Some(t0 + Duration::from_millis(500));
        st.last_refresh_enqueued_at = Some(t0);
        let gen0 = st.queue_gen;
        st.push_video_at(h264_sps_pps_idr(100), CtrlCodec::H264, true, t0);
        assert!(st.perf.queued_bytes > 0);
        // Push VP8 frame triggers codec-change reset.
        st.push_video_at(vec![9; 50], CtrlCodec::Vp8, true, t0 + Duration::from_millis(10));
        assert_eq!(st.codec, CtrlCodec::Vp8);
        assert_eq!(st.queue_gen, gen0 + 1);
        assert!(!st.decoder_has_csd);
        assert!(!st.need_keyframe);
        assert!(!st.refresh_pending);
        assert!(st.refresh_retry_due_at.is_none());
        assert_eq!(st.perf.queued_bytes, 50);

        st.reset_queue_state();
        assert_eq!(st.queue_gen, gen0 + 2);
        assert_eq!(st.perf.queued_bytes, 0);
        assert!(st.video_queue.is_empty());
    }
}

#[test]
fn enqueue_after_bool_refresh_cooldown_retry_and_cancel() {
    use crate::controller::QueueAgeConfig;
    let cfg = QueueAgeConfig {
        enabled: true,
        refresh_cooldown_ms: 250,
        refresh_retry_ms: 500,
        ..Default::default()
    };
    let mut st = make_queue_test_state(cfg);
    let t0 = Instant::now();

    // Fill outgoing queue to capacity (128).
    for _ in 0..128 {
        assert!(st.enqueue_after(Duration::ZERO, Body::Misc(m::Misc::new())));
    }
    assert!(!st.enqueue_after(Duration::ZERO, Body::Misc(m::Misc::new())));

    // Refresh must fail cleanly and NOT set refresh_pending.
    assert!(!st.enqueue_refresh_at(t0, false));
    assert!(!st.refresh_pending);
    assert_eq!(st.perf.refresh_rejected, 1);
    assert_eq!(st.perf.refresh_queued, 0);
    assert!(st.last_refresh_enqueued_at.is_none());

    // Key-up release still gets through by evicting a coalescible mouse move.
    st.outgoing.pop_front();
    assert!(st.enqueue_after(
        Duration::ZERO,
        Body::MouseEvent(m::MouseEvent {
            mask: 0,
            x: 1,
            y: 2,
            ..Default::default()
        }),
    ));
    let mut key_up = m::KeyEvent::new();
    key_up.down = false;
    key_up.press = false;
    key_up.set_chr(b'a' as u32);
    assert!(st.enqueue_after(Duration::ZERO, Body::KeyEvent(key_up)));
    assert_eq!(st.outgoing.len(), 128);

    // Drain outgoing and verify refresh succeeds + cooldown (250 ms) + single retry (500 ms).
    st.outgoing.clear();
    assert!(st.enqueue_refresh_at(t0, false));
    assert!(st.refresh_pending);
    assert_eq!(st.perf.refresh_queued, 1);
    assert_eq!(st.last_refresh_enqueued_at, Some(t0));
    assert_eq!(st.refresh_retry_due_at, Some(t0 + Duration::from_millis(500)));

    // Within 250 ms cooldown: normal request suppressed without inflating refresh_rejected.
    assert!(!st.enqueue_refresh_at(t0 + Duration::from_millis(249), false));
    assert_eq!(st.perf.refresh_queued, 1);
    assert_eq!(st.perf.refresh_rejected, 1);

    // Retry before 500 ms does not fire.
    assert!(!st.poll_refresh_retry_at(t0 + Duration::from_millis(499)));
    assert_eq!(st.perf.refresh_queued, 1);

    // Retry at 500 ms fires once.
    assert!(st.poll_refresh_retry_at(t0 + Duration::from_millis(500)));
    assert_eq!(st.perf.refresh_queued, 2);
    assert!(st.refresh_retried);
    assert!(st.refresh_retry_due_at.is_none());

    // Subsequent retry does not fire again.
    assert!(!st.poll_refresh_retry_at(t0 + Duration::from_millis(1000)));
    assert_eq!(st.perf.refresh_queued, 2);

    // Reset cancels pending retry.
    assert!(st.enqueue_refresh_at(t0 + Duration::from_millis(1000), false));
    assert!(st.refresh_pending);
    assert!(st.refresh_retry_due_at.is_some());
    st.reset_queue_state();
    assert!(!st.refresh_pending);
    assert!(st.refresh_retry_due_at.is_none());
    assert!(!st.poll_refresh_retry_at(t0 + Duration::from_millis(2000)));
}

#[test]
fn queue_age_build_defaults_match_cargo_feature() {
    use crate::controller::QueueAgeConfig;
    assert!(!QueueAgeConfig::default().enabled);
    assert_eq!(
        QueueAgeConfig::from_build_defaults().enabled,
        cfg!(feature = "queue-age-policy")
    );
}
