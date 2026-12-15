//! NextGenM network protocol, version 6. See `docs/PROTOCOL.md`.
//!
//! The C client (`client/core/src/ngm_protocol.c`) implements the same format;
//! CI tests both against each other.
//!
//! Two kinds of traffic share one UDP socket:
//! - **unreliable** packets that are sent again and again anyway (STATE,
//!   SNAPSHOT, ROSTER, PING), where only the newest one matters;
//! - **reliable** messages (`Packet::Rel` + `Packet::Ack`): chat, script
//!   events, players leaving, the resource manifest. They are numbered,
//!   acknowledged, sent again until acknowledged and delivered in order
//!   (see [`reliable`]).
//!
//! Files (server logo, resource files) are pulled by the client in 1 KiB
//! chunks with `Fetch`/`Chunk`.

pub mod reliable;
pub mod secure;
pub mod ticket;
pub mod value;

use std::fmt;

pub const MAGIC: [u8; 2] = *b"NG";
pub const PROTOCOL_VERSION: u8 = 6;
pub const DEFAULT_PORT: u16 = 27450;
pub const HEADER_LEN: usize = 4;
pub const MAX_PACKET: usize = 1200;
pub const MAX_NAME_LEN: usize = 32;
pub const MAX_SNAPSHOT_ENTRIES: usize = 18;
pub const MAX_ROSTER_ENTRIES: usize = 16;
pub const MAX_COORD: f32 = 100_000.0;
pub const MAX_SPEED: f32 = 1_000.0;
/// Bytes of file data in one `Chunk`.
pub const CHUNK_SIZE: usize = 1024;
/// At most this many chunks per `Fetch`.
pub const MAX_FETCH_COUNT: u8 = 16;
/// A `Fetch` without a session (only the logo, file id 0) must be at least
/// this long, so the server is never an amplifier: the answer is not bigger
/// than the question.
pub const UNAUTH_FETCH_MIN_LEN: usize = 1100;
/// File id of the server logo.
pub const LOGO_FILE_ID: u32 = 0;
/// Largest payload of one reliable message.
pub const MAX_MESSAGE_LEN: usize = 1180;
/// Largest event argument block (encoded [`value::Value`]s).
pub const MAX_EVENT_ARGS: usize = 900;
pub const SHA256_LEN: usize = 32;
/// X25519 public key length.
pub const KEY_LEN: usize = 32;
/// Length of the key confirmation in WELCOME.
pub const CONFIRM_LEN: usize = 16;
/// A HELLO must be padded to this many bytes: the server answers it with a
/// WELCOME and the first reliable messages, so a small spoofed HELLO must not
/// make it send more than it got (amplification).
pub const HELLO_MIN_LEN: usize = 1100;
/// Bytes a SEALED packet adds around the packet inside it.
pub const SEALED_OVERHEAD: usize = secure::SEALED_HEADER_LEN + secure::TAG_LEN;
/// Largest datagram on the wire: a full packet inside a SEALED one.
pub const MAX_DATAGRAM: usize = MAX_PACKET + SEALED_OVERHEAD;
/// INFO flag: a "modded" server (scripts, resource downloads). Without it the
/// server is a "standard" server: everyone in one world, nothing to download.
pub const SERVER_FLAG_MODDED: u8 = 0x01;
/// FILE_ENTRY kinds.
pub const FILE_KIND_DATA: u8 = 0;
pub const FILE_KIND_CLIENT_SCRIPT: u8 = 1;

#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Platform {
    Unknown = 0,
    Ps5 = 1,
    XboxSeries = 2,
    Pc = 3,
}

impl Platform {
    pub fn from_u8(v: u8) -> Platform {
        match v {
            1 => Platform::Ps5,
            2 => Platform::XboxSeries,
            3 => Platform::Pc,
            _ => Platform::Unknown,
        }
    }

    pub fn mask_bit(self) -> u8 {
        1 << (self as u8)
    }

    pub fn from_name(s: &str) -> Option<Platform> {
        match s.to_ascii_lowercase().as_str() {
            "ps5" => Some(Platform::Ps5),
            "xbox" | "xbox-series" | "xboxseries" => Some(Platform::XboxSeries),
            "pc" => Some(Platform::Pc),
            _ => None,
        }
    }
}

impl fmt::Display for Platform {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Platform::Unknown => "unknown",
            Platform::Ps5 => "ps5",
            Platform::XboxSeries => "xbox",
            Platform::Pc => "pc",
        })
    }
}

#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RejectReason {
    ServerFull = 1,
    ProtocolMismatch = 2,
    GameVersionMismatch = 3,
    PlatformNotAllowed = 4,
    InvalidName = 5,
    /// The message says why and for how long.
    Banned = 6,
    NotWhitelisted = 7,
}

#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LeaveReason {
    Quit = 0,
    Timeout = 1,
    Kicked = 2,
    ServerShutdown = 3,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct PlayerState {
    pub pos: [f32; 3],
    pub heading: f32,
    pub vel: [f32; 3],
    pub flags: u8,
    /// Vehicle model key (0 = on foot). Only meaningful with `FLAG_IN_VEHICLE`.
    pub vehicle_model: u64,
    /// Player id whose vehicle this is; 0 = the sender's own vehicle (then
    /// pos/heading/vel/pitch/roll describe that vehicle).
    pub vehicle_owner: u16,
    /// Seat: -1 = driver, 0.. = passenger seats.
    pub seat: i8,
    pub pitch: f32,
    pub roll: f32,
    /// Weapon in hand (model key, 0 = unarmed).
    pub weapon: u32,
    /// 0..=100, or `UNKNOWN_U8`.
    pub health: u8,
    /// 0..=100, or `UNKNOWN_U8`.
    pub armour: u8,
    /// Where the camera/weapon points up or down, radians (aiming).
    pub aim_pitch: f32,
    /// `VEH_*` bits; only meaningful in a vehicle.
    pub vehicle_flags: u8,
    /// Body and engine condition 0..=100, or `UNKNOWN_U8`.
    pub vehicle_body: u8,
    pub vehicle_engine: u8,
}

