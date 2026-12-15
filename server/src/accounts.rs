//! Accounts: every player logs in (or creates an account once) before
//! joining the world. The server gives each account a fixed id that scripts
//! use for save games (`GetPlayerAccountId`), bans and admins
//! (`account:<id>`).
//!
//! The password never travels: the client turns it into a key with
//! PBKDF2-HMAC-SHA256 (salt = this server's salt ‖ lower-case account name,
//! `AUTH_ITERATIONS` rounds). Creating an account sends that key once; a
//! login only sends HMAC-SHA256(key, nonce ‖ session token) for a fresh
//! nonce, so a recorded login cannot be replayed. The key is stored, not the
//! password: a stolen `accounts.json` lets someone log in *on this server*,
//! but does not reveal the password. Without an encrypted connection, the
//! one message that creates an account can be read on the way – use a
//! password used nowhere else.
//!
//! With `accounts = "central"` players log in with their NextGenM account
//! (a ticket of the central server); the store then only maps the central
//! account to this server's id ([`AccountStore::link_central`]). Modded
//! servers also keep each account's character name here.

use hmac::{Hmac, Mac};
use ngm_protocol::{is_valid_account_name, AUTH_SALT_LEN};
use serde::{Deserialize, Serialize};
use sha2::Sha256;
use std::collections::HashMap;
use std::fs;
use std::path::PathBuf;

type HmacSha256 = Hmac<Sha256>;

pub fn hmac_sha256(key: &[u8], msg: &[u8]) -> [u8; 32] {
    let mut m = HmacSha256::new_from_slice(key).expect("HMAC takes any key length");
    m.update(msg);
    m.finalize().into_bytes().into()
}

/// PBKDF2-HMAC-SHA256 with a 32-byte result (what clients compute).
pub fn pbkdf2_sha256(password: &[u8], salt: &[u8], iterations: u32) -> [u8; 32] {
    let mut s = salt.to_vec();
    s.extend_from_slice(&1u32.to_be_bytes());
    let mut u = hmac_sha256(password, &s);
    let mut out = u;
    for _ in 1..iterations {
        u = hmac_sha256(password, &u);
        for (o, x) in out.iter_mut().zip(u.iter()) {
            *o ^= x;
        }
    }
    out
}

/// The key a client derives for `account` on a server with `salt`.
pub fn account_key(password: &str, salt: &[u8; AUTH_SALT_LEN], account: &str) -> [u8; 32] {
    let mut s = salt.to_vec();
    s.extend_from_slice(account.to_lowercase().as_bytes());
    pbkdf2_sha256(password.as_bytes(), &s, ngm_protocol::AUTH_ITERATIONS)
}

