//! Genre and runtime `settings.toml` schema, validation, defaults generation, and `[game]` checks.
//!
//! Determinism: uses `BTreeMap` / `BTreeSet` everywhere so validation errors, warnings, and
//! normalised TOML tables are identical across runs and platforms.

use std::collections::{BTreeMap, BTreeSet};

use serde::{Deserialize, Serialize};

/// Visibility level of a setting in the hosting panel form.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Level {
    Basic,
    Advanced,
    Expert,
}

impl Level {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Basic => "basic",
            Self::Advanced => "advanced",
            Self::Expert => "expert",
        }
    }
}

/// One `[[setting]]` entry from `settings.toml`.
#[derive(Debug, Clone, PartialEq)]
pub struct Setting {
    pub path: String,
    pub default: toml::Value,
    pub label: String,
    pub description: String,
    pub level: Level,
    pub group: String,
    pub min: Option<f64>,
    pub max: Option<f64>,
    pub options: Option<Vec<String>>,
    pub kind: Option<String>,
}

impl Setting {
    pub fn is_u64_text(&self) -> bool {
        self.kind.as_deref() == Some("u64_text")
    }

    pub fn panel_key(&self) -> String {
        self.path.replace('.', "_")
    }
}

/// Result of checking and normalising a `[game]` table against a `settings.toml` schema.
#[derive(Debug, Clone, PartialEq)]
pub struct Checked {
    pub table: toml::Table,
    pub unknown: Vec<String>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSettingsFile {
    #[serde(default)]
    setting: Vec<RawSetting>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSetting {
    path: String,
    default: toml::Value,
    label: String,
    description: String,
    level: Level,
    group: String,
    #[serde(default)]
    min: Option<f64>,
    #[serde(default)]
    max: Option<f64>,
    #[serde(default)]
    options: Option<Vec<String>>,
    #[serde(default)]
    kind: Option<String>,
}

fn validate_path(path: &str) -> Result<(), String> {
    if path.is_empty() {
        return Err("setting path must not be empty".to_owned());
    }
    for seg in path.split('.') {
        if seg.is_empty()
            || !seg
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
        {
            return Err(format!(
                "setting '{path}': invalid path segment '{seg}' (expected ASCII [A-Za-z0-9_-])"
            ));
        }
    }
    Ok(())
}

fn parse_u64_digits(s: &str) -> Option<u64> {
    let trimmed = s.trim();
    if trimmed.is_empty() || !trimmed.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    trimmed.parse::<u64>().ok()
}

fn validate_setting(raw: RawSetting) -> Result<Setting, String> {
    validate_path(&raw.path)?;
    if raw.label.trim().is_empty() {
        return Err(format!("setting '{}': label must not be empty", raw.path));
    }
    if raw.description.trim().is_empty() {
        return Err(format!(
            "setting '{}': description must not be empty",
            raw.path
        ));
    }
    if raw.group.trim().is_empty() {
        return Err(format!("setting '{}': group must not be empty", raw.path));
    }

    match raw.kind.as_deref() {
        None => {}
        Some("u64_text") => {
            if raw.options.is_some() {
                return Err(format!(
                    "setting '{}': u64_text cannot declare options",
                    raw.path
                ));
            }
            if raw.min.is_some() || raw.max.is_some() {
                return Err(format!(
                    "setting '{}': u64_text cannot declare min/max",
                    raw.path
                ));
            }
            let Some(s) = raw.default.as_str() else {
                return Err(format!(
                    "setting '{}': u64_text default must be a digit string",
                    raw.path
                ));
            };
            if parse_u64_digits(s).is_none() || s != s.trim() {
                return Err(format!(
                    "setting '{}': u64_text default '{s}' is not a valid u64",
                    raw.path
                ));
            }
            return Ok(Setting {
                path: raw.path,
                default: raw.default,
                label: raw.label,
                description: raw.description,
                level: raw.level,
                group: raw.group,
                min: None,
                max: None,
                options: None,
                kind: raw.kind,
            });
        }
        Some(other) => {
            return Err(format!(
                "setting '{}': unsupported kind '{other}' (expected 'u64_text')",
                raw.path
            ));
        }
    }

    match &raw.default {
        toml::Value::Integer(v) => {
            if raw.options.is_some() {
                return Err(format!(
                    "setting '{}': numeric setting cannot declare options",
                    raw.path
                ));
            }
            let (Some(min), Some(max)) = (raw.min, raw.max) else {
                return Err(format!(
                    "setting '{}': integer setting must specify both min and max",
                    raw.path
                ));
            };
            if !min.is_finite() || !max.is_finite() || min > max {
                return Err(format!(
                    "setting '{}': invalid range min={min} max={max}",
                    raw.path
                ));
            }
            let vf = *v as f64;
            if vf < min || vf > max {
                return Err(format!(
                    "setting '{}': default {v} is outside [{min}, {max}]",
                    raw.path
                ));
            }
        }
        toml::Value::Float(v) => {
            if raw.options.is_some() {
                return Err(format!(
                    "setting '{}': numeric setting cannot declare options",
                    raw.path
                ));
            }
            if !v.is_finite() {
                return Err(format!(
                    "setting '{}': default float must be finite",
                    raw.path
                ));
            }
            let (Some(min), Some(max)) = (raw.min, raw.max) else {
                return Err(format!(
                    "setting '{}': float setting must specify both min and max",
                    raw.path
                ));
            };
            if !min.is_finite() || !max.is_finite() || min > max {
                return Err(format!(
                    "setting '{}': invalid range min={min} max={max}",
                    raw.path
                ));
            }
            if *v < min || *v > max {
                return Err(format!(
                    "setting '{}': default {v} is outside [{min}, {max}]",
                    raw.path
                ));
            }
        }
        toml::Value::Boolean(_) => {
            if raw.min.is_some() || raw.max.is_some() || raw.options.is_some() {
                return Err(format!(
                    "setting '{}': boolean setting cannot declare min, max, or options",
                    raw.path
                ));
            }
        }
        toml::Value::String(s) => {
            if raw.min.is_some() || raw.max.is_some() {
                return Err(format!(
                    "setting '{}': string setting cannot declare min/max",
                    raw.path
                ));
            }
            if let Some(opts) = &raw.options {
                if opts.is_empty() {
                    return Err(format!("setting '{}': options must not be empty", raw.path));
                }
                let mut seen_opts = BTreeSet::new();
                for opt in opts {
                    if !seen_opts.insert(opt.as_str()) {
                        return Err(format!("setting '{}': duplicate option '{opt}'", raw.path));
                    }
                }
                if !opts.iter().any(|o| o == s) {
                    return Err(format!(
                        "setting '{}': default '{s}' is not in options {:?}",
                        raw.path, opts
                    ));
                }
            }
        }
        _ => {
            return Err(format!(
                "setting '{}': default must be int, float, bool, or string",
                raw.path
            ));
        }
    }

    Ok(Setting {
        path: raw.path,
        default: raw.default,
        label: raw.label,
        description: raw.description,
        level: raw.level,
        group: raw.group,
        min: raw.min,
        max: raw.max,
        options: raw.options,
        kind: raw.kind,
    })
}

/// Parses and validates a `settings.toml` definition.
pub fn parse(text: &str) -> Result<Vec<Setting>, String> {
    let raw: RawSettingsFile =
        toml::from_str(text).map_err(|e| format!("settings.toml parse error: {e}"))?;

    let mut out = Vec::with_capacity(raw.setting.len());
    let mut paths = BTreeSet::new();
    let mut panel_keys: BTreeMap<String, String> = BTreeMap::new();

    for entry in raw.setting {
        let setting = validate_setting(entry)?;
        if !paths.insert(setting.path.clone()) {
            return Err(format!("duplicate setting path '{}'", setting.path));
        }
        let key = setting.panel_key();
        if let Some(existing) = panel_keys.insert(key.clone(), setting.path.clone()) {
            return Err(format!(
                "panel key collision '{key}' between '{}' and '{}'",
                existing, setting.path
            ));
        }
        out.push(setting);
    }

    for setting in &out {
        let mut prefix = String::new();
        let parts: Vec<&str> = setting.path.split('.').collect();
        for seg in &parts[..parts.len().saturating_sub(1)] {
            if !prefix.is_empty() {
                prefix.push('.');
            }
            prefix.push_str(seg);
            if paths.contains(&prefix) {
                return Err(format!(
                    "setting path '{prefix}' is a prefix of '{}'",
                    setting.path
                ));
            }
        }
    }

    Ok(out)
}

fn insert_nested(table: &mut toml::Table, path: &str, value: toml::Value) {
    let mut parts = path.split('.');
    let mut cur = table;
    let Some(mut seg) = parts.next() else {
        return;
    };
    for next in parts {
        let entry = cur
            .entry(seg.to_owned())
            .or_insert_with(|| toml::Value::Table(toml::Table::new()));
        let Some(sub) = entry.as_table_mut() else {
            return;
        };
        cur = sub;
        seg = next;
    }
    cur.insert(seg.to_owned(), value);
}

fn lookup_nested<'a>(table: &'a toml::Table, path: &str) -> Option<&'a toml::Value> {
    let mut parts = path.split('.');
    let first = parts.next()?;
    let mut cur = table.get(first)?;
    for seg in parts {
        cur = cur.as_table()?.get(seg)?;
    }
    Some(cur)
}

