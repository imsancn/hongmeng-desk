// SPDX-License-Identifier: AGPL-3.0-only
// No N-API, OS capture or input calls. The stream fixture uses loopback and synthetic data only.
use crate::{
    crypto,
    host::{Codec, Failure, Host, Identity, Phase, Restriction, INVITE},
    input::Input,
    network::Mode,
    protocol,
    transport::{Channel, IN_LIMIT},
    wire::message::{self as m, message::Union as Body, supported_decoding::PreferCodec},
};
use bytes::Bytes;
use std::{
    net::{TcpListener, TcpStream},
    sync::Arc,
    thread,
    time::{Duration, Instant},
};

fn host(pinned: bool) -> Host {
    let mode = Mode::parse(i32::from(pinned), "127.0.0.1", "", "").unwrap();
    let h = Host::new(mode, Identity::from_record(&[29; 52]), 640, 360, false).unwrap();
    h.lock().transition(Phase::Waiting);
    h
}

fn login(vp8: i32, avc: i32, prefer: PreferCodec) -> m::LoginRequest {
    let d = m::SupportedDecoding {
        ability_h264: avc,
        ability_vp8: vp8,
        prefer: prefer.into(),
        ..Default::default()
    };
    let o = m::OptionMessage {
        supported_decoding: Some(d).into(),
        ..Default::default()
    };
    m::LoginRequest {
        option: Some(o).into(),
        my_id: "viewer-21".into(),
        ..Default::default()
    }
}

#[test]
fn codec_negotiation_respects_abilities_and_local_override() {
    let both = login(1, 1, PreferCodec::Auto);
    assert_eq!(protocol::negotiate(&both, false), Ok(Codec::H264));
    assert_eq!(protocol::negotiate(&both, true), Ok(Codec::Vp8));
    assert_eq!(
        protocol::negotiate(&login(1, 1, PreferCodec::VP8), false),
        Ok(Codec::Vp8)
    );
    assert_eq!(
        protocol::negotiate(&login(0, 1, PreferCodec::Auto), true),
        Err(Failure::Codec)
    );
    assert_eq!(
        protocol::negotiate(&login(0, 0, PreferCodec::H264), false),
        Err(Failure::Codec)
    );
}

#[test]
fn expired_code_cannot_be_revived_and_closed_invites_stay_closed() {
    let h = host(false);
    assert!(h.rotate());
    assert_eq!(h.lock().password.len(), 6);
    h.lock().since = Instant::now() - INVITE;
    assert!(!h.rotate());
    assert_eq!(h.check(), Err(Failure::Expired));
    h.finish(Failure::Expired);
    h.finish(Failure::None);
    assert!(h.lock().password.is_empty());
    assert_eq!(h.lock().error, Failure::Expired);
    assert!(!h.approve());
}

#[test]
fn capture_needs_consent_then_os_start_then_matching_keyframe() {
    let h = host(false);
    let submit = |key| h.submit(Codec::Vp8, &[1], 10, key);
    h.capture_started();
    assert!(!h.approve());
    assert!(!submit(true));
    {
        let mut s = h.lock();
        s.transition(Phase::Pending);
        s.codec = Codec::Vp8;
    }
    assert!(h.approve());
    assert!(!submit(true));
    h.capture_started();
    assert!(!h.submit(Codec::H264, &[1], 10, true));
    assert!(!submit(false));
    assert!(submit(true));
    assert_eq!(h.lock().phase, Phase::Sharing);
    assert!(!h.lock().set_input(true));
    h.lock().sent = 1;
    assert!(h.lock().set_input(true));
    assert!(!h.lock().set_clipboard(true));
    h.finish(Failure::Disconnected);
    let s = h.lock();
    assert!(!s.os_capture && s.frames.is_empty() && !s.input.enabled);
}

#[test]
fn dropping_dependent_frames_requires_another_keyframe() {
    let h = host(false);
    {
        let mut s = h.lock();
        s.transition(Phase::Pending);
        s.codec = Codec::H264;
    }
    assert!(h.approve());
    h.capture_started();
    for (pts, key, accepted) in [
        (0, true, true),
        (1, false, true),
        (2, false, false),
        (3, false, false),
    ] {
        assert_eq!(h.submit(Codec::H264, &[1], pts, key), accepted);
    }
    assert!(h.lock().key_needed);
    assert!(h.lock().frames.is_empty());
    assert_eq!(h.lock().dropped, 4);
    assert!(h.submit(Codec::H264, &[1], 4, true));
    assert_eq!(h.lock().frames.front().unwrap().pts, 4);
}

