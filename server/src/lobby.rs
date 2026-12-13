//! Network-free server logic: who is connected, what everyone sees.
//!
//! `Lobby` takes incoming datagrams and the current time and returns the
//! packets to send. The UDP loop in `main.rs` only moves bytes, so all rules
//! here are unit-testable.

use crate::config::Config;
use ngm_protocol::*;
use std::collections::{HashMap, HashSet};
use std::net::{IpAddr, SocketAddr};
use std::time::{Duration, Instant};

pub type Outgoing = Vec<(SocketAddr, Packet)>;

const ROSTER_INTERVAL: Duration = Duration::from_secs(2);
/// Unauthenticated packets (HELLO/QUERY) allowed per IP and second.
/// Limits abuse of the server as a UDP reflector.
const UNAUTH_PER_IP_PER_SEC: u32 = 10;

#[derive(Debug)]
pub struct Player {
    pub id: u16,
    pub addr: SocketAddr,
    pub token: u32,
    pub nonce: u32,
    pub name: String,
    pub platform: Platform,
    pub state: Option<PlayerState>,
    pub last_seq: Option<u32>,
    pub last_seen: Instant,
}

pub struct Lobby {
    cfg: Config,
    platform_mask: u8,
    players: HashMap<SocketAddr, Player>,
    used_ids: HashSet<u16>,
    tick: u32,
    last_roster: Instant,
    rate: HashMap<IpAddr, (Instant, u32)>,
    token_source: Box<dyn FnMut() -> u32 + Send>,
}

impl Lobby {
    pub fn new(cfg: Config, now: Instant) -> Lobby {
        Lobby::with_tokens(cfg, now, Box::new(rand::random::<u32>))
    }

    /// Like `new`, with a custom token generator (deterministic tests).
    pub fn with_tokens(
        cfg: Config,
        now: Instant,
        token_source: Box<dyn FnMut() -> u32 + Send>,
    ) -> Lobby {
        Lobby {
            platform_mask: cfg.platform_mask(),
            cfg,
            players: HashMap::new(),
            used_ids: HashSet::new(),
            tick: 0,
            last_roster: now,
            rate: HashMap::new(),
            token_source,
        }
    }

    pub fn player_count(&self) -> usize {
        self.players.len()
    }

    pub fn players(&self) -> impl Iterator<Item = &Player> {
        self.players.values()
    }

    pub fn tick_interval(&self) -> Duration {
        Duration::from_secs(1) / u32::from(self.cfg.tick_rate)
    }

    /// Handles one datagram from `from`.
    pub fn handle_datagram(&mut self, from: SocketAddr, data: &[u8], now: Instant) -> Outgoing {
        let mut out = Vec::new();
        let packet = match Packet::decode(data) {
            Ok(p) => p,
            Err(DecodeError::VersionMismatch(_)) if data.len() > 3 && data[3] == kind::HELLO => {
                // Old/new client: tell it why (REJECT carries our version in its header).
                if self.allow_unauth(from.ip(), now) {
                    out.push((
                        from,
                        reject(
                            0,
                            RejectReason::ProtocolMismatch,
                            "Protokollversion passt nicht – bitte Mod aktualisieren",
                        ),
                    ));
                }
                return out;
            }
            Err(e) => {
                tracing::trace!(%from, error = %e, "ungültiges Paket verworfen");
                return out;
            }
        };

        match packet {
            Packet::Hello {
                platform,
                game_version,
                client_nonce,
                name,
            } => {
                if self.allow_unauth(from.ip(), now) {
                    self.on_hello(
                        from,
                        platform,
                        game_version,
                        client_nonce,
                        name,
                        now,
                        &mut out,
                    );
                }
            }
            Packet::Query { nonce } => {
                if self.allow_unauth(from.ip(), now) {
                    out.push((
                        from,
                        Packet::Info {
                            nonce,
                            players: self.players.len() as u16,
                            max_players: self.cfg.max_players,
                            game_version: self.cfg.game_version,
                            platform_mask: self.platform_mask,
                            name: self.cfg.name.clone(),
                            description: self.cfg.description.clone(),
                        },
                    ));
                }
            }
            Packet::State {
                session_token,
                seq,
                state,
            } => {
                if let Some(p) = self.session(from, session_token) {
                    let newer = p.last_seq.is_none_or(|last| seq_newer(seq, last));
                    if newer && state.is_valid() {
                        p.last_seq = Some(seq);
                        p.state = Some(state);
                        p.last_seen = now;
                    }
                }
            }
            Packet::Ping {
                session_token,
                ping_id,
            } => {
                if let Some(p) = self.session(from, session_token) {
                    p.last_seen = now;
                    out.push((from, Packet::Pong { ping_id }));
                }
            }
            Packet::Bye { session_token } if self.session(from, session_token).is_some() => {
                self.remove(from, LeaveReason::Quit, &mut out);
            }
            // Server-to-client packets coming from a client are ignored.
            _ => {}
        }
        out
    }

