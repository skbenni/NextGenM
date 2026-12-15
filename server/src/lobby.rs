//! Network-free server logic: who is connected, what everyone sees.
//!
//! `Lobby` takes incoming datagrams and the current time and returns the
//! packets to send. The UDP loop in `lib.rs` only moves bytes, so all rules
//! here are unit-testable.

use crate::accounts::{AccountStore, AuthError};
use crate::admin::{self, Ban, BanList, Whitelist};
use crate::config::{Accounts, Config, ServerMode};
use crate::script::{Action, PlayerView, ScriptHost, World};
use ngm_protocol::reliable::{ReliableIn, ReliableOut};
use ngm_protocol::value::{decode_args, encode_args, Value};
use ngm_protocol::*;
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet, VecDeque};
use std::net::{IpAddr, SocketAddr};
use std::sync::Arc;
use std::time::{Duration, Instant};

pub type Outgoing = Vec<(SocketAddr, Packet)>;

const ROSTER_INTERVAL: Duration = Duration::from_secs(2);
/// Every player gets all other players at least this often, changed or not
/// (in between only changed states are sent).
const FULL_SNAPSHOT_INTERVAL: Duration = Duration::from_secs(1);
/// Unauthenticated packets (HELLO/QUERY) allowed per IP and second.
/// Limits abuse of the server as a UDP reflector.
const UNAUTH_PER_IP_PER_SEC: u32 = 10;
/// Unauthenticated logo FETCHes per IP and second (padded, so no amplification).
const UNAUTH_FETCH_PER_IP_PER_SEC: u32 = 200;
/// Chunk requests a player may have waiting (over the speed limit).
const MAX_FETCH_QUEUE: usize = 1024;
/// Script events queued at most per round (TriggerEvent loops).
const MAX_EVENTS_PER_ROUND: usize = 1000;
/// Script events one player may send per second (the queue is shared).
const EVENTS_PER_PLAYER_PER_SEC: u32 = 50;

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
    /// Character model chosen by a script (0 = client default).
    pub model: u64,
    /// The client reported that it has all resource files.
    pub ready: bool,
    rel_out: ReliableOut,
    rel_in: ReliableIn,
    /// Last state of every other player sent to this one (delta snapshots).
    sent: HashMap<u16, PlayerState>,
    last_full: Instant,
    /// Download budget in bytes (refilled every tick).
    dl_budget: f64,
    /// Requested chunks waiting for budget: (file id, offset).
    fetch_queue: VecDeque<(u32, u32)>,
    chat_times: VecDeque<Instant>,
    /// Script events sent in the current second: (start of the second, count).
    events_sent: (Instant, u32),
    overflow: bool,
    /// Admin: by identifier in the config, `/login` or the console.
    pub admin: bool,
    login_fails: u32,
    /// Logged in (or the server has no accounts). Until then the player is
    /// not in the world: nobody sees them, they see nobody.
    pub authed: bool,
    /// Account id (0 = no accounts on this server).
    pub account_id: u32,
    auth_nonce: [u8; 32],
    auth_fails: u32,
    joined: Instant,
    /// Logged in on a modded server, but no character name yet.
    choosing: bool,
}

/// Seconds a player has to log in.
const AUTH_TIMEOUT: Duration = Duration::from_secs(180);
const MAX_AUTH_TRIES: u32 = 5;

/// All identifiers of a player: ip, name and (when logged in) account.
fn ids_of(p: &Player) -> Vec<String> {
    let mut ids = admin::identifiers(p.addr.ip(), &p.name);
    if p.account_id != 0 {
        ids.push(format!("account:{}", p.account_id));
    }
    ids
}

impl std::fmt::Debug for Player {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Player")
            .field("id", &self.id)
            .field("addr", &self.addr)
            .field("name", &self.name)
            .finish()
    }
}

/// A file clients can fetch (logo = id 0, resource files = 1..).
#[derive(Clone)]
pub struct ServedFile {
    pub id: u32,
    pub script: bool,
    pub resource: String,
    pub path: String,
    pub data: Arc<Vec<u8>>,
    pub sha256: [u8; SHA256_LEN],
}

fn sha256(data: &[u8]) -> [u8; SHA256_LEN] {
    Sha256::digest(data).into()
}

struct QueuedEvent {
    name: String,
    source: u16,
    args: Vec<Value>,
    from_net: bool,
}

