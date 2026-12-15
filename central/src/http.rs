//! JSON API for the website. Runs behind a reverse proxy that adds TLS
//! (deploy/central/Caddyfile). See docs/CENTRAL.md for the endpoints.

use crate::store::{Error, Store};
use crate::udp::unix_now;
use axum::extract::{ConnectInfo, Path, State};
use axum::http::{HeaderMap, HeaderValue, Method, StatusCode};
use axum::response::{IntoResponse, Response};
use axum::routing::{delete, get, post};
use axum::{Json, Router};
use serde::Deserialize;
use serde_json::{json, Value};
use std::collections::HashMap;
use std::net::{IpAddr, SocketAddr};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tower_http::cors::CorsLayer;

/// Logins and registrations per client IP and minute.
const AUTH_PER_IP_PER_MIN: u32 = 20;

#[derive(Clone)]
pub struct Api {
    pub store: Arc<Mutex<Store>>,
    rate: Arc<Mutex<HashMap<IpAddr, (Instant, u32)>>>,
}

pub struct ApiError(StatusCode, &'static str);

impl IntoResponse for ApiError {
    fn into_response(self) -> Response {
        (self.0, Json(json!({ "error": self.1 }))).into_response()
    }
}

impl From<Error> for ApiError {
    fn from(e: Error) -> Self {
        let code = match e {
            Error::WrongPassword | Error::Unknown => StatusCode::UNAUTHORIZED,
            Error::Locked => StatusCode::TOO_MANY_REQUESTS,
            Error::NameTaken => StatusCode::CONFLICT,
            Error::NotFound => StatusCode::NOT_FOUND,
            Error::TooMany => StatusCode::FORBIDDEN,
            Error::InvalidName | Error::Reserved | Error::Invalid(_) => StatusCode::BAD_REQUEST,
        };
        ApiError(code, e.text())
    }
}

type Res = Result<Json<Value>, ApiError>;

#[derive(Deserialize)]
struct Credentials {
    name: String,
    /// hex of the PBKDF2 key (the browser derives it; the password stays there)
    key: String,
}

#[derive(Deserialize)]
struct PasswordChange {
    old_key: String,
    new_key: String,
}

#[derive(Deserialize)]
struct NewServer {
    name: String,
    host: String,
    port: u16,
    #[serde(default)]
    mode: String,
}

fn key_of(hex: &str) -> Result<[u8; 32], ApiError> {
    ngm_server::secure::parse_hex32(hex).ok_or(ApiError(StatusCode::BAD_REQUEST, "Bad key"))
}

pub fn router(store: Arc<Mutex<Store>>, origins: &[String]) -> Router {
    let origins: Vec<HeaderValue> = origins.iter().filter_map(|o| o.parse().ok()).collect();
    let cors = CorsLayer::new()
        .allow_origin(origins)
        .allow_methods([Method::GET, Method::POST, Method::DELETE])
        .allow_headers([
            axum::http::header::CONTENT_TYPE,
            axum::http::header::AUTHORIZATION,
        ])
        .max_age(Duration::from_secs(3600));
    Router::new()
        .route("/api/register", post(register))
        .route("/api/login", post(login))
        .route("/api/logout", post(logout))
        .route("/api/account", get(account))
        .route("/api/password", post(password))
        .route("/api/servers", get(list).post(add_server))
        .route("/api/servers/{id}", delete(remove_server))
        .layer(cors)
        .with_state(Api {
            store,
            rate: Arc::new(Mutex::new(HashMap::new())),
        })
}

/// The client's address: behind a local reverse proxy the last
/// X-Forwarded-For entry (the one the proxy added), else the peer.
fn client_ip(peer: SocketAddr, headers: &HeaderMap) -> IpAddr {
    if peer.ip().is_loopback() {
        if let Some(ip) = headers
            .get("x-forwarded-for")
            .and_then(|v| v.to_str().ok())
            .and_then(|v| v.rsplit(',').next())
            .and_then(|v| v.trim().parse().ok())
        {
            return ip;
        }
    }
    peer.ip()
}

impl Api {
    fn limit(&self, ip: IpAddr) -> Result<(), ApiError> {
        let now = Instant::now();
        let mut rate = self.rate.lock().unwrap();
        if rate.len() > 100_000 {
            rate.retain(|_, (t, _)| now.saturating_duration_since(*t) < Duration::from_secs(60));
        }
        let e = rate.entry(ip).or_insert((now, 0));
        if now.saturating_duration_since(e.0) >= Duration::from_secs(60) {
            *e = (now, 0);
        }
        e.1 += 1;
        if e.1 > AUTH_PER_IP_PER_MIN {
            return Err(ApiError(
                StatusCode::TOO_MANY_REQUESTS,
                "Too many tries – wait a minute",
            ));
        }
        Ok(())
    }

    fn token(headers: &HeaderMap) -> &str {
        headers
            .get("authorization")
            .and_then(|v| v.to_str().ok())
            .and_then(|v| v.strip_prefix("Bearer "))
            .unwrap_or("")
    }

    /// The logged-in account of a request.
    fn who(&self, headers: &HeaderMap) -> Result<u32, ApiError> {
        self.store
            .lock()
            .unwrap()
            .web_account(Self::token(headers), unix_now())
            .ok_or(ApiError(StatusCode::UNAUTHORIZED, "Please log in"))
    }
}

fn session(store: &mut Store, id: u32, name: &str) -> Json<Value> {
    let token = store.web_login(id, unix_now());
    Json(json!({ "token": token, "account": { "id": id, "name": name } }))
}

async fn register(
    State(api): State<Api>,
    ConnectInfo(peer): ConnectInfo<SocketAddr>,
    headers: HeaderMap,
    Json(c): Json<Credentials>,
) -> Res {
    api.limit(client_ip(peer, &headers))?;
    let key = key_of(&c.key)?;
    let mut s = api.store.lock().unwrap();
    let a = s.register(c.name.trim(), &key, unix_now())?;
    tracing::info!(account = a.id, name = %a.name, "registered (web)");
    Ok(session(&mut s, a.id, &a.name))
}

async fn login(
    State(api): State<Api>,
    ConnectInfo(peer): ConnectInfo<SocketAddr>,
    headers: HeaderMap,
    Json(c): Json<Credentials>,
) -> Res {
    api.limit(client_ip(peer, &headers))?;
    let key = key_of(&c.key)?;
    let mut s = api.store.lock().unwrap();
    let a = s.login(c.name.trim(), &key, unix_now())?;
    Ok(session(&mut s, a.id, &a.name))
}

async fn logout(State(api): State<Api>, headers: HeaderMap) -> StatusCode {
    api.store.lock().unwrap().web_logout(Api::token(&headers));
    StatusCode::NO_CONTENT
}

fn server_json(s: &crate::store::ServerEntry) -> Value {
    json!({
        "id": s.id,
        "name": s.name,
        "host": s.host,
        "port": s.port,
        "mode": if s.modded { "modded" } else { "standard" },
    })
}

async fn account(State(api): State<Api>, headers: HeaderMap) -> Res {
    let id = api.who(&headers)?;
    let s = api.store.lock().unwrap();
    let a = s
        .get(id)
        .ok_or(ApiError(StatusCode::UNAUTHORIZED, "Please log in"))?;
    let mine: Vec<Value> = s
        .servers()
        .iter()
        .filter(|e| e.owner == id)
        .map(server_json)
        .collect();
    Ok(Json(json!({
        "id": a.id,
        "name": a.name,
        "created": a.created,
        "servers": mine,
        "max_servers": crate::store::MAX_SERVERS_PER_ACCOUNT,
    })))
}

async fn password(
    State(api): State<Api>,
    ConnectInfo(peer): ConnectInfo<SocketAddr>,
    headers: HeaderMap,
    Json(p): Json<PasswordChange>,
) -> Res {
    api.limit(client_ip(peer, &headers))?;
    let id = api.who(&headers)?;
    let (old, new) = (key_of(&p.old_key)?, key_of(&p.new_key)?);
    let mut s = api.store.lock().unwrap();
    s.change_key(id, &old, &new, unix_now())?;
    // every website login ended; this browser gets a new one
    let name = s.get(id).map(|a| a.name.clone()).unwrap_or_default();
    Ok(session(&mut s, id, &name))
}

async fn list(State(api): State<Api>) -> Json<Value> {
    let s = api.store.lock().unwrap();
    Json(Value::Array(s.servers().iter().map(server_json).collect()))
}

async fn add_server(State(api): State<Api>, headers: HeaderMap, Json(n): Json<NewServer>) -> Res {
    let id = api.who(&headers)?;
    let modded = match n.mode.as_str() {
        "modded" => true,
        "standard" | "" => false,
        _ => {
            return Err(ApiError(
                StatusCode::BAD_REQUEST,
                "mode: standard or modded",
            ))
        }
    };
    let e =
        api.store
            .lock()
            .unwrap()
            .add_server(id, &n.name, &n.host, n.port, modded, unix_now())?;
    tracing::info!(owner = id, host = %e.host, port = e.port, "server listed");
    Ok(Json(server_json(&e)))
}

async fn remove_server(
    State(api): State<Api>,
    headers: HeaderMap,
    Path(sid): Path<u32>,
) -> Result<StatusCode, ApiError> {
    let id = api.who(&headers)?;
    api.store.lock().unwrap().remove_server(id, sid)?;
    Ok(StatusCode::NO_CONTENT)
}