    /// Called every `tick_interval()`: timeouts, snapshots, roster.
    pub fn tick(&mut self, now: Instant) -> Outgoing {
        let mut out = Vec::new();
        self.tick = self.tick.wrapping_add(1);

        let timeout = Duration::from_secs(self.cfg.timeout_secs);
        let expired: Vec<SocketAddr> = self
            .players
            .values()
            .filter(|p| now.saturating_duration_since(p.last_seen) >= timeout)
            .map(|p| p.addr)
            .collect();
        for addr in expired {
            self.remove(addr, LeaveReason::Timeout, &mut out);
        }

        let states: Vec<SnapshotEntry> = self
            .players
            .values()
            .filter_map(|p| {
                p.state.map(|state| SnapshotEntry {
                    player_id: p.id,
                    state,
                })
            })
            .collect();
        for p in self.players.values() {
            let others: Vec<SnapshotEntry> = states
                .iter()
                .filter(|e| e.player_id != p.id)
                .cloned()
                .collect();
            for chunk in others.chunks(MAX_SNAPSHOT_ENTRIES) {
                out.push((
                    p.addr,
                    Packet::Snapshot {
                        server_tick: self.tick,
                        entries: chunk.to_vec(),
                    },
                ));
            }
        }

        if now.saturating_duration_since(self.last_roster) >= ROSTER_INTERVAL {
            self.broadcast_roster(&mut out);
            self.last_roster = now;
        }

        self.rate
            .retain(|_, (start, _)| now.saturating_duration_since(*start) < Duration::from_secs(1));
        out
    }

    /// Kicks everyone (server shutdown).
    pub fn shutdown(&mut self) -> Outgoing {
        let out = self
            .players
            .values()
            .map(|p| {
                (
                    p.addr,
                    Packet::Kick {
                        reason: LeaveReason::ServerShutdown as u8,
                        message: "Server fährt herunter".into(),
                    },
                )
            })
            .collect();
        self.players.clear();
        self.used_ids.clear();
        out
    }

    // ------------------------------------------------------------ internals

    #[allow(clippy::too_many_arguments)]
    fn on_hello(
        &mut self,
        from: SocketAddr,
        platform: Platform,
        game_version: u32,
        nonce: u32,
        name: String,
        now: Instant,
        out: &mut Outgoing,
    ) {
        if let Some(existing) = self.players.get(&from) {
            if existing.nonce == nonce {
                // Our WELCOME was probably lost: send the same one again.
                out.push((from, self.welcome(existing)));
                return;
            }
            // Same address, new nonce: the client restarted. Drop the old session.
            self.remove(from, LeaveReason::Quit, out);
        }

        if !is_valid_name(&name) {
            out.push((
                from,
                reject(
                    nonce,
                    RejectReason::InvalidName,
                    "Ungültiger Name (1–32 Zeichen)",
                ),
            ));
            return;
        }
        if platform == Platform::Unknown || self.platform_mask & platform.mask_bit() == 0 {
            out.push((
                from,
                reject(
                    nonce,
                    RejectReason::PlatformNotAllowed,
                    "Deine Plattform ist auf diesem Server nicht erlaubt",
                ),
            ));
            return;
        }
        if self.cfg.game_version != 0 && game_version != self.cfg.game_version {
            out.push((
                from,
                reject(
                    nonce,
                    RejectReason::GameVersionMismatch,
                    "Deine Spielversion passt nicht zu diesem Server",
                ),
            ));
            return;
        }
        if self.players.len() >= usize::from(self.cfg.max_players) {
            out.push((
                from,
                reject(nonce, RejectReason::ServerFull, "Server ist voll"),
            ));
            return;
        }
        let Some(id) = (1..=u16::MAX).find(|i| !self.used_ids.contains(i)) else {
            out.push((
                from,
                reject(nonce, RejectReason::ServerFull, "Server ist voll"),
            ));
            return;
        };

        let player = Player {
            id,
            addr: from,
            token: (self.token_source)(),
            nonce,
            name: name.trim().to_string(),
            platform,
            state: None,
            last_seq: None,
            last_seen: now,
        };
        tracing::info!(id, name = %player.name, %platform, %from, "Spieler beigetreten");
        out.push((from, self.welcome(&player)));
        self.used_ids.insert(id);
        self.players.insert(from, player);
        self.broadcast_roster(out);
    }

