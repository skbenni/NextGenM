//! Login tickets of the central account server (protocol 6).
//!
//! After a login the central server signs a ticket with its Ed25519 key:
//!
//! ```text
//! "NGT1" | u32 account_id | str account | u64 issued | u64 expires |
//! key holder (X25519 public key) | Ed25519 signature (64) over everything before
//! ```
//!
//! Game servers check the signature with the central public key from their
//! config, so a login works without asking the central server. The ticket
//! alone is not enough: the client also proves that it holds the secret of
//! `holder`, bound to the server's key and the session ([`proof`]). A server
//! that receives a ticket therefore cannot use it on another server.

use crate::{Reader, Writer, KEY_LEN};
use ed25519_dalek::{Signature, Signer, Verifier};
pub use ed25519_dalek::{SigningKey, VerifyingKey};
use hmac::{Hmac, Mac};
use sha2::Sha256;

const MAGIC: &[u8; 4] = b"NGT1";
const SIG_LEN: usize = 64;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Ticket {
    pub account_id: u32,
    pub account: String,
    /// Unix seconds.
    pub issued: u64,
    pub expires: u64,
    /// X25519 public key of the client the ticket belongs to.
    pub holder: [u8; KEY_LEN],
}

impl Ticket {
    fn body(&self) -> Vec<u8> {
        let mut w = Writer(MAGIC.to_vec());
        w.u32(self.account_id);
        // account names are at most 24 bytes (is_valid_account_name)
        w.u8(self.account.len().min(255) as u8);
        w.0.extend_from_slice(&self.account.as_bytes()[..self.account.len().min(255)]);
        w.u64(self.issued);
        w.u64(self.expires);
        w.0.extend_from_slice(&self.holder);
        w.0
    }

    /// The signed ticket bytes.
    pub fn sign(&self, key: &SigningKey) -> Vec<u8> {
        let mut b = self.body();
        let sig = key.sign(&b);
        b.extend_from_slice(&sig.to_bytes());
        b
    }

    /// Parses `bytes` and checks the signature. Expiry is the caller's.
    pub fn verify(bytes: &[u8], central: &VerifyingKey) -> Option<Ticket> {
        let split = bytes.len().checked_sub(SIG_LEN)?;
        let (body, sig) = bytes.split_at(split);
        let sig = Signature::from_bytes(sig.try_into().ok()?);
        central.verify(body, &sig).ok()?;
        let mut r = Reader { buf: body, pos: 0 };
        if r.take(4).ok()? != MAGIC {
            return None;
        }
        let account_id = r.u32().ok()?;
        let n = r.u8().ok()? as usize;
        let account = String::from_utf8(r.take(n).ok()?.to_vec()).ok()?;
        let t = Ticket {
            account_id,
            account,
            issued: r.u64().ok()?,
            expires: r.u64().ok()?,
            holder: r.take(KEY_LEN).ok()?.try_into().ok()?,
        };
        (r.pos == body.len()).then_some(t)
    }

    /// Valid at `now` (unix seconds), allowing 5 minutes of clock difference.
    pub fn is_current(&self, now: u64) -> bool {
        self.issued <= now + 300 && now < self.expires
    }
}

/// What the client proves with its ticket:
/// HMAC-SHA256(shared, nonce ‖ token as u32 LE), shared = X25519(holder
/// secret, server_key) = X25519(server secret, holder).
pub fn proof(shared: &[u8; 32], nonce: &[u8; 32], token: u32) -> [u8; 32] {
    let mut m = Hmac::<Sha256>::new_from_slice(shared).expect("any key length");
    m.update(nonce);
    m.update(&token.to_le_bytes());
    m.finalize().into_bytes().into()
}

/// Parses a 64-digit hex Ed25519 public key (config `central_key`).
pub fn parse_public_key(hex: &str) -> Option<VerifyingKey> {
    let hex = hex.trim();
    if hex.len() != 64 {
        return None;
    }
    let mut b = [0u8; 32];
    for (i, o) in b.iter_mut().enumerate() {
        *o = u8::from_str_radix(hex.get(2 * i..2 * i + 2)?, 16).ok()?;
    }
    VerifyingKey::from_bytes(&b).ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sign_verify_and_tamper() {
        let key = SigningKey::from_bytes(&[7; 32]);
        let t = Ticket {
            account_id: 42,
            account: "Benni".into(),
            issued: 1000,
            expires: 2000,
            holder: [9; 32],
        };
        let b = t.sign(&key);
        assert_eq!(Ticket::verify(&b, &key.verifying_key()), Some(t.clone()));
        for i in 0..b.len() {
            let mut bad = b.clone();
            bad[i] ^= 1;
            assert_eq!(Ticket::verify(&bad, &key.verifying_key()), None, "byte {i}");
        }
        let other = SigningKey::from_bytes(&[8; 32]).verifying_key();
        assert_eq!(Ticket::verify(&b, &other), None);
        assert_eq!(Ticket::verify(&b[..10], &other), None);
        assert!(
            t.is_current(1500) && t.is_current(700) && !t.is_current(2000) && !t.is_current(600)
        );
        let hex: String = key
            .verifying_key()
            .to_bytes()
            .iter()
            .map(|x| format!("{x:02x}"))
            .collect();
        assert_eq!(parse_public_key(&hex), Some(key.verifying_key()));
        assert_eq!(parse_public_key("zz"), None);
    }

    #[test]
    fn proof_vector() {
        // same value in client/core/tests/test_core.c
        let p = proof(&[3; 32], &[4; 32], 0x01020304);
        let hex: String = p.iter().map(|x| format!("{x:02x}")).collect();
        assert_eq!(hex, PROOF_VECTOR);
    }
    const PROOF_VECTOR: &str = "4cfd1cdce3733ea8c6c1e5a622d761adacbbbc7bb731f53e589ae727cbbbd52d";
}
