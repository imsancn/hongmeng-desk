// SPDX-License-Identifier: AGPL-3.0-only
//! KaihongOS remote desktop core with opt-in, time-limited local preauthorization.
//! Feature `host` exports the controlled-end C ABI; feature `controller` exports
//! the controller C ABI. All OS capture, decoding, and input injection stay in native adapters.
#[allow(dead_code)] // Upstream also exposes raw forwarding, unused here.
#[path = "../upstream/bytes_codec.rs"]
mod bytes_codec;
#[cfg(any(feature = "controller", test))]
mod controller;
mod crypto;
#[cfg(feature = "controller")]
mod ctrl_ffi;
#[cfg(feature = "host")]
mod ffi;
#[cfg(any(feature = "host", test))]
mod host;
#[cfg(any(feature = "host", test))]
mod input;
#[cfg(any(feature = "host", test))]
mod network;
mod perf;
#[cfg(any(feature = "host", test))]
mod protocol;
mod transport;
#[cfg(any(feature = "host", test))]
mod unattended;

const CODE_LEN: usize = 6;

// A unified app exposes both adapters. Serialize the cross-role check and
// publication of a new session, even when called from different JS contexts.
#[cfg(all(feature = "host", feature = "controller"))]
static START_SESSION: std::sync::Mutex<()> = std::sync::Mutex::new(());

mod wire {
    include!(concat!(env!("OUT_DIR"), "/protos/mod.rs"));
}

#[cfg(test)]
mod tests;