pub const FLAG_IN_VEHICLE: u8 = 0x01;
pub const FLAG_SPRINTING: u8 = 0x02;
pub const FLAG_JUMPING: u8 = 0x04;
pub const FLAG_AIMING: u8 = 0x08;
pub const FLAG_SHOOTING: u8 = 0x10;
pub const FLAG_CROUCHING: u8 = 0x20;
pub const FLAG_RELOADING: u8 = 0x40;
pub const FLAG_DEAD: u8 = 0x80;

/// `PlayerState::vehicle_flags` bits.
pub const VEH_ENGINE_ON: u8 = 0x01;
pub const VEH_LIGHTS: u8 = 0x02;
pub const VEH_HIGH_BEAM: u8 = 0x04;
pub const VEH_SIREN: u8 = 0x08;
pub const VEH_HORN: u8 = 0x10;
pub const VEH_DOOR_OPEN: u8 = 0x20;
pub const VEH_DESTROYED: u8 = 0x40;

/// Health/armour/damage value meaning "the client does not know it".
pub const UNKNOWN_U8: u8 = 255;

/// Zero position and movement; health, armour and vehicle condition
/// unknown (what a client that cannot read them sends).
impl Default for PlayerState {
    fn default() -> Self {
        PlayerState {
            pos: [0.0; 3],
            heading: 0.0,
            vel: [0.0; 3],
            flags: 0,
            vehicle_model: 0,
            vehicle_owner: 0,
            seat: 0,
            pitch: 0.0,
            roll: 0.0,
            weapon: 0,
            health: UNKNOWN_U8,
            armour: UNKNOWN_U8,
            aim_pitch: 0.0,
            vehicle_flags: 0,
            vehicle_body: UNKNOWN_U8,
            vehicle_engine: UNKNOWN_U8,
        }
    }
}

impl PlayerState {
    pub const WIRE_LEN: usize = 61;