    fn welcome(&self, p: &Player) -> Packet {
        Packet::Welcome {
            client_nonce: p.nonce,
            player_id: p.id,
            session_token: p.token,
            tick_rate: self.cfg.tick_rate,
            max_players: self.cfg.max_players,
            server_name: self.cfg.name.clone(),
        }
    }

    fn session(&mut self, from: SocketAddr, token: u32) -> Option<&mut Player> {
        self.players.get_mut(&from).filter(|p| p.token == token)
    }

    fn remove(&mut self, addr: SocketAddr, reason: LeaveReason, out: &mut Outgoing) {
        if let Some(p) = self.players.remove(&addr) {
            self.used_ids.remove(&p.id);
            tracing::info!(id = p.id, name = %p.name, ?reason, "Spieler hat den Server verlassen");
            for other in self.players.values() {
                out.push((
                    other.addr,
                    Packet::PlayerLeft {
                        player_id: p.id,
                        reason: reason as u8,
                    },
                ));
            }
        }
    }

    fn broadcast_roster(&self, out: &mut Outgoing) {
        let entries: Vec<RosterEntry> = self
            .players
            .values()
            .map(|p| RosterEntry {
                player_id: p.id,
                platform: p.platform,
                name: p.name.clone(),
            })
            .collect();
        for p in self.players.values() {
            for chunk in entries.chunks(MAX_ROSTER_ENTRIES) {
                out.push((
                    p.addr,
                    Packet::Roster {
                        entries: chunk.to_vec(),
                    },
                ));
            }
        }
    }

    fn allow_unauth(&mut self, ip: IpAddr, now: Instant) -> bool {
        let entry = self.rate.entry(ip).or_insert((now, 0));
        if now.saturating_duration_since(entry.0) >= Duration::from_secs(1) {
            *entry = (now, 0);
        }
        entry.1 += 1;
        entry.1 <= UNAUTH_PER_IP_PER_SEC
    }
}

fn reject(nonce: u32, reason: RejectReason, msg: &str) -> Packet {
    Packet::Reject {
        client_nonce: nonce,
        reason: reason as u8,
        message: msg.into(),
    }
}

#[cfg(test)]
#[allow(clippy::field_reassign_with_default)]
mod tests {
    use super::*;

    fn lobby(cfg: Config) -> (Lobby, Instant) {
        let now = Instant::now();
        let mut n = 100;
        (
            Lobby::with_tokens(
                cfg,
                now,
                Box::new(move || {
                    n += 1;
                    n
                }),
            ),
            now,
        )
    }

    fn addr(port: u16) -> SocketAddr {
        SocketAddr::from(([10, 0, 0, (port % 250) as u8 + 1], port))
    }

    fn hello(name: &str, nonce: u32) -> Vec<u8> {
        Packet::Hello {
            platform: Platform::Ps5,
            game_version: 1,
            client_nonce: nonce,
            name: name.into(),
        }
        .encode()
        .unwrap()
    }

    fn join(l: &mut Lobby, a: SocketAddr, name: &str, now: Instant) -> (u16, u32) {
        let out = l.handle_datagram(a, &hello(name, 7), now);
        match &out[0] {
            (
                to,
                Packet::Welcome {
                    player_id,
                    session_token,
                    ..
                },
            ) if *to == a => (*player_id, *session_token),
            other => panic!("expected welcome, got {other:?}"),
        }
    }

