//! End-to-end test over real UDP sockets.

use ngm_protocol::*;
use ngm_server::config::Config;
use std::time::Duration;
use tokio::net::UdpSocket;
use tokio::time::timeout;

async fn recv_until<F: FnMut(&Packet) -> bool>(sock: &UdpSocket, mut pred: F) -> Packet {
    let mut buf = [0u8; 2048];
    timeout(Duration::from_secs(5), async {
        loop {
            let (n, _) = sock.recv_from(&mut buf).await.unwrap();
            if let Ok(p) = Packet::decode(&buf[..n]) {
                if pred(&p) {
                    return p;
                }
            }
        }
    })
    .await
    .expect("timeout waiting for packet")
}

async fn send(sock: &UdpSocket, p: Packet) {
    sock.send(&p.encode().unwrap()).await.unwrap();
}

#[tokio::test]
async fn two_clients_see_each_other_over_udp() {
    let server = UdpSocket::bind("127.0.0.1:0").await.unwrap();
    let addr = server.local_addr().unwrap();
    let (stop_tx, stop_rx) = tokio::sync::oneshot::channel::<()>();
    let handle = tokio::spawn(ngm_server::run(Config::default(), server, async {
        let _ = stop_rx.await;
    }));

    // Server list query
    let q = UdpSocket::bind("127.0.0.1:0").await.unwrap();
    q.connect(addr).await.unwrap();
    send(&q, Packet::Query { nonce: 5 }).await;
    let info = recv_until(&q, |p| matches!(p, Packet::Info { .. })).await;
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
        let s = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        s.connect(addr).await.unwrap();
        send(
            &s,
            Packet::Hello {
                platform: Platform::Ps5,
                game_version: 1,
                client_nonce: i as u32,
                name: name.to_string(),
            },
        )
        .await;
        let Packet::Welcome {
            player_id,
            session_token,
            ..
        } = recv_until(&s, |p| matches!(p, Packet::Welcome { .. })).await
        else {
            unreachable!()
        };
        clients.push((s, player_id, session_token));
    }

    for (seq, (s, _, token)) in clients.iter().enumerate() {
        let state = PlayerState {
            pos: [100.0 + seq as f32, 200.0, 10.0],
            ..Default::default()
        };
        send(
            s,
            Packet::State {
                session_token: *token,
                seq: 1,
                state,
            },
        )
        .await;
    }

    // Lucia must see Jason's position and vice versa
    let (lucia, jason) = (&clients[0], &clients[1]);
    let snap = recv_until(
        &lucia.0,
        |p| matches!(p, Packet::Snapshot { entries, .. } if !entries.is_empty()),
    )
    .await;
    let Packet::Snapshot { entries, .. } = snap else {
        unreachable!()
    };
    assert_eq!(entries[0].player_id, jason.1);
    assert_eq!(entries[0].state.pos[0], 101.0);

    let roster = recv_until(
        &jason.0,
        |p| matches!(p, Packet::Roster { entries } if entries.len() == 2),
    )
    .await;
    assert!(matches!(roster, Packet::Roster { .. }));

    // Jason leaves, Lucia is told
    send(
        &jason.0,
        Packet::Bye {
            session_token: jason.2,
        },
    )
    .await;
    let left = recv_until(&lucia.0, |p| matches!(p, Packet::PlayerLeft { .. })).await;
    assert_eq!(
        left,
        Packet::PlayerLeft {
            player_id: jason.1,
            reason: LeaveReason::Quit as u8
        }
    );

    // Shutdown kicks the remaining player
    stop_tx.send(()).unwrap();
    let kick = recv_until(&lucia.0, |p| matches!(p, Packet::Kick { .. })).await;
    assert!(matches!(kick, Packet::Kick { reason: 3, .. }));
    handle.await.unwrap().unwrap();
}