    /// True if all values are finite and inside the allowed range.
    pub fn is_valid(&self) -> bool {
        self.pos
            .iter()
            .all(|v| v.is_finite() && v.abs() < MAX_COORD)
            && self
                .vel
                .iter()
                .all(|v| v.is_finite() && v.abs() < MAX_SPEED)
            && self.heading.is_finite()
            && self.pitch.is_finite()
            && self.roll.is_finite()
            && self.aim_pitch.is_finite()
            && self.aim_pitch.abs() <= 4.0
            && (self.health <= 100 || self.health == UNKNOWN_U8)
            && (self.armour <= 100 || self.armour == UNKNOWN_U8)
            && (self.vehicle_body <= 100 || self.vehicle_body == UNKNOWN_U8)
            && (self.vehicle_engine <= 100 || self.vehicle_engine == UNKNOWN_U8)
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct SnapshotEntry {
    pub player_id: u16,
    pub state: PlayerState,
}

#[derive(Debug, Clone, PartialEq)]
pub struct RosterEntry {
    pub player_id: u16,
    pub platform: Platform,
    /// Character model key chosen by a server script (0 = the client's default).
    pub model: u64,
    pub name: String,
}

/// A reliable message (inside `Packet::Rel`).
#[derive(Debug, Clone, PartialEq)]
pub enum Message {
    /// S→C: a player left (was an unreliable packet before v3).
    PlayerLeft { player_id: u16, reason: u8 },
    /// Both ways. C→S: `from` and `author` are ignored (send 0 and "").
    /// S→C: `from` = sender's player id, 0 = the server.
    Chat {
        from: u16,
        author: String,
        text: String,
    },
    /// Both ways: a named script event with encoded arguments
    /// (`value::encode_args`). C→S events reach only handlers of events a
    /// script registered with `RegisterNetEvent`.
    Event { name: String, args: Vec<u8> },
    /// S→C, right after joining: what the server list also shows.
    ServerInfo {
        description: String,
        logo_size: u32,
        logo_sha256: [u8; SHA256_LEN],
    },
    /// S→C: one file the client should have (resource manifest).
    FileEntry {
        file_id: u32,
        size: u32,
        sha256: [u8; SHA256_LEN],
        /// `FILE_KIND_*`: a data file, or a script the client runs (in
        /// manifest order).
        kind: u8,
        resource: String,
        path: String,
    },
    /// S→C: the manifest is complete.
    FilesEnd { count: u16, total_size: u32 },
    /// C→S: all files of the manifest are there (or failed).
    FilesReady { ok: u16, failed: u16 },
    /// S→C: short on-screen text.
    Notice { text: String },
    /// S→C, right after WELCOME on a server with accounts: log in or create
    /// an account. `salt` is the server's (fixed), `nonce` new per session.
    AuthChallenge {
        flags: u8,
        salt: [u8; AUTH_SALT_LEN],
        nonce: [u8; 32],
    },
    /// C→S: `mode` AUTH_LOGIN (proof = HMAC-SHA256(key, nonce ‖ token)) or
    /// AUTH_REGISTER (proof = key). key = PBKDF2-HMAC-SHA256(password,
    /// salt ‖ lower(account), AUTH_ITERATIONS, 32).
    Auth {
        mode: u8,
        account: String,
        proof: [u8; 32],
    },
    /// S→C: the answer (`AUTH_*` status). On success the player is in the world.
    AuthResult {
        status: u8,
        account_id: u32,
        account: String,
        message: String,
    },
    /// C→S, on a server with `AUTH_FLAG_CENTRAL`: the ticket from the
    /// central account server and
    /// proof = [`ticket::proof`]`(X25519(holder secret, server_key), nonce, token)`.
    AuthTicket { ticket: Vec<u8>, proof: [u8; 32] },
    /// S→C, modded servers: `character_status::OK` (text = the chosen name)
    /// or a request to choose a first and last name (text says why).
    CharacterAsk { status: u8, text: String },
    /// C→S: the character name the player chose.
    Character { first: String, last: String },
}

pub mod msg_kind {
    pub const PLAYER_LEFT: u8 = 0x01;
    pub const CHAT: u8 = 0x02;
    pub const EVENT: u8 = 0x03;
    pub const SERVER_INFO: u8 = 0x04;
    pub const FILE_ENTRY: u8 = 0x05;
    pub const FILES_END: u8 = 0x06;
    pub const FILES_READY: u8 = 0x07;
    pub const NOTICE: u8 = 0x08;
    pub const AUTH_CHALLENGE: u8 = 0x09;
    pub const AUTH: u8 = 0x0A;
    pub const AUTH_RESULT: u8 = 0x0B;
    pub const AUTH_TICKET: u8 = 0x0C;
    pub const CHARACTER_ASK: u8 = 0x0D;
    pub const CHARACTER: u8 = 0x0E;
}

/// AUTH_CHALLENGE flags: log in with an account of this server (AUTH) …
pub const AUTH_FLAG_LOCAL: u8 = 0x01;
/// … or with a ticket of the central account server (AUTH_TICKET).
pub const AUTH_FLAG_CENTRAL: u8 = 0x02;
/// Longest ticket accepted.
pub const MAX_TICKET_LEN: usize = 256;

/// CHARACTER_ASK status.
pub mod character_status {
    /// Accepted: the player is in the world under this name.
    pub const OK: u8 = 0;
    /// First join: choose a name.
    pub const CHOOSE: u8 = 1;
    pub const INVALID: u8 = 2;
    pub const TAKEN: u8 = 3;
}

/// One part (first or last name) of a character name: 2–16 characters,
/// letters, single spaces, `-` and `'`; starts and ends with a letter.
pub fn is_valid_character_part(s: &str) -> bool {
    let n = s.chars().count();
    let ok_chars = s
        .chars()
        .all(|c| c.is_alphabetic() || c == ' ' || c == '-' || c == '\'');
    let edges = s.chars().next().is_some_and(char::is_alphabetic)
        && s.chars().last().is_some_and(char::is_alphabetic);
    let no_runs = !s
        .chars()
        .zip(s.chars().skip(1))
        .any(|(a, b)| !a.is_alphabetic() && !b.is_alphabetic());
    (2..=16).contains(&n) && ok_chars && edges && no_runs
}

/// Accounts: PBKDF2 rounds clients use to turn a password into a key.
pub const AUTH_ITERATIONS: u32 = 20_000;
pub const AUTH_SALT_LEN: usize = 16;
pub const AUTH_LOGIN: u8 = 0;
pub const AUTH_REGISTER: u8 = 1;
/// AUTH_RESULT status.
pub mod auth_status {
    pub const OK: u8 = 0;
    pub const WRONG_PASSWORD: u8 = 1;
    pub const UNKNOWN_ACCOUNT: u8 = 2;
    pub const NAME_TAKEN: u8 = 3;
    pub const INVALID_NAME: u8 = 4;
    pub const TOO_MANY_TRIES: u8 = 5;
    pub const BANNED: u8 = 6;
    pub const NOT_WHITELISTED: u8 = 7;
    /// The central ticket is invalid or expired: log in again.
    pub const TICKET_INVALID: u8 = 8;
}

/// Account names: 3–24 characters, letters, digits, `_` and `-`.
pub fn is_valid_account_name(n: &str) -> bool {
    (3..=24).contains(&n.len())
        && n.chars()
            .all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-')
}

#[derive(Debug, Clone, PartialEq)]
pub enum Packet {
    Hello {
        platform: Platform,
        game_version: u32,
        client_nonce: u32,
        name: String,
        /// The client's one-time X25519 public key.
        key_share: [u8; KEY_LEN],
        /// Zero bytes up to `HELLO_MIN_LEN`.
        padding: usize,
    },
    Welcome {
        client_nonce: u32,
        player_id: u16,
        session_token: u32,
        tick_rate: u16,
        max_players: u16,
        server_name: String,
        /// The server's one-time X25519 public key for this session.
        key_share: [u8; KEY_LEN],
        /// The server's long-term public key (its identity, pinned by clients).
        server_key: [u8; KEY_LEN],
        /// Proves that the server holds the secret of `server_key`.
        confirm: [u8; CONFIRM_LEN],
    },
    Reject {
        client_nonce: u32,
        reason: u8,
        message: String,
    },
    State {
        session_token: u32,
        seq: u32,
        state: PlayerState,
    },
    Snapshot {
        server_tick: u32,
        entries: Vec<SnapshotEntry>,
    },
    Roster {
        entries: Vec<RosterEntry>,
    },
    Ping {
        session_token: u32,
        ping_id: u32,
    },
    Pong {
        ping_id: u32,
    },
    Bye {
        session_token: u32,
    },
    Kick {
        reason: u8,
        message: String,
    },
    Query {
        nonce: u32,
    },
    Info {
        nonce: u32,
        players: u16,
        max_players: u16,
        game_version: u32,
        platform_mask: u8,
        name: String,
        description: String,
        /// 0 = no logo.
        logo_size: u32,
        logo_sha256: [u8; SHA256_LEN],
        /// Files a client downloads on joining, and their total size.
        resource_files: u16,
        download_size: u32,
        /// `SERVER_FLAG_*` bits.
        flags: u8,
        /// The server's long-term public key (shown as a fingerprint).
        server_key: [u8; KEY_LEN],
    },
    /// C→S: send `count` chunks of file `file_id` from `offset`. Without a
    /// session (`session_token` 0) only the logo, one chunk, and the packet
    /// must be padded to `UNAUTH_FETCH_MIN_LEN`.
    Fetch {
        session_token: u32,
        file_id: u32,
        offset: u32,
        count: u8,
        padding: usize,
    },
    /// S→C: file data.
    Chunk {
        file_id: u32,
        offset: u32,
        total: u32,
        data: Vec<u8>,
    },
    /// Both ways: reliable message number `seq` (wrapping).
    Rel {
        session_token: u32,
        seq: u16,
        message: Message,
    },
    /// Both ways: every message before `next` has arrived; bit i of `mask`
    /// means `next + 1 + i` has arrived too.
    Ack {
        session_token: u32,
        next: u16,
        mask: u32,
    },
    /// C→central (inside SEALED): a request; repeated with the same
    /// `request_id` until the reply arrives.
    Account {
        request_id: u32,
        request: AccountRequest,
    },
    /// central→C (inside SEALED): the answer to `request_id`.
    AccountReply {
        request_id: u32,
        reply: AccountReply,
    },
}

/// What a client asks the central account server.
#[derive(Debug, Clone, PartialEq)]
pub enum AccountRequest {
    /// `op` ACCOUNT_LOGIN or ACCOUNT_REGISTER. key = PBKDF2 of the password
    /// with `CENTRAL_SALT` (as for AUTH); holder = the X25519 public key the
    /// ticket is bound to.
    Login {
        op: u8,
        account: String,
        key: [u8; 32],
        holder: [u8; KEY_LEN],
    },
    /// The official server list from entry `start` on.
    List { start: u16 },
}

/// The central account server's answers.
#[derive(Debug, Clone, PartialEq)]
pub enum AccountReply {
    /// `status`: `auth_status`. On OK `ticket` is set.
    Login {
        op: u8,
        status: u8,
        account_id: u32,
        account: String,
        message: String,
        ticket: Vec<u8>,
    },
    /// Part of the official server list (`total` entries in all).
    List {
        total: u16,
        entries: Vec<ListedServer>,
    },
}

/// An entry of the official server list.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ListedServer {
    pub name: String,
    pub host: String,
    pub port: u16,
    /// `SERVER_FLAG_*` as the owner registered it.
    pub flags: u8,
}

pub const ACCOUNT_LOGIN: u8 = 0;
pub const ACCOUNT_REGISTER: u8 = 1;
pub const ACCOUNT_LIST: u8 = 2;
/// Official list entries per ACCOUNT_REPLY at most.
pub const MAX_LIST_ENTRIES: usize = 3;
/// The salt every client uses for central accounts (with the lower-case
/// account name, as for AUTH).
pub const CENTRAL_SALT: [u8; AUTH_SALT_LEN] = *b"NextGenM central";
/// Public Ed25519 key (hex) of the official central account server: game
/// servers accept its tickets by default (`central_key`). Empty until the
/// project's central server runs; see docs/CENTRAL.md.
pub const OFFICIAL_CENTRAL_KEY: &str = "";
/// Default UDP port of the central account server.
pub const CENTRAL_PORT: u16 = 27460;

pub mod kind {
    pub const HELLO: u8 = 0x01;
    pub const WELCOME: u8 = 0x02;
    pub const REJECT: u8 = 0x03;
    pub const STATE: u8 = 0x10;
    pub const SNAPSHOT: u8 = 0x11;
    pub const ROSTER: u8 = 0x12;
    pub const PING: u8 = 0x20;
    pub const PONG: u8 = 0x21;
    pub const BYE: u8 = 0x30;
    pub const KICK: u8 = 0x31;
    pub const QUERY: u8 = 0x40;
    pub const INFO: u8 = 0x41;
    pub const FETCH: u8 = 0x42;
    pub const CHUNK: u8 = 0x43;
    pub const REL: u8 = 0x50;
    pub const ACK: u8 = 0x51;
    /// An encrypted packet, see [`secure`].
    pub const SEALED: u8 = 0x60;
    pub const ACCOUNT: u8 = 0x70;
    pub const ACCOUNT_REPLY: u8 = 0x71;
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum DecodeError {
    TooShort,
    BadMagic,
    /// Header version differs; carries the version the peer sent.
    VersionMismatch(u8),
    UnknownType(u8),
    BadString,
    TooManyEntries,
    TrailingBytes,
    BadValue,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{self:?}")
    }
}

impl std::error::Error for DecodeError {}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum EncodeError {
    StringTooLong,
    TooManyEntries,
    TooLarge,
}

impl fmt::Display for EncodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{self:?}")
    }
}