/// Builds a nested `[game]` TOML table populated with every setting's default value.
pub fn defaults_table(settings: &[Setting]) -> toml::Table {
    let mut root = toml::Table::new();
    for s in settings {
        insert_nested(&mut root, &s.path, s.default.clone());
    }
    root
}

fn float_to_exact_i64(f: f64) -> Option<i64> {
    if !f.is_finite() || f.fract() != 0.0 {
        return None;
    }
    if f < (i64::MIN as f64) || f >= 9_223_372_036_854_775_808.0 {
        return None;
    }
    let i = f as i64;
    ((i as f64) == f).then_some(i)
}

fn normalise_value(setting: &Setting, val: &toml::Value) -> Result<toml::Value, String> {
    let name = format!("game.{}", setting.path);

    if setting.is_u64_text() {
        return match val {
            toml::Value::String(s) => {
                let trimmed = s.trim();
                if parse_u64_digits(trimmed).is_some() {
                    Ok(toml::Value::String(trimmed.to_owned()))
                } else {
                    Err(format!(
                        "{name}: expected unsigned 64-bit integer string, got '{s}'"
                    ))
                }
            }
            toml::Value::Integer(i) if *i >= 0 => Ok(toml::Value::String(i.to_string())),
            toml::Value::Integer(i) => {
                Err(format!("{name}: expected non-negative integer, got {i}"))
            }
            _ => Err(format!(
                "{name}: expected u64 digit string or non-negative integer"
            )),
        };
    }

    match &setting.default {
        toml::Value::Integer(_) => {
            let i = match val {
                toml::Value::Integer(i) => *i,
                toml::Value::Float(f) => float_to_exact_i64(*f).ok_or_else(|| {
                    format!("{name}: expected integer, got non-integer float {f}")
                })?,
                toml::Value::String(s) => {
                    let trimmed = s.trim();
                    if let Ok(i) = trimmed.parse::<i64>() {
                        i
                    } else if let Ok(f) = trimmed.parse::<f64>() {
                        float_to_exact_i64(f).ok_or_else(|| {
                            format!("{name}: expected integer, got fractional value '{s}'")
                        })?
                    } else {
                        return Err(format!("{name}: expected integer, got '{s}'"));
                    }
                }
                _ => return Err(format!("{name}: expected integer")),
            };
            let vf = i as f64;
            if let (Some(min), Some(max)) = (setting.min, setting.max)
                && (vf < min || vf > max)
            {
                return Err(format!("{name}: value {i} is outside [{min}, {max}]"));
            }
            Ok(toml::Value::Integer(i))
        }
        toml::Value::Float(_) => {
            let f = match val {
                toml::Value::Float(f) => *f,
                toml::Value::Integer(i) => *i as f64,
                toml::Value::String(s) => s
                    .trim()
                    .parse::<f64>()
                    .map_err(|_| format!("{name}: expected number, got '{s}'"))?,
                _ => return Err(format!("{name}: expected number")),
            };
            if !f.is_finite() {
                return Err(format!("{name}: value must be finite"));
            }
            if let (Some(min), Some(max)) = (setting.min, setting.max)
                && (f < min || f > max)
            {
                return Err(format!("{name}: value {f} is outside [{min}, {max}]"));
            }
            Ok(toml::Value::Float(f))
        }
        toml::Value::Boolean(_) => {
            let b = match val {
                toml::Value::Boolean(b) => *b,
                toml::Value::String(s) => match s.trim().to_ascii_lowercase().as_str() {
                    "true" => true,
                    "false" => false,
                    _ => return Err(format!("{name}: expected boolean, got '{s}'")),
                },
                _ => return Err(format!("{name}: expected boolean")),
            };
            Ok(toml::Value::Boolean(b))
        }
        toml::Value::String(_) => {
            let toml::Value::String(s) = val else {
                return Err(format!("{name}: expected string"));
            };
            if let Some(opts) = &setting.options
                && !opts.iter().any(|o| o == s)
            {
                return Err(format!(
                    "{name}: invalid value '{s}' (allowed: {})",
                    opts.join(", ")
                ));
            }
            Ok(toml::Value::String(s.clone()))
        }
        _ => Err(format!("{name}: unsupported setting default type")),
    }
}