    fn state_pkt(token: u32, seq: u32, x: f32) -> Vec<u8> {
        Packet::State {
            session_token: token,
            seq,
            state: PlayerState {
                pos: [x, 0.0, 0.0],
                ..Default::default()
            },
        }
        .encode()
        .unwrap()
    }

    #[test]
    fn two_players_see_each_other() {
        let (mut l, now) = lobby(Config::default());
        let (a, b) = (addr(1), addr(2));
        let (ida, ta) = join(&mut l, a, "Lucia", now);
        let (idb, tb) = join(&mut l, b, "Jason", now);
        assert_ne!(ida, idb);
        l.handle_datagram(a, &state_pkt(ta, 1, 10.0), now);
        l.handle_datagram(b, &state_pkt(tb, 1, 20.0), now);

        let out = l.tick(now);
        let snap_for = |who: SocketAddr| -> Vec<SnapshotEntry> {
            out.iter()
                .filter(|(to, _)| *to == who)
                .flat_map(|(_, p)| match p {
                    Packet::Snapshot { entries, .. } => entries.clone(),
                    _ => vec![],
                })
                .collect()
        };
        let sa = snap_for(a);
        assert_eq!(sa.len(), 1);
        assert_eq!((sa[0].player_id, sa[0].state.pos[0]), (idb, 20.0));
        let sb = snap_for(b);
        assert_eq!((sb[0].player_id, sb[0].state.pos[0]), (ida, 10.0));
    }

    #[test]
    fn join_broadcasts_roster_to_everyone() {
        let (mut l, now) = lobby(Config::default());
        join(&mut l, addr(1), "A", now);
        let out = l.handle_datagram(addr(2), &hello("B", 1), now);
        let rosters: Vec<_> = out
            .iter()
            .filter(|(_, p)| matches!(p, Packet::Roster { .. }))
            .collect();
        assert_eq!(rosters.len(), 2);
        for (_, p) in rosters {
            if let Packet::Roster { entries } = p {
                assert_eq!(entries.len(), 2);
            }
        }
    }

    #[test]
    fn duplicate_hello_resends_same_welcome() {
        let (mut l, now) = lobby(Config::default());
        let first = join(&mut l, addr(1), "A", now);
        let again = join(&mut l, addr(1), "A", now);
        assert_eq!(first, again);
        assert_eq!(l.player_count(), 1);
    }

    #[test]
    fn rejects() {
        let mut cfg = Config::default();
        cfg.max_players = 1;
        cfg.game_version = 5;
        cfg.allowed_platforms = vec!["ps5".into()];
        let (mut l, now) = lobby(cfg);
        let reason = |out: Outgoing| match &out[0].1 {
            Packet::Reject { reason, .. } => *reason,
            p => panic!("{p:?}"),
        };

        let wrong_ver = Packet::Hello {
            platform: Platform::Ps5,
            game_version: 4,
            client_nonce: 1,
            name: "A".into(),
        }
        .encode()
        .unwrap();
        assert_eq!(
            reason(l.handle_datagram(addr(1), &wrong_ver, now)),
            RejectReason::GameVersionMismatch as u8
        );

        let pc = Packet::Hello {
            platform: Platform::Pc,
            game_version: 5,
            client_nonce: 1,
            name: "A".into(),
        }
        .encode()
        .unwrap();
        assert_eq!(
            reason(l.handle_datagram(addr(2), &pc, now)),
            RejectReason::PlatformNotAllowed as u8
        );

        let bad_name = Packet::Hello {
            platform: Platform::Ps5,
            game_version: 5,
            client_nonce: 1,
            name: " ".into(),
        }
        .encode()
        .unwrap();
        assert_eq!(
            reason(l.handle_datagram(addr(3), &bad_name, now)),
            RejectReason::InvalidName as u8
        );

        let ok = Packet::Hello {
            platform: Platform::Ps5,
            game_version: 5,
            client_nonce: 1,
            name: "A".into(),
        }
        .encode()
        .unwrap();
        assert!(matches!(
            l.handle_datagram(addr(4), &ok, now)[0].1,
            Packet::Welcome { .. }
        ));
        assert_eq!(
            reason(l.handle_datagram(addr(5), &ok, now)),
            RejectReason::ServerFull as u8
        );

        let mut old = hello("A", 1);
        old[2] = 0; // other protocol version
        assert_eq!(
            reason(l.handle_datagram(addr(6), &old, now)),
            RejectReason::ProtocolMismatch as u8
        );
    }