impl std::error::Error for EncodeError {}

// ---------------------------------------------------------------- encoding

pub(crate) struct Writer(pub(crate) Vec<u8>);

impl Writer {
    pub(crate) fn u8(&mut self, v: u8) {
        self.0.push(v);
    }
    pub(crate) fn u16(&mut self, v: u16) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    pub(crate) fn u32(&mut self, v: u32) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    pub(crate) fn u64(&mut self, v: u64) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn f32(&mut self, v: f32) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn str(&mut self, s: &str) -> Result<(), EncodeError> {
        let len = u8::try_from(s.len()).map_err(|_| EncodeError::StringTooLong)?;
        self.u8(len);
        self.0.extend_from_slice(s.as_bytes());
        Ok(())
    }
    /// u16 length + bytes.
    fn blob(&mut self, b: &[u8]) -> Result<(), EncodeError> {
        let len = u16::try_from(b.len()).map_err(|_| EncodeError::TooLarge)?;
        self.u16(len);
        self.0.extend_from_slice(b);
        Ok(())
    }
    fn state(&mut self, s: &PlayerState) {
        for v in s.pos {
            self.f32(v);
        }
        self.f32(s.heading);
        for v in s.vel {
            self.f32(v);
        }
        self.u8(s.flags);
        self.u64(s.vehicle_model);
        self.u16(s.vehicle_owner);
        self.u8(s.seat as u8);
        self.f32(s.pitch);
        self.f32(s.roll);
        self.u32(s.weapon);
        self.u8(s.health);
        self.u8(s.armour);
        self.f32(s.aim_pitch);
        self.u8(s.vehicle_flags);
        self.u8(s.vehicle_body);
        self.u8(s.vehicle_engine);
    }
}

