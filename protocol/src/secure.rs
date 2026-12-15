//! Encryption of a session (protocol 5).
//!
//! HELLO carries the client's one-time X25519 key, WELCOME the server's
//! one-time key, its long-term key and a confirmation. Both sides compute
//!
//! ```text
//! dh1 = X25519(one-time secret, other one-time key)
//! dh2 = X25519(client one-time secret, server long-term key)   (server: long-term secret × client key)
//! prk = HMAC-SHA256("NGM5", dh1 ‖ dh2 ‖ client_share ‖ server_share ‖ server_key ‖ token LE)
//! c2s = HMAC(prk, "c2s"), s2c = HMAC(prk, "s2c"), confirm = HMAC(prk, "confirm")[..16]
//! ```
//!
//! Only the holder of the long-term secret can compute `dh2`, so a client
//! that knows the server's key (pinned on first contact, like SSH) notices a
//! man in the middle. Every packet after WELCOME travels in a SEALED packet:
//!
//! ```text
//! "NG" version 0x60 | token u32 | counter u64 | ChaCha20-Poly1305(packet) | tag[16]
//! ```
//!
//! with nonce = direction u32 LE (0 = client→server, 1 = server→client) ‖
//! counter u64 LE and the first 16 bytes as associated data. Counters start
//! at 0 and never repeat for a key; the receiver drops replays with a window.

use chacha20poly1305::aead::{Aead, KeyInit, Payload};
use chacha20poly1305::{ChaCha20Poly1305, Key, Nonce};
use hmac::{Hmac, Mac};
use sha2::Sha256;

use crate::{kind, CONFIRM_LEN, HEADER_LEN, KEY_LEN, MAGIC, PROTOCOL_VERSION};

pub const SEALED_HEADER_LEN: usize = HEADER_LEN + 4 + 8;
pub const TAG_LEN: usize = 16;
pub const DIR_C2S: u32 = 0;
pub const DIR_S2C: u32 = 1;

/// Session keys from the handshake.
#[derive(Clone, PartialEq, Eq)]
pub struct Keys {
    pub c2s: [u8; 32],
    pub s2c: [u8; 32],
    pub confirm: [u8; CONFIRM_LEN],
}

impl std::fmt::Debug for Keys {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Keys(..)")
    }
}

fn hmac(key: &[u8], parts: &[&[u8]]) -> [u8; 32] {
    let mut m = <Hmac<Sha256> as Mac>::new_from_slice(key).expect("HMAC takes any key");
    for p in parts {
        m.update(p);
    }
    m.finalize().into_bytes().into()
}

/// The public key of a secret key.
pub fn public_key(secret: &[u8; KEY_LEN]) -> [u8; KEY_LEN] {
    x25519_dalek::x25519(*secret, x25519_dalek::X25519_BASEPOINT_BYTES)
}

/// X25519(secret, public); `None` for a low-order (all-zero) result.
pub fn dh(secret: &[u8; KEY_LEN], public: &[u8; KEY_LEN]) -> Option<[u8; 32]> {
    let s = x25519_dalek::x25519(*secret, *public);
    // An all-zero result means a low-order key: refuse it.
    (s != [0; 32]).then_some(s)
}

fn derive(
    dh1: &[u8; 32],
    dh2: &[u8; 32],
    client_share: &[u8; KEY_LEN],
    server_share: &[u8; KEY_LEN],
    server_key: &[u8; KEY_LEN],
    token: u32,
) -> Keys {
    let prk = hmac(
        b"NGM5",
        &[
            dh1,
            dh2,
            client_share,
            server_share,
            server_key,
            &token.to_le_bytes(),
        ],
    );
    let confirm = hmac(&prk, &[b"confirm"]);
    Keys {
        c2s: hmac(&prk, &[b"c2s"]),
        s2c: hmac(&prk, &[b"s2c"]),
        confirm: confirm[..CONFIRM_LEN].try_into().unwrap(),
    }
}