pub struct Lobby {
    cfg: Config,
    platform_mask: u8,
    players: HashMap<SocketAddr, Player>,
    server_key: [u8; KEY_LEN],
    server_secret: [u8; KEY_LEN],
    central_key: Option<ngm_protocol::ticket::VerifyingKey>,
    used_ids: HashSet<u16>,
    tick: u32,
    last_roster: Instant,
    rate: HashMap<IpAddr, (Instant, u32)>,
    fetch_rate: HashMap<IpAddr, (Instant, u32)>,
    token_source: Box<dyn FnMut() -> u32 + Send>,
    logo: Option<ServedFile>,
    files: Vec<ServedFile>,
    next_file_id: u32,
    scripts: Option<ScriptHost>,
    events: VecDeque<QueuedEvent>,
    /// Players who just left, still visible to scripts in playerDropped.
    departed: Vec<(u16, PlayerView)>,
    /// Players with new reliable messages to send.
    dirty: HashSet<SocketAddr>,
    bans: BanList,
    whitelist: Whitelist,
    whitelist_on: bool,
    admin_ids: Vec<String>,
    /// ExecuteCommand nesting (a command that runs itself stops here).
    command_depth: u32,
    accounts: Option<AccountStore>,
    last_reload_check: Instant,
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
        let logo = match cfg.load_logo() {
            Ok(Some(data)) => {
                tracing::info!(bytes = data.len(), "server logo loaded");
                if data.len() > 64 * 1024 {
                    tracing::warn!(
                        "the logo is larger than 64 KiB: the server list loads it slowly"
                    );
                }
                Some(ServedFile {
                    id: LOGO_FILE_ID,
                    script: false,
                    resource: String::new(),
                    path: cfg.logo.clone(),
                    sha256: sha256(&data),
                    data: Arc::new(data),
                })
            }
            Ok(None) => None,
            Err(e) => {
                tracing::warn!("no logo: {e}");
                None
            }
        };
        let scripts = match cfg.mode {
            ServerMode::Modded => Some(ScriptHost::new(
                cfg.path(&cfg.resources_dir),
                &cfg.resources,
                cfg.convar_strings(),
                cfg.data_path("."),
            )),
            ServerMode::Standard => {
                if !cfg.resources.is_empty() {
                    tracing::warn!(
                        "mode = \"standard\": resources are not started (set mode = \"modded\")"
                    );
                }
                None
            }
        };
        let cfg_copy = cfg.clone();
        let mut l = Lobby {
            platform_mask: cfg.platform_mask(),
            cfg,
            players: HashMap::new(),
            server_key: [0; KEY_LEN],
            server_secret: [0; KEY_LEN],
            central_key: ngm_protocol::ticket::parse_public_key(&cfg_copy.central_key),
            used_ids: HashSet::new(),
            tick: 0,
            last_roster: now,
            rate: HashMap::new(),
            fetch_rate: HashMap::new(),
            token_source,
            logo,
            files: vec![],
            next_file_id: 1,
            scripts,
            events: VecDeque::new(),
            departed: vec![],
            dirty: HashSet::new(),
            bans: BanList::load(cfg_data(&cfg_copy, "bans.json")),
            whitelist: Whitelist::load(cfg_data(&cfg_copy, "whitelist.json")),
            whitelist_on: cfg_copy.whitelist,
            admin_ids: cfg_copy
                .admins
                .iter()
                .filter_map(|a| admin::normalize(a))
                .collect(),
            command_depth: 0,
            accounts: (cfg_copy.accounts != Accounts::Off)
                .then(|| AccountStore::load(cfg_copy.data_path("accounts.json"))),
            last_reload_check: now,
        };
        l.rebuild_files();
        l
    }

    pub fn mode(&self) -> ServerMode {
        self.cfg.mode
    }

    pub fn player_count(&self) -> usize {
        self.players.len()
    }

    pub fn players(&self) -> impl Iterator<Item = &Player> {
        self.players.values()
    }

    pub fn files(&self) -> &[ServedFile] {
        &self.files
    }

    pub fn tick_interval(&self) -> Duration {
        Duration::from_secs(1) / u32::from(self.cfg.tick_rate)
    }

    /// Download bytes a player may get per tick.
    fn dl_per_tick(&self) -> f64 {
        (f64::from(self.cfg.download_rate_kb) * 1024.0 / f64::from(self.cfg.tick_rate))
            .max(CHUNK_SIZE as f64)
    }

    fn download_size(&self) -> u64 {
        self.files.iter().map(|f| f.data.len() as u64).sum()
    }

    /// Takes the client files of the running resources (new ids every time,
    /// so a client never mixes old and new contents).
    fn rebuild_files(&mut self) {
        let Some(scripts) = &self.scripts else {
            self.files.clear();
            return;
        };
        let limit = u64::from(self.cfg.max_download_mb) << 20;
        let mut total = 0u64;
        let mut files = vec![];
        for f in scripts.client_files() {
            total += f.data.len() as u64;
            if total > limit {
                tracing::error!(
                    resource = %f.resource,
                    "client files exceed max_download_mb = {}: {} and the rest are not offered",
                    self.cfg.max_download_mb,
                    f.path
                );
                break;
            }
            files.push(ServedFile {
                id: self.next_file_id,
                script: f.script,
                sha256: sha256(&f.data),
                resource: f.resource,
                path: f.path,
                data: f.data,
            });
            self.next_file_id = self.next_file_id.wrapping_add(1).max(1);
        }
        if files.len() > usize::from(u16::MAX) {
            files.truncate(usize::from(u16::MAX));
        }
        self.files = files;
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
                            "Protocol version mismatch – please update the mod",
                        ),
                    ));
                }
                return out;
            }
            Err(e) => {
                tracing::trace!(%from, error = %e, "dropped invalid packet");
                return out;
            }
        };

        match packet {
            Packet::Hello {
                platform,
                game_version,
                client_nonce,
                name,
                ..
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
                    out.push((from, self.info(nonce)));
                }
            }
            Packet::State {
                session_token,
                seq,
                state,
            } => {
                if let Some(p) = self.session(from, session_token) {
                    let newer = p.last_seq.is_none_or(|last| seq_newer(seq, last));
                    if newer && state.is_valid() && p.authed {
                        let changes = state_events(p.state.as_ref(), &state);
                        p.last_seq = Some(seq);
                        p.state = Some(state);
                        p.last_seen = now;
                        let id = p.id;
                        for (name, args) in changes {
                            self.queue_event(name, id, args, false);
                        }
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
            Packet::Fetch {
                session_token,
                file_id,
                offset,
                count,
                padding,
            } => self.on_fetch(
                from,
                session_token,
                file_id,
                offset,
                count,
                data.len(),
                padding,
                now,
                &mut out,
            ),
            Packet::Rel {
                session_token,
                seq,
                message,
            } => {
                let Some(p) = self.session(from, session_token) else {
                    return out;
                };
                p.last_seen = now;
                let delivered = p.rel_in.receive(seq, message);
                let (next, mask) = p.rel_in.ack();
                out.push((
                    from,
                    Packet::Ack {
                        session_token,
                        next,
                        mask,
                    },
                ));
                for m in delivered {
                    self.on_message(from, m, now, &mut out);
                }
            }
            Packet::Ack {
                session_token,
                next,
                mask,
            } => {
                if let Some(p) = self.session(from, session_token) {
                    p.last_seen = now;
                    p.rel_out.on_ack(next, mask, now);
                }
            }
            // Server-to-client packets coming from a client are ignored.
            _ => {}
        }
        self.process_events(now, &mut out);
        self.flush(now, &mut out);
        out
    }

    /// Called every `tick_interval()`: timeouts, scripts, snapshots, roster,
    /// repeats of unacknowledged messages.
    pub fn tick(&mut self, now: Instant) -> Outgoing {
        let mut out = Vec::new();
        self.tick = self.tick.wrapping_add(1);

        // per-IP counters of the last second only (sender addresses can be faked)
        let fresh =
            |e: &mut (Instant, u32)| now.saturating_duration_since(e.0) < Duration::from_secs(1);
        self.rate.retain(|_, e| fresh(e));
        self.fetch_rate.retain(|_, e| fresh(e));

        let timeout = Duration::from_secs(self.cfg.timeout_secs);
        let expired: Vec<SocketAddr> = self
            .players
            .values()
            .filter(|p| {
                now.saturating_duration_since(p.last_seen) >= timeout
                    || p.rel_out.is_stuck(now)
                    || p.overflow
                    || (!p.authed && now.saturating_duration_since(p.joined) >= AUTH_TIMEOUT)
            })
            .map(|p| p.addr)
            .collect();
        for addr in expired {
            self.remove(addr, LeaveReason::Timeout, &mut out);
        }

        if self.cfg.hot_reload
            && now.saturating_duration_since(self.last_reload_check) >= Duration::from_secs(1)
        {
            self.last_reload_check = now;
            let changed = self
                .scripts
                .as_mut()
                .map(|s| s.reload_changed())
                .unwrap_or_default();
            if !changed.is_empty() {
                self.rebuild_files();
                self.send_manifest_to_all();
            }
        }
        if self.scripts.is_some() {
            let world = self.world();
            let scripts = self.scripts.as_mut().unwrap();
            scripts.set_world(world);
            scripts.tick();
            self.apply_actions(now, &mut out);
        }
        self.process_events(now, &mut out);

        self.snapshots(now, &mut out);

        if now.saturating_duration_since(self.last_roster) >= ROSTER_INTERVAL {
            self.broadcast_roster(&mut out);
            self.last_roster = now;
        }

        let per_tick = self.dl_per_tick();
        let addrs: Vec<SocketAddr> = self.players.keys().copied().collect();
        for addr in addrs {
            let p = self.players.get_mut(&addr).unwrap();
            p.dl_budget = (p.dl_budget + per_tick).min(per_tick * 2.0);
            self.serve_fetches(addr, &mut out);
        }

        let all: Vec<SocketAddr> = self.players.keys().copied().collect();
        self.dirty.extend(all);
        self.flush(now, &mut out);

        let second = Duration::from_secs(1);
        self.rate
            .retain(|_, (start, _)| now.saturating_duration_since(*start) < second);
        self.fetch_rate
            .retain(|_, (start, _)| now.saturating_duration_since(*start) < second);
        out
    }

    /// Kicks everyone (server shutdown).
    pub fn shutdown(&mut self) -> Outgoing {
        let mut out = vec![];
        for p in self.players.values() {
            let kick = Packet::Kick {
                reason: LeaveReason::ServerShutdown as u8,
                message: "Server is shutting down".into(),
            };
            out.push((p.addr, kick.clone()));
            out.push((p.addr, kick));
        }
        self.players.clear();
        self.used_ids.clear();
        out
    }

    /// A line typed into the server console. Returns the packets to send and
    /// the text to print.
    pub fn console(&mut self, line: &str, now: Instant) -> (Outgoing, String) {
        let mut out = vec![];
        let line = line.trim();
        let (cmd, rest) = line.split_once(char::is_whitespace).unwrap_or((line, ""));
        let rest = rest.trim();
        let reply = match cmd.to_ascii_lowercase().as_str() {
            "" => String::new(),
            "help" => "Commands: players, say <text>, kick <id> [reason], \
                       ban <id|ip:…|name:…> [30m|2h|7d|perm] [reason], unban <identifier|#n>, bans, \
                       whitelist on|off|add|remove|list, admin <id>, resources, \
                       start|stop|restart <resource>, and every command a resource registered"
                .into(),
            "players" | "status" => {
                let mut v: Vec<&Player> = self.players.values().collect();
                v.sort_by_key(|p| p.id);
                let mut s = format!("{} / {} players", v.len(), self.cfg.max_players);
                for p in v {
                    s.push_str(&format!(
                        "\n  #{:<4} {:<32} {:<5} {}",
                        p.id, p.name, p.platform, p.addr
                    ));
                }
                s
            }
            "say" if !rest.is_empty() => {
                let text = truncate_utf8(rest, 255).to_string();
                self.chat_to(-1, 0, "Server", &text);
                format!("[Server] {text}")
            }
            c @ ("kick" | "ban" | "unban" | "bans" | "whitelist" | "admin") => {
                let a: Vec<&str> = rest.split_whitespace().collect();
                self.admin_command("console", c, &a, now, &mut out)
            }
            "resources" => match &self.scripts {
                Some(s) => format!("running: {}", s.resource_names().join(", ")),
                None => "standard server: no resources (mode = \"standard\")".into(),
            },
            c @ ("start" | "stop" | "restart" | "ensure") => {
                let res = match self.scripts.as_mut() {
                    None => Err("standard server: no resources (mode = \"standard\")".to_string()),
                    Some(s) => match c {
                        "start" => s.start(rest),
                        "stop" => s.stop(rest),
                        _ => s.restart(rest),
                    },
                };
                match res {
                    Ok(()) => {
                        self.rebuild_files();
                        self.send_manifest_to_all();
                        self.apply_actions(now, &mut out);
                        format!("{c} {rest}: ok")
                    }
                    Err(e) => format!("{c} {rest}: {e}"),
                }
            }
            other => {
                let args: Vec<String> = rest.split_whitespace().map(String::from).collect();
                let world = self.world();
                let found = match self.scripts.as_mut() {
                    Some(s) => {
                        s.set_world(world);
                        s.command(other, 0, &args, line, true)
                    }
                    None => false,
                };
                self.apply_actions(now, &mut out);
                if found {
                    String::new()
                } else {
                    format!("unknown command '{other}' (help)")
                }
            }
        };
        self.process_events(now, &mut out);
        self.flush(now, &mut out);
        (out, reply)
    }

    // ------------------------------------------------------------ internals

    fn info(&self, nonce: u32) -> Packet {
        let (logo_size, logo_sha256) = self
            .logo
            .as_ref()
            .map_or((0, [0; SHA256_LEN]), |l| (l.data.len() as u32, l.sha256));
        Packet::Info {
            nonce,
            players: self.players.len() as u16,
            max_players: self.cfg.max_players,
            game_version: self.cfg.game_version,
            platform_mask: self.platform_mask,
            name: self.cfg.name.clone(),
            description: self.cfg.description.clone(),
            logo_size,
            logo_sha256,
            resource_files: self.files.len() as u16,
            download_size: self.download_size().min(u64::from(u32::MAX)) as u32,
            flags: if self.cfg.mode == ServerMode::Modded {
                SERVER_FLAG_MODDED
            } else {
                0
            },
            server_key: self.server_key,
        }
    }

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
                    "Invalid name (1–32 characters)",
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
                    "Your platform is not allowed on this server",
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
                    "Your game version does not match this server",
                ),
            ));
            return;
        }
        let ids = admin::identifiers(from.ip(), name.trim());
        if let Some(b) = self.bans.find(&ids, admin::unix_now()) {
            let msg = format!(
                "You are banned {}: {}",
                b.remaining(admin::unix_now()),
                b.reason
            );
            tracing::info!(%from, name = %name.trim(), "banned player refused");
            out.push((
                from,
                reject(nonce, RejectReason::Banned, truncate_utf8(&msg, 255)),
            ));
            return;
        }
        let is_admin = ids.iter().any(|i| self.admin_ids.contains(i));
        if self.accounts.is_none() && self.whitelist_on && !is_admin && !self.whitelist.allows(&ids)
        {
            out.push((
                from,
                reject(
                    nonce,
                    RejectReason::NotWhitelisted,
                    "This server is whitelisted – ask an admin to add you",
                ),
            ));
            return;
        }
        // Same machine and player from a new port: the client was restarted
        // (e.g. a replaced console payload). Drop the old session now instead
        // of letting it linger as a ghost until it times out.
        let trimmed = name.trim();
        let stale: Vec<SocketAddr> = self
            .players
            .values()
            .filter(|p| p.addr.ip() == from.ip() && p.platform == platform && p.name == trimmed)
            .map(|p| p.addr)
            .collect();
        for addr in stale {
            self.remove(addr, LeaveReason::Quit, out);
        }
        if self.players.len() >= usize::from(self.cfg.max_players) {
            out.push((
                from,
                reject(nonce, RejectReason::ServerFull, "Server is full"),
            ));
            return;
        }
        let Some(id) = (1..=u16::MAX).find(|i| !self.used_ids.contains(i)) else {
            out.push((
                from,
                reject(nonce, RejectReason::ServerFull, "Server is full"),
            ));
            return;
        };

        let player = Player {
            id,
            addr: from,
            token: (self.token_source)(),
            nonce,
            name: trimmed.to_string(),
            platform,
            state: None,
            last_seq: None,
            last_seen: now,
            model: 0,
            ready: false,
            rel_out: ReliableOut::default(),
            rel_in: ReliableIn::default(),
            sent: HashMap::new(),
            last_full: now,
            dl_budget: self.dl_per_tick(),
            fetch_queue: VecDeque::new(),
            chat_times: VecDeque::new(),
            events_sent: (now, 0),
            overflow: false,
            admin: is_admin,
            login_fails: 0,
            authed: self.accounts.is_none(),
            account_id: 0,
            auth_nonce: rand::random(),
            auth_fails: 0,
            joined: now,
            choosing: false,
        };
        tracing::info!(id, name = %player.name, %platform, %from, "player joined");
        out.push((from, self.welcome(&player)));
        let name = player.name.clone();
        let nonce = player.auth_nonce;
        self.used_ids.insert(id);
        self.players.insert(from, player);

        // reliable: what the server list shows, then the files to download
        let (logo_size, logo_sha256) = self
            .logo
            .as_ref()
            .map_or((0, [0; SHA256_LEN]), |l| (l.data.len() as u32, l.sha256));
        self.send_rel(
            from,
            Message::ServerInfo {
                description: self.cfg.description.clone(),
                logo_size,
                logo_sha256,
            },
        );
        if let Some(acc) = &self.accounts {
            // first log in (or create an account); the rest follows in on_auth
            let salt = acc.salt();
            let flags = if self.cfg.accounts == Accounts::Central {
                AUTH_FLAG_CENTRAL
            } else {
                AUTH_FLAG_LOCAL
            };
            self.send_rel(from, Message::AuthChallenge { flags, salt, nonce });
            return;
        }
        self.enter_world(from, id, name, out);
    }

    /// The player is in: the others see them, they get the files.
    fn enter_world(&mut self, from: SocketAddr, id: u16, name: String, out: &mut Outgoing) {
        self.broadcast_roster(out);
        self.send_manifest(from);
        self.queue_event("playerConnecting", id, vec![Value::Str(name)], false);
    }

    fn on_auth(
        &mut self,
        from: SocketAddr,
        mode: u8,
        account: &str,
        proof: &[u8; 32],
        out: &mut Outgoing,
    ) {
        use ngm_protocol::auth_status as st;
        let Some(p) = self.players.get(&from) else {
            return;
        };
        if p.authed {
            return;
        }
        let (token, nonce, id) = (p.token, p.auth_nonce, p.id);
        let now = admin::unix_now();
        let store = self.accounts.as_mut().unwrap();
        let res = if mode == ngm_protocol::AUTH_REGISTER {
            store
                .register(account.trim(), proof, now)
                .map(|a| (a.id, a.name.clone(), true))
        } else {
            store
                .login(account.trim(), &nonce, token, proof, now)
                .map(|a| (a.id, a.name.clone(), false))
        };
        let reply =
            |status: u8, account_id: u32, account: String, message: &str| Message::AuthResult {
                status,
                account_id,
                account,
                message: message.into(),
            };
        let (account_id, name, created) = match res {
            Ok(r) => r,
            Err(e) => {
                let p = self.players.get_mut(&from).unwrap();
                p.auth_fails += 1;
                let (status, text) = match e {
                    AuthError::WrongPassword => (st::WRONG_PASSWORD, "Wrong password"),
                    AuthError::Locked => (
                        st::TOO_MANY_TRIES,
                        "Too many wrong passwords for this account – try again later",
                    ),
                    AuthError::Unknown => (
                        st::UNKNOWN_ACCOUNT,
                        "No account with this name – create one",
                    ),
                    AuthError::NameTaken => (st::NAME_TAKEN, "This name is taken"),
                    AuthError::InvalidName => (
                        st::INVALID_NAME,
                        "Account names: 3–24 letters, digits, _ or -",
                    ),
                };
                if p.auth_fails >= MAX_AUTH_TRIES {
                    self.send_rel(
                        from,
                        reply(st::TOO_MANY_TRIES, 0, String::new(), "Too many tries"),
                    );
                    self.kick(from, "Too many login tries", out);
                } else {
                    self.send_rel(from, reply(status, 0, String::new(), text));
                }
                return;
            }
        };
        let text = if created {
            format!("Account {name} created (id {account_id})")
        } else {
            format!("Welcome back, {name}")
        };
        tracing::info!(id, account = account_id, %name, created, "player logged in");
        self.finish_login(from, account_id, name, &text, out);
    }

    /// AUTH_TICKET: a login with a ticket of the central account server.
    fn on_ticket(&mut self, from: SocketAddr, ticket: &[u8], proof: &[u8; 32], out: &mut Outgoing) {
        use ngm_protocol::auth_status as st;
        let Some(p) = self.players.get(&from) else {
            return;
        };
        if p.authed || p.choosing {
            return;
        }
        let (token, nonce, id) = (p.token, p.auth_nonce, p.id);
        let now = admin::unix_now();
        let secret = self.server_secret;
        let t = self
            .central_key
            .as_ref()
            .and_then(|k| ngm_protocol::ticket::Ticket::verify(ticket, k))
            .filter(|t| t.is_current(now))
            .filter(|t| {
                // bound to this server and session: only the holder can answer
                ngm_protocol::secure::dh(&secret, &t.holder).is_some_and(|shared| {
                    let want = ngm_protocol::ticket::proof(&shared, &nonce, token);
                    want.iter().zip(proof).fold(0u8, |a, (x, y)| a | (x ^ y)) == 0
                })
            });
        let Some(t) = t else {
            let text = if self.central_key.is_none() {
                "This server has no central_key configured – tell its owner"
            } else {
                "Your login is no longer valid – log in again"
            };
            let p = self.players.get_mut(&from).unwrap();
            p.auth_fails += 1;
            let fails = p.auth_fails;
            self.send_rel(
                from,
                Message::AuthResult {
                    status: st::TICKET_INVALID,
                    account_id: 0,
                    account: String::new(),
                    message: text.into(),
                },
            );
            if fails >= MAX_AUTH_TRIES {
                self.kick(from, "Too many login tries", out);
            }
            return;
        };
        let store = self.accounts.as_mut().unwrap();
        let account_id = store.link_central(t.account_id, &t.account, now).id;
        tracing::info!(id, account = account_id, central = t.account_id, name = %t.account, "player logged in");
        let text = format!("Welcome, {}", t.account);
        self.finish_login(from, account_id, t.account, &text, out);
    }

    /// Bans, whitelist, one session per account; then into the world (or,
    /// on a modded server, first choose a character name).
    fn finish_login(
        &mut self,
        from: SocketAddr,
        account_id: u32,
        name: String,
        text: &str,
        out: &mut Outgoing,
    ) {
        use ngm_protocol::auth_status as st;
        let reply =
            |status: u8, account_id: u32, account: String, message: &str| Message::AuthResult {
                status,
                account_id,
                account,
                message: message.into(),
            };
        let Some(id) = self.players.get(&from).map(|p| p.id) else {
            return;
        };
        // the account's identifiers: bans, whitelist and admins by account
        let mut ids = admin::identifiers(from.ip(), &name);
        ids.push(format!("account:{account_id}"));
        let unow = admin::unix_now();
        if let Some(b) = self.bans.find(&ids, unow) {
            let msg = format!("You are banned {}: {}", b.remaining(unow), b.reason);
            self.send_rel(from, reply(st::BANNED, account_id, name, &msg));
            self.kick(from, &msg, out);
            return;
        }
        let is_admin = ids.iter().any(|i| self.admin_ids.contains(i));
        if self.whitelist_on && !is_admin && !self.whitelist.allows(&ids) {
            let msg = "This server is whitelisted – ask an admin to add you";
            self.send_rel(from, reply(st::NOT_WHITELISTED, account_id, name, msg));
            self.kick(from, msg, out);
            return;
        }
        // logged in somewhere else: that session ends
        let other: Vec<SocketAddr> = self
            .players
            .values()
            .filter(|o| o.addr != from && o.authed && o.account_id == account_id)
            .map(|o| o.addr)
            .collect();
        for o in other {
            self.kick(o, "Logged in from another place", out);
        }
        let character = match (&self.accounts, self.cfg.mode) {
            (Some(store), ServerMode::Modded) if self.cfg.character_names => {
                store.get(account_id).map(|a| a.character.clone())
            }
            _ => None,
        };
        let p = self.players.get_mut(&from).unwrap();
        p.account_id = account_id;
        p.name = name.clone();
        p.admin |= is_admin;
        self.send_rel(from, reply(st::OK, account_id, name.clone(), text));
        match character {
            // modded server, first join: choose a character name first
            Some(c) if c.is_empty() => {
                self.players.get_mut(&from).unwrap().choosing = true;
                self.send_rel(
                    from,
                    Message::CharacterAsk {
                        status: character_status::CHOOSE,
                        text: "Choose a first and last name for this server".into(),
                    },
                );
            }
            Some(c) => self.enter_as(from, id, c, out),
            None => self.enter_as(from, id, name, out),
        }
    }

    fn enter_as(&mut self, from: SocketAddr, id: u16, name: String, out: &mut Outgoing) {
        let p = self.players.get_mut(&from).unwrap();
        p.authed = true;
        p.choosing = false;
        p.name = truncate_utf8(&name, MAX_NAME_LEN).to_string();
        let name = p.name.clone();
        self.enter_world(from, id, name, out);
    }

    /// CHARACTER: the first and last name chosen on a modded server.
    fn on_character(&mut self, from: SocketAddr, first: &str, last: &str, out: &mut Outgoing) {
        let Some(p) = self.players.get(&from).filter(|p| p.choosing) else {
            return;
        };
        let (id, account_id) = (p.id, p.account_id);
        let (first, last) = (first.trim(), last.trim());
        let ask = |status, text: &str| Message::CharacterAsk {
            status,
            text: text.into(),
        };
        if !is_valid_character_part(first) || !is_valid_character_part(last) {
            self.send_rel(
                from,
                ask(
                    character_status::INVALID,
                    "Names: 2–16 letters each (also space, - and ')",
                ),
            );
            return;
        }
        let full = format!("{first} {last}");
        let store = self.accounts.as_mut().unwrap();
        if store.set_character(account_id, &full).is_err() {
            self.send_rel(
                from,
                ask(character_status::TAKEN, "This name is taken on this server"),
            );
            return;
        }
        tracing::info!(id, account = account_id, name = %full, "character name chosen");
        self.send_rel(from, ask(character_status::OK, &full));
        self.enter_as(from, id, full, out);
    }

    fn send_manifest(&mut self, to: SocketAddr) {
        let msgs: Vec<Message> = self
            .files
            .iter()
            .map(|f| Message::FileEntry {
                file_id: f.id,
                size: f.data.len() as u32,
                sha256: f.sha256,
                kind: if f.script {
                    FILE_KIND_CLIENT_SCRIPT
                } else {
                    FILE_KIND_DATA
                },
                resource: f.resource.clone(),
                path: f.path.clone(),
            })
            .chain(std::iter::once(Message::FilesEnd {
                count: self.files.len() as u16,
                total_size: self.download_size().min(u64::from(u32::MAX)) as u32,
            }))
            .collect();
        for m in msgs {
            self.send_rel(to, m);
        }
    }

    fn send_manifest_to_all(&mut self) {
        let all: Vec<SocketAddr> = self.players.keys().copied().collect();
        for a in all {
            self.send_manifest(a);
        }
    }

    fn welcome(&self, p: &Player) -> Packet {
        Packet::Welcome {
            client_nonce: p.nonce,
            player_id: p.id,
            session_token: p.token,
            tick_rate: self.cfg.tick_rate,
            max_players: self.cfg.max_players,
            server_name: self.cfg.name.clone(),
            // Filled in by the transport (secure.rs), which owns the keys.
            key_share: [0; KEY_LEN],
            server_key: [0; KEY_LEN],
            confirm: [0; CONFIRM_LEN],
        }
    }

    /// The server's long-term key: the public half is advertised in INFO,
    /// the secret checks central tickets (bound to this server).
    pub fn set_server_secret(&mut self, secret: [u8; KEY_LEN]) {
        self.server_secret = secret;
        self.server_key = ngm_protocol::secure::public_key(&secret);
    }

    /// True while `addr` has the session `token` (the transport drops keys
    /// of sessions that ended).
    pub fn has_session(&self, addr: SocketAddr, token: u32) -> bool {
        self.players.get(&addr).is_some_and(|p| p.token == token)
    }

    fn session(&mut self, from: SocketAddr, token: u32) -> Option<&mut Player> {
        self.players
            .get_mut(&from)
            .filter(|p| token != 0 && p.token == token)
    }

    fn addr_of(&self, id: u16) -> Option<SocketAddr> {
        self.players.values().find(|p| p.id == id).map(|p| p.addr)
    }

    fn send_rel(&mut self, to: SocketAddr, m: Message) {
        if let Some(p) = self.players.get_mut(&to) {
            if !p.rel_out.push(m) {
                p.overflow = true; // the client does not keep up: dropped next tick
            }
            self.dirty.insert(to);
        }
    }

    /// Sends reliable messages (new and due repeats) of the dirty players.
    fn flush(&mut self, now: Instant, out: &mut Outgoing) {
        for addr in self.dirty.drain() {
            if let Some(p) = self.players.get_mut(&addr) {
                for (seq, message) in p.rel_out.poll(now) {
                    out.push((
                        addr,
                        Packet::Rel {
                            session_token: p.token,
                            seq,
                            message,
                        },
                    ));
                }
            }
        }
    }

    fn targets(&self, target: i64) -> Vec<SocketAddr> {
        if target < 0 {
            self.players.keys().copied().collect()
        } else {
            u16::try_from(target)
                .ok()
                .and_then(|id| self.addr_of(id))
                .into_iter()
                .collect()
        }
    }

    fn chat_to(&mut self, target: i64, from: u16, author: &str, text: &str) {
        for a in self.targets(target) {
            self.send_rel(
                a,
                Message::Chat {
                    from,
                    author: truncate_utf8(author, 255).to_string(),
                    text: text.to_string(),
                },
            );
        }
    }

    fn kick(&mut self, addr: SocketAddr, reason: &str, out: &mut Outgoing) {
        // what is still waiting for this player (e.g. why) goes out first
        if let Some(p) = self.players.get_mut(&addr) {
            for (seq, message) in p.rel_out.poll(Instant::now()) {
                out.push((
                    addr,
                    Packet::Rel {
                        session_token: p.token,
                        seq,
                        message,
                    },
                ));
            }
        }
        let kick = Packet::Kick {
            reason: LeaveReason::Kicked as u8,
            message: truncate_utf8(reason, 255).to_string(),
        };
        out.push((addr, kick.clone()));
        out.push((addr, kick));
        self.remove(addr, LeaveReason::Kicked, out);
    }

    fn remove(&mut self, addr: SocketAddr, reason: LeaveReason, _out: &mut Outgoing) {
        let Some(p) = self.players.remove(&addr) else {
            return;
        };
        self.used_ids.remove(&p.id);
        tracing::info!(id = p.id, name = %p.name, ?reason, "player left the server");
        let others: Vec<SocketAddr> = self.players.keys().copied().collect();
        for other in others {
            if let Some(o) = self.players.get_mut(&other) {
                o.sent.remove(&p.id);
            }
            self.send_rel(
                other,
                Message::PlayerLeft {
                    player_id: p.id,
                    reason: reason as u8,
                },
            );
        }
        if self.scripts.is_some() {
            let text = match reason {
                LeaveReason::Quit => "Exiting",
                LeaveReason::Timeout => "Timed out",
                LeaveReason::Kicked => "Kicked",
                LeaveReason::ServerShutdown => "Server shutting down",
            };
            self.departed.push((p.id, view_of(&p)));
            self.queue_event("playerDropped", p.id, vec![Value::Str(text.into())], false);
        }
    }

    fn on_message(&mut self, from: SocketAddr, m: Message, now: Instant, out: &mut Outgoing) {
        let Some(p) = self.players.get(&from) else {
            return;
        };
        let (id, name, authed) = (p.id, p.name.clone(), p.authed);
        match &m {
            Message::Auth {
                mode,
                account,
                proof,
            } => {
                if self.cfg.accounts == Accounts::Local {
                    self.on_auth(from, *mode, account, proof, out);
                }
                return;
            }
            Message::AuthTicket { ticket, proof } => {
                if self.cfg.accounts == Accounts::Central {
                    self.on_ticket(from, ticket, proof, out);
                }
                return;
            }
            Message::Character { first, last } => {
                self.on_character(from, first, last, out);
                return;
            }
            _ => {}
        }
        if !authed {
            return; // not in the world yet: only logging in
        }
        match m {
            Message::Chat { text, .. } => {
                if !is_valid_chat(&text) {
                    return;
                }
                let limit = self.cfg.chat_per_10s as usize;
                let p = self.players.get_mut(&from).unwrap();
                while p
                    .chat_times
                    .front()
                    .is_some_and(|t| now.saturating_duration_since(*t) >= Duration::from_secs(10))
                {
                    p.chat_times.pop_front();
                }
                if p.chat_times.len() >= limit {
                    self.send_rel(
                        from,
                        Message::Notice {
                            text: "You are sending messages too fast".into(),
                        },
                    );
                    return;
                }
                p.chat_times.push_back(now);
                self.on_chat(from, id, &name, text.trim(), now, out);
            }
            Message::Event { name: ev, args } => {
                if self.scripts.is_none() || ev.is_empty() {
                    return;
                }
                let p = self.players.get_mut(&from).unwrap();
                if now.saturating_duration_since(p.events_sent.0) >= Duration::from_secs(1) {
                    p.events_sent = (now, 0);
                }
                p.events_sent.1 += 1;
                if p.events_sent.1 > EVENTS_PER_PLAYER_PER_SEC {
                    if p.events_sent.1 == EVENTS_PER_PLAYER_PER_SEC + 1 {
                        tracing::warn!(id, "player sends script events too fast: dropped");
                    }
                    return;
                }
                match decode_args(&args) {
                    Ok(args) => self.queue_event(&ev, id, args, true),
                    Err(e) => tracing::debug!(id, event = %ev, error = %e, "bad event arguments"),
                }
            }
            Message::FilesReady { ok, failed } => {
                let p = self.players.get_mut(&from).unwrap();
                let first = !p.ready;
                p.ready = true;
                if failed > 0 {
                    tracing::warn!(id, ok, failed, "player could not load every resource file");
                }
                if first {
                    self.queue_event("playerJoining", id, vec![Value::Str(name)], false);
                }
            }
            _ => {} // server-to-client messages
        }
    }

    fn on_chat(
        &mut self,
        from: SocketAddr,
        id: u16,
        name: &str,
        text: &str,
        now: Instant,
        out: &mut Outgoing,
    ) {
        self.process_events(now, out);
        if let Some(cmdline) = text.strip_prefix('/') {
            let mut parts = cmdline.split_whitespace();
            let cmd = parts.next().unwrap_or("").to_ascii_lowercase();
            let args: Vec<String> = parts.map(String::from).collect();
            if cmd == "login" {
                self.login(from, args.first().map(String::as_str).unwrap_or(""));
                return;
            }
            if BUILTIN_ADMIN.contains(&cmd.as_str()) {
                let is_admin = self.players.get(&from).is_some_and(|p| p.admin);
                let reply = if is_admin {
                    let a: Vec<&str> = args.iter().map(String::as_str).collect();
                    self.admin_command(name, &cmd, &a, now, out)
                } else {
                    format!("/{cmd} is only for admins")
                };
                if self.players.contains_key(&from) && !reply.is_empty() {
                    self.send_rel(
                        from,
                        Message::Notice {
                            text: truncate_utf8(&reply, 255).to_string(),
                        },
                    );
                }
                return;
            }
            let world = self.world();
            let is_admin = self.players.get(&from).is_some_and(|p| p.admin);
            let found = match self.scripts.as_mut() {
                Some(s) if !cmd.is_empty() => {
                    s.set_world(world);
                    s.command(&cmd, id, &args, cmdline, is_admin)
                }
                _ => false,
            };
            self.apply_actions(now, out);
            if !found {
                self.send_rel(
                    from,
                    Message::Notice {
                        text: format!("Unknown command /{cmd}"),
                    },
                );
            }
            return;
        }
        let cancelled = self.fire(
            "chatMessage",
            id,
            &[Value::Str(name.into()), Value::Str(text.into())],
            false,
            now,
            out,
        );
        if !cancelled {
            tracing::info!(target: "chat", "{name}: {text}");
            self.chat_to(-1, id, name, text);
        }
    }

    fn login(&mut self, from: SocketAddr, password: &str) {
        let configured = !self.cfg.admin_password.is_empty();
        let Some(p) = self.players.get_mut(&from) else {
            return;
        };
        let text = if p.admin {
            "You are an admin already".to_string()
        } else if !configured {
            "/login is off on this server".to_string()
        } else if p.login_fails >= 5 {
            "Too many wrong passwords".to_string()
        } else if constant_time_eq(password.as_bytes(), self.cfg.admin_password.as_bytes()) {
            p.admin = true;
            tracing::info!(id = p.id, name = %p.name, "player logged in as admin");
            "You are an admin now".to_string()
        } else {
            p.login_fails += 1;
            tracing::warn!(id = p.id, name = %p.name, "wrong admin password");
            "Wrong password".to_string()
        };
        self.send_rel(from, Message::Notice { text });
    }

    /// Admin commands from the chat (of an admin) or the console. Returns the reply.
    fn admin_command(
        &mut self,
        by: &str,
        cmd: &str,
        args: &[&str],
        _now: Instant,
        out: &mut Outgoing,
    ) -> String {
        let now = admin::unix_now();
        // A player by id ("3", "#3"); for kick also by name ("Jason", "name:Jason",
        // case ignored) when exactly one player online has it.
        let player = |l: &Lobby, s: &str| {
            s.trim_start_matches('#')
                .parse::<u16>()
                .ok()
                .and_then(|id| l.addr_of(id))
        };
        let player_or_name = |l: &Lobby, s: &str| {
            player(l, s).or_else(|| {
                let name = s.strip_prefix("name:").unwrap_or(s);
                let mut hits = l
                    .players
                    .values()
                    .filter(|p| p.name.eq_ignore_ascii_case(name));
                match (hits.next(), hits.next()) {
                    (Some(p), None) => Some(p.addr),
                    _ => None,
                }
            })
        };
        match cmd {
            "kick" => {
                let Some(&target) = args.first() else {
                    return "Usage: kick <id|name> [reason]".into();
                };
                let reason = if args.len() > 1 {
                    args[1..].join(" ")
                } else {
                    "Kicked by an admin".into()
                };
                match player_or_name(self, target) {
                    Some(addr) => {
                        let name = self.players[&addr].name.clone();
                        tracing::info!(by, %name, %reason, "kick");
                        self.kick(addr, &reason, out);
                        format!("Kicked {name}")
                    }
                    None => format!("No player {target}"),
                }
            }
            "ban" => {
                let Some(&target) = args.first() else {
                    return "Usage: ban <id|ip:…|name:…> [30m|2h|7d|perm] [reason]".into();
                };
                let (secs, rest) = match args.get(1).and_then(|d| admin::parse_duration(d)) {
                    Some(s) => (s, &args[2.min(args.len())..]),
                    None => (0, &args[1.min(args.len())..]),
                };
                let reason = if rest.is_empty() {
                    "Banned by an admin".to_string()
                } else {
                    rest.join(" ")
                };
                let (ids, name, addr) = match player(self, target) {
                    Some(addr) => {
                        let p = &self.players[&addr];
                        (ids_of(p), p.name.clone(), Some(addr))
                    }
                    None => match admin::normalize(target) {
                        // exactly this identifier; the list shows the player's name if online
                        Some(id) => match self.players.values().find(|p| ids_of(p).contains(&id)) {
                            Some(p) => (vec![id], p.name.clone(), None),
                            None => (vec![id.clone()], id, None),
                        },
                        None => return format!("No player {target} (or use ip:… / name:…)"),
                    },
                };
                let ban = Ban {
                    identifiers: ids,
                    name: name.clone(),
                    reason: truncate_utf8(&reason, 200).to_string(),
                    until: if secs == 0 { 0 } else { now + secs },
                    by: by.to_string(),
                    at: now,
                };
                let how = ban.remaining(now);
                tracing::info!(by, %name, %reason, %how, "ban");
                // The banned player leaves now; for a ban of an identifier, whoever
                // is online under it. Others who only share the player's address
                // (same home network) stay until they reconnect.
                let mut hit: Vec<SocketAddr> = addr.into_iter().collect();
                let only_ids = addr.is_none();
                hit.extend(
                    self.players
                        .values()
                        .filter(|p| {
                            only_ids && ids_of(p).iter().any(|i| ban.identifiers.contains(i))
                        })
                        .map(|p| p.addr),
                );
                hit.sort();
                hit.dedup();
                self.bans.add(ban);
                for a in hit {
                    self.kick(a, &format!("Banned {how}: {reason}"), out);
                }
                format!("Banned {name} {how}")
            }
            "unban" => match args.first() {
                Some(what) => match self.bans.remove(what, now) {
                    Some(b) => {
                        tracing::info!(by, name = %b.name, "unban");
                        format!("Unbanned {}", b.name)
                    }
                    None => format!("No ban {what} (see bans)"),
                },
                None => "Usage: unban <ip:…|name:…|#n>".into(),
            },
            "bans" => {
                let list = self.bans.list(now);
                if list.is_empty() {
                    return "No bans".into();
                }
                list.iter()
                    .enumerate()
                    .map(|(i, b)| {
                        format!(
                            "#{} {} ({}) {}: {}",
                            i + 1,
                            b.name,
                            b.identifiers.join(", "),
                            b.remaining(now),
                            b.reason
                        )
                    })
                    .collect::<Vec<_>>()
                    .join("\n")
            }
            "whitelist" => match (args.first().copied(), args.get(1).copied()) {
                (Some("on"), _) => {
                    self.whitelist_on = true;
                    "Whitelist on (until restart; set whitelist = true in server.toml to keep it)"
                        .into()
                }
                (Some("off"), _) => {
                    self.whitelist_on = false;
                    "Whitelist off (until restart)".into()
                }
                (Some("add"), Some(who)) => {
                    let id = match player(self, who) {
                        Some(addr) => {
                            admin::normalize(&format!("name:{}", self.players[&addr].name))
                        }
                        None => admin::normalize(who),
                    };
                    match id.and_then(|i| self.whitelist.add(&i)) {
                        Some(id) => format!("Added {id}"),
                        None => "Usage: whitelist add <id|ip:…|name:…>".into(),
                    }
                }
                (Some("remove"), Some(who)) => match self.whitelist.remove(who) {
                    Some(id) => format!("Removed {id}"),
                    None => format!("{who} is not on the whitelist"),
                },
                (Some("list"), _) => format!(
                    "Whitelist {} – {}",
                    if self.whitelist_on { "on" } else { "off" },
                    if self.whitelist.list().is_empty() {
                        "empty".into()
                    } else {
                        self.whitelist.list().join(", ")
                    }
                ),
                _ => "Usage: whitelist on|off|add|remove|list".into(),
            },
            "admin" => match args.first().and_then(|t| player(self, t)) {
                Some(addr) => {
                    let p = self.players.get_mut(&addr).unwrap();
                    p.admin = true;
                    let name = p.name.clone();
                    self.send_rel(
                        addr,
                        Message::Notice {
                            text: "You are an admin now".into(),
                        },
                    );
                    format!("{name} is an admin until they leave (add an identifier to admins in server.toml to keep it)")
                }
                None => "Usage: admin <id>".into(),
            },
            _ => String::new(),
        }
    }

    fn queue_event(&mut self, name: &str, source: u16, args: Vec<Value>, from_net: bool) {
        if self.scripts.is_some() && self.events.len() < MAX_EVENTS_PER_ROUND * 10 {
            self.events.push_back(QueuedEvent {
                name: name.to_string(),
                source,
                args,
                from_net,
            });
        }
    }

    fn world(&self) -> World {
        let mut w = World {
            server_name: self.cfg.name.clone(),
            max_players: self.cfg.max_players,
            ..Default::default()
        };
        for (id, v) in &self.departed {
            w.players.insert(*id, v.clone());
        }
        for p in self.players.values().filter(|p| p.authed) {
            w.players.insert(p.id, view_of(p));
        }
        w
    }

    /// Runs one script event now; returns whether a handler cancelled it.
    fn fire(
        &mut self,
        name: &str,
        source: u16,
        args: &[Value],
        from_net: bool,
        now: Instant,
        out: &mut Outgoing,
    ) -> bool {
        if self.scripts.is_none() {
            return false;
        }
        let world = self.world();
        let s = self.scripts.as_mut().unwrap();
        s.set_world(world);
        let cancelled = s.dispatch(name, source, args, from_net);
        self.apply_actions(now, out);
        cancelled
    }

    fn process_events(&mut self, now: Instant, out: &mut Outgoing) {
        let mut n = 0;
        while let Some(ev) = self.events.pop_front() {
            n += 1;
            if n > MAX_EVENTS_PER_ROUND {
                tracing::warn!(
                    "more than {MAX_EVENTS_PER_ROUND} script events in one round: the rest waits"
                );
                self.events.push_front(ev);
                break;
            }
            self.fire(&ev.name, ev.source, &ev.args, ev.from_net, now, out);
        }
        if self.events.is_empty() {
            self.departed.clear();
        }
    }

    /// Carries out what scripts asked for.
    fn apply_actions(&mut self, _now: Instant, out: &mut Outgoing) {
        let Some(s) = &self.scripts else { return };
        let actions = s.take_actions();
        let mut roster = false;
        for a in actions {
            match a {
                Action::Notice { target, text } => {
                    for to in self.targets(target) {
                        self.send_rel(to, Message::Notice { text: text.clone() });
                    }
                }
                Action::Chat {
                    target,
                    author,
                    text,
                } => self.chat_to(target, 0, &author, &text),
                Action::ClientEvent { target, name, args } => {
                    let Ok(args) = encode_args(&args) else {
                        continue;
                    };
                    for to in self.targets(target) {
                        self.send_rel(
                            to,
                            Message::Event {
                                name: name.clone(),
                                args: args.clone(),
                            },
                        );
                    }
                }
                Action::LocalEvent { name, source, args } => {
                    self.queue_event(&name, source, args, false)
                }
                Action::Drop { player, reason } => {
                    if let Some(addr) = self.addr_of(player) {
                        self.kick(addr, &reason, out);
                    }
                }
                Action::Ban {
                    player,
                    seconds,
                    reason,
                } => {
                    if self.addr_of(player).is_some() {
                        let dur = if seconds == 0 {
                            "perm".to_string()
                        } else {
                            format!("{}m", seconds.div_ceil(60))
                        };
                        let id = player.to_string();
                        let mut args = vec![id.as_str(), dur.as_str()];
                        args.extend(reason.split_whitespace());
                        self.admin_command("script", "ban", &args, _now, out);
                    }
                }
                Action::Command { line } => {
                    if self.command_depth < 4 {
                        self.command_depth += 1;
                        let (o, reply) = self.console(&line, _now);
                        self.command_depth -= 1;
                        out.extend(o);
                        if !reply.is_empty() {
                            tracing::info!(target: "console", "{reply}");
                        }
                    }
                }
                Action::SetModel { player, model } => {
                    if let Some(addr) = self.addr_of(player) {
                        self.players.get_mut(&addr).unwrap().model = model;
                        roster = true;
                    }
                }
            }
        }
        if roster {
            self.broadcast_roster(out);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn on_fetch(
        &mut self,
        from: SocketAddr,
        token: u32,
        file_id: u32,
        offset: u32,
        count: u8,
        packet_len: usize,
        _padding: usize,
        now: Instant,
        out: &mut Outgoing,
    ) {
        if count == 0 || count > MAX_FETCH_COUNT {
            return;
        }
        if token == 0 {
            // No session: only the logo, one chunk, and the request must be
            // as big as the answer (no amplification).
            if file_id != LOGO_FILE_ID || count != 1 || packet_len < UNAUTH_FETCH_MIN_LEN {
                return;
            }
            if !allow(
                &mut self.fetch_rate,
                from.ip(),
                now,
                UNAUTH_FETCH_PER_IP_PER_SEC,
            ) {
                return;
            }
            if let Some(logo) = &self.logo {
                if let Some(c) = chunk(logo, offset) {
                    out.push((from, c));
                }
            }
            return;
        }
        let Some(p) = self
            .players
            .get_mut(&from)
            .filter(|p| p.token == token && p.authed)
        else {
            return;
        };
        p.last_seen = now;
        // Over the speed limit the requests wait for the next ticks instead
        // of being dropped (the client would only ask again after a timeout).
        let mut off = offset;
        for _ in 0..count {
            if p.fetch_queue.len() >= MAX_FETCH_QUEUE {
                break;
            }
            if !p.fetch_queue.contains(&(file_id, off)) {
                p.fetch_queue.push_back((file_id, off)); // a repeat while it waits counts once
            }
            off = off.saturating_add(CHUNK_SIZE as u32);
        }
        self.serve_fetches(from, out);
    }

    /// Sends queued chunks while the player's budget lasts.
    fn serve_fetches(&mut self, addr: SocketAddr, out: &mut Outgoing) {
        let Some(p) = self.players.get_mut(&addr) else {
            return;
        };
        while p.dl_budget >= CHUNK_SIZE as f64 {
            let Some((file_id, off)) = p.fetch_queue.pop_front() else {
                break;
            };
            let file = if file_id == LOGO_FILE_ID {
                self.logo.as_ref()
            } else {
                self.files.iter().find(|f| f.id == file_id)
            };
            let Some(c) = file.and_then(|f| chunk(f, off)) else {
                continue;
            };
            if let Packet::Chunk { data, .. } = &c {
                p.dl_budget -= data.len() as f64;
            }
            out.push((addr, c));
        }
    }

    /// Snapshots: every player gets the other players' states; between full
    /// rounds (every second) only those that changed since the last one sent.
    fn snapshots(&mut self, now: Instant, out: &mut Outgoing) {
        let states: Vec<SnapshotEntry> = self
            .players
            .values()
            .filter(|p| p.authed)
            .filter_map(|p| {
                p.state.map(|state| SnapshotEntry {
                    player_id: p.id,
                    state,
                })
            })
            .collect();
        let tick = self.tick;
        let (stream, near, far_every) = (
            self.cfg.stream_distance,
            self.cfg
                .near_distance
                .min(self.cfg.stream_distance.max(0.0)),
            self.cfg.far_every.max(1),
        );
        let far_tick = tick.is_multiple_of(far_every);
        for p in self.players.values_mut().filter(|p| p.authed) {
            let full = now.saturating_duration_since(p.last_full) >= FULL_SNAPSHOT_INTERVAL;
            if full {
                p.last_full = now;
            }
            let me = p.state.map(|s| s.pos);
            let entries: Vec<SnapshotEntry> = states
                .iter()
                .filter(|e| e.player_id != p.id)
                .filter(|e| match visibility(me, &e.state, stream, near) {
                    Visibility::Near => true,
                    Visibility::Far => far_tick || full,
                    Visibility::Hidden => false,
                })
                .filter(|e| full || p.sent.get(&e.player_id) != Some(&e.state))
                .cloned()
                .collect();
            for e in &entries {
                p.sent.insert(e.player_id, e.state);
            }
            for c in entries.chunks(MAX_SNAPSHOT_ENTRIES) {
                out.push((
                    p.addr,
                    Packet::Snapshot {
                        server_tick: tick,
                        entries: c.to_vec(),
                    },
                ));
            }
        }
    }

    fn broadcast_roster(&self, out: &mut Outgoing) {
        let entries: Vec<RosterEntry> = self
            .players
            .values()
            .filter(|p| p.authed)
            .map(|p| RosterEntry {
                player_id: p.id,
                platform: p.platform,
                model: p.model,
                name: p.name.clone(),
            })
            .collect();
        for p in self.players.values().filter(|p| p.authed) {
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
        allow(&mut self.rate, ip, now, UNAUTH_PER_IP_PER_SEC)
    }
}

/// Script events from a player's new state: died, got into or out of a
/// vehicle (`ngm:playerDied`, `ngm:playerEnteredVehicle`, `ngm:playerLeftVehicle`).
fn state_events(old: Option<&PlayerState>, new: &PlayerState) -> Vec<(&'static str, Vec<Value>)> {
    let mut ev = Vec::new();
    let dead = |s: &PlayerState| s.flags & FLAG_DEAD != 0 || s.health == 0;
    let in_veh = |s: &PlayerState| s.flags & FLAG_IN_VEHICLE != 0;
    if dead(new) && !old.is_some_and(dead) {
        ev.push(("ngm:playerDied", vec![]));
    }
    match (old.is_some_and(in_veh), in_veh(new)) {
        (false, true) => ev.push((
            "ngm:playerEnteredVehicle",
            vec![
                Value::Str(format!("0x{:016X}", new.vehicle_model)),
                Value::Int(i32::from(new.seat)),
                Value::Int(i32::from(new.vehicle_owner)),
            ],
        )),
        (true, false) => ev.push(("ngm:playerLeftVehicle", vec![])),
        _ => {}
    }
    ev
}

#[derive(Debug, PartialEq, Eq)]
enum Visibility {
    Near,
    Far,
    Hidden,
}

/// How a viewer at `me` sees a player in `other` (`stream` 0 = no limit).
/// Someone whose own position is not known yet sees everyone.
fn visibility(me: Option<[f32; 3]>, other: &PlayerState, stream: f32, near: f32) -> Visibility {
    let Some(me) = me.filter(|_| stream > 0.0) else {
        return Visibility::Near;
    };
    let d2: f32 = (0..3).map(|i| (me[i] - other.pos[i]).powi(2)).sum();
    if d2 <= near * near {
        Visibility::Near
    } else if d2 <= stream * stream {
        Visibility::Far
    } else {
        Visibility::Hidden
    }
}

/// Admin commands built into the server (chat: admins only).
const BUILTIN_ADMIN: [&str; 5] = ["kick", "ban", "unban", "bans", "whitelist"];

fn constant_time_eq(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

fn cfg_data(cfg: &Config, file: &str) -> std::path::PathBuf {
    cfg.data_path(file)
}

fn view_of(p: &Player) -> PlayerView {
    PlayerView {
        admin: p.admin,
        account_id: p.account_id,
        identifiers: ids_of(p),
        name: p.name.clone(),
        platform: p.platform.to_string(),
        ip: p.addr.ip().to_string(),
        state: p.state,
        model: p.model,
    }
}

fn allow(
    table: &mut HashMap<IpAddr, (Instant, u32)>,
    ip: IpAddr,
    now: Instant,
    limit: u32,
) -> bool {
    let entry = table.entry(ip).or_insert((now, 0));
    if now.saturating_duration_since(entry.0) >= Duration::from_secs(1) {
        *entry = (now, 0);
    }
    entry.1 += 1;
    entry.1 <= limit
}

fn chunk(file: &ServedFile, offset: u32) -> Option<Packet> {
    let start = offset as usize;
    if start >= file.data.len() && !(start == 0 && file.data.is_empty()) {
        return None;
    }
    let end = (start + CHUNK_SIZE).min(file.data.len());
    Some(Packet::Chunk {
        file_id: file.id,
        offset,
        total: file.data.len() as u32,
        data: file.data[start..end].to_vec(),
    })
}

fn reject(nonce: u32, reason: RejectReason, msg: &str) -> Packet {
    Packet::Reject {
        client_nonce: nonce,
        reason: reason as u8,
        message: msg.into(),
    }
}

#[cfg(test)]
#[path = "lobby_tests.rs"]
mod tests;
