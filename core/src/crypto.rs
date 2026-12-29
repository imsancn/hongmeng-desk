// SPDX-License-Identifier: AGPL-3.0-only
// Pure-Rust RustDesk 1.5.5 wire-compatible cryptography (Ed25519, SalsaBox, XSalsa20-Poly1305, BLAKE2b, SHA-256).
use crate::wire::rendezvous as rz;
use base64::{engine::general_purpose::STANDARD, Engine as _};
use blake2::{
    digest::{consts::U32, Mac},
    Blake2bMac,
};
use bytes::{BufMut, BytesMut};
use crypto_box::{
    aead::{generic_array::GenericArray, Aead},
    PublicKey as BoxPublicKey, SalsaBox, SecretKey as BoxSecretKey,
};
use ed25519_dalek::{Signature, VerifyingKey};
#[cfg(any(feature = "host", test))]
use ed25519_dalek::{Signer, SigningKey};
use protobuf::Message as Proto;
use sha2::{Digest, Sha256};
use std::io;
use subtle::ConstantTimeEq;
use xsalsa20poly1305::{KeyInit, XSalsa20Poly1305};
use zeroize::{Zeroize, Zeroizing};

pub const KX_VERSION_LATEST: u32 = 1;
const KX_SPLIT_CONTEXT: &[u8] = b"rdkx-spl";
const KX_SPLIT_INITIATOR: u8 = 1;
const KX_SPLIT_RESPONDER: u8 = 2;

type Blake2b256Mac = Blake2bMac<U32>;

pub struct KxTranscript<'a> {
    pub initiator_pk: &'a [u8],
    pub responder_pk: &'a [u8],
    pub advertised: u32,
    pub picked: u32,
}

pub fn random_bytes<const N: usize>() -> io::Result<[u8; N]> {
    let mut out = [0u8; N];
    #[cfg(unix)]
    {
        use std::io::Read;
        std::fs::File::open("/dev/urandom")?.read_exact(&mut out)?;
    }
    #[cfg(windows)]
    {
        getrandom::getrandom(&mut out).map_err(|e| io::Error::other(e.to_string()))?;
    }
    Ok(out)
}

pub fn decode_rs_pk(b64: &str) -> Option<[u8; 32]> {
    let trimmed = b64.trim();
    if trimmed.is_empty() {
        return None;
    }
    let decoded = STANDARD.decode(trimmed).ok()?;
    let arr: [u8; 32] = decoded.try_into().ok()?;
    if VerifyingKey::from_bytes(&arr).ok()?.is_weak() {
        return None;
    }
    Some(arr)
}

pub fn encode_rs_pk(pk: &[u8; 32]) -> String {
    STANDARD.encode(pk)
}

#[cfg(test)]
pub fn ed25519_keypair() -> io::Result<([u8; 32], [u8; 32])> {
    let seed = random_bytes::<32>()?;
    let sk = SigningKey::from_bytes(&seed);
    let pk = sk.verifying_key().to_bytes();
    Ok((seed, pk))
}

pub fn x25519_keypair() -> io::Result<([u8; 32], [u8; 32])> {
    let sk_bytes = random_bytes::<32>()?;
    let sk = BoxSecretKey::from(sk_bytes);
    let pk = *sk.public_key().as_bytes();
    Ok((pk, sk_bytes))
}

/// NaCl crypto_sign wire format: [64-byte Ed25519 signature || message].
#[cfg(any(feature = "host", test))]
pub fn sign_attached(msg: &[u8], sk_seed: &[u8; 32]) -> Vec<u8> {
    let sk = SigningKey::from_bytes(sk_seed);
    let sig: Signature = sk.sign(msg);
    let mut out = Vec::with_capacity(64 + msg.len());
    out.extend_from_slice(&sig.to_bytes());
    out.extend_from_slice(msg);
    out
}

/// Verifies NaCl crypto_sign wire format and returns the inner message slice.
#[cfg(any(feature = "controller", test))]
pub fn verify_attached<'a>(signed: &'a [u8], pk: &[u8; 32]) -> Result<&'a [u8], &'static str> {
    if signed.len() < 64 {
        return Err("signed payload too short");
    }
    let vk = VerifyingKey::from_bytes(pk).map_err(|_| "invalid Ed25519 public key")?;
    if vk.is_weak() {
        return Err("weak Ed25519 public key");
    }
    let sig_bytes: [u8; 64] = signed[..64]
        .try_into()
        .map_err(|_| "bad signature length")?;
    let sig = Signature::from_bytes(&sig_bytes);
    let msg = &signed[64..];
    vk.verify_strict(msg, &sig)
        .map_err(|_| "signature mismatch")?;
    Ok(msg)
}

#[cfg(any(feature = "host", test))]
pub fn sign_id_pk(id: &str, pk_32: &[u8; 32], kx_version: u32, sk_seed: &[u8; 32]) -> Vec<u8> {
    let payload = rz::IdPk {
        id: id.to_owned(),
        pk: bytes::Bytes::copy_from_slice(pk_32),
        kx_version,
        ..Default::default()
    }
    .write_to_bytes()
    .unwrap_or_default();
    sign_attached(&payload, sk_seed)
}

