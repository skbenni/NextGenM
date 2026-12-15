//! NextGenM dedicated server.

pub mod accounts;
pub mod admin;
pub mod config;
pub mod lobby;
pub mod script;
pub mod secure;

use lobby::Lobby;
use ngm_protocol::MAX_DATAGRAM;
use secure::Transport;
use std::future::Future;
use std::io;
use std::net::SocketAddr;
use std::time::Instant;
use tokio::net::UdpSocket;
use tokio::sync::mpsc;

/// Socket buffers: big enough that a burst (many players, downloads, a
/// slow moment of the server) is queued by the OS instead of dropped.
pub const SOCKET_BUFFER: usize = 4 * 1024 * 1024;
/// Datagrams handled in one go before the answers are sent.
const RECV_BATCH: usize = 256;

/// Opens the server's UDP socket with large buffers. "::" also accepts IPv4
/// where the system allows it.
pub fn bind_udp(addr: SocketAddr) -> io::Result<UdpSocket> {
    use socket2::{Domain, Protocol, Socket, Type};
    let s = Socket::new(Domain::for_address(addr), Type::DGRAM, Some(Protocol::UDP))?;
    if addr.is_ipv6() {
        let _ = s.set_only_v6(false);
    }
    // The OS may cap these (Linux: net.core.rmem_max); smaller is still fine.
    let _ = s.set_recv_buffer_size(SOCKET_BUFFER);
    let _ = s.set_send_buffer_size(SOCKET_BUFFER);
    s.set_nonblocking(true)?;
    s.bind(&addr.into())?;
    UdpSocket::from_std(s.into())
}

/// Runs the server on `socket` until `shutdown` completes, then kicks everyone.
pub async fn run(
    cfg: config::Config,
    socket: UdpSocket,
    shutdown: impl Future<Output = ()>,
) -> io::Result<()> {
    run_with_console(cfg, socket, shutdown, None).await
}

/// Like [`run`], with lines typed into the server console.
pub async fn run_with_console(
    cfg: config::Config,
    socket: UdpSocket,
    shutdown: impl Future<Output = ()>,
    mut console: Option<mpsc::UnboundedReceiver<String>>,
) -> io::Result<()> {
    let key_path = cfg.data_path("server_key");
    let mut transport = Transport::load_or_create(&key_path)
        .map_err(|e| io::Error::new(e.kind(), format!("server key {}: {e}", key_path.display())))?;
    tracing::info!(
        fingerprint = %ngm_protocol::secure::fingerprint(&transport.public_key()),
        "connections are encrypted"
    );
    let mut lobby = Lobby::new(cfg, Instant::now());
    lobby.set_server_secret(transport.secret());
    let mut ticker = tokio::time::interval(lobby.tick_interval());
    ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
    let mut buf = vec![0u8; MAX_DATAGRAM + 1];
    tokio::pin!(shutdown);

    loop {
        tokio::select! {
            res = socket.recv_from(&mut buf) => match res {
                Ok((len, from)) => {
                    let now = Instant::now();
                    let mut out = Vec::new();
                    // Oversized datagrams are never valid.
                    if len <= MAX_DATAGRAM {
                        if let Some(plain) = transport.incoming(from, &buf[..len]) {
                            let o = lobby.handle_datagram(from, &plain, now);
                            out.extend(transport.outgoing(o));
                        }
                    }
                    // Take everything else that is already waiting, then answer.
                    for _ in 1..RECV_BATCH {
                        match socket.try_recv_from(&mut buf) {
                            Ok((len, from)) if len <= MAX_DATAGRAM => {
                                if let Some(plain) = transport.incoming(from, &buf[..len]) {
                                    let o = lobby.handle_datagram(from, &plain, now);
                                    out.extend(transport.outgoing(o));
                                }
                            }
                            Ok(_) => {}
                            Err(_) => break, // WouldBlock (or a reset on Windows)
                        }
                    }
                    send_all(&socket, out).await;
                }
                // On Windows a previous send to a closed port surfaces here
                // (ConnectionReset); it must not stop the server.
                Err(e) => tracing::debug!(error = %e, "receive error"),
            },
            _ = ticker.tick() => {
                let out = transport.outgoing(lobby.tick(Instant::now()));
                send_all(&socket, out).await;
                transport.retain(|addr, token| lobby.has_session(addr, token));
            }
            line = next_line(&mut console) => match line {
                Some(line) => {
                    let (out, reply) = lobby.console(&line, Instant::now());
                    if !reply.is_empty() {
                        println!("{reply}");
                    }
                    send_all(&socket, transport.outgoing(out)).await;
                }
                None => console = None, // stdin closed
            },
            _ = &mut shutdown => {
                tracing::info!("server shutting down");
                let out = transport.outgoing(lobby.shutdown());
                send_all(&socket, out).await;
                return Ok(());
            }
        }
    }
}

async fn next_line(console: &mut Option<mpsc::UnboundedReceiver<String>>) -> Option<String> {
    match console {
        Some(rx) => rx.recv().await,
        None => std::future::pending().await,
    }
}

async fn send_all(socket: &UdpSocket, out: Vec<(SocketAddr, Vec<u8>)>) {
    for (to, bytes) in out {
        if let Err(e) = socket.send_to(&bytes, to).await {
            tracing::debug!(%to, error = %e, "send failed");
        }
    }
}