#[test]
fn host_perf_snapshot_v1_validates_abi_and_counts_post_write() {
    use crate::{
        ffi::{hm_perf_snapshot, HostPerfSnapshotV1},
        perf::PERF_SNAPSHOT_VERSION,
    };
    let mut bad = HostPerfSnapshotV1 {
        version: 99,
        struct_size: std::mem::size_of::<HostPerfSnapshotV1>() as u32,
        ..Default::default()
    };
    assert!(!unsafe { hm_perf_snapshot(&mut bad, false) });
    bad.version = PERF_SNAPSHOT_VERSION;
    bad.struct_size = 4;
    assert!(!unsafe { hm_perf_snapshot(&mut bad, false) });
    assert!(!unsafe { hm_perf_snapshot(std::ptr::null_mut(), false) });

    let mut ok = HostPerfSnapshotV1 {
        version: PERF_SNAPSHOT_VERSION,
        struct_size: std::mem::size_of::<HostPerfSnapshotV1>() as u32,
        ..Default::default()
    };
    assert!(unsafe { hm_perf_snapshot(&mut ok, true) });
    assert_eq!(ok.tx_ok, 0);
    assert_eq!(ok.unauthorized_tx, 0);

    // Verify submit counts admitted vs rejected accurately before network write.
    let h = host(false);
    assert!(!h.submit(Codec::Vp8, &[1], 0, true)); // not approved
    assert_eq!(h.lock().perf.tx_rejected, 1);
    assert_eq!(h.lock().perf.tx_admitted, 0);
    assert_eq!(h.lock().perf.tx_ok, 0);
    {
        let mut s = h.lock();
        s.transition(Phase::Pending);
        s.codec = Codec::Vp8;
    }
    assert!(h.approve());
    h.capture_started();
    assert!(h.submit(Codec::Vp8, &[1, 2, 3], 1, true));
    assert_eq!(h.lock().perf.tx_admitted, 1);
    assert_eq!(h.lock().perf.tx_ok, 0); // still queued, not written yet
}

#[test]
fn input_is_opt_in_bounded_and_can_release_an_outside_drag() {
    let mut input = Input::default();
    let mouse = |mask, x, y| m::MouseEvent {
        mask,
        x,
        y,
        ..Default::default()
    };
    input.mouse(mouse(0, 100, 100), 640, 360);
    assert!(input.pop().is_none());
    input.set_enabled(true);
    input.mouse(mouse(0, 100, 100), 640, 360);
    input.mouse(mouse(0, 130, 110), 640, 360);
    input.mouse(mouse(9, 0, 0), 640, 360);
    input.mouse(mouse(10, 960, 361), 640, 360);
    assert_eq!(input.pop().unwrap().x, 130);
    assert_eq!(input.pop().unwrap().kind, 2);
    assert_eq!(input.pop().unwrap().kind, 3);
    assert!(input.pop().is_none());
    for _ in 0..129 {
        input.mouse(mouse(3, 0, 1), 640, 360);
    }
    assert!(input.overflow && !input.enabled && input.pop().is_none());
}

#[test]
fn x11_position_keys_are_not_ascii_and_modifiers_are_released() {
    let mut input = Input::default();
    input.set_enabled(true);
    let event = |code| m::KeyEvent {
        press: true,
        mode: m::KeyboardMode::Map.into(),
        union: Some(m::key_event::Union::Chr(code)),
        ..Default::default()
    };
    input.key(event(15)); // 6 in X11
    input.key(event(10)); // 1 in X11
    let mut ctrl_c = event(54);
    ctrl_c.modifiers.push(m::ControlKey::Control.into());
    input.key(ctrl_c);
    let mut events = Vec::new();
    while let Some(e) = input.pop() {
        events.push((e.kind, e.code));
    }
    assert_eq!(
        events,
        [
            (5, 2006),
            (6, 2006),
            (5, 2001),
            (6, 2001),
            (5, 2072),
            (5, 2019),
            (6, 2019),
            (6, 2072)
        ]
    );
}

