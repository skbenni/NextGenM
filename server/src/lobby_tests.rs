#![allow(clippy::field_reassign_with_default)]
use super::*;
use std::fs;
use std::path::PathBuf;

/// A lobby without accounts (most tests); `lobby_accounts` with.
fn lobby(mut cfg: Config) -> (Lobby, Instant) {
    cfg.accounts = Accounts::Off;
    lobby_accounts(cfg)
}

fn lobby_accounts(cfg: Config) -> (Lobby, Instant) {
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
        key_share: [9; KEY_LEN],
        padding: 0,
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

/// Reliable messages for `who` in `out`.
fn msgs(out: &Outgoing, who: SocketAddr) -> Vec<Message> {
    out.iter()
        .filter(|(to, _)| *to == who)
        .filter_map(|(_, p)| match p {
            Packet::Rel { message, .. } => Some(message.clone()),
            _ => None,
        })
        .collect()
}

fn rel(token: u32, seq: u16, message: Message) -> Vec<u8> {
    Packet::Rel {
        session_token: token,
        seq,
        message,
    }
    .encode()
    .unwrap()
}

fn chat(token: u32, seq: u16, text: &str) -> Vec<u8> {
    rel(
        token,
        seq,
        Message::Chat {
            from: 0,
            author: String::new(),
            text: text.into(),
        },
    )
}

struct Dir(PathBuf);
impl Drop for Dir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}
fn tmp(tag: &str) -> Dir {
    let d = std::env::temp_dir().join(format!("ngm-lobby-{tag}-{}", std::process::id()));
    let _ = fs::remove_dir_all(&d);
    fs::create_dir_all(&d).unwrap();
    Dir(d)
}

