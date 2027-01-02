// SPDX-License-Identifier: AGPL-3.0-only
use crate::{
    crypto,
    host::{Codec, Failure, Frame, Host, Phase, Restriction, State},
    transport::{self, Channel, ChannelWriter, IN_LIMIT, VERSION},
    wire::message::{self as m, message::Union as Body, permission_info::Permission, Message},
};
use bytes::Bytes;
use std::{
    io,
    net::{Shutdown, TcpStream},
    sync::{
        atomic::{AtomicBool, Ordering},
        Mutex,
    },
    thread,
    time::{Duration, Instant},
};
use zeroize::{Zeroize, Zeroizing};

pub(crate) trait VideoFrameSink {
    fn is_encrypted(&self) -> bool;
    fn write_body(&mut self, body: Body) -> io::Result<()>;
}

impl VideoFrameSink for ChannelWriter {
    fn is_encrypted(&self) -> bool {
        ChannelWriter::is_encrypted(self)
    }

    fn write_body(&mut self, body: Body) -> io::Result<()> {
        self.write(body)
    }
}

/// Re-verifies authorization, lease, encryption, capture generation, and epoch
/// immediately before writing a queued video frame to the transport sink.
/// Never holds the host state lock across I/O.
pub(crate) fn verify_and_write_video<S: VideoFrameSink>(
    host: &Host,
    sink: &mut S,
    codec: Codec,
    frame: Frame,
) -> Result<bool, Failure> {
    let (frame_epoch, bytes, q_us) = {
        let mut s = host.lock();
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
        let req_enc = host.require_encrypted(&s);
        let enc_ok = !req_enc || (s.encrypted && sink.is_encrypted());
        let lease_ok = s.lease.is_none() || (s.lease_active() && !s.peer_id.is_empty());
        let gen_ok = s.capture_gen == 0
            || (frame.capture_gen != 0 && frame.capture_gen == s.capture_gen);
        let epoch_ok = frame.epoch != 0 && frame.epoch == s.perf.epoch;
        if s.phase != Phase::Sharing || !s.os_capture || !lease_ok || !enc_ok || !gen_ok || !epoch_ok
        {
            s.perf.unauthorized_tx = s.perf.unauthorized_tx.saturating_add(1);
            s.perf.tx_rejected = s.perf.tx_rejected.saturating_add(1);
            return Ok(false);
        }
        s.perf.tx_attempts = s.perf.tx_attempts.saturating_add(1);
        (
            frame.epoch,
            frame.data.len() as u64,
            frame.enqueued_at.elapsed().as_micros() as u64,
        )
    };
    host.check()?;
    let w_start = Instant::now();
    if let Err(e) = sink.write_body(video(frame, codec)) {
        let mut s = host.lock();
        s.perf.write_error = s.perf.write_error.saturating_add(1);
        return Err(e.into());
    }
    let w_us = w_start.elapsed().as_micros() as u64;
    let (tx_ok, still_sharing) = {
        let mut s = host.lock();
        if s.sent == 0 {
            if let Some(a) = s.lease.as_mut() {
                a.sessions = a.sessions.saturating_add(1);
                a.last_issue = Failure::None;
            }
        }
        s.sent += 1;
        if s.sent == 1 && s.lease.is_some() {
            s.set_clipboard(true);
        }
        s.bytes += bytes;
        s.perf.tx_ok = s.perf.tx_ok.saturating_add(1);
        s.perf.tx_bytes = s.perf.tx_bytes.saturating_add(bytes);
        s.perf.tx_queue_hist.record(q_us);
        s.perf.write_hist.record(w_us);
        (
            s.perf.tx_ok,
            s.phase == Phase::Sharing && !s.remaining().is_zero(),
        )
    };
    #[cfg(feature = "host")]
    crate::ffi::notify_tx_written(host, frame_epoch, tx_ok, bytes);
    #[cfg(not(feature = "host"))]
    let _ = (frame_epoch, tx_ok);
    Ok(still_sharing)
}

