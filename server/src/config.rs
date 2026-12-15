use ngm_protocol::{Platform, DEFAULT_PORT};
use serde::Deserialize;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::{fmt, fs};

#[derive(Debug, Clone, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Config {
    /// "standard": everyone in one world, no scripts, nothing to download.
    /// "modded": Lua resources (scripts) and files clients download.
    pub mode: ServerMode,
    /// Address to listen on, e.g. "0.0.0.0" or "::".
    pub bind: String,
    pub port: u16,
    /// Shown in the server list and on joining (1–64 bytes).
    pub name: String,
    /// Shown in the server list (at most 255 bytes).
    pub description: String,
    /// Server logo shown in the server list: a PNG or JPEG file (at most
    /// 256 KiB, 256×256 recommended). Relative to the config file. "" = none.
    pub logo: String,
    pub max_players: u16,
    /// Snapshots per second sent to every client.
    pub tick_rate: u16,
    /// Seconds without a valid packet before a player is removed.
    pub timeout_secs: u64,
    /// Required game version; 0 = accept any.
    pub game_version: u32,
    /// Platforms allowed to join: "ps5", "xbox", "pc".
    pub allowed_platforms: Vec<String>,
    /// Folder with the resources (scripts and files), relative to the config file.
    pub resources_dir: String,
    /// Resources to start, in this order. Empty = every folder in `resources_dir`.
    pub resources: Vec<String>,
    /// Upper limit for all files clients download, in MiB.
    pub max_download_mb: u32,
    /// Download speed per player, in KiB/s.
    pub download_rate_kb: u32,
    /// Chat messages a player may send per 10 seconds.
    pub chat_per_10s: u32,
    /// Settings scripts read with GetConvar("name", "default").
    pub convars: BTreeMap<String, toml::Value>,
    /// Where the server keeps what it writes (bans.json, whitelist.json,
    /// kvp/). "" = the working directory (systemd and Docker: /var/lib/nextgenm).
    pub data_dir: String,
    /// Admins by identifier: "ip:203.0.113.5", "name:Benni".
    pub admins: Vec<String>,
    /// `/login <password>` in the chat makes a player admin. "" = off.
    /// Sent over the encrypted session.
    pub admin_password: String,
    /// Only players on the whitelist (whitelist.json) and admins may join.
    pub whitelist: bool,
    /// Modded servers: restart a resource when one of its files changes.
    pub hot_reload: bool,
    /// How players log in before joining (they get fixed account ids for
    /// scripts, bans and admins, kept in data_dir/accounts.json):
    /// "central" = with their NextGenM account (one login for every server),
    /// "local" = with an account of this server only (`true` means the same),
    /// "off" = no login (`false`).
    pub accounts: Accounts,
    /// Public Ed25519 key (64 hex digits) of the central account server whose
    /// tickets this server accepts. Default: the official one.
    pub central_key: String,
    /// Modded servers with accounts: every player chooses a first and last
    /// name on the first join (kept per account in accounts.json) and plays
    /// under it. Off: the account name is the player's name.
    pub character_names: bool,
    /// Players farther away than this (metres) are not sent to each other at
    /// all; 0 = everyone sees everyone. Saves bandwidth with many players.
    pub stream_distance: f32,
    /// Players closer than this get every update; between this and
    /// `stream_distance` every `far_every`-th tick.
    pub near_distance: f32,
    pub far_every: u32,

    /// Directory of the config file (relative paths start here).
    #[serde(skip)]
    pub base_dir: PathBuf,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            mode: ServerMode::Standard,
            bind: "0.0.0.0".into(),
            port: DEFAULT_PORT,
            name: "NextGenM Server".into(),
            description: "A NextGenM server".into(),
            logo: String::new(),
            max_players: 32,
            tick_rate: 30,
            timeout_secs: 10,
            game_version: 0,
            allowed_platforms: vec!["ps5".into(), "xbox".into(), "pc".into()],
            resources_dir: "resources".into(),
            resources: vec![],
            max_download_mb: 512,
            download_rate_kb: 4096,
            chat_per_10s: 10,
            convars: BTreeMap::new(),
            data_dir: String::new(),
            admins: vec![],
            admin_password: String::new(),
            whitelist: false,
            hot_reload: false,
            accounts: Accounts::Central,
            central_key: ngm_protocol::OFFICIAL_CENTRAL_KEY.into(),
            character_names: true,
            stream_distance: 1500.0,
            near_distance: 300.0,
            far_every: 4,
            base_dir: PathBuf::from("."),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Accounts {
    Central,
    Local,
    Off,
}

impl<'de> Deserialize<'de> for Accounts {
    fn deserialize<D: serde::Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
        #[derive(Deserialize)]
        #[serde(untagged)]
        enum Raw {
            Bool(bool),
            Text(String),
        }
        match Raw::deserialize(d)? {
            Raw::Bool(true) => Ok(Accounts::Local),
            Raw::Bool(false) => Ok(Accounts::Off),
            Raw::Text(t) => match t.as_str() {
                "central" => Ok(Accounts::Central),
                "local" => Ok(Accounts::Local),
                "off" => Ok(Accounts::Off),
                _ => Err(serde::de::Error::custom(
                    "accounts must be \"central\", \"local\" or \"off\"",
                )),
            },
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ServerMode {
    Standard,
    Modded,
}

impl fmt::Display for ServerMode {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            ServerMode::Standard => "standard",
            ServerMode::Modded => "modded",
        })
    }
}