impl Message {
    pub fn kind(&self) -> u8 {
        match self {
            Message::PlayerLeft { .. } => msg_kind::PLAYER_LEFT,
            Message::Chat { .. } => msg_kind::CHAT,
            Message::Event { .. } => msg_kind::EVENT,
            Message::ServerInfo { .. } => msg_kind::SERVER_INFO,
            Message::FileEntry { .. } => msg_kind::FILE_ENTRY,
            Message::FilesEnd { .. } => msg_kind::FILES_END,
            Message::FilesReady { .. } => msg_kind::FILES_READY,
            Message::Notice { .. } => msg_kind::NOTICE,
            Message::AuthChallenge { .. } => msg_kind::AUTH_CHALLENGE,
            Message::Auth { .. } => msg_kind::AUTH,
            Message::AuthResult { .. } => msg_kind::AUTH_RESULT,
            Message::AuthTicket { .. } => msg_kind::AUTH_TICKET,
            Message::CharacterAsk { .. } => msg_kind::CHARACTER_ASK,
            Message::Character { .. } => msg_kind::CHARACTER,
        }
    }

    fn write(&self, w: &mut Writer) -> Result<(), EncodeError> {
        w.u8(self.kind());
        match self {
            Message::PlayerLeft { player_id, reason } => {
                w.u16(*player_id);
                w.u8(*reason);
            }
            Message::Chat { from, author, text } => {
                w.u16(*from);
                w.str(author)?;
                w.str(text)?;
            }
            Message::Event { name, args } => {
                if args.len() > MAX_EVENT_ARGS {
                    return Err(EncodeError::TooLarge);
                }
                w.str(name)?;
                w.blob(args)?;
            }
            Message::ServerInfo {
                description,
                logo_size,
                logo_sha256,
            } => {
                w.str(description)?;
                w.u32(*logo_size);
                w.0.extend_from_slice(logo_sha256);
            }
            Message::FileEntry {
                file_id,
                size,
                sha256,
                kind,
                resource,
                path,
            } => {
                w.u32(*file_id);
                w.u32(*size);
                w.0.extend_from_slice(sha256);
                w.u8(*kind);
                w.str(resource)?;
                w.str(path)?;
            }
            Message::FilesEnd { count, total_size } => {
                w.u16(*count);
                w.u32(*total_size);
            }
            Message::FilesReady { ok, failed } => {
                w.u16(*ok);
                w.u16(*failed);
            }
            Message::Notice { text } => w.str(text)?,
            Message::AuthChallenge { flags, salt, nonce } => {
                w.u8(*flags);
                w.0.extend_from_slice(salt);
                w.0.extend_from_slice(nonce);
            }
            Message::Auth {
                mode,
                account,
                proof,
            } => {
                w.u8(*mode);
                w.str(account)?;
                w.0.extend_from_slice(proof);
            }
            Message::AuthResult {
                status,
                account_id,
                account,
                message,
            } => {
                w.u8(*status);
                w.u32(*account_id);
                w.str(account)?;
                w.str(message)?;
            }
            Message::AuthTicket { ticket, proof } => {
                if ticket.len() > MAX_TICKET_LEN {
                    return Err(EncodeError::TooLarge);
                }
                w.blob(ticket)?;
                w.0.extend_from_slice(proof);
            }
            Message::CharacterAsk { status, text } => {
                w.u8(*status);
                w.str(text)?;
            }
            Message::Character { first, last } => {
                w.str(first)?;
                w.str(last)?;
            }
        }
        Ok(())
    }

    /// Encodes the message alone (kind byte + body).
    pub fn encode(&self) -> Result<Vec<u8>, EncodeError> {
        let mut w = Writer(Vec::with_capacity(32));
        self.write(&mut w)?;
        if w.0.len() > MAX_MESSAGE_LEN {
            return Err(EncodeError::TooLarge);
        }
        Ok(w.0)
    }

    fn read(r: &mut Reader) -> Result<Message, DecodeError> {
        Ok(match r.u8()? {
            msg_kind::PLAYER_LEFT => Message::PlayerLeft {
                player_id: r.u16()?,
                reason: r.u8()?,
            },
            msg_kind::CHAT => Message::Chat {
                from: r.u16()?,
                author: r.str()?,
                text: r.str()?,
            },
            msg_kind::EVENT => {
                let name = r.str()?;
                let args = r.blob()?;
                if args.len() > MAX_EVENT_ARGS {
                    return Err(DecodeError::TooManyEntries);
                }
                Message::Event { name, args }
            }
            msg_kind::SERVER_INFO => Message::ServerInfo {
                description: r.str()?,
                logo_size: r.u32()?,
                logo_sha256: r.sha()?,
            },
            msg_kind::FILE_ENTRY => Message::FileEntry {
                file_id: r.u32()?,
                size: r.u32()?,
                sha256: r.sha()?,
                kind: r.u8()?,
                resource: r.str()?,
                path: r.str()?,
            },
            msg_kind::FILES_END => Message::FilesEnd {
                count: r.u16()?,
                total_size: r.u32()?,
            },
            msg_kind::FILES_READY => Message::FilesReady {
                ok: r.u16()?,
                failed: r.u16()?,
            },
            msg_kind::NOTICE => Message::Notice { text: r.str()? },
            msg_kind::AUTH_CHALLENGE => Message::AuthChallenge {
                flags: r.u8()?,
                salt: r.take(AUTH_SALT_LEN)?.try_into().unwrap(),
                nonce: r.take(32)?.try_into().unwrap(),
            },
            msg_kind::AUTH => Message::Auth {
                mode: r.u8()?,
                account: r.str()?,
                proof: r.sha()?,
            },
            msg_kind::AUTH_RESULT => Message::AuthResult {
                status: r.u8()?,
                account_id: r.u32()?,
                account: r.str()?,
                message: r.str()?,
            },
            msg_kind::AUTH_TICKET => {
                let ticket = r.blob()?;
                if ticket.len() > MAX_TICKET_LEN {
                    return Err(DecodeError::TooManyEntries);
                }
                Message::AuthTicket {
                    ticket,
                    proof: r.sha()?,
                }
            }
            msg_kind::CHARACTER_ASK => Message::CharacterAsk {
                status: r.u8()?,
                text: r.str()?,
            },
            msg_kind::CHARACTER => Message::Character {
                first: r.str()?,
                last: r.str()?,
            },
            other => return Err(DecodeError::UnknownType(other)),
        })
    }

