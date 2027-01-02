// SPDX-License-Identifier: AGPL-3.0-only
//! A single peer at a time. Only a locally activated lease may re-enter standby.
use crate::{
    crypto,
    host::{Failure, Host, Phase, Restriction},
    protocol,
    transport::{self, send, VERSION},
    wire::rendezvous::{self as r, rendezvous_message::Union as Body, RendezvousMessage},
};
use bytes::Bytes;
use protobuf::Message as Proto;
use std::{
    io,
    net::{Ipv4Addr, SocketAddr, SocketAddrV4, TcpListener, TcpStream, UdpSocket},
    thread,
    time::{Duration, Instant},
};

const CONNECT_TIMEOUT: Duration = Duration::from_secs(4);

pub enum Mode {
    Lan {
        address: SocketAddrV4,
        pinned: bool,
    },
    Relay {
        hbbs: String,
        hbbr: String,
        key: String,
    },
}

pub fn local_ip(ip: Ipv4Addr) -> bool {
    ip.is_private() || ip.is_loopback()
}

fn endpoint(value: &str, default_port: u16) -> Result<String, Failure> {
    transport::parse_endpoint(value, default_port).map_err(|_| Failure::Config)
}

impl Mode {
    pub fn parse(method: i32, address: &str, relay: &str, key: &str) -> Result<Self, Failure> {
        match method {
            0 | 1 => {
                let address: SocketAddrV4 = endpoint(address, 21118)?
                    .parse()
                    .map_err(|_| Failure::Config)?;
                if !local_ip(*address.ip()) || address.port() < 1024 {
                    return Err(Failure::Config);
                }
                Ok(Self::Lan {
                    address,
                    pinned: method == 1,
                })
            }
            2 => {
                let pk = crypto::decode_rs_pk(key).ok_or(Failure::ServerKey)?;
                let hbbs = endpoint(address, 21116)?;
                let hbbr = if relay.trim().is_empty() {
                    endpoint(hbbs.split(':').next().unwrap(), 21117)?
                } else {
                    endpoint(relay, 21117)?
                };
                Ok(Self::Relay {
                    hbbs,
                    hbbr,
                    key: crypto::encode_rs_pk(&pk),
                })
            }
            _ => Err(Failure::Config),
        }
    }

    pub fn encrypted(&self) -> bool {
        !matches!(self, Mode::Lan { pinned: false, .. })
    }
}

fn resolve(endpoint: &str) -> Result<SocketAddr, Failure> {
    transport::resolve_ipv4(endpoint).map_err(|e| {
        if e.kind() == io::ErrorKind::InvalidInput {
            Failure::Config
        } else {
            e.into()
        }
    })
}

fn ready(host: &Host) -> Result<(), Failure> {
    let mut s = host.lock();
    if s.terminal() {
        return Err(Failure::None);
    }
    if s.remaining().is_zero() {
        return Err(Failure::Expired);
    }
    if s.phase == Phase::Registering {
        s.transition(Phase::Waiting);
    }
    Ok(())
}

fn accept(host: &Host, listener: TcpListener) -> Result<(TcpStream, String), Failure> {
    listener.set_nonblocking(true)?;
    ready(host)?;
    loop {
        host.check()?;
        match listener.accept() {
            Ok((socket, SocketAddr::V4(peer))) if local_ip(*peer.ip()) => {
                return Ok((socket, peer.ip().to_string()))
            }
            Ok(_) => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                thread::sleep(Duration::from_millis(35))
            }
            Err(e) => return Err(e.into()),
        }
    }
}

fn uuid() -> Result<String, Failure> {
    transport::uuid_v4().map_err(|_| Failure::Identity)
}

struct Offer {
    socket_addr: Bytes,
    uuid: String,
    initiate: bool,
    permissions: u64,
}

impl Offer {
    fn parse(body: Body, id: &str) -> Result<Self, Failure> {
        let (socket_addr, requested, policy) = match body {
            Body::PunchHole(p) => (p.socket_addr, None, p.control_permissions),
            Body::FetchLocalAddr(p) => (p.socket_addr, None, p.control_permissions),
            Body::RequestRelay(r)
                if r.secure
                    && r.id == id
                    && r.conn_type.enum_value() == Ok(r::ConnType::DEFAULT_CONN)
                    && transport::valid_relay_uuid(&r.uuid) =>
            {
                (r.socket_addr, Some(r.uuid), r.control_permissions)
            }
            _ => return Err(Failure::Relay),
        };
        if socket_addr.is_empty() || socket_addr.len() > 32 {
            return Err(Failure::Relay);
        }
        let initiate = requested.is_none();
        Ok(Self {
            socket_addr,
            initiate,
            permissions: policy.as_ref().map_or(0, |p| p.permissions),
            uuid: match requested {
                Some(id) => id,
                None => uuid()?,
            },
        })
    }