fn handshake(host: &Host, ch: &mut Channel) -> Result<(), Failure> {
    let (public, private) = crypto::x25519_keypair()?;
    let private = Zeroizing::new(private);
    let signed = crypto::sign_id_pk(
        &host.identity.id,
        &public,
        crypto::KX_VERSION_LATEST,
        &host.identity.seed,
    );
    ch.write(Body::SignedId(m::SignedId {
        id: Bytes::from(signed),
        ..Default::default()
    }))?;
    let deadline = Instant::now() + Duration::from_secs(8);
    let reply = loop {
        host.check()?;
        if Instant::now() > deadline {
            return Err(Failure::Handshake);
        }
        if let Some(msg) = ch.read::<Message>()? {
            match msg.union {
                Some(Body::PublicKey(pk)) => break pk,
                _ => return Err(Failure::Handshake),
            }
        }
    };
    if reply.kx_version != crypto::KX_VERSION_LATEST || reply.symmetric_value.len() != 48 {
        return Err(Failure::Handshake);
    }
    let peer: [u8; 32] = reply
        .asymmetric_value
        .as_ref()
        .try_into()
        .map_err(|_| Failure::Handshake)?;
    let key = Zeroizing::new(
        crypto::open_symmetric_key_msg(&reply.symmetric_value, &peer, &private)
            .map_err(|_| Failure::Handshake)?,
    );
    ch.cipher = Some(crypto::StreamCipher::new_split(
        *key,
        false,
        &crypto::KxTranscript {
            initiator_pk: &peer,
            responder_pk: &public,
            advertised: crypto::KX_VERSION_LATEST,
            picked: reply.kx_version,
        },
    )?);
    let mut state = host.lock();
    if state.phase != Phase::Authenticating || state.remaining().is_zero() {
        return Err(Failure::Expired);
    }
    state.encrypted = true;
    Ok(())
}

fn notice(text: &str) -> Body {
    let mut response = m::LoginResponse::new();
    response.set_error(text.into());
    Body::LoginResponse(response)
}

fn peer_label(login: &m::LoginRequest) -> String {
    // This text is unverified. Strip bidi/control characters before presenting an approval.
    let clean = |value: &str| -> String {
        value
            .chars()
            .filter(|c| c.is_alphanumeric() || " ._-".contains(*c))
            .take(32)
            .collect()
    };
    let name = clean(&login.my_name);
    let id = clean(&login.my_id);
    format!("{}  {}", name, id).trim().to_owned()
}

pub fn negotiate(login: &m::LoginRequest, force_vp8: bool) -> Result<Codec, Failure> {
    use m::supported_decoding::PreferCodec;
    let Some(d) = login
        .option
        .as_ref()
        .and_then(|o| o.supported_decoding.as_ref())
    else {
        return Ok(Codec::Vp8);
    };
    let avc = d.ability_h264 > 0 && !force_vp8;
    if avc
        && (d.ability_vp8 <= 0
            || matches!(
                d.prefer.enum_value(),
                Ok(PreferCodec::H264 | PreferCodec::Auto)
            ))
    {
        Ok(Codec::H264)
    } else if d.ability_vp8 > 0 {
        Ok(Codec::Vp8)
    } else {
        Err(Failure::Codec)
    }
}

fn peer_options(s: &mut State, options: &m::OptionMessage) {
    use m::option_message::BoolOption;
    let update = |limit: &mut Restriction, value: protobuf::EnumOrUnknown<BoolOption>| {
        if *limit == Restriction::Server {
            return;
        }
        match value.enum_value() {
            Ok(BoolOption::Yes) => *limit = Restriction::Peer,
            Ok(BoolOption::No) => *limit = Restriction::None,
            _ => {}
        }
    };
    update(&mut s.input_limit, options.disable_keyboard);
    update(&mut s.clip_limit, options.disable_clipboard);
    match options.show_remote_cursor.enum_value() {
        Ok(BoolOption::Yes) => s.show_remote_cursor = true,
        Ok(BoolOption::No) => s.show_remote_cursor = false,
        _ => {}
    }
    if s.input_limit != Restriction::None {
        s.revoke_input();
    }
    if s.clip_limit != Restriction::None && s.clipboard {
        s.authorize_clipboard(false);
    } else if s.clip_limit == Restriction::None && s.lease.is_some() && s.sent > 0 {
        s.set_clipboard(true);
    }
}