/// Server side. `None` if the client's key is unusable.
pub fn server_keys(
    long_term_secret: &[u8; KEY_LEN],
    one_time_secret: &[u8; KEY_LEN],
    client_share: &[u8; KEY_LEN],
    token: u32,
) -> Option<Keys> {
    let dh1 = dh(one_time_secret, client_share)?;
    let dh2 = dh(long_term_secret, client_share)?;
    Some(derive(
        &dh1,
        &dh2,
        client_share,
        &public_key(one_time_secret),
        &public_key(long_term_secret),
        token,
    ))
}

/// Client side. `None` if a server key is unusable.
pub fn client_keys(
    one_time_secret: &[u8; KEY_LEN],
    server_share: &[u8; KEY_LEN],
    server_key: &[u8; KEY_LEN],
    token: u32,
) -> Option<Keys> {
    let dh1 = dh(one_time_secret, server_share)?;
    let dh2 = dh(one_time_secret, server_key)?;
    Some(derive(
        &dh1,
        &dh2,
        &public_key(one_time_secret),
        server_share,
        server_key,
        token,
    ))
}

fn nonce(dir: u32, counter: u64) -> [u8; 12] {
    let mut n = [0u8; 12];
    n[..4].copy_from_slice(&dir.to_le_bytes());
    n[4..].copy_from_slice(&counter.to_le_bytes());
    n
}

/// Wraps an encoded packet into a SEALED packet.
pub fn seal(key: &[u8; 32], dir: u32, token: u32, counter: u64, packet: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(SEALED_HEADER_LEN + packet.len() + TAG_LEN);
    out.extend_from_slice(&MAGIC);
    out.push(PROTOCOL_VERSION);
    out.push(kind::SEALED);
    out.extend_from_slice(&token.to_le_bytes());
    out.extend_from_slice(&counter.to_le_bytes());
    let ct = ChaCha20Poly1305::new(Key::from_slice(key))
        .encrypt(
            Nonce::from_slice(&nonce(dir, counter)),
            Payload {
                msg: packet,
                aad: &out[..SEALED_HEADER_LEN],
            },
        )
        .expect("encrypting a packet cannot fail");
    out.extend_from_slice(&ct);
    out
}

/// True if `datagram` looks like a SEALED packet of this protocol version.
pub fn is_sealed(datagram: &[u8]) -> bool {
    datagram.len() >= SEALED_HEADER_LEN + TAG_LEN
        && datagram[..2] == MAGIC
        && datagram[2] == PROTOCOL_VERSION
        && datagram[3] == kind::SEALED
}

/// Session token and counter of a SEALED packet (not yet authenticated).
pub fn sealed_header(datagram: &[u8]) -> Option<(u32, u64)> {
    if !is_sealed(datagram) {
        return None;
    }
    let token = u32::from_le_bytes(datagram[4..8].try_into().unwrap());
    let counter = u64::from_le_bytes(datagram[8..16].try_into().unwrap());
    Some((token, counter))
}

/// Decrypts a SEALED packet: the counter and the packet inside, or `None` if
/// it was not made with `key` or was changed on the way.
pub fn open(key: &[u8; 32], dir: u32, datagram: &[u8]) -> Option<(u64, Vec<u8>)> {
    let (_, counter) = sealed_header(datagram)?;
    let pt = ChaCha20Poly1305::new(Key::from_slice(key))
        .decrypt(
            Nonce::from_slice(&nonce(dir, counter)),
            Payload {
                msg: &datagram[SEALED_HEADER_LEN..],
                aad: &datagram[..SEALED_HEADER_LEN],
            },
        )
        .ok()?;
    Some((counter, pt))
}

/// Accepts every counter once, also out of order within the last 64.
#[derive(Debug, Default, Clone)]
pub struct ReplayWindow {
    top: u64,
    /// bit i = `top - i` was seen.
    seen: u64,
    any: bool,
}

impl ReplayWindow {
    /// True (and remembered) if `counter` is new.
    pub fn accept(&mut self, counter: u64) -> bool {
        if !self.any {
            self.any = true;
            self.top = counter;
            self.seen = 1;
            return true;
        }
        if counter > self.top {
            let shift = counter - self.top;
            self.seen = if shift >= 64 { 0 } else { self.seen << shift };
            self.seen |= 1;
            self.top = counter;
            return true;
        }
        let back = self.top - counter;
        if back >= 64 || self.seen & (1 << back) != 0 {
            return false;
        }
        self.seen |= 1 << back;
        true
    }
}