    fn apply_policy(&self, host: &Host) {
        use r::control_permissions::Permission;
        let limit = |permission: Permission| {
            // RustDesk assigns each capability two bits. Unset and permitted
            // still require local consent. Denied or invalid cannot be granted.
            match (self.permissions >> (2 * permission as u32)) & 3 {
                0 | 2 => Restriction::None,
                _ => Restriction::Server,
            }
        };
        let mut s = host.lock();
        s.input_limit = limit(Permission::keyboard);
        s.clip_limit = limit(Permission::clipboard);
    }
}

fn registration(host: &Host, with_key: bool) -> RendezvousMessage {
    let mut msg = RendezvousMessage::new();
    let id = host.identity.id.clone();
    if with_key {
        msg.set_register_pk(r::RegisterPk {
            id,
            uuid: Bytes::copy_from_slice(&host.identity.uuid),
            pk: Bytes::copy_from_slice(&host.identity.pk),
            ..Default::default()
        });
    } else {
        msg.set_register_peer(r::RegisterPeer {
            id,
            ..Default::default()
        });
    }
    msg
}

fn await_offer(host: &Host, hbbs: SocketAddr) -> Result<Offer, Failure> {
    let udp = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0))?;
    // A connected UDP socket only accepts datagrams from this exact endpoint.
    udp.connect(hbbs)?;
    udp.set_read_timeout(Some(Duration::from_millis(200)))?;
    let mut buf = [0u8; 65536];
    let mut registered = false;
    let mut with_key = true;
    let mut retry_at = Instant::now();
    let mut last_reply = Instant::now();
    loop {
        host.check()?;
        if last_reply.elapsed() > Duration::from_secs(if registered { 28 } else { 12 }) {
            return Err(Failure::Registration);
        }
        if Instant::now() >= retry_at {
            let data = registration(host, with_key)
                .write_to_bytes()
                .map_err(|_| Failure::Registration)?;
            udp.send(&data)?;
            retry_at = Instant::now() + Duration::from_secs(if registered { 10 } else { 3 });
        }
        let n = match udp.recv(&mut buf) {
            Ok(n) => n,
            Err(e)
                if matches!(
                    e.kind(),
                    io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
                ) =>
            {
                continue
            }
            Err(_) => return Err(Failure::Registration),
        };
        let Ok(msg) = RendezvousMessage::parse_from_bytes(&buf[..n]) else {
            continue;
        };
        match msg.union {
            Some(Body::RegisterPkResponse(response)) if with_key => {
                use r::register_pk_response::Result as ResultCode;
                match response.result.enum_value() {
                    Ok(ResultCode::OK) => {
                        with_key = false;
                        last_reply = Instant::now();
                        retry_at = Instant::now(); // confirm address with RegisterPeer
                    }
                    Ok(ResultCode::UUID_MISMATCH | ResultCode::ID_EXISTS) => {
                        return Err(Failure::IdConflict)
                    }
                    _ => return Err(Failure::Registration),
                }
            }
            Some(Body::RegisterPeerResponse(response)) if !with_key => {
                if response.request_pk {
                    with_key = true;
                    retry_at = Instant::now() + Duration::from_secs(1);
                } else {
                    last_reply = Instant::now();
                    registered = true;
                    ready(host)?;
                }
            }
            Some(body @ (Body::PunchHole(_) | Body::FetchLocalAddr(_) | Body::RequestRelay(_)))
                if registered =>
            {
                if let Ok(offer) = Offer::parse(body, &host.identity.id) {
                    return Ok(offer);
                }
            }
            _ => {}
        }
    }
}