fn choose_codec(host: &Host, login: &m::LoginRequest) -> Result<Codec, Failure> {
    let s = host.lock();
    if s.lease.is_none() {
        return negotiate(login, host.force_vp8);
    }
    // The pre-authorized capture already owns this encoder's Surface.
    let caps = login
        .option
        .as_ref()
        .and_then(|o| o.supported_decoding.as_ref());
    match s.codec {
        Codec::H264 if caps.is_some_and(|d| d.ability_h264 > 0) => Ok(Codec::H264),
        Codec::Vp8 if caps.is_none_or(|d| d.ability_vp8 > 0) => Ok(Codec::Vp8),
        _ => Err(Failure::Codec),
    }
}

fn authenticate(host: &Host, ch: &mut Channel) -> Result<(), Failure> {
    let lease_salt = host.lock().lease.as_ref().map(|a| a.salt.clone());
    let hello = m::Hash {
        salt: match lease_salt {
            Some(salt) => salt,
            None => format!("{:016x}", u64::from_le_bytes(crypto::random_bytes()?)),
        },
        challenge: format!("{:032x}", u128::from_le_bytes(crypto::random_bytes()?)),
        ..Default::default()
    };
    ch.write(Body::Hash(hello.clone()))?;
    let mut failures = 0;
    let mut prompted = false;
    let started = Instant::now();
    let mut last_ping = started;
    loop {
        host.check()?;
        if last_ping.elapsed() >= Duration::from_secs(5) {
            ch.write(Body::TestDelay(m::TestDelay {
                time: started.elapsed().as_millis() as i64,
                ..Default::default()
            }))?;
            last_ping = Instant::now();
        }
        let Some(msg) = ch.read::<Message>()? else {
            continue;
        };
        let login = match msg.union {
            Some(Body::LoginRequest(login)) => login,
            Some(Body::TestDelay(t)) if t.from_client => {
                ch.write(Body::TestDelay(t))?;
                continue;
            }
            Some(Body::Misc(m)) if m.has_close_reason() => return Err(Failure::None),
            _ => continue,
        };
        if login.union.is_some()
            || login
                .os_login
                .as_ref()
                .is_some_and(|os| !os.username.is_empty() || !os.password.is_empty())
        {
            ch.write(notice("Desktop only"))?;
            return Err(Failure::DesktopOnly);
        }
        if login.password.is_empty() && !prompted {
            prompted = true;
            ch.write(notice("Empty Password"))?;
            continue;
        }
        let ok = host.lock().verify_login(
            &login.my_id,
            &hello.salt,
            &hello.challenge,
            &login.password,
            host.mode.encrypted(),
        )?;
        if !ok {
            failures += 1;
            ch.write(notice("Wrong Password"))?;
            if failures >= 3 {
                return Err(Failure::Password);
            }
            continue;
        }
        let codec = match choose_codec(host, &login) {
            Ok(codec) => codec,
            Err(reason) => {
                ch.write(notice("No compatible video codec"))?;
                return Err(reason);
            }
        };
        let label = peer_label(&login);
        {
            let mut s = host.lock();
            if s.phase != Phase::Authenticating || s.remaining().is_zero() {
                return Err(Failure::Expired);
            }
            if s.lease.is_none() {
                s.password.zeroize();
            }
            s.codec = codec;
            s.advance_epoch();
            if let Some(options) = login.option.as_ref() {
                peer_options(&mut s, options);
            }
            if transport::valid_peer_id(&login.my_id) {
                s.peer_id = login.my_id.clone();
            }
            if !label.is_empty() {
                s.peer.push_str("  ·  ");
                s.peer.push_str(&label);
            }
            let enc_ok = !host.require_encrypted(&s) || (s.encrypted && ch.cipher.is_some());
            if s.lease.is_some() {
                if !s.lease_active()
                    || !s.os_capture
                    || !enc_ok
                    || !s.lease.as_ref().is_some_and(|a| a.target == s.peer_id)
                {
                    return Err(Failure::AccessConfig);
                }
                if s.input_limit != Restriction::None {
                    s.revoke_input();
                }
                s.request_key();
                s.transition(Phase::Capturing);
                return Ok(());
            }
            if !enc_ok {
                return Err(Failure::Handshake);
            }
            s.transition(Phase::Pending);
        }
        // Ordinary invitations always wait for the local acceptance button.
        ch.write(notice("No Password Access"))?;
        return Ok(());
    }
}

