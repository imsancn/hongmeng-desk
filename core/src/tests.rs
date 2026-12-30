// SPDX-License-Identifier: AGPL-3.0-only
use super::crypto;
mod controller;
mod session;

#[test]
fn crypto_matches_rustdesk_upstream_wire_vectors() {
    let hex = |b: &[u8]| b.iter().map(|b| format!("{b:02x}")).collect::<String>();
    let key = [0x11u8; 32];
    // Official vector from rustdesk/libs/hbb_common/src/tcp.rs:427-432
    assert_eq!(
        hex(&crypto::StreamCipher::new_v0(key).enc(b"hello")),
        "3b768f827fdcc4af555b9e42533be6611e2c333481"
    );
    let mut t = crypto::KxTranscript {
        initiator_pk: &[0x22u8; 32],
        responder_pk: &[0x33u8; 32],
        advertised: 1,
        picked: 1,
    };
    // Official vectors from rustdesk/libs/hbb_common/src/tcp.rs:439-457
    let c1 = crypto::StreamCipher::new_split(key, true, &t).unwrap();
    let (s1, r1) = c1.keys();
    assert_eq!(
        hex(&s1),
        "c189ec6e1935c0751cfc85a0f075405cae507d7925bb19687caf56cbb54e0ecf"
    );
    assert_eq!(
        hex(&r1),
        "8a62648e9195cb10ea900c0a24d2a166c1e982347a2dc6833c3e756bf5715d36"
    );
    t.advertised = 3;
    let c2 = crypto::StreamCipher::new_split(key, true, &t).unwrap();
    let (s2, r2) = c2.keys();
    assert_eq!(
        hex(&s2),
        "25b0778ae600f9731c7fa457d1cc5d40071b0aa3d34c90b53e1d5344b0e7123a"
    );
    assert_eq!(
        hex(&r2),
        "5bbde0ac6a708d4cd1ff807125d79cb6030bde62f7a66b6cc1a79e31bd657756"
    );
}

#[test]
fn crypto_ed25519_id_pk_salsabox_and_password_auth() {
    let (sk, pk) = crypto::ed25519_keypair().unwrap();
    let b64 = crypto::encode_rs_pk(&pk);
    assert_eq!(crypto::decode_rs_pk(&b64), Some(pk));
    assert_eq!(crypto::decode_rs_pk("not-a-key"), None);

    let (x_pk, x_sk) = crypto::x25519_keypair().unwrap();
    let signed = crypto::sign_id_pk("peer-123", &x_pk, 1, &sk);
    let (id, dec_pk, _, kx) = crypto::decode_id_pk(&signed, &pk).unwrap();
    assert_eq!((id.as_str(), dec_pk, kx), ("peer-123", x_pk, 1));
    let mut bad = signed.clone();
    bad[0] ^= 0x55;
    assert!(crypto::decode_id_pk(&bad, &pk).is_err());

    let (c_pk, sealed, sym_a) = crypto::create_symmetric_key_msg(&x_pk).unwrap();
    let sym_b = crypto::open_symmetric_key_msg(&sealed, &c_pk, &x_sk).unwrap();
    assert_eq!(sym_a, sym_b);

    let h = crypto::hash_password("s3cr3t", "salt-x", "chal-y");
    assert_eq!(h.len(), 32);
    assert!(crypto::verify_password("s3cr3t", "salt-x", "chal-y", &h));
    assert!(!crypto::verify_password("wrong", "salt-x", "chal-y", &h));
}

#[cfg(all(feature = "host", feature = "controller"))]
pub(crate) static FFI_TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

#[cfg(all(feature = "host", feature = "controller"))]
#[test]
fn unified_ffi_prevents_concurrent_roles_and_releases_cleanly() {
    let _guard = FFI_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let probe = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let port = probe.local_addr().unwrap().port();
    assert!(port >= 1024);
    drop(probe);

    let addr = std::ffi::CString::new(format!("127.0.0.1:{port}")).unwrap();
    let empty = c"";

    crate::ffi::hm_close();
    crate::ctrl_ffi::ctrl_disconnect();

    let rc = unsafe {
        crate::ffi::hm_begin(
            0,
            addr.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            1280,
            720,
            true,
            empty.as_ptr(),
            0,
        )
    };
    assert_eq!(rc, crate::host::Failure::None as i32);

    let busy_ctrl = unsafe {
        crate::ctrl_ffi::ctrl_connect(
            0,
            addr.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            2,
            true,
            false,
        )
    };
    assert_eq!(busy_ctrl, crate::controller::CtrlFailure::Busy as i32);

    crate::ffi::hm_close();
    assert_eq!(crate::ffi::hm_status().phase, 0);

    let srv = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
    let srv_addr = std::ffi::CString::new(srv.local_addr().unwrap().to_string()).unwrap();
    let handle = std::thread::spawn(move || {
        let (_s, _) = srv.accept().unwrap();
        std::thread::sleep(std::time::Duration::from_millis(150));
    });

    let ctrl_rc = unsafe {
        crate::ctrl_ffi::ctrl_connect(
            0,
            srv_addr.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            2,
            true,
            false,
        )
    };
    assert_eq!(ctrl_rc, crate::controller::CtrlFailure::None as i32);

    let busy_host = unsafe {
        crate::ffi::hm_begin(
            0,
            addr.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            empty.as_ptr(),
            1280,
            720,
            true,
            empty.as_ptr(),
            0,
        )
    };
    assert_eq!(busy_host, crate::host::Failure::Busy as i32);

    crate::ctrl_ffi::ctrl_disconnect();
    let _ = handle.join();
    assert_eq!(crate::ctrl_ffi::ctrl_status().phase, 0);
}
