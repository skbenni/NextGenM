//! The game clients' side of the central server: the same UDP protocol and
//! encryption as a game server (HELLO/WELCOME, then SEALED), with the
//! ACCOUNT requests inside. Network-free like the lobby; `run` moves bytes.

use crate::store::Store;
use ngm_protocol::ticket::{SigningKey, Ticket};
use ngm_protocol::*;
use ngm_server::secure::Transport;
use std::collections::HashMap;
use std::net::{IpAddr, SocketAddr};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::net::UdpSocket;

/// Tickets are valid this long (game servers accept them without asking us).
pub const TICKET_SECS: u64 = 24 * 3600;
const SESSION_IDLE: Duration = Duration::from_secs(60);
const HELLO_PER_IP_PER_SEC: u32 = 10;
/// Failed logins in one session before it ends.
const MAX_FAILS: u32 = 5;
const MAX_SESSIONS: usize = 10_000;

struct Session {
    token: u32,
    nonce: u32,
    last_seen: Instant,
    /// The last answer, sent again for a repeated request.
    last: Option<(u32, Packet)>,
    fails: u32,
}

pub struct Central {
    store: Arc<Mutex<Store>>,
    signing: SigningKey,
    sessions: HashMap<SocketAddr, Session>,
    rate: HashMap<IpAddr, (Instant, u32)>,
}

pub fn unix_now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs())
}

impl Central {
    pub fn new(store: Arc<Mutex<Store>>, signing: SigningKey) -> Central {
        Central {
            store,
            signing,
            sessions: HashMap::new(),
            rate: HashMap::new(),
        }
    }

    pub fn has_session(&self, addr: SocketAddr, token: u32) -> bool {
        self.sessions.get(&addr).is_some_and(|s| s.token == token)
    }

    /// Drops sessions that went quiet.
    pub fn tick(&mut self, now: Instant) {
        self.sessions
            .retain(|_, s| now.saturating_duration_since(s.last_seen) < SESSION_IDLE);
        self.rate
            .retain(|_, (t, _)| now.saturating_duration_since(*t) < Duration::from_secs(2));
    }

    /// One plain packet (the transport decrypted it) → the answers.
    pub fn handle(
        &mut self,
        from: SocketAddr,
        data: &[u8],
        now: Instant,
    ) -> Vec<(SocketAddr, Packet)> {
        let mut out = vec![];
        let packet = match Packet::decode(data) {
            Ok(p) => p,
            Err(DecodeError::VersionMismatch(_)) if data.get(3) == Some(&kind::HELLO) => {
                if self.allow(from.ip(), now) {
                    out.push((
                        from,
                        Packet::Reject {
                            client_nonce: 0,
                            reason: RejectReason::ProtocolMismatch as u8,
                            message: "Protocol version mismatch – please update".into(),
                        },
                    ));
                }
                return out;
            }
            Err(_) => return out,
        };
        match packet {
            Packet::Hello { client_nonce, .. } => {
                if !self.allow(from.ip(), now) {
                    return out;
                }
                let token = match self.sessions.get(&from) {
                    // a repeated HELLO (the WELCOME was lost): same session
                    Some(s) if s.nonce == client_nonce => s.token,
                    _ => {
                        if self.sessions.len() >= MAX_SESSIONS {
                            self.tick(now);
                            if self.sessions.len() >= MAX_SESSIONS {
                                return out;
                            }
                        }
                        let token = rand::random::<u32>().max(1);
                        self.sessions.insert(
                            from,
                            Session {
                                token,
                                nonce: client_nonce,
                                last_seen: now,
                                last: None,
                                fails: 0,
                            },
                        );
                        token
                    }
                };
                out.push((
                    from,
                    Packet::Welcome {
                        client_nonce,
                        player_id: 0,
                        session_token: token,
                        tick_rate: 1,
                        max_players: 0,
                        server_name: "NextGenM accounts".into(),
                        // filled in by the transport
                        key_share: [0; KEY_LEN],
                        server_key: [0; KEY_LEN],
                        confirm: [0; CONFIRM_LEN],
                    },
                ));
            }
            Packet::Account {
                request_id,
                request,
            } => {
                let Some(s) = self.sessions.get_mut(&from) else {
                    return out;
                };
                s.last_seen = now;
                if let Some((id, reply)) = &s.last {
                    if *id == request_id {
                        out.push((from, reply.clone()));
                        return out;
                    }
                }
                let reply = self.answer(from, request);
                let reply = Packet::AccountReply { request_id, reply };
                out.push((from, reply.clone()));
                if let Some(s) = self.sessions.get_mut(&from) {
                    s.last = Some((request_id, reply));
                }
            }
            Packet::Ping { ping_id, .. } => {
                if let Some(s) = self.sessions.get_mut(&from) {
                    s.last_seen = now;
                    out.push((from, Packet::Pong { ping_id }));
                }
            }
            Packet::Bye { .. } => {
                self.sessions.remove(&from);
            }
            _ => {}
        }
        out
    }