fn peer_info(host: &Host, codec: Codec, cursor_embedded: bool) -> m::PeerInfo {
    m::PeerInfo {
        username: "OHDesk".into(),
        hostname: "KaihongOS".into(),
        // Desktop RustDesk uses X11 keyboard codes for Linux peers.
        platform: "Linux".into(),
        version: VERSION.into(),
        displays: vec![m::DisplayInfo {
            width: host.width,
            height: host.height,
            online: true,
            name: "KaihongOS".into(),
            cursor_embedded,
            scale: 1.0,
            ..Default::default()
        }],
        encoding: Some(m::SupportedEncoding {
            h264: codec == Codec::H264,
            vp8: codec == Codec::Vp8,
            ..Default::default()
        })
        .into(),
        ..Default::default()
    }
}

fn permission(p: Permission, enabled: bool) -> Body {
    let mut misc = m::Misc::new();
    misc.set_permission_info(m::PermissionInfo {
        permission: p.into(),
        enabled,
        ..Default::default()
    });
    Body::Misc(misc)
}

fn video(frame: Frame, codec: Codec) -> Body {
    let group = m::EncodedVideoFrames {
        frames: vec![m::EncodedVideoFrame {
            data: frame.data,
            key: frame.key,
            pts: frame.pts,
            ..Default::default()
        }],
        ..Default::default()
    };
    let mut out = m::VideoFrame::new();
    match codec {
        Codec::H264 => out.set_h264s(group),
        Codec::Vp8 => out.set_vp8s(group),
        Codec::Undecided => unreachable!(),
    }
    Body::VideoFrame(out)
}

fn receive_text(s: &mut State, clip: m::Clipboard) {
    if !s.clipboard || clip.format.enum_value() != Ok(m::ClipboardFormat::Text) {
        return;
    }
    s.incoming = transport::decode_clipboard_text(&clip);
    s.text_skipped = s.incoming.is_none();
}

fn receive(host: &Host, msg: Message) -> Result<bool, Failure> {
    let mut notify_tx = false;
    let mut notify_input = false;
    {
        let mut s = host.lock();
        if s.terminal() || s.remaining().is_zero() {
            return Ok(false);
        }
        let live = s.phase == Phase::Sharing && s.sent > 0;
        match msg.union {
            Some(Body::TestDelay(t)) if t.from_client => {
                if s.pongs.len() < 8 {
                    s.pongs.push_back(t);
                    notify_tx = true;
                }
            }
            Some(Body::Misc(m)) if m.has_close_reason() => return Ok(false),
            Some(Body::Misc(m)) if m.has_option() => {
                let was_enabled = s.input.enabled;
                peer_options(&mut s, m.option());
                notify_input = was_enabled != s.input.enabled;
                notify_tx = true;
            }
            Some(Body::Misc(m))
                if live && (m.has_refresh_video() || m.has_refresh_video_display()) =>
            {
                s.request_key()
            }
            Some(Body::MouseEvent(ev)) if live => {
                // The single consumer drains until empty. Replacing a pending
                // MOVE while the OS is busy doesn't need a second wakeup.
                let was_empty = s.input.is_empty();
                s.input.mouse(ev, host.width, host.height);
                notify_input = was_empty && !s.input.is_empty();
            }
            Some(Body::KeyEvent(ev)) if live => {
                let was_empty = s.input.is_empty();
                s.input.key(ev);
                notify_input = was_empty && !s.input.is_empty();
            }
            Some(Body::Clipboard(clip)) if live => receive_text(&mut s, clip),
            Some(Body::MultiClipboards(multi)) if live && s.clipboard => {
                if let Some(clip) = multi
                    .clipboards
                    .into_iter()
                    .find(|c| c.format.enum_value() == Ok(m::ClipboardFormat::Text))
                {
                    receive_text(&mut s, clip);
                }
            }
            _ => {}
        }
        if s.input.overflow {
            s.revoke_input();
            notify_tx = true;
            notify_input = true;
        }
    }
    if notify_tx {
        host.tx_cv.notify_one();
    }
    if notify_input {
        host.input_cv.notify_one();
    }
    Ok(true)
}

