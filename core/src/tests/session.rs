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
    let original = h.lock().password.clone();
    assert_eq!(original.len(), 6);
    assert!(original.bytes().all(|byte| byte.is_ascii_digit()));
    assert!(h.rotate());
    let replacement = h.lock().password.clone();
    assert_eq!(replacement.len(), 6);
    assert!(replacement.bytes().all(|byte| byte.is_ascii_digit()));
    assert!(replacement != original);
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
    assert!(!h.lock().set_clipboard(true));
    h.lock().sent = 1;
    assert!(h.lock().set_input(true));
    assert!(h.lock().set_clipboard(true));
    h.finish(Failure::Disconnected);
    let s = h.lock();
    assert!(!s.os_capture && s.frames.is_empty() && !s.input.enabled);
    assert!(!s.clipboard);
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
    assert_eq!(h.lock().perf.tx_attempts, 0);
    assert_eq!(h.lock().perf.tx_ok, 0); // still queued, not written yet
}

#[test]
fn mock_sink_tracks_tx_attempts_ok_write_error_and_unauthorized_tx() {
    use crate::{
        host::Frame,
        protocol::{verify_and_write_video, VideoFrameSink},
        wire::message::message::Union as Body,
    };
    use std::io;

    struct MockVideoSink {
        encrypted: bool,
        fail_write: bool,
        written: Vec<Vec<u8>>,
    }

    impl VideoFrameSink for MockVideoSink {
        fn is_encrypted(&self) -> bool {
            self.encrypted
        }

        fn write_body(&mut self, body: Body) -> io::Result<()> {
            if self.fail_write {
                return Err(io::Error::new(io::ErrorKind::BrokenPipe, "mock write fail"));
            }
            if let Body::VideoFrame(vf) = body {
                if let Some(h) = vf.h264s().frames.first() {
                    self.written.push(h.data.to_vec());
                } else if let Some(v) = vf.vp8s().frames.first() {
                    self.written.push(v.data.to_vec());
                }
            }
            Ok(())
        }
    }

    // 1. Positive unauthorized_tx case: unapproved host rejects submit_tagged with zero output.
    let h_unauth = host(true);
    let epoch0 = h_unauth.lock().perf.epoch;
    assert!(!h_unauth.submit_tagged(Codec::H264, b"CARD-UNAUTH", 1, true, 1, epoch0));
    assert_eq!(h_unauth.lock().perf.unauthorized_tx, 1);
    assert_eq!(h_unauth.lock().perf.tx_admitted, 0);

    // 2. Authorized encrypted session: write failure increments tx_attempts & write_error, NOT tx_ok.
    let h = host(true);
    h.set_capture_gen(7);
    {
        let mut s = h.lock();
        s.transition(Phase::Pending);
        s.codec = Codec::H264;
        s.encrypted = true;
    }
    assert!(h.approve());
    h.capture_started();
    let e1 = h.lock().perf.epoch;

    // Stale epoch rejected before queueing and counted as unauthorized_tx.
    assert!(!h.submit_tagged(Codec::H264, b"CARD-STALE-E0", 1, true, 7, epoch0));
    assert_eq!(h.lock().perf.unauthorized_tx, 1);
    // Stale capture_gen rejected before queueing and counted as unauthorized_tx.
    assert!(!h.submit_tagged(Codec::H264, b"CARD-STALE-G6", 1, true, 6, e1));
    assert_eq!(h.lock().perf.unauthorized_tx, 2);

    // Valid frame admitted, then write fails.
    assert!(h.submit_tagged(Codec::H264, b"CARD-FAIL-WRITE", 2, true, 7, e1));
    let queued = h.lock().frames.pop_front().unwrap();
    let mut failing_sink = MockVideoSink {
        encrypted: true,
        fail_write: true,
        written: Vec::new(),
    };
    let err = verify_and_write_video(&h, &mut failing_sink, Codec::H264, queued).unwrap_err();
    assert_eq!(err, Failure::Disconnected);
    assert_eq!(h.lock().perf.tx_admitted, 1);
    assert_eq!(h.lock().perf.tx_attempts, 1);
    assert_eq!(h.lock().perf.write_error, 1);
    assert_eq!(h.lock().perf.tx_ok, 0);
    assert!(failing_sink.written.is_empty());

    // 3. Pre-write gate rejects missing cipher on encrypted session with zero bytes written.
    assert!(h.submit_tagged(Codec::H264, b"CARD-NOCIPHER", 3, true, 7, e1));
    let queued_no_cipher = h.lock().frames.pop_front().unwrap();
    let mut plain_sink = MockVideoSink {
        encrypted: false,
        fail_write: false,
        written: Vec::new(),
    };
    assert_eq!(
        verify_and_write_video(&h, &mut plain_sink, Codec::H264, queued_no_cipher),
        Ok(false)
    );
    assert!(plain_sink.written.is_empty());
    assert_eq!(h.lock().perf.unauthorized_tx, 3);
    assert_eq!(h.lock().perf.tx_ok, 0);

    // 4. Pre-write gate rejects a frame whose epoch became stale after enqueue.
    let stale_frame = Frame {
        data: Bytes::from_static(b"CARD-QUEUED-OLD-EPOCH"),
        key: true,
        pts: 4,
        enqueued_at: Instant::now(),
        capture_gen: 7,
        epoch: e1,
    };
    let _e2 = h.lock().advance_epoch();
    let mut ok_sink = MockVideoSink {
        encrypted: true,
        fail_write: false,
        written: Vec::new(),
    };
    assert_eq!(
        verify_and_write_video(&h, &mut ok_sink, Codec::H264, stale_frame),
        Ok(false)
    );
    assert!(ok_sink.written.is_empty());
    assert_eq!(h.lock().perf.unauthorized_tx, 4);
    assert_eq!(h.lock().perf.tx_ok, 0);

    // 5. Authorized write succeeds with exact numbered card bytes.
    let e2 = h.lock().perf.epoch;
    let before_unauth = h.lock().perf.unauthorized_tx;
    assert!(h.submit_tagged(Codec::H264, b"CARD-G7-E2-OK", 5, true, 7, e2));
    let good_frame = h.lock().frames.pop_front().unwrap();
    assert_eq!(
        verify_and_write_video(&h, &mut ok_sink, Codec::H264, good_frame),
        Ok(true)
    );
    assert_eq!(ok_sink.written, vec![b"CARD-G7-E2-OK".to_vec()]);
    assert_eq!(h.lock().perf.tx_attempts, 2);
    assert_eq!(h.lock().perf.tx_ok, 1);
    assert_eq!(h.lock().perf.tx_bytes, b"CARD-G7-E2-OK".len() as u64);
    assert_eq!(h.lock().perf.unauthorized_tx, before_unauth);
}

