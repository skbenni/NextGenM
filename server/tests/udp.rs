//! End-to-end test over real UDP sockets, encrypted like a real client.

use ngm_protocol::secure::{self, Keys, DIR_C2S, DIR_S2C};
use ngm_protocol::*;
use ngm_server::config::Config;
use std::time::Duration;
use tokio::net::UdpSocket;
use tokio::time::timeout;

/// One client connection: plain before WELCOME, sealed after.
struct Conn {
    sock: UdpSocket,
    secret: [u8; 32],
    keys: Option<Keys>,
    token: u32,
    counter: u64,
}

impl Conn {
    async fn new(addr: std::net::SocketAddr, seed: u8) -> Conn {
        let sock = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        sock.connect(addr).await.unwrap();
        Conn {
            sock,
            secret: [seed; 32],
            keys: None,
            token: 0,
            counter: 0,
        }
    }

    async fn send(&mut self, p: Packet) {
        let bytes = p.encode().unwrap();
        let bytes = match &self.keys {
            Some(k) => {
                self.counter += 1;
                secure::seal(&k.c2s, DIR_C2S, self.token, self.counter, &bytes)
            }
            None => bytes,
        };
        self.sock.send(&bytes).await.unwrap();
    }

    async fn hello(&mut self, name: &str, nonce: u32) {
        let mut p = Packet::Hello {
            platform: Platform::Ps5,
            game_version: 1,
            client_nonce: nonce,
            name: name.into(),
            key_share: secure::public_key(&self.secret),
            padding: 0,
        };
        let len = p.encode().unwrap().len();
        if let Packet::Hello { padding, .. } = &mut p {
            *padding = HELLO_MIN_LEN - len;
        }
        self.send(p).await;
    }

    async fn recv_until<F: FnMut(&Packet) -> bool>(&mut self, mut pred: F) -> Packet {
        let mut buf = [0u8; 2048];
        timeout(Duration::from_secs(5), async {
            loop {
                let n = self.sock.recv(&mut buf).await.unwrap();
                let plain = match &self.keys {
                    Some(k) => match secure::open(&k.s2c, DIR_S2C, &buf[..n]) {
                        Some((_, inner)) => inner,
                        None => continue, // only sealed packets count now
                    },
                    None => buf[..n].to_vec(),
                };
                if let Ok(p) = Packet::decode(&plain) {
                    if let Packet::Welcome {
                        session_token,
                        key_share,
                        server_key,
                        confirm,
                        ..
                    } = &p
                    {
                        let k = secure::client_keys(
                            &self.secret,
                            key_share,
                            server_key,
                            *session_token,
                        )
                        .unwrap();
                        assert_eq!(&k.confirm, confirm);
                        self.keys = Some(k);
                        self.token = *session_token;
                    }
                    if pred(&p) {
                        return p;
                    }
                }
            }
        })
        .await
        .expect("timeout waiting for packet")
    }
}

#[tokio::test]
async fn two_clients_see_each_other_over_udp() {
    let server = ngm_server::bind_udp("127.0.0.1:0".parse().unwrap()).unwrap();
    let addr = server.local_addr().unwrap();
    let (stop_tx, stop_rx) = tokio::sync::oneshot::channel::<()>();
    let dir = std::env::temp_dir().join(format!("ngm-udp-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let cfg = Config {
        accounts: ngm_server::config::Accounts::Off,
        data_dir: dir.to_string_lossy().into_owned(),
        ..Config::default()
    };
    let handle = tokio::spawn(ngm_server::run(cfg, server, async {
        let _ = stop_rx.await;
    }));

    // Server list query
    let mut q = Conn::new(addr, 1).await;
    q.send(Packet::Query { nonce: 5 }).await;
    let info = q.recv_until(|p| matches!(p, Packet::Info { .. })).await;
    assert!(matches!(
        info,
        Packet::Info {
            nonce: 5,
            players: 0,
            ..
        }
    ));

    let mut clients = vec![];
    for (i, name) in ["Lucia", "Jason"].iter().enumerate() {
        let mut s = Conn::new(addr, 10 + i as u8).await;
        s.hello(name, i as u32).await;
        let Packet::Welcome {
            player_id,
            session_token,
            ..
        } = s.recv_until(|p| matches!(p, Packet::Welcome { .. })).await
        else {
            unreachable!()
        };
        clients.push((s, player_id, session_token));
    }

    for (seq, (s, _, token)) in clients.iter_mut().enumerate() {
        let state = PlayerState {
            pos: [100.0 + seq as f32, 200.0, 10.0],
            ..Default::default()
        };
        s.send(Packet::State {
            session_token: *token,
            seq: 1,
            state,
        })
        .await;
    }

    // Lucia must see Jason's position and vice versa
    let (lucia, jason) = clients.split_at_mut(1);
    let (lucia, jason) = (&mut lucia[0], &mut jason[0]);
    let snap = lucia
        .0
        .recv_until(|p| matches!(p, Packet::Snapshot { entries, .. } if !entries.is_empty()))
        .await;
    let Packet::Snapshot { entries, .. } = snap else {
        unreachable!()
    };
    assert_eq!(entries[0].player_id, jason.1);
    assert_eq!(entries[0].state.pos[0], 101.0);

    let roster = jason
        .0
        .recv_until(|p| matches!(p, Packet::Roster { entries } if entries.len() == 2))
        .await;
    assert!(matches!(roster, Packet::Roster { .. }));

    // Jason leaves, Lucia is told
    jason
        .0
        .send(Packet::Bye {
            session_token: jason.2,
        })
        .await;
    let left = lucia
        .0
        .recv_until(|p| {
            matches!(
                p,
                Packet::Rel {
                    message: Message::PlayerLeft { .. },
                    ..
                }
            )
        })
        .await;
    let Packet::Rel {
        message,
        seq,
        session_token,
        ..
    } = left
    else {
        unreachable!()
    };
    assert_eq!(
        message,
        Message::PlayerLeft {
            player_id: jason.1,
            reason: LeaveReason::Quit as u8
        }
    );
    assert_eq!(session_token, lucia.2);
    // acknowledge it, so the server stops repeating it
    lucia
        .0
        .send(Packet::Ack {
            session_token: lucia.2,
            next: seq.wrapping_add(1),
            mask: 0,
        })
        .await;

    // Shutdown kicks the remaining player
    stop_tx.send(()).unwrap();
    let kick = lucia
        .0
        .recv_until(|p| matches!(p, Packet::Kick { .. }))
        .await;
    assert!(matches!(kick, Packet::Kick { reason: 3, .. }));
    handle.await.unwrap().unwrap();
    let _ = std::fs::remove_dir_all(&dir);
}