fn collect_unknown(
    table: &toml::Table,
    prefix: &str,
    known_leaves: &BTreeSet<&str>,
    known_prefixes: &BTreeSet<String>,
    unknown: &mut Vec<String>,
) {
    let sorted: BTreeMap<&str, &toml::Value> = table.iter().map(|(k, v)| (k.as_str(), v)).collect();
    for (k, v) in sorted {
        let full = if prefix.is_empty() {
            k.to_owned()
        } else {
            format!("{prefix}.{k}")
        };
        if known_leaves.contains(full.as_str()) {
            continue;
        }
        if known_prefixes.contains(&full) {
            if let toml::Value::Table(sub) = v {
                collect_unknown(sub, &full, known_leaves, known_prefixes, unknown);
            }
            continue;
        }
        unknown.push(format!("game.{full}"));
    }
}

/// Validates and normalises a `[game]` table against `settings`, stripping unknown keys.
pub fn check(settings: &[Setting], game: &toml::Table) -> Result<Checked, String> {
    let mut known_leaves = BTreeSet::new();
    let mut known_prefixes = BTreeSet::new();
    for s in settings {
        known_leaves.insert(s.path.as_str());
        let mut prefix = String::new();
        let parts: Vec<&str> = s.path.split('.').collect();
        for seg in &parts[..parts.len().saturating_sub(1)] {
            if !prefix.is_empty() {
                prefix.push('.');
            }
            prefix.push_str(seg);
            known_prefixes.insert(prefix.clone());
        }
    }

    let mut unknown = Vec::new();
    collect_unknown(game, "", &known_leaves, &known_prefixes, &mut unknown);
    unknown.sort();

    let mut table = toml::Table::new();
    for s in settings {
        let Some(raw) = lookup_nested(game, &s.path) else {
            return Err(format!("game.{}: missing required setting", s.path));
        };
        let norm = normalise_value(s, raw)?;
        insert_nested(&mut table, &s.path, norm);
    }

    Ok(Checked { table, unknown })
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = r#"
[[setting]]
path = "assault.match_secs"
default = 600.0
min = 60.0
max = 3600.0
label = "Match duration (s)"
description = "Total match length in seconds."
level = "basic"
group = "Assault"

[[setting]]
path = "npc_patrols"
default = 4
min = 0
max = 32
label = "NPC patrols"
description = "Number of patrol ships."
level = "basic"
group = "NPC"

[[setting]]
path = "friendly_fire"
default = false
label = "Friendly fire"
description = "Allow teammates to damage each other."
level = "basic"
group = "Combat"

[[setting]]
path = "mode"
default = "Deathmatch"
options = ["Deathmatch", "TeamDeathmatch"]
label = "Game mode"
description = "Match scoring mode."
level = "basic"
group = "Match"

[[setting]]
path = "world_seed"
default = "9876543210987654321"
kind = "u64_text"
label = "World seed"
description = "64-bit unsigned terrain seed."
level = "basic"
group = "World"
"#;

    #[test]
    fn parse_empty_and_sample_settings() {
        assert!(parse("").unwrap().is_empty());

        let settings = parse(SAMPLE).unwrap();
        assert_eq!(settings.len(), 5);
        assert_eq!(settings[0].level, Level::Basic);
        assert_eq!(settings[0].panel_key(), "assault_match_secs");
        assert!(settings[4].is_u64_text());
    }

    #[test]
    fn parse_rejects_schema_violations() {
        // Duplicate path
        let dup = r#"
[[setting]]
path = "a"
default = true
label = "A"
description = "A"
level = "basic"
group = "G"
[[setting]]
path = "a"
default = false
label = "A2"
description = "A2"
level = "basic"
group = "G"
"#;
        assert!(parse(dup).unwrap_err().contains("duplicate"));

        // Prefix collision
        let prefix = r#"
[[setting]]
path = "a.b"
default = true
label = "AB"
description = "AB"
level = "basic"
group = "G"
[[setting]]
path = "a.b.c"
default = true
label = "ABC"
description = "ABC"
level = "basic"
group = "G"
"#;
        assert!(parse(prefix).unwrap_err().contains("prefix"));

        // Panel key collision (`a.b` vs `a_b`)
        let collision = r#"
[[setting]]
path = "a.b"
default = true
label = "AB"
description = "AB"
level = "basic"
group = "G"
[[setting]]
path = "a_b"
default = true
label = "A_B"
description = "A_B"
level = "basic"
group = "G"
"#;
        assert!(parse(collision).unwrap_err().contains("collision"));

        // Missing min/max on numeric setting
        let no_bounds = r#"
[[setting]]
path = "n"
default = 5
label = "N"
description = "N"
level = "basic"
group = "G"
"#;
        assert!(parse(no_bounds).unwrap_err().contains("min and max"));

        // Default out of range
        let out_of_range = r#"
[[setting]]
path = "n"
default = 100
min = 1
max = 10
label = "N"
description = "N"
level = "basic"
group = "G"
"#;
        assert!(parse(out_of_range).unwrap_err().contains("outside"));

        // Non-finite float
        let nan_float = r#"
[[setting]]
path = "f"
default = nan
min = 0.0
max = 10.0
label = "F"
description = "F"
level = "basic"
group = "G"
"#;
        assert!(parse(nan_float).unwrap_err().contains("finite"));

        // Default not in options
        let bad_opt = r#"
[[setting]]
path = "mode"
default = "CTF"
options = ["DM", "TDM"]
label = "Mode"
description = "Mode"
level = "basic"
group = "G"
"#;
        assert!(parse(bad_opt).unwrap_err().contains("not in options"));

        // Invalid u64_text
        let bad_u64 = r#"
[[setting]]
path = "seed"
default = "not-a-number"
kind = "u64_text"
label = "Seed"
description = "Seed"
level = "basic"
group = "G"
"#;
        assert!(parse(bad_u64).unwrap_err().contains("u64"));

        // Empty label/description/group
        let empty_label = r#"
[[setting]]
path = "x"
default = true
label = "   "
description = "Desc"
level = "basic"
group = "G"
"#;
        assert!(parse(empty_label).unwrap_err().contains("label"));
    }

    #[test]
    fn defaults_table_and_check_roundtrip() {
        let settings = parse(SAMPLE).unwrap();
        let defaults = defaults_table(&settings);
        let checked = check(&settings, &defaults).unwrap();
        assert_eq!(checked.table, defaults);
        assert!(checked.unknown.is_empty());
    }

    #[test]
    fn check_normalises_panel_types_and_strips_unknowns() {
        let settings = parse(SAMPLE).unwrap();
        let raw: toml::Table = toml::from_str(
            r#"
npc_patrols = "16"
friendly_fire = "true"
mode = "TeamDeathmatch"
world_seed = 42
stale_root = 1
[assault]
match_secs = 900
stale_nested = "old"
[unknown_section]
a = 1
b = 2
"#,
        )
        .unwrap();

        let checked = check(&settings, &raw).unwrap();
        assert_eq!(
            checked.unknown,
            vec![
                "game.assault.stale_nested",
                "game.stale_root",
                "game.unknown_section",
            ]
        );
        assert_eq!(
            checked.table.get("npc_patrols"),
            Some(&toml::Value::Integer(16))
        );
        assert_eq!(
            checked.table.get("friendly_fire"),
            Some(&toml::Value::Boolean(true))
        );
        assert_eq!(
            checked.table.get("world_seed"),
            Some(&toml::Value::String("42".to_owned()))
        );
        assert_eq!(
            checked
                .table
                .get("assault")
                .and_then(toml::Value::as_table)
                .and_then(|t| t.get("match_secs")),
            Some(&toml::Value::Float(900.0))
        );
        assert!(checked.table.get("stale_root").is_none());
        assert!(checked.table.get("unknown_section").is_none());

        // Whole float accepted for int setting
        let mut raw_whole_float = raw.clone();
        raw_whole_float.insert("npc_patrols".into(), toml::Value::Float(12.0));
        let checked2 = check(&settings, &raw_whole_float).unwrap();
        assert_eq!(
            checked2.table.get("npc_patrols"),
            Some(&toml::Value::Integer(12))
        );
    }

    #[test]
    fn check_rejects_missing_wrong_type_fractional_range_and_options() {
        let settings = parse(SAMPLE).unwrap();
        let base = defaults_table(&settings);

        // Missing key
        let mut missing = base.clone();
        missing.remove("npc_patrols");
        let err = check(&settings, &missing).unwrap_err();
        assert!(err.contains("game.npc_patrols"), "{err}");

        // Fractional float for int setting
        let mut frac = base.clone();
        frac.insert("npc_patrols".into(), toml::Value::Float(4.5));
        let err = check(&settings, &frac).unwrap_err();
        assert!(err.contains("game.npc_patrols"), "{err}");

        // Fractional string for int setting
        let mut frac_str = base.clone();
        frac_str.insert("npc_patrols".into(), toml::Value::String("4.5".into()));
        let err = check(&settings, &frac_str).unwrap_err();
        assert!(err.contains("game.npc_patrols"), "{err}");

        // Out of range
        let mut oor = base.clone();
        oor.insert("npc_patrols".into(), toml::Value::Integer(99));
        let err = check(&settings, &oor).unwrap_err();
        assert!(err.contains("game.npc_patrols"), "{err}");

        // Non-finite float
        let mut inf = base.clone();
        inf.get_mut("assault")
            .unwrap()
            .as_table_mut()
            .unwrap()
            .insert("match_secs".into(), toml::Value::Float(f64::INFINITY));
        let err = check(&settings, &inf).unwrap_err();
        assert!(err.contains("game.assault.match_secs"), "{err}");

        // Invalid option
        let mut bad_opt = base.clone();
        bad_opt.insert("mode".into(), toml::Value::String("Capture".into()));
        let err = check(&settings, &bad_opt).unwrap_err();
        assert!(err.contains("game.mode"), "{err}");

        // Negative int for u64_text
        let mut neg_seed = base.clone();
        neg_seed.insert("world_seed".into(), toml::Value::Integer(-1));
        let err = check(&settings, &neg_seed).unwrap_err();
        assert!(err.contains("game.world_seed"), "{err}");
    }
}
