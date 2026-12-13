//! NextGenM dedicated server.

pub mod config;
pub mod lobby;

use lobby::{Lobby, Outgoing};
use ngm_protocol::MAX_PACKET;
use std::future::Future;
use std::time::Instant;
use tokio::net::UdpSocket;

/// Runs the server on `socket` until `shutdown` completes, then kicks everyone.
pub async fn run(
    cfg: config::Config,
    socket: UdpSocket,
    shutdown: impl Future<Output = ()>,
) -> std::io::Result<()> {
    let mut lobby = Lobby::new(cfg, Instant::now());
    let mut ticker = tokio::time::interval(lobby.tick_interval());
    ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
    let mut buf = vec![0u8; MAX_PACKET + 1];
    tokio::pin!(shutdown);

    loop {
        tokio::select! {
            res = socket.recv_from(&mut buf) => match res {
                Ok((len, from)) => {
                    // Oversized datagrams are never valid.
                    if len <= MAX_PACKET {
                        let out = lobby.handle_datagram(from, &buf[..len], Instant::now());
                        send_all(&socket, out).await;
                    }
                }
                // On Windows a previous send to a closed port surfaces here
                // (ConnectionReset); it must not stop the server.
                Err(e) => tracing::debug!(error = %e, "Empfangsfehler"),
            },
            _ = ticker.tick() => {
                let out = lobby.tick(Instant::now());
                send_all(&socket, out).await;
            }
            _ = &mut shutdown => {
                tracing::info!("Server wird beendet");
                let out = lobby.shutdown();
                send_all(&socket, out).await;
                return Ok(());
            }
        }
    }
}

async fn send_all(socket: &UdpSocket, out: Outgoing) {
    for (to, packet) in out {
        match packet.encode() {
            Ok(bytes) => {
                if let Err(e) = socket.send_to(&bytes, to).await {
                    tracing::debug!(%to, error = %e, "Senden fehlgeschlagen");
                }
            }
            Err(e) => tracing::error!(?packet, error = %e, "Paket konnte nicht kodiert werden"),
        }
    }
}
