//! The encrypted transport between the socket and the lobby (protocol 5).
//!
//! The lobby works with plain packets. This layer
//! - lets in only what may come without a session (HELLO, QUERY, logo FETCH)
//!   and SEALED packets of a known session, which it decrypts,
//! - finishes the key exchange when the lobby answers a HELLO with WELCOME,
//! - seals everything it sends to a session.
//!
//! The server's long-term key lives in `server_key` in the data directory;
//! clients pin it on first contact, so keep that file when moving a server.

use ngm_protocol::secure::{self, Keys, ReplayWindow, DIR_C2S, DIR_S2C};
use ngm_protocol::*;
use rand::RngCore;
use std::collections::HashMap;
use std::io;
use std::net::SocketAddr;
use std::path::Path;

use crate::lobby::Outgoing;

/// Most HELLOs remembered at once while waiting for the lobby's answer.
const MAX_PENDING: usize = 4096;

struct Session {
    token: u32,
    client_share: [u8; KEY_LEN],
    key_share: [u8; KEY_LEN],
    keys: Keys,
    send_counter: u64,
    replay: ReplayWindow,
}

pub struct Transport {
    secret: [u8; KEY_LEN],
    public: [u8; KEY_LEN],
    sessions: HashMap<SocketAddr, Session>,
    /// Key share of the last HELLO from an address.
    pending: HashMap<SocketAddr, [u8; KEY_LEN]>,
}

impl Transport {
    pub fn new(secret: [u8; KEY_LEN]) -> Transport {
        Transport {
            public: secure::public_key(&secret),
            secret,
            sessions: HashMap::new(),
            pending: HashMap::new(),
        }
    }