fn next(ch: &mut Channel) -> Body {
    let end = Instant::now() + Duration::from_secs(3);
    loop {
        assert!(
            Instant::now() < end,
            "timeout waiting for a fixture message"
        );
        if let Some(msg) = ch.read::<m::Message>().unwrap() {
            match msg.union.unwrap() {
                Body::TestDelay(t) => ch.write(Body::TestDelay(t)).unwrap(),
                msg => return msg,
            }
        }
    }
}

fn wait_until(condition: impl Fn() -> bool) {
    let end = Instant::now() + Duration::from_secs(3);
    while !condition() {
        assert!(Instant::now() < end, "timeout waiting for the host worker");
        thread::sleep(Duration::from_millis(2));
    }
}

#[test]
fn encrypted_session_needs_local_approval_and_stops_on_peer_close() {
    let h = Arc::new(host(true));
    let server = Arc::clone(&h);
    let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let socket = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
    let (stream, _) = listener.accept().unwrap();
    drop(listener);
    let worker = thread::spawn(move || {
        let result = protocol::serve(&server, stream, "loopback".into());
        server.finish(result.err().unwrap_or(Failure::None));
        result
    });
    let mut client = Channel::new(socket, IN_LIMIT).unwrap();
    let Body::SignedId(signed) = next(&mut client) else {
        panic!("missing signed identity")
    };
    let (id, pk, _, version) = crypto::decode_id_pk(&signed.id, &h.identity.pk).unwrap();
    assert_eq!(id, h.identity.id);
    assert_eq!(version, 1);
    let (viewer_pk, sealed, key) = crypto::create_symmetric_key_msg(&pk).unwrap();
    client
        .write(Body::PublicKey(m::PublicKey {
            asymmetric_value: Bytes::copy_from_slice(&viewer_pk),
            symmetric_value: sealed.into(),
            kx_version: 1,
            ..Default::default()
        }))
        .unwrap();
    client.cipher = Some(
        crypto::StreamCipher::new_split(
            key,
            true,
            &crypto::KxTranscript {
                initiator_pk: &viewer_pk,
                responder_pk: &pk,
                advertised: version,
                picked: 1,
            },
        )
        .unwrap(),
    );
    let Body::Hash(challenge) = next(&mut client) else {
        panic!("missing challenge")
    };
    let mut request = login(1, 0, PreferCodec::VP8);
    request.password =
        crypto::hash_password(&h.lock().password, &challenge.salt, &challenge.challenge).into();
    client.write(Body::LoginRequest(request)).unwrap();
    let Body::LoginResponse(wait) = next(&mut client) else {
        panic!("missing consent prompt")
    };
    assert_eq!(wait.error(), "No Password Access");
    assert!(h.lock().password.is_empty());
    assert!(!h.lock().set_clipboard(true));
    assert!(h.approve());
    h.capture_started();
    assert!(h.submit(Codec::Vp8, b"fixture", 35, true));
    let Body::LoginResponse(accepted) = next(&mut client) else {
        panic!("missing peer details")
    };
    assert!(accepted.has_peer_info());
    loop {
        match next(&mut client) {
            Body::Misc(misc) => assert!(!misc.permission_info().enabled),
            Body::VideoFrame(frame) => {
                assert_eq!(frame.vp8s().frames[0].data.as_ref(), b"fixture");
                break;
            }
            _ => panic!("unexpected server message"),
        }
    }
    wait_until(|| h.lock().sent == 1);
    assert!(h.lock().set_clipboard(true));
    assert!(h.lock().set_input(true));
    client
        .write(Body::Clipboard(m::Clipboard {
            content: Bytes::copy_from_slice("协助".as_bytes()),
            format: m::ClipboardFormat::Text.into(),
            ..Default::default()
        }))
        .unwrap();
    wait_until(|| h.lock().incoming.is_some());
    let mut opt = m::Misc::new();
    opt.set_option(m::OptionMessage {
        disable_keyboard: m::option_message::BoolOption::Yes.into(),
        disable_clipboard: m::option_message::BoolOption::Yes.into(),
        ..Default::default()
    });
    client.write(Body::Misc(opt)).unwrap();
    wait_until(|| h.lock().clip_limit == Restriction::Peer);
    {
        let s = h.lock();
        assert!(!s.input.enabled && !s.clipboard && s.incoming.is_none());
    }
    let mut close = m::Misc::new();
    close.set_close_reason("done".into());
    client.write(Body::Misc(close)).unwrap();
    assert_eq!(worker.join().unwrap(), Ok(()));
    assert_eq!(h.lock().phase, Phase::Ended);
}
