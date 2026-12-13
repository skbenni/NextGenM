//! NextGenM network protocol, version 1. See `docs/PROTOCOL.md`.
//!
//! The C client (`client/core/src/ngm_protocol.c`) implements the same format;
//! CI tests both against each other.

use std::fmt;

pub const MAGIC: [u8; 2] = *b"NG";
pub const PROTOCOL_VERSION: u8 = 1;
pub const DEFAULT_PORT: u16 = 27450;
pub const HEADER_LEN: usize = 4;
pub const MAX_PACKET: usize = 1200;
pub const MAX_NAME_LEN: usize = 32;
pub const MAX_SNAPSHOT_ENTRIES: usize = 32;
pub const MAX_ROSTER_ENTRIES: usize = 16;
pub const MAX_COORD: f32 = 100_000.0;
pub const MAX_SPEED: f32 = 1_000.0;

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
}

#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LeaveReason {
    Quit = 0,
    Timeout = 1,
    Kicked = 2,
    ServerShutdown = 3,
}

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct PlayerState {
    pub pos: [f32; 3],
    pub heading: f32,
    pub vel: [f32; 3],
    pub flags: u8,
}

impl PlayerState {
    pub const WIRE_LEN: usize = 29;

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
    pub name: String,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Packet {
    Hello {
        platform: Platform,
        game_version: u32,
        client_nonce: u32,
        name: String,
    },
    Welcome {
        client_nonce: u32,
        player_id: u16,
        session_token: u32,
        tick_rate: u16,
        max_players: u16,
        server_name: String,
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
    PlayerLeft {
        player_id: u16,
        reason: u8,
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
    },
}

pub mod kind {
    pub const HELLO: u8 = 0x01;
    pub const WELCOME: u8 = 0x02;
    pub const REJECT: u8 = 0x03;
    pub const STATE: u8 = 0x10;
    pub const SNAPSHOT: u8 = 0x11;
    pub const ROSTER: u8 = 0x12;
    pub const PLAYER_LEFT: u8 = 0x13;
    pub const PING: u8 = 0x20;
    pub const PONG: u8 = 0x21;
    pub const BYE: u8 = 0x30;
    pub const KICK: u8 = 0x31;
    pub const QUERY: u8 = 0x40;
    pub const INFO: u8 = 0x41;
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

struct Writer(Vec<u8>);

impl Writer {
    fn u8(&mut self, v: u8) {
        self.0.push(v);
    }
    fn u16(&mut self, v: u16) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn u32(&mut self, v: u32) {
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
    fn state(&mut self, s: &PlayerState) {
        for v in s.pos {
            self.f32(v);
        }
        self.f32(s.heading);
        for v in s.vel {
            self.f32(v);
        }
        self.u8(s.flags);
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
            Packet::PlayerLeft { .. } => kind::PLAYER_LEFT,
            Packet::Ping { .. } => kind::PING,
            Packet::Pong { .. } => kind::PONG,
            Packet::Bye { .. } => kind::BYE,
            Packet::Kick { .. } => kind::KICK,
            Packet::Query { .. } => kind::QUERY,
            Packet::Info { .. } => kind::INFO,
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
            } => {
                w.u8(*platform as u8);
                w.u32(*game_version);
                w.u32(*client_nonce);
                w.str(name)?;
            }
            Packet::Welcome {
                client_nonce,
                player_id,
                session_token,
                tick_rate,
                max_players,
                server_name,
            } => {
                w.u32(*client_nonce);
                w.u16(*player_id);
                w.u32(*session_token);
                w.u16(*tick_rate);
                w.u16(*max_players);
                w.str(server_name)?;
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
                    w.str(&e.name)?;
                }
            }
            Packet::PlayerLeft { player_id, reason } => {
                w.u16(*player_id);
                w.u8(*reason);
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
            } => {
                w.u32(*nonce);
                w.u16(*players);
                w.u16(*max_players);
                w.u32(*game_version);
                w.u8(*platform_mask);
                w.str(name)?;
                w.str(description)?;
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
            kind::HELLO => Packet::Hello {
                platform: Platform::from_u8(r.u8()?),
                game_version: r.u32()?,
                client_nonce: r.u32()?,
                name: r.str()?,
            },
            kind::WELCOME => Packet::Welcome {
                client_nonce: r.u32()?,
                player_id: r.u16()?,
                session_token: r.u32()?,
                tick_rate: r.u16()?,
                max_players: r.u16()?,
                server_name: r.str()?,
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
                        name: r.str()?,
                    });
                }
                Packet::Roster { entries }
            }
            kind::PLAYER_LEFT => Packet::PlayerLeft {
                player_id: r.u16()?,
                reason: r.u8()?,
            },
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
            },
            other => return Err(DecodeError::UnknownType(other)),
        };
        if r.pos != buf.len() {
            return Err(DecodeError::TrailingBytes);
        }
        Ok(p)
    }
}

