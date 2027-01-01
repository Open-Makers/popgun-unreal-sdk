//! Deterministic Arena-FPS ruleset (`Open-Makers/game-server-engines#27`).
//!
//! Features:
//! - Grounded 3D FPS movement: walking, sprinting, jumping, gravity, air control,
//!   and capsule-vs-AABB level collisions.
//! - Hitscan weapons with bounded lag-compensation hitbox rewind (head + torso)
//!   supporting tick rates up to 128 Hz.
//! - Health, armor absorption, Deathmatch (DM) and Team Deathmatch (TDM) scoring,
//!   and Godot TOML FPS map import/validation.
//! - Zero server-only dependencies (`tokio`, `sqlx`) so this crate is shared with Godot.

pub mod pgmap;

use std::collections::{BTreeMap, VecDeque};
use std::sync::Arc;

use glam::{Quat, Vec2, Vec3};
use serde::{Deserialize, Serialize};
use sim::{
    Entity, EntityId, FieldWriter, GameRules, JoinData, MapData, PlayerId, Replication, Schema,
    StepCtx, Wire, World,
};
use thiserror::Error;

pub use pgmap::{MapGeometry, PgMap, PgMapError, TriggerVolume};

/// Embedded settings schema, defaults, and panel metadata for `FpsConfig`.
pub const SETTINGS_TOML: &str = include_str!("../settings.toml");

pub const BTN_FIRE: u8 = 1 << 0;
pub const BTN_JUMP: u8 = 1 << 1;
pub const BTN_SPRINT: u8 = 1 << 2;
pub const BTN_CROUCH: u8 = 1 << 3;

pub const CHARACTER_COUNT: u8 = 6;

/// Deterministic fixed pellet offsets `(right_rad, up_rad)` for Blunderbuss spread.
const BLUNDERBUSS_PELLETS: [(f32, f32); 6] = [
    (0.0, 0.0),
    (0.055, 0.015),
    (-0.055, 0.015),
    (0.032, -0.045),
    (-0.032, -0.045),
    (0.0, 0.058),
];

/// Horizontal cleave rays (yaw offset in radians) for Cutlass melee swings.
const CUTLASS_RAYS: [f32; 3] = [-0.14, 0.0, 0.14];

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[repr(u8)]
pub enum WeaponKind {
    #[default]
    Flintlock = 0,
    Cutlass = 1,
    Blunderbuss = 2,
}

impl WeaponKind {
    pub fn from_u8(v: u8) -> Self {
        match v {
            1 => Self::Cutlass,
            2 => Self::Blunderbuss,
            _ => Self::Flintlock,
        }
    }

    pub fn range(self) -> f32 {
        match self {
            Self::Flintlock => 110.0,
            Self::Cutlass => 3.2,
            Self::Blunderbuss => 24.0,
        }
    }

    pub fn damage(self) -> f32 {
        match self {
            Self::Flintlock => 58.0,
            Self::Cutlass => 48.0,
            Self::Blunderbuss => 18.0,
        }
    }

    pub fn headshot_multiplier(self) -> f32 {
        match self {
            Self::Flintlock => 2.0,
            Self::Cutlass => 1.0,
            Self::Blunderbuss => 1.5,
        }
    }