fn relay(host: &Host, server: &str, relay: &str, key: &str) -> Result<TcpStream, Failure> {
    // Never connect to a relay address supplied by a remote peer.
    let hbbs = resolve(server)?;
    let hbbr = resolve(relay)?;
    host.check()?;
    let offer = await_offer(host, hbbs)?;
    offer.apply_policy(host);
    host.check()?;
    let mut reply = r::RelayResponse {
        socket_addr: offer.socket_addr,
        version: VERSION.into(),
        ..Default::default()
    };
    if offer.initiate {
        reply.set_id(host.identity.id.clone());
        reply.uuid = offer.uuid.clone();
        reply.relay_server = relay.to_owned();
    }
    let mut response = RendezvousMessage::new();
    response.set_relay_response(reply);
    let mut control =
        TcpStream::connect_timeout(&hbbs, CONNECT_TIMEOUT).map_err(|_| Failure::Relay)?;
    control.set_write_timeout(Some(CONNECT_TIMEOUT))?;
    send(&mut control, None, &response)?;
    host.check()?;
    let mut stream =
        TcpStream::connect_timeout(&hbbr, CONNECT_TIMEOUT).map_err(|_| Failure::Relay)?;
    stream.set_write_timeout(Some(CONNECT_TIMEOUT))?;
    let mut join = RendezvousMessage::new();
    join.set_request_relay(r::RequestRelay {
        id: host.identity.id.clone(),
        uuid: offer.uuid,
        licence_key: key.to_owned(),
        conn_type: r::ConnType::DEFAULT_CONN.into(),
        ..Default::default()
    });
    send(&mut stream, None, &join)?;
    Ok(stream)
}

fn connection(host: &Host) -> Result<(), Failure> {
    host.check()?;
    let (stream, peer) = match &host.mode {
        Mode::Lan { address, .. } => {
            let listener = TcpListener::bind(address).map_err(|_| Failure::Bind)?;
            accept(host, listener)?
        }
        Mode::Relay { hbbs, hbbr, key } => (relay(host, hbbs, hbbr, key)?, "中继".into()),
    };
    protocol::serve(host, stream, peer)
}

pub fn run(host: &Host) -> Result<(), Failure> {
    if host.lock().lease.is_none() {
        return connection(host);
    }
    // No bind, DNS, registration or outgoing network I/O before activation.
    loop {
        host.check()?;
        let phase = host.lock().phase;
        match phase {
            Phase::Setup | Phase::Arming | Phase::Ready => thread::sleep(Duration::from_millis(50)),
            Phase::Registering => break,
            _ => return Err(Failure::AccessConfig),
        }
    }
    loop {
        {
            let s = host.lock();
            if !s.lease_active() || !s.os_capture {
                return Err(Failure::LeaseExpired);
            }
        }
        let reason = connection(host).err().unwrap_or(Failure::None);
        let delay = host.lock().return_to_standby(reason)?;
        host.input_cv.notify_all();
        let wait = Instant::now();
        while wait.elapsed() < delay {
            host.check()?;
            thread::sleep(Duration::from_millis(50));
        }
        let mut s = host.lock();
        if s.phase != Phase::Reconnecting || !s.lease_active() {
            return Err(Failure::LeaseExpired);
        }
        s.transition(Phase::Registering);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_explicit_private_binds_and_valid_endpoints() {
        for bad in [
            "",
            "0.0.0.0",
            "8.8.8.8",
            "127.0.0.1:0",
            "10.0.0.5:80",
            "localhost",
            "10.0.0.2:99999",
        ] {
            assert!(Mode::parse(0, bad, "", "").is_err());
        }
        assert!(!Mode::parse(0, "172.16.0.12", "", "").unwrap().encrypted());
        assert!(Mode::parse(1, "192.168.1.12:31118", "", "")
            .unwrap()
            .encrypted());
        assert!(Mode::parse(2, "a.test", "", "bad-key").is_err());
        for bad in [
            "a://b",
            "a:0",
            "a:abc",
            ".server",
            "host:123:4",
            "-host",
            "bad@host",
        ] {
            assert!(endpoint(bad, 21116).is_err());
        }
    }

    #[test]
    fn no_insecure_relay_or_non_desktop_requests() {
        let mut req = r::RequestRelay {
            id: "12345678".into(),
            uuid: uuid().unwrap(),
            secure: true,
            socket_addr: Bytes::from_static(b"opaque"),
            ..Default::default()
        };
        let parse = |r: &r::RequestRelay| Offer::parse(Body::RequestRelay(r.clone()), "12345678");
        assert!(!parse(&req).unwrap().initiate);
        req.secure = false;
        assert!(parse(&req).is_err());
        req.secure = true;
        req.conn_type = r::ConnType::TERMINAL.into();
        assert!(parse(&req).is_err());
        req.conn_type = r::ConnType::DEFAULT_CONN.into();
        req.uuid = "wrong\n".into();
        assert!(parse(&req).is_err());
    }
}