    /// Loads the long-term key from `path`, or creates it there.
    pub fn load_or_create(path: &Path) -> io::Result<Transport> {
        match std::fs::read_to_string(path) {
            Ok(text) => {
                let secret = parse_hex32(text.trim()).ok_or_else(|| {
                    io::Error::new(
                        io::ErrorKind::InvalidData,
                        format!("{} is not a server key (64 hex digits)", path.display()),
                    )
                })?;
                Ok(Transport::new(secret))
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => {
                let mut secret = [0u8; KEY_LEN];
                rand::rngs::OsRng.fill_bytes(&mut secret);
                if let Some(dir) = path.parent().filter(|d| !d.as_os_str().is_empty()) {
                    std::fs::create_dir_all(dir)?;
                }
                write_private(path, &format!("{}\n", hex(&secret)))?;
                tracing::info!(path = %path.display(), "created a new server key");
                Ok(Transport::new(secret))
            }
            Err(e) => Err(e),
        }
    }

    pub fn public_key(&self) -> [u8; KEY_LEN] {
        self.public
    }

    /// The long-term secret (the lobby checks central tickets with it).
    pub fn secret(&self) -> [u8; KEY_LEN] {
        self.secret
    }

    /// Checks and decrypts one datagram. Returns the plain packet for the
    /// lobby, or `None` to drop it.
    pub fn incoming(&mut self, from: SocketAddr, data: &[u8]) -> Option<Vec<u8>> {
        if data.len() < HEADER_LEN || data[..2] != MAGIC {
            return None;
        }
        if data[2] != PROTOCOL_VERSION {
            // Only a HELLO of another version gets an answer (REJECT).
            return (data[3] == kind::HELLO).then(|| data.to_vec());
        }
        match data[3] {
            kind::SEALED => {
                let (token, _) = secure::sealed_header(data)?;
                let s = self.sessions.get_mut(&from).filter(|s| s.token == token)?;
                let (counter, inner) = secure::open(&s.keys.c2s, DIR_C2S, data)?;
                if !s.replay.accept(counter) {
                    return None;
                }
                // Inside belong only session packets.
                match inner.get(3).copied() {
                    Some(kind::HELLO | kind::QUERY | kind::SEALED) | None => None,
                    Some(_) if inner.len() <= MAX_PACKET => Some(inner),
                    Some(_) => None,
                }
            }
            kind::HELLO => {
                if data.len() < HELLO_MIN_LEN {
                    return None;
                }
                let Ok(Packet::Hello { key_share, .. }) = Packet::decode(data) else {
                    return None;
                };
                if self.pending.len() >= MAX_PENDING {
                    self.pending.clear();
                }
                self.pending.insert(from, key_share);
                Some(data.to_vec())
            }
            kind::QUERY => Some(data.to_vec()),
            // Without a session only the logo may be fetched (token 0).
            kind::FETCH if data.len() >= 8 && data[4..8] == [0; 4] => Some(data.to_vec()),
            _ => None,
        }
    }

    /// Encodes what the lobby sends; seals it for sessions.
    pub fn outgoing(&mut self, out: Outgoing) -> Vec<(SocketAddr, Vec<u8>)> {
        let mut wire = Vec::with_capacity(out.len());
        for (to, mut packet) in out {
            match &mut packet {
                Packet::Welcome {
                    session_token,
                    key_share,
                    server_key,
                    confirm,
                    ..
                } => {
                    let public = self.public;
                    let Some(s) = self.start_session(to, *session_token) else {
                        tracing::debug!(%to, "no usable key share, WELCOME not sent");
                        continue;
                    };
                    *key_share = s.key_share;
                    *server_key = public;
                    *confirm = s.keys.confirm;
                }
                Packet::Reject { .. } => {
                    self.pending.remove(&to);
                }
                _ => {}
            }
            let bytes = match packet.encode() {
                Ok(b) => b,
                Err(e) => {
                    tracing::error!(?packet, error = %e, "could not encode packet");
                    continue;
                }
            };
            let plain = matches!(
                packet,
                Packet::Welcome { .. } | Packet::Reject { .. } | Packet::Info { .. }
            );
            match self.sessions.get_mut(&to) {
                Some(s) if !plain => {
                    let sealed =
                        secure::seal(&s.keys.s2c, DIR_S2C, s.token, s.send_counter, &bytes);
                    s.send_counter += 1;
                    wire.push((to, sealed));
                }
                // The logo for the server list goes out unencrypted.
                _ if plain
                    || matches!(packet, Packet::Chunk { file_id, .. } if file_id == LOGO_FILE_ID) =>
                {
                    wire.push((to, bytes))
                }
                _ => tracing::debug!(%to, "dropped a packet for an address without session"),
            }
        }
        wire
    }

    /// Creates the session keys for a WELCOME (or reuses them when the same
    /// HELLO came again).
    fn start_session(&mut self, to: SocketAddr, token: u32) -> Option<&Session> {
        let share = self.pending.remove(&to);
        let reuse = self
            .sessions
            .get(&to)
            .is_some_and(|s| s.token == token && share.is_none_or(|k| k == s.client_share));
        if !reuse {
            let client_share = share?;
            let mut one_time = [0u8; KEY_LEN];
            rand::rngs::OsRng.fill_bytes(&mut one_time);
            let keys = secure::server_keys(&self.secret, &one_time, &client_share, token)?;
            self.sessions.insert(
                to,
                Session {
                    token,
                    client_share,
                    key_share: secure::public_key(&one_time),
                    keys,
                    send_counter: 0,
                    replay: ReplayWindow::default(),
                },
            );
        }
        self.sessions.get(&to)
    }

    /// Forgets the keys of sessions that ended.
    pub fn retain(&mut self, alive: impl Fn(SocketAddr, u32) -> bool) {
        self.sessions.retain(|addr, s| alive(*addr, s.token));
    }

    #[cfg(test)]
    pub(crate) fn session_count(&self) -> usize {
        self.sessions.len()
    }
}

pub fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

pub fn parse_hex32(s: &str) -> Option<[u8; 32]> {
    if s.len() != 64 || !s.is_ascii() {
        return None;
    }
    let mut out = [0u8; 32];
    for (i, b) in out.iter_mut().enumerate() {
        *b = u8::from_str_radix(&s[2 * i..2 * i + 2], 16).ok()?;
    }
    Some(out)
}

/// Writes a file only the owner can read (the server key is a secret).
pub fn write_private(path: &Path, text: &str) -> io::Result<()> {
    use std::io::Write;
    let mut opts = std::fs::OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
    }
    let mut f = opts.open(path)?;
    f.write_all(text.as_bytes())?;
    f.sync_all()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::Config;
    use crate::lobby::Lobby;
    use std::time::Instant;