#[derive(Debug)]
pub struct ConfigError(pub String);

impl fmt::Display for ConfigError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for ConfigError {}

pub const MAX_LOGO_BYTES: usize = 256 * 1024;

impl Config {
    pub fn load(path: &Path) -> Result<Config, ConfigError> {
        let text = fs::read_to_string(path)
            .map_err(|e| ConfigError(format!("cannot read {}: {e}", path.display())))?;
        let mut cfg: Config =
            toml::from_str(&text).map_err(|e| ConfigError(format!("{}: {e}", path.display())))?;
        cfg.base_dir = path
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .map(Path::to_path_buf)
            .unwrap_or_else(|| PathBuf::from("."));
        cfg.validate()?;
        Ok(cfg)
    }

    pub fn validate(&self) -> Result<(), ConfigError> {
        let err = |m: &str| Err(ConfigError(m.to_string()));
        if self.name.trim().is_empty() || self.name.len() > 64 {
            return err("name must be 1–64 bytes");
        }
        if self.name.chars().any(char::is_control) || self.description.chars().any(char::is_control)
        {
            return err("name and description must not contain control characters");
        }
        if self.description.len() > 255 {
            return err("description must be at most 255 bytes");
        }
        if self.max_players == 0 || self.max_players > 1024 {
            return err("max_players must be between 1 and 1024");
        }
        if !(self.stream_distance.is_finite() && (0.0..=100_000.0).contains(&self.stream_distance))
        {
            return err("stream_distance must be between 0 (off) and 100000");
        }
        if !(self.near_distance.is_finite() && self.near_distance >= 0.0) {
            return err("near_distance must be 0 or more");
        }
        if !(1..=30).contains(&self.far_every) {
            return err("far_every must be between 1 and 30");
        }
        if !(1..=60).contains(&self.tick_rate) {
            return err("tick_rate must be between 1 and 60");
        }
        if !(2..=300).contains(&self.timeout_secs) {
            return err("timeout_secs must be between 2 and 300");
        }
        if self.allowed_platforms.is_empty() {
            return err("allowed_platforms must not be empty");
        }
        for p in &self.allowed_platforms {
            if Platform::from_name(p).is_none() {
                return Err(ConfigError(format!(
                    "unknown platform '{p}' (allowed: ps5, xbox, pc)"
                )));
            }
        }
        if !(1..=4096).contains(&self.max_download_mb) {
            return err("max_download_mb must be between 1 and 4096");
        }
        if !(64..=1_000_000).contains(&self.download_rate_kb) {
            return err("download_rate_kb must be between 64 and 1000000");
        }
        if !(1..=1000).contains(&self.chat_per_10s) {
            return err("chat_per_10s must be between 1 and 1000");
        }
        for a in &self.admins {
            if crate::admin::normalize(a).is_none() {
                return Err(ConfigError(format!(
                    "admins: '{a}' is no identifier (use \"account:1\", \"ip:1.2.3.4\" or \"name:Player\")"
                )));
            }
        }
        if !self.central_key.is_empty()
            && ngm_protocol::ticket::parse_public_key(&self.central_key).is_none()
        {
            return err("central_key must be 64 hex digits (an Ed25519 public key)");
        }
        if !self.admin_password.is_empty() && self.admin_password.len() < 8 {
            return err("admin_password must be at least 8 characters (or \"\" for no /login)");
        }
        for r in &self.resources {
            if !crate::script::is_valid_resource_name(r) {
                return Err(ConfigError(format!(
                    "invalid resource name '{r}' (letters, digits, - and _)"
                )));
            }
        }
        Ok(())
    }

    pub fn platform_mask(&self) -> u8 {
        self.allowed_platforms
            .iter()
            .filter_map(|p| Platform::from_name(p))
            .fold(0, |m, p| m | p.mask_bit())
    }

    /// A path from the config, relative to the config file.
    pub fn path(&self, p: &str) -> PathBuf {
        let p = Path::new(p);
        if p.is_absolute() {
            p.to_path_buf()
        } else {
            self.base_dir.join(p)
        }
    }

    /// A file in `data_dir`.
    pub fn data_path(&self, file: &str) -> PathBuf {
        if self.data_dir.is_empty() {
            PathBuf::from(file)
        } else {
            self.path(&self.data_dir).join(file)
        }
    }

    /// Convars as text (what GetConvar returns).
    pub fn convar_strings(&self) -> BTreeMap<String, String> {
        self.convars
            .iter()
            .map(|(k, v)| {
                let s = match v {
                    toml::Value::String(s) => s.clone(),
                    other => other.to_string(),
                };
                (k.clone(), s)
            })
            .collect()
    }