    pub fn cooldown_secs(self) -> f32 {
        match self {
            Self::Flintlock => 1.35,
            Self::Cutlass => 0.55,
            Self::Blunderbuss => 1.80,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bitcode::Encode, bitcode::Decode)]
pub struct FpsInput {
    /// Forward/back movement axis (`-127..=127`).
    pub move_forward: i8,
    /// Strafe right/left movement axis (`-127..=127`).
    pub move_right: i8,
    /// Yaw angle in milliradians (`0..=6283`).
    pub yaw_mrad: i16,
    /// Pitch angle in milliradians (`-1550..=1550`).
    pub pitch_mrad: i16,
    pub buttons: u8,
    /// Client-observed server tick for bounded lag-compensation rewind (`None` = current tick).
    pub client_tick: Option<u32>,
    /// Weapon selection: `0` = keep current (safe on packet-loss default), `1..=3` = `WeaponKind + 1`.
    pub weapon: u8,
    /// Pirate character selection: `0` = keep current, `1..=6` = `character_id + 1`.
    pub character: u8,
}

impl Wire for FpsInput {}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum GameMode {
    Deathmatch,
    TeamDeathmatch,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum HitZone {
    Head,
    Torso,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum FpsEvent {
    ShotFired {
        shooter: PlayerId,
    },
    Hit {
        attacker: PlayerId,
        victim: PlayerId,
        zone: HitZone,
        damage: f32,
    },
    Eliminated {
        attacker: PlayerId,
        victim: PlayerId,
        zone: HitZone,
    },
    Respawned {
        player: PlayerId,
        position: Vec3,
    },
}

impl Wire for FpsEvent {}

impl std::fmt::Display for FpsEvent {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Aabb {
    pub min: [f32; 3],
    pub max: [f32; 3],
}

impl Aabb {
    pub fn new(min: Vec3, max: Vec3) -> Self {
        Self {
            min: min.to_array(),
            max: max.to_array(),
        }
    }

    fn min_vec(&self) -> Vec3 {
        Vec3::from_array(self.min)
    }

    fn max_vec(&self) -> Vec3 {
        Vec3::from_array(self.max)
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize, bitcode::Encode, bitcode::Decode)]
#[serde(deny_unknown_fields)]
pub struct SpawnPoint {
    pub position: [f32; 3],
    /// `0` = any / DM, `1` = team A, `2` = team B.
    pub team: u8,
}

/// Godot-exported FPS arena map (floor plane `y = 0`, solid AABB geometry, spawn points).
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct FpsMap {
    pub name: String,
    pub half_extent: f32,
    pub obstacles: Vec<Aabb>,
    pub spawns: Vec<SpawnPoint>,
}

#[derive(Debug, Error)]
pub enum FpsMapError {
    #[error("invalid fps map TOML: {0}")]
    Parse(#[from] toml::de::Error),
    #[error("fps map '{0}' must define at least one spawn point")]
    NoSpawns(String),
    #[error("invalid half_extent in fps map: must be finite and > 0 (got {0})")]
    InvalidHalfExtent(f32),
    #[error("invalid AABB in fps map: coordinates must be finite and min <= max on every axis")]
    InvalidAabb,
    #[error("invalid spawn point in fps map: coordinates must be finite")]
    InvalidSpawn,
}

fn canonical_f32_bits(v: f32) -> u32 {
    if v == 0.0 {
        0.0_f32.to_bits()
    } else {
        v.to_bits()
    }
}

impl FpsMap {
    pub fn validate(&self) -> Result<(), FpsMapError> {
        if !self.half_extent.is_finite() || self.half_extent <= 0.0 {
            return Err(FpsMapError::InvalidHalfExtent(self.half_extent));
        }
        if self.spawns.is_empty() {
            return Err(FpsMapError::NoSpawns(self.name.clone()));
        }
        for s in &self.spawns {
            if !s.position.iter().all(|v| v.is_finite()) {
                return Err(FpsMapError::InvalidSpawn);
            }
        }
        for b in &self.obstacles {
            if !b.min.iter().chain(&b.max).all(|v| v.is_finite())
                || b.min[0] > b.max[0]
                || b.min[1] > b.max[1]
                || b.min[2] > b.max[2]
            {
                return Err(FpsMapError::InvalidAabb);
            }
        }
        Ok(())
    }

    pub fn from_toml(src: &str) -> Result<Self, FpsMapError> {
        let map: Self = toml::from_str(src)?;
        map.validate()?;
        Ok(map)
    }

    /// Deterministic 64-bit FNV-1a hash of map metadata, obstacle geometry, and spawn points.
    pub fn content_hash(&self) -> u64 {
        const OFFSET_BASIS: u64 = 0xcbf2_9ce4_8422_2325;
        const PRIME: u64 = 0x0000_0100_0000_01b3;

        let mut h = OFFSET_BASIS;
        let mut feed = |bytes: &[u8]| {
            for &b in bytes {
                h ^= u64::from(b);
                h = h.wrapping_mul(PRIME);
            }
        };

        feed(&(self.name.len() as u64).to_le_bytes());
        feed(self.name.as_bytes());
        feed(&canonical_f32_bits(self.half_extent).to_le_bytes());
        feed(&(self.obstacles.len() as u64).to_le_bytes());
        for b in &self.obstacles {
            for v in b.min.iter().chain(&b.max) {
                feed(&canonical_f32_bits(*v).to_le_bytes());
            }
        }
        feed(&(self.spawns.len() as u64).to_le_bytes());
        for s in &self.spawns {
            for v in &s.position {
                feed(&canonical_f32_bits(*v).to_le_bytes());
            }
            feed(&[s.team]);
        }
        h
    }

    #[cfg(any(test, feature = "test-support"))]
    pub fn test_fixture() -> Self {
        Self::from_toml(include_str!("../../../maps/arena.toml"))
            .expect("maps/arena.toml test fixture must parse and validate")
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FpsConfig {
    pub mode: GameMode,
    pub friendly_fire: bool,
    pub walk_speed: f32,
    pub sprint_speed: f32,
    pub crouch_speed: f32,
    pub air_control: f32,
    pub jump_velocity: f32,
    pub gravity: f32,
    pub capsule_radius: f32,
    pub capsule_height: f32,
    pub crouch_capsule_height: f32,
    pub eye_height: f32,
    pub crouch_eye_height: f32,
    pub max_health: f32,
    pub start_armor: f32,
    pub armor_absorption: f32,
    pub respawn_delay_secs: f32,
    /// Maximum lag-compensation rewind window in milliseconds (e.g. 200 ms).
    pub max_rewind_ms: u32,
    pub score_limit: u32,
    /// Loaded FPS map geometry/spawns, attached from a `.toml` or `.pgmap` file.
    #[serde(skip)]
    pub map: Option<FpsMap>,
    /// Optional compiled 3D triangle-mesh BVH loaded from a `.pgmap` file.
    #[serde(skip)]
    pub geometry: Option<Arc<MapGeometry>>,
}

impl Schema for FpsConfig {}

impl FpsConfig {
    /// Returns the active map content hash (`.pgmap` BVH hash when loaded, otherwise TOML hash).
    pub fn map_hash(&self) -> u64 {
        self.geometry.as_ref().map_or_else(
            || self.map.as_ref().map_or(0, FpsMap::content_hash),
            |g| g.content_hash,
        )
    }

    /// Validates scalar gameplay parameters without requiring a loaded map.
    pub fn validate_params(&self) -> Result<(), String> {
        check_positive("walk_speed", self.walk_speed)?;
        check_positive("sprint_speed", self.sprint_speed)?;
        check_positive("crouch_speed", self.crouch_speed)?;
        check_non_negative("air_control", self.air_control)?;
        check_positive("jump_velocity", self.jump_velocity)?;
        check_positive("gravity", self.gravity)?;
        check_positive("capsule_radius", self.capsule_radius)?;
        check_positive("capsule_height", self.capsule_height)?;
        check_positive("crouch_capsule_height", self.crouch_capsule_height)?;
        if self.crouch_capsule_height > self.capsule_height {
            return Err(format!(
                "crouch_capsule_height ({}) must be <= capsule_height ({})",
                self.crouch_capsule_height, self.capsule_height
            ));
        }
        check_positive("eye_height", self.eye_height)?;
        if self.eye_height > self.capsule_height {
            return Err(format!(
                "eye_height ({}) must be <= capsule_height ({})",
                self.eye_height, self.capsule_height
            ));
        }
        check_positive("crouch_eye_height", self.crouch_eye_height)?;
        if self.crouch_eye_height > self.crouch_capsule_height {
            return Err(format!(
                "crouch_eye_height ({}) must be <= crouch_capsule_height ({})",
                self.crouch_eye_height, self.crouch_capsule_height
            ));
        }
        check_positive("max_health", self.max_health)?;
        check_non_negative("start_armor", self.start_armor)?;
        if !self.armor_absorption.is_finite() || !(0.0..=1.0).contains(&self.armor_absorption) {
            return Err(format!(
                "armor_absorption must be in 0..=1 (got {})",
                self.armor_absorption
            ));
        }
        check_non_negative("respawn_delay_secs", self.respawn_delay_secs)?;
        if self.max_rewind_ms > 5_000 {
            return Err(format!(
                "max_rewind_ms must be <= 5000 (got {})",
                self.max_rewind_ms
            ));
        }
        if self.score_limit == 0 {
            return Err("score_limit must be > 0".into());
        }
        Ok(())
    }

    pub fn validate(&self) -> Result<(), String> {
        self.validate_params()?;
        let map = self
            .map
            .as_ref()
            .ok_or_else(|| "map: missing loaded FPS map".to_owned())?;
        map.validate().map_err(|e| format!("map: {e}"))?;
        if self.capsule_radius >= map.half_extent {
            return Err(format!(
                "capsule_radius ({}) must be < map.half_extent ({})",
                self.capsule_radius, map.half_extent
            ));
        }
        Ok(())
    }

    #[cfg(any(test, feature = "test-support"))]
    pub fn test_fixture() -> Self {
        let schema = config::settings::parse(SETTINGS_TOML).expect("valid settings.toml");
        let defaults = config::settings::defaults_table(&schema);
        let mut cfg: Self = toml::Value::Table(defaults)
            .try_into()
            .expect("settings.toml defaults must deserialize into FpsConfig");
        cfg.map = Some(FpsMap::test_fixture());
        cfg
    }
}

fn check_positive(name: &str, v: f32) -> Result<(), String> {
    if v.is_finite() && v > 0.0 {
        Ok(())
    } else {
        Err(format!("{name} must be finite and > 0 (got {v})"))
    }
}

fn check_non_negative(name: &str, v: f32) -> Result<(), String> {
    if v.is_finite() && v >= 0.0 {
        Ok(())
    } else {
        Err(format!("{name} must be finite and >= 0 (got {v})"))
    }
}

#[derive(Clone, Debug)]
pub struct FpsPlayer {
    pub player_id: PlayerId,
    pub team: u8,
    pub yaw: f32,
    pub pitch: f32,
    pub grounded: bool,
    pub crouched: bool,
    pub jump_held: bool,
    pub health: f32,
    pub armor: f32,
    pub alive: bool,
    pub fire_cooldown: f32,
    pub shot_seq: u8,
    pub weapon: WeaponKind,
    pub character: u8,
    pub respawn_timer: f32,
    pub kills: u32,
    pub deaths: u32,
}

#[derive(Clone, Copy)]
struct PoseSample {
    entity_id: EntityId,
    player_id: PlayerId,
    team: u8,
    position: Vec3,
    alive: bool,
    crouched: bool,
}

struct HistoryFrame {
    tick: u32,
    poses: Vec<PoseSample>,
}

pub struct FpsState {
    pub players: BTreeMap<PlayerId, EntityId>,
    pub stats: BTreeMap<EntityId, FpsPlayer>,
    history: VecDeque<HistoryFrame>,
    pub team_scores: [u32; 3],
    mode: GameMode,
    max_health: f32,
    start_armor: f32,
    spawns: Vec<SpawnPoint>,
}

impl FpsState {
    fn spawn_position(&self, player_id: PlayerId, team: u8) -> Vec3 {
        let matching: Vec<&SpawnPoint> = self
            .spawns
            .iter()
            .filter(|s| s.team == 0 || s.team == team)
            .collect();
        // Divide by 2 in TDM so odd/even team parity reaches every spawn slot.
        let slot = if self.mode == GameMode::TeamDeathmatch {
            (player_id.0 as usize) / 2
        } else {
            player_id.0 as usize
        };
        if !matching.is_empty() {
            return Vec3::from_array(matching[slot % matching.len()].position);
        }
        Vec3::from_array(self.spawns[slot % self.spawns.len()].position)
    }

    fn record_history(&mut self, tick: u32, dt: f32, max_rewind_ms: u32, world: &World) {
        let mut poses = Vec::with_capacity(self.players.len());
        for (&player_id, &entity_id) in &self.players {
            if let (Some(ent), Some(ps)) = (world.get(entity_id), self.stats.get(&entity_id)) {
                poses.push(PoseSample {
                    entity_id,
                    player_id,
                    team: ps.team,
                    position: ent.position,
                    alive: ps.alive,
                    crouched: ps.crouched,
                });
            }
        }
        self.history.push_back(HistoryFrame { tick, poses });

        let max_frames = ((max_rewind_ms as f32 / 1000.0) / dt.max(0.001)).ceil() as usize + 2;
        while self.history.len() > max_frames {
            self.history.pop_front();
        }
    }

    fn poses_at_tick(&self, target_tick: u32) -> Option<&[PoseSample]> {
        let earliest = self.history.front()?.tick;
        let clamped = target_tick.max(earliest);
        self.history
            .iter()
            .rev()
            .find(|f| f.tick <= clamped)
            .or_else(|| self.history.front())
            .map(|f| f.poses.as_slice())
    }
}

pub struct FpsRules;

pub const RULES_VERSION: u16 = 4;

impl GameRules for FpsRules {
    const VERSION: u16 = RULES_VERSION;

    type Input = FpsInput;
    type Event = FpsEvent;
    type Config = FpsConfig;
    type State = FpsState;

    fn init(_map: &MapData, cfg: &Self::Config, _world: &mut World) -> Self::State {
        FpsState {
            players: BTreeMap::new(),
            stats: BTreeMap::new(),
            history: VecDeque::new(),
            team_scores: [0; 3],
            mode: cfg.mode,
            max_health: cfg.max_health,
            start_armor: cfg.start_armor,
            spawns: cfg
                .map
                .as_ref()
                .map(|m| m.spawns.clone())
                .unwrap_or_default(),
        }
    }

    fn sanitize(input: &mut Self::Input, _cfg: &Self::Config) {
        input.pitch_mrad = input.pitch_mrad.clamp(-1550, 1550);
        input.buttons &= BTN_FIRE | BTN_JUMP | BTN_SPRINT | BTN_CROUCH;
        if input.weapon > 3 {
            input.weapon = 0;
        }
        if input.character > CHARACTER_COUNT {
            input.character = 0;
        }
    }

    fn on_join(st: &mut Self::State, world: &mut World, p: PlayerId, _data: &JoinData) {
        let team = match st.mode {
            GameMode::Deathmatch => 0,
            GameMode::TeamDeathmatch => {
                if p.0.is_multiple_of(2) {
                    2
                } else {
                    1
                }
            }
        };
        let pos = st.spawn_position(p, team);
        let yaw = spawn_yaw_toward_origin(pos);
        let id = world.spawn(Entity {
            position: pos,
            rotation: Quat::from_rotation_y(-yaw),
            velocity: Vec3::ZERO,
            owner: Some(p),
            replication: Replication::REPLICATED,
        });
        st.players.insert(p, id);
        st.stats.insert(
            id,
            FpsPlayer {
                player_id: p,
                team,
                yaw,
                pitch: 0.0,
                grounded: true,
                crouched: false,
                jump_held: false,
                health: st.max_health,
                armor: st.start_armor,
                alive: true,
                fire_cooldown: 0.0,
                shot_seq: 0,
                weapon: WeaponKind::Flintlock,
                character: (p.0.saturating_sub(1) % u32::from(CHARACTER_COUNT)) as u8,
                respawn_timer: 0.0,
                kills: 0,
                deaths: 0,
            },
        );
    }

    fn on_leave(st: &mut Self::State, world: &mut World, p: PlayerId) {
        if let Some(id) = st.players.remove(&p) {
            st.stats.remove(&id);
            world.despawn(id);
        }
    }

    fn step(st: &mut Self::State, ctx: &mut StepCtx<'_, Self>, cfg: &Self::Config) {
        let dt = ctx.dt;
        let tick = ctx.tick as u32;
        struct PendingShot {
            shooter: PlayerId,
            shooter_ent: EntityId,
            team: u8,
            weapon: WeaponKind,
            eye: Vec3,
            yaw: f32,
            pitch: f32,
            target_tick: u32,
        }
        let mut pending_shots: Vec<PendingShot> = Vec::new();
        let ordered: Vec<(PlayerId, EntityId)> = st.players.iter().map(|(&p, &e)| (p, e)).collect();

        // 1. Loadout updates, movement, kill triggers, and respawns in deterministic player order.
        for &(player_id, entity_id) in &ordered {
            let input = ctx.inputs.get(&player_id).copied().unwrap_or_default();
            let respawn_pos = {
                let Some(ps) = st.stats.get(&entity_id) else {
                    continue;
                };
                if !ps.alive && ps.respawn_timer - dt <= 0.0 {
                    Some(st.spawn_position(player_id, ps.team))
                } else {
                    None
                }
            };
            let (Some(ent), Some(ps)) =
                (ctx.world.get_mut(entity_id), st.stats.get_mut(&entity_id))
            else {
                continue;
            };
            ps.fire_cooldown = (ps.fire_cooldown - dt).max(0.0);

            // 0 = no change (safe when InputBuffers::take falls back to Default on packet loss).
            if input.character != 0 {
                ps.character = (input.character - 1).min(CHARACTER_COUNT - 1);
            }
            if input.weapon != 0 && ps.fire_cooldown <= 0.0 {
                ps.weapon = WeaponKind::from_u8(input.weapon - 1);
            }

            if !ps.alive {
                ps.respawn_timer -= dt;
                if let Some(pos) = respawn_pos {
                    let yaw = spawn_yaw_toward_origin(pos);
                    ent.position = pos;
                    ent.rotation = Quat::from_rotation_y(-yaw);
                    ent.velocity = Vec3::ZERO;
                    ps.yaw = yaw;
                    ps.pitch = 0.0;
                    ps.grounded = true;
                    ps.crouched = false;
                    ps.jump_held = false;
                    ps.health = cfg.max_health;
                    ps.armor = cfg.start_armor;
                    ps.alive = true;
                    ctx.emit(FpsEvent::Respawned {
                        player: player_id,
                        position: pos,
                    });
                }
                continue;
            }

            step_movement(ent, ps, input, dt, cfg);

            if let Some(geom) = &cfg.geometry
                && in_kill_trigger(&geom.triggers, ent.position)
            {
                ps.health = 0.0;
                ps.alive = false;
                ps.deaths += 1;
                ps.respawn_timer = cfg.respawn_delay_secs;
                ctx.emit(FpsEvent::Eliminated {
                    attacker: player_id,
                    victim: player_id,
                    zone: HitZone::Torso,
                });
                continue;
            }

            if input.buttons & BTN_FIRE != 0 && ps.fire_cooldown <= 0.0 {
                ps.fire_cooldown = ps.weapon.cooldown_secs();
                ps.shot_seq = ps.shot_seq.wrapping_add(1);
                let eye = ent.position + Vec3::new(0.0, active_eye_height(ps.crouched, cfg), 0.0);
                let target_tick = input.client_tick.map_or(tick, |t| t.min(tick));
                pending_shots.push(PendingShot {
                    shooter: player_id,
                    shooter_ent: entity_id,
                    team: ps.team,
                    weapon: ps.weapon,
                    eye,
                    yaw: ps.yaw,
                    pitch: ps.pitch,
                    target_tick,
                });
                ctx.emit(FpsEvent::ShotFired { shooter: player_id });
            }
        }

        // 1b. Deterministic alive player-vs-player horizontal capsule separation.
        let alive: Vec<(EntityId, f32)> = ordered
            .iter()
            .filter_map(|&(_, eid)| {
                let ps = st.stats.get(&eid)?;
                (ps.alive && ctx.world.get(eid).is_some())
                    .then_some((eid, active_capsule_height(ps.crouched, cfg)))
            })
            .collect();
        if alive.len() >= 2 {
            let mut deltas = vec![Vec2::ZERO; alive.len()];
            let min_dist = 2.0 * cfg.capsule_radius;
            let min_dist_sq = min_dist * min_dist;
            for i in 0..alive.len() {
                let (eid_i, cap_h_i) = alive[i];
                let Some(pi) = ctx.world.get(eid_i).map(|e| e.position) else {
                    continue;
                };
                for j in (i + 1)..alive.len() {
                    let (eid_j, cap_h_j) = alive[j];
                    let Some(pj) = ctx.world.get(eid_j).map(|e| e.position) else {
                        continue;
                    };
                    if pi.y >= pj.y + cap_h_j || pj.y >= pi.y + cap_h_i {
                        continue;
                    }
                    let dx = pj.x - pi.x;
                    let dz = pj.z - pi.z;
                    let dist_sq = dx * dx + dz * dz;
                    if dist_sq < min_dist_sq {
                        let (nx, nz, overlap) = if dist_sq > 1e-6 {
                            let d = dist_sq.sqrt();
                            (dx / d, dz / d, min_dist - d)
                        } else {
                            (1.0, 0.0, min_dist)
                        };
                        let push = Vec2::new(nx, nz) * (0.5 * overlap);
                        deltas[i] -= push;
                        deltas[j] += push;
                    }
                }
            }

            let max_push = (cfg.capsule_radius * 0.375).min(0.15);
            let map_half_extent = cfg.map.as_ref().map_or(0.0, |m| m.half_extent);
            let obstacles: &[Aabb] = cfg.map.as_ref().map_or(&[], |m| m.obstacles.as_slice());
            let lim = (map_half_extent - cfg.capsule_radius).max(0.0);
            for (k, &(eid, cap_h)) in alive.iter().enumerate() {
                let mut delta = deltas[k];
                let len = delta.length();
                if len <= 1e-6 {
                    continue;
                }
                if len > max_push {
                    delta *= max_push / len;
                }
                let (Some(ent), Some(ps)) = (ctx.world.get_mut(eid), st.stats.get_mut(&eid)) else {
                    continue;
                };
                let mut pos = ent.position + Vec3::new(delta.x, 0.0, delta.y);
                pos.x = pos.x.clamp(-lim, lim);
                pos.z = pos.z.clamp(-lim, lim);
                let mut scratch_vel = Vec3::ZERO;
                let mut scratch_grounded = false;
                if let Some(geom) = &cfg.geometry {
                    geom.resolve_capsule(
                        &mut pos,
                        &mut scratch_vel,
                        &mut scratch_grounded,
                        cfg.capsule_radius,
                        cap_h,
                    );
                    if scratch_grounded {
                        ps.grounded = true;
                    }
                    pos.x = pos.x.clamp(-lim, lim);
                    pos.z = pos.z.clamp(-lim, lim);
                    if !obstacles.is_empty() {
                        resolve_obstacles_horizontal(
                            &mut pos,
                            cfg.capsule_radius,
                            cap_h,
                            obstacles,
                        );
                        pos.x = pos.x.clamp(-lim, lim);
                        pos.z = pos.z.clamp(-lim, lim);
                    }
                } else {
                    resolve_obstacles_horizontal(&mut pos, cfg.capsule_radius, cap_h, obstacles);
                    pos.x = pos.x.clamp(-lim, lim);
                    pos.z = pos.z.clamp(-lim, lim);
                }
                ent.position = pos;
            }
        }

        for shot in &mut pending_shots {
            if let (Some(ent), Some(ps)) = (
                ctx.world.get(shot.shooter_ent),
                st.stats.get(&shot.shooter_ent),
            ) {
                shot.eye = ent.position + Vec3::new(0.0, active_eye_height(ps.crouched, cfg), 0.0);
            }
        }

        // 2. Record current poses for bounded lag-compensation rewind.
        st.record_history(tick, dt, cfg.max_rewind_ms, ctx.world);

        // 3. Resolve shots (Flintlock hitscan, Cutlass cleave fan, Blunderbuss 6-pellet spread).
        for shot in pending_shots {
            // Accumulate damage per victim so Blunderbuss emits at most 1 Hit & 1 Eliminated per victim.
            let mut hits: BTreeMap<EntityId, (PlayerId, HitZone, f32)> = BTreeMap::new();
            let range = shot.weapon.range();
            let base_dmg = shot.weapon.damage();
            let head_mult = shot.weapon.headshot_multiplier();

            match shot.weapon {
                WeaponKind::Flintlock => {
                    let dir = look_dir(shot.yaw, shot.pitch);
                    if let Some((v_ent, v_id, zone, _)) = raycast_shot(
                        st,
                        cfg,
                        shot.shooter,
                        shot.team,
                        shot.eye,
                        dir,
                        range,
                        shot.target_tick,
                        true,
                    ) {
                        let dmg = match zone {
                            HitZone::Head => base_dmg * head_mult,
                            HitZone::Torso => base_dmg,
                        };
                        hits.insert(v_ent, (v_id, zone, dmg));
                    }
                }
                WeaponKind::Cutlass => {
                    let mut best: Option<(EntityId, PlayerId, f32)> = None;
                    for dyaw in CUTLASS_RAYS {
                        let dir = look_dir(shot.yaw + dyaw, shot.pitch);
                        if let Some((v_ent, v_id, _, dist)) = raycast_shot(
                            st,
                            cfg,
                            shot.shooter,
                            shot.team,
                            shot.eye,
                            dir,
                            range,
                            shot.target_tick,
                            false,
                        ) && best.is_none_or(|b| dist < b.2)
                        {
                            best = Some((v_ent, v_id, dist));
                        }
                    }
                    if let Some((v_ent, v_id, _)) = best {
                        hits.insert(v_ent, (v_id, HitZone::Torso, base_dmg));
                    }
                }
                WeaponKind::Blunderbuss => {
                    let fwd = look_dir(shot.yaw, shot.pitch);
                    let right = Vec3::new(shot.yaw.cos(), 0.0, shot.yaw.sin());
                    let up = right.cross(fwd).normalize_or_zero();
                    for (rx, ry) in BLUNDERBUSS_PELLETS {
                        let dir = (fwd + right * rx + up * ry).normalize_or_zero();
                        if let Some((v_ent, v_id, zone, _)) = raycast_shot(
                            st,
                            cfg,
                            shot.shooter,
                            shot.team,
                            shot.eye,
                            dir,
                            range,
                            shot.target_tick,
                            true,
                        ) {
                            let dmg = match zone {
                                HitZone::Head => base_dmg * head_mult,
                                HitZone::Torso => base_dmg,
                            };
                            hits.entry(v_ent)
                                .and_modify(|e| {
                                    e.2 += dmg;
                                    if zone == HitZone::Head {
                                        e.1 = HitZone::Head;
                                    }
                                })
                                .or_insert((v_id, zone, dmg));
                        }
                    }
                }
            }

            for (victim_ent, (victim_id, zone, raw_damage)) in hits {
                let mut killed = false;
                if let Some(victim) = st.stats.get_mut(&victim_ent)
                    && victim.alive
                {
                    let absorbed = (raw_damage * cfg.armor_absorption).min(victim.armor);
                    victim.armor -= absorbed;
                    victim.health -= raw_damage - absorbed;
                    ctx.emit(FpsEvent::Hit {
                        attacker: shot.shooter,
                        victim: victim_id,
                        zone,
                        damage: raw_damage,
                    });
                    if victim.health <= 0.0 {
                        victim.health = 0.0;
                        victim.alive = false;
                        victim.deaths += 1;
                        victim.respawn_timer = cfg.respawn_delay_secs;
                        killed = true;
                    }
                }

                if killed {
                    if let Some(&attacker_ent) = st.players.get(&shot.shooter)
                        && let Some(attacker) = st.stats.get_mut(&attacker_ent)
                    {
                        attacker.kills += 1;
                    }
                    if (shot.team as usize) < st.team_scores.len() {
                        st.team_scores[shot.team as usize] += 1;
                    }
                    ctx.emit(FpsEvent::Eliminated {
                        attacker: shot.shooter,
                        victim: victim_id,
                        zone,
                    });
                }
            }
        }
    }

    fn write_entity(st: &Self::State, world: &World, e: EntityId, w: &mut FieldWriter) {
        let (Some(ent), Some(ps)) = (world.get(e), st.stats.get(&e)) else {
            return;
        };
        w.write_f32(ent.position.x);
        w.write_f32(ent.position.y);
        w.write_f32(ent.position.z);
        w.write_f32(ps.yaw);
        w.write_f32(ps.pitch);
        w.write_u32(ps.player_id.0);
        w.write_u8(ps.team);
        w.write_u8(ps.health.clamp(0.0, 255.0) as u8);
        w.write_u8(ps.armor.clamp(0.0, 255.0) as u8);
        let status_bits = u8::from(ps.alive) | (u8::from(ps.alive && ps.crouched) << 1);
        w.write_u8(status_bits);
        w.write_u8(ps.shot_seq);
        w.write_u8(ps.weapon as u8);
        w.write_u8(ps.character);
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EntityFields {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub yaw: f32,
    pub pitch: f32,
    pub player_id: u32,
    pub team: u8,
    pub health: u8,
    pub armor: u8,
    pub alive: bool,
    pub crouched: bool,
    pub shot_seq: u8,
    pub weapon: u8,
    pub character: u8,
}

pub fn read_entity(r: &mut sim::FieldReader<'_>) -> Option<EntityFields> {
    let x = r.read_f32()?;
    let y = r.read_f32()?;
    let z = r.read_f32()?;
    let yaw = r.read_f32()?;
    let pitch = r.read_f32()?;
    let player_id = r.read_u32()?;
    let team = r.read_u8()?;
    let health = r.read_u8()?;
    let armor = r.read_u8()?;
    let status_bits = r.read_u8()?;
    let shot_seq = r.read_u8()?;
    let weapon = r.read_u8()?;
    let character = r.read_u8()?;
    Some(EntityFields {
        x,
        y,
        z,
        yaw,
        pitch,
        player_id,
        team,
        health,
        armor,
        alive: (status_bits & 1) != 0,
        crouched: (status_bits & 2) != 0,
        shot_seq,
        weapon,
        character,
    })
}

fn active_capsule_height(crouched: bool, cfg: &FpsConfig) -> f32 {
    if crouched {
        cfg.crouch_capsule_height
    } else {
        cfg.capsule_height
    }
}

fn active_eye_height(crouched: bool, cfg: &FpsConfig) -> f32 {
    if crouched {
        cfg.crouch_eye_height
    } else {
        cfg.eye_height
    }
}

fn can_stand_up(pos: Vec3, cfg: &FpsConfig) -> bool {
    if let Some(geom) = &cfg.geometry
        && !geom.can_stand_up(
            pos,
            cfg.capsule_radius,
            cfg.crouch_capsule_height,
            cfg.capsule_height,
        )
    {
        return false;
    }
    let test_r = (cfg.capsule_radius - 0.02).max(0.05);
    let r_sq = test_r * test_r;
    let obstacles: &[Aabb] = cfg.map.as_ref().map_or(&[], |m| m.obstacles.as_slice());
    for obs in obstacles {
        let min = obs.min_vec();
        let max = obs.max_vec();
        if min.y >= pos.y + cfg.crouch_capsule_height - 0.05 && min.y < pos.y + cfg.capsule_height {
            let closest_x = pos.x.clamp(min.x, max.x);
            let closest_z = pos.z.clamp(min.z, max.z);
            let dx = pos.x - closest_x;
            let dz = pos.z - closest_z;
            if dx * dx + dz * dz < r_sq {
                return false;
            }
        }
    }
    true
}

fn step_movement(ent: &mut Entity, ps: &mut FpsPlayer, input: FpsInput, dt: f32, cfg: &FpsConfig) {
    if (input.buttons & BTN_CROUCH) != 0 {
        ps.crouched = true;
    } else if ps.crouched && can_stand_up(ent.position, cfg) {
        ps.crouched = false;
    }

    ps.yaw = (input.yaw_mrad as f32) * 0.001;
    ps.pitch = ((input.pitch_mrad as f32) * 0.001).clamp(-1.55, 1.55);
    ent.rotation = Quat::from_rotation_y(-ps.yaw);

    let fwd = Vec3::new(ps.yaw.sin(), 0.0, -ps.yaw.cos());
    let right = Vec3::new(ps.yaw.cos(), 0.0, ps.yaw.sin());
    let wish_dir =
        fwd * (input.move_forward as f32 / 127.0) + right * (input.move_right as f32 / 127.0);
    let wish_dir = if wish_dir.length_squared() > 1.0 {
        wish_dir.normalize()
    } else {
        wish_dir
    };

    let speed = if ps.crouched {
        cfg.crouch_speed
    } else if (input.buttons & BTN_SPRINT) != 0 {
        cfg.sprint_speed
    } else {
        cfg.walk_speed
    };
    let desired_horiz = wish_dir * speed;
    let jump_pressed = (input.buttons & BTN_JUMP) != 0;

    if ps.grounded {
        ent.velocity.x = desired_horiz.x;
        ent.velocity.z = desired_horiz.z;
        if !ps.crouched && jump_pressed && !ps.jump_held {
            ent.velocity.y = cfg.jump_velocity;
            ps.grounded = false;
        }
    } else {
        let blend = (cfg.air_control * dt * 10.0).clamp(0.0, 1.0);
        ent.velocity.x += (desired_horiz.x - ent.velocity.x) * blend;
        ent.velocity.z += (desired_horiz.z - ent.velocity.z) * blend;
        ent.velocity.y -= cfg.gravity * dt;
    }
    ps.jump_held = jump_pressed;

    let cap_h = active_capsule_height(ps.crouched, cfg);
    let map_half_extent = cfg.map.as_ref().map_or(0.0, |m| m.half_extent);
    let obstacles: &[Aabb] = cfg.map.as_ref().map_or(&[], |m| m.obstacles.as_slice());
    let lim = (map_half_extent - cfg.capsule_radius).max(0.0);

    if let Some(geom) = &cfg.geometry {
        let disp = ent.velocity * dt;
        let max_step = (cfg.capsule_radius * 0.5).max(0.05);
        let substeps = ((disp.length() / max_step).ceil() as usize).clamp(1, 8);
        let step_dt = dt / substeps as f32;
        for _ in 0..substeps {
            ent.position += ent.velocity * step_dt;
            geom.resolve_capsule(
                &mut ent.position,
                &mut ent.velocity,
                &mut ps.grounded,
                cfg.capsule_radius,
                cap_h,
            );
        }
        ent.position.x = ent.position.x.clamp(-lim, lim);
        ent.position.z = ent.position.z.clamp(-lim, lim);
        if !obstacles.is_empty() {
            resolve_capsule_obstacles(
                &mut ent.position,
                &mut ent.velocity,
                &mut ps.grounded,
                cfg.capsule_radius,
                cap_h,
                obstacles,
            );
        }
        return;
    }

    ent.position += ent.velocity * dt;

    ent.position.x = ent.position.x.clamp(-lim, lim);
    ent.position.z = ent.position.z.clamp(-lim, lim);

    if ent.position.y <= 0.0 {
        ent.position.y = 0.0;
        if ent.velocity.y < 0.0 {
            ent.velocity.y = 0.0;
        }
        ps.grounded = true;
    } else {
        ps.grounded = false;
    }

    resolve_capsule_obstacles(
        &mut ent.position,
        &mut ent.velocity,
        &mut ps.grounded,
        cfg.capsule_radius,
        cap_h,
        obstacles,
    );
}

fn in_kill_trigger(triggers: &[TriggerVolume], pos: Vec3) -> bool {
    triggers.iter().any(|t| {
        t.kind == "kill"
            && pos.x >= t.min[0]
            && pos.x <= t.max[0]
            && pos.y >= t.min[1]
            && pos.y <= t.max[1]
            && pos.z >= t.min[2]
            && pos.z <= t.max[2]
    })
}

#[allow(clippy::too_many_arguments)]
fn raycast_shot(
    st: &FpsState,
    cfg: &FpsConfig,
    shooter: PlayerId,
    shooter_team: u8,
    eye: Vec3,
    dir: Vec3,
    max_range: f32,
    target_tick: u32,
    allow_headshot: bool,
) -> Option<(EntityId, PlayerId, HitZone, f32)> {
    let mut max_dist = max_range;
    if let Some(geom) = &cfg.geometry
        && let Some(t) = geom.raycast(eye, dir, max_dist)
    {
        max_dist = t;
    }
    let obstacles: &[Aabb] = cfg.map.as_ref().map_or(&[], |m| m.obstacles.as_slice());
    for obs in obstacles {
        if let Some(t) = ray_aabb_distance(eye, dir, obs.min_vec(), obs.max_vec(), max_dist) {
            max_dist = t;
        }
    }

    let poses = st.poses_at_tick(target_tick)?;
    let mut best: Option<(EntityId, PlayerId, HitZone, f32)> = None;

    for pose in poses {
        if !pose.alive || pose.player_id == shooter {
            continue;
        }
        if cfg.mode == GameMode::TeamDeathmatch && !cfg.friendly_fire && pose.team == shooter_team {
            continue;
        }

        let cap_h = active_capsule_height(pose.crouched, cfg);
        if allow_headshot {
            let head_center = pose.position + Vec3::new(0.0, cap_h - 0.18, 0.0);
            if let Some(t) = ray_sphere_distance(eye, dir, head_center, 0.22, max_dist)
                && best.is_none_or(|b| t < b.3)
            {
                best = Some((pose.entity_id, pose.player_id, HitZone::Head, t));
            }
        }

        let r = cfg.capsule_radius;
        let torso_bottom = if pose.crouched { 0.18 } else { 0.40 };
        let torso_top = if allow_headshot {
            (cap_h - 0.35).max(torso_bottom + 0.15)
        } else {
            cap_h
        };
        let torso_min = pose.position + Vec3::new(-r, torso_bottom, -r);
        let torso_max = pose.position + Vec3::new(r, torso_top, r);
        if let Some(t) = ray_aabb_distance(eye, dir, torso_min, torso_max, max_dist)
            && best.is_none_or(|b| t < b.3)
        {
            best = Some((pose.entity_id, pose.player_id, HitZone::Torso, t));
        }
    }

    best
}

fn spawn_yaw_toward_origin(pos: Vec3) -> f32 {
    if pos.x * pos.x + pos.z * pos.z > 1e-4 {
        (-pos.x).atan2(pos.z).rem_euclid(std::f32::consts::TAU)
    } else {
        0.0
    }
}

fn look_dir(yaw: f32, pitch: f32) -> Vec3 {
    let cp = pitch.cos();
    Vec3::new(yaw.sin() * cp, pitch.sin(), -yaw.cos() * cp).normalize_or_zero()
}

fn resolve_obstacles_horizontal(pos: &mut Vec3, radius: f32, height: f32, obstacles: &[Aabb]) {
    for obs in obstacles {
        let min = obs.min_vec();
        let max = obs.max_vec();

        if pos.y + height <= min.y || pos.y >= max.y {
            continue;
        }

        let closest_x = pos.x.clamp(min.x, max.x);
        let closest_z = pos.z.clamp(min.z, max.z);
        let dx = pos.x - closest_x;
        let dz = pos.z - closest_z;
        let dist_sq = dx * dx + dz * dz;
        if dist_sq >= radius * radius {
            continue;
        }

        if dist_sq > 1e-6 {
            let dist = dist_sq.sqrt();
            let push = radius - dist;
            pos.x += (dx / dist) * push;
            pos.z += (dz / dist) * push;
        } else {
            let pen_left = (pos.x - min.x).abs();
            let pen_right = (max.x - pos.x).abs();
            let pen_back = (pos.z - min.z).abs();
            let pen_front = (max.z - pos.z).abs();
            let m = pen_left.min(pen_right).min(pen_back).min(pen_front);
            if m == pen_left {
                pos.x = min.x - radius;
            } else if m == pen_right {
                pos.x = max.x + radius;
            } else if m == pen_back {
                pos.z = min.z - radius;
            } else {
                pos.z = max.z + radius;
            }
        }
    }
}

fn resolve_capsule_obstacles(
    pos: &mut Vec3,
    vel: &mut Vec3,
    grounded: &mut bool,
    radius: f32,
    height: f32,
    obstacles: &[Aabb],
) {
    for obs in obstacles {
        let min = obs.min_vec();
        let max = obs.max_vec();

        if pos.y + height <= min.y || pos.y >= max.y {
            continue;
        }

        let closest_x = pos.x.clamp(min.x, max.x);
        let closest_z = pos.z.clamp(min.z, max.z);
        let dx = pos.x - closest_x;
        let dz = pos.z - closest_z;
        let dist_sq = dx * dx + dz * dz;
        if dist_sq >= radius * radius {
            continue;
        }

        if vel.y <= 0.0 && pos.y >= max.y - 0.35 {
            pos.y = max.y;
            vel.y = 0.0;
            *grounded = true;
            continue;
        }

        if dist_sq > 1e-6 {
            let dist = dist_sq.sqrt();
            let push = radius - dist;
            pos.x += (dx / dist) * push;
            pos.z += (dz / dist) * push;
        } else {
            let pen_left = (pos.x - min.x).abs();
            let pen_right = (max.x - pos.x).abs();
            let pen_back = (pos.z - min.z).abs();
            let pen_front = (max.z - pos.z).abs();
            let m = pen_left.min(pen_right).min(pen_back).min(pen_front);
            if m == pen_left {
                pos.x = min.x - radius;
            } else if m == pen_right {
                pos.x = max.x + radius;
            } else if m == pen_back {
                pos.z = min.z - radius;
            } else {
                pos.z = max.z + radius;
            }
        }
    }
}

fn ray_sphere_distance(
    origin: Vec3,
    dir: Vec3,
    center: Vec3,
    radius: f32,
    max_dist: f32,
) -> Option<f32> {
    let oc = origin - center;
    let b = oc.dot(dir);
    let c = oc.length_squared() - radius * radius;
    let disc = b * b - c;
    if disc < 0.0 {
        return None;
    }
    let t = -b - disc.sqrt();
    if t >= 0.0 && t <= max_dist {
        Some(t)
    } else {
        None
    }
}

fn ray_aabb_distance(origin: Vec3, dir: Vec3, min: Vec3, max: Vec3, max_dist: f32) -> Option<f32> {
    let mut tmin = 0.0_f32;
    let mut tmax = max_dist;
    for axis in 0..3 {
        let o = origin[axis];
        let d = dir[axis];
        if d.abs() < 1e-6 {
            if o < min[axis] || o > max[axis] {
                return None;
            }
        } else {
            let inv = 1.0 / d;
            let mut t1 = (min[axis] - o) * inv;
            let mut t2 = (max[axis] - o) * inv;
            if t1 > t2 {
                std::mem::swap(&mut t1, &mut t2);
            }
            tmin = tmin.max(t1);
            tmax = tmax.min(t2);
            if tmin > tmax {
                return None;
            }
        }
    }
    Some(tmin)
}

#[cfg(test)]
mod tests {
    use std::time::Instant;

    use sim::Sim;

    use super::*;

    #[test]
    fn write_read_entity_roundtrip() {
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), FpsConfig::test_fixture(), 7, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let id = sim.state.players[&PlayerId(1)];
        let mut w = FieldWriter::default();
        sim.write_entity(id, &mut w);
        let mut r = sim::FieldReader::new(w.as_bytes());
        let f = read_entity(&mut r).expect("decoded");
        assert!(r.is_empty());
        assert_eq!(f.player_id, 1);
        assert!(f.alive);
        assert!(f.health > 0);
        assert!(read_entity(&mut sim::FieldReader::new(&w.as_bytes()[..10])).is_none());
    }

    #[test]
    fn grounded_movement_jump_air_control_and_capsule_wall_collision() {
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), FpsConfig::test_fixture(), 7, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let ent = sim.state.players[&PlayerId(1)];

        let mut jumped = false;
        for _ in 0..90 {
            let mut inputs = BTreeMap::new();
            inputs.insert(
                PlayerId(1),
                FpsInput {
                    move_forward: 127,
                    buttons: BTN_JUMP | BTN_SPRINT,
                    ..Default::default()
                },
            );
            sim.tick(inputs);
            if sim.world.get(ent).unwrap().position.y > 0.5 {
                jumped = true;
            }
        }
        assert!(jumped, "player should jump above ground");

        // Place player next to the center pillar [-2..2, 0..3, -2..2] and run into it.
        sim.world.get_mut(ent).unwrap().position = Vec3::new(0.0, 0.0, 3.0);
        for _ in 0..64 {
            let mut inputs = BTreeMap::new();
            inputs.insert(
                PlayerId(1),
                FpsInput {
                    move_forward: 127,
                    ..Default::default()
                },
            );
            sim.tick(inputs);
        }
        let pos = sim.world.get(ent).unwrap().position;
        assert!(
            pos.z >= 2.35,
            "capsule must collide with pillar wall at z=2.0 + radius 0.4, got {pos:?}"
        );
    }

    #[test]
    fn hitscan_headshot_rewind_at_100ms_rtt_and_tdm_scoring() {
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), FpsConfig::test_fixture(), 42, 128);
        sim.join(PlayerId(1), &JoinData::default()); // team 1
        sim.join(PlayerId(2), &JoinData::default()); // team 2
        let shooter = sim.state.players[&PlayerId(1)];
        let victim = sim.state.players[&PlayerId(2)];

        // Put victim directly in front of shooter at (5, 0, -10) with clear line of sight.
        sim.world.get_mut(shooter).unwrap().position = Vec3::new(5.0, 0.0, 0.0);
        sim.world.get_mut(victim).unwrap().position = Vec3::new(5.0, 0.0, -10.0);
        sim.tick(BTreeMap::new());
        let target_tick = (sim.tick_number() - 1) as u32;

        // Advance ~100 ms (13 ticks at 128 Hz) while victim strafes completely out of the line of fire.
        for _ in 0..13 {
            let mut inputs = BTreeMap::new();
            inputs.insert(
                PlayerId(2),
                FpsInput {
                    move_right: 127,
                    buttons: BTN_SPRINT,
                    ..Default::default()
                },
            );
            sim.tick(inputs);
        }
        assert!(sim.world.get(victim).unwrap().position.x > 5.5);

        // Shooter fires at (yaw=0, pitch=0 -> -Z) using client_tick = Some(target_tick) (100 ms rewind).
        // Eye is at y=1.6, victim head center is at y=1.62 -> clean headshot!
        let mut fire = BTreeMap::new();
        fire.insert(
            PlayerId(1),
            FpsInput {
                yaw_mrad: 0,
                pitch_mrad: 0,
                buttons: BTN_FIRE,
                client_tick: Some(target_tick),
                ..Default::default()
            },
        );
        let events = sim.tick(fire);

        let v = &sim.state.stats[&victim];
        assert!(
            v.health < 100.0 && v.armor < 50.0,
            "rewound headshot should damage armor and health: hp={} armor={}",
            v.health,
            v.armor
        );
        assert!(events.iter().any(|e| matches!(
            e,
            FpsEvent::Hit {
                attacker: PlayerId(1),
                victim: PlayerId(2),
                zone: HitZone::Head,
                ..
            }
        )));
    }

    #[test]
    fn reference_16_player_128hz_match_runs_within_tick_budget_and_parses_map_toml() {
        let toml_map = r#"
name = "godot-export-dm"
half_extent = 50.0

[[obstacles]]
min = [-3.0, 0.0, -3.0]
max = [3.0, 3.0, 3.0]

[[spawns]]
position = [-20.0, 0.0, -20.0]
team = 1

[[spawns]]
position = [20.0, 0.0, 20.0]
team = 2
"#;
        let cfg = FpsConfig {
            map: Some(FpsMap::from_toml(toml_map).unwrap()),
            ..FpsConfig::test_fixture()
        };
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 99, 128);
        for p in 1..=16_u32 {
            sim.join(PlayerId(p), &JoinData::default());
        }

        let start = Instant::now();
        for t in 0..256_u32 {
            let mut inputs = BTreeMap::new();
            for p in 1..=16_u32 {
                inputs.insert(
                    PlayerId(p),
                    FpsInput {
                        move_forward: 127,
                        yaw_mrad: ((t * 17 + p * 311) % 6283) as i16,
                        buttons: if t % 16 == 0 { BTN_FIRE } else { 0 },
                        client_tick: Some(t),
                        ..Default::default()
                    },
                );
            }
            sim.tick(inputs);
        }
        let avg_tick_us = start.elapsed().as_micros() / 256;
        // 128 Hz budget is 7,812 us/tick; even in debug mode 16 players should be far below budget.
        assert!(
            avg_tick_us < 7_812,
            "16-player 128 Hz tick exceeded budget: {avg_tick_us} us/tick"
        );
    }

    #[test]
    fn fps_map_content_hash_is_deterministic_and_sensitive_to_changes() {
        let base = FpsMap::test_fixture();
        assert_eq!(base.content_hash(), base.content_hash());

        let mut changed_obstacle = base.clone();
        changed_obstacle.obstacles[0].max[1] += 0.5;
        assert_ne!(base.content_hash(), changed_obstacle.content_hash());

        let mut changed_spawn = base.clone();
        changed_spawn.spawns[0].team = 0;
        assert_ne!(base.content_hash(), changed_spawn.content_hash());

        // -0.0 and +0.0 hash identically.
        let mut neg_zero = base.clone();
        neg_zero.spawns[0].position[1] = -0.0;
        assert_eq!(base.content_hash(), neg_zero.content_hash());
    }

    #[test]
    fn fps_map_from_toml_rejects_invalid_half_extent_and_aabb() {
        let bad_extent = r#"
name = "bad"
half_extent = 0.0
obstacles = []
[[spawns]]
position = [0.0, 0.0, 0.0]
team = 0
"#;
        assert!(matches!(
            FpsMap::from_toml(bad_extent),
            Err(FpsMapError::InvalidHalfExtent(_))
        ));

        let bad_aabb = r#"
name = "bad-box"
half_extent = 20.0
[[obstacles]]
min = [5.0, 0.0, 0.0]
max = [1.0, 2.0, 2.0]
[[spawns]]
position = [0.0, 0.0, 0.0]
team = 0
"#;
        assert!(matches!(
            FpsMap::from_toml(bad_aabb),
            Err(FpsMapError::InvalidAabb)
        ));
    }

    #[test]
    fn shot_seq_increments_on_accepted_fire_and_serializes_at_byte_28() {
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), FpsConfig::test_fixture(), 9, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let ent = sim.state.players[&PlayerId(1)];

        let mut fire_input = BTreeMap::new();
        fire_input.insert(
            PlayerId(1),
            FpsInput {
                buttons: BTN_FIRE,
                ..Default::default()
            },
        );
        sim.tick(fire_input.clone());
        assert_eq!(sim.state.stats[&ent].shot_seq, 1);

        // Next tick is still on fire cooldown -> shot_seq must not increment.
        sim.tick(fire_input);
        assert_eq!(sim.state.stats[&ent].shot_seq, 1);

        let mut w = FieldWriter::default();
        FpsRules::write_entity(&sim.state, &sim.world, ent, &mut w);
        let bytes = w.as_bytes();
        assert_eq!(bytes.len(), 31);
        assert_eq!(bytes[28], 1);
        assert_eq!(bytes[29], WeaponKind::Flintlock as u8);
        assert_eq!(bytes[30], 0);
    }

    #[test]
    fn weapon_and_character_persist_across_default_input_and_cutlass_respects_range() {
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), FpsConfig::test_fixture(), 11, 128);
        sim.join(PlayerId(1), &JoinData::default());
        sim.join(PlayerId(2), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];
        let p2 = sim.state.players[&PlayerId(2)];

        // Select Cutlass (2 = Cutlass+1) and Character 4 (5 = char 4 + 1).
        let mut inp = BTreeMap::new();
        inp.insert(
            PlayerId(1),
            FpsInput {
                weapon: 2,
                character: 5,
                ..Default::default()
            },
        );
        sim.tick(inp);
        assert_eq!(sim.state.stats[&p1].weapon, WeaponKind::Cutlass);
        assert_eq!(sim.state.stats[&p1].character, 4);

        // Simulated packet loss (Default input with weapon=0, character=0) must NOT reset loadout.
        sim.tick(BTreeMap::new());
        assert_eq!(sim.state.stats[&p1].weapon, WeaponKind::Cutlass);
        assert_eq!(sim.state.stats[&p1].character, 4);

        // Victim beyond Cutlass range (5m > 3.2m) -> miss.
        sim.world.get_mut(p1).unwrap().position = Vec3::new(5.0, 0.0, 0.0);
        sim.world.get_mut(p2).unwrap().position = Vec3::new(5.0, 0.0, -5.0);
        sim.tick(BTreeMap::new());
        let mut swing = BTreeMap::new();
        swing.insert(
            PlayerId(1),
            FpsInput {
                buttons: BTN_FIRE,
                ..Default::default()
            },
        );
        let ev_miss = sim.tick(swing.clone());
        assert!(!ev_miss.iter().any(|e| matches!(e, FpsEvent::Hit { .. })));

        // Advance past Cutlass cooldown (0.55s = ~71 ticks at 128 Hz), move victim to 2.2m -> hit!
        for _ in 0..75 {
            sim.tick(BTreeMap::new());
        }
        sim.world.get_mut(p2).unwrap().position = Vec3::new(5.0, 0.0, -2.2);
        sim.tick(BTreeMap::new());
        let ev_hit = sim.tick(swing);
        assert!(ev_hit.iter().any(|e| matches!(
            e,
            FpsEvent::Hit {
                attacker: PlayerId(1),
                victim: PlayerId(2),
                zone: HitZone::Torso,
                ..
            }
        )));
    }