    /// A client side of the handshake, as the C core does it.
    struct TestClient {
        secret: [u8; 32],
        keys: Option<Keys>,
        token: u32,
        counter: u64,
        replay: ReplayWindow,
    }

    impl TestClient {
        fn new(seed: u8) -> TestClient {
            TestClient {
                secret: [seed; 32],
                keys: None,
                token: 0,
                counter: 0,
                replay: ReplayWindow::default(),
            }
        }
        fn hello(&self, name: &str) -> Vec<u8> {
            let mut p = Packet::Hello {
                platform: Platform::Pc,
                game_version: 0,
                client_nonce: 9,
                name: name.into(),
                key_share: secure::public_key(&self.secret),
                padding: 0,
            };
            let len = p.encode().unwrap().len();
            if let Packet::Hello { padding, .. } = &mut p {
                *padding = HELLO_MIN_LEN - len;
            }
            p.encode().unwrap()
        }
        fn welcome(&mut self, bytes: &[u8]) {
            let Packet::Welcome {
                session_token,
                key_share,
                server_key,
                confirm,
                ..
            } = Packet::decode(bytes).unwrap()
            else {
                panic!("not a WELCOME");
            };
            let k =
                secure::client_keys(&self.secret, &key_share, &server_key, session_token).unwrap();
            assert_eq!(k.confirm, confirm, "key confirmation");
            self.keys = Some(k);
            self.token = session_token;
        }
        fn seal(&mut self, p: &Packet) -> Vec<u8> {
            let k = self.keys.as_ref().unwrap();
            let b = secure::seal(
                &k.c2s,
                DIR_C2S,
                self.token,
                self.counter,
                &p.encode().unwrap(),
            );
            self.counter += 1;
            b
        }
        fn open(&mut self, b: &[u8]) -> Option<Packet> {
            let k = self.keys.as_ref().unwrap();
            let (c, inner) = secure::open(&k.s2c, DIR_S2C, b)?;
            self.replay
                .accept(c)
                .then(|| Packet::decode(&inner).unwrap())
        }
    }

    fn setup() -> (Lobby, Transport, Instant) {
        let now = Instant::now();
        let cfg = Config {
            accounts: crate::config::Accounts::Off,
            ..Config::default()
        };
        let mut lobby = Lobby::new(cfg, now);
        let t = Transport::new([7; 32]);
        lobby.set_server_secret(t.secret());
        (lobby, t, now)
    }

    fn pass(
        l: &mut Lobby,
        t: &mut Transport,
        from: SocketAddr,
        data: &[u8],
        now: Instant,
    ) -> Vec<(SocketAddr, Vec<u8>)> {
        match t.incoming(from, data) {
            Some(plain) => {
                let out = l.handle_datagram(from, &plain, now);
                t.outgoing(out)
            }
            None => Vec::new(),
        }
    }

