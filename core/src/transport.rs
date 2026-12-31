// SPDX-License-Identifier: AGPL-3.0-only
use crate::crypto;
use crate::{
    bytes_codec::BytesCodec,
    crypto::{RecvCipher, SendCipher, StreamCipher},
    wire::message::{self as m, message::Union, Message},
};
use bytes::{Bytes, BytesMut};
use protobuf::Message as Proto;
use std::net::{IpAddr, Ipv4Addr, SocketAddr, ToSocketAddrs};
use std::{
    io::{self, Read, Write},
    net::TcpStream,
    time::Duration,
};
use tokio_util::codec::{Decoder, Encoder};
use zeroize::Zeroizing;

pub const IN_LIMIT: usize = 128 * 1024;
pub const MAX_FRAME: usize = 8 * 1024 * 1024;
pub const MAX_TEXT: usize = 8192;
pub const VERSION: &str = "1.5.5";

fn valid_label(id: &str, limit: usize) -> bool {
    (1..=limit).contains(&id.len())
        && id
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}

pub fn valid_peer_id(id: &str) -> bool {
    valid_label(id, 32)
}

pub fn valid_relay_uuid(id: &str) -> bool {
    valid_label(id, 128)
}

pub fn parse_endpoint(value: &str, default_port: u16) -> Result<String, ()> {
    let trimmed = value.trim();
    let (host, port) = match trimmed.split_once(':') {
        Some((h, p)) => (h, p.parse::<u16>().map_err(|_| ())?),
        None => (trimmed, default_port),
    };
    if port == 0
        || host.is_empty()
        || host.len() > 253
        || host.split('.').any(|s| {
            s.is_empty()
                || s.len() > 63
                || s.starts_with('-')
                || s.ends_with('-')
                || !s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
        })
    {
        return Err(());
    }
    if host.bytes().all(|b| b.is_ascii_digit() || b == b'.') {
        let ip = host.parse::<Ipv4Addr>().map_err(|_| ())?;
        if ip.is_unspecified() || ip.is_broadcast() || ip.is_multicast() {
            return Err(());
        }
    }
    Ok(format!("{host}:{port}"))
}

pub fn resolve_ipv4(endpoint: &str) -> io::Result<SocketAddr> {
    endpoint
        .to_socket_addrs()?
        .find(|a| {
            matches!(a.ip(), IpAddr::V4(ip)
                if !ip.is_unspecified() && !ip.is_multicast() && !ip.is_broadcast())
        })
        .ok_or_else(|| io::ErrorKind::InvalidInput.into())
}

pub fn uuid_v4() -> io::Result<String> {
    let mut b = crypto::random_bytes::<16>()?;
    b[6] = (b[6] & 15) | 0x40;
    b[8] = (b[8] & 63) | 0x80;
    let hex = format!("{:032x}", u128::from_be_bytes(b));
    Ok(format!(
        "{}-{}-{}-{}-{}",
        &hex[..8],
        &hex[8..12],
        &hex[12..16],
        &hex[16..20],
        &hex[20..]
    ))
}

#[cfg(any(feature = "host", feature = "controller", test))]
pub fn decode_clipboard_text(clip: &m::Clipboard) -> Option<Zeroizing<String>> {
    if clip.content.is_empty() || clip.content.len() > MAX_TEXT {
        return None;
    }
    let mut decoded = Zeroizing::new(Vec::new());
    let bytes = if clip.compress {
        // A normal RustDesk text item is one zstd frame. Bound both the declared
        // window and the actual output, and reject concatenated/trailing content.
        let mut decoder = ruzstd::decoding::StreamingDecoder::new_with_max_window_size(
            clip.content.as_ref(),
            128 * 1024,
        )
        .ok()?;
        let expected = decoder.decoder.content_size();
        if expected > MAX_TEXT as u64 {
            return None;
        }
        decoder
            .by_ref()
            .take(MAX_TEXT as u64 + 1)
            .read_to_end(&mut decoded)
            .ok()?;
        if decoded.is_empty()
            || decoded.len() > MAX_TEXT
            || !decoder.get_ref().is_empty()
            || !decoder.decoder.is_finished()
            || (expected != 0 && decoded.len() as u64 != expected)
        {
            return None;
        }
        if let Some(sum) = decoder.decoder.get_checksum_from_data() {
            if decoder.decoder.get_calculated_checksum() != Some(sum) {
                return None;
            }
        }
        decoded.as_slice()
    } else {
        clip.content.as_ref()
    };
    let text = std::str::from_utf8(bytes).ok()?;
    if text.contains('\0') {
        return None;
    }
    Some(Zeroizing::new(text.to_owned()))
}

pub fn packet(body: Union) -> Message {
    Message {
        union: Some(body),
        ..Default::default()
    }
}

pub fn send<M: Proto>(
    socket: &mut TcpStream,
    cipher: Option<&mut StreamCipher>,
    msg: &M,
) -> io::Result<()> {
    let mut raw = msg.write_to_bytes().map_err(io::Error::other)?;
    if let Some(cipher) = cipher {
        raw = cipher.enc(&raw);
    }
    let mut buffer = BytesMut::with_capacity(raw.len() + 4);
    BytesCodec::new().encode(Bytes::from(raw), &mut buffer)?;
    socket.write_all(&buffer)
}

