use super::*;

fn st(x: f32) -> PlayerState {
    PlayerState {
        pos: [x, 2.0, 3.0],
        heading: 1.5,
        vel: [0.1, 0.2, 0.3],
        flags: 3,
        vehicle_model: 0x1A57_DBC3_7E9F_7092,
        vehicle_owner: 7,
        seat: -1,
        pitch: 0.25,
        roll: -0.5,
        weapon: 0xA2719263,
        health: 80,
        armour: UNKNOWN_U8,
        aim_pitch: -0.125,
        vehicle_flags: VEH_ENGINE_ON | VEH_LIGHTS,
        vehicle_body: 55,
        vehicle_engine: 100,
    }
}

fn all_messages() -> Vec<Message> {
    vec![
        Message::PlayerLeft {
            player_id: 4,
            reason: LeaveReason::Timeout as u8,
        },
        Message::Chat {
            from: 2,
            author: "Lucia".into(),
            text: "Hallo zusammen".into(),
        },
        Message::Event {
            name: "myres:hello".into(),
            args: value::encode_args(&[value::Value::Int(1)]).unwrap(),
        },
        Message::ServerInfo {
            description: "Roleplay".into(),
            logo_size: 1234,
            logo_sha256: [7; 32],
        },
        Message::FileEntry {
            file_id: 3,
            size: 99,
            sha256: [9; 32],
            kind: FILE_KIND_CLIENT_SCRIPT,
            resource: "cars".into(),
            path: "data/list.txt".into(),
        },
        Message::FilesEnd {
            count: 1,
            total_size: 99,
        },
        Message::FilesReady { ok: 1, failed: 0 },
        Message::Notice {
            text: "Willkommen".into(),
        },
        Message::AuthChallenge {
            flags: 1,
            salt: [3; AUTH_SALT_LEN],
            nonce: [4; 32],
        },
        Message::Auth {
            mode: AUTH_REGISTER,
            account: "benni_99".into(),
            proof: [5; 32],
        },
        Message::AuthResult {
            status: auth_status::OK,
            account_id: 7,
            account: "benni_99".into(),
            message: "Welcome".into(),
        },
        Message::AuthTicket {
            ticket: vec![1, 2, 3],
            proof: [6; 32],
        },
        Message::CharacterAsk {
            status: character_status::TAKEN,
            text: "taken".into(),
        },
        Message::Character {
            first: "Lucia".into(),
            last: "Caminos".into(),
        },
    ]
}

fn all_packets() -> Vec<Packet> {
    let mut v = vec![
        Packet::Hello {
            platform: Platform::Ps5,
            game_version: 7,
            client_nonce: 42,
            name: "Lucia".into(),
            key_share: [0x5A; 32],
            padding: 1000,
        },
        Packet::Welcome {
            client_nonce: 42,
            player_id: 3,
            session_token: 0xDEADBEEF,
            tick_rate: 30,
            max_players: 32,
            server_name: "Test".into(),
            key_share: [1; 32],
            server_key: [2; 32],
            confirm: [3; 16],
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
                model: 0xFBF1_DAE4_1545_B75D,
                name: "Jason".into(),
            }],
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
            logo_size: 5000,
            logo_sha256: [0xAB; 32],
            resource_files: 2,
            download_size: 12345,
            flags: SERVER_FLAG_MODDED,
            server_key: [0xC4; 32],
        },
        Packet::Fetch {
            session_token: 0,
            file_id: LOGO_FILE_ID,
            offset: 1024,
            count: 1,
            padding: UNAUTH_FETCH_MIN_LEN - 17,
        },
        Packet::Fetch {
            session_token: 5,
            file_id: 2,
            offset: 0,
            count: 16,
            padding: 0,
        },
        Packet::Chunk {
            file_id: 2,
            offset: 2048,
            total: 5000,
            data: vec![1, 2, 3],
        },
        Packet::Ack {
            session_token: 5,
            next: 65535,
            mask: 0x8000_0001,
        },
        Packet::Account {
            request_id: 9,
            request: AccountRequest::Login {
                op: ACCOUNT_REGISTER,
                account: "Benni".into(),
                key: [1; 32],
                holder: [2; 32],
            },
        },
        Packet::Account {
            request_id: 10,
            request: AccountRequest::List { start: 3 },
        },
        Packet::AccountReply {
            request_id: 9,
            reply: AccountReply::Login {
                op: ACCOUNT_LOGIN,
                status: auth_status::OK,
                account_id: 4,
                account: "Benni".into(),
                message: "hi".into(),
                ticket: vec![7; 140],
            },
        },
        Packet::AccountReply {
            request_id: 10,
            reply: AccountReply::List {
                total: 5,
                entries: vec![
                    ListedServer {
                        name: "A".into(),
                        host: "a.example".into(),
                        port: 27450,
                        flags: SERVER_FLAG_MODDED,
                    };
                    MAX_LIST_ENTRIES
                ],
            },
        },
    ];
    for (i, m) in all_messages().into_iter().enumerate() {
        v.push(Packet::Rel {
            session_token: 5,
            seq: i as u16 * 1000,
            message: m,
        });
    }
    v
}