    /// Decodes a message encoded with [`Message::encode`].
    pub fn decode(buf: &[u8]) -> Result<Message, DecodeError> {
        let mut r = Reader { buf, pos: 0 };
        let m = Message::read(&mut r)?;
        if r.pos != buf.len() {
            return Err(DecodeError::TrailingBytes);
        }
        Ok(m)
    }
}

impl Packet {
    pub fn kind(&self) -> u8 {
        match self {
            Packet::Hello { .. } => kind::HELLO,
            Packet::Welcome { .. } => kind::WELCOME,
            Packet::Reject { .. } => kind::REJECT,
            Packet::State { .. } => kind::STATE,
            Packet::Snapshot { .. } => kind::SNAPSHOT,
            Packet::Roster { .. } => kind::ROSTER,
            Packet::Ping { .. } => kind::PING,
            Packet::Pong { .. } => kind::PONG,
            Packet::Bye { .. } => kind::BYE,
            Packet::Kick { .. } => kind::KICK,
            Packet::Query { .. } => kind::QUERY,
            Packet::Info { .. } => kind::INFO,
            Packet::Fetch { .. } => kind::FETCH,
            Packet::Chunk { .. } => kind::CHUNK,
            Packet::Rel { .. } => kind::REL,
            Packet::Ack { .. } => kind::ACK,
            Packet::Account { .. } => kind::ACCOUNT,
            Packet::AccountReply { .. } => kind::ACCOUNT_REPLY,
        }
    }

    pub fn encode(&self) -> Result<Vec<u8>, EncodeError> {
        let mut w = Writer(Vec::with_capacity(64));
        w.0.extend_from_slice(&MAGIC);
        w.u8(PROTOCOL_VERSION);
        w.u8(self.kind());
        match self {
            Packet::Hello {
                platform,
                game_version,
                client_nonce,
                name,
                key_share,
                padding,
            } => {
                w.u8(*platform as u8);
                w.u32(*game_version);
                w.u32(*client_nonce);
                w.str(name)?;
                w.0.extend_from_slice(key_share);
                w.0.resize(w.0.len() + *padding, 0);
            }
            Packet::Welcome {
                client_nonce,
                player_id,
                session_token,
                tick_rate,
                max_players,
                server_name,
                key_share,
                server_key,
                confirm,
            } => {
                w.u32(*client_nonce);
                w.u16(*player_id);
                w.u32(*session_token);
                w.u16(*tick_rate);
                w.u16(*max_players);
                w.str(server_name)?;
                w.0.extend_from_slice(key_share);
                w.0.extend_from_slice(server_key);
                w.0.extend_from_slice(confirm);
            }
            Packet::Reject {
                client_nonce,
                reason,
                message,
            } => {
                w.u32(*client_nonce);
                w.u8(*reason);
                w.str(message)?;
            }
            Packet::State {
                session_token,
                seq,
                state,
            } => {
                w.u32(*session_token);
                w.u32(*seq);
                w.state(state);
            }
            Packet::Snapshot {
                server_tick,
                entries,
            } => {
                if entries.len() > MAX_SNAPSHOT_ENTRIES {
                    return Err(EncodeError::TooManyEntries);
                }
                w.u32(*server_tick);
                w.u8(entries.len() as u8);
                for e in entries {
                    w.u16(e.player_id);
                    w.state(&e.state);
                }
            }
            Packet::Roster { entries } => {
                if entries.len() > MAX_ROSTER_ENTRIES {
                    return Err(EncodeError::TooManyEntries);
                }
                w.u8(entries.len() as u8);
                for e in entries {
                    w.u16(e.player_id);
                    w.u8(e.platform as u8);
                    w.u64(e.model);
                    w.str(&e.name)?;
                }
            }
            Packet::Ping {
                session_token,
                ping_id,
            } => {
                w.u32(*session_token);
                w.u32(*ping_id);
            }
            Packet::Pong { ping_id } => w.u32(*ping_id),
            Packet::Bye { session_token } => w.u32(*session_token),
            Packet::Kick { reason, message } => {
                w.u8(*reason);
                w.str(message)?;
            }
            Packet::Query { nonce } => w.u32(*nonce),
            Packet::Info {
                nonce,
                players,
                max_players,
                game_version,
                platform_mask,
                name,
                description,
                logo_size,
                logo_sha256,
                resource_files,
                download_size,
                flags,
                server_key,
            } => {
                w.u32(*nonce);
                w.u16(*players);
                w.u16(*max_players);
                w.u32(*game_version);
                w.u8(*platform_mask);
                w.str(name)?;
                w.str(description)?;
                w.u32(*logo_size);
                w.0.extend_from_slice(logo_sha256);
                w.u16(*resource_files);
                w.u32(*download_size);
                w.u8(*flags);
                w.0.extend_from_slice(server_key);
            }
            Packet::Fetch {
                session_token,
                file_id,
                offset,
                count,
                padding,
            } => {
                w.u32(*session_token);
                w.u32(*file_id);
                w.u32(*offset);
                w.u8(*count);
                w.0.resize(w.0.len() + *padding, 0);
            }
            Packet::Chunk {
                file_id,
                offset,
                total,
                data,
            } => {
                if data.len() > CHUNK_SIZE {
                    return Err(EncodeError::TooLarge);
                }
                w.u32(*file_id);
                w.u32(*offset);
                w.u32(*total);
                w.blob(data)?;
            }
            Packet::Rel {
                session_token,
                seq,
                message,
            } => {
                w.u32(*session_token);
                w.u16(*seq);
                message.write(&mut w)?;
            }
            Packet::Ack {
                session_token,
                next,
                mask,
            } => {
                w.u32(*session_token);
                w.u16(*next);
                w.u32(*mask);
            }
            Packet::Account {
                request_id,
                request,
            } => {
                w.u32(*request_id);
                match request {
                    AccountRequest::Login {
                        op,
                        account,
                        key,
                        holder,
                    } => {
                        w.u8(*op);
                        w.str(account)?;
                        w.0.extend_from_slice(key);
                        w.0.extend_from_slice(holder);
                    }
                    AccountRequest::List { start } => {
                        w.u8(ACCOUNT_LIST);
                        w.u16(*start);
                    }
                }
            }
            Packet::AccountReply { request_id, reply } => {
                w.u32(*request_id);
                match reply {
                    AccountReply::Login {
                        op,
                        status,
                        account_id,
                        account,
                        message,
                        ticket,
                    } => {
                        if ticket.len() > MAX_TICKET_LEN {
                            return Err(EncodeError::TooLarge);
                        }
                        w.u8(*op);
                        w.u8(*status);
                        w.u32(*account_id);
                        w.str(account)?;
                        w.str(message)?;
                        w.blob(ticket)?;
                    }
                    AccountReply::List { total, entries } => {
                        if entries.len() > MAX_LIST_ENTRIES {
                            return Err(EncodeError::TooManyEntries);
                        }
                        w.u8(ACCOUNT_LIST);
                        w.u8(auth_status::OK);
                        w.u16(*total);
                        w.u8(entries.len() as u8);
                        for e in entries {
                            w.str(&e.name)?;
                            w.str(&e.host)?;
                            w.u16(e.port);
                            w.u8(e.flags);
                        }
                    }
                }
            }
        }
        if w.0.len() > MAX_PACKET {
            return Err(EncodeError::TooLarge);
        }
        Ok(w.0)
    }