#[test]
fn host_auth_snapshot_v1_reports_policy_and_epoch_accurately() {
    use crate::{
        ffi::{hm_auth_snapshot, HostAuthSnapshotV1},
        perf::PERF_SNAPSHOT_VERSION,
    };
    let mut bad = HostAuthSnapshotV1 {
        version: 99,
        struct_size: std::mem::size_of::<HostAuthSnapshotV1>() as u32,
        ..Default::default()
    };
    assert!(!unsafe { hm_auth_snapshot(&mut bad) });
    assert!(!unsafe { hm_auth_snapshot(std::ptr::null_mut()) });
    bad.version = PERF_SNAPSHOT_VERSION;
    bad.struct_size = 8;
    assert!(!unsafe { hm_auth_snapshot(&mut bad) });

    let mut ok = HostAuthSnapshotV1 {
        version: PERF_SNAPSHOT_VERSION,
        struct_size: std::mem::size_of::<HostAuthSnapshotV1>() as u32,
        ..Default::default()
    };
    assert!(unsafe { hm_auth_snapshot(&mut ok) });
}

#[test]
fn host_delivers_moves_immediately_and_only_coalesces_a_backlog() {
    let sample = |x| m::MouseEvent {
        x,
        y: 25,
        ..Default::default()
    };
    let mut input = Input::default();
    input.set_enabled(true);
    for x in 0..250 {
        input.mouse(sample(x), 1920, 1080);
        let item = input.pop_timed().unwrap();
        assert_eq!((item.event.x, item.merged), (x, 0));
    }
    // A slow platform call can span many reports. No further packet is required
    // to deliver the final position and its latency must refer to the new sample.
    for x in 250..1250 {
        input.mouse(sample(x), 1920, 1080);
    }
    let before_last = Instant::now();
    input.mouse(sample(1250), 1920, 1080);
    let tail = input.pop_timed().unwrap();
    assert_eq!((tail.event.x, tail.merged), (1250, 1000));
    assert!(tail.arrived >= before_last);
    assert!(!input.overflow);
    assert!(input.is_empty());
}