#[test]
fn roundtrip_all() {
    for p in all_packets() {
        let bytes = p.encode().unwrap();
        assert_eq!(Packet::decode(&bytes).unwrap(), p, "{p:?}");
    }
    for m in all_messages() {
        assert_eq!(Message::decode(&m.encode().unwrap()).unwrap(), m);
    }
}

#[test]
fn truncated_packets_fail_cleanly() {
    for p in all_packets() {
        if matches!(p, Packet::Fetch { .. }) {
            continue; // the padding has no length: a shorter FETCH has less padding
        }
        let bytes = p.encode().unwrap();
        let end = match &p {
            Packet::Hello { padding, .. } => bytes.len() - padding, // same for HELLO
            _ => bytes.len(),
        };
        for len in 0..end {
            assert!(Packet::decode(&bytes[..len]).is_err(), "{p:?} len {len}");
        }
    }
    let fetch = all_packets()
        .into_iter()
        .find(|p| matches!(p, Packet::Fetch { .. }))
        .unwrap()
        .encode()
        .unwrap();
    for len in 0..17 {
        assert!(Packet::decode(&fetch[..len]).is_err());
    }
}

#[test]
fn rejects_trailing_bad_magic_and_version() {
    let mut b = Packet::Query { nonce: 1 }.encode().unwrap();
    b.push(0);
    assert_eq!(Packet::decode(&b), Err(DecodeError::TrailingBytes));
    assert_eq!(
        Packet::decode(b"XX\x04\x40\0\0\0\0"),
        Err(DecodeError::BadMagic)
    );
    assert_eq!(
        Packet::decode(b"NG\x09\x40\0\0\0\0"),
        Err(DecodeError::VersionMismatch(9))
    );
    assert_eq!(
        Packet::decode(b"NG\x06\x99"),
        Err(DecodeError::UnknownType(0x99))
    );
    // a NUL inside a string is refused (the C side could not represent it)
    let mut chat = Packet::Rel {
        session_token: 1,
        seq: 0,
        message: Message::Notice { text: "ab".into() },
    }
    .encode()
    .unwrap();
    let n = chat.len();
    chat[n - 1] = 0;
    assert_eq!(Packet::decode(&chat), Err(DecodeError::BadString));
}