/// Fingerprint of a server key as people compare it: 8 groups of 4 hex digits
/// of SHA-256(key).
pub fn fingerprint(server_key: &[u8; KEY_LEN]) -> String {
    use sha2::Digest;
    let h = Sha256::digest(server_key);
    h[..16]
        .chunks(2)
        .map(|c| format!("{:02x}{:02x}", c[0], c[1]))
        .collect::<Vec<_>>()
        .join(":")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex32(s: &str) -> [u8; 32] {
        let v: Vec<u8> = (0..32)
            .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap())
            .collect();
        v.try_into().unwrap()
    }

    #[test]
    fn rfc7748_vector() {
        let a = hex32("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
        let b = hex32("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
        assert_eq!(
            public_key(&a),
            hex32("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")
        );
        assert_eq!(
            dh(&a, &public_key(&b)).unwrap(),
            hex32("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742")
        );
        assert!(dh(&a, &[0; 32]).is_none());
    }

    /// The same keys and packet as `test_crypto_session` in the C tests: both
    /// sides must produce these bytes.
    pub(crate) fn shared_session() -> (Keys, Vec<u8>) {
        let server_lt = [0x11u8; 32];
        let server_ot = [0x22u8; 32];
        let client_ot = [0x33u8; 32];
        let token = 0x01020304;
        let c = client_keys(
            &client_ot,
            &public_key(&server_ot),
            &public_key(&server_lt),
            token,
        )
        .unwrap();
        let s = server_keys(&server_lt, &server_ot, &public_key(&client_ot), token).unwrap();
        assert_eq!(c, s);
        let sealed = seal(&c.c2s, DIR_C2S, token, 7, b"NG\x05\x20hello");
        (c, sealed)
    }

    #[test]
    fn handshake_and_seal_match_c_core() {
        let (k, sealed) = shared_session();
        let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
        // Same values in client/core/tests/test_core.c (test_crypto_session).
        assert_eq!(
            hex(&k.c2s),
            "6172fb7d28f29cb952d8aad48d1f01e8c2ce4bd5f262213a5b4469d30612ca96"
        );
        assert_eq!(hex(&k.confirm), "f7d860e75eb74af6790b9df92adf4f26");
        assert_eq!(
            hex(&sealed),
            "4e470660040302010700000000000000d5ff62e4060bff53436b124bc868af66f464f8aa54a85a4a99"
        );
    }

    #[test]
    fn open_rejects_changes_and_wrong_direction() {
        let (k, sealed) = shared_session();
        let (counter, pt) = open(&k.c2s, DIR_C2S, &sealed).unwrap();
        assert_eq!((counter, pt.as_slice()), (7, &b"NG\x05\x20hello"[..]));
        assert!(open(&k.c2s, DIR_S2C, &sealed).is_none());
        assert!(open(&k.s2c, DIR_C2S, &sealed).is_none());
        for i in 0..sealed.len() {
            let mut bad = sealed.clone();
            bad[i] ^= 0x40;
            assert!(open(&k.c2s, DIR_C2S, &bad).is_none(), "byte {i}");
        }
        assert!(open(&k.c2s, DIR_C2S, &sealed[..sealed.len() - 1]).is_none());
    }

    #[test]
    fn replay_window() {
        let mut w = ReplayWindow::default();
        assert!(w.accept(5));
        assert!(!w.accept(5));
        assert!(w.accept(3));
        assert!(!w.accept(3));
        assert!(w.accept(100));
        assert!(!w.accept(36)); // 64 behind: too old
        assert!(w.accept(37));
        assert!(w.accept(1000));
        assert!(!w.accept(100));
    }

    #[test]
    fn fingerprint_format() {
        let f = fingerprint(&[0; 32]);
        assert_eq!(f.len(), 8 * 4 + 7);
        assert_eq!(f.matches(':').count(), 7);
    }
}