/// What a client proves on login.
pub fn login_proof(key: &[u8; 32], nonce: &[u8; 32], token: u32) -> [u8; 32] {
    let mut msg = nonce.to_vec();
    msg.extend_from_slice(&token.to_le_bytes());
    hmac_sha256(key, &msg)
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn unhex<const N: usize>(s: &str) -> Option<[u8; N]> {
    if s.len() != N * 2 {
        return None;
    }
    let mut out = [0u8; N];
    for (i, o) in out.iter_mut().enumerate() {
        *o = u8::from_str_radix(s.get(2 * i..2 * i + 2)?, 16).ok()?;
    }
    Some(out)
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Account {
    pub id: u32,
    pub name: String,
    /// hex of the client's PBKDF2 key
    key: String,
    pub created: u64,
    #[serde(default)]
    pub last_login: u64,
    /// Id at the central account server (0 = an account of this server).
    #[serde(default, skip_serializing_if = "is_zero")]
    pub central: u32,
    /// Character name on this server ("First Last", modded servers).
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub character: String,
}

fn is_zero(v: &u32) -> bool {
    *v == 0
}

#[derive(Serialize, Deserialize)]
struct File {
    salt: String,
    next_id: u32,
    accounts: Vec<Account>,
}

pub struct AccountStore {
    path: PathBuf,
    salt: [u8; AUTH_SALT_LEN],
    next_id: u32,
    accounts: Vec<Account>,
    /// Wrong passwords per account id: (count, locked until unix time).
    fails: HashMap<u32, (u32, u64)>,
}

/// Wrong passwords before an account is locked; the lock starts at
/// `LOCK_SECS` and doubles with every further wrong password.
const FREE_TRIES: u32 = 10;
const LOCK_SECS: u64 = 30;

#[derive(Debug, PartialEq, Eq)]
pub enum AuthError {
    WrongPassword,
    /// Too many wrong passwords: no logins for a while.
    Locked,
    Unknown,
    NameTaken,
    InvalidName,
}

impl AccountStore {
    /// Loads `accounts.json`, or starts a new store with a fresh salt.
    pub fn load(path: PathBuf) -> AccountStore {
        if let Ok(text) = fs::read_to_string(&path) {
            match serde_json::from_str::<File>(&text) {
                Ok(f) => {
                    if let Some(salt) = unhex::<AUTH_SALT_LEN>(&f.salt) {
                        return AccountStore {
                            path,
                            salt,
                            next_id: f.next_id.max(1),
                            accounts: f.accounts,
                            fails: HashMap::new(),
                        };
                    }
                    tracing::error!(file = %path.display(), "bad salt in the account file");
                }
                Err(e) => tracing::error!(file = %path.display(), "cannot read the accounts: {e}"),
            }
            // Never overwrite a file we could not read: accounts would be lost.
            let backup = path.with_extension(format!("broken-{}.json", crate::admin::unix_now()));
            let _ = fs::rename(&path, &backup);
            tracing::error!(backup = %backup.display(), "the unreadable account file was kept aside");
        }
        let s = AccountStore {
            path,
            salt: rand::random(),
            next_id: 1,
            accounts: vec![],
            fails: HashMap::new(),
        };
        s.save();
        s
    }

    pub fn salt(&self) -> [u8; AUTH_SALT_LEN] {
        self.salt
    }

    pub fn len(&self) -> usize {
        self.accounts.len()
    }

    pub fn is_empty(&self) -> bool {
        self.accounts.is_empty()
    }

    pub fn get(&self, id: u32) -> Option<&Account> {
        self.accounts.iter().find(|a| a.id == id)
    }

    fn find(&self, name: &str) -> Option<&Account> {
        let n = name.to_lowercase();
        self.accounts
            .iter()
            .find(|a| a.central == 0 && a.name.to_lowercase() == n)
    }

    /// This server's account of central account `central` (created on the
    /// first join; the name follows the central account).
    pub fn link_central(&mut self, central: u32, name: &str, now: u64) -> &Account {
        let idx = match self.accounts.iter().position(|a| a.central == central) {
            Some(i) => i,
            None => {
                self.accounts.push(Account {
                    id: self.next_id,
                    name: String::new(),
                    key: String::new(),
                    created: now,
                    last_login: now,
                    central,
                    character: String::new(),
                });
                self.next_id += 1;
                self.accounts.len() - 1
            }
        };
        let a = &mut self.accounts[idx];
        a.name = name.to_string();
        a.last_login = now;
        self.save();
        &self.accounts[idx]
    }

    /// Sets the character name of account `id` ("First Last"). Err(true) if
    /// another account on this server has it already.
    pub fn set_character(&mut self, id: u32, full: &str) -> Result<(), bool> {
        let lower = full.to_lowercase();
        if self
            .accounts
            .iter()
            .any(|a| a.id != id && a.character.to_lowercase() == lower)
        {
            return Err(true);
        }
        let a = self.accounts.iter_mut().find(|a| a.id == id).ok_or(false)?;
        a.character = full.to_string();
        self.save();
        Ok(())
    }

    pub fn register(
        &mut self,
        name: &str,
        key: &[u8; 32],
        now: u64,
    ) -> Result<&Account, AuthError> {
        if !is_valid_account_name(name) {
            return Err(AuthError::InvalidName);
        }
        if self.find(name).is_some() {
            return Err(AuthError::NameTaken);
        }
        let id = self.next_id;
        self.next_id += 1;
        self.accounts.push(Account {
            id,
            name: name.to_string(),
            key: hex(key),
            created: now,
            last_login: now,
            central: 0,
            character: String::new(),
        });
        self.save();
        Ok(self.accounts.last().unwrap())
    }

    pub fn login(
        &mut self,
        name: &str,
        nonce: &[u8; 32],
        token: u32,
        proof: &[u8; 32],
        now: u64,
    ) -> Result<&Account, AuthError> {
        let acc = self.find(name).ok_or(AuthError::Unknown)?;
        let id = acc.id;
        if self.fails.get(&id).is_some_and(|f| now < f.1) {
            return Err(AuthError::Locked);
        }
        let key = unhex::<32>(&acc.key).ok_or(AuthError::WrongPassword)?;
        let want = login_proof(&key, nonce, token);
        // compare without leaking where they differ
        if want.iter().zip(proof).fold(0u8, |a, (x, y)| a | (x ^ y)) != 0 {
            let f = self.fails.entry(id).or_insert((0, 0));
            f.0 += 1;
            if f.0 >= FREE_TRIES {
                f.1 = now + (LOCK_SECS << (f.0 - FREE_TRIES).min(10));
            }
            return Err(AuthError::WrongPassword);
        }
        self.fails.remove(&id);
        let a = self.accounts.iter_mut().find(|a| a.id == id).unwrap();
        a.last_login = now;
        self.save();
        Ok(self.get(id).unwrap())
    }

    fn save(&self) {
        let f = File {
            salt: hex(&self.salt),
            next_id: self.next_id,
            accounts: self.accounts.clone(),
        };
        if let Some(dir) = self.path.parent() {
            let _ = fs::create_dir_all(dir);
        }
        let tmp = self.path.with_extension("json.tmp");
        let ok = serde_json::to_string_pretty(&f)
            .ok()
            .and_then(|t| fs::write(&tmp, t).ok())
            .and_then(|_| fs::rename(&tmp, &self.path).ok());
        if ok.is_none() {
            tracing::error!(file = %self.path.display(), "cannot save the accounts (is data_dir writable?)");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crypto_vectors() {
        // RFC 7914 section 11 / common PBKDF2-HMAC-SHA256 vectors (same in the C test)
        assert_eq!(
            hex(&pbkdf2_sha256(b"password", b"salt", 1)),
            "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"
        );
        assert_eq!(
            hex(&pbkdf2_sha256(b"password", b"salt", 4096)),
            "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a"
        );
        // the account key and login proof (same values in the C test)
        let salt: [u8; 16] = std::array::from_fn(|i| i as u8 + 1);
        let key = account_key("geheim-123", &salt, "Benni");
        assert_eq!(
            hex(&key),
            "c5a607128d33bc5186d3cb4041027cfbe8dc2ff49304fa0efb1c5b59ceb67cd9"
        );
        assert_eq!(
            hex(&login_proof(&key, &[9; 32], 77)),
            "4fe5d6458a8f76673daba56a6f6012ee0c206bbf7664513c37ba397b375a4dc3"
        );
        // RFC 4231 test case 2
        assert_eq!(
            hex(&hmac_sha256(b"Jefe", b"what do ya want for nothing?")),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"
        );
    }

    #[test]
    fn wrong_passwords_lock_the_account_for_a_while() {
        let d = std::env::temp_dir().join(format!("ngm-lock-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        let mut s = AccountStore::load(d.join("accounts.json"));
        let key = account_key("right", &s.salt(), "Benni");
        s.register("Benni", &key, 1).unwrap();
        let good = login_proof(&key, &[1; 32], 7);
        for _ in 0..FREE_TRIES {
            assert_eq!(
                s.login("Benni", &[1; 32], 7, &[0; 32], 100).unwrap_err(),
                AuthError::WrongPassword
            );
        }
        // even the right password waits now
        assert_eq!(
            s.login("Benni", &[1; 32], 7, &good, 100).unwrap_err(),
            AuthError::Locked
        );
        assert!(s
            .login("Benni", &[1; 32], 7, &good, 100 + LOCK_SECS)
            .is_ok());
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn register_login_and_persist() {
        let d = std::env::temp_dir().join(format!("ngm-acc-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        let mut s = AccountStore::load(d.join("accounts.json"));
        let salt = s.salt();
        let key = account_key("geheim123", &salt, "Benni");
        assert_eq!(s.register("Benni", &key, 1).unwrap().id, 1);
        assert_eq!(
            s.register("benni", &key, 1).unwrap_err(),
            AuthError::NameTaken
        );
        assert_eq!(
            s.register("x", &key, 1).unwrap_err(),
            AuthError::InvalidName
        );
        let other = account_key("pw", &salt, "Lucia");
        assert_eq!(s.register("Lucia", &other, 2).unwrap().id, 2);

        // a fresh store from disk: same salt, same accounts
        let mut s = AccountStore::load(d.join("accounts.json"));
        assert_eq!(s.salt(), salt);
        let nonce = [9u8; 32];
        let good = login_proof(&key, &nonce, 77);
        assert_eq!(s.login("BENNI", &nonce, 77, &good, 5).unwrap().id, 1);
        assert_eq!(
            s.login("Benni", &nonce, 78, &good, 5).unwrap_err(),
            AuthError::WrongPassword,
            "bound to the session"
        );
        let bad = login_proof(&account_key("falsch", &salt, "Benni"), &nonce, 77);
        assert_eq!(
            s.login("Benni", &nonce, 77, &bad, 5).unwrap_err(),
            AuthError::WrongPassword
        );
        assert_eq!(
            s.login("Nobody", &nonce, 77, &good, 5).unwrap_err(),
            AuthError::Unknown
        );
        assert_eq!(s.get(1).unwrap().last_login, 5);

        // an unreadable file is kept aside, never overwritten
        fs::write(d.join("accounts.json"), "{broken").unwrap();
        let s = AccountStore::load(d.join("accounts.json"));
        assert!(s.is_empty());
        assert!(fs::read_dir(&d)
            .unwrap()
            .flatten()
            .any(|e| e.file_name().to_string_lossy().contains("broken")));
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn central_links_and_characters() {
        let d = std::env::temp_dir().join(format!("ngm-central-link-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        let mut s = AccountStore::load(d.join("accounts.json"));
        let key = account_key("pw-local", &s.salt(), "Benni");
        s.register("Benni", &key, 1).unwrap();
        let id = s.link_central(500, "Benni", 2).id;
        assert_eq!(id, 2, "own id, separate from the local account");
        assert_eq!(s.link_central(500, "Benni2", 3).id, id, "stable");
        assert_eq!(s.get(id).unwrap().name, "Benni2");
        // a central account cannot be used for a local login
        assert_eq!(
            s.login("Benni2", &[0; 32], 0, &[0; 32], 4).unwrap_err(),
            AuthError::Unknown
        );
        let other = s.link_central(501, "Lucia", 5).id;
        s.set_character(id, "Jason Duval").unwrap();
        assert_eq!(s.set_character(other, "jason duval"), Err(true));
        s.set_character(other, "Lucia Caminos").unwrap();
        let s = AccountStore::load(d.join("accounts.json"));
        assert_eq!(s.get(id).unwrap().character, "Jason Duval");
        assert_eq!(s.get(other).unwrap().central, 501);
        fs::remove_dir_all(d).unwrap();
    }
}
