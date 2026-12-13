use ngm_server::config::Config;
use std::path::PathBuf;
use std::process::ExitCode;
use tokio::net::UdpSocket;

const USAGE: &str = "NextGenM Server

Verwendung:
  ngm-server [--config <datei.toml>]
  ngm-server --print-config      Beispielkonfiguration ausgeben
  ngm-server --version

Ohne --config wird ./server.toml benutzt, falls vorhanden, sonst die Standardwerte.
Log-Level über RUST_LOG, z. B. RUST_LOG=debug.";

fn main() -> ExitCode {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| "info".into()),
        )
        // No color codes when running under systemd/journald or redirected.
        .with_ansi(std::io::IsTerminal::is_terminal(&std::io::stdout()))
        .init();

    let mut args = std::env::args().skip(1);
    let mut config_path: Option<PathBuf> = None;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--config" | "-c" => match args.next() {
                Some(p) => config_path = Some(p.into()),
                None => return fail("--config braucht einen Pfad"),
            },
            "--print-config" => {
                print!("{}", include_str!("../../deploy/server.toml"));
                return ExitCode::SUCCESS;
            }
            "--version" | "-V" => {
                println!(
                    "ngm-server {} (Protokoll {})",
                    env!("CARGO_PKG_VERSION"),
                    ngm_protocol::PROTOCOL_VERSION
                );
                return ExitCode::SUCCESS;
            }
            "--help" | "-h" => {
                println!("{USAGE}");
                return ExitCode::SUCCESS;
            }
            other => return fail(&format!("unbekanntes Argument '{other}'\n\n{USAGE}")),
        }
    }

    let cfg = match config_path {
        Some(p) => Config::load(&p),
        None if std::path::Path::new("server.toml").exists() => {
            Config::load("server.toml".as_ref())
        }
        None => Ok(Config::default()),
    };
    let cfg = match cfg {
        Ok(c) => c,
        Err(e) => return fail(&format!("Konfigurationsfehler: {e}")),
    };

    let rt = match tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    {
        Ok(rt) => rt,
        Err(e) => return fail(&format!("Runtime: {e}")),
    };
    rt.block_on(async move {
        let addr = format!("{}:{}", cfg.bind, cfg.port);
        let socket = match UdpSocket::bind(&addr).await {
            Ok(s) => s,
            Err(e) => return fail(&format!("kann {addr} nicht öffnen: {e}")),
        };
        tracing::info!(%addr, name = %cfg.name, max_players = cfg.max_players, "NextGenM-Server läuft (UDP)");
        match ngm_server::run(cfg, socket, shutdown_signal()).await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => fail(&format!("{e}")),
        }
    })
}

fn fail(msg: &str) -> ExitCode {
    eprintln!("Fehler: {msg}");
    ExitCode::FAILURE
}

async fn shutdown_signal() {
    #[cfg(unix)]
    {
        use tokio::signal::unix::{signal, SignalKind};
        match signal(SignalKind::terminate()) {
            Ok(mut term) => {
                tokio::select! {
                    _ = tokio::signal::ctrl_c() => {}
                    _ = term.recv() => {}
                }
            }
            Err(_) => {
                let _ = tokio::signal::ctrl_c().await;
            }
        }
    }
    #[cfg(not(unix))]
    {
        let _ = tokio::signal::ctrl_c().await;
    }
}