#[cfg(any(feature = "controller", test))]
pub fn decode_id_pk(
    signed: &[u8],
    pk: &[u8; 32],
) -> Result<(String, [u8; 32], String, u32), &'static str> {
    let inner = verify_attached(signed, pk)?;
    let parsed = rz::IdPk::parse_from_bytes(inner).map_err(|_| "invalid IdPk protobuf")?;
    let peer_pk: [u8; 32] = parsed
        .pk
        .as_ref()
        .try_into()
        .map_err(|_| "wrong IdPk key length")?;
    Ok((
        parsed.id,
        peer_pk,
        parsed.dtls_fingerprint,
        parsed.kx_version,
    ))
}

/// RustDesk client.rs::create_symmetric_key_msg wire equivalent using SalsaBox with zero nonce.
#[cfg(any(feature = "controller", test))]
pub fn create_symmetric_key_msg(their_pk: &[u8; 32]) -> io::Result<([u8; 32], Vec<u8>, [u8; 32])> {
    let (our_pk, our_sk_bytes) = x25519_keypair()?;
    let our_sk_bytes = Zeroizing::new(our_sk_bytes);
    check_peer_key(their_pk, &our_sk_bytes).map_err(io::Error::other)?;
    let sym_key = random_bytes::<32>()?;
    let box_cipher = SalsaBox::new(
        &BoxPublicKey::from(*their_pk),
        &BoxSecretKey::from(*our_sk_bytes),
    );
    let nonce = [0u8; 24];
    let sealed = box_cipher
        .encrypt(GenericArray::from_slice(&nonce), &sym_key[..])
        .map_err(|_| io::Error::other("box seal failed"))?;
    Ok((our_pk, sealed, sym_key))
}

fn check_peer_key(their_pk: &[u8; 32], our_sk_bytes: &[u8; 32]) -> Result<(), &'static str> {
    // Enforce the contributory check also performed by the libsodium box API.
    let shared = Zeroizing::new(
        curve25519_dalek::montgomery::MontgomeryPoint(*their_pk)
            .mul_clamped(*our_sk_bytes)
            .to_bytes(),
    );
    if bool::from(shared.ct_eq(&[0u8; 32])) {
        return Err("invalid peer key");
    }
    Ok(())
}

/// RustDesk tcp.rs::Encrypt::decode wire equivalent using SalsaBox with zero nonce.
#[cfg(any(feature = "host", test))]
pub fn open_symmetric_key_msg(
    sealed: &[u8],
    their_pk: &[u8; 32],
    our_sk_bytes: &[u8; 32],
) -> Result<[u8; 32], &'static str> {
    check_peer_key(their_pk, our_sk_bytes)?;
    let box_cipher = SalsaBox::new(
        &BoxPublicKey::from(*their_pk),
        &BoxSecretKey::from(*our_sk_bytes),
    );
    let nonce = [0u8; 24];
    let plain = Zeroizing::new(
        box_cipher
            .decrypt(GenericArray::from_slice(&nonce), sealed)
            .map_err(|_| "box decryption failure")?,
    );
    plain
        .as_slice()
        .try_into()
        .map_err(|_| "invalid symmetric key length")
}

pub struct SendCipher {
    key: [u8; 32],
    seq: u64,
}

impl Drop for SendCipher {
    fn drop(&mut self) {
        self.key.zeroize();
    }
}

impl SendCipher {
    pub fn enc(&mut self, plaintext: &[u8]) -> Vec<u8> {
        self.seq += 1;
        let nonce = StreamCipher::nonce(self.seq);
        let cipher = XSalsa20Poly1305::new(GenericArray::from_slice(&self.key));
        cipher
            .encrypt(GenericArray::from_slice(&nonce), plaintext)
            .expect("XSalsa20Poly1305 encrypt")
    }
}

pub struct RecvCipher {
    key: [u8; 32],
    seq: u64,
}

impl Drop for RecvCipher {
    fn drop(&mut self) {
        self.key.zeroize();
    }
}

impl RecvCipher {
    pub fn dec(&mut self, bytes: &mut BytesMut) -> io::Result<()> {
        self.seq += 1;
        let nonce = StreamCipher::nonce(self.seq);
        let cipher = XSalsa20Poly1305::new(GenericArray::from_slice(&self.key));
        let plain = cipher
            .decrypt(GenericArray::from_slice(&nonce), bytes.as_ref())
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "decryption error"))?;
        bytes.clear();
        bytes.put_slice(&plain);
        Ok(())
    }
}

/// RustDesk hbb_common/src/tcp.rs::Encrypt (XSalsa20-Poly1305 with LE u64 sequence nonces).
pub struct StreamCipher {
    send_key: [u8; 32],
    recv_key: [u8; 32],
    send_seq: u64,
    recv_seq: u64,
}