    pub fn decode(buf: &[u8]) -> Result<Packet, DecodeError> {
        if buf.len() < HEADER_LEN {
            return Err(DecodeError::TooShort);
        }
        if buf[0..2] != MAGIC {
            return Err(DecodeError::BadMagic);
        }
        if buf[2] != PROTOCOL_VERSION {
            return Err(DecodeError::VersionMismatch(buf[2]));
        }
        let ty = buf[3];
        let mut r = Reader {
            buf,
            pos: HEADER_LEN,
        };
        let p = match ty {
            kind::HELLO => {
                let platform = Platform::from_u8(r.u8()?);
                let game_version = r.u32()?;
                let client_nonce = r.u32()?;
                let name = r.str()?;
                let key_share = r.sha()?;
                let padding = buf.len() - r.pos;
                if buf[r.pos..].iter().any(|&b| b != 0) {
                    return Err(DecodeError::TrailingBytes);
                }
                r.pos = buf.len();
                Packet::Hello {
                    platform,
                    game_version,
                    client_nonce,
                    name,
                    key_share,
                    padding,
                }
            }
            kind::WELCOME => Packet::Welcome {
                client_nonce: r.u32()?,
                player_id: r.u16()?,
                session_token: r.u32()?,
                tick_rate: r.u16()?,
                max_players: r.u16()?,
                server_name: r.str()?,
                key_share: r.sha()?,
                server_key: r.sha()?,
                confirm: r.take(CONFIRM_LEN)?.try_into().unwrap(),
            },
            kind::REJECT => Packet::Reject {
                client_nonce: r.u32()?,
                reason: r.u8()?,
                message: r.str()?,
            },
            kind::STATE => Packet::State {
                session_token: r.u32()?,
                seq: r.u32()?,
                state: r.state()?,
            },
            kind::SNAPSHOT => {
                let server_tick = r.u32()?;
                let n = r.u8()? as usize;
                if n > MAX_SNAPSHOT_ENTRIES {
                    return Err(DecodeError::TooManyEntries);
                }
                let mut entries = Vec::with_capacity(n);
                for _ in 0..n {
                    entries.push(SnapshotEntry {
                        player_id: r.u16()?,
                        state: r.state()?,
                    });
                }
                Packet::Snapshot {
                    server_tick,
                    entries,
                }
            }
            kind::ROSTER => {
                let n = r.u8()? as usize;
                if n > MAX_ROSTER_ENTRIES {
                    return Err(DecodeError::TooManyEntries);
                }
                let mut entries = Vec::with_capacity(n);
                for _ in 0..n {
                    entries.push(RosterEntry {
                        player_id: r.u16()?,
                        platform: Platform::from_u8(r.u8()?),
                        model: r.u64()?,
                        name: r.str()?,
                    });
                }
                Packet::Roster { entries }
            }
            kind::PING => Packet::Ping {
                session_token: r.u32()?,
                ping_id: r.u32()?,
            },
            kind::PONG => Packet::Pong { ping_id: r.u32()? },
            kind::BYE => Packet::Bye {
                session_token: r.u32()?,
            },
            kind::KICK => Packet::Kick {
                reason: r.u8()?,
                message: r.str()?,
            },
            kind::QUERY => Packet::Query { nonce: r.u32()? },
            kind::INFO => Packet::Info {
                nonce: r.u32()?,
                players: r.u16()?,
                max_players: r.u16()?,
                game_version: r.u32()?,
                platform_mask: r.u8()?,
                name: r.str()?,
                description: r.str()?,
                logo_size: r.u32()?,
                logo_sha256: r.sha()?,
                resource_files: r.u16()?,
                download_size: r.u32()?,
                flags: r.u8()?,
                server_key: r.sha()?,
            },
            kind::FETCH => {
                let session_token = r.u32()?;
                let file_id = r.u32()?;
                let offset = r.u32()?;
                let count = r.u8()?;
                let padding = buf.len() - r.pos;
                r.pos = buf.len(); // the rest is padding
                Packet::Fetch {
                    session_token,
                    file_id,
                    offset,
                    count,
                    padding,
                }
            }
            kind::CHUNK => {
                let file_id = r.u32()?;
                let offset = r.u32()?;
                let total = r.u32()?;
                let data = r.blob()?;
                if data.len() > CHUNK_SIZE {
                    return Err(DecodeError::TooManyEntries);
                }
                Packet::Chunk {
                    file_id,
                    offset,
                    total,
                    data,
                }
            }
            kind::REL => Packet::Rel {
                session_token: r.u32()?,
                seq: r.u16()?,
                message: Message::read(&mut r)?,
            },
            kind::ACK => Packet::Ack {
                session_token: r.u32()?,
                next: r.u16()?,
                mask: r.u32()?,
            },
            kind::ACCOUNT => {
                let request_id = r.u32()?;
                let request = match r.u8()? {
                    op @ (ACCOUNT_LOGIN | ACCOUNT_REGISTER) => AccountRequest::Login {
                        op,
                        account: r.str()?,
                        key: r.sha()?,
                        holder: r.sha()?,
                    },
                    ACCOUNT_LIST => AccountRequest::List { start: r.u16()? },
                    _ => return Err(DecodeError::BadValue),
                };
                Packet::Account {
                    request_id,
                    request,
                }
            }
            kind::ACCOUNT_REPLY => {
                let request_id = r.u32()?;
                let op = r.u8()?;
                let status = r.u8()?;
                let reply = match op {
                    ACCOUNT_LOGIN | ACCOUNT_REGISTER => {
                        let account_id = r.u32()?;
                        let account = r.str()?;
                        let message = r.str()?;
                        let ticket = r.blob()?;
                        if ticket.len() > MAX_TICKET_LEN {
                            return Err(DecodeError::TooManyEntries);
                        }
                        AccountReply::Login {
                            op,
                            status,
                            account_id,
                            account,
                            message,
                            ticket,
                        }
                    }
                    ACCOUNT_LIST => {
                        let total = r.u16()?;
                        let n = r.u8()? as usize;
                        if n > MAX_LIST_ENTRIES {
                            return Err(DecodeError::TooManyEntries);
                        }
                        let mut entries = Vec::with_capacity(n);
                        for _ in 0..n {
                            entries.push(ListedServer {
                                name: r.str()?,
                                host: r.str()?,
                                port: r.u16()?,
                                flags: r.u8()?,
                            });
                        }
                        AccountReply::List { total, entries }
                    }
                    _ => return Err(DecodeError::BadValue),
                };
                Packet::AccountReply { request_id, reply }
            }
            other => return Err(DecodeError::UnknownType(other)),
        };
        if r.pos != buf.len() {
            return Err(DecodeError::TrailingBytes);
        }
        Ok(p)
    }
}