    fn answer(&mut self, from: SocketAddr, request: AccountRequest) -> AccountReply {
        match request {
            AccountRequest::List { start } => {
                let store = self.store.lock().unwrap();
                let all = store.servers();
                let entries = all
                    .iter()
                    .skip(usize::from(start))
                    .take(MAX_LIST_ENTRIES)
                    .map(|s| ListedServer {
                        name: s.name.clone(),
                        host: s.host.clone(),
                        port: s.port,
                        flags: if s.modded { SERVER_FLAG_MODDED } else { 0 },
                    })
                    .collect();
                AccountReply::List {
                    total: all.len().min(usize::from(u16::MAX)) as u16,
                    entries,
                }
            }
            AccountRequest::Login {
                op,
                account,
                key,
                holder,
            } => {
                let now = unix_now();
                let res = {
                    let mut store = self.store.lock().unwrap();
                    if op == ACCOUNT_REGISTER {
                        store.register(account.trim(), &key, now)
                    } else {
                        store.login(account.trim(), &key, now)
                    }
                };
                let fail = |status, message: &str| AccountReply::Login {
                    op,
                    status,
                    account_id: 0,
                    account: String::new(),
                    message: message.into(),
                    ticket: vec![],
                };
                match res {
                    Ok(a) => {
                        let ticket = Ticket {
                            account_id: a.id,
                            account: a.name.clone(),
                            issued: now,
                            expires: now + TICKET_SECS,
                            holder,
                        }
                        .sign(&self.signing);
                        tracing::info!(account = a.id, name = %a.name, registered = op == ACCOUNT_REGISTER, "login (game)");
                        AccountReply::Login {
                            op,
                            status: auth_status::OK,
                            account_id: a.id,
                            account: a.name,
                            message: if op == ACCOUNT_REGISTER {
                                "Account created".into()
                            } else {
                                "Logged in".into()
                            },
                            ticket,
                        }
                    }
                    Err(e) => {
                        let s = self.sessions.get_mut(&from).unwrap();
                        s.fails += 1;
                        if s.fails >= MAX_FAILS {
                            self.sessions.remove(&from);
                            return fail(auth_status::TOO_MANY_TRIES, "Too many tries");
                        }
                        fail(e.status(), e.text())
                    }
                }
            }
        }
    }

    fn allow(&mut self, ip: IpAddr, now: Instant) -> bool {
        let e = self.rate.entry(ip).or_insert((now, 0));
        if now.saturating_duration_since(e.0) >= Duration::from_secs(1) {
            *e = (now, 0);
        }
        e.1 += 1;
        e.1 <= HELLO_PER_IP_PER_SEC
    }
}