impl Drop for StreamCipher {
    fn drop(&mut self) {
        self.send_key.zeroize();
        self.recv_key.zeroize();
    }
}

impl StreamCipher {
    pub fn split(self) -> (SendCipher, RecvCipher) {
        let send = SendCipher {
            key: self.send_key,
            seq: self.send_seq,
        };
        let recv = RecvCipher {
            key: self.recv_key,
            seq: self.recv_seq,
        };
        (send, recv)
    }

    #[cfg(test)]
    pub fn new_v0(key: [u8; 32]) -> Self {
        Self {
            send_key: key,
            recv_key: key,
            send_seq: 0,
            recv_seq: 0,
        }
    }

    pub fn new_split(key: [u8; 32], is_initiator: bool, t: &KxTranscript<'_>) -> io::Result<Self> {
        let initiator = Self::derive_subkey(&key, KX_SPLIT_INITIATOR, t)?;
        let responder = Self::derive_subkey(&key, KX_SPLIT_RESPONDER, t)?;
        let (send_key, recv_key) = if is_initiator {
            (initiator, responder)
        } else {
            (responder, initiator)
        };
        Ok(Self {
            send_key,
            recv_key,
            send_seq: 0,
            recv_seq: 0,
        })
    }

    pub fn derive_subkey(
        key: &[u8; 32],
        direction: u8,
        t: &KxTranscript<'_>,
    ) -> io::Result<[u8; 32]> {
        if t.initiator_pk.len() != 32 || t.responder_pk.len() != 32 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "key exchange transcript has wrong public key length",
            ));
        }
        let mut mac = <Blake2b256Mac as Mac>::new_from_slice(key)
            .map_err(|_| io::Error::other("blake2b init failed"))?;
        for part in [
            KX_SPLIT_CONTEXT,
            &[direction],
            &t.advertised.to_le_bytes(),
            &t.picked.to_le_bytes(),
            t.initiator_pk,
            t.responder_pk,
        ] {
            mac.update(part);
        }
        let digest = mac.finalize().into_bytes();
        let mut out = [0u8; 32];
        out.copy_from_slice(&digest);
        Ok(out)
    }

    #[cfg(test)]
    pub fn keys(&self) -> ([u8; 32], [u8; 32]) {
        (self.send_key, self.recv_key)
    }

    fn nonce(seq: u64) -> [u8; 24] {
        let mut n = [0u8; 24];
        n[..8].copy_from_slice(&seq.to_le_bytes());
        n
    }

    pub fn enc(&mut self, plaintext: &[u8]) -> Vec<u8> {
        self.send_seq += 1;
        let nonce = Self::nonce(self.send_seq);
        let cipher = XSalsa20Poly1305::new(GenericArray::from_slice(&self.send_key));
        cipher
            .encrypt(GenericArray::from_slice(&nonce), plaintext)
            .expect("XSalsa20Poly1305 encrypt")
    }

    pub fn dec(&mut self, bytes: &mut BytesMut) -> io::Result<()> {
        self.recv_seq += 1;
        let nonce = Self::nonce(self.recv_seq);
        let cipher = XSalsa20Poly1305::new(GenericArray::from_slice(&self.recv_key));
        let plain = cipher
            .decrypt(GenericArray::from_slice(&nonce), bytes.as_ref())
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "decryption error"))?;
        bytes.clear();
        bytes.put_slice(&plain);
        Ok(())
    }
}

/// RustDesk's salted first round is credential-equivalent. Never serialize it.
pub fn password_verifier(password: &str, salt: &str) -> Zeroizing<[u8; 32]> {
    let mut h1 = Sha256::new();
    h1.update(password.as_bytes());
    h1.update(salt.as_bytes());
    Zeroizing::new(h1.finalize().into())
}

fn challenge_response(verifier: &[u8; 32], challenge: &str) -> Vec<u8> {
    let mut h2 = Sha256::new();
    h2.update(verifier);
    h2.update(challenge.as_bytes());
    h2.finalize().to_vec()
}

#[cfg(any(feature = "host", test))]
pub fn verify_challenge(verifier: &[u8; 32], challenge: &str, got: &[u8]) -> bool {
    let expected = Zeroizing::new(challenge_response(verifier, challenge));
    bool::from(expected.as_slice().ct_eq(got))
}

/// RustDesk password hash: SHA256(SHA256(password || salt) || challenge).
#[cfg(any(feature = "controller", test))]
pub fn hash_password(password: &str, salt: &str, challenge: &str) -> Vec<u8> {
    if password.is_empty() {
        return Vec::new();
    }
    challenge_response(&password_verifier(password, salt), challenge)
}

#[cfg(any(feature = "host", test))]
pub fn verify_password(expected_plain: &str, salt: &str, challenge: &str, got: &[u8]) -> bool {
    if expected_plain.is_empty() {
        return false;
    }
    verify_challenge(&password_verifier(expected_plain, salt), challenge, got)
}