    /// Reads and checks the logo. `Ok(None)` if none is configured.
    pub fn load_logo(&self) -> Result<Option<Vec<u8>>, ConfigError> {
        if self.logo.is_empty() {
            return Ok(None);
        }
        let path = self.path(&self.logo);
        let data =
            fs::read(&path).map_err(|e| ConfigError(format!("logo {}: {e}", path.display())))?;
        if data.len() > MAX_LOGO_BYTES {
            return Err(ConfigError(format!(
                "logo {} is {} KiB, at most {} KiB allowed",
                path.display(),
                data.len() / 1024,
                MAX_LOGO_BYTES / 1024
            )));
        }
        let png = data.starts_with(b"\x89PNG\r\n\x1a\n");
        let jpeg = data.starts_with(&[0xFF, 0xD8, 0xFF]);
        if !png && !jpeg {
            return Err(ConfigError(format!(
                "logo {} is not a PNG or JPEG file",
                path.display()
            )));
        }
        Ok(Some(data))
    }
}

#[cfg(test)]
#[allow(clippy::field_reassign_with_default)]
mod tests {
    use super::*;

    #[test]
    fn default_is_valid() {
        Config::default().validate().unwrap();
        assert_eq!(Config::default().platform_mask(), 0b1110);
    }

    #[test]
    fn parses_partial_toml() {
        let cfg: Config = toml::from_str(
            "mode = \"modded\"\nname = \"Mein Server\"\nallowed_platforms = [\"ps5\"]\n[convars]\nstart_money = 500\nmotd = \"Hi\"",
        )
        .unwrap();
        cfg.validate().unwrap();
        assert_eq!(cfg.name, "Mein Server");
        assert_eq!(cfg.mode, ServerMode::Modded);
        assert_eq!(Config::default().mode, ServerMode::Standard);
        assert!(toml::from_str::<Config>("mode = \"other\"").is_err());
        assert_eq!(cfg.port, DEFAULT_PORT);
        assert_eq!(cfg.platform_mask(), Platform::Ps5.mask_bit());
        let cv = cfg.convar_strings();
        assert_eq!(cv["start_money"], "500");
        assert_eq!(cv["motd"], "Hi");
    }

    #[test]
    fn rejects_bad_values() {
        assert!(toml::from_str::<Config>("typo_field = 1").is_err());
        let mut c = Config::default();
        c.allowed_platforms = vec!["switch".into()];
        assert!(c.validate().is_err());
        let mut c = Config::default();
        c.tick_rate = 0;
        assert!(c.validate().is_err());
        let mut c = Config::default();
        c.description = "x".repeat(256);
        assert!(c.validate().is_err());
        let mut c = Config::default();
        c.resources = vec!["../etc".into()];
        assert!(c.validate().is_err());
        let mut c = Config::default();
        c.admins = vec!["Benni".into()];
        assert!(c.validate().is_err());
        c.admins = vec!["name:Benni".into(), "ip:10.0.0.1".into()];
        c.validate().unwrap();
        c.admin_password = "short".into();
        assert!(c.validate().is_err());
        let mut c = Config::default();
        c.central_key = "abc".into();
        assert!(c.validate().is_err());
    }

    #[test]
    fn accounts_setting() {
        let a = |t: &str| toml::from_str::<Config>(t).map(|c| c.accounts);
        assert_eq!(Config::default().accounts, Accounts::Central);
        assert_eq!(a("accounts = \"local\"").unwrap(), Accounts::Local);
        assert_eq!(a("accounts = true").unwrap(), Accounts::Local);
        assert_eq!(a("accounts = false").unwrap(), Accounts::Off);
        assert_eq!(a("accounts = \"off\"").unwrap(), Accounts::Off);
        assert!(a("accounts = \"maybe\"").is_err());
    }

    #[test]
    fn logo_checks() {
        let dir = std::env::temp_dir().join(format!("ngm-logo-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let mut c = Config::default();
        c.base_dir = dir.clone();
        assert_eq!(c.load_logo().unwrap(), None);
        fs::write(dir.join("logo.png"), b"\x89PNG\r\n\x1a\nrest").unwrap();
        c.logo = "logo.png".into();
        assert!(c.load_logo().unwrap().is_some());
        fs::write(dir.join("bad.png"), b"GIF89a").unwrap();
        c.logo = "bad.png".into();
        assert!(c.load_logo().is_err());
        c.logo = "missing.png".into();
        assert!(c.load_logo().is_err());
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn example_configs_load() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../deploy");
        let std = Config::load(&root.join("server.toml")).unwrap();
        assert_eq!(std.mode, ServerMode::Standard);
        let modded = Config::load(&root.join("server-modded.toml")).unwrap();
        assert_eq!(modded.mode, ServerMode::Modded);
        assert_eq!(
            (std.stream_distance, std.near_distance, std.far_every),
            (1500.0, 300.0, 4)
        );
        let mut bad = Config::default();
        bad.far_every = 0;
        assert!(bad.validate().is_err());
        bad.far_every = 4;
        bad.stream_distance = f32::NAN;
        assert!(bad.validate().is_err());
    }
}