#[test]
fn host_flushes_move_before_drag_wheel_key_and_clears_it_on_revoke() {
    let mut input = Input::default();
    let mouse = |mask, x, y| m::MouseEvent {
        mask,
        x,
        y,
        ..Default::default()
    };
    input.set_enabled(true);
    for (mask, kind, buttons) in [(9, 2, 0), (3, 4, 1), (10, 3, 1)] {
        input.mouse(mouse(0, 30, 10), 640, 360);
        input.mouse(mouse(0, 40, 10), 640, 360);
        input.mouse(mouse(mask, 0, i32::from(mask == 3)), 640, 360);
        input.mouse(mouse(0, 50, 10), 640, 360);
        let latest = input.pop().unwrap();
        assert_eq!((latest.kind, latest.x, latest.code), (1, 40, buttons));
        let edge = input.pop().unwrap();
        assert_eq!(edge.kind, kind);
        if kind != 4 {
            assert_eq!(edge.x, 40);
        }
        assert_eq!(input.pop().unwrap().x, 50);
    }
    input.mouse(mouse(0, 60, 10), 640, 360);
    let mut key = m::KeyEvent::new();
    key.down = true;
    key.set_control_key(m::ControlKey::Shift);
    input.key(key);
    input.mouse(mouse(0, 70, 10), 640, 360);
    assert_eq!(input.pop().unwrap().x, 60);
    assert_eq!(input.pop().unwrap().kind, 5);
    assert_eq!(input.pop().unwrap().x, 70);
    input.mouse(mouse(0, 80, 10), 640, 360);
    input.set_enabled(false);
    input.set_enabled(true);
    assert!(input.is_empty());
    input.mouse(mouse(0, 90, 10), 640, 360);
    assert_eq!(input.pop().unwrap().x, 90);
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

fn expect_cursor_update(client: &mut Channel, embedded: bool) {
    let Body::PeerInfo(info) = next(client) else {
        panic!("expected a display update without decoder reset or re-login")
    };
    assert_eq!(info.displays.len(), 1);
    let display = &info.displays[0];
    assert_eq!((display.width, display.height), (640, 360));
    assert_eq!(display.cursor_embedded, embedded);
    if !embedded {
        let Body::CursorData(shape) = next(client) else {
            panic!("the grant must supply a shape for the native desktop cursor")
        };
        assert_eq!(shape, crate::input::desktop_cursor());
    }
}

#[test]
fn desktop_cursor_has_a_visible_hotspot_and_decodes_to_exact_rgba() {
    use std::io::Read;
    let shape = crate::input::desktop_cursor();
    assert!((1..(1 << 53)).contains(&shape.id));
    assert_eq!(
        (shape.width, shape.height, shape.hotx, shape.hoty),
        (32, 32, 2, 2)
    );
    assert!(shape.colors.len() < 1024);
    let mut rgba = Vec::new();
    ruzstd::decoding::StreamingDecoder::new(shape.colors.as_ref())
        .unwrap()
        .read_to_end(&mut rgba)
        .unwrap();
    assert_eq!(rgba.len(), 32 * 32 * 4);
    let pixel = |x: usize, y: usize| &rgba[(y * 32 + x) * 4..][..4];
    assert_eq!(pixel(0, 0), [0, 0, 0, 0]);
    assert_eq!(pixel(2, 2), [17, 17, 17, 255]);
    assert_eq!(pixel(4, 8), [255, 255, 255, 255]);
}

#[test]
fn input_worker_handles_arrival_before_wait_and_stops_on_disconnect() {
    let h = Arc::new(host(false));
    {
        let mut s = h.lock();
        s.input.set_enabled(true);
        s.input.mouse(m::MouseEvent::new(), 640, 360);
    }
    // There was no notification, so only a predicate check can find this event.
    let (tx, rx) = std::sync::mpsc::channel();
    let worker = Arc::clone(&h);
    let handle = thread::spawn(move || {
        assert!(worker.wait_input(Duration::from_secs(10)));
        assert!(worker.lock().input.pop().is_some());
        tx.send(()).unwrap();
        assert!(!worker.wait_input(Duration::from_secs(10)));
        tx.send(()).unwrap();
    });
    rx.recv_timeout(Duration::from_secs(2)).unwrap();
    h.finish(Failure::None);
    rx.recv_timeout(Duration::from_secs(2)).unwrap();
    handle.join().unwrap();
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
    assert!(accepted.peer_info().displays[0].cursor_embedded);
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
    assert!(h.lock().set_input(true));
    h.tx_cv.notify_one();
    let Body::Misc(grant) = next(&mut client) else {
        panic!("expected input grant")
    };
    assert!(grant.permission_info().enabled);
    // Even without a capture callback or another video frame, the grant must
    // immediately switch Windows to its local pointer.
    assert!(!h.show_cursor());
    expect_cursor_update(&mut client, false);
    for show in [true, false] {
        let mut options = m::Misc::new();
        options.set_option(m::OptionMessage {
            show_remote_cursor: if show {
                m::option_message::BoolOption::Yes
            } else {
                m::option_message::BoolOption::No
            }
            .into(),
            ..Default::default()
        });
        client.write(Body::Misc(options)).unwrap();
        wait_until(|| h.show_cursor() == show);
        if show {
            // The optional remote cursor must not disable local feedback.
            for allow in [false, true] {
                assert!(h.lock().set_input(allow));
                h.tx_cv.notify_one();
                assert!(
                    matches!(next(&mut client), Body::Misc(m) if m.permission_info().enabled == allow)
                );
                expect_cursor_update(&mut client, !allow);
                assert!(h.show_cursor());
            }
        }
    }
    // All cursor transitions must work without another frame, even on a static desktop.
    assert_eq!(h.lock().sent, 1);
    assert!(h.lock().set_clipboard(true));
    h.tx_cv.notify_one();
    assert!(matches!(next(&mut client), Body::Misc(m) if m.permission_info().enabled));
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
    assert!(h.show_cursor());
    for _ in 0..2 {
        assert!(matches!(next(&mut client), Body::Misc(m) if !m.permission_info().enabled));
    }
    expect_cursor_update(&mut client, true);
    let mut close = m::Misc::new();
    close.set_close_reason("done".into());
    client.write(Body::Misc(close)).unwrap();
    assert_eq!(worker.join().unwrap(), Ok(()));
    assert_eq!(h.lock().phase, Phase::Ended);
}

#[test]
fn oversized_clipboard_sync_frame_is_skipped_without_ending_session() {
    let h = Arc::new(host(false));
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
    // RustDesk syncs a controller screenshot as an image clipboard frame that is
    // far larger than the 128 KiB control-frame limit.
    let mut clip = m::Clipboard::new();
    clip.format = m::ClipboardFormat::ImagePng.into();
    clip.content = Bytes::from(vec![7u8; IN_LIMIT + 4096]);
    let mut multi = m::MultiClipboards::new();
    multi.clipboards = vec![clip].into();
    client.write(Body::MultiClipboards(multi)).unwrap();
    client
        .write(Body::Clipboard(m::Clipboard {
            content: Bytes::copy_from_slice("继续".as_bytes()),
            format: m::ClipboardFormat::Text.into(),
            ..Default::default()
        }))
        .unwrap();
    wait_until(|| h.lock().incoming.is_some());
    assert_eq!(
        h.lock().incoming.as_deref().map(String::as_str),
        Some("继续")
    );
    assert_eq!(h.lock().phase, Phase::Sharing);
    let mut close = m::Misc::new();
    close.set_close_reason("done".into());
    client.write(Body::Misc(close)).unwrap();
    assert_eq!(worker.join().unwrap(), Ok(()));
    assert_eq!(h.lock().phase, Phase::Ended);
}