// ---------------------------------------------------------------- decoding

pub(crate) struct Reader<'a> {
    pub(crate) buf: &'a [u8],
    pub(crate) pos: usize,
}

impl Reader<'_> {
    pub(crate) fn take(&mut self, n: usize) -> Result<&[u8], DecodeError> {
        let end = self.pos.checked_add(n).ok_or(DecodeError::TooShort)?;
        let s = self.buf.get(self.pos..end).ok_or(DecodeError::TooShort)?;
        self.pos = end;
        Ok(s)
    }
    pub(crate) fn u8(&mut self) -> Result<u8, DecodeError> {
        Ok(self.take(1)?[0])
    }
    pub(crate) fn u16(&mut self) -> Result<u16, DecodeError> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    pub(crate) fn u32(&mut self) -> Result<u32, DecodeError> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    pub(crate) fn u64(&mut self) -> Result<u64, DecodeError> {
        Ok(u64::from_le_bytes(self.take(8)?.try_into().unwrap()))
    }
    fn f32(&mut self) -> Result<f32, DecodeError> {
        Ok(f32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn str(&mut self) -> Result<String, DecodeError> {
        let n = self.u8()? as usize;
        let b = self.take(n)?;
        if b.contains(&0) {
            return Err(DecodeError::BadString);
        }
        String::from_utf8(b.to_vec()).map_err(|_| DecodeError::BadString)
    }
    fn blob(&mut self) -> Result<Vec<u8>, DecodeError> {
        let n = self.u16()? as usize;
        Ok(self.take(n)?.to_vec())
    }
    fn sha(&mut self) -> Result<[u8; SHA256_LEN], DecodeError> {
        Ok(self.take(SHA256_LEN)?.try_into().unwrap())
    }
    fn state(&mut self) -> Result<PlayerState, DecodeError> {
        Ok(PlayerState {
            pos: [self.f32()?, self.f32()?, self.f32()?],
            heading: self.f32()?,
            vel: [self.f32()?, self.f32()?, self.f32()?],
            flags: self.u8()?,
            vehicle_model: self.u64()?,
            vehicle_owner: self.u16()?,
            seat: self.u8()? as i8,
            pitch: self.f32()?,
            roll: self.f32()?,
            weapon: self.u32()?,
            health: self.u8()?,
            armour: self.u8()?,
            aim_pitch: self.f32()?,
            vehicle_flags: self.u8()?,
            vehicle_body: self.u8()?,
            vehicle_engine: self.u8()?,
        })
    }
}

/// Validates a player name: 1..=32 bytes, no control characters, not only whitespace.
pub fn is_valid_name(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= MAX_NAME_LEN
        && !name.chars().any(char::is_control)
        && !name.trim().is_empty()
}

/// Chat text: 1..=255 bytes, no control characters.
pub fn is_valid_chat(text: &str) -> bool {
    !text.trim().is_empty() && text.len() <= 255 && !text.chars().any(char::is_control)
}

/// Cuts `s` to at most `max` bytes at a character boundary.
pub fn truncate_utf8(s: &str, max: usize) -> &str {
    if s.len() <= max {
        return s;
    }
    let mut end = max;
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

/// Wrapping "a is newer than b" for u32 sequence numbers.
pub fn seq_newer(a: u32, b: u32) -> bool {
    a != b && a.wrapping_sub(b) < u32::MAX / 2
}

#[cfg(test)]
mod tests;