    #[test]
    fn blunderbuss_aggregates_pellets_into_single_hit_and_tdm_uses_all_spawns() {
        let mut cfg = FpsConfig::test_fixture();
        let map = cfg.map.as_mut().unwrap();
        map.obstacles.clear();
        map.spawns = (0..8)
            .map(|i| SpawnPoint {
                position: [(i as f32) * 3.0, 0.0, 0.0],
                team: if i < 4 { 1 } else { 2 },
            })
            .collect();
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 17, 128);
        for p in 1..=8_u32 {
            sim.join(PlayerId(p), &JoinData::default());
        }
        // All 8 spawns must be occupied by the 8 TDM players (no odd/even parity skipping).
        let unique_x: std::collections::BTreeSet<i32> = (1..=8_u32)
            .map(|p| {
                let e = sim.state.players[&PlayerId(p)];
                sim.world.get(e).unwrap().position.x.round() as i32
            })
            .collect();
        assert_eq!(unique_x.len(), 8);

        // Close-range Blunderbuss blast must emit exactly 1 combined Hit event for the victim.
        let p1 = sim.state.players[&PlayerId(1)];
        let p2 = sim.state.players[&PlayerId(2)];
        sim.world.get_mut(p1).unwrap().position = Vec3::new(0.0, 0.0, 0.0);
        sim.world.get_mut(p2).unwrap().position = Vec3::new(0.0, 0.0, -3.0);
        sim.tick(BTreeMap::new());
        let mut blast = BTreeMap::new();
        blast.insert(
            PlayerId(1),
            FpsInput {
                weapon: 3, // Blunderbuss + 1
                buttons: BTN_FIRE,
                ..Default::default()
            },
        );
        let events = sim.tick(blast);
        let hit_count = events
            .iter()
            .filter(|e| {
                matches!(
                    e,
                    FpsEvent::Hit {
                        victim: PlayerId(2),
                        ..
                    }
                )
            })
            .count();
        assert_eq!(hit_count, 1);
    }