fn session(host: &Host, ch: Channel) -> Result<(), Failure> {
    let (mut reader, mut writer) = ch.into_split()?;
    let start = Instant::now();
    let tx_done = AtomicBool::new(false);
    let tx_err: Mutex<Option<Failure>> = Mutex::new(None);

    let read_res = thread::scope(|scope| {
        let tx_done_ref = &tx_done;
        let tx_err_ref = &tx_err;
        let _tx_handle = thread::Builder::new()
            .name("hm-host-tx".into())
            .spawn_scoped(scope, move || {
                let mut announced = false;
                let mut control = false;
                let mut clipboard = false;
                let mut last_ping = start;
                loop {
                    let mut pongs = Vec::new();
                    let mut output = None;
                    let mut send_ping = false;
                    let mut stop_now = false;
                    {
                        let mut s = host.lock();
                        if s.terminal() || tx_done_ref.load(Ordering::Acquire) {
                            stop_now = true;
                        } else {
                            while let Some(t) = s.pongs.pop_front() {
                                pongs.push(t);
                            }
                            if s.phase == Phase::Sharing {
                                let frame = s.frames.pop_front();
                                let text = s.outgoing.take();
                                if !announced
                                    || control != s.input.enabled
                                    || clipboard != s.clipboard
                                    || frame.is_some()
                                    || text.is_some()
                                {
                                    output =
                                        Some((s.codec, s.input.enabled, s.clipboard, frame, text));
                                }
                            }
                            if last_ping.elapsed() >= Duration::from_secs(5) {
                                send_ping = true;
                            }
                            if pongs.is_empty() && output.is_none() && !send_ping {
                                let _ = host.tx_cv.wait_timeout(s, Duration::from_millis(20));
                                continue;
                            }
                        }
                    }
                    if stop_now {
                        break;
                    }
                    if let Err(reason) = host.check() {
                        *tx_err_ref.lock().unwrap() = Some(reason);
                        tx_done_ref.store(true, Ordering::Release);
                        let _ = writer.socket.shutdown(Shutdown::Both);
                        break;
                    }

                    let mut batch = Vec::new();
                    for t in pongs {
                        batch.push(Body::TestDelay(t));
                    }
                    if send_ping {
                        batch.push(Body::TestDelay(m::TestDelay {
                            time: start.elapsed().as_millis() as i64,
                            from_client: false,
                            ..Default::default()
                        }));
                        last_ping = Instant::now();
                    }

                    let mut frame_to_send = None;
                    let mut text_to_send = None;
                    if let Some((codec, allow_input, allow_clip, frame, text)) = output {
                        // RustDesk hides its local pointer when cursor_embedded is true.
                        // On grant, let the controller draw it immediately, independently
                        // of screen capture latency and the optional remote cursor overlay.
                        let cursor_embedded = !allow_input;
                        let sync_cursor = announced && control != allow_input;
                        let send_shape = allow_input && !control;
                        if !announced {
                            let mut login = m::LoginResponse::new();
                            login.set_peer_info(peer_info(host, codec, cursor_embedded));
                            batch.push(Body::LoginResponse(login));
                            for p in [
                                Permission::Keyboard,
                                Permission::Clipboard,
                                Permission::Audio,
                                Permission::File,
                                Permission::Restart,
                                Permission::Recording,
                                Permission::BlockInput,
                                Permission::PrivacyMode,
                            ] {
                                batch.push(permission(p, false));
                            }
                            announced = true;
                        }
                        if control != allow_input {
                            batch.push(permission(Permission::Keyboard, allow_input));
                            control = allow_input;
                        }
                        if clipboard != allow_clip {
                            batch.push(permission(Permission::Clipboard, allow_clip));
                            clipboard = allow_clip;
                        }
                        if sync_cursor {
                            // Same write as the permission change, even on a static desktop.
                            // SwitchDisplay would also reset the running video decoder.
                            batch.push(Body::PeerInfo(peer_info(host, codec, cursor_embedded)));
                        }
                        if send_shape {
                            batch.push(Body::CursorData(crate::input::desktop_cursor()));
                        }
                        text_to_send = text;
                        frame_to_send = frame.map(|f| (codec, f));
                    }

                    if !batch.is_empty() {
                        if let Err(e) = writer.write_batch(batch) {
                            *tx_err_ref.lock().unwrap() = Some(e.into());
                            tx_done_ref.store(true, Ordering::Release);
                            let _ = writer.socket.shutdown(Shutdown::Both);
                            break;
                        }
                    }
                    if let Some(text) = text_to_send {
                        if host.lock().clipboard {
                            if let Err(e) = writer.write(Body::Clipboard(m::Clipboard {
                                format: m::ClipboardFormat::Text.into(),
                                content: Bytes::copy_from_slice(text.as_bytes()),
                                ..Default::default()
                            })) {
                                *tx_err_ref.lock().unwrap() = Some(e.into());
                                tx_done_ref.store(true, Ordering::Release);
                                let _ = writer.socket.shutdown(Shutdown::Both);
                                break;
                            }
                        }
                    }
                    if let Some((codec, frame)) = frame_to_send {
                        match verify_and_write_video(host, &mut writer, codec, frame) {
                            Ok(true) => {}
                            Ok(false) => {
                                if host.check().is_err() {
                                    break;
                                }
                            }
                            Err(reason) => {
                                *tx_err_ref.lock().unwrap() = Some(reason);
                                tx_done_ref.store(true, Ordering::Release);
                                let _ = writer.socket.shutdown(Shutdown::Both);
                                break;
                            }
                        }
                    }
                }
            })
            .map_err(|_| Failure::Network)?;

        let mut last_read = start;
        let res = (|| -> Result<(), Failure> {
            loop {
                host.check()?;
                if let Some(err) = tx_err_ref.lock().unwrap().take() {
                    return Err(err);
                }
                if last_read.elapsed() > Duration::from_secs(30) {
                    return Err(Failure::NoReply);
                }
                let first = match reader.read::<Message>() {
                    Ok(Some(msg)) => msg,
                    Ok(None) => continue,
                    Err(e) => {
                        host.check()?;
                        return Err(e.into());
                    }
                };
                last_read = Instant::now();
                if !receive(host, first)? {
                    break;
                }
                while let Some(more) = match reader.try_read_buffered::<Message>() {
                    Ok(m) => m,
                    Err(e) => {
                        host.check()?;
                        return Err(e.into());
                    }
                } {
                    if !receive(host, more)? {
                        return Ok(());
                    }
                }
            }
            Ok(())
        })();

        tx_done_ref.store(true, Ordering::Release);
        host.tx_cv.notify_all();
        res
    });

    read_res
}

pub fn serve(host: &Host, stream: TcpStream, peer: String) -> Result<(), Failure> {
    {
        let mut s = host.lock();
        if s.phase != Phase::Waiting || s.remaining().is_zero() {
            return Err(Failure::Expired);
        }
        if s.lease.is_some() && (!s.lease_active() || !s.os_capture) {
            return Err(Failure::AccessConfig);
        }
        s.socket = Some(stream.try_clone()?);
        s.peer = peer;
        s.transition(Phase::Authenticating);
    }
    let mut ch = Channel::new(stream, IN_LIMIT)?;
    if host.mode.encrypted() {
        handshake(host, &mut ch).map_err(|_| Failure::Handshake)?;
    }
    authenticate(host, &mut ch)?;
    ch.skip_oversized_frames();
    session(host, ch)
}