    #[test]
    fn ignores_wrong_token_old_seq_and_invalid_state() {
        let (mut l, now) = lobby(Config::default());
        let (_, t) = join(&mut l, addr(1), "A", now);
        l.handle_datagram(addr(1), &state_pkt(t, 5, 1.0), now);
        l.handle_datagram(addr(1), &state_pkt(t, 4, 2.0), now); // older
        l.handle_datagram(addr(1), &state_pkt(t ^ 1, 6, 3.0), now); // wrong token
        l.handle_datagram(addr(2), &state_pkt(t, 7, 4.0), now); // spoofed address
        l.handle_datagram(addr(1), &state_pkt(t, 8, f32::INFINITY), now); // invalid
        let p = l.players().next().unwrap();
        assert_eq!(p.state.unwrap().pos[0], 1.0);
        assert_eq!(p.last_seq, Some(5));
    }

    #[test]
    fn timeout_and_bye_notify_others() {
        let (mut l, now) = lobby(Config::default());
        let (ida, _) = join(&mut l, addr(1), "A", now);
        let (idb, tb) = join(&mut l, addr(2), "B", now);

        let out = l.handle_datagram(
            addr(2),
            &Packet::Bye { session_token: tb }.encode().unwrap(),
            now,
        );
        assert!(out.iter().any(|(to, p)| *to == addr(1)
            && *p
                == Packet::PlayerLeft {
                    player_id: idb,
                    reason: 0
                }));

        let later = now + Duration::from_secs(11);
        l.tick(later);
        assert_eq!(l.player_count(), 0);
        // id is free again
        let (id_again, _) = join(&mut l, addr(3), "C", later);
        assert_eq!(id_again, ida);
    }

    #[test]
    fn query_and_ping() {
        let (mut l, now) = lobby(Config::default());
        let out = l.handle_datagram(addr(1), &Packet::Query { nonce: 9 }.encode().unwrap(), now);
        assert!(matches!(
            &out[0].1,
            Packet::Info {
                nonce: 9,
                players: 0,
                max_players: 32,
                ..
            }
        ));
        let (_, t) = join(&mut l, addr(1), "A", now);
        let out = l.handle_datagram(
            addr(1),
            &Packet::Ping {
                session_token: t,
                ping_id: 3,
            }
            .encode()
            .unwrap(),
            now,
        );
        assert_eq!(out[0].1, Packet::Pong { ping_id: 3 });
    }

    #[test]
    fn unauthenticated_rate_limit() {
        let (mut l, now) = lobby(Config::default());
        let q = Packet::Query { nonce: 1 }.encode().unwrap();
        let answered = (0..50)
            .filter(|_| !l.handle_datagram(addr(1), &q, now).is_empty())
            .count();
        assert_eq!(answered, UNAUTH_PER_IP_PER_SEC as usize);
        assert!(!l
            .handle_datagram(addr(1), &q, now + Duration::from_secs(1))
            .is_empty());
    }

    #[test]
    fn snapshots_are_chunked() {
        let mut cfg = Config::default();
        cfg.max_players = 100;
        let (mut l, now) = lobby(cfg);
        let mut tokens = vec![];
        for i in 0..40u16 {
            let a = SocketAddr::from(([10, 1, (i / 200) as u8, (i % 200) as u8], 1000 + i));
            let (_, t) = join(&mut l, a, &format!("P{i}"), now);
            l.handle_datagram(a, &state_pkt(t, 1, i as f32), now);
            tokens.push(a);
        }
        let out = l.tick(now);
        let first = tokens[0];
        let total: usize = out
            .iter()
            .filter(|(to, _)| *to == first)
            .map(|(_, p)| match p {
                Packet::Snapshot { entries, .. } => entries.len(),
                _ => 0,
            })
            .sum();
        assert_eq!(total, 39);
        for (_, p) in &out {
            assert!(p.encode().is_ok());
        }
    }

    #[test]
    fn shutdown_kicks_all() {
        let (mut l, now) = lobby(Config::default());
        join(&mut l, addr(1), "A", now);
        let out = l.shutdown();
        assert!(matches!(out[0].1, Packet::Kick { reason: 3, .. }));
        assert_eq!(l.player_count(), 0);
    }
}