    #[test]
    fn blacktide_pgmap_validates_spawns_decks_ramps_bulwarks_and_kill_trigger() {
        let path =
            std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../maps/blacktide.pgmap");
        let bytes = std::fs::read(&path).expect("blacktide.pgmap must exist");
        let pg = pgmap::PgMap::decode(&bytes).expect("blacktide.pgmap must decode");
        let geom = pgmap::MapGeometry::build(&pg).expect("blacktide BVH must build");
        assert_eq!(pg.name, "blacktide");
        assert_eq!(pg.spawns.len(), 10);

        let blocked = geom.raycast(Vec3::new(0.0, 4.5, 0.5), Vec3::NEG_Y, 4.0);
        assert!(
            blocked.is_some_and(|t| t < 1.3),
            "Deck 2 slab must block vertical ray, got {blocked:?}"
        );
        let through_hatch = geom.raycast(Vec3::new(0.0, 4.5, -3.0), Vec3::NEG_Y, 4.0);
        assert!(
            through_hatch.is_none(),
            "Fore Drop Hatch must be open between Deck 2 and Deck 1, got {through_hatch:?}"
        );
        let through_orlop_hatch = geom.raycast(Vec3::new(3.0, 1.0, 0.0), Vec3::NEG_Y, 3.0);
        assert!(
            through_orlop_hatch.is_none(),
            "Midships Cargo Hatch must open from Gun Deck into Orlop Hold, got {through_orlop_hatch:?}"
        );
        let orlop_floor = geom.raycast(Vec3::new(0.0, -1.5, 0.0), Vec3::NEG_Y, 3.0);
        assert!(
            orlop_floor.is_some_and(|t| (t - 1.7).abs() < 0.08),
            "Orlop Deck floor must sit at y=-3.2, got {orlop_floor:?}"
        );

        // Shootable windows: rays through window apertures pass cleanly, while mullions/sills block.
        let stern_window_open = geom.raycast(Vec3::new(-1.0, 5.0, 16.0), Vec3::Z, 5.0);
        assert!(
            stern_window_open.is_none(),
            "Stern transom window aperture must let shots pass through, got {stern_window_open:?}"
        );
        let stern_mullion_hit = geom.raycast(Vec3::new(0.0, 5.0, 16.0), Vec3::Z, 5.0);
        assert!(
            stern_mullion_hit.is_some_and(|t| t < 2.2),
            "Stern mullion between windows must stop shots, got {stern_mullion_hit:?}"
        );
        let cabin_interior_window = geom.raycast(Vec3::new(-3.1, 4.95, 11.5), Vec3::Z, 4.0);
        assert!(
            cabin_interior_window.is_none(),
            "Captain's Cabin interior window must let shots pass through, got {cabin_interior_window:?}"
        );
        let galley_window = geom.raycast(Vec3::new(-1.7, 5.0, -11.5), Vec3::NEG_Z, 4.0);
        assert!(
            galley_window.is_none(),
            "Kambuz serving window must let shots pass through, got {galley_window:?}"
        );
        let brig_bars_gap = geom.raycast(Vec3::new(-5.64, -1.5, -11.5), Vec3::NEG_Z, 3.0);
        assert!(
            brig_bars_gap.is_none(),
            "Brig iron-bar gap must let shots pass into cell, got {brig_bars_gap:?}"
        );
        let gunport_open = geom.raycast(Vec3::new(0.0, 1.35, 0.0), Vec3::X, 10.0);
        assert!(
            gunport_open.is_none(),
            "Gun Deck broadside gunport must let shots pass outboard over cannon barrel, got {gunport_open:?}"
        );

        let cfg = FpsConfig {
            map: Some(FpsMap {
                name: pg.name,
                half_extent: pg.half_extent,
                spawns: pg.spawns,
                obstacles: Vec::new(),
            }),
            geometry: Some(Arc::new(geom)),
            ..FpsConfig::test_fixture()
        };
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 99, 128);
        for p in 1..=10_u32 {
            sim.join(PlayerId(p), &JoinData::default());
        }
        // Step 64 ticks (0.5s): every spawn across all 4 decks must settle and stay alive.
        for _ in 0..64 {
            sim.tick(BTreeMap::new());
        }
        let mut saw_orlop_spawn = false;
        for p in 1..=10_u32 {
            let e = sim.state.players[&PlayerId(p)];
            let pos = sim.world.get(e).unwrap().position;
            if pos.y < -2.5 {
                saw_orlop_spawn = true;
            }
            assert!(
                pos.y >= -3.25,
                "player {p} fell below Orlop Deck at y={}",
                pos.y
            );
            assert!(sim.state.stats[&e].alive, "player {p} died on spawn");
        }
        assert!(
            saw_orlop_spawn,
            "at least two spawns must land on the 4th deck (Orlop Hold)"
        );

