use ngm_protocol::{Platform, DEFAULT_PORT};
use serde::Deserialize;
use std::{fmt, path::Path};

#[derive(Debug, Clone, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Config {
    /// Address to listen on, e.g. "0.0.0.0" or "::".
    pub bind: String,
    pub port: u16,
    pub name: String,
    pub description: String,
    pub max_players: u16,
    /// Snapshots per second sent to every client.
    pub tick_rate: u16,
    /// Seconds without a valid packet before a player is removed.
    pub timeout_secs: u64,
    /// Required game version; 0 = accept any.
    pub game_version: u32,
    /// Platforms allowed to join: "ps5", "xbox", "pc".
    pub allowed_platforms: Vec<String>,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            bind: "0.0.0.0".into(),
            port: DEFAULT_PORT,
            name: "NextGenM Server".into(),
            description: "Ein NextGenM-Server".into(),
            max_players: 32,
            tick_rate: 20,
            timeout_secs: 10,
            game_version: 0,
            allowed_platforms: vec!["ps5".into(), "xbox".into(), "pc".into()],
        }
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

impl Config {
    pub fn load(path: &Path) -> Result<Config, ConfigError> {
        let text = std::fs::read_to_string(path)
            .map_err(|e| ConfigError(format!("kann {} nicht lesen: {e}", path.display())))?;
        let cfg: Config =
            toml::from_str(&text).map_err(|e| ConfigError(format!("{}: {e}", path.display())))?;
        cfg.validate()?;
        Ok(cfg)
    }

    pub fn validate(&self) -> Result<(), ConfigError> {
        let err = |m: &str| Err(ConfigError(m.to_string()));
        if self.name.is_empty() || self.name.len() > 64 {
            return err("name muss 1–64 Byte lang sein");
        }
        if self.description.len() > 128 {
            return err("description darf höchstens 128 Byte lang sein");
        }
        if self.max_players == 0 || self.max_players > 1024 {
            return err("max_players muss zwischen 1 und 1024 liegen");
        }
        if !(1..=60).contains(&self.tick_rate) {
            return err("tick_rate muss zwischen 1 und 60 liegen");
        }
        if !(2..=300).contains(&self.timeout_secs) {
            return err("timeout_secs muss zwischen 2 und 300 liegen");
        }
        if self.allowed_platforms.is_empty() {
            return err("allowed_platforms darf nicht leer sein");
        }
        for p in &self.allowed_platforms {
            if Platform::from_name(p).is_none() {
                return Err(ConfigError(format!(
                    "unbekannte Plattform '{p}' (erlaubt: ps5, xbox, pc)"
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
        let cfg: Config =
            toml::from_str("name = \"Mein Server\"\nallowed_platforms = [\"ps5\"]").unwrap();
        cfg.validate().unwrap();
        assert_eq!(cfg.name, "Mein Server");
        assert_eq!(cfg.port, DEFAULT_PORT);
        assert_eq!(cfg.platform_mask(), Platform::Ps5.mask_bit());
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
    }
}
