//! NextGenM central account server: one account for every game server.
//! See docs/CENTRAL.md.

mod http;
mod store;
mod udp;

use ngm_protocol::ticket::SigningKey;
use ngm_server::secure::{hex, parse_hex32, write_private, Transport};
use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::sync::{Arc, Mutex};

const USAGE: &str = "NextGenM central account server

Usage:
  ngm-central [--data <dir>] [--udp <addr:port>] [--http <addr:port>] [--origin <url>]...
  ngm-central --data <dir> --print-keys   create the keys if needed, print the public ones

  --data    where accounts and keys are kept (default: .)
  --udp     game clients (default: 0.0.0.0:27460)
  --http    website API, put a TLS reverse proxy in front (default: 127.0.0.1:8080)
  --origin  website allowed to call the API (default: https://skbenni.github.io)

Log level via RUST_LOG.";

struct Args {
    data: PathBuf,
    udp: SocketAddr,
    http: SocketAddr,
    origins: Vec<String>,
    print_keys: bool,
}

fn parse_args() -> Result<Args, String> {
    let mut a = Args {
        data: PathBuf::from("."),
        udp: SocketAddr::from(([0, 0, 0, 0], ngm_protocol::CENTRAL_PORT)),
        http: SocketAddr::from(([127, 0, 0, 1], 8080)),
        origins: vec![],
        print_keys: false,
    };
    let mut it = std::env::args().skip(1);
    while let Some(arg) = it.next() {
        let mut val = || it.next().ok_or(format!("{arg} needs a value"));
        match arg.as_str() {
            "--data" => a.data = val()?.into(),
            "--udp" => a.udp = val()?.parse().map_err(|e| format!("--udp: {e}"))?,
            "--http" => a.http = val()?.parse().map_err(|e| format!("--http: {e}"))?,
            "--origin" => a.origins.push(val()?),
            "--print-keys" => a.print_keys = true,
            "--help" | "-h" => return Err(USAGE.into()),
            other => return Err(format!("unknown argument '{other}'\n\n{USAGE}")),
        }
    }
    if a.origins.is_empty() {
        a.origins.push("https://skbenni.github.io".into());
    }
    Ok(a)
}

/// The ticket signing key (`signing_key`, created on first start). Never
/// put it in git: whoever has it can log in as anyone on every server.
fn signing_key(path: &Path) -> std::io::Result<SigningKey> {
    match std::fs::read_to_string(path) {
        Ok(t) => parse_hex32(t.trim())
            .map(|b| SigningKey::from_bytes(&b))
            .ok_or_else(|| std::io::Error::other(format!("{} is not a key", path.display()))),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            let seed: [u8; 32] = rand::random();
            write_private(path, &format!("{}\n", hex(&seed)))?;
            tracing::info!(path = %path.display(), "created a new ticket signing key");
            Ok(SigningKey::from_bytes(&seed))
        }
        Err(e) => Err(e),
    }
}

fn main() -> ExitCode {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| "info".into()),
        )
        .with_ansi(std::io::IsTerminal::is_terminal(&std::io::stderr()))
        // stdout stays clean for --print-keys
        .with_writer(std::io::stderr)
        .init();
    let args = match parse_args() {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    if let Err(e) = std::fs::create_dir_all(&args.data) {
        eprintln!("Error: {}: {e}", args.data.display());
        return ExitCode::FAILURE;
    }
    let signing = match signing_key(&args.data.join("signing_key")) {
        Ok(k) => k,
        Err(e) => {
            eprintln!("Error: signing key: {e}");
            return ExitCode::FAILURE;
        }
    };
    let transport = match Transport::load_or_create(&args.data.join("server_key")) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("Error: server key: {e}");
            return ExitCode::FAILURE;
        }
    };
    let ticket_key = hex(&signing.verifying_key().to_bytes());
    let server_key = hex(&transport.public_key());
    if args.print_keys {
        println!("central_key (game servers, server.toml): {ticket_key}");
        println!("server key (clients pin it, NGM_CENTRAL_KEY): {server_key}");
        return ExitCode::SUCCESS;
    }
    let store = match store::Store::load(args.data.join("central.json")) {
        Ok(s) => Arc::new(Mutex::new(s)),
        Err(e) => {
            eprintln!("Error: {e}");
            return ExitCode::FAILURE;
        }
    };
    let rt = match tokio::runtime::Runtime::new() {
        Ok(rt) => rt,
        Err(e) => {
            eprintln!("Error: runtime: {e}");
            return ExitCode::FAILURE;
        }
    };
    rt.block_on(async move {
        let socket = match ngm_server::bind_udp(args.udp) {
            Ok(s) => s,
            Err(e) => {
                eprintln!("Error: cannot open {}: {e}", args.udp);
                return ExitCode::FAILURE;
            }
        };
        let listener = match tokio::net::TcpListener::bind(args.http).await {
            Ok(l) => l,
            Err(e) => {
                eprintln!("Error: cannot open {}: {e}", args.http);
                return ExitCode::FAILURE;
            }
        };
        tracing::info!(udp = %args.udp, http = %args.http, origins = ?args.origins, %ticket_key, %server_key, "NextGenM central running");
        let central = udp::Central::new(store.clone(), signing);
        tokio::spawn(udp::run(socket, transport, central));
        let app = http::router(store, &args.origins);
        let serve = axum::serve(
            listener,
            app.into_make_service_with_connect_info::<SocketAddr>(),
        )
        .with_graceful_shutdown(async {
            let _ = tokio::signal::ctrl_c().await;
        });
        match serve.await {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("Error: {e}");
                ExitCode::FAILURE
            }
        }
    })
}
