//! Typed, genre-independent configuration schema and atomic revision-checked live patching.
//!
//! Determinism: uses `BTreeMap` / `BTreeSet` everywhere so patch validation, ordering and
//! snapshots are identical across server and replayer.

pub mod settings;

use std::collections::BTreeMap;

use serde::{Deserialize, Serialize};
use thiserror::Error;

/// Separates configuration editors from gameplay clients.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum Role {
    Player,
    Editor,
}

/// Multi-tenant scope binding an editor credential to one account/project/environment/session.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct EditorScope {
    pub account: String,
    pub project: String,
    pub environment: String,
    pub session: String,
}

/// Immutable audit record of an accepted configuration change.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct AuditEntry {
    pub actor: String,
    pub scope: Option<EditorScope>,
    pub patch_id: u64,
    pub revision: u64,
    pub effective_tick: u32,
    pub changed_keys: Vec<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum ValueKind {
    Bool,
    Int,
    Float,
    String,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub enum Value {
    Bool(bool),
    Int(i64),
    Float(f64),
    String(String),
}

impl Value {
    pub fn kind(&self) -> ValueKind {
        match self {
            Self::Bool(_) => ValueKind::Bool,
            Self::Int(_) => ValueKind::Int,
            Self::Float(_) => ValueKind::Float,
            Self::String(_) => ValueKind::String,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub enum Range {
    Int { min: i64, max: i64 },
    Float { min: f64, max: f64 },
    OneOf(Vec<String>),
}

/// Current runtime compatibility identifier embedded in exported configuration snapshots.
pub const RUNTIME_VERSION: &str = env!("CARGO_PKG_VERSION");

/// Defines how live tuning changes transition already-active entities (movement, HP, ammo, etc.).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum TransitionPolicy {
    /// Applies immediately on `effective_tick` to all entities.
    #[default]
    Immediate,
    /// Clamps active entity values into the new `[0, new_max]` bounds without killing/resetting.
    ClampActive,
    /// Preserves active entities and applies only to newly spawned/respawned entities.
    NextSpawn,
}

/// Applies `TransitionPolicy` to an active scalar value (e.g., speed cap, health, shield, ammo).
pub fn apply_transition_f32(current: f32, new_limit: f32, policy: TransitionPolicy) -> f32 {
    match policy {
        TransitionPolicy::Immediate => new_limit,
        TransitionPolicy::ClampActive => current.min(new_limit.max(0.0)),
        TransitionPolicy::NextSpawn => current,
    }
}

/// Accepted revision event queued for broadcast to all affected clients.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct PublishedRevision {
    pub revision: u64,
    pub effective_tick: u32,
    pub changes: BTreeMap<String, Value>,
}

/// Immutable production configuration promoted from a server-confirmed snapshot.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct PromotedConfig {
    pub label: String,
    pub snapshot: ConfigSnapshot,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct FieldSpec {
    pub key: String,
    pub label: String,
    pub unit: Option<String>,
    pub default: Value,
    pub range: Option<Range>,
    #[serde(default)]
    pub transition: TransitionPolicy,
}

impl FieldSpec {
    pub fn validate(&self, value: &Value) -> Result<(), ConfigError> {
        let expected = self.default.kind();
        let actual = value.kind();
        if expected != actual {
            return Err(ConfigError::TypeMismatch {
                key: self.key.clone(),
                expected,
                actual,
            });
        }
        if let Value::Float(v) = value
            && !v.is_finite()
        {
            return Err(ConfigError::OutOfRange {
                key: self.key.clone(),
                detail: "value must be finite".into(),
            });
        }
        let Some(range) = &self.range else {
            return Ok(());
        };
        match (value, range) {
            (Value::Int(v), Range::Int { min, max }) if *v >= *min && *v <= *max => Ok(()),
            (Value::Int(v), Range::Int { min, max }) => Err(ConfigError::OutOfRange {
                key: self.key.clone(),
                detail: format!("{v} not in [{min}, {max}]"),
            }),
            (Value::Float(v), Range::Float { min, max }) if *v >= *min && *v <= *max => Ok(()),
            (Value::Float(v), Range::Float { min, max }) => Err(ConfigError::OutOfRange {
                key: self.key.clone(),
                detail: format!("{v} not in [{min}, {max}]"),
            }),
            (Value::String(v), Range::OneOf(allowed)) if allowed.contains(v) => Ok(()),
            (Value::String(v), Range::OneOf(allowed)) => Err(ConfigError::OutOfRange {
                key: self.key.clone(),
                detail: format!("{v:?} not in {allowed:?}"),
            }),
            _ => Err(ConfigError::OutOfRange {
                key: self.key.clone(),
                detail: "range does not match field type".into(),
            }),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Schema {
    pub name: String,
    pub version: u16,
    pub fields: BTreeMap<String, FieldSpec>,
}

impl Schema {
    pub fn validate_defaults(&self) -> Result<(), ConfigError> {
        for spec in self.fields.values() {
            spec.validate(&spec.default)?;
        }
        Ok(())
    }

    pub fn defaults(&self) -> BTreeMap<String, Value> {
        self.fields
            .iter()
            .map(|(k, spec)| (k.clone(), spec.default.clone()))
            .collect()
    }

    /// Generates a deterministic Markdown reference table from the versioned schema.
    pub fn render_markdown(&self) -> String {
        use std::fmt::Write;
        let mut out = String::new();
        let _ = writeln!(
            out,
            "### Schema `{}` (v{}, runtime `{}`)\n",
            self.name, self.version, RUNTIME_VERSION
        );
        out.push_str("| Key | Label | Type | Unit | Default | Range | Transition |\n");
        out.push_str("|---|---|---|---|---|---|---|\n");
        for spec in self.fields.values() {
            let kind = match spec.default.kind() {
                ValueKind::Bool => "bool",
                ValueKind::Int => "int",
                ValueKind::Float => "float",
                ValueKind::String => "string",
            };
            let unit = spec.unit.as_deref().unwrap_or("-");
            let default = match &spec.default {
                Value::Bool(v) => v.to_string(),
                Value::Int(v) => v.to_string(),
                Value::Float(v) => format!("{v}"),
                Value::String(v) => format!("`{v}`"),
            };
            let range = match &spec.range {
                None => "-".into(),
                Some(Range::Int { min, max }) => format!("[{min}, {max}]"),
                Some(Range::Float { min, max }) => format!("[{min}, {max}]"),
                Some(Range::OneOf(vals)) => vals.join(", "),
            };
            let transition = match spec.transition {
                TransitionPolicy::Immediate => "Immediate",
                TransitionPolicy::ClampActive => "ClampActive",
                TransitionPolicy::NextSpawn => "NextSpawn",
            };
            let _ = writeln!(
                out,
                "| `{}` | {} | {} | {} | {} | {} | {} |",
                spec.key, spec.label, kind, unit, default, range, transition
            );
        }
        out
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ConfigPatch {
    pub patch_id: u64,
    pub expected_revision: u64,
    pub effective_tick: u32,
    pub changes: BTreeMap<String, Value>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct PatchReceipt {
    pub patch_id: u64,
    pub revision: u64,
    pub effective_tick: u32,
    pub deduplicated: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ConfigSnapshot {
    pub schema_name: String,
    pub schema_version: u16,
    #[serde(default = "default_runtime_version")]
    pub runtime_version: String,
    pub revision: u64,
    pub tick: u32,
    pub values: BTreeMap<String, Value>,
}

fn default_runtime_version() -> String {
    RUNTIME_VERSION.to_owned()
}

impl ConfigSnapshot {
    /// Serializes the server-confirmed snapshot (including defaults) as reproducible TOML.
    pub fn export_toml(&self) -> Result<String, ConfigError> {
        toml::to_string_pretty(self).map_err(|e| ConfigError::Serialization(e.to_string()))
    }

    /// Parses a previously exported TOML snapshot.
    pub fn from_toml(raw: &str) -> Result<Self, ConfigError> {
        toml::from_str(raw).map_err(|e| ConfigError::Serialization(e.to_string()))
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Error)]
pub enum ConfigError {
    #[error("editor role required to modify configuration")]
    Unauthorized,
    #[error("editor scope does not match target instance scope")]
    ScopeMismatch,
    #[error("configuration is sealed for immutable production")]
    ProductionSealed,
    #[error("patch contains no changes")]
    EmptyPatch,
    #[error("stale revision: expected {expected}, current is {current}")]
    StaleRevision { expected: u64, current: u64 },
    #[error("unknown config key: {0}")]
    UnknownKey(String),
    #[error("type mismatch for {key}: expected {expected:?}, got {actual:?}")]
    TypeMismatch {
        key: String,
        expected: ValueKind,
        actual: ValueKind,
    },
    #[error("out of range for {key}: {detail}")]
    OutOfRange { key: String, detail: String },
    #[error("effective tick {effective_tick} is behind current tick {current_tick}")]
    InvalidEffectiveTick {
        effective_tick: u32,
        current_tick: u32,
    },
    #[error("incompatible snapshot: {0}")]
    IncompatibleSnapshot(String),
    #[error("snapshot serialization error: {0}")]
    Serialization(String),
}

/// Authoritative configuration store with optimistic revision checks, deduplication,
/// ordered tick-scheduled application, scoped editor authorization and audit trail.
pub struct ConfigStore {
    schema: Schema,
    scope: Option<EditorScope>,
    revision: u64,
    values: BTreeMap<String, Value>,
    receipts: BTreeMap<u64, PatchReceipt>,
    /// Queued patches ordered deterministically by `(effective_tick, patch_id)`.
    pending: BTreeMap<(u32, u64), (u64, BTreeMap<String, Value>)>,
    published: Vec<PublishedRevision>,
    audit_log: Vec<AuditEntry>,
    sealed: bool,
}

impl ConfigStore {
    pub fn new(schema: Schema) -> Result<Self, ConfigError> {
        schema.validate_defaults()?;
        let values = schema.defaults();
        Ok(Self {
            schema,
            scope: None,
            revision: 0,
            values,
            receipts: BTreeMap::new(),
            pending: BTreeMap::new(),
            published: Vec::new(),
            audit_log: Vec::new(),
            sealed: false,
        })
    }

    /// Restores a fresh `ConfigStore` from an exported snapshot, validating schema & runtime
    /// compatibility and preserving schema defaults for any omitted keys.
    pub fn restore_snapshot(
        schema: Schema,
        snapshot: &ConfigSnapshot,
        expected_runtime: &str,
    ) -> Result<Self, ConfigError> {
        if snapshot.schema_name != schema.name || snapshot.schema_version != schema.version {
            return Err(ConfigError::IncompatibleSnapshot(format!(
                "schema {} v{} does not match expected {} v{}",
                snapshot.schema_name, snapshot.schema_version, schema.name, schema.version
            )));
        }
        if snapshot.runtime_version != expected_runtime {
            return Err(ConfigError::IncompatibleSnapshot(format!(
                "runtime {} does not match expected {expected_runtime}",
                snapshot.runtime_version
            )));
        }
        let mut store = Self::new(schema)?;
        for (key, value) in &snapshot.values {
            let spec = store
                .schema
                .fields
                .get(key)
                .ok_or_else(|| ConfigError::UnknownKey(key.clone()))?;
            spec.validate(value)?;
            store.values.insert(key.clone(), value.clone());
        }
        store.revision = snapshot.revision;
        Ok(store)
    }

    /// Explicitly promotes the effective configuration to an immutable production artifact
    /// and seals this store against further live patches.
    pub fn promote_production(&mut self, label: impl Into<String>, tick: u32) -> PromotedConfig {
        self.sealed = true;
        PromotedConfig {
            label: label.into(),
            snapshot: self.snapshot(tick),
        }
    }

    pub fn is_sealed(&self) -> bool {
        self.sealed
    }

    /// Drains accepted revisions that took effect and should be broadcast to affected clients.
    pub fn drain_published_revisions(&mut self) -> Vec<PublishedRevision> {
        std::mem::take(&mut self.published)
    }

    pub fn with_scope(mut self, scope: EditorScope) -> Self {
        self.scope = Some(scope);
        self
    }

    pub fn audit_log(&self) -> &[AuditEntry] {
        &self.audit_log
    }

    /// Scoped + audited variant enforcing `EditorScope` match before applying the patch.
    pub fn apply_patch_scoped(
        &mut self,
        role: Role,
        actor: &str,
        scope: &EditorScope,
        current_tick: u32,
        patch: ConfigPatch,
    ) -> Result<PatchReceipt, ConfigError> {
        if role != Role::Editor {
            return Err(ConfigError::Unauthorized);
        }
        if self
            .scope
            .as_ref()
            .is_some_and(|expected| expected != scope)
        {
            return Err(ConfigError::ScopeMismatch);
        }
        let changed_keys: Vec<String> = patch.changes.keys().cloned().collect();
        let receipt = self.apply_patch(role, current_tick, patch)?;
        if !receipt.deduplicated {
            self.audit_log.push(AuditEntry {
                actor: actor.to_owned(),
                scope: Some(scope.clone()),
                patch_id: receipt.patch_id,
                revision: receipt.revision,
                effective_tick: receipt.effective_tick,
                changed_keys,
            });
        }
        Ok(receipt)
    }

    pub fn schema(&self) -> &Schema {
        &self.schema
    }

    pub fn revision(&self) -> u64 {
        self.revision
    }

    pub fn get(&self, key: &str) -> Option<&Value> {
        self.values.get(key)
    }

    /// Validates and commits a patch atomically. On any error, state and revision are untouched.
    pub fn apply_patch(
        &mut self,
        role: Role,
        current_tick: u32,
        patch: ConfigPatch,
    ) -> Result<PatchReceipt, ConfigError> {
        if role != Role::Editor {
            return Err(ConfigError::Unauthorized);
        }
        if self.sealed {
            return Err(ConfigError::ProductionSealed);
        }
        if let Some(prev) = self.receipts.get(&patch.patch_id) {
            return Ok(PatchReceipt {
                deduplicated: true,
                ..prev.clone()
            });
        }
        if patch.changes.is_empty() {
            return Err(ConfigError::EmptyPatch);
        }
        if patch.expected_revision != self.revision {
            return Err(ConfigError::StaleRevision {
                expected: patch.expected_revision,
                current: self.revision,
            });
        }
        if patch.effective_tick < current_tick {
            return Err(ConfigError::InvalidEffectiveTick {
                effective_tick: patch.effective_tick,
                current_tick,
            });
        }
        // Validate every field before mutating any state (atomic all-or-nothing).
        for (key, value) in &patch.changes {
            let spec = self
                .schema
                .fields
                .get(key)
                .ok_or_else(|| ConfigError::UnknownKey(key.clone()))?;
            spec.validate(value)?;
        }

        self.revision += 1;
        if patch.effective_tick == current_tick {
            self.values.extend(patch.changes.clone());
            self.published.push(PublishedRevision {
                revision: self.revision,
                effective_tick: patch.effective_tick,
                changes: patch.changes,
            });
        } else {
            self.pending.insert(
                (patch.effective_tick, patch.patch_id),
                (self.revision, patch.changes),
            );
        }
        let receipt = PatchReceipt {
            patch_id: patch.patch_id,
            revision: self.revision,
            effective_tick: patch.effective_tick,
            deduplicated: false,
        };
        self.receipts.insert(patch.patch_id, receipt.clone());
        Ok(receipt)
    }

    /// Applies all scheduled patches with `effective_tick <= tick` in deterministic order.
    pub fn advance_to_tick(&mut self, tick: u32) -> usize {
        let ready_keys: Vec<(u32, u64)> = self
            .pending
            .keys()
            .copied()
            .take_while(|(effective, _)| *effective <= tick)
            .collect();
        let count = ready_keys.len();
        for key in ready_keys {
            if let Some((revision, changes)) = self.pending.remove(&key) {
                self.values.extend(changes.clone());
                self.published.push(PublishedRevision {
                    revision,
                    effective_tick: key.0,
                    changes,
                });
            }
        }
        count
    }

    pub fn snapshot(&self, tick: u32) -> ConfigSnapshot {
        ConfigSnapshot {
            schema_name: self.schema.name.clone(),
            schema_version: self.schema.version,
            runtime_version: RUNTIME_VERSION.to_owned(),
            revision: self.revision,
            tick,
            values: self.values.clone(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn space_mmo_schema() -> Schema {
        let mut fields = BTreeMap::new();
        fields.insert(
            "ship.max_speed".into(),
            FieldSpec {
                key: "ship.max_speed".into(),
                label: "Ship max speed".into(),
                unit: Some("m/s".into()),
                default: Value::Float(250.0),
                range: Some(Range::Float {
                    min: 50.0,
                    max: 2000.0,
                }),
                transition: TransitionPolicy::ClampActive,
            },
        );
        fields.insert(
            "sector.max_players".into(),
            FieldSpec {
                key: "sector.max_players".into(),
                label: "Max players per sector".into(),
                unit: Some("players".into()),
                default: Value::Int(300),
                range: Some(Range::Int { min: 1, max: 1000 }),
                transition: TransitionPolicy::NextSpawn,
            },
        );
        fields.insert(
            "combat.friendly_fire".into(),
            FieldSpec {
                key: "combat.friendly_fire".into(),
                label: "Friendly fire".into(),
                unit: None,
                default: Value::Bool(false),
                range: None,
                transition: TransitionPolicy::Immediate,
            },
        );
        Schema {
            name: "space-mmo".into(),
            version: 1,
            fields,
        }
    }

    #[test]
    fn player_cannot_patch_and_state_stays_unchanged() {
        let mut store = ConfigStore::new(space_mmo_schema()).unwrap();
        let patch = ConfigPatch {
            patch_id: 1,
            expected_revision: 0,
            effective_tick: 10,
            changes: BTreeMap::from([("combat.friendly_fire".into(), Value::Bool(true))]),
        };
        assert_eq!(
            store.apply_patch(Role::Player, 10, patch),
            Err(ConfigError::Unauthorized)
        );
        assert_eq!(store.revision(), 0);
        assert_eq!(store.get("combat.friendly_fire"), Some(&Value::Bool(false)));
    }

    #[test]
    fn invalid_or_stale_patch_is_atomic_and_leaves_state_unchanged() {
        let mut store = ConfigStore::new(space_mmo_schema()).unwrap();

        // One valid key + one out-of-range key → neither may be applied.
        let bad_range = ConfigPatch {
            patch_id: 1,
            expected_revision: 0,
            effective_tick: 5,
            changes: BTreeMap::from([
                ("combat.friendly_fire".into(), Value::Bool(true)),
                ("ship.max_speed".into(), Value::Float(99_999.0)),
            ]),
        };
        assert!(matches!(
            store.apply_patch(Role::Editor, 5, bad_range),
            Err(ConfigError::OutOfRange { .. })
        ));
        assert_eq!(store.revision(), 0);
        assert_eq!(store.get("combat.friendly_fire"), Some(&Value::Bool(false)));

        // NaN float rejected.
        let nan_patch = ConfigPatch {
            patch_id: 2,
            expected_revision: 0,
            effective_tick: 5,
            changes: BTreeMap::from([("ship.max_speed".into(), Value::Float(f64::NAN))]),
        };
        assert!(matches!(
            store.apply_patch(Role::Editor, 5, nan_patch),
            Err(ConfigError::OutOfRange { .. })
        ));

        // Stale revision rejected.
        let stale = ConfigPatch {
            patch_id: 3,
            expected_revision: 99,
            effective_tick: 5,
            changes: BTreeMap::from([("combat.friendly_fire".into(), Value::Bool(true))]),
        };
        assert_eq!(
            store.apply_patch(Role::Editor, 5, stale),
            Err(ConfigError::StaleRevision {
                expected: 99,
                current: 0,
            })
        );

        // Past effective_tick rejected.
        let past = ConfigPatch {
            patch_id: 4,
            expected_revision: 0,
            effective_tick: 4,
            changes: BTreeMap::from([("combat.friendly_fire".into(), Value::Bool(true))]),
        };
        assert_eq!(
            store.apply_patch(Role::Editor, 5, past),
            Err(ConfigError::InvalidEffectiveTick {
                effective_tick: 4,
                current_tick: 5,
            })
        );
    }

    #[test]
    fn deduplication_effective_tick_ordering_and_resync_snapshot() {
        let mut store = ConfigStore::new(space_mmo_schema()).unwrap();

        let p1 = ConfigPatch {
            patch_id: 10,
            expected_revision: 0,
            effective_tick: 20,
            changes: BTreeMap::from([("ship.max_speed".into(), Value::Float(400.0))]),
        };
        let r1 = store.apply_patch(Role::Editor, 10, p1.clone()).unwrap();
        assert_eq!(r1.revision, 1);
        assert!(!r1.deduplicated);

        // Re-sending the same patch_id is idempotent even though revision advanced.
        let r1_dup = store.apply_patch(Role::Editor, 10, p1).unwrap();
        assert!(r1_dup.deduplicated);
        assert_eq!(r1_dup.revision, 1);

        // Scheduled for tick 20, so at tick 15 value is still default.
        assert_eq!(store.advance_to_tick(15), 0);
        assert_eq!(store.get("ship.max_speed"), Some(&Value::Float(250.0)));

        // At tick 20, scheduled patch takes effect and appears in resync snapshot.
        assert_eq!(store.advance_to_tick(20), 1);
        assert_eq!(store.get("ship.max_speed"), Some(&Value::Float(400.0)));
        let snap = store.snapshot(20);
        assert_eq!(snap.revision, 1);
        assert_eq!(snap.tick, 20);
        assert_eq!(
            snap.values.get("ship.max_speed"),
            Some(&Value::Float(400.0))
        );
    }

    #[test]
    fn scoped_editor_access_rejects_wrong_scope_and_audits_accepted_changes() {
        let scope = EditorScope {
            account: "acct-1".into(),
            project: "space-mmo".into(),
            environment: "prod".into(),
            session: "sector-alpha".into(),
        };
        let mut store = ConfigStore::new(space_mmo_schema())
            .unwrap()
            .with_scope(scope.clone());

        let wrong_scope = EditorScope {
            environment: "staging".into(),
            ..scope.clone()
        };
        let patch = ConfigPatch {
            patch_id: 1,
            expected_revision: 0,
            effective_tick: 1,
            changes: BTreeMap::from([("combat.friendly_fire".into(), Value::Bool(true))]),
        };
        assert_eq!(
            store.apply_patch_scoped(Role::Editor, "alice", &wrong_scope, 1, patch.clone()),
            Err(ConfigError::ScopeMismatch)
        );
        assert!(store.audit_log().is_empty());

        let receipt = store
            .apply_patch_scoped(Role::Editor, "alice", &scope, 1, patch)
            .unwrap();
        assert_eq!(receipt.revision, 1);
        assert_eq!(store.audit_log().len(), 1);
        assert_eq!(store.audit_log()[0].actor, "alice");
        assert_eq!(
            store.audit_log()[0].changed_keys,
            vec!["combat.friendly_fire"]
        );
    }

    #[test]
    fn snapshot_export_restore_broadcast_and_immutable_production_promotion() {
        let mut store = ConfigStore::new(space_mmo_schema()).unwrap();
        let patch = ConfigPatch {
            patch_id: 42,
            expected_revision: 0,
            effective_tick: 15,
            changes: BTreeMap::from([("ship.max_speed".into(), Value::Float(600.0))]),
        };
        store.apply_patch(Role::Editor, 10, patch).unwrap();
        assert!(store.drain_published_revisions().is_empty());

        assert_eq!(store.advance_to_tick(15), 1);
        let published = store.drain_published_revisions();
        assert_eq!(published.len(), 1);
        assert_eq!(published[0].revision, 1);
        assert_eq!(published[0].effective_tick, 15);

        // Export to TOML and restore into a fresh session, reproducing all values including defaults.
        let exported = store.snapshot(15).export_toml().unwrap();
        let parsed = ConfigSnapshot::from_toml(&exported).unwrap();
        let restored =
            ConfigStore::restore_snapshot(space_mmo_schema(), &parsed, RUNTIME_VERSION).unwrap();
        assert_eq!(restored.revision(), 1);
        assert_eq!(restored.get("ship.max_speed"), Some(&Value::Float(600.0)));
        assert_eq!(restored.get("sector.max_players"), Some(&Value::Int(300)));

        // Incompatible runtime rejected.
        assert!(matches!(
            ConfigStore::restore_snapshot(space_mmo_schema(), &parsed, "9.9.9"),
            Err(ConfigError::IncompatibleSnapshot(_))
        ));

        // Transition policy helper clamps active entity state without killing/resetting.
        assert_eq!(
            apply_transition_f32(400.0, 250.0, TransitionPolicy::ClampActive),
            250.0
        );
        assert_eq!(
            apply_transition_f32(100.0, 250.0, TransitionPolicy::NextSpawn),
            100.0
        );

        // Promoting to production seals the store against further live mutations.
        let promoted = store.promote_production("prod-v1", 20);
        assert_eq!(promoted.label, "prod-v1");
        assert!(store.is_sealed());
        let after = ConfigPatch {
            patch_id: 43,
            expected_revision: 1,
            effective_tick: 20,
            changes: BTreeMap::from([("combat.friendly_fire".into(), Value::Bool(true))]),
        };
        assert_eq!(
            store.apply_patch(Role::Editor, 20, after),
            Err(ConfigError::ProductionSealed)
        );
    }

    #[test]
    fn schema_renders_versioned_markdown_reference() {
        let md = space_mmo_schema().render_markdown();
        assert!(md.contains("Schema `space-mmo` (v1, runtime `0.1.0`)"));
        assert!(md.contains(
            "| `ship.max_speed` | Ship max speed | float | m/s | 250 | [50, 2000] | ClampActive |"
        ));
        assert!(md.contains(
            "| `combat.friendly_fire` | Friendly fire | bool | - | false | - | Immediate |"
        ));
    }
}