#[test]
fn rejoin_from_new_port_replaces_old_session() {
    let (mut l, now) = lobby(Config::default());
    let old: SocketAddr = "10.0.0.5:4000".parse().unwrap();
    let new: SocketAddr = "10.0.0.5:4001".parse().unwrap();
    let other: SocketAddr = "10.0.0.6:4000".parse().unwrap();
    join(&mut l, old, "Benni", now);
    join(&mut l, other, "Benni", now); // another machine keeps its session
    let out = l.handle_datagram(new, &hello("Benni", 8), now);
    assert!(out
        .iter()
        .any(|(to, p)| *to == new && matches!(p, Packet::Welcome { .. })));
    assert_eq!(l.players.len(), 2);
    assert!(!l.players.contains_key(&old));
    assert!(l.players.contains_key(&new) && l.players.contains_key(&other));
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

fn snap_for(out: &Outgoing, who: SocketAddr) -> Vec<SnapshotEntry> {
    out.iter()
        .filter(|(to, _)| *to == who)
        .flat_map(|(_, p)| match p {
            Packet::Snapshot { entries, .. } => entries.clone(),
            _ => vec![],
        })
        .collect()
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
    let sa = snap_for(&out, a);
    assert_eq!(sa.len(), 1);
    assert_eq!((sa[0].player_id, sa[0].state.pos[0]), (idb, 20.0));
    let sb = snap_for(&out, b);
    assert_eq!((sb[0].player_id, sb[0].state.pos[0]), (ida, 10.0));
}

fn state_at(token: u32, seq: u32, s: PlayerState) -> Vec<u8> {
    Packet::State {
        session_token: token,
        seq,
        state: s,
    }
    .encode()
    .unwrap()
}

#[test]
fn view_distance_filters_and_slows_far_players() {
    let (mut l, now) = lobby(Config::default()); // stream 1500 m, near 300 m, far every 4th tick
    let (a, b) = (addr(1), addr(2));
    let (_, ta) = join(&mut l, a, "Lucia", now);
    let (_, tb) = join(&mut l, b, "Jason", now);
    l.handle_datagram(a, &state_pkt(ta, 1, 0.0), now);
    // far away: never sent, not even in the full round
    l.handle_datagram(b, &state_pkt(tb, 1, 2000.0), now);
    let mut t = now;
    for _ in 0..40 {
        t += Duration::from_millis(33);
        assert!(
            snap_for(&l.tick(t), a).is_empty(),
            "hidden beyond stream_distance"
        );
    }
    // in between: about every 4th tick while moving
    let mut sent = 0;
    for i in 0..20u32 {
        l.handle_datagram(b, &state_pkt(tb, 2 + i, 500.0 + i as f32), t);
        t += Duration::from_millis(33);
        sent += snap_for(&l.tick(t), a).len();
    }
    assert!((4..=7).contains(&sent), "far updates: {sent} of 20");
    // close: every tick
    let mut sent = 0;
    for i in 0..20u32 {
        l.handle_datagram(b, &state_pkt(tb, 30 + i, 100.0 + i as f32), t);
        t += Duration::from_millis(33);
        sent += snap_for(&l.tick(t), a).len();
    }
    assert_eq!(sent, 20);
    // 0 = off: everyone everywhere
    let mut cfg = Config::default();
    cfg.stream_distance = 0.0;
    let (mut l, now) = lobby(cfg);
    let (_, ta) = join(&mut l, a, "Lucia", now);
    let (_, tb) = join(&mut l, b, "Jason", now);
    l.handle_datagram(a, &state_pkt(ta, 1, 0.0), now);
    l.handle_datagram(b, &state_pkt(tb, 1, 90_000.0), now);
    assert_eq!(snap_for(&l.tick(now), a).len(), 1);
}

#[test]
fn new_sync_values_reach_others_and_scripts() {
    let d = tmp("sync");
    let res = d.0.join("resources").join("watch");
    fs::create_dir_all(&res).unwrap();
    fs::write(res.join("fxmanifest.lua"), "server_script 's.lua'").unwrap();
    fs::write(
        res.join("s.lua"),
        r#"
        local function say(t) SendChatMessage(-1, 'watch', t) end
        AddEventHandler('ngm:playerEnteredVehicle', function(model, seat, owner)
            local v = GetPlayerVehicleState(source)
            say(('in %s seat %d lights %s body %s'):format(model, seat, tostring(v.lights), tostring(v.bodyHealth)))
        end)
        AddEventHandler('ngm:playerLeftVehicle', function() say('out') end)
        AddEventHandler('ngm:playerDied', function()
            say(('died aiming %s weapon %s armour %s'):format(tostring(IsPlayerAiming(source)),
                tostring(GetPlayerWeapon(source)), tostring(GetPlayerArmour(source))))
        end)
        RegisterCommand('hp', function(src) say('hp ' .. tostring(GetPlayerHealth(src))) end)
        "#,
    )
    .unwrap();
    let mut cfg = Config::default();
    cfg.mode = ServerMode::Modded;
    cfg.base_dir = d.0.clone();
    cfg.data_dir = "data".into();
    let (mut l, now) = lobby(cfg);
    let (a, b) = (addr(1), addr(2));
    let (ida, ta) = join(&mut l, a, "Lucia", now);
    join(&mut l, b, "Jason", now);
    let says = |out: &Outgoing| -> Vec<String> {
        msgs(out, b)
            .into_iter()
            .filter_map(|m| match m {
                Message::Chat { author, text, .. } if author == "watch" => Some(text),
                _ => None,
            })
            .collect()
    };
    // unknown health is nil for scripts
    l.handle_datagram(a, &state_pkt(ta, 1, 1.0), now);
    let out = l.handle_datagram(a, &chat(ta, 0, "/hp"), now);
    let mut all = says(&out);
    all.extend(says(&l.tick(now)));
    assert!(all.contains(&"hp nil".to_string()), "{all:?}");

    let mut s = PlayerState {
        pos: [1.0, 0.0, 0.0],
        health: 80,
        armour: 20,
        weapon: 0xA2719263,
        flags: FLAG_IN_VEHICLE | FLAG_AIMING,
        vehicle_model: 0x1234,
        seat: -1,
        vehicle_flags: VEH_LIGHTS | VEH_ENGINE_ON,
        vehicle_body: 70,
        ..PlayerState::default()
    };
    let mut all = says(&l.handle_datagram(a, &state_at(ta, 2, s), now));
    let out = l.tick(now);
    // the other player gets every new value
    let e = snap_for(&out, b);
    assert_eq!(e[0].player_id, ida);
    assert_eq!(
        (
            e[0].state.health,
            e[0].state.armour,
            e[0].state.weapon,
            e[0].state.vehicle_body
        ),
        (80, 20, 0xA2719263, 70)
    );
    all.extend(says(&out));
    s.flags = FLAG_AIMING; // out of the car
    all.extend(says(&l.handle_datagram(a, &state_at(ta, 3, s), now)));
    s.health = 0; // and dead
    all.extend(says(&l.handle_datagram(a, &state_at(ta, 4, s), now)));
    // still dead: no second event
    all.extend(says(&l.handle_datagram(a, &state_at(ta, 5, s), now)));
    assert_eq!(
        all,
        vec![
            "in 0x0000000000001234 seat -1 lights true body 70".to_string(),
            "out".into(),
            "died aiming true weapon 0xA2719263 armour 20".into(),
        ]
    );
    // invalid values are refused
    s.health = 150;
    l.handle_datagram(a, &state_at(ta, 6, s), now);
    assert_eq!(
        snap_for(&l.tick(now + Duration::from_secs(2)), b)[0]
            .state
            .health,
        0
    );
}

#[test]
fn snapshots_send_only_changes_between_full_rounds() {
    let (mut l, now) = lobby(Config::default());
    let (a, b) = (addr(1), addr(2));
    let (_, ta) = join(&mut l, a, "Lucia", now);
    join(&mut l, b, "Jason", now);
    l.handle_datagram(a, &state_pkt(ta, 1, 10.0), now);
    assert_eq!(snap_for(&l.tick(now), b).len(), 1);
    let t1 = now + Duration::from_millis(33);
    assert_eq!(snap_for(&l.tick(t1), b).len(), 0, "unchanged: nothing sent");
    l.handle_datagram(a, &state_pkt(ta, 2, 11.0), t1);
    let t2 = t1 + Duration::from_millis(33);
    assert_eq!(snap_for(&l.tick(t2), b).len(), 1, "changed: sent");
    let t3 = now + FULL_SNAPSHOT_INTERVAL + Duration::from_millis(1);
    assert_eq!(snap_for(&l.tick(t3), b).len(), 1, "full round: sent again");
}

#[test]
fn join_broadcasts_roster_and_sends_info_and_manifest() {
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
    let m = msgs(&out, addr(2));
    assert!(matches!(m[0], Message::ServerInfo { .. }));
    assert_eq!(
        m[1],
        Message::FilesEnd {
            count: 0,
            total_size: 0
        }
    );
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
    let h = |platform, game_version, name: &str| {
        Packet::Hello {
            platform,
            game_version,
            client_nonce: 1,
            name: name.into(),
            key_share: [9; KEY_LEN],
            padding: 0,
        }
        .encode()
        .unwrap()
    };
    assert_eq!(
        reason(l.handle_datagram(addr(1), &h(Platform::Ps5, 4, "A"), now)),
        RejectReason::GameVersionMismatch as u8
    );
    assert_eq!(
        reason(l.handle_datagram(addr(2), &h(Platform::Pc, 5, "A"), now)),
        RejectReason::PlatformNotAllowed as u8
    );
    assert_eq!(
        reason(l.handle_datagram(addr(3), &h(Platform::Ps5, 5, " "), now)),
        RejectReason::InvalidName as u8
    );
    let ok = h(Platform::Ps5, 5, "A");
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
fn timeout_and_bye_notify_others_reliably() {
    let (mut l, now) = lobby(Config::default());
    let (ida, _) = join(&mut l, addr(1), "A", now);
    let (idb, tb) = join(&mut l, addr(2), "B", now);

    let out = l.handle_datagram(
        addr(2),
        &Packet::Bye { session_token: tb }.encode().unwrap(),
        now,
    );
    assert!(msgs(&out, addr(1)).contains(&Message::PlayerLeft {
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
fn reliable_messages_are_repeated_until_acked() {
    let (mut l, now) = lobby(Config::default());
    let (_, ta) = join(&mut l, addr(1), "A", now);
    // ServerInfo (seq 0) and FilesEnd (seq 1) went out with the join
    let t = now + Duration::from_secs(1);
    let again = msgs(&l.tick(t), addr(1));
    assert_eq!(again.len(), 2, "not acknowledged: sent again");
    let ack = Packet::Ack {
        session_token: ta,
        next: 2,
        mask: 0,
    }
    .encode()
    .unwrap();
    l.handle_datagram(addr(1), &ack, t);
    assert!(msgs(&l.tick(t + Duration::from_secs(5)), addr(1)).is_empty());
}

#[test]
fn chat_reaches_everyone_with_ack_and_rate_limit() {
    let mut cfg = Config::default();
    cfg.chat_per_10s = 2;
    let (mut l, now) = lobby(cfg);
    let (ida, ta) = join(&mut l, addr(1), "Lucia", now);
    join(&mut l, addr(2), "Jason", now);
    let out = l.handle_datagram(addr(1), &chat(ta, 0, " Hallo! "), now);
    assert!(out.iter().any(|(to, p)| *to == addr(1)
        && *p
            == Packet::Ack {
                session_token: ta,
                next: 1,
                mask: 0
            }));
    let expected = Message::Chat {
        from: ida,
        author: "Lucia".into(),
        text: "Hallo!".into(),
    };
    assert!(msgs(&out, addr(2)).contains(&expected));
    assert!(msgs(&out, addr(1)).contains(&expected));
    // a repeat of the same message is not delivered twice
    let out = l.handle_datagram(addr(1), &chat(ta, 0, " Hallo! "), now);
    assert!(!msgs(&out, addr(2)).contains(&expected));
    l.handle_datagram(addr(1), &chat(ta, 1, "zwei"), now);
    let out = l.handle_datagram(addr(1), &chat(ta, 2, "drei"), now);
    assert!(msgs(&out, addr(1))
        .iter()
        .any(|m| matches!(m, Message::Notice { text } if text.contains("too fast"))));
    // commands on a standard server
    let out = l.handle_datagram(addr(1), &chat(ta, 3, "/car"), now + Duration::from_secs(11));
    assert!(msgs(&out, addr(1))
        .iter()
        .any(|m| matches!(m, Message::Notice { text } if text == "Unknown command /car")));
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
            logo_size: 0,
            flags: 0,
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
fn rate_counters_of_old_senders_are_forgotten() {
    let (mut l, now) = lobby(Config::default());
    let q = Packet::Query { nonce: 1 }.encode().unwrap();
    for port in 1..200 {
        let a = SocketAddr::from(([10, 1, (port / 250) as u8, (port % 250) as u8], port));
        l.handle_datagram(a, &q, now);
    }
    assert!(l.rate.len() > 100);
    l.tick(now + Duration::from_secs(2));
    assert!(l.rate.is_empty());
}

#[test]
fn snapshots_are_chunked() {
    let mut cfg = Config::default();
    cfg.max_players = 100;
    let (mut l, now) = lobby(cfg);
    let mut addrs = vec![];
    for i in 0..40u16 {
        let a = SocketAddr::from(([10, 1, (i / 200) as u8, (i % 200) as u8], 1000 + i));
        let (_, t) = join(&mut l, a, &format!("P{i}"), now);
        l.handle_datagram(a, &state_pkt(t, 1, i as f32), now);
        addrs.push(a);
    }
    let out = l.tick(now);
    assert_eq!(snap_for(&out, addrs[0]).len(), 39);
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

fn png(len: usize) -> Vec<u8> {
    let mut v = b"\x89PNG\r\n\x1a\n".to_vec();
    v.extend((0..len).map(|i| (i % 251) as u8));
    v
}

fn fetch(token: u32, file_id: u32, offset: u32, count: u8, padding: usize) -> Vec<u8> {
    Packet::Fetch {
        session_token: token,
        file_id,
        offset,
        count,
        padding,
    }
    .encode()
    .unwrap()
}

fn chunks(out: &Outgoing) -> Vec<(u32, u32, u32, usize)> {
    out.iter()
        .filter_map(|(_, p)| match p {
            Packet::Chunk {
                file_id,
                offset,
                total,
                data,
            } => Some((*file_id, *offset, *total, data.len())),
            _ => None,
        })
        .collect()
}

#[test]
fn logo_in_server_list_without_amplification() {
    let d = tmp("logo");
    let logo = png(3000);
    fs::write(d.0.join("logo.png"), &logo).unwrap();
    let mut cfg = Config::default();
    cfg.base_dir = d.0.clone();
    cfg.logo = "logo.png".into();
    cfg.description = "Beschreibung".into();
    let (mut l, now) = lobby(cfg);
    let out = l.handle_datagram(addr(1), &Packet::Query { nonce: 1 }.encode().unwrap(), now);
    let Packet::Info {
        logo_size,
        logo_sha256,
        description,
        ..
    } = &out[0].1
    else {
        panic!()
    };
    assert_eq!(*logo_size as usize, logo.len());
    assert_eq!(*logo_sha256, sha256(&logo));
    assert_eq!(description, "Beschreibung");

    // unpadded, several chunks or other files: no answer
    assert!(l
        .handle_datagram(addr(1), &fetch(0, 0, 0, 1, 0), now)
        .is_empty());
    assert!(l
        .handle_datagram(addr(1), &fetch(0, 0, 0, 2, 1100), now)
        .is_empty());
    assert!(l
        .handle_datagram(addr(1), &fetch(0, 1, 0, 1, 1100), now)
        .is_empty());
    let req = fetch(0, 0, 2048, 1, UNAUTH_FETCH_MIN_LEN);
    let out = l.handle_datagram(addr(1), &req, now);
    assert_eq!(
        chunks(&out),
        [(0, 2048, logo.len() as u32, logo.len() - 2048)]
    );
    assert!(out[0].1.encode().unwrap().len() <= req.len());
    // past the end: nothing
    assert!(l
        .handle_datagram(addr(1), &fetch(0, 0, 4096, 1, 1100), now)
        .is_empty());
}

fn modded(dir: &Path) -> Config {
    let res = dir.join("resources").join("hello");
    fs::create_dir_all(res.join("data")).unwrap();
    fs::write(
        res.join("fxmanifest.lua"),
        "fx_version 'cerulean'\nserver_script 'server.lua'\nfiles { 'data/*' }\n",
    )
    .unwrap();
    fs::write(res.join("data").join("big.bin"), vec![7u8; 40_000]).unwrap();
    fs::write(
        res.join("server.lua"),
        r#"
        AddEventHandler('playerJoining', function(name)
            SendNotice(source, 'Welcome ' .. name)
            TriggerClientEvent('hello:spawned', source, 1, 'two')
        end)
        AddEventHandler('playerDropped', function(reason)
            SendChatMessage(-1, 'Server', GetPlayerName(source) .. ' left: ' .. reason)
        end)
        AddEventHandler('chatMessage', function(author, text)
            if text == 'secret' then CancelEvent() end
        end)
        RegisterCommand('kickme', function(src) DropPlayer(src, 'bye') end)
        RegisterCommand('model', function(src) SetPlayerModel(src, '0x1234') end)
        RegisterNetEvent('hello:ping', function(n) TriggerClientEvent('hello:pong', source, n + 1) end)
        "#,
    )
    .unwrap();
    let mut cfg = Config::default();
    cfg.mode = ServerMode::Modded;
    cfg.base_dir = dir.to_path_buf();
    cfg.download_rate_kb = 64; // ~2 KiB per tick at 30 Hz
    cfg
}

use std::path::Path;

#[test]
fn modded_server_scripts_and_downloads() {
    let d = tmp("modded");
    let (mut l, now) = lobby(modded(&d.0));
    assert_eq!(l.mode(), ServerMode::Modded);
    assert_eq!(l.files().len(), 1);
    let out = l.handle_datagram(addr(9), &Packet::Query { nonce: 1 }.encode().unwrap(), now);
    assert!(matches!(
        out[0].1,
        Packet::Info {
            resource_files: 1,
            download_size: 40_000,
            flags: SERVER_FLAG_MODDED,
            ..
        }
    ));

    let out = l.handle_datagram(addr(1), &hello("Lucia", 1), now);
    let Packet::Welcome {
        player_id: id,
        session_token: t,
        ..
    } = out[0].1
    else {
        panic!()
    };
    let m = msgs(&out, addr(1));
    let Message::FileEntry {
        file_id,
        size,
        sha256: sha,
        resource,
        path,
        ..
    } = &m[1]
    else {
        panic!("{m:?}")
    };
    assert_eq!(
        (resource.as_str(), path.as_str(), *size),
        ("hello", "data/big.bin", 40_000)
    );
    assert_eq!(*sha, sha256(&[7u8; 40_000]));
    assert_eq!(
        m[2],
        Message::FilesEnd {
            count: 1,
            total_size: 40_000
        }
    );

    // download: limited by the per-player budget (64 KiB/s at 30 Hz = ~2 KiB
    // per tick); requests over the limit wait in a queue, nothing is lost
    let out = l.handle_datagram(addr(1), &fetch(t, *file_id, 0, 16, 0), now);
    let mut got = chunks(&out).iter().map(|c| c.3).sum::<usize>();
    assert!(
        got > 0 && got <= 3 * 1024,
        "only one tick's budget at once: {got}"
    );
    l.handle_datagram(addr(1), &fetch(t, *file_id, 16 * 1024, 16, 0), now);
    l.handle_datagram(addr(1), &fetch(t, *file_id, 32 * 1024, 16, 0), now);
    let mut tnow = now;
    let mut ticks = 0;
    while got < 40_000 && ticks < 400 {
        tnow += Duration::from_millis(33);
        ticks += 1;
        got += chunks(&l.tick(tnow)).iter().map(|c| c.3).sum::<usize>();
    }
    assert_eq!(got, 40_000);
    assert!(ticks >= 15, "the speed limit holds: {ticks} ticks");

    // ready: playerJoining runs
    let out = l.handle_datagram(
        addr(1),
        &rel(t, 0, Message::FilesReady { ok: 1, failed: 0 }),
        tnow,
    );
    let m = msgs(&out, addr(1));
    assert!(
        m.contains(&Message::Notice {
            text: "Welcome Lucia".into()
        }),
        "{m:?}"
    );
    assert!(m.iter().any(|m| matches!(m, Message::Event { name, args }
        if name == "hello:spawned" && decode_args(args).unwrap() == [Value::Int(1), Value::Str("two".into())])));

    // client event to a registered net event, and an unregistered one
    let ev = |seq, name: &str| {
        rel(
            t,
            seq,
            Message::Event {
                name: name.into(),
                args: encode_args(&[Value::Int(41)]).unwrap(),
            },
        )
    };
    let out = l.handle_datagram(addr(1), &ev(1, "hello:ping"), tnow);
    assert!(msgs(&out, addr(1))
        .iter()
        .any(|m| matches!(m, Message::Event { name, args }
        if name == "hello:pong" && decode_args(args).unwrap() == [Value::Int(42)])));
    let out = l.handle_datagram(addr(1), &ev(2, "playerJoining"), tnow);
    assert!(msgs(&out, addr(1)).is_empty(), "not a net event");

    // a flood of events from one player: only the first per second are run
    let (_, tf) = join(&mut l, addr(9), "Flood", tnow);
    let pongs = (0..80u16)
        .map(|seq| {
            let pkt = rel(
                tf,
                seq,
                Message::Event {
                    name: "hello:ping".into(),
                    args: encode_args(&[Value::Int(1)]).unwrap(),
                },
            );
            msgs(&l.handle_datagram(addr(9), &pkt, tnow), addr(9))
                .iter()
                .filter(|m| matches!(m, Message::Event { name, .. } if name == "hello:pong"))
                .count()
        })
        .sum::<usize>();
    assert_eq!(pongs, EVENTS_PER_PLAYER_PER_SEC as usize);

    // chat: cancelled by a script
    let (_, tb) = join(&mut l, addr(2), "Jason", tnow);
    let out = l.handle_datagram(addr(1), &chat(t, 3, "secret"), tnow);
    assert!(msgs(&out, addr(2))
        .iter()
        .all(|m| !matches!(m, Message::Chat { .. })));
    let out = l.handle_datagram(addr(1), &chat(t, 4, "public"), tnow);
    assert!(msgs(&out, addr(2))
        .iter()
        .any(|m| matches!(m, Message::Chat { text, from, .. } if text == "public" && *from == id)));

    // command → model in the roster
    let out = l.handle_datagram(addr(1), &chat(t, 5, "/model"), tnow);
    assert!(out.iter().any(|(_, p)| matches!(p, Packet::Roster { entries } if entries.iter().any(|e| e.player_id == id && e.model == 0x1234))));

    // command → drop → playerDropped still knows the name
    let out = l.handle_datagram(addr(1), &chat(t, 6, "/kickme"), tnow);
    assert!(out
        .iter()
        .any(|(to, p)| *to == addr(1) && matches!(p, Packet::Kick { reason: 2, .. })));
    assert_eq!(l.player_count(), 2); // Jason and Flood
    assert!(msgs(&out, addr(2))
        .iter()
        .any(|m| matches!(m, Message::Chat { text, .. } if text == "Lucia left: Kicked")));
    let _ = tb;

    // console
    let (_, reply) = l.console("resources", tnow);
    assert!(reply.contains("hello"));
    let (out, reply) = l.console("restart hello", tnow);
    assert!(reply.ends_with("ok"), "{reply}");
    let m = msgs(&out, addr(2));
    assert!(
        m.iter()
            .any(|m| matches!(m, Message::FileEntry { file_id: f, .. } if *f != *file_id)),
        "new ids after a restart"
    );
    let (out, _) = l.console("say Hallo", tnow);
    assert!(msgs(&out, addr(2))
        .iter()
        .any(|m| matches!(m, Message::Chat { from: 0, text, .. } if text == "Hallo")));
    assert!(l.console("unknowncmd", tnow).1.contains("unknown"));
}

#[test]
fn standard_server_ignores_resources() {
    let d = tmp("standard");
    let mut cfg = modded(&d.0);
    cfg.mode = ServerMode::Standard;
    let (mut l, now) = lobby(cfg);
    assert!(l.files().is_empty());
    let out = l.handle_datagram(addr(1), &hello("A", 1), now);
    assert!(msgs(&out, addr(1)).contains(&Message::FilesEnd {
        count: 0,
        total_size: 0
    }));
    assert!(l.console("restart hello", now).1.contains("standard"));
}

fn reject_of(out: &Outgoing) -> Option<(u8, String)> {
    out.iter().find_map(|(_, p)| match p {
        Packet::Reject {
            reason, message, ..
        } => Some((*reason, message.clone())),
        _ => None,
    })
}

fn notices(out: &Outgoing, who: SocketAddr) -> Vec<String> {
    msgs(out, who)
        .into_iter()
        .filter_map(|m| match m {
            Message::Notice { text } => Some(text),
            _ => None,
        })
        .collect()
}

#[test]
fn bans_from_console_and_chat_persist() {
    let d = tmp("bans");
    let mut cfg = Config::default();
    cfg.base_dir = d.0.clone();
    cfg.data_dir = "data".into();
    cfg.admin_password = "secret-pass".into();
    let (mut l, now) = lobby(cfg.clone());
    let (id_a, ta) = join(&mut l, addr(1), "Admin", now);
    let (id_b, _) = join(&mut l, addr(2), "Griefer", now);
    let _ = id_a;

    // not an admin yet
    let out = l.handle_datagram(addr(1), &chat(ta, 0, &format!("/ban {id_b}")), now);
    assert_eq!(notices(&out, addr(1)), ["/ban is only for admins"]);
    let out = l.handle_datagram(addr(1), &chat(ta, 1, "/login wrong"), now);
    assert_eq!(notices(&out, addr(1)), ["Wrong password"]);
    let out = l.handle_datagram(addr(1), &chat(ta, 2, "/login secret-pass"), now);
    assert_eq!(notices(&out, addr(1)), ["You are an admin now"]);

    // ban for 2 hours: kicked, and refused when coming back (also from another address)
    let out = l.handle_datagram(
        addr(1),
        &chat(ta, 3, &format!("/ban {id_b} 2h spawn killing")),
        now,
    );
    assert!(notices(&out, addr(1))[0].starts_with("Banned Griefer for 2 h"));
    assert!(out
        .iter()
        .any(|(to, p)| *to == addr(2) && matches!(p, Packet::Kick { reason: 2, .. })));
    assert_eq!(l.player_count(), 1);
    let (reason, msg) = reject_of(&l.handle_datagram(addr(3), &hello("Griefer", 9), now)).unwrap();
    assert_eq!(reason, RejectReason::Banned as u8);
    assert!(
        msg.contains("for 2 h") && msg.contains("spawn killing"),
        "{msg}"
    );
    let (reason, _) = reject_of(&l.handle_datagram(addr(2), &hello("NewName", 9), now)).unwrap();
    assert_eq!(reason, RejectReason::Banned as u8, "same IP, other name");
    // the admin on another address stays
    assert!(l.players().any(|p| p.name == "Admin"));

    // survives a server restart
    let (mut l2, now2) = lobby(cfg.clone());
    assert!(reject_of(&l2.handle_datagram(addr(3), &hello("griefer", 9), now2)).is_some());
    let (_, reply) = l2.console("bans", now2);
    assert!(reply.starts_with("#1 Griefer"), "{reply}");
    let (_, reply) = l2.console("unban #1", now2);
    assert_eq!(reply, "Unbanned Griefer");
    assert!(matches!(
        l2.handle_datagram(addr(3), &hello("Griefer", 10), now2)[0].1,
        Packet::Welcome { .. }
    ));
    // ban by identifier: an online player with it is kicked at once
    let out = l2.console("ban name:griefer 1h again", now2).0;
    assert!(out
        .iter()
        .any(|(to, p)| *to == addr(3) && matches!(p, Packet::Kick { .. })));
    // offline ban by identifier
    let (_, reply) = l2.console("ban ip:10.0.0.9 perm", now2);
    assert_eq!(reply, "Banned ip:10.0.0.9 permanently");
    assert!(l2.console("ban nobody", now2).1.contains("No player"));
}

#[test]
fn kick_by_name() {
    let (mut l, now) = lobby(Config::default());
    join(&mut l, addr(1), "Jason", now);
    join(&mut l, addr(2), "Lucia", now);
    assert!(l.console("kick nobody", now).1.contains("No player"));
    let (out, reply) = l.console("kick name:jason test", now);
    assert_eq!(reply, "Kicked Jason");
    assert!(out
        .iter()
        .any(|(to, p)| *to == addr(1) && matches!(p, Packet::Kick { .. })));
    assert_eq!(l.console("kick Lucia", now).1, "Kicked Lucia");
}

#[test]
fn whitelist_and_admins_from_the_config() {
    let d = tmp("whitelist");
    let mut cfg = Config::default();
    cfg.base_dir = d.0.clone();
    cfg.data_dir = "data".into();
    cfg.whitelist = true;
    cfg.admins = vec!["name:Boss".into()];
    let (mut l, now) = lobby(cfg);
    let (reason, _) = reject_of(&l.handle_datagram(addr(1), &hello("Guest", 1), now)).unwrap();
    assert_eq!(reason, RejectReason::NotWhitelisted as u8);
    // an admin always gets in, and is an admin right away
    let (_, tb) = join(&mut l, addr(2), "Boss", now);
    assert!(l.players().any(|p| p.name == "Boss" && p.admin));
    let out = l.handle_datagram(addr(2), &chat(tb, 0, "/whitelist add name:Guest"), now);
    assert_eq!(notices(&out, addr(2)), ["Added name:guest"]);
    join(&mut l, addr(1), "Guest", now);
    assert!(l.console("whitelist list", now).1.contains("name:guest"));
    assert_eq!(
        l.console("whitelist remove name:guest", now).1,
        "Removed name:guest"
    );
    l.console("whitelist off", now);
    join(&mut l, addr(3), "Anyone", now);
    // console: admin for an online player
    let id = l.players().find(|p| p.name == "Anyone").unwrap().id;
    assert!(l
        .console(&format!("admin {id}"), now)
        .1
        .contains("is an admin"));
    assert!(l.players().any(|p| p.name == "Anyone" && p.admin));
}

#[test]
fn scripts_ban_and_run_commands() {
    let d = tmp("scriptban");
    let res = d.0.join("resources").join("mod");
    fs::create_dir_all(&res).unwrap();
    fs::write(res.join("fxmanifest.lua"), "server_script 's.lua'").unwrap();
    fs::write(
        res.join("s.lua"),
        r#"
        RegisterCommand('cheat', function(src) BanPlayer(src, 30, 'cheating') end)
        RegisterCommand('announce', function(_, args) ExecuteCommand('say ' .. table.concat(args, ' ')) end, true)
        RegisterCommand('loop', function() ExecuteCommand('loop') end)
        "#,
    )
    .unwrap();
    let mut cfg = Config::default();
    cfg.mode = ServerMode::Modded;
    cfg.base_dir = d.0.clone();
    cfg.data_dir = "data".into();
    cfg.admins = vec!["name:Mod".into()];
    let (mut l, now) = lobby(cfg);
    let (_, tm) = join(&mut l, addr(1), "Mod", now);
    let (_, tc) = join(&mut l, addr(2), "Cheater", now);
    // restricted command, allowed for the admin: runs a console command
    let out = l.handle_datagram(addr(1), &chat(tm, 0, "/announce Hallo alle"), now);
    assert!(msgs(&out, addr(2))
        .iter()
        .any(|m| matches!(m, Message::Chat { text, .. } if text == "Hallo alle")));
    // a command that runs itself stops
    l.handle_datagram(addr(1), &chat(tm, 1, "/loop"), now);
    // a script bans
    let out = l.handle_datagram(addr(2), &chat(tc, 0, "/cheat"), now);
    assert!(out
        .iter()
        .any(|(to, p)| *to == addr(2) && matches!(p, Packet::Kick { .. })));
    let (reason, msg) = reject_of(&l.handle_datagram(addr(2), &hello("Cheater", 5), now)).unwrap();
    assert_eq!(reason, RejectReason::Banned as u8);
    assert!(
        msg.contains("for 30 min") && msg.contains("cheating"),
        "{msg}"
    );
}

// ------------------------------------------------------------ accounts

use crate::accounts::{account_key, login_proof};
use ngm_protocol::auth_status as st;

/// Joins and returns (id, token, salt, nonce) from the AUTH_CHALLENGE.
fn join_auth(
    l: &mut Lobby,
    a: SocketAddr,
    name: &str,
    now: Instant,
) -> (u16, u32, [u8; 16], [u8; 32]) {
    let out = l.handle_datagram(a, &hello(name, 7), now);
    let (id, token) = match &out[0].1 {
        Packet::Welcome {
            player_id,
            session_token,
            ..
        } => (*player_id, *session_token),
        p => panic!("{p:?}"),
    };
    let m = msgs(&out, a);
    assert!(
        !m.iter().any(|m| matches!(m, Message::FilesEnd { .. })),
        "no files before logging in"
    );
    let (salt, nonce) = m
        .iter()
        .find_map(|m| match m {
            Message::AuthChallenge { salt, nonce, .. } => Some((*salt, *nonce)),
            _ => None,
        })
        .expect("auth challenge");
    (id, token, salt, nonce)
}

fn auth(token: u32, seq: u16, mode: u8, account: &str, proof: [u8; 32]) -> Vec<u8> {
    rel(
        token,
        seq,
        Message::Auth {
            mode,
            account: account.into(),
            proof,
        },
    )
}

fn result_of(out: &Outgoing, who: SocketAddr) -> (u8, u32, String) {
    msgs(out, who)
        .into_iter()
        .find_map(|m| match m {
            Message::AuthResult {
                status,
                account_id,
                message,
                ..
            } => Some((status, account_id, message)),
            _ => None,
        })
        .expect("auth result")
}

fn acc_cfg(d: &Path) -> Config {
    let mut cfg = Config::default();
    cfg.base_dir = d.to_path_buf();
    cfg.data_dir = "data".into();
    cfg.accounts = Accounts::Local;
    cfg
}

#[test]
fn accounts_register_login_and_world_access() {
    let d = tmp("accounts");
    let (mut l, now) = lobby_accounts(acc_cfg(&d.0));
    let (a, b) = (addr(1), addr(2));
    let (_, ta, salt, _) = join_auth(&mut l, a, "PS5-Player", now);
    let (_, tb, _, nb) = join_auth(&mut l, b, "Other", now);

    // not logged in: nobody sees anybody, states and chat are ignored
    l.handle_datagram(a, &state_pkt(ta, 1, 5.0), now);
    let out = l.tick(now);
    assert!(snap_for(&out, a).is_empty() && snap_for(&out, b).is_empty());
    assert!(!out.iter().any(|(_, p)| matches!(p, Packet::Roster { .. })));
    let out = l.handle_datagram(b, &chat(tb, 0, "hi"), now);
    assert!(msgs(&out, a).is_empty());

    // create an account: the player gets its name and id and enters the world
    let key = account_key("geheim-123", &salt, "Benni");
    let out = l.handle_datagram(
        a,
        &auth(ta, 0, ngm_protocol::AUTH_REGISTER, "Benni", key),
        now,
    );
    let (status, account_id, text) = result_of(&out, a);
    assert_eq!((status, account_id), (st::OK, 1));
    assert!(text.contains("created"));
    assert!(msgs(&out, a)
        .iter()
        .any(|m| matches!(m, Message::FilesEnd { .. })));
    assert!(out.iter().any(|(to, p)| *to == a
        && matches!(p, Packet::Roster { entries } if entries.iter().any(|e| e.name == "Benni"))));
    assert!(l
        .players()
        .any(|p| p.name == "Benni" && p.account_id == 1 && p.authed));

    // the other one: unknown account, wrong password, then right
    let kb = account_key("pw-lucia-1", &salt, "Lucia");
    let out = l.handle_datagram(
        b,
        &auth(
            tb,
            1,
            ngm_protocol::AUTH_LOGIN,
            "Lucia",
            login_proof(&kb, &nb, tb),
        ),
        now,
    );
    assert_eq!(result_of(&out, b).0, st::UNKNOWN_ACCOUNT);
    let out = l.handle_datagram(
        b,
        &auth(tb, 2, ngm_protocol::AUTH_REGISTER, "benni", kb),
        now,
    );
    assert_eq!(result_of(&out, b).0, st::NAME_TAKEN);
    let out = l.handle_datagram(
        b,
        &auth(tb, 3, ngm_protocol::AUTH_REGISTER, "Lucia", kb),
        now,
    );
    assert_eq!(result_of(&out, b).1, 2);
    // now they see each other
    l.handle_datagram(a, &state_pkt(ta, 2, 7.0), now);
    let t = now + Duration::from_millis(33);
    assert_eq!(snap_for(&l.tick(t), b).len(), 1);

    // after a restart: same accounts and ids; wrong password; login from a
    // second place ends the first session
    let (mut l2, now2) = lobby_accounts(acc_cfg(&d.0));
    let (_, t1, salt2, n1) = join_auth(&mut l2, addr(3), "x", now2);
    assert_eq!(salt2, salt, "the salt is kept");
    let wrong = login_proof(&account_key("falsch", &salt, "Benni"), &n1, t1);
    let out = l2.handle_datagram(
        addr(3),
        &auth(t1, 0, ngm_protocol::AUTH_LOGIN, "Benni", wrong),
        now2,
    );
    assert_eq!(result_of(&out, addr(3)).0, st::WRONG_PASSWORD);
    let good = login_proof(&key, &n1, t1);
    let out = l2.handle_datagram(
        addr(3),
        &auth(t1, 1, ngm_protocol::AUTH_LOGIN, "BENNI", good),
        now2,
    );
    assert_eq!(result_of(&out, addr(3)).1, 1);
    // a recorded proof does not work for another session
    let (_, t2, _, n2) = join_auth(&mut l2, addr(4), "y", now2);
    let out = l2.handle_datagram(
        addr(4),
        &auth(t2, 0, ngm_protocol::AUTH_LOGIN, "Benni", good),
        now2,
    );
    assert_eq!(result_of(&out, addr(4)).0, st::WRONG_PASSWORD);
    let out = l2.handle_datagram(
        addr(4),
        &auth(
            t2,
            1,
            ngm_protocol::AUTH_LOGIN,
            "Benni",
            login_proof(&key, &n2, t2),
        ),
        now2,
    );
    assert_eq!(result_of(&out, addr(4)).0, st::OK);
    assert!(
        out.iter()
            .any(|(to, p)| *to == addr(3) && matches!(p, Packet::Kick { .. })),
        "first session ends"
    );
}

#[test]
fn accounts_limits_bans_and_scripts() {
    let d = tmp("accounts2");
    let res = d.0.join("resources").join("save");
    fs::create_dir_all(&res).unwrap();
    fs::write(res.join("fxmanifest.lua"), "server_script 's.lua'").unwrap();
    fs::write(
        res.join("s.lua"),
        "RegisterCommand('whoami', function(src) SendNotice(src, 'account ' .. GetPlayerAccountId(src) .. ' ' .. GetPlayerIdentifiers(src)[3]) end)",
    )
    .unwrap();
    let mut cfg = acc_cfg(&d.0);
    cfg.mode = ServerMode::Modded;
    let (mut l, now) = lobby_accounts(cfg);

    // too many wrong tries: thrown out
    let (_, t, salt, n) = join_auth(&mut l, addr(1), "a", now);
    let key = account_key("richtig-1", &salt, "Gamer");
    l.handle_datagram(
        addr(1),
        &auth(t, 0, ngm_protocol::AUTH_REGISTER, "Gamer", key),
        now,
    );
    // modded: a character name first
    l.handle_datagram(addr(1), &character(t, 1, "Gamer", "One"), now);
    l.console("say x", now);
    let (_, t, _, n2) = join_auth(&mut l, addr(2), "b", now);
    let _ = n;
    let mut kicked = false;
    for i in 0..5 {
        let out = l.handle_datagram(
            addr(2),
            &auth(t, i, ngm_protocol::AUTH_LOGIN, "Gamer", [i as u8; 32]),
            now,
        );
        kicked |= out
            .iter()
            .any(|(to, p)| *to == addr(2) && matches!(p, Packet::Kick { .. }));
    }
    assert!(kicked);
    let _ = n2;

    // scripts see the account id; identifiers include it
    let out = l.handle_datagram(addr(1), &chat(t_of(&l, addr(1)), 2, "/whoami"), now);
    assert_eq!(notices(&out, addr(1)), ["account 1 account:1"]);

    // ban by account: refused after logging in
    assert!(l
        .console("ban account:1 1d test", now)
        .1
        .starts_with("Banned Gamer"));
    let (_, t3, _, n3) = join_auth(&mut l, addr(5), "c", now);
    let out = l.handle_datagram(
        addr(5),
        &auth(
            t3,
            0,
            ngm_protocol::AUTH_LOGIN,
            "Gamer",
            login_proof(&key, &n3, t3),
        ),
        now,
    );
    let (status, _, msg) = result_of(&out, addr(5));
    assert_eq!(status, st::BANNED);
    assert!(msg.contains("test"));
    assert!(out
        .iter()
        .any(|(to, p)| *to == addr(5) && matches!(p, Packet::Kick { .. })));

    // nobody stays without logging in
    join_auth(&mut l, addr(6), "idle", now);
    let later = now + Duration::from_secs(181);
    l.tick(later);
    assert!(!l.players().any(|p| p.addr == addr(6)));
}

fn t_of(l: &Lobby, a: SocketAddr) -> u32 {
    l.players().find(|p| p.addr == a).unwrap().token
}

fn character(token: u32, seq: u16, first: &str, last: &str) -> Vec<u8> {
    rel(
        token,
        seq,
        Message::Character {
            first: first.into(),
            last: last.into(),
        },
    )
}

fn char_asks(out: &Outgoing, who: SocketAddr) -> Vec<(u8, String)> {
    msgs(out, who)
        .into_iter()
        .filter_map(|m| match m {
            Message::CharacterAsk { status, text } => Some((status, text)),
            _ => None,
        })
        .collect()
}

/// A central server key and a ticket for `holder_secret`.
fn central_ticket(
    signer: &ngm_protocol::ticket::SigningKey,
    account_id: u32,
    name: &str,
    holder_secret: &[u8; 32],
    expires: u64,
) -> Vec<u8> {
    ngm_protocol::ticket::Ticket {
        account_id,
        account: name.into(),
        issued: admin::unix_now(),
        expires,
        holder: ngm_protocol::secure::public_key(holder_secret),
    }
    .sign(signer)
}

fn ticket_msg(
    token: u32,
    seq: u16,
    ticket: Vec<u8>,
    holder_secret: &[u8; 32],
    server_key: &[u8; 32],
    nonce: &[u8; 32],
) -> Vec<u8> {
    let shared = ngm_protocol::secure::dh(holder_secret, server_key).unwrap();
    rel(
        token,
        seq,
        Message::AuthTicket {
            ticket,
            proof: ngm_protocol::ticket::proof(&shared, nonce, token),
        },
    )
}

#[test]
fn central_tickets_and_character_names() {
    let d = tmp("central");
    let signer = ngm_protocol::ticket::SigningKey::from_bytes(&[5; 32]);
    let mut cfg = Config::default();
    cfg.base_dir = d.0.clone();
    cfg.data_dir = "data".into();
    cfg.mode = ServerMode::Modded;
    assert_eq!(cfg.accounts, Accounts::Central, "the default");
    cfg.central_key = signer
        .verifying_key()
        .to_bytes()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let (mut l, now) = lobby_accounts(cfg);
    let server_secret = [0x44; 32];
    l.set_server_secret(server_secret);
    let server_key = ngm_protocol::secure::public_key(&server_secret);
    let holder = [0x21; 32];
    let later = admin::unix_now() + 3600;

    // the challenge asks for a ticket
    let out = l.handle_datagram(addr(1), &hello("x", 1), now);
    assert!(msgs(&out, addr(1)).iter().any(|m| matches!(
        m,
        Message::AuthChallenge { flags, .. } if *flags == AUTH_FLAG_CENTRAL
    )));
    l.handle_datagram(
        addr(1),
        &Packet::Bye {
            session_token: t_of(&l, addr(1)),
        }
        .encode()
        .unwrap(),
        now,
    );

    // a ticket recorded for another server (proof with another key) fails,
    // and so do an expired ticket and a wrong signature
    let (_, t, _, n) = join_auth(&mut l, addr(2), "x", now);
    let good = central_ticket(&signer, 77, "Benni", &holder, later);
    let other_server = ngm_protocol::secure::public_key(&[0x45; 32]);
    let out = l.handle_datagram(
        addr(2),
        &ticket_msg(t, 0, good.clone(), &holder, &other_server, &n),
        now,
    );
    assert_eq!(result_of(&out, addr(2)).0, st::TICKET_INVALID);
    let expired = central_ticket(&signer, 77, "Benni", &holder, admin::unix_now() - 1);
    let out = l.handle_datagram(
        addr(2),
        &ticket_msg(t, 1, expired, &holder, &server_key, &n),
        now,
    );
    assert_eq!(result_of(&out, addr(2)).0, st::TICKET_INVALID);
    let forged = central_ticket(
        &ngm_protocol::ticket::SigningKey::from_bytes(&[6; 32]),
        77,
        "Benni",
        &holder,
        later,
    );
    let out = l.handle_datagram(
        addr(2),
        &ticket_msg(t, 2, forged, &holder, &server_key, &n),
        now,
    );
    assert_eq!(result_of(&out, addr(2)).0, st::TICKET_INVALID);
    // the right one: logged in, this server's id, asked for a character
    let out = l.handle_datagram(
        addr(2),
        &ticket_msg(t, 3, good.clone(), &holder, &server_key, &n),
        now,
    );
    let (status, local_id, _) = result_of(&out, addr(2));
    assert_eq!(status, st::OK);
    assert_eq!(char_asks(&out, addr(2))[0].0, character_status::CHOOSE);
    assert!(
        !msgs(&out, addr(2))
            .iter()
            .any(|m| matches!(m, Message::FilesEnd { .. })),
        "not in the world yet"
    );
    let out = l.handle_datagram(addr(2), &character(t, 4, "J4son", "Duval"), now);
    assert_eq!(char_asks(&out, addr(2))[0].0, character_status::INVALID);
    let out = l.handle_datagram(addr(2), &character(t, 5, "Jason", "Duval"), now);
    assert_eq!(
        char_asks(&out, addr(2)),
        [(character_status::OK, "Jason Duval".to_string())]
    );
    assert!(msgs(&out, addr(2))
        .iter()
        .any(|m| matches!(m, Message::FilesEnd { .. })));
    assert!(l
        .players()
        .any(|p| p.name == "Jason Duval" && p.account_id == local_id && p.authed));

    // another account cannot take the name; the same account keeps it next time
    let (_, t2, _, n2) = join_auth(&mut l, addr(3), "y", now);
    let lucia = central_ticket(&signer, 78, "Lucia", &holder, later);
    l.handle_datagram(
        addr(3),
        &ticket_msg(t2, 0, lucia, &holder, &server_key, &n2),
        now,
    );
    let out = l.handle_datagram(addr(3), &character(t2, 1, "jason", "duval"), now);
    assert_eq!(char_asks(&out, addr(3))[0].0, character_status::TAKEN);
    l.handle_datagram(
        addr(2),
        &Packet::Bye { session_token: t }.encode().unwrap(),
        now,
    );
    let (_, t4, _, n4) = join_auth(&mut l, addr(4), "z", now);
    let out = l.handle_datagram(
        addr(4),
        &ticket_msg(t4, 0, good, &holder, &server_key, &n4),
        now,
    );
    assert_eq!(
        result_of(&out, addr(4)).1,
        local_id,
        "same id on this server"
    );
    assert!(char_asks(&out, addr(4)).is_empty());
    assert!(l
        .players()
        .any(|p| p.addr == addr(4) && p.name == "Jason Duval" && p.authed));
}

#[test]
fn central_tickets_on_a_standard_server_need_no_character() {
    let d = tmp("central-std");
    let signer = ngm_protocol::ticket::SigningKey::from_bytes(&[5; 32]);
    let mut cfg = Config::default();
    cfg.base_dir = d.0.clone();
    cfg.data_dir = "data".into();
    cfg.central_key = signer
        .verifying_key()
        .to_bytes()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let (mut l, now) = lobby_accounts(cfg);
    l.set_server_secret([0x44; 32]);
    let server_key = ngm_protocol::secure::public_key(&[0x44; 32]);
    let (_, t, _, n) = join_auth(&mut l, addr(1), "x", now);
    let ticket = central_ticket(&signer, 9, "Lucia", &[1; 32], admin::unix_now() + 60);
    let out = l.handle_datagram(
        addr(1),
        &ticket_msg(t, 0, ticket, &[1; 32], &server_key, &n),
        now,
    );
    assert_eq!(result_of(&out, addr(1)).0, st::OK);
    assert!(char_asks(&out, addr(1)).is_empty());
    assert!(l.players().any(|p| p.name == "Lucia" && p.authed));
}