#[test]
fn wire_layout_is_stable() {
    // Fixed bytes shared with the C test (client/core/tests) – changes here are protocol changes.
    let b = Packet::Hello {
        platform: Platform::Ps5,
        game_version: 0x01020304,
        client_nonce: 0xAABBCCDD,
        name: "ab".into(),
        key_share: [0x5A; 32],
        padding: 3,
    }
    .encode()
    .unwrap();
    assert_eq!(
        b[..16],
        [
            b'N',
            b'G',
            PROTOCOL_VERSION,
            0x01,
            1,
            4,
            3,
            2,
            1,
            0xDD,
            0xCC,
            0xBB,
            0xAA,
            2,
            b'a',
            b'b'
        ]
    );
    assert_eq!(b[16..48], [0x5A; 32]);
    assert_eq!(b[48..], [0, 0, 0]);
    let mut bad = b.clone();
    bad[49] = 1; // padding must be zeros
    assert_eq!(Packet::decode(&bad), Err(DecodeError::TrailingBytes));
    let s = Packet::State {
        session_token: 1,
        seq: 2,
        state: st(1.0),
    }
    .encode()
    .unwrap();
    assert_eq!(s.len(), HEADER_LEN + 8 + PlayerState::WIRE_LEN);
    // Vehicle block (same bytes in the C test): model, owner, seat, pitch, roll.
    assert_eq!(
        s[s.len() - 32..s.len() - 13],
        [
            0x92, 0x70, 0x9F, 0x7E, 0xC3, 0xDB, 0x57, 0x1A, 7, 0, 0xFF, 0x00, 0x00, 0x80, 0x3E,
            0x00, 0x00, 0x00, 0xBF
        ]
    );
    // Protocol 5 tail (same bytes in the C test): weapon, health, armour,
    // aim pitch, vehicle flags, body, engine.
    assert_eq!(
        s[s.len() - 13..],
        [0x63, 0x92, 0x71, 0xA2, 80, 255, 0x00, 0x00, 0x00, 0xBE, 0x03, 55, 100]
    );
    // A reliable chat message (same bytes in the C test).
    let r = Packet::Rel {
        session_token: 0x01020304,
        seq: 0x0506,
        message: Message::Chat {
            from: 0,
            author: String::new(),
            text: "hi".into(),
        },
    }
    .encode()
    .unwrap();
    assert_eq!(
        r,
        [
            b'N',
            b'G',
            PROTOCOL_VERSION,
            0x50,
            4,
            3,
            2,
            1,
            6,
            5,
            0x02,
            0,
            0,
            0,
            2,
            b'h',
            b'i'
        ]
    );
    let a = Packet::Ack {
        session_token: 1,
        next: 2,
        mask: 3,
    }
    .encode()
    .unwrap();
    assert_eq!(
        a,
        [
            b'N',
            b'G',
            PROTOCOL_VERSION,
            0x51,
            1,
            0,
            0,
            0,
            2,
            0,
            3,
            0,
            0,
            0
        ]
    );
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
            model: 0,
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
    // a full chunk, a full event and an unauthenticated fetch fit in one packet
    assert!(Packet::Chunk {
        file_id: 1,
        offset: 0,
        total: 1,
        data: vec![0; CHUNK_SIZE]
    }
    .encode()
    .is_ok());
    assert!(Packet::Chunk {
        file_id: 1,
        offset: 0,
        total: 1,
        data: vec![0; CHUNK_SIZE + 1]
    }
    .encode()
    .is_err());
    assert!(Packet::Rel {
        session_token: 1,
        seq: 1,
        message: Message::Event {
            name: "x".repeat(255),
            args: vec![0; MAX_EVENT_ARGS]
        }
    }
    .encode()
    .is_ok());
    let f = Packet::Fetch {
        session_token: 0,
        file_id: 0,
        offset: 0,
        count: 1,
        padding: UNAUTH_FETCH_MIN_LEN,
    }
    .encode()
    .unwrap();
    assert!(f.len() >= UNAUTH_FETCH_MIN_LEN && f.len() <= MAX_PACKET);
    // the answer to a padded fetch is not bigger than the fetch
    let c = Packet::Chunk {
        file_id: 0,
        offset: 0,
        total: 1,
        data: vec![0; CHUNK_SIZE],
    }
    .encode()
    .unwrap();
    assert!(c.len() <= UNAUTH_FETCH_MIN_LEN);
}

#[test]
fn validation_helpers() {
    assert!(is_valid_name("Lucia"));
    assert!(!is_valid_name(""));
    assert!(!is_valid_name("   "));
    assert!(!is_valid_name("a\nb"));
    assert!(!is_valid_name(&"x".repeat(33)));
    assert!(is_valid_chat("hallo"));
    assert!(is_valid_account_name("Benni_99"));
    assert!(!is_valid_account_name("ab"));
    assert!(!is_valid_account_name("Ben ni"));
    assert!(!is_valid_account_name(&"x".repeat(25)));
    assert!(!is_valid_chat(" "));
    assert!(!is_valid_chat("a\u{7}"));
    assert_eq!(truncate_utf8("aäb", 2), "a");
    assert_eq!(truncate_utf8("abc", 5), "abc");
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

#[test]
fn account_layout_and_character_names() {
    // fixed bytes, the same in client/core/tests/test_core.c
    let p = Packet::Account {
        request_id: 0x0403_0201,
        request: AccountRequest::List { start: 0x0102 },
    };
    assert_eq!(
        p.encode().unwrap(),
        [
            b'N',
            b'G',
            PROTOCOL_VERSION,
            0x70,
            1,
            2,
            3,
            4,
            ACCOUNT_LIST,
            2,
            1
        ]
    );
    let biggest = Packet::AccountReply {
        request_id: 1,
        reply: AccountReply::List {
            total: 1,
            entries: vec![
                ListedServer {
                    name: "n".repeat(64),
                    host: "h".repeat(253),
                    port: 1,
                    flags: 0,
                };
                MAX_LIST_ENTRIES
            ],
        },
    };
    assert!(biggest.encode().is_ok(), "a full page fits in one packet");
    for ok in ["Lucia", "Jean-Luc", "O'Neil", "Mary Ann", "Müller", "Jo"] {
        assert!(is_valid_character_part(ok), "{ok}");
    }
    for bad in [
        "",
        "J",
        "Lucia1",
        "-Lu",
        "Lu-",
        "Mary  Ann",
        "a--b",
        "Abcdefghijklmnopq",
        "Lu_cia",
        "Lu\tcia",
    ] {
        assert!(!is_valid_character_part(bad), "{bad}");
    }
}