        // Walking down Starboard Fore Orlop Stairs must descend cleanly from Gun Deck (y=0) to Orlop (y=-3.2).
        let p1 = sim.state.players[&PlayerId(1)];
        sim.world.get_mut(p1).unwrap().position = Vec3::new(3.1, 0.05, -5.8);
        sim.world.get_mut(p1).unwrap().velocity = Vec3::ZERO;
        for _ in 0..192 {
            let mut inp = BTreeMap::new();
            inp.insert(
                PlayerId(1),
                FpsInput {
                    yaw_mrad: 0, // -Z forward down Starboard Fore Orlop Stairs
                    move_forward: 127,
                    ..Default::default()
                },
            );
            sim.tick(inp);
        }
        let stair_pos = sim.world.get(p1).unwrap().position;
        assert!(
            stair_pos.y < -2.9 && stair_pos.z < -12.2 && sim.state.stats[&p1].alive,
            "player must walk cleanly down Orlop stairs without crate head-bonk or sea death, got {stair_pos:?}"
        );

        // Jump-pushing into starboard bulwark and Captain's Cabin stern transom windows must not escape overboard.
        sim.world.get_mut(p1).unwrap().position = Vec3::new(6.8, 3.65, 0.0);
        for _ in 0..128 {
            let mut inp = BTreeMap::new();
            inp.insert(
                PlayerId(1),
                FpsInput {
                    move_right: 127,
                    buttons: BTN_JUMP | BTN_SPRINT,
                    ..Default::default()
                },
            );
            sim.tick(inp);
        }
        assert!(
            sim.world.get(p1).unwrap().position.x <= 7.5,
            "bulwark must prevent jumping overboard, got x={}",
            sim.world.get(p1).unwrap().position.x
        );