// ---------------------------------------------------------------- decoding

struct Reader<'a> {
    buf: &'a [u8],
    pos: usize,
}

impl Reader<'_> {
    fn take(&mut self, n: usize) -> Result<&[u8], DecodeError> {
        let end = self.pos.checked_add(n).ok_or(DecodeError::TooShort)?;
        let s = self.buf.get(self.pos..end).ok_or(DecodeError::TooShort)?;
        self.pos = end;
        Ok(s)
    }
    fn u8(&mut self) -> Result<u8, DecodeError> {
        Ok(self.take(1)?[0])
    }
    fn u16(&mut self) -> Result<u16, DecodeError> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Result<u32, DecodeError> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn f32(&mut self) -> Result<f32, DecodeError> {
        Ok(f32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn str(&mut self) -> Result<String, DecodeError> {
        let n = self.u8()? as usize;
        let b = self.take(n)?;
        String::from_utf8(b.to_vec()).map_err(|_| DecodeError::BadString)
    }
    fn state(&mut self) -> Result<PlayerState, DecodeError> {
        Ok(PlayerState {
            pos: [self.f32()?, self.f32()?, self.f32()?],
            heading: self.f32()?,
            vel: [self.f32()?, self.f32()?, self.f32()?],
            flags: self.u8()?,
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

/// Wrapping "a is newer than b" for u32 sequence numbers.
pub fn seq_newer(a: u32, b: u32) -> bool {
    a != b && a.wrapping_sub(b) < u32::MAX / 2
}

#[cfg(test)]
mod tests {
    use super::*;

    fn st(x: f32) -> PlayerState {
        PlayerState {
            pos: [x, 2.0, 3.0],
            heading: 1.5,
            vel: [0.1, 0.2, 0.3],
            flags: 3,
        }
    }

    fn all_packets() -> Vec<Packet> {
        vec![
            Packet::Hello {
                platform: Platform::Ps5,
                game_version: 7,
                client_nonce: 42,
                name: "Lucia".into(),
            },
            Packet::Welcome {
                client_nonce: 42,
                player_id: 3,
                session_token: 0xDEADBEEF,
                tick_rate: 20,
                max_players: 32,
                server_name: "Test".into(),
            },
            Packet::Reject {
                client_nonce: 1,
                reason: RejectReason::ServerFull as u8,
                message: "voll".into(),
            },
            Packet::State {
                session_token: 9,
                seq: 10,
                state: st(1.0),
            },
            Packet::Snapshot {
                server_tick: 5,
                entries: vec![
                    SnapshotEntry {
                        player_id: 1,
                        state: st(4.0),
                    },
                    SnapshotEntry {
                        player_id: 2,
                        state: st(5.0),
                    },
                ],
            },
            Packet::Roster {
                entries: vec![RosterEntry {
                    player_id: 1,
                    platform: Platform::Pc,
                    name: "Jason".into(),
                }],
            },
            Packet::PlayerLeft {
                player_id: 1,
                reason: LeaveReason::Timeout as u8,
            },
            Packet::Ping {
                session_token: 1,
                ping_id: 2,
            },
            Packet::Pong { ping_id: 2 },
            Packet::Bye { session_token: 1 },
            Packet::Kick {
                reason: 3,
                message: "bye".into(),
            },
            Packet::Query { nonce: 77 },
            Packet::Info {
                nonce: 77,
                players: 1,
                max_players: 32,
                game_version: 0,
                platform_mask: 0b1110,
                name: "Srv".into(),
                description: "Desc äöü".into(),
            },
        ]
    }

    #[test]
    fn roundtrip_all() {
        for p in all_packets() {
            let bytes = p.encode().unwrap();
            assert_eq!(Packet::decode(&bytes).unwrap(), p, "{p:?}");
        }
    }

    #[test]
    fn truncated_packets_fail_cleanly() {
        for p in all_packets() {
            let bytes = p.encode().unwrap();
            for len in 0..bytes.len() {
                assert!(Packet::decode(&bytes[..len]).is_err(), "{p:?} len {len}");
            }
        }
    }

    #[test]
    fn rejects_trailing_bad_magic_and_version() {
        let mut b = Packet::Query { nonce: 1 }.encode().unwrap();
        b.push(0);
        assert_eq!(Packet::decode(&b), Err(DecodeError::TrailingBytes));
        assert_eq!(
            Packet::decode(b"XX\x01\x40\0\0\0\0"),
            Err(DecodeError::BadMagic)
        );
        assert_eq!(
            Packet::decode(b"NG\x09\x40\0\0\0\0"),
            Err(DecodeError::VersionMismatch(9))
        );
        assert_eq!(
            Packet::decode(b"NG\x01\x99"),
            Err(DecodeError::UnknownType(0x99))
        );
    }

    #[test]
    fn wire_layout_is_stable() {
        // Fixed bytes shared with the C test (client/core/tests) – changes here are protocol changes.
        let b = Packet::Hello {
            platform: Platform::Ps5,
            game_version: 0x01020304,
            client_nonce: 0xAABBCCDD,
            name: "ab".into(),
        }
        .encode()
        .unwrap();
        assert_eq!(
            b,
            [b'N', b'G', 1, 0x01, 1, 4, 3, 2, 1, 0xDD, 0xCC, 0xBB, 0xAA, 2, b'a', b'b']
        );
        let s = Packet::State {
            session_token: 1,
            seq: 2,
            state: st(1.0),
        }
        .encode()
        .unwrap();
        assert_eq!(s.len(), HEADER_LEN + 8 + PlayerState::WIRE_LEN);
    }

    #[test]
    fn limits() {
        let entries = vec![
            SnapshotEntry {
                player_id: 0,
                state: st(0.0)
            };
            MAX_SNAPSHOT_ENTRIES
        ];
        let full = Packet::Snapshot {
            server_tick: 0,
            entries,
        }
        .encode()
        .unwrap();
        assert!(full.len() <= MAX_PACKET);
        let too_many = vec![
            SnapshotEntry {
                player_id: 0,
                state: st(0.0)
            };
            MAX_SNAPSHOT_ENTRIES + 1
        ];
        assert_eq!(
            Packet::Snapshot {
                server_tick: 0,
                entries: too_many
            }
            .encode(),
            Err(EncodeError::TooManyEntries)
        );
        let long = "x".repeat(MAX_NAME_LEN);
        let roster = vec![
            RosterEntry {
                player_id: 0,
                platform: Platform::Pc,
                name: long
            };
            MAX_ROSTER_ENTRIES
        ];
        assert!(Packet::Roster { entries: roster }.encode().unwrap().len() <= MAX_PACKET);
        assert_eq!(
            Packet::Kick {
                reason: 0,
                message: "x".repeat(300)
            }
            .encode(),
            Err(EncodeError::StringTooLong)
        );
    }

    #[test]
    fn validation_helpers() {
        assert!(is_valid_name("Lucia"));
        assert!(!is_valid_name(""));
        assert!(!is_valid_name("   "));
        assert!(!is_valid_name("a\nb"));
        assert!(!is_valid_name(&"x".repeat(33)));
        assert!(st(1.0).is_valid());
        assert!(!st(f32::NAN).is_valid());
        assert!(!st(200_000.0).is_valid());
        assert!(seq_newer(2, 1));
        assert!(!seq_newer(1, 1));
        assert!(!seq_newer(1, 2));
        assert!(seq_newer(0, u32::MAX));
        assert_eq!(Platform::from_name("PS5"), Some(Platform::Ps5));
        assert_eq!(Platform::Pc.mask_bit(), 0b1000);
    }
}