/// The UDP loop: transport (encryption) + [`Central`].
pub async fn run(socket: UdpSocket, mut transport: Transport, mut central: Central) {
    let mut buf = vec![0u8; MAX_DATAGRAM + 1];
    let mut ticker = tokio::time::interval(Duration::from_secs(5));
    loop {
        tokio::select! {
            res = socket.recv_from(&mut buf) => {
                let Ok((len, from)) = res else { continue };
                if len > MAX_DATAGRAM {
                    continue;
                }
                if let Some(plain) = transport.incoming(from, &buf[..len]) {
                    let out = central.handle(from, &plain, Instant::now());
                    for (to, bytes) in transport.outgoing(out) {
                        let _ = socket.send_to(&bytes, to).await;
                    }
                }
            }
            _ = ticker.tick() => {
                central.tick(Instant::now());
                transport.retain(|a, t| central.has_session(a, t));
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn addr(p: u16) -> SocketAddr {
        SocketAddr::from(([127, 0, 0, 1], p))
    }

    fn hello(nonce: u32) -> Vec<u8> {
        Packet::Hello {
            platform: Platform::Ps5,
            game_version: 1,
            client_nonce: nonce,
            name: "x".into(),
            key_share: [1; 32],
            padding: 900,
        }
        .encode()
        .unwrap()
    }

    fn req(id: u32, request: AccountRequest) -> Vec<u8> {
        Packet::Account {
            request_id: id,
            request,
        }
        .encode()
        .unwrap()
    }

    fn login(op: u8, name: &str, key: u8) -> AccountRequest {
        AccountRequest::Login {
            op,
            account: name.into(),
            key: [key; 32],
            holder: [7; 32],
        }
    }

    fn reply(out: &[(SocketAddr, Packet)]) -> AccountReply {
        match &out[0].1 {
            Packet::AccountReply { reply, .. } => reply.clone(),
            p => panic!("{p:?}"),
        }
    }

    #[test]
    fn login_issues_tickets_and_lists_servers() {
        let dir = std::env::temp_dir().join(format!("ngm-central-udp-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let store = Arc::new(Mutex::new(Store::load_for_tests(dir.join("c.json"))));
        let signing = SigningKey::from_bytes(&[3; 32]);
        let mut c = Central::new(store.clone(), signing.clone());
        let now = Instant::now();
        let a = addr(1);

        // no session: ignored
        assert!(c
            .handle(a, &req(1, AccountRequest::List { start: 0 }), now)
            .is_empty());
        let out = c.handle(a, &hello(5), now);
        let token = match out[0].1 {
            Packet::Welcome { session_token, .. } => session_token,
            ref p => panic!("{p:?}"),
        };
        assert!(c.has_session(a, token));
        // a repeated HELLO keeps the session
        assert!(
            matches!(c.handle(a, &hello(5), now)[0].1, Packet::Welcome { session_token, .. } if session_token == token)
        );

        // register: a ticket for the holder key, signed by us
        let out = c.handle(a, &req(1, login(ACCOUNT_REGISTER, "Benni", 1)), now);
        let AccountReply::Login {
            status,
            account_id,
            ticket,
            ..
        } = reply(&out)
        else {
            panic!()
        };
        assert_eq!((status, account_id), (auth_status::OK, 1));
        let t = Ticket::verify(&ticket, &signing.verifying_key()).unwrap();
        assert_eq!(
            (t.account_id, t.account.as_str(), t.holder),
            (1, "Benni", [7; 32])
        );
        assert_eq!(t.expires - t.issued, TICKET_SECS);
        // the same request again: the same answer (not a second account)
        assert_eq!(
            reply(&c.handle(a, &req(1, login(ACCOUNT_REGISTER, "Benni", 1)), now)),
            reply(&out)
        );

        // list in pages
        for i in 0..4 {
            store
                .lock()
                .unwrap()
                .add_server(1 + i / 5, "S", &format!("h{i}.example"), 27450, i == 0, 1)
                .unwrap();
        }
        let AccountReply::List { total, entries } =
            reply(&c.handle(a, &req(2, AccountRequest::List { start: 0 }), now))
        else {
            panic!()
        };
        assert_eq!((total, entries.len()), (4, MAX_LIST_ENTRIES));
        assert_eq!(entries[0].flags, SERVER_FLAG_MODDED);
        let AccountReply::List { entries, .. } =
            reply(&c.handle(a, &req(3, AccountRequest::List { start: 3 }), now))
        else {
            panic!()
        };
        assert_eq!(entries[0].host, "h3.example");

        // wrong passwords: the session ends after MAX_FAILS
        for i in 0..MAX_FAILS {
            let AccountReply::Login { status, ticket, .. } =
                reply(&c.handle(a, &req(10 + i, login(ACCOUNT_LOGIN, "Benni", 9)), now))
            else {
                panic!()
            };
            assert_ne!(status, auth_status::OK);
            assert!(ticket.is_empty());
        }
        assert!(!c.has_session(a, token));
        std::fs::remove_dir_all(dir).unwrap();
    }
}