        sim.world.get_mut(p1).unwrap().position = Vec3::new(-1.0, 3.65, 17.1);
        for _ in 0..128 {
            let mut inp = BTreeMap::new();
            inp.insert(
                PlayerId(1),
                FpsInput {
                    yaw_mrad: 3142, // +Z into stern transom windows
                    move_forward: 127,
                    buttons: BTN_JUMP | BTN_SPRINT,
                    ..Default::default()
                },
            );
            sim.tick(inp);
        }
        assert!(
            sim.world.get(p1).unwrap().position.z <= 18.0,
            "stern window mullions/lintel must contain player capsule inside cabin, got z={}",
            sim.world.get(p1).unwrap().position.z
        );

        // Entering the exterior ocean kill trigger eliminates the player immediately, while Orlop stays dry.
        sim.world.get_mut(p1).unwrap().position = Vec3::new(15.0, -2.5, 0.0);
        let evs = sim.tick(BTreeMap::new());
        assert!(!sim.state.stats[&p1].alive);
        assert!(evs.iter().any(|e| matches!(
            e,
            FpsEvent::Eliminated {
                attacker: PlayerId(1),
                victim: PlayerId(1),
                ..
            }
        )));
    }

    #[test]
    fn blacktide_pgmap_doors_brig_bars_hammocks_and_companionways() {
        let path =
            std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../maps/blacktide.pgmap");
        let bytes = std::fs::read(&path).expect("blacktide.pgmap must exist");
        let pg = pgmap::PgMap::decode(&bytes).expect("blacktide.pgmap must decode");
        let geom = pgmap::MapGeometry::build(&pg).expect("blacktide BVH must build");

        // 1. Swung-open door leaves block raycasts while doorway channels keep >= 1.60 m clearance.
        let door_hits = [
            ("great_cabin_port", Vec3::new(-2.4, 4.5, 13.9), Vec3::X, 1.0),
            (
                "great_cabin_stbd",
                Vec3::new(1.2, 4.5, 13.9),
                Vec3::NEG_X,
                1.0,
            ),
            ("brig_gate", Vec3::new(-1.25, -2.0, -14.2), Vec3::Z, 1.0),
            ("magazine_door", Vec3::new(2.4, -2.0, 14.8), Vec3::Z, 1.0),
            ("armory_door", Vec3::new(3.0, 1.2, -14.15), Vec3::X, 1.0),
            ("crew_mess_door", Vec3::new(-2.4, 1.2, 14.15), Vec3::X, 1.0),
            ("galley_door", Vec3::new(1.4, 4.5, -13.95), Vec3::X, 1.0),
        ];
        for (label, origin, dir, max_d) in door_hits {
            assert!(
                geom.raycast(origin, dir, max_d).is_some(),
                "{label} open leaf must block raycasts"
            );
        }
        // Check >= 1.60 m clear width across every doorway.
        for x in [-1.40_f32, -0.60, 0.20] {
            assert!(
                geom.raycast(Vec3::new(x, 4.5, 12.6), Vec3::Z, 2.2)
                    .is_none(),
                "great cabin doorway must be clear at x={x}"
            );
        }
        for z in [-15.30_f32, -14.50, -13.70] {
            assert!(
                geom.raycast(Vec3::new(-2.5, -2.0, z), Vec3::X, 2.0)
                    .is_none(),
                "brig doorway must be clear at z={z}"
            );
        }
        for z in [13.70_f32, 14.50, 15.30] {
            assert!(
                geom.raycast(Vec3::new(1.0, -2.0, z), Vec3::X, 2.0)
                    .is_none(),
                "magazine doorway must be clear at z={z}"
            );
        }
        for x in [1.90_f32, 2.70, 3.50] {
            assert!(
                geom.raycast(Vec3::new(x, 1.2, -12.8), Vec3::NEG_Z, 2.0)
                    .is_none(),
                "armory doorway must be clear at x={x}"
            );
        }
        for x in [-3.50_f32, -2.70, -1.90] {
            assert!(
                geom.raycast(Vec3::new(x, 1.2, 12.8), Vec3::Z, 2.0)
                    .is_none(),
                "crew mess doorway must be clear at x={x}"
            );
        }
        for x in [0.30_f32, 1.10, 1.90] {
            assert!(
                geom.raycast(Vec3::new(x, 4.5, -12.6), Vec3::NEG_Z, 2.0)
                    .is_none(),
                "galley doorway must be clear at x={x}"
            );
        }

        // 2. Brig vertical iron bars and horizontal crossbar (y = -1.12) block, while slot gap stays open.
        assert!(
            geom.raycast(Vec3::new(-5.81, -1.5, -11.5), Vec3::NEG_Z, 3.0)
                .is_some()
        );
        assert!(
            geom.raycast(Vec3::new(-5.47, -1.5, -11.5), Vec3::NEG_Z, 3.0)
                .is_some()
        );
        assert!(
            geom.raycast(Vec3::new(-5.64, -1.12, -11.5), Vec3::NEG_Z, 3.0)
                .is_some()
        );
        assert!(
            geom.raycast(Vec3::new(-5.64, -1.5, -11.5), Vec3::NEG_Z, 3.0)
                .is_none()
        );
        assert!(
            geom.raycast(Vec3::new(-1.0, -1.5, -17.13), Vec3::NEG_X, 2.0)
                .is_some()
        );
        assert!(
            geom.raycast(Vec3::new(-1.0, -1.12, -16.96), Vec3::NEG_X, 2.0)
                .is_some()
        );
        assert!(
            geom.raycast(Vec3::new(-1.0, -1.5, -16.96), Vec3::NEG_X, 2.0)
                .is_none()
        );

        // 3. Shoulder-height hammock cradles block at y = 1.56 while Gun Deck center corridor stays clear.
        for &(hx, hz) in &[
            (-6.05_f32, -15.30_f32),
            (-4.75, -15.30),
            (6.05, -5.30),
            (4.75, -5.30),
            (-6.05, 5.30),
            (-4.75, 5.30),
            (6.05, 15.30),
            (4.75, 15.30),
        ] {
            assert!(
                geom.raycast(Vec3::new(hx, 1.56, hz - 1.2), Vec3::Z, 1.0)
                    .is_some(),
                "hammock cradle at ({hx}, {hz}) must block shoulder-height ray"
            );
        }
        assert!(
            geom.raycast(Vec3::new(0.0, 1.56, -7.5), Vec3::Z, 9.0)
                .is_none(),
            "Gun Deck central corridor must stay clear of hammocks"
        );

        // 4. Companionway hood side walls block lateral falls on Main Deck, while stairs stay walkable.
        assert!(
            geom.raycast(Vec3::new(-3.0, 4.6, -10.5), Vec3::NEG_X, 1.5)
                .is_some(),
            "fore port companionway wall must block lateral fall"
        );
        assert!(
            geom.raycast(Vec3::new(3.0, 4.6, 10.5), Vec3::X, 1.5)
                .is_some(),
            "aft starboard companionway wall must block lateral fall"
        );

        let cfg = FpsConfig {
            map: Some(FpsMap {
                name: pg.name,
                half_extent: pg.half_extent,
                spawns: pg.spawns,
                obstacles: Vec::new(),
            }),
            geometry: Some(Arc::new(geom)),
            ..FpsConfig::test_fixture()
        };
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 101, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];

        // Walk up Fore Port stairs from Gun Deck (y = 0) to Main Deck (y = 3.6).
        sim.world.get_mut(p1).unwrap().position = Vec3::new(-5.5, 0.05, -6.5);
        sim.world.get_mut(p1).unwrap().velocity = Vec3::ZERO;
        for _ in 0..384 {
            let mut inp = BTreeMap::new();
            inp.insert(
                PlayerId(1),
                FpsInput {
                    yaw_mrad: 0, // -Z up Fore Port stairs
                    move_forward: 127,
                    ..Default::default()
                },
            );
            sim.tick(inp);
        }
        let fore_top = sim.world.get(p1).unwrap().position;
        assert!(
            fore_top.y >= 3.55 && fore_top.z <= -14.2,
            "Fore Port companionway stairs must reach Main Deck cleanly, got {fore_top:?}"
        );

        // Walk up Aft Starboard stairs from Gun Deck (y = 0) to Main Deck (y = 3.6).
        sim.world.get_mut(p1).unwrap().position = Vec3::new(5.5, 0.05, 6.5);
        sim.world.get_mut(p1).unwrap().velocity = Vec3::ZERO;
        for _ in 0..384 {
            let mut inp = BTreeMap::new();
            inp.insert(
                PlayerId(1),
                FpsInput {
                    yaw_mrad: 3142, // +Z up Aft Starboard stairs
                    move_forward: 127,
                    ..Default::default()
                },
            );
            sim.tick(inp);
        }
        let aft_top = sim.world.get(p1).unwrap().position;
        assert!(
            aft_top.y >= 3.55 && aft_top.z >= 14.2,
            "Aft Starboard companionway stairs must reach Main Deck cleanly, got {aft_top:?}"
        );
    }

    #[test]
    fn pvp_horizontal_separation_pushes_overlapping_players_apart_without_wall_tunneling() {
        let mut cfg = FpsConfig::test_fixture();
        let map = cfg.map.as_mut().unwrap();
        map.half_extent = 10.0;
        map.obstacles = vec![Aabb::new(
            Vec3::new(-1.0, 0.0, -5.0),
            Vec3::new(0.0, 3.0, 5.0),
        )];
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 21, 128);
        sim.join(PlayerId(1), &JoinData::default());
        sim.join(PlayerId(2), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];
        let p2 = sim.state.players[&PlayerId(2)];

        // Overlap two alive players near the obstacle's +X face (x = 0.0, capsule_radius = 0.4).
        sim.world.get_mut(p1).unwrap().position = Vec3::new(0.45, 0.0, 0.0);
        sim.world.get_mut(p2).unwrap().position = Vec3::new(0.55, 0.0, 0.0);
        for _ in 0..8 {
            sim.tick(BTreeMap::new());
        }
        let pos1 = sim.world.get(p1).unwrap().position;
        let pos2 = sim.world.get(p2).unwrap().position;
        let horiz_dist = (pos2.x - pos1.x).hypot(pos2.z - pos1.z);
        assert!(
            horiz_dist >= 0.79,
            "overlapping players should separate to ~2*radius (0.8), got {horiz_dist}"
        );
        assert!(
            pos1.x >= 0.39 && pos2.x <= 9.61,
            "separation must not push players into obstacle or past half_extent: p1={pos1:?}, p2={pos2:?}"
        );
        assert!(sim.state.stats[&p1].grounded);
        assert!(sim.state.stats[&p2].grounded);
    }

    #[test]
    fn join_and_respawn_orient_player_yaw_toward_origin() {
        let mut cfg = FpsConfig {
            respawn_delay_secs: 0.05,
            ..FpsConfig::test_fixture()
        };
        cfg.map.as_mut().unwrap().spawns = vec![
            SpawnPoint {
                position: [0.0, 0.0, 15.0],
                team: 1,
            },
            SpawnPoint {
                position: [-10.0, 0.0, 0.0],
                team: 2,
            },
        ];
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 22, 128);
        sim.join(PlayerId(1), &JoinData::default());
        sim.join(PlayerId(2), &JoinData::default());

        let e1 = sim.state.players[&PlayerId(1)];
        let e2 = sim.state.players[&PlayerId(2)];

        // Player 1 at (0, 0, 15) should face -Z (toward origin).
        let dir1 = look_dir(sim.state.stats[&e1].yaw, 0.0);
        assert!(
            dir1.dot(Vec3::NEG_Z) > 0.999,
            "expected -Z look_dir from (0,0,15), got {dir1:?}"
        );

        // Player 2 at (-10, 0, 0) should face +X (toward origin).
        let dir2 = look_dir(sim.state.stats[&e2].yaw, 0.0);
        assert!(
            dir2.dot(Vec3::X) > 0.999,
            "expected +X look_dir from (-10,0,0), got {dir2:?}"
        );

        // Kill Player 2 while looking elsewhere and verify respawn re-orients toward origin.
        {
            let ps2 = sim.state.stats.get_mut(&e2).unwrap();
            ps2.yaw = 0.0;
            ps2.pitch = 0.7;
            ps2.alive = false;
            ps2.respawn_timer = 0.02;
        }
        for _ in 0..5 {
            sim.tick(BTreeMap::new());
            if sim.state.stats[&e2].alive {
                break;
            }
        }
        let ps2 = &sim.state.stats[&e2];
        assert!(ps2.alive, "player 2 should have respawned");
        assert_eq!(ps2.pitch, 0.0);
        let respawn_dir2 = look_dir(ps2.yaw, ps2.pitch);
        assert!(
            respawn_dir2.dot(Vec3::X) > 0.999,
            "expected respawn look_dir toward +X origin, got {respawn_dir2:?}"
        );
    }

    #[test]
    fn crouch_slows_movement_and_overrides_sprint() {
        let mut cfg = FpsConfig::test_fixture();
        cfg.map.as_mut().unwrap().obstacles.clear();
        assert!(
            cfg.crouch_speed < 0.45 * cfg.walk_speed,
            "crouch speed must be noticeably slower than walk speed"
        );
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg.clone(), 31, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];
        sim.world.get_mut(p1).unwrap().position = Vec3::ZERO;

        let mut walk_inp = BTreeMap::new();
        walk_inp.insert(
            PlayerId(1),
            FpsInput {
                move_forward: 127,
                ..Default::default()
            },
        );
        for _ in 0..64 {
            sim.tick(walk_inp.clone());
        }
        let walk_dist = -sim.world.get(p1).unwrap().position.z;

        sim.world.get_mut(p1).unwrap().position = Vec3::ZERO;
        let mut crouch_sprint_inp = BTreeMap::new();
        crouch_sprint_inp.insert(
            PlayerId(1),
            FpsInput {
                move_forward: 127,
                buttons: BTN_CROUCH | BTN_SPRINT | BTN_JUMP,
                ..Default::default()
            },
        );
        for _ in 0..64 {
            sim.tick(crouch_sprint_inp.clone());
        }
        let crouch_pos = sim.world.get(p1).unwrap().position;
        let crouch_dist = -crouch_pos.z;
        assert!(sim.state.stats[&p1].crouched);
        assert!(
            crouch_pos.y <= 0.01,
            "jump must be suppressed while crouched, got y={}",
            crouch_pos.y
        );
        assert!(
            crouch_dist < 0.45 * walk_dist && (crouch_dist - cfg.crouch_speed * 0.5).abs() < 0.15,
            "crouch+sprint must move at crouch_speed (~{}m), got {crouch_dist}m vs walk {walk_dist}m",
            cfg.crouch_speed * 0.5
        );
    }

    #[test]
    fn crouch_stand_up_blocked_under_low_obstacle_then_uncrouches_outside() {
        let mut cfg = FpsConfig::test_fixture();
        cfg.map.as_mut().unwrap().obstacles = vec![Aabb::new(
            Vec3::new(-1.5, 1.45, -1.5),
            Vec3::new(1.5, 1.90, 1.5),
        )];
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg, 32, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];
        sim.world.get_mut(p1).unwrap().position = Vec3::ZERO;

        let mut crouch_inp = BTreeMap::new();
        crouch_inp.insert(
            PlayerId(1),
            FpsInput {
                buttons: BTN_CROUCH,
                ..Default::default()
            },
        );
        sim.tick(crouch_inp);
        assert!(sim.state.stats[&p1].crouched);

        // Releasing BTN_CROUCH directly under the low ceiling keeps the player crouched.
        for _ in 0..8 {
            sim.tick(BTreeMap::new());
        }
        assert!(
            sim.state.stats[&p1].crouched,
            "player must stay crouched under overhead obstacle (min.y = 1.45)"
        );

        // Move out from under the obstacle; player automatically stands up.
        sim.world.get_mut(p1).unwrap().position = Vec3::new(3.0, 0.0, 0.0);
        sim.tick(BTreeMap::new());
        assert!(
            !sim.state.stats[&p1].crouched,
            "player must stand up once clear of overhead obstacle"
        );
    }

    #[test]
    fn crouched_target_ducks_standing_headshot_and_takes_crouched_headshot() {
        let mut cfg = FpsConfig::test_fixture();
        cfg.map.as_mut().unwrap().obstacles.clear();
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), cfg.clone(), 33, 128);
        sim.join(PlayerId(1), &JoinData::default());
        sim.join(PlayerId(2), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];
        let p2 = sim.state.players[&PlayerId(2)];

        sim.world.get_mut(p1).unwrap().position = Vec3::new(0.0, 0.0, 0.0);
        sim.world.get_mut(p2).unwrap().position = Vec3::new(0.0, 0.0, -6.0);

        // Put target (Player 2) into crouch.
        let mut crouch_p2 = BTreeMap::new();
        crouch_p2.insert(
            PlayerId(2),
            FpsInput {
                buttons: BTN_CROUCH,
                ..Default::default()
            },
        );
        sim.tick(crouch_p2);
        assert!(sim.state.stats[&p2].crouched);

        // Standing shooter fires horizontally at y = 1.60 (standing head height ~1.62) -> misses crouched target!
        let mut standing_shot = BTreeMap::new();
        standing_shot.insert(
            PlayerId(1),
            FpsInput {
                yaw_mrad: 0,
                pitch_mrad: 3, // aims at y ~ 1.62 at 6m
                buttons: BTN_FIRE,
                ..Default::default()
            },
        );
        standing_shot.insert(
            PlayerId(2),
            FpsInput {
                buttons: BTN_CROUCH,
                ..Default::default()
            },
        );
        let ev_miss = sim.tick(standing_shot);
        assert!(
            !ev_miss.iter().any(|e| matches!(e, FpsEvent::Hit { .. })),
            "standing head-height shot must miss crouched target"
        );

        // Advance past Flintlock cooldown and crouch shooter so eye is at y = 1.05, aiming at y ~ 1.07.
        for _ in 0..180 {
            let mut hold = BTreeMap::new();
            hold.insert(
                PlayerId(2),
                FpsInput {
                    buttons: BTN_CROUCH,
                    ..Default::default()
                },
            );
            sim.tick(hold);
        }
        let mut crouched_shot = BTreeMap::new();
        crouched_shot.insert(
            PlayerId(1),
            FpsInput {
                yaw_mrad: 0,
                pitch_mrad: 3, // from eye y = 1.05 -> y ~ 1.07 at 6m (crouched head center = 1.25 - 0.18 = 1.07)
                buttons: BTN_CROUCH | BTN_FIRE,
                ..Default::default()
            },
        );
        crouched_shot.insert(
            PlayerId(2),
            FpsInput {
                buttons: BTN_CROUCH,
                ..Default::default()
            },
        );
        let ev_hit = sim.tick(crouched_shot);
        assert!(
            ev_hit.iter().any(|e| matches!(
                e,
                FpsEvent::Hit {
                    attacker: PlayerId(1),
                    victim: PlayerId(2),
                    zone: HitZone::Head,
                    ..
                }
            )),
            "crouched head-height shot must register HitZone::Head, got {ev_hit:?}"
        );
    }

    #[test]
    fn write_and_read_entity_round_trips_alive_and_crouched_in_31_bytes() {
        let mut sim = Sim::<FpsRules>::new(&MapData::default(), FpsConfig::test_fixture(), 34, 128);
        sim.join(PlayerId(1), &JoinData::default());
        let p1 = sim.state.players[&PlayerId(1)];

        let mut crouch_inp = BTreeMap::new();
        crouch_inp.insert(
            PlayerId(1),
            FpsInput {
                buttons: BTN_CROUCH,
                ..Default::default()
            },
        );
        sim.tick(crouch_inp);

        let mut w = FieldWriter::default();
        FpsRules::write_entity(&sim.state, &sim.world, p1, &mut w);
        let bytes = w.as_bytes();
        assert_eq!(bytes.len(), 31);
        let decoded = read_entity(&mut sim::FieldReader::new(bytes)).expect("decode entity");
        assert!(decoded.alive);
        assert!(decoded.crouched);

        // When dead, crouched bit must be cleared on the wire.
        sim.state.stats.get_mut(&p1).unwrap().alive = false;
        let mut w_dead = FieldWriter::default();
        FpsRules::write_entity(&sim.state, &sim.world, p1, &mut w_dead);
        let decoded_dead =
            read_entity(&mut sim::FieldReader::new(w_dead.as_bytes())).expect("decode dead entity");
        assert!(!decoded_dead.alive);
        assert!(!decoded_dead.crouched);
    }

    #[test]
    fn arena_toml_fixture_matches_expected_geometry_and_spawns() {
        let from_file = FpsMap::test_fixture();

        assert_eq!(from_file.name, "arena-default");
        assert_eq!(from_file.half_extent.to_bits(), 40.0_f32.to_bits());
        let expected_obstacles = [
            Aabb::new(Vec3::new(-2.0, 0.0, -2.0), Vec3::new(2.0, 3.0, 2.0)),
            Aabb::new(Vec3::new(8.0, 0.0, -4.0), Vec3::new(14.0, 1.2, 4.0)),
        ];
        assert_eq!(from_file.obstacles.len(), expected_obstacles.len());
        for (a, b) in from_file.obstacles.iter().zip(&expected_obstacles) {
            for (x, y) in a.min.iter().zip(&b.min) {
                assert_eq!(x.to_bits(), y.to_bits());
            }
            for (x, y) in a.max.iter().zip(&b.max) {
                assert_eq!(x.to_bits(), y.to_bits());
            }
        }
        let expected_spawns = [
            ([-15.0_f32, 0.0, -15.0], 1_u8),
            ([-15.0, 0.0, 15.0], 1),
            ([15.0, 0.0, 15.0], 2),
            ([15.0, 0.0, -15.0], 2),
        ];
        assert_eq!(from_file.spawns.len(), expected_spawns.len());
        for (s, (pos, team)) in from_file.spawns.iter().zip(&expected_spawns) {
            for (x, y) in s.position.iter().zip(pos) {
                assert_eq!(x.to_bits(), y.to_bits());
            }
            assert_eq!(s.team, *team);
        }
    }

    #[test]
    fn config_validate_fixture_and_invalid_cases() {
        assert!(FpsConfig::test_fixture().validate().is_ok());

        let mut no_map = FpsConfig::test_fixture();
        no_map.map = None;
        let err = no_map.validate().unwrap_err();
        assert!(err.contains("map"), "unexpected err: {err}");
        assert!(no_map.validate_params().is_ok());

        let cfg = FpsConfig {
            walk_speed: 0.0,
            ..FpsConfig::test_fixture()
        };
        let err = cfg.validate().unwrap_err();
        assert!(err.contains("walk_speed"), "unexpected err: {err}");

        let mut cfg = FpsConfig::test_fixture();
        cfg.map.as_mut().unwrap().spawns.clear();
        let err = cfg.validate().unwrap_err();
        assert!(err.contains("map"), "unexpected err: {err}");

        let mut cfg = FpsConfig::test_fixture();
        cfg.capsule_radius = cfg.map.as_ref().unwrap().half_extent;
        let err = cfg.validate().unwrap_err();
        assert!(err.contains("capsule_radius"), "unexpected err: {err}");
    }

    #[test]
    fn settings_toml_defaults_in_range_and_basic_list() {
        let schema = config::settings::parse(SETTINGS_TOML).expect("valid settings.toml");
        let defaults = config::settings::defaults_table(&schema);
        let checked =
            config::settings::check(&schema, &defaults).expect("defaults must pass check()");
        assert!(checked.unknown.is_empty());
        let from_settings: FpsConfig = toml::Value::Table(checked.table)
            .try_into()
            .expect("settings defaults deserialize into FpsConfig");
        assert!(from_settings.validate_params().is_ok());

        let basic: Vec<&str> = schema
            .iter()
            .filter(|s| s.level == config::settings::Level::Basic)
            .map(|s| s.path.as_str())
            .collect();
        assert_eq!(
            basic,
            vec![
                "mode",
                "score_limit",
                "friendly_fire",
                "respawn_delay_secs",
                "max_health",
            ]
        );
    }

    #[test]
    fn settings_toml_covers_all_fps_config_fields() {
        let schema = config::settings::parse(SETTINGS_TOML).expect("valid settings.toml");
        let val = toml::Value::try_from(FpsConfig::test_fixture()).expect("serialize FpsConfig");
        let table = val.as_table().expect("FpsConfig must serialize as table");
        let checked = config::settings::check(&schema, table)
            .expect("settings.toml must cover every scalar leaf");
        assert!(
            checked.unknown.is_empty(),
            "FpsConfig has fields missing from settings.toml: {:?}",
            checked.unknown
        );
    }

    #[test]
    fn settings_toml_numeric_bounds_validate() {
        let schema = config::settings::parse(SETTINGS_TOML).expect("valid settings.toml");
        let base = config::settings::defaults_table(&schema);
        let map = FpsMap::test_fixture();

        for spec in &schema {
            for (bound_name, bound_val) in [("min", spec.min), ("max", spec.max)] {
                let Some(v) = bound_val else { continue };
                let toml_bound = match spec.default {
                    toml::Value::Integer(_) => toml::Value::Integer(v as i64),
                    toml::Value::Float(_) => toml::Value::Float(v),
                    _ => continue,
                };
                let mut tbl = base.clone();
                tbl.insert(spec.path.clone(), toml_bound.clone());
                let checked = config::settings::check(&schema, &tbl)
                    .unwrap_or_else(|e| panic!("{} {bound_name} failed check(): {e}", spec.path));
                assert!(
                    checked.unknown.is_empty(),
                    "{} {bound_name} produced unknown keys: {:?}",
                    spec.path,
                    checked.unknown
                );
                let mut cfg: FpsConfig = toml::Value::Table(checked.table)
                    .try_into()
                    .unwrap_or_else(|e| {
                        panic!("{} {bound_name} failed deserialize: {e}", spec.path)
                    });
                cfg.map = Some(map.clone());
                cfg.validate().unwrap_or_else(|e| {
                    panic!(
                        "{} {bound_name} ({toml_bound}) failed validate(): {e}",
                        spec.path
                    )
                });
            }
        }
    }
}