// Keep a single reader across the handshake, password prompt and session. One TCP read
// can contain a partial header or multiple messages, including the first encrypted frame.
pub struct Channel {
    pub socket: TcpStream,
    pub cipher: Option<StreamCipher>,
    codec: BytesCodec,
    buffer: BytesMut,
}

impl Channel {
    pub fn new(socket: TcpStream, limit: usize) -> io::Result<Self> {
        socket.set_nodelay(true)?;
        socket.set_read_timeout(Some(Duration::from_millis(8)))?;
        socket.set_write_timeout(Some(Duration::from_secs(2)))?;
        let mut codec = BytesCodec::new();
        codec.set_max_packet_length(limit);
        Ok(Self {
            socket,
            cipher: None,
            codec,
            buffer: BytesMut::new(),
        })
    }

    pub fn write(&mut self, body: Union) -> io::Result<()> {
        send(&mut self.socket, self.cipher.as_mut(), &packet(body))
    }

    // Authenticated host sessions tolerate oversized sync frames (e.g. screenshot
    // clipboards) by draining them instead of closing the connection.
    pub fn skip_oversized_frames(&mut self) {
        self.codec.set_skip_oversized(true);
    }

    pub fn read<M: Proto>(&mut self) -> io::Result<Option<M>> {
        let mut frame = if let Some(frame) = self.codec.decode(&mut self.buffer)? {
            frame
        } else {
            let mut data = [0u8; 16384];
            match self.socket.read(&mut data) {
                Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
                Ok(n) => self.buffer.extend_from_slice(&data[..n]),
                Err(e)
                    if matches!(
                        e.kind(),
                        io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
                    ) =>
                {
                    return Ok(None)
                }
                Err(e) => return Err(e),
            }
            let Some(frame) = self.codec.decode(&mut self.buffer)? else {
                return Ok(None);
            };
            frame
        };
        if let Some(cipher) = &mut self.cipher {
            cipher.dec(&mut frame)?;
        }
        M::parse_from_bytes(&frame)
            .map(Some)
            .map_err(io::Error::other)
    }

    pub fn into_split(self) -> io::Result<(ChannelReader, ChannelWriter)> {
        let write_sock = self.socket.try_clone()?;
        write_sock.set_nodelay(true)?;
        write_sock.set_write_timeout(Some(Duration::from_secs(2)))?;
        self.socket
            .set_read_timeout(Some(Duration::from_millis(15)))?;
        let (send_cipher, recv_cipher) = match self.cipher {
            Some(c) => {
                let (s, r) = c.split();
                (Some(s), Some(r))
            }
            None => (None, None),
        };
        Ok((
            ChannelReader {
                socket: self.socket,
                cipher: recv_cipher,
                codec: self.codec,
                buffer: self.buffer,
            },
            ChannelWriter {
                socket: write_sock,
                cipher: send_cipher,
            },
        ))
    }
}

pub struct ChannelWriter {
    pub socket: TcpStream,
    cipher: Option<SendCipher>,
}

impl ChannelWriter {
    pub fn is_encrypted(&self) -> bool {
        self.cipher.is_some()
    }

    fn encode_into<M: Proto>(&mut self, msg: &M, out: &mut BytesMut) -> io::Result<()> {
        let mut raw = msg.write_to_bytes().map_err(io::Error::other)?;
        if let Some(cipher) = self.cipher.as_mut() {
            raw = cipher.enc(&raw);
        }
        BytesCodec::new().encode(Bytes::from(raw), out)
    }

    pub fn write(&mut self, body: Union) -> io::Result<()> {
        let mut buf = BytesMut::new();
        self.encode_into(&packet(body), &mut buf)?;
        self.socket.write_all(&buf)
    }

    pub fn write_batch(&mut self, bodies: impl IntoIterator<Item = Union>) -> io::Result<()> {
        let mut buf = BytesMut::new();
        for body in bodies {
            self.encode_into(&packet(body), &mut buf)?;
        }
        if !buf.is_empty() {
            self.socket.write_all(&buf)?;
        }
        Ok(())
    }
}

pub struct ChannelReader {
    pub socket: TcpStream,
    cipher: Option<RecvCipher>,
    codec: BytesCodec,
    buffer: BytesMut,
}

impl ChannelReader {
    pub fn try_read_buffered<M: Proto>(&mut self) -> io::Result<Option<M>> {
        let Some(mut frame) = self.codec.decode(&mut self.buffer)? else {
            return Ok(None);
        };
        if let Some(cipher) = self.cipher.as_mut() {
            cipher.dec(&mut frame)?;
        }
        M::parse_from_bytes(&frame)
            .map(Some)
            .map_err(io::Error::other)
    }

    pub fn read<M: Proto>(&mut self) -> io::Result<Option<M>> {
        if let Some(msg) = self.try_read_buffered()? {
            return Ok(Some(msg));
        }
        let mut data = [0u8; 65536];
        match self.socket.read(&mut data) {
            Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
            Ok(n) => self.buffer.extend_from_slice(&data[..n]),
            Err(e)
                if matches!(
                    e.kind(),
                    io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
                ) =>
            {
                return Ok(None)
            }
            Err(e) => return Err(e),
        }
        self.try_read_buffered()
    }
}
