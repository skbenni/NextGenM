//! Accounts and the official server list, kept in `central.json`.
//!
//! Clients (game and website) never send the password: they send
//! key = PBKDF2-HMAC-SHA256(password, CENTRAL_SALT ‖ lower-case name,
//! 20 000 rounds). The store keeps only an Argon2id hash of that key, so a
//! stolen file neither reveals passwords nor lets anyone log in.

use argon2::password_hash::{PasswordHash, PasswordHasher, PasswordVerifier, SaltString};
use argon2::{Algorithm, Argon2, Params, Version};
use ngm_protocol::is_valid_account_name;
use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::fs;
use std::path::PathBuf;

/// Wrong passwords before an account is locked; the lock starts at
/// `LOCK_SECS` and doubles with every further wrong password (as on game servers).
const FREE_TRIES: u32 = 10;
const LOCK_SECS: u64 = 30;
/// Servers one account may put on the official list.
pub const MAX_SERVERS_PER_ACCOUNT: usize = 5;
/// Website logins stay valid this long.
const WEB_SESSION_SECS: u64 = 7 * 24 * 3600;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Account {
    pub id: u32,
    pub name: String,
    /// Argon2id PHC string of the client's key.
    hash: String,
    pub created: u64,
    #[serde(default)]
    pub last_login: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ServerEntry {
    pub id: u32,
    pub owner: u32,
    pub name: String,
    pub host: String,
    pub port: u16,
    pub modded: bool,
    pub added: u64,
}

#[derive(Serialize, Deserialize, Default)]
struct File {
    next_id: u32,
    next_server_id: u32,
    accounts: Vec<Account>,
    servers: Vec<ServerEntry>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    WrongPassword,
    Locked,
    Unknown,
    NameTaken,
    InvalidName,
    /// Sounds like staff (admin, owner, developer, ...): nobody may take it.
    Reserved,
    /// A server entry is not valid; the text says why.
    Invalid(&'static str),
    NotFound,
    TooMany,
}

impl Error {
    pub fn text(&self) -> &'static str {
        match self {
            Error::WrongPassword => "Wrong password",
            Error::Locked => "Too many wrong passwords for this account – try again later",
            Error::Unknown => "No account with this name – create one",
            Error::NameTaken => "This name is taken",
            Error::InvalidName => "Account names: 3–24 letters, digits, _ or -",
            Error::Reserved => "This name is reserved, please choose another",
            Error::Invalid(t) => t,
            Error::NotFound => "Not found",
            Error::TooMany => "You have the most servers allowed on the list",
        }
    }

    /// AUTH_RESULT status for the game protocol.
    pub fn status(&self) -> u8 {
        use ngm_protocol::auth_status as st;
        match self {
            Error::WrongPassword => st::WRONG_PASSWORD,
            Error::Locked => st::TOO_MANY_TRIES,
            Error::Unknown => st::UNKNOWN_ACCOUNT,
            Error::NameTaken => st::NAME_TAKEN,
            _ => st::INVALID_NAME,
        }
    }
}

pub struct Store {
    path: PathBuf,
    file: File,
    argon: Argon2<'static>,
    /// Wrong passwords per account id: (count, locked until).
    fails: HashMap<u32, (u32, u64)>,
    /// Website logins: token → (account id, valid until). Kept in memory
    /// only (shortcut: a restart logs everyone out of the website; persist if that bothers).
    web: HashMap<String, (u32, u64)>,
}

impl Store {
    /// Loads `path` (or starts empty). An unreadable file is an error: it
    /// must never be overwritten.
    pub fn load(path: PathBuf) -> Result<Store, String> {
        Self::with_params(path, Params::default())
    }

    /// Cheap Argon2 settings for tests.
    #[cfg(test)]
    pub fn load_for_tests(path: PathBuf) -> Store {
        Self::with_params(path, Params::new(256, 1, 1, None).unwrap()).unwrap()
    }

    fn with_params(path: PathBuf, params: Params) -> Result<Store, String> {
        let file = match fs::read_to_string(&path) {
            Ok(t) => serde_json::from_str(&t)
                .map_err(|e| format!("{} is not readable: {e}", path.display()))?,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => File {
                next_id: 1,
                next_server_id: 1,
                ..File::default()
            },
            Err(e) => return Err(format!("{}: {e}", path.display())),
        };
        Ok(Store {
            path,
            file,
            argon: Argon2::new(Algorithm::Argon2id, Version::V0x13, params),
            fails: HashMap::new(),
            web: HashMap::new(),
        })
    }

    fn save(&self) {
        if let Some(dir) = self.path.parent().filter(|d| !d.as_os_str().is_empty()) {
            let _ = fs::create_dir_all(dir);
        }
        let tmp = self.path.with_extension("json.tmp");
        let ok = serde_json::to_string_pretty(&self.file)
            .ok()
            .and_then(|t| fs::write(&tmp, t).ok())
            .and_then(|_| fs::rename(&tmp, &self.path).ok());
        if ok.is_none() {
            tracing::error!(file = %self.path.display(), "cannot save (is the data directory writable?)");
        }
    }

    fn hash(&self, key: &[u8; 32]) -> String {
        let salt = SaltString::generate(&mut rand::rngs::OsRng);
        self.argon
            .hash_password(key, &salt)
            .expect("argon2 with valid params")
            .to_string()
    }

    pub fn get(&self, id: u32) -> Option<&Account> {
        self.file.accounts.iter().find(|a| a.id == id)
    }

    fn find(&self, name: &str) -> Option<&Account> {
        let n = name.to_lowercase();
        self.file
            .accounts
            .iter()
            .find(|a| a.name.to_lowercase() == n)
    }

    pub fn register(&mut self, name: &str, key: &[u8; 32], now: u64) -> Result<Account, Error> {
        if !is_valid_account_name(name) {
            return Err(Error::InvalidName);
        }
        if is_reserved_name(name) {
            return Err(Error::Reserved);
        }
        if self.find(name).is_some() {
            return Err(Error::NameTaken);
        }
        let a = Account {
            id: self.file.next_id,
            name: name.to_string(),
            hash: self.hash(key),
            created: now,
            last_login: now,
        };
        self.file.next_id += 1;
        self.file.accounts.push(a.clone());
        self.save();
        Ok(a)
    }

    /// Checks name and key, with the lock after too many wrong passwords.
    pub fn login(&mut self, name: &str, key: &[u8; 32], now: u64) -> Result<Account, Error> {
        let a = self.find(name).ok_or(Error::Unknown)?.clone();
        self.check(&a, key, now)?;
        if let Some(acc) = self.file.accounts.iter_mut().find(|x| x.id == a.id) {
            acc.last_login = now;
        }
        self.save();
        Ok(a)
    }

    fn check(&mut self, a: &Account, key: &[u8; 32], now: u64) -> Result<(), Error> {
        if self.fails.get(&a.id).is_some_and(|f| now < f.1) {
            return Err(Error::Locked);
        }
        let ok =
            PasswordHash::new(&a.hash).is_ok_and(|h| self.argon.verify_password(key, &h).is_ok());
        if !ok {
            let f = self.fails.entry(a.id).or_insert((0, 0));
            f.0 += 1;
            if f.0 >= FREE_TRIES {
                f.1 = now + (LOCK_SECS << (f.0 - FREE_TRIES).min(10));
            }
            return Err(Error::WrongPassword);
        }
        self.fails.remove(&a.id);
        Ok(())
    }

    pub fn change_key(
        &mut self,
        id: u32,
        old: &[u8; 32],
        new: &[u8; 32],
        now: u64,
    ) -> Result<(), Error> {
        let a = self.get(id).ok_or(Error::NotFound)?.clone();
        self.check(&a, old, now)?;
        let hash = self.hash(new);
        if let Some(acc) = self.file.accounts.iter_mut().find(|x| x.id == id) {
            acc.hash = hash;
        }
        // other website logins of this account end
        self.web.retain(|_, (acc, _)| *acc != id);
        self.save();
        Ok(())
    }

    // ------------------------------------------------------------ servers

    pub fn servers(&self) -> &[ServerEntry] {
        &self.file.servers
    }

    pub fn add_server(
        &mut self,
        owner: u32,
        name: &str,
        host: &str,
        port: u16,
        modded: bool,
        now: u64,
    ) -> Result<ServerEntry, Error> {
        let (name, host) = (name.trim(), host.trim().to_ascii_lowercase());
        if name.is_empty() || name.len() > 64 || name.chars().any(char::is_control) {
            return Err(Error::Invalid("Server names: 1–64 characters"));
        }
        if !is_valid_host(&host) {
            return Err(Error::Invalid("Address: a domain or an IP address"));
        }
        if port == 0 {
            return Err(Error::Invalid("Port: 1–65535"));
        }
        if self
            .file
            .servers
            .iter()
            .any(|s| s.host == host && s.port == port)
        {
            return Err(Error::Invalid("This server is on the list already"));
        }
        if self
            .file
            .servers
            .iter()
            .filter(|s| s.owner == owner)
            .count()
            >= MAX_SERVERS_PER_ACCOUNT
        {
            return Err(Error::TooMany);
        }
        let e = ServerEntry {
            id: self.file.next_server_id,
            owner,
            name: name.to_string(),
            host,
            port,
            modded,
            added: now,
        };
        self.file.next_server_id += 1;
        self.file.servers.push(e.clone());
        self.save();
        Ok(e)
    }

    /// Only the owner removes an entry.
    pub fn remove_server(&mut self, owner: u32, id: u32) -> Result<(), Error> {
        let i = self
            .file
            .servers
            .iter()
            .position(|s| s.id == id && s.owner == owner)
            .ok_or(Error::NotFound)?;
        self.file.servers.remove(i);
        self.save();
        Ok(())
    }

    // ------------------------------------------------------------ website logins

    pub fn web_login(&mut self, id: u32, now: u64) -> String {
        let t: [u8; 32] = rand::random();
        let token = ngm_server::secure::hex(&t);
        self.web.retain(|_, (_, until)| *until > now);
        self.web.insert(token.clone(), (id, now + WEB_SESSION_SECS));
        token
    }

    pub fn web_account(&self, token: &str, now: u64) -> Option<u32> {
        self.web
            .get(token)
            .filter(|(_, until)| *until > now)
            .map(|(id, _)| *id)
    }

    pub fn web_logout(&mut self, token: &str) {
        self.web.remove(token);
    }
}

/// A DNS name (letters, digits, `-`, dots) or an IP address, at most 253 bytes.
pub fn is_valid_host(h: &str) -> bool {
    if h.parse::<std::net::IpAddr>().is_ok() {
        return true;
    }
    !h.is_empty()
        && h.len() <= 253
        && h.split('.').all(|l| {
            !l.is_empty()
                && l.len() <= 63
                && !l.starts_with('-')
                && !l.ends_with('-')
                && l.chars().all(|c| c.is_ascii_alphanumeric() || c == '-')
        })
}

/// Names that would pass for the project's staff. Long words count anywhere
/// in the name, also written with digits ("Adm1n"); short ones only as a part
/// of their own between `_`, `-` or digits ("Dev_Benni", not "Devin").
fn is_reserved_name(name: &str) -> bool {
    const ANYWHERE: [&str; 11] = [
        "admin",
        "owner",
        "developer",
        "moderator",
        "nextgenm",
        "official",
        "support",
        "staff",
        "rockstar",
        "system",
        "founder",
    ];
    const WHOLE_PART: [&str; 10] = [
        "dev", "devs", "mod", "mods", "gm", "root", "team", "ceo", "owner", "op",
    ];
    let unleet: String = name
        .to_ascii_lowercase()
        .chars()
        .filter_map(|c| match c {
            '0' => Some('o'),
            '1' => Some('i'),
            '3' => Some('e'),
            '4' => Some('a'),
            '5' => Some('s'),
            '7' => Some('t'),
            '_' | '-' => None,
            c => Some(c),
        })
        .collect();
    // "1" also stands for "l" (Deve1oper)
    let unleet_l = unleet.replace('i', "l");
    if ANYWHERE
        .iter()
        .any(|w| unleet.contains(w) || unleet_l.contains(w))
    {
        return true;
    }
    name.to_ascii_lowercase()
        .split(|c: char| !c.is_ascii_alphabetic())
        .any(|part| WHOLE_PART.contains(&part))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("ngm-central-{tag}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        d.join("central.json")
    }

    #[test]
    fn reserved_names() {
        for n in [
            "Admin",
            "xXAdminXx",
            "Adm1n",
            "SERVER_OWNER",
            "Owner",
            "Developer",
            "Deve1oper",
            "Dev_Benni",
            "benni-dev",
            "Mod",
            "Mod42",
            "NextGenM",
            "NextGenM_Team",
            "Support",
            "GM",
            "root",
            "Moderator",
            "Staff",
        ] {
            assert!(is_reserved_name(n), "{n} should be reserved");
        }
        for n in [
            "Benni", "Devin", "Modesty", "Gmail", "Rooted", "Teamo", "Opal", "Leo_Kane",
        ] {
            assert!(!is_reserved_name(n), "{n} should be allowed");
        }
        let mut s = Store::load_for_tests(tmp("reserved"));
        assert_eq!(
            s.register("Admin", &[1; 32], 1).unwrap_err(),
            Error::Reserved
        );
    }

    #[test]
    fn accounts_and_lockout() {
        let p = tmp("acc");
        let mut s = Store::load_for_tests(p.clone());
        assert_eq!(s.register("Benni", &[1; 32], 1).unwrap().id, 1);
        assert_eq!(
            s.register("benni", &[1; 32], 1).unwrap_err(),
            Error::NameTaken
        );
        assert_eq!(
            s.register("x", &[1; 32], 1).unwrap_err(),
            Error::InvalidName
        );
        assert_eq!(s.login("BENNI", &[1; 32], 2).unwrap().id, 1);
        assert_eq!(s.login("Nobody", &[1; 32], 2).unwrap_err(), Error::Unknown);
        for _ in 0..FREE_TRIES {
            assert_eq!(
                s.login("Benni", &[2; 32], 3).unwrap_err(),
                Error::WrongPassword
            );
        }
        assert_eq!(s.login("Benni", &[1; 32], 3).unwrap_err(), Error::Locked);
        assert!(s.login("Benni", &[1; 32], 3 + LOCK_SECS).is_ok());
        // no key in the file, only the hash
        let text = fs::read_to_string(&p).unwrap();
        assert!(text.contains("$argon2id$") && !text.contains(&"01".repeat(32)));
        // password change: old key out, other website logins end
        let t = s.web_login(1, 10);
        assert_eq!(s.web_account(&t, 11), Some(1));
        assert_eq!(
            s.change_key(1, &[9; 32], &[3; 32], 50).unwrap_err(),
            Error::WrongPassword
        );
        s.change_key(1, &[1; 32], &[3; 32], 50).unwrap();
        assert_eq!(s.web_account(&t, 51), None);
        let mut s = Store::load_for_tests(p.clone());
        assert_eq!(
            s.login("Benni", &[1; 32], 60).unwrap_err(),
            Error::WrongPassword
        );
        assert!(s.login("Benni", &[3; 32], 60).is_ok());
        assert_eq!(s.web_account("nope", 1), None);
        // an unreadable file is an error, never overwritten
        fs::write(&p, "{broken").unwrap();
        assert!(Store::load(p.clone()).is_err());
        fs::remove_dir_all(p.parent().unwrap()).unwrap();
    }

    #[test]
    fn server_list() {
        let p = tmp("srv");
        let mut s = Store::load_for_tests(p.clone());
        let e = s
            .add_server(1, "My Server", "Play.Example.com", 27450, true, 5)
            .unwrap();
        assert_eq!(e.host, "play.example.com");
        assert!(s
            .add_server(1, "Dup", "play.example.com", 27450, false, 5)
            .is_err());
        assert!(s.add_server(1, "", "a.example", 1, false, 5).is_err());
        assert!(s.add_server(1, "x", "bad host", 1, false, 5).is_err());
        assert!(s.add_server(1, "x", "a.example", 0, false, 5).is_err());
        assert!(s.add_server(1, "v6", "2001:db8::1", 1, false, 5).is_ok());
        for i in 0..3 {
            s.add_server(1, "x", &format!("h{i}.example"), 1, false, 5)
                .unwrap();
        }
        assert_eq!(
            s.add_server(1, "x", "h9.example", 1, false, 5).unwrap_err(),
            Error::TooMany
        );
        assert_eq!(
            s.remove_server(2, e.id).unwrap_err(),
            Error::NotFound,
            "not the owner"
        );
        s.remove_server(1, e.id).unwrap();
        let s = Store::load_for_tests(p.clone());
        assert_eq!(s.servers().len(), 4);
        fs::remove_dir_all(p.parent().unwrap()).unwrap();
    }
}