    #[test]
    fn handshake_then_everything_is_sealed() {
        let (mut l, mut t, now) = setup();
        let a: SocketAddr = "10.0.0.1:5000".parse().unwrap();
        let mut c = TestClient::new(3);
        let out = pass(&mut l, &mut t, a, &c.hello("Lucia"), now);
        let welcome = out.iter().find(|(_, b)| b[3] == kind::WELCOME).unwrap();
        c.welcome(&welcome.1);
        // Everything else to the client is sealed and opens with the keys.
        let rest: Vec<_> = out.iter().filter(|(_, b)| b[3] != kind::WELCOME).collect();
        assert!(!rest.is_empty());
        for (_, b) in &rest {
            assert_eq!(b[3], kind::SEALED);
            assert!(c.open(b).is_some());
        }
        // A sealed PING gets a sealed PONG.
        let ping = c.seal(&Packet::Ping {
            session_token: c.token,
            ping_id: 5,
        });
        let out = pass(&mut l, &mut t, a, &ping, now);
        assert!(matches!(
            c.open(&out[0].1),
            Some(Packet::Pong { ping_id: 5 })
        ));
        // Replaying it does nothing.
        assert!(pass(&mut l, &mut t, a, &ping, now).is_empty());
        // A plain PING with the right token is dropped.
        let plain = Packet::Ping {
            session_token: c.token,
            ping_id: 6,
        }
        .encode()
        .unwrap();
        assert!(pass(&mut l, &mut t, a, &plain, now).is_empty());
        // So is a sealed one from another address.
        let ping2 = c.seal(&Packet::Ping {
            session_token: c.token,
            ping_id: 7,
        });
        assert!(pass(
            &mut l,
            &mut t,
            "10.0.0.2:5000".parse().unwrap(),
            &ping2,
            now
        )
        .is_empty());
    }

    #[test]
    fn short_hello_and_bad_keys_get_no_answer() {
        let (mut l, mut t, now) = setup();
        let a: SocketAddr = "10.0.0.1:5000".parse().unwrap();
        let c = TestClient::new(3);
        let h = c.hello("Lucia");
        assert!(pass(&mut l, &mut t, a, &h[..h.len() - 1], now).is_empty());
        // A zero key share is a low-order point: no session.
        let mut bad = h.clone();
        let at = h.len() - (HELLO_MIN_LEN - (HEADER_LEN + 1 + 4 + 4 + 1 + 5 + 32)) - 32;
        bad[at..at + 32].fill(0);
        let out = pass(&mut l, &mut t, a, &bad, now);
        assert!(out.iter().all(|(_, b)| b[3] != kind::WELCOME));
        assert_eq!(t.session_count(), 0);
    }

    #[test]
    fn repeated_hello_gets_the_same_keys_and_old_sessions_are_forgotten() {
        let (mut l, mut t, now) = setup();
        let a: SocketAddr = "10.0.0.1:5000".parse().unwrap();
        let mut c = TestClient::new(3);
        let h = c.hello("Lucia");
        let w1 = pass(&mut l, &mut t, a, &h, now);
        let w2 = pass(&mut l, &mut t, a, &h, now);
        let wel = |o: &Vec<(SocketAddr, Vec<u8>)>| {
            o.iter()
                .find(|(_, b)| b[3] == kind::WELCOME)
                .unwrap()
                .1
                .clone()
        };
        assert_eq!(wel(&w1), wel(&w2));
        c.welcome(&wel(&w1));
        let bye = c.seal(&Packet::Bye {
            session_token: c.token,
        });
        pass(&mut l, &mut t, a, &bye, now);
        t.retain(|addr, token| l.has_session(addr, token));
        assert_eq!(t.session_count(), 0);
    }

    #[test]
    fn query_and_logo_stay_plain() {
        let (mut l, mut t, now) = setup();
        let a: SocketAddr = "10.0.0.1:5000".parse().unwrap();
        let out = pass(
            &mut l,
            &mut t,
            a,
            &Packet::Query { nonce: 1 }.encode().unwrap(),
            now,
        );
        match Packet::decode(&out[0].1).unwrap() {
            Packet::Info { server_key, .. } => assert_eq!(server_key, t.public_key()),
            p => panic!("{p:?}"),
        }
    }

    #[test]
    fn key_file_is_created_once_and_reused() {
        let dir = std::env::temp_dir().join(format!("ngm-key-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let path = dir.join("server_key");
        let a = Transport::load_or_create(&path).unwrap().public_key();
        let b = Transport::load_or_create(&path).unwrap().public_key();
        assert_eq!(a, b);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::metadata(&path).unwrap().permissions().mode();
            assert_eq!(mode & 0o077, 0, "only the owner may read the key");
        }
        std::fs::write(&path, "nonsense").unwrap();
        assert!(Transport::load_or_create(&path).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
