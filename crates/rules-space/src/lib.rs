//! Configurable, deterministic space-MMO combat ruleset (`rules-space`).
//!
//! Covers:
//! - 6DOF flight: thrust, boost, pitch/yaw/roll rotation, flight-assist damping, speed limits.
//! - Swept-segment CCD collisions against stations/asteroids and ships.
//! - Weapons: hitscan lasers (with bounded lag-comp rewind), ballistic projectiles,
//!   and homing missiles (explicitly no lag-comp rewind), with heat/energy, ammo & reload.
//! - Hull, regenerating shields, damage multipliers, safe/PvP zones, destruction,
//!   configurable cargo loss policy, and station respawn.
//! - Deterministic NPC controllers (patrols & pirates) and presentation-only events.
//!
//! Server-only deps (`tokio`, `sqlx`) are forbidden so this crate can be shared with Godot.

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::sync::Arc;

use glam::{Quat, Vec3};
use rand_core::RngCore;
use serde::{Deserialize, Serialize};
use sim::{
    Entity, EntityId, FieldWriter, GameRules, JoinData, MapData, PlayerId, Replication, Schema,
    StepCtx, Wire, World,
};
use spatial::SpatialGrid;

pub mod assault;
pub mod carriers;
pub mod map;

pub use map::SpaceMap;

/// Embedded gameplay settings schema, defaults, and panel metadata for `rules-space`.
pub const SETTINGS_TOML: &str = include_str!("../settings.toml");

pub use assault::{
    AssaultConfig, FlakConfig, KindStats, SubsystemStats, TORPEDO_COOLDOWN, TORPEDO_MAX_AMMO,
    TorpedoConfig, kind_hit_radius, kind_max_hp, laser_hit_radius,
};

/// `Control::RulesData` payload tag for server-authoritative ammo (`[TAG_AMMO_V1, missiles, torpedoes]`).
pub const TAG_AMMO_V1: u8 = 1;

pub fn encode_ammo_payload(missiles: u8, torpedoes: u8) -> Vec<u8> {
    vec![TAG_AMMO_V1, missiles, torpedoes]
}

pub fn decode_ammo_payload(payload: &[u8]) -> Option<(u8, u8)> {
    match payload {
        [TAG_AMMO_V1, missiles, torpedoes] => Some((*missiles, *torpedoes)),
        _ => None,
    }
}

/// Max primary-fire gimbal angle from the ship nose in Carrier Assault (24° client + 2° tolerance).
const CARRIERS_GIMBAL_MAX_RAD: f32 = 26.0 * std::f32::consts::PI / 180.0;

fn clamp_dir_to_cone(dir: Vec3, nose: Vec3, max_rad: f32) -> Vec3 {
    let cos_max = max_rad.cos();
    let dot = dir.dot(nose);
    if dot >= cos_max {
        return dir;
    }
    let perp = dir - nose * dot;
    if perp.length_squared() <= 1e-8 {
        return nose;
    }
    (nose * cos_max + perp.normalize() * max_rad.sin()).normalize()
}

pub const KIND_FIGHTER: u8 = 0;
pub const KIND_BOMBER: u8 = 1;
pub const KIND_SHIELD_GEN: u8 = 2;
pub const KIND_CARRIER_TURRET: u8 = 3;
pub const KIND_CARRIER_CORE: u8 = 4;
pub const KIND_TORPEDO: u8 = 5;
pub const KIND_CARRIER_ENGINE: u8 = 6;
pub const KIND_PLASMA: u8 = 7;

pub const TEAM_AURORA: u8 = 1;
pub const TEAM_BASTION: u8 = 2;

pub const BTN_FIRE_LASER: u8 = 1 << 0;
pub const BTN_FIRE_BALLISTIC: u8 = 1 << 1;
pub const BTN_FIRE_MISSILE: u8 = 1 << 2;
pub const BTN_BOOST: u8 = 1 << 3;
pub const BTN_FLIGHT_ASSIST_OFF: u8 = 1 << 4;

/// Shield management command packed into `SpaceInput.buttons` bits `5..=7`.
pub const SHIELD_CMD_SHIFT: u8 = 5;
pub const SHIELD_CMD_MASK: u8 = 0b111 << SHIELD_CMD_SHIFT;
pub const SHIELD_CMD_NONE: u8 = 0;
pub const SHIELD_CMD_EQUALIZE: u8 = 1;
pub const SHIELD_CMD_FRONT: u8 = 2;
pub const SHIELD_CMD_REAR: u8 = 3;
pub const SHIELD_CMD_LEFT: u8 = 4;
pub const SHIELD_CMD_RIGHT: u8 = 5;
/// Toggle hangar landing / launch (packed in `SpaceInput.buttons` bits `5..=7`).
pub const CMD_DOCK_TOGGLE: u8 = 6;

/// Encoded dock phase in the 36th entity wire byte (bits `0..=1`).
pub const DOCK_NONE: u8 = 0;
pub const DOCK_APPROACH: u8 = 1;
pub const DOCK_LANDED: u8 = 2;

const DOCK_THRUST_THRESHOLD: f32 = 64.0;
const DOCK_AUTO_LAND_SPEED: f32 = 15.0;
const DOCK_AUTO_LAND_THRUST_MAX: f32 = 8.0;
const DOCK_AUTO_LAND_SECS: f32 = 1.0;
const DOCK_APPROACH_SPEED: f32 = 25.0;
const DOCK_APPROACH_DESCENT_SPEED: f32 = 18.0;
const DOCK_EXTERIOR_TO_MOUTH_SPEED: f32 = 65.0;
const DOCK_EXTERIOR_INTO_BAY_SPEED: f32 = 35.0;
const DOCK_LAUNCH_SPEED_FRAC: f32 = 0.7;
const DOCK_REPAIR_RATE_PER_SEC: f32 = 25.0;

/// Wire `aux` bit indicating an active exterior docking approach (`ToMouth` or `IntoBay`).
pub const AUX_DOCK_EXTERIOR: u8 = 1 << 2;
/// Wire `aux` bit on `KIND_CARRIER_TURRET` entities indicating an active engaged target.
pub const AUX_TURRET_ENGAGED: u8 = 1 << 7;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum DockPhase {
    #[default]
    None = DOCK_NONE,
    Approach = DOCK_APPROACH,
    Landed = DOCK_LANDED,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ApproachStage {
    #[default]
    Descend,
    ToMouth,
    IntoBay,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct DockState {
    pub phase: DockPhase,
    pub stage: ApproachStage,
    pub ticks: u16,
    pub pad: Vec3,
    pub mouth: Vec3,
    pub above_pad: Vec3,
    pub repair_left: f32,
    pub armed: bool,
    pub prev_thrust_active: bool,
}

impl DockState {
    fn landed(pad: Vec3) -> Self {
        Self {
            phase: DockPhase::Landed,
            stage: ApproachStage::Descend,
            ticks: 0,
            pad,
            mouth: Vec3::ZERO,
            above_pad: Vec3::ZERO,
            repair_left: 0.0,
            armed: false,
            // Throttle held across a respawn/round reset must be released before it can launch.
            prev_thrust_active: true,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bitcode::Encode, bitcode::Decode)]
pub struct SpaceInput {
    pub thrust_x: i8,
    pub thrust_y: i8,
    pub thrust_z: i8,
    pub pitch: i8,
    pub yaw: i8,
    /// Roll rate in classic mode; in carriers mode, the client ship's absolute roll angle
    /// encoded as `round(roll_rad / PI * 127)` clamped to `[-127, 127]` (positive = right wing down).
    pub roll: i8,
    pub buttons: u8,
    /// Client-observed server tick used for bounded lag-compensation rewind on hitscan shots.
    pub client_tick: u32,
    /// Octahedral 3D aim direction; `(0, 0)` means "not provided".
    pub aim_oct_x: i16,
    pub aim_oct_y: i16,
    /// Explicit hostile fighter/bomber/torpedo owner id for AF missile lock (`0` = server cone).
    pub missile_target: u32,
    /// Octahedral 3D ship nose direction; `(0, 0)` means "not provided".
    pub nose_oct_x: i16,
    pub nose_oct_y: i16,
}

impl Wire for SpaceInput {}

const OCT_SCALE: f32 = 32767.0;

fn sign_or_one(v: f32) -> f32 {
    if v < 0.0 { -1.0 } else { 1.0 }
}

/// Octahedral-encodes a direction; every non-zero direction maps to a non-`(0, 0)` pair.
pub fn encode_aim_oct(dir: [f32; 3]) -> (i16, i16) {
    let [x, y, z] = dir;
    let norm = x.abs() + y.abs() + z.abs();
    if norm <= 1e-9 {
        return (1, 0);
    }
    let (mut u, mut v) = (x / norm, y / norm);
    if z < 0.0 {
        (u, v) = (
            (1.0 - v.abs()) * sign_or_one(u),
            (1.0 - u.abs()) * sign_or_one(v),
        );
    }
    let q = |c: f32| (c * OCT_SCALE).round().clamp(-OCT_SCALE, OCT_SCALE) as i16;
    match (q(u), q(v)) {
        (0, 0) => (1, 0),
        pair => pair,
    }
}

/// Inverse of [`encode_aim_oct`]; `None` for the reserved `(0, 0)` "no aim" pair.
pub fn decode_aim_oct(ox: i16, oy: i16) -> Option<[f32; 3]> {
    if (ox, oy) == (0, 0) {
        return None;
    }
    let (mut u, mut v) = (f32::from(ox) / OCT_SCALE, f32::from(oy) / OCT_SCALE);
    let z = 1.0 - u.abs() - v.abs();
    if z < 0.0 {
        (u, v) = (
            (1.0 - v.abs()) * sign_or_one(u),
            (1.0 - u.abs()) * sign_or_one(v),
        );
    }
    Some(Vec3::new(u, v, z).normalize().to_array())
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum WeaponKind {
    Laser,
    Ballistic,
    Missile,
}

/// Presentation-only events (audio, VFX, UI); never drive authoritative outcomes.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum SpaceEvent {
    WeaponFired {
        shooter: PlayerId,
        weapon: WeaponKind,
    },
    Hit {
        attacker: PlayerId,
        victim: PlayerId,
        weapon: WeaponKind,
        shield_damage: f32,
        hull_damage: f32,
    },
    ShieldBroken {
        victim: PlayerId,
    },
    Destroyed {
        attacker: Option<PlayerId>,
        victim: PlayerId,
        cargo_lost: u32,
    },
    Respawned {
        player: PlayerId,
        position: Vec3,
    },
    Collision {
        player: PlayerId,
        impact_speed: f32,
    },
}

impl Wire for SpaceEvent {}

impl std::fmt::Display for SpaceEvent {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Obstacle {
    pub center: [f32; 3],
    pub radius: f32,
    pub is_station: bool,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct SpaceConfig {
    pub max_speed: f32,
    pub boost_multiplier: f32,
    pub thrust_accel: f32,
    pub rot_speed: f32,
    pub damping: f32,
    pub ship_radius: f32,
    pub laser_damage: f32,
    pub laser_range: f32,
    /// Forward-cone lock range of homing missiles.
    pub missile_lock_range: f32,
    pub laser_cooldown: f32,
    pub laser_heat: f32,
    pub ballistic_damage: f32,
    pub ballistic_speed: f32,
    pub ballistic_cooldown: f32,
    pub ballistic_ttl: f32,
    pub missile_damage: f32,
    pub missile_speed: f32,
    pub missile_turn_rate: f32,
    pub missile_cooldown: f32,
    pub missile_ttl: f32,
    pub max_heat: f32,
    pub heat_cool_rate: f32,
    pub max_ammo: u16,
    pub reload_secs: f32,
    /// Bounded lag-compensation rewind window in milliseconds (applies to laser only; never missiles).
    pub rewind_max_ms: u32,
    pub max_hull: f32,
    pub max_shield: f32,
    pub shield_regen_per_sec: f32,
    pub shield_regen_delay: f32,
    pub shield_damage_mult: f32,
    pub hull_damage_mult: f32,
    pub respawn_secs: f32,
    /// Fraction [0.0, 1.0] of carried cargo lost on ship destruction.
    pub cargo_drop_ratio: f32,
    /// Seconds allowed outside the map's `arena_radius` before the ship is destroyed.
    pub out_of_bounds_secs: f32,
    pub npc_patrols: u32,
    pub npc_pirates: u32,
    /// Carrier Assault balance parameters (timers, torpedoes, flak, subsystem stats).
    pub assault: assault::AssaultConfig,
    /// Data-driven map loaded from `maps/*.toml` (required before `validate()` / `init()`).
    #[serde(skip)]
    pub map: Option<Arc<SpaceMap>>,
}

/// Upper bound on lag-compensation rewind window in milliseconds (matches `rules-fps`).
const MAX_REWIND_MS: u32 = 5_000;
/// Upper bound on ship collision radius in metres (matches `assault::AssaultConfig::validate`).
const MAX_SHIP_RADIUS: f32 = 250.0;
/// Upper bound on map-scale distances and projectile speeds that feed spatial broadphase queries.
pub(crate) const MAX_MAP_RANGE: f32 = 20_000.0;
/// Upper bound on total NPC ships (`npc_patrols + npc_pirates`) spawned during `init`.
const MAX_NPCS: u32 = 256;
/// Upper bound on static arena obstacles iterated per ship/projectile/laser each tick.
pub(crate) const MAX_OBSTACLES: usize = 512;

impl SpaceConfig {
    /// Rejects non-finite, non-positive, or out-of-range values that could cause NaN,
    /// division-by-zero, panics, or oversized spatial broadphase queries.
    pub fn validate(&self) -> Result<(), String> {
        let pos = |name: &str, v: f32| {
            if v.is_finite() && v > 0.0 {
                Ok(())
            } else {
                Err(format!("{name} must be > 0"))
            }
        };
        let non_neg = |name: &str, v: f32| {
            if v.is_finite() && v >= 0.0 {
                Ok(())
            } else {
                Err(format!("{name} must be >= 0"))
            }
        };
        let pos_max = |name: &str, v: f32, max: f32| {
            if v.is_finite() && v > 0.0 && v <= max {
                Ok(())
            } else {
                Err(format!("{name} must be in (0, {max}]"))
            }
        };

        pos("max_speed", self.max_speed)?;
        pos("thrust_accel", self.thrust_accel)?;
        non_neg("damping", self.damping)?;
        pos("rot_speed", self.rot_speed)?;
        if !self.boost_multiplier.is_finite() || self.boost_multiplier < 1.0 {
            return Err("boost_multiplier must be >= 1".into());
        }
        pos_max("ship_radius", self.ship_radius, MAX_SHIP_RADIUS)?;
        pos_max("laser_range", self.laser_range, MAX_MAP_RANGE)?;
        pos_max("missile_lock_range", self.missile_lock_range, MAX_MAP_RANGE)?;
        non_neg("laser_damage", self.laser_damage)?;
        pos("laser_cooldown", self.laser_cooldown)?;
        non_neg("laser_heat", self.laser_heat)?;
        non_neg("ballistic_damage", self.ballistic_damage)?;
        pos_max("ballistic_speed", self.ballistic_speed, MAX_MAP_RANGE)?;
        pos("ballistic_cooldown", self.ballistic_cooldown)?;
        pos("ballistic_ttl", self.ballistic_ttl)?;
        non_neg("missile_damage", self.missile_damage)?;
        pos_max("missile_speed", self.missile_speed, MAX_MAP_RANGE)?;
        pos("missile_turn_rate", self.missile_turn_rate)?;
        pos("missile_cooldown", self.missile_cooldown)?;
        pos("missile_ttl", self.missile_ttl)?;
        pos("max_heat", self.max_heat)?;
        non_neg("heat_cool_rate", self.heat_cool_rate)?;
        non_neg("reload_secs", self.reload_secs)?;
        if self.rewind_max_ms > MAX_REWIND_MS {
            return Err(format!(
                "rewind_max_ms must be <= {MAX_REWIND_MS} (got {})",
                self.rewind_max_ms
            ));
        }
        pos("max_hull", self.max_hull)?;
        pos("max_shield", self.max_shield)?;
        non_neg("shield_regen_per_sec", self.shield_regen_per_sec)?;
        non_neg("shield_regen_delay", self.shield_regen_delay)?;
        non_neg("shield_damage_mult", self.shield_damage_mult)?;
        non_neg("hull_damage_mult", self.hull_damage_mult)?;
        non_neg("respawn_secs", self.respawn_secs)?;
        if !self.cargo_drop_ratio.is_finite() || !(0.0..=1.0).contains(&self.cargo_drop_ratio) {
            return Err("cargo_drop_ratio must be in [0, 1]".into());
        }
        non_neg("out_of_bounds_secs", self.out_of_bounds_secs)?;
        let total_npcs = self.npc_patrols.saturating_add(self.npc_pirates);
        if total_npcs > MAX_NPCS {
            return Err(format!(
                "npc_patrols + npc_pirates must be <= {MAX_NPCS} (got {total_npcs})"
            ));
        }
        let Some(map) = &self.map else {
            return Err("map: missing (set `map` in server.toml)".into());
        };
        map.validate()?;
        self.assault.validate()
    }

    /// Deserializes a complete `SpaceConfig` from a normalised TOML table (no runtime defaults).
    pub fn from_table(table: toml::Table) -> Result<Self, String> {
        toml::Value::Table(table)
            .try_into()
            .map_err(|e| e.to_string())
    }

    /// Default config parsed from [`SETTINGS_TOML`] and preloaded with [`SpaceMap::test_fixture`].
    #[cfg(any(test, feature = "test-support"))]
    pub fn test_fixture() -> Self {
        let settings =
            config::settings::parse(SETTINGS_TOML).expect("rules-space settings.toml must parse");
        let defaults = config::settings::defaults_table(&settings);
        let mut cfg = Self::from_table(defaults)
            .expect("rules-space settings.toml defaults must deserialize into SpaceConfig");
        cfg.map = Some(Arc::new(SpaceMap::test_fixture()));
        cfg.validate()
            .expect("rules-space test_fixture must pass validate()");
        cfg
    }
}

/// Ship collision radius in metres used by `settings.toml` defaults and client prediction.
pub const DEFAULT_SHIP_RADIUS: f32 = 4.0;

/// Result of resolving one carrier-hull contact along a ship step.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CarrierContact {
    /// Unit hull surface normal in server axes, pointing out of the hull.
    pub normal: Vec3,
    /// Ship position after being pushed out of every hull, in server metres.
    pub position: Vec3,
}

impl Schema for SpaceConfig {}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NpcRole {
    Patrol,
    Pirate,
}

#[derive(Clone, Debug)]
pub struct Ship {
    pub entity: EntityId,
    pub orientation: Quat,
    pub hull: f32,
    pub shield: f32,
    /// Directional FS2 shield quadrants `[front, rear, left, right]` (single source of truth).
    pub shield_quads: [f32; 4],
    /// Client-reported ship roll angle in radians (carriers mode; positive = right wing down).
    pub roll_rad: f32,
    pub shield_delay: f32,
    pub heat: f32,
    pub ammo: u16,
    pub reload_timer: f32,
    pub laser_cd: f32,
    pub ballistic_cd: f32,
    pub missile_cd: f32,
    pub missile_ammo: u8,
    pub cargo: u32,
    pub alive: bool,
    pub respawn_timer: f32,
    pub collision_stun: f32,
    pub out_of_bounds_timer: f32,
    pub npc: Option<NpcRole>,
    /// `0` without carriers; `1` Aurora, `2` Bastion.
    pub team: u8,
    pub kind: u8,
    is_bot: bool,
    pub torpedo_ammo: u8,
    pub torpedo_cooldown_timer: f32,
    /// Firing direction on carriers; the thrust frame stays `orientation`.
    pub aim_dir: Vec3,
    /// Previous tick's shield command; the server repeats stale inputs, so only edges apply.
    last_shield_cmd: u8,
    pub dock: DockState,
}

impl Ship {
    fn new(entity: EntityId, cfg: &SpaceConfig, npc: Option<NpcRole>) -> Self {
        let quad = cfg.max_shield * 0.25;
        Self {
            entity,
            orientation: Quat::IDENTITY,
            hull: cfg.max_hull,
            shield: cfg.max_shield,
            shield_quads: [quad; 4],
            roll_rad: 0.0,
            shield_delay: 0.0,
            heat: 0.0,
            ammo: cfg.max_ammo,
            reload_timer: 0.0,
            laser_cd: 0.0,
            ballistic_cd: 0.0,
            missile_cd: 0.0,
            missile_ammo: cfg.assault.missile_ammo,
            cargo: 100,
            alive: true,
            respawn_timer: 0.0,
            collision_stun: 0.0,
            out_of_bounds_timer: 0.0,
            npc,
            team: 0,
            kind: KIND_FIGHTER,
            is_bot: false,
            torpedo_ammo: cfg.assault.torpedo.max_ammo,
            torpedo_cooldown_timer: 0.0,
            aim_dir: Vec3::NEG_Z,
            last_shield_cmd: SHIELD_CMD_NONE,
            dock: DockState::default(),
        }
    }

    pub fn forward(&self) -> Vec3 {
        self.orientation * Vec3::NEG_Z
    }

    pub fn sync_shield(&mut self) {
        self.shield = self.shield_quads.iter().sum();
    }

    pub fn set_full_shields(&mut self, max_shield: f32) {
        let q = max_shield * 0.25;
        self.shield_quads = [q; 4];
        self.sync_shield();
    }

    pub fn clear_shields(&mut self) {
        self.shield_quads = [0.0; 4];
        self.sync_shield();
    }
}

#[derive(Clone, Debug)]
struct Projectile {
    owner: PlayerId,
    kind: WeaponKind,
    position: Vec3,
    velocity: Vec3,
    target: Option<PlayerId>,
    ttl: f32,
    team: u8,
}

pub struct SpaceState {
    pub ships: BTreeMap<PlayerId, Ship>,
    projectiles: Vec<Projectile>,
    /// Ring of `(tick, player_positions)` for bounded hitscan lag compensation.
    history: VecDeque<(u64, BTreeMap<PlayerId, Vec3>)>,
    /// Spatial index kept in sync each tick for O(local) hit and target lookups.
    pub grid: SpatialGrid,
    /// Join spawn point per player, reused on respawn.
    carriers_spawns: BTreeMap<PlayerId, Vec3>,
    /// Deterministic hangar landing pad per player.
    carriers_pads: BTreeMap<PlayerId, Vec3>,
    /// Per-player last-sent `(missile_ammo, torpedo_ammo)` for `drain_client_payloads`;
    /// never read in `step` (transport-side diff state, excluded from sim determinism).
    last_sent_ammo: BTreeMap<PlayerId, (u8, u8)>,
    assault: assault::Assault,
    pub(crate) map: Option<Arc<SpaceMap>>,
    cfg: SpaceConfig,
}

impl SpaceState {
    pub fn ship_of(&self, p: PlayerId) -> Option<&Ship> {
        self.ships.get(&p)
    }

    pub fn projectile_count(&self) -> usize {
        self.projectiles.len()
    }

    fn position_at_tick(&self, player: PlayerId, target_tick: u64) -> Option<Vec3> {
        self.history
            .iter()
            .rev()
            .find(|(t, _)| *t <= target_tick)
            .and_then(|(_, map)| map.get(&player).copied())
    }
}

pub struct SpaceRules;

fn axis(v: i8) -> f32 {
    f32::from(v.max(-127)) / 127.0
}

fn allied(a: u8, b: u8) -> bool {
    a != 0 && a == b
}

/// Closest point distance squared from point `p` to swept segment `[a, b]` (CCD test).
fn segment_point_dist_sq(a: Vec3, b: Vec3, p: Vec3) -> f32 {
    let ab = b - a;
    let len_sq = ab.length_squared();
    if len_sq <= 1e-8 {
        return a.distance_squared(p);
    }
    let t = ((p - a).dot(ab) / len_sq).clamp(0.0, 1.0);
    (a + ab * t).distance_squared(p)
}

/// Exact first contact `(t_hit, surface_normal)` of segment `[a, b]` with sphere `(center, radius)`.
fn sphere_sweep_hit(a: Vec3, b: Vec3, center: Vec3, radius: f32) -> Option<(f32, Vec3)> {
    let oc = a - center;
    let r_sq = radius * radius;
    if oc.length_squared() <= r_sq {
        let n = oc.normalize_or_zero();
        return Some((
            0.0,
            if n.length_squared() < 1e-4 {
                Vec3::Y
            } else {
                n
            },
        ));
    }
    let ab = b - a;
    let a_len_sq = ab.length_squared();
    if a_len_sq <= 1e-8 {
        return None;
    }
    let half_b = oc.dot(ab);
    let c = oc.length_squared() - r_sq;
    let disc = half_b * half_b - a_len_sq * c;
    if disc < 0.0 {
        return None;
    }
    let t = (-half_b - disc.sqrt()) / a_len_sq;
    if !(0.0..=1.0).contains(&t) {
        return None;
    }
    let contact = a + ab * t;
    let n = (contact - center).normalize_or_zero();
    Some((
        t,
        if n.length_squared() < 1e-4 {
            Vec3::Y
        } else {
            n
        },
    ))
}

const RESTITUTION: f32 = 0.72;
const TANGENTIAL_FRICTION: f32 = 0.12;
const MIN_BOUNCE_SPEED: f32 = 6.0;
/// Normal impact speed (m/s) up to which hull contact is harmless.
const CRASH_SAFE_SPEED: f32 = 25.0;
/// Normal impact speed (m/s) that destroys a full-health ship.
const CRASH_LETHAL_SPEED: f32 = 200.0;

/// Velocity after bouncing off a surface with unit `normal`, and the normal impact speed.
fn bounce_velocity(vel: Vec3, normal: Vec3) -> (Vec3, f32) {
    let vn = vel.dot(normal);
    let impact_speed = (-vn).max(0.0);
    let vt = vel - normal * vn;
    let out = (impact_speed * RESTITUTION).max(MIN_BOUNCE_SPEED);
    (
        vt * (1.0 - TANGENTIAL_FRICTION) + normal * out,
        impact_speed,
    )
}

/// Raw damage for a hull crash: zero up to the safe speed, quadratic to the full shield+hull
/// capacity, lethal from `CRASH_LETHAL_SPEED`.
fn crash_damage(impact_speed: f32, cfg: &SpaceConfig) -> f32 {
    if impact_speed <= CRASH_SAFE_SPEED {
        return 0.0;
    }
    let capacity = cfg.max_shield / cfg.shield_damage_mult.max(1e-4)
        + cfg.max_hull / cfg.hull_damage_mult.max(1e-4);
    if impact_speed >= CRASH_LETHAL_SPEED {
        return capacity + 1.0;
    }
    let k = (impact_speed - CRASH_SAFE_SPEED) / (CRASH_LETHAL_SPEED - CRASH_SAFE_SPEED);
    capacity * k * k
}

fn hit_quadrant(victim: &Ship, victim_pos: Vec3, victim_vel: Vec3, attacker_pos: Vec3) -> usize {
    let forward = if victim.aim_dir.length_squared() > 1e-6 {
        victim.aim_dir.normalize()
    } else if victim_vel.length_squared() > 1e-6 {
        victim_vel.normalize()
    } else {
        Vec3::NEG_Z
    };
    let ref_up = if forward.y.abs() > 0.99 {
        Vec3::X
    } else {
        Vec3::Y
    };
    let right_base = forward.cross(ref_up).normalize_or_zero();
    let up_base = right_base.cross(forward).normalize_or_zero();
    let (sin_r, cos_r) = victim.roll_rad.sin_cos();
    // Positive roll_rad = right wing down (towards -up_base).
    let right = (right_base * cos_r - up_base * sin_r).normalize_or_zero();
    let incoming = (attacker_pos - victim_pos).normalize_or_zero();
    let df = incoming.dot(forward);
    let dr = incoming.dot(right);
    if df.abs() >= dr.abs() {
        usize::from(df < 0.0) // 0 front, 1 rear
    } else if dr < 0.0 {
        2 // left
    } else {
        3 // right
    }
}

fn regen_shield_quads(ship: &mut Ship, amount: f32, max_shield: f32) {
    let quad_max = max_shield * 0.25;
    let mut rem = amount.max(0.0);
    for _ in 0..4 {
        if rem <= 1e-6 {
            break;
        }
        let damaged = ship
            .shield_quads
            .iter()
            .filter(|&&q| q < quad_max - 1e-6)
            .count();
        if damaged == 0 {
            break;
        }
        let share = rem / damaged as f32;
        let mut spent = 0.0;
        for q in &mut ship.shield_quads {
            let room = (quad_max - *q).max(0.0);
            if room > 1e-6 {
                let add = share.min(room);
                *q += add;
                spent += add;
            }
        }
        rem -= spent;
        if spent <= 1e-6 {
            break;
        }
    }
    ship.sync_shield();
}

#[cfg(test)]
fn handle_shield_input(ship: &mut Ship, cmd: u8, max_shield: f32) {
    if cmd != SHIELD_CMD_NONE && cmd != ship.last_shield_cmd {
        apply_shield_cmd(ship, cmd, max_shield);
    }
    ship.last_shield_cmd = cmd;
}

fn apply_shield_cmd(ship: &mut Ship, cmd: u8, max_shield: f32) {
    let quad_max = max_shield * 0.25;
    match cmd {
        SHIELD_CMD_EQUALIZE => {
            let avg = (ship.shield_quads.iter().sum::<f32>() * 0.25).clamp(0.0, quad_max);
            ship.shield_quads = [avg; 4];
            ship.sync_shield();
        }
        SHIELD_CMD_FRONT..=SHIELD_CMD_RIGHT => {
            let target = (cmd - SHIELD_CMD_FRONT) as usize;
            let need = (quad_max * 0.25).min((quad_max - ship.shield_quads[target]).max(0.0));
            if need <= 1e-6 {
                return;
            }
            let mut rem = need;
            for _ in 0..3 {
                if rem <= 1e-6 {
                    break;
                }
                let donors = (0..4)
                    .filter(|&i| i != target && ship.shield_quads[i] > 1e-6)
                    .count();
                if donors == 0 {
                    break;
                }
                let share = rem / donors as f32;
                let mut taken = 0.0;
                for (i, quad) in ship.shield_quads.iter_mut().enumerate() {
                    if i != target && *quad > 1e-6 {
                        let d = share.min(*quad);
                        *quad -= d;
                        taken += d;
                    }
                }
                rem -= taken;
                if taken <= 1e-6 {
                    break;
                }
            }
            ship.shield_quads[target] = (ship.shield_quads[target] + (need - rem)).min(quad_max);
            ship.sync_shield();
        }
        _ => {}
    }
}

fn apply_pooled_damage(
    victim: &mut Ship,
    raw_damage: f32,
    cfg: &SpaceConfig,
) -> (f32, f32, bool, bool) {
    let shield_before = victim.shield;
    let mut remaining = raw_damage.max(0.0);
    let mut shield_dmg = 0.0;
    if victim.shield > 0.0 {
        let scaled = remaining * cfg.shield_damage_mult;
        let mut drain = scaled.min(victim.shield);
        shield_dmg = drain;
        for _ in 0..4 {
            if drain <= 1e-6 {
                break;
            }
            let active = victim.shield_quads.iter().filter(|&&q| q > 1e-6).count();
            if active == 0 {
                break;
            }
            let share = drain / active as f32;
            let mut taken = 0.0;
            for q in &mut victim.shield_quads {
                if *q > 1e-6 {
                    let d = share.min(*q);
                    *q -= d;
                    taken += d;
                }
            }
            drain -= taken;
            if taken <= 1e-6 {
                break;
            }
        }
        victim.sync_shield();
        remaining = (scaled - shield_dmg) / cfg.shield_damage_mult.max(1e-4);
    }
    let hull_dmg = (remaining * cfg.hull_damage_mult).min(victim.hull);
    victim.hull -= hull_dmg;
    victim.shield_delay = cfg.shield_regen_delay;
    let shield_broke = shield_before > 0.0 && victim.shield <= 0.0;
    let destroyed = victim.hull <= 0.0;
    (shield_dmg, hull_dmg, shield_broke, destroyed)
}

pub(crate) fn is_dock_protected(ship: &Ship, pos: Vec3, map: &SpaceMap) -> bool {
    ship.dock.phase != DockPhase::None && map.is_in_interior_footprint(ship.team, pos)
}

pub(crate) fn apply_damage(
    victim: &mut Ship,
    victim_pos: Vec3,
    victim_vel: Vec3,
    attacker_pos: Option<Vec3>,
    raw_damage: f32,
    cfg: &SpaceConfig,
    map: &SpaceMap,
) -> (f32, f32, bool, bool) {
    if is_dock_protected(victim, victim_pos, map) {
        return (0.0, 0.0, false, false);
    }
    if victim.kind >= KIND_SHIELD_GEN {
        return apply_pooled_damage(victim, raw_damage, cfg);
    }
    let Some(attacker_pos) = attacker_pos else {
        // Crash damage overflows across all quadrants to preserve crash lethality.
        return apply_pooled_damage(victim, raw_damage, cfg);
    };
    let q = hit_quadrant(victim, victim_pos, victim_vel, attacker_pos);
    let quad_before = victim.shield_quads[q];
    let mut remaining = raw_damage.max(0.0);
    let mut shield_dmg = 0.0;
    if quad_before > 0.0 {
        let scaled = remaining * cfg.shield_damage_mult;
        shield_dmg = scaled.min(quad_before);
        victim.shield_quads[q] = (quad_before - shield_dmg).max(0.0);
        remaining = (scaled - shield_dmg) / cfg.shield_damage_mult.max(1e-4);
    }
    victim.sync_shield();
    let hull_dmg = (remaining * cfg.hull_damage_mult).min(victim.hull);
    victim.hull -= hull_dmg;
    victim.shield_delay = cfg.shield_regen_delay;
    let shield_broke = quad_before > 0.0 && victim.shield_quads[q] <= 0.0;
    let destroyed = victim.hull <= 0.0;
    (shield_dmg, hull_dmg, shield_broke, destroyed)
}

fn destroy_ship(
    victim_id: PlayerId,
    attacker: Option<PlayerId>,
    ship: &mut Ship,
    world: &mut World,
    cfg: &SpaceConfig,
    events: &mut Vec<SpaceEvent>,
) {
    ship.alive = false;
    ship.hull = 0.0;
    ship.clear_shields();
    ship.respawn_timer = cfg.respawn_secs;
    let lost = ((ship.cargo as f32) * cfg.cargo_drop_ratio.clamp(0.0, 1.0)).round() as u32;
    ship.cargo = ship.cargo.saturating_sub(lost);
    if let Some(e) = world.get_mut(ship.entity) {
        e.velocity = Vec3::ZERO;
    }
    events.push(SpaceEvent::Destroyed {
        attacker,
        victim: victim_id,
        cargo_lost: lost,
    });
}

/// Puts a ship back in play at `spawn` (or its hangar pad for human ships)
/// with full health and torpedoes.
#[allow(clippy::too_many_arguments)]
fn respawn_ship(
    id: PlayerId,
    ship: &mut Ship,
    spawn: Vec3,
    pad: Option<Vec3>,
    map: &SpaceMap,
    world: &mut World,
    grid: &mut SpatialGrid,
    cfg: &SpaceConfig,
    events: &mut Vec<SpaceEvent>,
) {
    ship.alive = true;
    ship.hull = cfg.max_hull;
    ship.set_full_shields(cfg.max_shield);
    ship.roll_rad = 0.0;
    ship.heat = 0.0;
    ship.ammo = cfg.max_ammo;
    ship.reload_timer = 0.0;
    ship.missile_cd = 0.0;
    ship.missile_ammo = cfg.assault.missile_ammo;
    ship.out_of_bounds_timer = 0.0;
    ship.last_shield_cmd = SHIELD_CMD_NONE;
    ship.torpedo_ammo = cfg.assault.torpedo.max_ammo;
    ship.torpedo_cooldown_timer = 0.0;
    let landed_human = !ship.is_bot && ship.npc.is_none();
    let final_pos = if landed_human {
        let p = pad.unwrap_or_else(|| map.landed_pad(ship.team, id.0));
        ship.dock = DockState::landed(p);
        p
    } else {
        ship.dock = DockState::default();
        spawn
    };
    // Thrust stays in world axes; only the aim points out of the hangar.
    ship.orientation = Quat::IDENTITY;
    ship.aim_dir = if ship.npc.is_some() {
        Vec3::NEG_Z
    } else {
        Vec3::from(map.launch_direction(ship.team))
    };
    if let Some(e) = world.get_mut(ship.entity) {
        e.position = final_pos;
        e.velocity = Vec3::ZERO;
    }
    grid.upsert(u64::from(id.0), final_pos);
    events.push(SpaceEvent::Respawned {
        player: id,
        position: final_pos,
    });
}

fn npc_spawn_pos(i: u32, map: &SpaceMap, radius: f32) -> Vec3 {
    let slot = i % 32;
    let ring = i / 32;
    let angle = (slot as f32) * 0.7 + (ring as f32) * 0.3;
    let dist = 120.0 + (slot as f32) * 15.0;
    let y_level = ring.div_ceil(2) as f32 * if ring % 2 == 1 { 40.0 } else { -40.0 };
    let mut pos = Vec3::new(angle.cos() * dist, y_level, angle.sin() * dist);
    for obs in map.obstacles() {
        if obs.is_station {
            continue;
        }
        let center = Vec3::from(obs.center);
        let min_r = obs.radius + radius + 2.0;
        let offset = pos - center;
        if offset.length_squared() < min_r * min_r {
            let dir = if offset.length_squared() > 1e-6 {
                offset.normalize()
            } else {
                Vec3::X
            };
            pos = center + dir * min_r;
        }
    }
    map.separate_from_hulls(pos, radius + 2.0)
}

fn steer_yaw_toward(forward: Vec3, dir: Vec3) -> i8 {
    if forward.cross(dir).y >= 0.0 { 90 } else { -90 }
}

fn npc_input(
    id: PlayerId,
    role: NpcRole,
    pos: Vec3,
    forward: Vec3,
    nearest_target: Option<Vec3>,
    arena_radius: f32,
    rng: &mut impl RngCore,
) -> SpaceInput {
    match role {
        NpcRole::Patrol => {
            let yaw = if (rng.next_u32() ^ id.0).is_multiple_of(17) {
                32
            } else {
                16
            };
            SpaceInput {
                thrust_z: 80,
                yaw,
                ..SpaceInput::default()
            }
        }
        NpcRole::Pirate => {
            let mut input = SpaceInput {
                thrust_z: 100,
                ..SpaceInput::default()
            };
            let leash = arena_radius * 0.25;
            if arena_radius > 0.0 && pos.length() > leash {
                let to_origin = (-pos).normalize_or_zero();
                if forward.dot(to_origin) <= 0.98 {
                    input.yaw = steer_yaw_toward(forward, to_origin);
                }
            } else if let Some(target_pos) = nearest_target {
                let to_target = (target_pos - pos).normalize_or_zero();
                let dot = forward.dot(to_target);
                if dot > 0.92 {
                    input.buttons |= BTN_FIRE_LASER;
                } else {
                    input.yaw = steer_yaw_toward(forward, to_target);
                }
            } else if arena_radius > 0.0 && pos.length() > (arena_radius * 0.1).min(400.0) {
                let to_origin = (-pos).normalize_or_zero();
                if forward.dot(to_origin) <= 0.98 {
                    input.yaw = steer_yaw_toward(forward, to_origin);
                }
            } else {
                input.yaw = 16;
            }
            input
        }
    }
}

pub const RULES_VERSION: u16 = 7;

impl GameRules for SpaceRules {
    const VERSION: u16 = RULES_VERSION;

    type Input = SpaceInput;
    type Event = SpaceEvent;
    type Config = SpaceConfig;
    type State = SpaceState;

    fn init(_map: &MapData, cfg: &SpaceConfig, world: &mut World) -> SpaceState {
        debug_assert!(
            cfg.map.is_some(),
            "SpaceConfig::map must be set before init"
        );
        let mut st = SpaceState {
            ships: BTreeMap::new(),
            projectiles: Vec::new(),
            history: VecDeque::new(),
            grid: SpatialGrid::new(250.0),
            carriers_spawns: BTreeMap::new(),
            carriers_pads: BTreeMap::new(),
            last_sent_ammo: BTreeMap::new(),
            assault: assault::Assault::new(&cfg.assault),
            map: cfg.map.clone(),
            cfg: cfg.clone(),
        };
        let Some(map) = st.map.clone() else {
            return st;
        };
        assault::spawn_subsystems(&mut st, world, cfg, &map);
        let total_npcs = cfg.npc_patrols.saturating_add(cfg.npc_pirates);
        for i in 0..total_npcs {
            let id = PlayerId(0x8000_0000u32.saturating_add(i));
            let role = if i < cfg.npc_patrols {
                NpcRole::Patrol
            } else {
                NpcRole::Pirate
            };
            let pos = npc_spawn_pos(i, &map, cfg.ship_radius);
            let e = world.spawn(Entity {
                owner: Some(id),
                position: pos,
                replication: Replication::REPLICATED,
                ..Entity::default()
            });
            st.grid.upsert(id.0 as u64, pos);
            st.carriers_spawns.insert(id, pos);
            st.ships.insert(id, Ship::new(e, cfg, Some(role)));
        }
        st
    }

    fn sanitize(input: &mut SpaceInput, _cfg: &SpaceConfig) {
        input.thrust_x = input.thrust_x.max(-127);
        input.thrust_y = input.thrust_y.max(-127);
        input.thrust_z = input.thrust_z.max(-127);
        input.pitch = input.pitch.max(-127);
        input.yaw = input.yaw.max(-127);
        input.roll = input.roll.max(-127);
        input.aim_oct_x = input.aim_oct_x.max(-32767);
        input.aim_oct_y = input.aim_oct_y.max(-32767);
        input.nose_oct_x = input.nose_oct_x.max(-32767);
        input.nose_oct_y = input.nose_oct_y.max(-32767);
        let mut buttons = input.buttons
            & (BTN_FIRE_LASER
                | BTN_FIRE_BALLISTIC
                | BTN_FIRE_MISSILE
                | BTN_BOOST
                | BTN_FLIGHT_ASSIST_OFF
                | SHIELD_CMD_MASK);
        if ((buttons & SHIELD_CMD_MASK) >> SHIELD_CMD_SHIFT) > CMD_DOCK_TOGGLE {
            buttons &= !SHIELD_CMD_MASK;
        }
        input.buttons = buttons;
    }

    fn on_join(st: &mut SpaceState, world: &mut World, p: PlayerId, data: &JoinData) {
        let Some(map) = st.map.clone() else {
            return;
        };
        let is_bot = carriers::parse_sdk_bot_name(&data.name).is_some();
        let others = || {
            st.ships
                .iter()
                .filter(|(id, s)| **id != p && s.npc.is_none() && s.kind <= KIND_BOMBER)
        };
        let on_team = |t: u8| others().filter(|(_, s)| s.team == t).count();
        let team = if on_team(TEAM_BASTION) < on_team(TEAM_AURORA) {
            TEAM_BASTION
        } else {
            TEAM_AURORA
        };
        let mut kind = KIND_FIGHTER;
        if is_bot {
            let teammates = || others().filter(|(_, s)| s.team == team && s.is_bot);
            let has_bomber = teammates().any(|(_, s)| s.kind == KIND_BOMBER);
            if teammates().count() % 3 == 0 || !has_bomber {
                kind = KIND_BOMBER;
            }
        }
        let spawn = Vec3::from(map.carrier_spawn(team, p.0 as usize));
        st.carriers_spawns.insert(p, spawn);
        let pad = map.landed_pad(team, p.0);
        st.carriers_pads.insert(p, pad);
        let (landed_pad, pos) = if !is_bot {
            (Some(pad), pad)
        } else {
            (None, spawn)
        };
        let e = world.spawn(Entity {
            owner: Some(p),
            position: pos,
            replication: Replication::REPLICATED,
            ..Entity::default()
        });
        st.grid.upsert(p.0 as u64, pos);
        let mut ship = Ship::new(e, &st.cfg, None);
        ship.team = team;
        ship.kind = kind;
        ship.is_bot = is_bot;
        ship.aim_dir = Vec3::from(map.launch_direction(team));
        if let Some(pad) = landed_pad {
            ship.dock = DockState::landed(pad);
        }
        if let Some(old) = st.ships.insert(p, ship) {
            world.despawn(old.entity);
        }
        st.last_sent_ammo.remove(&p);
    }

    fn on_leave(st: &mut SpaceState, world: &mut World, p: PlayerId) {
        st.grid.remove(p.0 as u64);
        st.carriers_spawns.remove(&p);
        st.carriers_pads.remove(&p);
        st.last_sent_ammo.remove(&p);
        if let Some(old) = st.ships.remove(&p) {
            world.despawn(old.entity);
        }
    }

    fn on_reconnect(st: &mut SpaceState, p: PlayerId) {
        st.last_sent_ammo.remove(&p);
    }

    fn drain_client_payloads(st: &mut SpaceState, p: PlayerId) -> Vec<Vec<u8>> {
        let Some(ship) = st.ships.get(&p) else {
            return Vec::new();
        };
        let cur = (ship.missile_ammo, ship.torpedo_ammo);
        if st.last_sent_ammo.get(&p) == Some(&cur) {
            return Vec::new();
        }
        st.last_sent_ammo.insert(p, cur);
        vec![encode_ammo_payload(cur.0, cur.1)]
    }

    fn step(st: &mut SpaceState, ctx: &mut StepCtx<'_, Self>, cfg: &SpaceConfig) {
        let Some(map) = st.map.clone() else {
            return;
        };
        let dt = ctx.dt;
        let mut laser_shots: Vec<(PlayerId, Vec3, Vec3, u64)> = Vec::new();
        let mut new_projectiles: Vec<Projectile> = Vec::new();

        // Precompute alive ship positions for NPC targeting and missile lock (deterministic BTreeMap order).
        let alive_positions: BTreeMap<PlayerId, Vec3> = st
            .ships
            .iter()
            .filter(|(_, s)| s.alive)
            .filter_map(|(&id, s)| ctx.world.get(s.entity).map(|e| (id, e.position)))
            .collect();
        let teams: BTreeMap<PlayerId, u8> = st.ships.iter().map(|(&id, s)| (id, s.team)).collect();
        let kinds: BTreeMap<PlayerId, u8> = st.ships.iter().map(|(&id, s)| (id, s.kind)).collect();
        let protected: BTreeSet<PlayerId> = st
            .ships
            .iter()
            .filter_map(|(&id, s)| {
                let &pos = alive_positions.get(&id)?;
                is_dock_protected(s, pos, &map).then_some(id)
            })
            .collect();
        let player_positions: Vec<(PlayerId, Vec3)> = st
            .ships
            .iter()
            .filter(|(id, s)| {
                s.alive && s.npc.is_none() && s.kind <= KIND_BOMBER && !protected.contains(id)
            })
            .filter_map(|(&id, _)| alive_positions.get(&id).map(|&pos| (id, pos)))
            .collect();

        let frozen = st.assault.frozen();
        let torpedo_targets = assault::vulnerable_targets(st, ctx.world);
        let mut new_torpedoes: Vec<(PlayerId, assault::TorpedoTarget, Option<Vec3>)> = Vec::new();

        // 1. Update ships: respawn, timers, 6DOF flight, CCD obstacle collisions, weapons.
        for (&id, ship) in &mut st.ships {
            // Subsystems and torpedoes are static or flown by `assault`, never by this loop.
            if ship.kind >= KIND_SHIELD_GEN {
                continue;
            }
            ship.torpedo_cooldown_timer = (ship.torpedo_cooldown_timer - dt).max(0.0);
            ship.laser_cd = (ship.laser_cd - dt).max(0.0);
            ship.ballistic_cd = (ship.ballistic_cd - dt).max(0.0);
            ship.missile_cd = (ship.missile_cd - dt).max(0.0);
            ship.heat = (ship.heat - cfg.heat_cool_rate * dt).max(0.0);

            if ship.reload_timer > 0.0 {
                ship.reload_timer = (ship.reload_timer - dt).max(0.0);
                if ship.reload_timer == 0.0 {
                    ship.ammo = cfg.max_ammo;
                }
            }

            if !ship.alive {
                ship.respawn_timer -= dt;
                if ship.respawn_timer <= 0.0 {
                    let spawn =
                        st.carriers_spawns.get(&id).copied().unwrap_or_else(|| {
                            Vec3::from(map.carrier_spawn(ship.team, id.0 as usize))
                        });
                    respawn_ship(
                        id,
                        ship,
                        spawn,
                        st.carriers_pads.get(&id).copied(),
                        &map,
                        ctx.world,
                        &mut st.grid,
                        cfg,
                        ctx.events,
                    );
                }
                continue;
            }

            // Shield regeneration after delay.
            if ship.shield_delay > 0.0 {
                ship.shield_delay = (ship.shield_delay - dt).max(0.0);
            } else if ship.shield < cfg.max_shield {
                regen_shield_quads(ship, cfg.shield_regen_per_sec * dt, cfg.max_shield);
            }

            let Some((prev_pos, mut vel)) =
                ctx.world.get(ship.entity).map(|e| (e.position, e.velocity))
            else {
                continue;
            };

            let input = if let Some(role) = ship.npc {
                let arena_radius = map.arena_radius();
                let leash_sq = (arena_radius * 0.25).powi(2);
                let nearest = player_positions
                    .iter()
                    .filter(|(_, pos)| {
                        (arena_radius <= 0.0 || pos.length_squared() <= leash_sq)
                            && !map.is_in_hangar_zone(pos.to_array())
                    })
                    .min_by(|a, b| {
                        a.1.distance_squared(prev_pos)
                            .total_cmp(&b.1.distance_squared(prev_pos))
                    })
                    .map(|(_, pos)| *pos);
                npc_input(
                    id,
                    role,
                    prev_pos,
                    ship.forward(),
                    nearest,
                    arena_radius,
                    ctx.rng,
                )
            } else {
                ctx.inputs.get(&id).copied().unwrap_or_default()
            };

            let shield_cmd = (input.buttons & SHIELD_CMD_MASK) >> SHIELD_CMD_SHIFT;
            let prev_cmd = std::mem::replace(&mut ship.last_shield_cmd, shield_cmd);
            let dock_toggle_edge = shield_cmd == CMD_DOCK_TOGGLE && prev_cmd != CMD_DOCK_TOGGLE;
            let thrust_mag = Vec3::new(
                f32::from(input.thrust_x),
                f32::from(input.thrust_y),
                f32::from(input.thrust_z),
            )
            .length();
            let thrust_active = thrust_mag > DOCK_THRUST_THRESHOLD;
            let prev_thrust = std::mem::replace(&mut ship.dock.prev_thrust_active, thrust_active);
            let thrust_rising = thrust_active && !prev_thrust;
            let in_footprint = map.is_in_interior_footprint(ship.team, prev_pos);

            if !ship.is_bot && ship.npc.is_none() {
                match ship.dock.phase {
                    DockPhase::Landed => {
                        if dock_toggle_edge || thrust_rising {
                            ship.dock.phase = DockPhase::None;
                            ship.dock.ticks = 0;
                            ship.dock.repair_left = 0.0;
                            ship.dock.armed = false;
                            let launch_dir = Vec3::from(map.launch_direction(ship.team));
                            ship.aim_dir = launch_dir;
                            ship.roll_rad = 0.0;
                            vel = launch_dir * (DOCK_LAUNCH_SPEED_FRAC * cfg.max_speed);
                            let next_pos = prev_pos + vel * dt;
                            if let Some(e) = ctx.world.get_mut(ship.entity) {
                                e.position = next_pos;
                                e.velocity = vel;
                            }
                            st.grid.upsert(id.0 as u64, next_pos);
                            assault::resupply(ship, next_pos, cfg, &map);
                            continue;
                        }
                        let pad = ship.dock.pad;
                        ship.aim_dir = Vec3::from(map.launch_direction(ship.team));
                        ship.roll_rad = 0.0;
                        ship.collision_stun = 0.0;
                        ship.out_of_bounds_timer = 0.0;
                        if ship.hull < cfg.max_hull {
                            let heal =
                                (DOCK_REPAIR_RATE_PER_SEC * dt).min(cfg.max_hull - ship.hull);
                            ship.hull += heal;
                            ship.dock.repair_left = (cfg.max_hull - ship.hull).max(0.0);
                        } else {
                            ship.dock.repair_left = 0.0;
                        }
                        ship.shield_delay = 0.0;
                        if ship.shield < cfg.max_shield {
                            regen_shield_quads(ship, DOCK_REPAIR_RATE_PER_SEC * dt, cfg.max_shield);
                        }
                        ship.ammo = cfg.max_ammo;
                        ship.reload_timer = 0.0;
                        ship.heat = 0.0;
                        if let Some(e) = ctx.world.get_mut(ship.entity) {
                            e.position = pad;
                            e.velocity = Vec3::ZERO;
                        }
                        st.grid.upsert(id.0 as u64, pad);
                        assault::resupply(ship, pad, cfg, &map);
                        continue;
                    }
                    DockPhase::Approach => {
                        if dock_toggle_edge {
                            ship.dock.phase = DockPhase::None;
                            ship.dock.stage = ApproachStage::Descend;
                            ship.dock.ticks = 0;
                            ship.dock.armed = false;
                        } else {
                            let launch_dir = Vec3::from(map.launch_direction(ship.team));
                            let (next_pos, next_vel, aim_dir) = match ship.dock.stage {
                                ApproachStage::ToMouth => {
                                    let delta = ship.dock.mouth - prev_pos;
                                    let dist = delta.length();
                                    let step_dist = (DOCK_EXTERIOR_TO_MOUTH_SPEED * dt).min(dist);
                                    let dir = if dist > 1e-4 {
                                        delta / dist
                                    } else {
                                        -launch_dir
                                    };
                                    let np = if dist <= DOCK_EXTERIOR_TO_MOUTH_SPEED * dt + 0.5 {
                                        ship.dock.stage = ApproachStage::IntoBay;
                                        ship.dock.mouth
                                    } else {
                                        prev_pos + dir * step_dist
                                    };
                                    ship.dock.ticks = ship.dock.ticks.saturating_add(1);
                                    (np, dir * DOCK_EXTERIOR_TO_MOUTH_SPEED, dir)
                                }
                                ApproachStage::IntoBay => {
                                    let delta = ship.dock.above_pad - prev_pos;
                                    let dist = delta.length();
                                    let step_dist = (DOCK_EXTERIOR_INTO_BAY_SPEED * dt).min(dist);
                                    let dir = if dist > 1e-4 {
                                        delta / dist
                                    } else {
                                        -launch_dir
                                    };
                                    let np = if dist <= DOCK_EXTERIOR_INTO_BAY_SPEED * dt + 0.5 {
                                        ship.dock.stage = ApproachStage::Descend;
                                        ship.dock.above_pad
                                    } else {
                                        prev_pos + dir * step_dist
                                    };
                                    ship.dock.ticks = ship.dock.ticks.saturating_add(1);
                                    (np, dir * DOCK_EXTERIOR_INTO_BAY_SPEED, -launch_dir)
                                }
                                ApproachStage::Descend => {
                                    let pad = ship.dock.pad;
                                    let horiz =
                                        Vec3::new(pad.x - prev_pos.x, 0.0, pad.z - prev_pos.z);
                                    let hdist = horiz.length();
                                    let (np, nv) = if hdist > 0.5 {
                                        let step_dist = (DOCK_APPROACH_SPEED * dt).min(hdist);
                                        let dir = horiz / hdist;
                                        let np = Vec3::new(
                                            prev_pos.x + dir.x * step_dist,
                                            prev_pos.y.max(pad.y),
                                            prev_pos.z + dir.z * step_dist,
                                        );
                                        ship.dock.ticks = ship.dock.ticks.saturating_add(1);
                                        (np, (np - prev_pos) / dt.max(1e-4))
                                    } else {
                                        let dy = pad.y - prev_pos.y;
                                        if dy.abs() <= DOCK_APPROACH_DESCENT_SPEED * dt + 0.05 {
                                            ship.dock.phase = DockPhase::Landed;
                                            ship.dock.stage = ApproachStage::Descend;
                                            ship.dock.ticks = 0;
                                            ship.dock.armed = false;
                                            ship.dock.repair_left =
                                                (cfg.max_hull - ship.hull).max(0.0);
                                            (pad, Vec3::ZERO)
                                        } else {
                                            let step_y = dy.signum()
                                                * (DOCK_APPROACH_DESCENT_SPEED * dt).min(dy.abs());
                                            let np = Vec3::new(pad.x, prev_pos.y + step_y, pad.z);
                                            ship.dock.ticks = ship.dock.ticks.saturating_add(1);
                                            (np, (np - prev_pos) / dt.max(1e-4))
                                        }
                                    };
                                    (np, nv, launch_dir)
                                }
                            };
                            ship.aim_dir = aim_dir;
                            ship.roll_rad = 0.0;
                            ship.collision_stun = 0.0;
                            ship.out_of_bounds_timer = 0.0;
                            if let Some(e) = ctx.world.get_mut(ship.entity) {
                                e.position = next_pos;
                                e.velocity = next_vel;
                            }
                            st.grid.upsert(id.0 as u64, next_pos);
                            assault::resupply(ship, next_pos, cfg, &map);
                            continue;
                        }
                    }
                    DockPhase::None => {
                        if !in_footprint {
                            if dock_toggle_edge
                                && let Some(plan) =
                                    map.exterior_dock_plan(ship.team, id.0, prev_pos)
                            {
                                ship.dock.phase = DockPhase::Approach;
                                ship.dock.stage = ApproachStage::ToMouth;
                                ship.dock.mouth = plan.mouth;
                                ship.dock.above_pad = plan.above_pad;
                                ship.dock.pad = plan.pad;
                                ship.dock.ticks = 0;
                                ship.dock.armed = false;
                                ship.dock.repair_left = (cfg.max_hull - ship.hull).max(0.0);
                                let delta = plan.mouth - prev_pos;
                                let dist = delta.length();
                                let dir = if dist > 1e-4 {
                                    delta / dist
                                } else {
                                    -Vec3::from(map.launch_direction(ship.team))
                                };
                                let nv = dir * DOCK_EXTERIOR_TO_MOUTH_SPEED;
                                ship.aim_dir = dir;
                                ship.roll_rad = 0.0;
                                if let Some(e) = ctx.world.get_mut(ship.entity) {
                                    e.position = prev_pos;
                                    e.velocity = nv;
                                }
                                st.grid.upsert(id.0 as u64, prev_pos);
                                continue;
                            }
                            ship.dock.armed = true;
                            ship.dock.ticks = 0;
                        } else if dock_toggle_edge {
                            ship.dock.phase = DockPhase::Approach;
                            ship.dock.stage = ApproachStage::Descend;
                            ship.dock.ticks = 0;
                            ship.dock.pad = map.approach_pad(ship.team, id.0, prev_pos);
                            ship.dock.armed = false;
                            ship.dock.repair_left = (cfg.max_hull - ship.hull).max(0.0);
                            ship.aim_dir = Vec3::from(map.launch_direction(ship.team));
                            ship.roll_rad = 0.0;
                            if let Some(e) = ctx.world.get_mut(ship.entity) {
                                e.position = prev_pos;
                                e.velocity = Vec3::ZERO;
                            }
                            st.grid.upsert(id.0 as u64, prev_pos);
                            assault::resupply(ship, prev_pos, cfg, &map);
                            continue;
                        } else if ship.dock.armed
                            && vel.length() < DOCK_AUTO_LAND_SPEED
                            && thrust_mag <= DOCK_AUTO_LAND_THRUST_MAX
                        {
                            ship.dock.ticks = ship.dock.ticks.saturating_add(1);
                            let threshold_ticks =
                                (DOCK_AUTO_LAND_SECS / dt.max(1e-4)).round().max(1.0) as u16;
                            if ship.dock.ticks >= threshold_ticks {
                                ship.dock.phase = DockPhase::Approach;
                                ship.dock.ticks = 0;
                                ship.dock.pad = map.approach_pad(ship.team, id.0, prev_pos);
                                ship.dock.armed = false;
                                ship.dock.repair_left = (cfg.max_hull - ship.hull).max(0.0);
                                ship.aim_dir = Vec3::from(map.launch_direction(ship.team));
                                ship.roll_rad = 0.0;
                                if let Some(e) = ctx.world.get_mut(ship.entity) {
                                    e.position = prev_pos;
                                    e.velocity = Vec3::ZERO;
                                }
                                st.grid.upsert(id.0 as u64, prev_pos);
                                assault::resupply(ship, prev_pos, cfg, &map);
                                continue;
                            }
                        } else {
                            ship.dock.ticks = 0;
                        }
                    }
                }
            }

            if let Some(dir) = decode_aim_oct(input.aim_oct_x, input.aim_oct_y) {
                ship.aim_dir = Vec3::from(dir);
            } else if vel.length_squared() > 1.0 {
                ship.aim_dir = vel.normalize();
            }
            ship.roll_rad = (f32::from(input.roll) / 127.0) * std::f32::consts::PI;
            if shield_cmd != SHIELD_CMD_NONE
                && shield_cmd != CMD_DOCK_TOGGLE
                && shield_cmd != prev_cmd
            {
                apply_shield_cmd(ship, shield_cmd, cfg.max_shield);
            }

            // 6DOF linear thrust + boost + flight-assist damping.
            if ship.npc.is_some() && input.yaw != 0 {
                // NPCs steer in body yaw; human/bot ships keep world-space thrust (`Quat::IDENTITY`).
                ship.orientation = (Quat::from_rotation_y(axis(input.yaw) * cfg.rot_speed * dt)
                    * ship.orientation)
                    .normalize();
            }
            let local_thrust = Vec3::new(
                axis(input.thrust_x),
                axis(input.thrust_y),
                -axis(input.thrust_z),
            )
            .clamp_length_max(1.0);
            let boost = if (input.buttons & BTN_BOOST) != 0 {
                cfg.boost_multiplier
            } else {
                1.0
            };
            // FreeSpace 2 style arcade flight: velocity tracks desired thrust vector cleanly
            // without Newtonian ice-skating drift, while braking swiftly when throttle is zero.
            // During post-collision stun, flight assist yields briefly so ricochets carry momentum.
            ship.collision_stun = (ship.collision_stun - dt).max(0.0);
            let target_vel = ship.orientation * (local_thrust * cfg.max_speed * boost);
            let mut response = if local_thrust.length_squared() < 1e-4 {
                cfg.damping * 1.6
            } else {
                cfg.damping * 2.4
            };
            if ship.collision_stun > 0.0 {
                response *= 0.15;
            }
            vel += (target_vel - vel) * (response * dt).min(1.0);
            vel = vel.clamp_length_max(cfg.max_speed * boost);
            let next_pos = prev_pos + vel * dt;

            // Swept-segment CCD collision against carrier hulls and asteroids.
            let mut collided_pos = next_pos;
            // Carrier hulls collide through exact boxes; one bounce per tick.
            if let Some(hit) = map.resolve_carrier_contact(prev_pos, next_pos, cfg.ship_radius) {
                let safe_hangar = map.is_in_hangar_zone(prev_pos.to_array())
                    || map.is_in_hangar_zone(hit.position.to_array());
                let impact_speed;
                if safe_hangar {
                    // Slide along the wall: no bounce, stun or damage inside the hangars.
                    impact_speed = (-vel.dot(hit.normal)).max(0.0);
                    vel -= hit.normal * vel.dot(hit.normal).min(0.0);
                } else {
                    let (bounced, impact) = bounce_velocity(vel, hit.normal);
                    vel = bounced;
                    impact_speed = impact;
                    ship.collision_stun = ship
                        .collision_stun
                        .max(((impact_speed / cfg.max_speed) * 0.45).clamp(0.12, 0.55));
                }
                collided_pos = hit.position;
                ctx.events.push(SpaceEvent::Collision {
                    player: id,
                    impact_speed,
                });
                let raw = if safe_hangar {
                    0.0
                } else {
                    crash_damage(impact_speed, cfg)
                };
                if raw > 0.0 {
                    let (_, _, broke, dead) =
                        apply_damage(ship, collided_pos, vel, None, raw, cfg, &map);
                    if broke {
                        ctx.events.push(SpaceEvent::ShieldBroken { victim: id });
                    }
                    if dead {
                        destroy_ship(id, None, ship, ctx.world, cfg, ctx.events);
                    }
                }
            }
            if !ship.alive {
                continue;
            }
            for obs in map.obstacles() {
                if obs.is_station {
                    continue;
                }
                let center = Vec3::from(obs.center);
                let min_r = obs.radius + cfg.ship_radius;
                if let Some((t_hit, normal)) =
                    sphere_sweep_hit(prev_pos, collided_pos, center, min_r)
                {
                    let (bounced, impact_speed) = bounce_velocity(vel, normal);
                    vel = bounced;

                    let remaining_dt = (1.0 - t_hit) * dt;
                    let bounced = center + normal * (min_r + 0.25) + vel * remaining_dt;
                    let offset = bounced - center;
                    collided_pos = if offset.length_squared() < (min_r + 0.25).powi(2) {
                        center + normal * (min_r + 0.25)
                    } else {
                        bounced
                    };
                    ship.collision_stun = ship
                        .collision_stun
                        .max(((impact_speed / cfg.max_speed) * 0.45).clamp(0.12, 0.55));
                    ctx.events.push(SpaceEvent::Collision {
                        player: id,
                        impact_speed,
                    });
                    let raw = crash_damage(impact_speed, cfg);
                    if raw > 0.0 {
                        let (_, _, broke, dead) =
                            apply_damage(ship, collided_pos, vel, None, raw, cfg, &map);
                        if broke {
                            ctx.events.push(SpaceEvent::ShieldBroken { victim: id });
                        }
                        if dead {
                            destroy_ship(id, None, ship, ctx.world, cfg, ctx.events);
                            break;
                        }
                    }
                }
            }
            if !ship.alive {
                continue;
            }
            if let Some(e) = ctx.world.get_mut(ship.entity) {
                e.position = collided_pos;
                e.velocity = vel;
            }
            st.grid.upsert(id.0 as u64, collided_pos);
            assault::resupply(ship, collided_pos, cfg, &map);

            // Arena boundary countdown: destroy ship if it stays outside for out_of_bounds_secs.
            let arena_radius = map.arena_radius();
            if arena_radius > 0.0 && collided_pos.length() > arena_radius {
                ship.out_of_bounds_timer += dt;
                if ship.out_of_bounds_timer >= cfg.out_of_bounds_secs {
                    ship.out_of_bounds_timer = 0.0;
                    destroy_ship(id, None, ship, ctx.world, cfg, ctx.events);
                    continue;
                }
            } else {
                ship.out_of_bounds_timer = 0.0;
            }

            let forward = ship.aim_dir;
            let nose = decode_aim_oct(input.nose_oct_x, input.nose_oct_y).map(Vec3::from);
            let primary_dir = match nose {
                Some(n) => clamp_dir_to_cone(forward, n, CARRIERS_GIMBAL_MAX_RAD),
                None => forward,
            };
            let team = ship.team;

            if (input.buttons & BTN_FIRE_LASER) != 0
                && ship.laser_cd <= 0.0
                && ship.heat + cfg.laser_heat <= cfg.max_heat
            {
                ship.laser_cd = cfg.laser_cooldown;
                ship.heat += cfg.laser_heat;
                let max_rewind_ticks =
                    ((cfg.rewind_max_ms as f32 / 1000.0) / dt.max(1e-4)).round() as u64;
                let requested = u64::from(input.client_tick);
                let rewind_tick = if requested == 0 || requested > ctx.tick {
                    ctx.tick
                } else {
                    requested.max(ctx.tick.saturating_sub(max_rewind_ticks))
                };
                laser_shots.push((id, collided_pos, primary_dir, rewind_tick));
                ctx.events.push(SpaceEvent::WeaponFired {
                    shooter: id,
                    weapon: WeaponKind::Laser,
                });
            }

            if (input.buttons & BTN_FIRE_BALLISTIC) != 0
                && ship.ballistic_cd <= 0.0
                && ship.ammo > 0
                && ship.reload_timer == 0.0
            {
                ship.ballistic_cd = cfg.ballistic_cooldown;
                ship.ammo -= 1;
                if ship.ammo == 0 {
                    ship.reload_timer = cfg.reload_secs;
                }
                new_projectiles.push(Projectile {
                    owner: id,
                    kind: WeaponKind::Ballistic,
                    position: collided_pos + primary_dir * (cfg.ship_radius + 1.0),
                    velocity: primary_dir * cfg.ballistic_speed,
                    target: None,
                    ttl: cfg.ballistic_ttl,
                    team,
                });
                ctx.events.push(SpaceEvent::WeaponFired {
                    shooter: id,
                    weapon: WeaponKind::Ballistic,
                });
            }

            let launch_dir = nose.unwrap_or(forward);

            let mut fired_torpedo = false;
            if (input.buttons & BTN_FIRE_MISSILE) != 0
                && input.missile_target == 0
                && ship.torpedo_ammo > 0
                && ship.torpedo_cooldown_timer <= 0.0
                && let Some(target) = assault::pick_torpedo_target(
                    &torpedo_targets,
                    cfg,
                    &map,
                    team,
                    collided_pos,
                    forward,
                )
            {
                ship.torpedo_ammo -= 1;
                ship.torpedo_cooldown_timer = cfg.assault.torpedo.cooldown;
                fired_torpedo = true;
                new_torpedoes.push((id, target, nose));
                ctx.events.push(SpaceEvent::WeaponFired {
                    shooter: id,
                    weapon: WeaponKind::Missile,
                });
            }

            // `missile_target == 0` is a torpedo request (no unguided missile fallback),
            // and missiles use their own finite ammo bank independent of the ballistic magazine.
            if (input.buttons & BTN_FIRE_MISSILE) != 0
                && !fired_torpedo
                && ship.missile_cd <= 0.0
                && input.missile_target != 0
                && ship.missile_ammo > 0
            {
                ship.missile_cd = cfg.missile_cooldown;
                ship.missile_ammo -= 1;
                // Homing missiles explicitly do NOT use lag-comp rewind.
                let cand = PlayerId(input.missile_target);
                let check_dir = decode_aim_oct(input.aim_oct_x, input.aim_oct_y)
                    .map(Vec3::from)
                    .or(nose)
                    .unwrap_or(forward);
                let lock = alive_positions.get(&cand).and_then(|&t_pos| {
                    let valid_target = cand != id
                        && !protected.contains(&cand)
                        && !allied(team, teams.get(&cand).copied().unwrap_or(0))
                        && matches!(
                            kinds.get(&cand),
                            Some(&(KIND_FIGHTER | KIND_BOMBER | KIND_TORPEDO))
                        );
                    if !valid_target {
                        return None;
                    }
                    let delta = t_pos - collided_pos;
                    let dist = delta.length();
                    if dist > cfg.missile_lock_range * 1.1 {
                        return None;
                    }
                    let cos = if dist > 1e-4 {
                        (delta / dist).dot(check_dir)
                    } else {
                        1.0
                    };
                    if cos < 0.90 {
                        return None;
                    }
                    let hull_blocked = map
                        .raycast_hulls(collided_pos.to_array(), t_pos.to_array())
                        .is_some();
                    let obs_blocked = map.obstacles().iter().any(|o| {
                        !o.is_station
                            && sphere_sweep_hit(collided_pos, t_pos, Vec3::from(o.center), o.radius)
                                .is_some()
                    });
                    (!hull_blocked && !obs_blocked).then_some(cand)
                });
                new_projectiles.push(Projectile {
                    owner: id,
                    kind: WeaponKind::Missile,
                    position: collided_pos + launch_dir * (cfg.ship_radius + 1.5),
                    velocity: launch_dir * cfg.missile_speed,
                    target: lock,
                    ttl: cfg.missile_ttl,
                    team,
                });
                ctx.events.push(SpaceEvent::WeaponFired {
                    shooter: id,
                    weapon: WeaponKind::Missile,
                });
            }
        }

        for (shooter, target, nose) in new_torpedoes {
            assault::spawn_torpedo(st, ctx.world, cfg, shooter, &target, nose);
        }

        // 2. Resolve hitscan lasers using bounded lag-compensation history.
        for (attacker, origin, dir, rewind_tick) in laser_shots {
            let full_end = origin + dir * cfg.laser_range;
            let full_len = origin.distance(full_end);
            // Occlude hitscan beam against solid arena obstacles.
            let mut obs_max_t = 1.0_f32;
            for obs in map.obstacles() {
                if obs.is_station {
                    continue;
                }
                if let Some((t_hit, _)) =
                    sphere_sweep_hit(origin, full_end, Vec3::from(obs.center), obs.radius)
                {
                    obs_max_t = obs_max_t.min(t_hit);
                }
            }
            let nearest_hull = map
                .raycast_hulls(origin.to_array(), full_end.to_array())
                .filter(|h| h.t <= obs_max_t);
            let max_t = nearest_hull.map_or(obs_max_t, |h| h.t);
            let end = origin + (full_end - origin) * max_t;
            let end_len = origin.distance(end);
            let obs_end = origin + (full_end - origin) * obs_max_t;
            let attacker_team = teams.get(&attacker).copied().unwrap_or(0);
            let allow_graze =
                nearest_hull.is_none_or(|h| !allied(attacker_team, map.team_of_hull(h.hull)));
            let rel_hull_t = if obs_max_t > 1e-6 {
                (max_t / obs_max_t).min(1.0)
            } else {
                0.0
            };
            let mut best: Option<(PlayerId, f32)> = None;
            for (&victim, ship) in &st.ships {
                if victim == attacker || !ship.alive || allied(attacker_team, ship.team) {
                    continue;
                }
                // Internal carrier core is only damaged via hostile hull contact once unlocked.
                if ship.kind == KIND_CARRIER_CORE {
                    continue;
                }
                let Some(pos) = (if rewind_tick < ctx.tick {
                    st.position_at_tick(victim, rewind_tick)
                } else {
                    None
                })
                .or_else(|| ctx.world.get(ship.entity).map(|e| e.position)) else {
                    continue;
                };
                let radius = assault::laser_hit_radius(cfg, ship.kind);
                let hit_dist = if assault::is_outer_subsystem(ship.kind) {
                    assault::subsystem_segment_hit(
                        origin,
                        obs_end,
                        rel_hull_t,
                        allow_graze,
                        pos,
                        ship.aim_dir,
                        radius,
                    )
                } else {
                    sphere_sweep_hit(origin, end, pos, radius).map(|(t, _)| t * end_len)
                };
                if let Some(dist) = hit_dist
                    && best.is_none_or(|(_, best_d)| dist < best_d)
                {
                    best = Some((victim, dist));
                }
            }
            if let Some(hull_hit) = nearest_hull {
                let hit_team = map.team_of_hull(hull_hit.hull);
                if !allied(attacker_team, hit_team)
                    && assault::core_unlocked(&st.ships, hit_team)
                    && let Some(core_id) = assault::core_of(&st.ships, hit_team)
                    && st.ships.get(&core_id).is_some_and(|s| s.alive)
                {
                    let hull_dist = hull_hit.t * full_len;
                    if best.is_none_or(|(_, best_d)| hull_dist < best_d) {
                        best = Some((core_id, hull_dist));
                    }
                }
            }
            if let Some((victim_id, _)) = best
                && st
                    .ships
                    .get(&victim_id)
                    .is_some_and(|s| s.kind >= KIND_SHIELD_GEN)
            {
                let strike = assault::Strike::Weapon(WeaponKind::Laser);
                assault::hit_static(
                    &mut st.ships,
                    frozen,
                    cfg,
                    attacker,
                    victim_id,
                    strike,
                    ctx.events,
                );
                continue;
            }
            if let Some((victim_id, _)) = best
                && let Some(target) = st.ships.get_mut(&victim_id)
                && target.alive
            {
                let (v_pos, v_vel) = ctx
                    .world
                    .get(target.entity)
                    .map_or((Vec3::ZERO, Vec3::ZERO), |e| (e.position, e.velocity));
                let (s_dmg, h_dmg, broke, dead) = apply_damage(
                    target,
                    v_pos,
                    v_vel,
                    Some(origin),
                    cfg.laser_damage,
                    cfg,
                    &map,
                );
                ctx.emit(SpaceEvent::Hit {
                    attacker,
                    victim: victim_id,
                    weapon: WeaponKind::Laser,
                    shield_damage: s_dmg,
                    hull_damage: h_dmg,
                });
                if broke {
                    ctx.emit(SpaceEvent::ShieldBroken { victim: victim_id });
                }
                if dead {
                    destroy_ship(
                        victim_id,
                        Some(attacker),
                        target,
                        ctx.world,
                        cfg,
                        ctx.events,
                    );
                }
            }
        }

        // 3. Step ballistic projectiles & homing missiles (swept-segment CCD, no missile rewind).
        st.projectiles.extend(new_projectiles);
        let mut surviving = Vec::with_capacity(st.projectiles.len());
        let projectiles = std::mem::take(&mut st.projectiles);
        for mut proj in projectiles {
            proj.ttl -= dt;
            if proj.ttl <= 0.0 {
                continue;
            }
            if proj.kind == WeaponKind::Missile
                && let Some(target_id) = proj.target
                && let Some(t_ship) = st.ships.get(&target_id)
                && t_ship.alive
                && let Some(t_pos) = ctx.world.get(t_ship.entity).map(|e| e.position)
            {
                let desired = (t_pos - proj.position).normalize_or_zero();
                let current = proj.velocity.normalize_or_zero();
                let blended =
                    (current + desired * (cfg.missile_turn_rate * dt)).normalize_or_zero();
                proj.velocity = blended * cfg.missile_speed;
            }
            let prev = proj.position;
            let next = prev + proj.velocity * dt;
            proj.position = next;
            let seg_len = prev.distance(next);

            // Asteroid / obstacle nearest impact check.
            let obs_t = map
                .obstacles()
                .iter()
                .filter(|o| !o.is_station)
                .filter_map(|o| {
                    sphere_sweep_hit(prev, next, Vec3::from(o.center), o.radius).map(|(t, _)| t)
                })
                .min_by(f32::total_cmp);
            let obs_max_t = obs_t.unwrap_or(1.0);
            let obs_end = prev + (next - prev) * obs_max_t;
            let nearest_hull = map
                .raycast_hulls(prev.to_array(), next.to_array())
                .filter(|h| h.t <= obs_max_t);
            let block_t = nearest_hull.map_or(obs_max_t, |h| h.t);
            let clamped_next = prev + (next - prev) * block_t;
            let clamped_len = prev.distance(clamped_next);
            let allow_graze =
                nearest_hull.is_none_or(|h| !allied(proj.team, map.team_of_hull(h.hull)));
            let rel_hull_t = if obs_max_t > 1e-6 {
                (block_t / obs_max_t).min(1.0)
            } else {
                0.0
            };

            // Ship / outer-subsystem nearest surface hit check via spatial grid around segment midpoint.
            let mid = (prev + obs_end) * 0.5;
            // Subsystems and torpedoes are far larger than ships; the query must reach their centers.
            let max_radius = cfg.assault.max_hit_radius(cfg.ship_radius);
            let search_r = prev.distance(obs_end) * 0.5 + max_radius + 1.0;
            let mut best: Option<(PlayerId, f32)> = None;
            for raw in st.grid.query_radius(mid, search_r) {
                let cand = PlayerId(raw as u32);
                if cand == proj.owner {
                    continue;
                }
                let Some(ship) = st.ships.get(&cand) else {
                    continue;
                };
                if !ship.alive || allied(proj.team, ship.team) {
                    continue;
                }
                if ship.kind == KIND_CARRIER_CORE {
                    continue;
                }
                let Some(pos) = ctx.world.get(ship.entity).map(|e| e.position) else {
                    continue;
                };
                let radius = kind_hit_radius(cfg, ship.kind);
                let hit_dist = if assault::is_outer_subsystem(ship.kind) {
                    assault::subsystem_segment_hit(
                        prev,
                        obs_end,
                        rel_hull_t,
                        allow_graze,
                        pos,
                        ship.aim_dir,
                        radius,
                    )
                } else {
                    sphere_sweep_hit(prev, clamped_next, pos, radius).map(|(t, _)| t * clamped_len)
                };
                if let Some(dist) = hit_dist
                    && best.is_none_or(|(_, best_d)| dist < best_d)
                {
                    best = Some((cand, dist));
                }
            }
            if let Some(hull_hit) = nearest_hull {
                let hit_team = map.team_of_hull(hull_hit.hull);
                if !allied(proj.team, hit_team)
                    && assault::core_unlocked(&st.ships, hit_team)
                    && let Some(core_id) = assault::core_of(&st.ships, hit_team)
                    && st.ships.get(&core_id).is_some_and(|s| s.alive)
                {
                    let hull_dist = hull_hit.t * seg_len;
                    if best.is_none_or(|(_, best_d)| hull_dist < best_d) {
                        best = Some((core_id, hull_dist));
                    }
                }
            }
            if let Some((victim_id, _)) = best {
                if st
                    .ships
                    .get(&victim_id)
                    .is_some_and(|s| s.kind >= KIND_SHIELD_GEN)
                {
                    let strike = assault::Strike::Weapon(proj.kind);
                    assault::hit_static(
                        &mut st.ships,
                        frozen,
                        cfg,
                        proj.owner,
                        victim_id,
                        strike,
                        ctx.events,
                    );
                    continue;
                }
                if let Some(target) = st.ships.get_mut(&victim_id)
                    && target.alive
                {
                    let dmg = match proj.kind {
                        WeaponKind::Ballistic => cfg.ballistic_damage,
                        WeaponKind::Missile => cfg.missile_damage,
                        WeaponKind::Laser => cfg.laser_damage,
                    };
                    let (v_pos, v_vel) = ctx
                        .world
                        .get(target.entity)
                        .map_or((Vec3::ZERO, Vec3::ZERO), |e| (e.position, e.velocity));
                    let (s_dmg, h_dmg, broke, dead) =
                        apply_damage(target, v_pos, v_vel, Some(prev), dmg, cfg, &map);
                    ctx.emit(SpaceEvent::Hit {
                        attacker: proj.owner,
                        victim: victim_id,
                        weapon: proj.kind,
                        shield_damage: s_dmg,
                        hull_damage: h_dmg,
                    });
                    if broke {
                        ctx.emit(SpaceEvent::ShieldBroken { victim: victim_id });
                    }
                    if dead {
                        destroy_ship(
                            victim_id,
                            Some(proj.owner),
                            target,
                            ctx.world,
                            cfg,
                            ctx.events,
                        );
                    }
                }
                continue;
            }
            if nearest_hull.is_some() || obs_t.is_some() {
                continue;
            }
            surviving.push(proj);
        }
        st.projectiles = surviving;
        assault::step_torpedoes(st, ctx.world, cfg, &map, dt, ctx.events);
        assault::step_plasma_flak(st, ctx.world, cfg, &map, dt, &alive_positions, ctx.events);
        assault::update_round(st, ctx.world, cfg, &map, dt, ctx.events);

        // 4. Record tick positions into bounded lag-comp ring buffer.
        let snapshot: BTreeMap<PlayerId, Vec3> = st
            .ships
            .iter()
            .filter(|(_, s)| s.alive)
            .filter_map(|(&id, s)| ctx.world.get(s.entity).map(|e| (id, e.position)))
            .collect();
        st.history.push_back((ctx.tick, snapshot));
        let max_history = (((cfg.rewind_max_ms as f32 / 1000.0) / dt.max(1e-4)).ceil() as usize)
            .saturating_add(4);
        while st.history.len() > max_history {
            st.history.pop_front();
        }
    }

    fn write_entity(st: &SpaceState, world: &World, e: EntityId, w: &mut FieldWriter) {
        if let Some(entity) = world.get(e) {
            if let Some(bolt) = st.assault.bolts.get(&e) {
                let speed = bolt.vel.length();
                let dir = if speed > 1e-6 {
                    bolt.vel / speed
                } else {
                    Vec3::NEG_Z
                };
                let yaw = dir.z.atan2(dir.x);
                let pitch = dir.y.clamp(-1.0, 1.0).asin();
                w.write_f32(entity.position.x);
                w.write_f32(entity.position.y);
                w.write_f32(entity.position.z);
                w.write_u32(bolt.turret.0);
                w.write_f32(speed);
                w.write_f32(pitch);
                w.write_u8(1);
                w.write_u8(bolt.team);
                w.write_u8(KIND_PLASMA);
                w.write_f32(yaw);
                for _ in 0..4 {
                    w.write_u8(0);
                }
                w.write_u8(DOCK_NONE);
                return;
            }
            let owner = entity.owner.map_or(0, |p| p.0);
            let ship = entity.owner.and_then(|p| st.ships.get(&p));
            let turret_state = entity.owner.and_then(|p| st.assault.turrets.get(&p));
            // The match clock rides in the core's (otherwise unused) shield slot;
            // turret gun pitch rides in the turret's shield slot (matching plasma bolts).
            let (hull, shield, alive) = ship.map_or((0.0, 0.0, 0u8), |s| {
                let shield = if s.kind == KIND_CARRIER_CORE {
                    st.assault.remaining_match_secs.max(0.0)
                } else if s.kind == KIND_CARRIER_TURRET {
                    let aim = turret_state
                        .map_or(s.aim_dir, |t| t.aim)
                        .normalize_or_zero();
                    aim.y.clamp(-1.0, 1.0).asin()
                } else {
                    s.shield
                };
                (s.hull, shield, u8::from(s.alive))
            });
            let (team, kind, yaw) = ship.map_or((0, KIND_FIGHTER, 0.0), |s| {
                let dir = if s.kind == KIND_CARRIER_TURRET {
                    turret_state
                        .map_or(s.aim_dir, |t| t.aim)
                        .normalize_or_zero()
                } else {
                    s.aim_dir
                };
                (s.team, s.kind, dir.z.atan2(dir.x))
            });
            let quads = ship
                .filter(|s| s.kind <= KIND_BOMBER && st.cfg.max_shield > 0.0)
                .map_or([0u8; 4], |s| {
                    let quad_max = st.cfg.max_shield * 0.25;
                    s.shield_quads
                        .map(|q| (255.0 * (q / quad_max).clamp(0.0, 1.0)).round() as u8)
                });
            let aux = ship.map_or(DOCK_NONE, |s| {
                if s.kind == KIND_CARRIER_TURRET {
                    let engaged =
                        turret_state.is_some_and(|t| t.target.is_some()) && !st.assault.frozen();
                    if engaged { AUX_TURRET_ENGAGED } else { 0 }
                } else {
                    let mut bits = (s.dock.phase as u8) & 0b11;
                    if s.dock.phase == DockPhase::Approach
                        && matches!(
                            s.dock.stage,
                            ApproachStage::ToMouth | ApproachStage::IntoBay
                        )
                    {
                        bits |= AUX_DOCK_EXTERIOR;
                    }
                    bits
                }
            });
            w.write_f32(entity.position.x);
            w.write_f32(entity.position.y);
            w.write_f32(entity.position.z);
            w.write_u32(owner);
            w.write_f32(hull);
            w.write_f32(shield);
            w.write_u8(alive);
            w.write_u8(team);
            w.write_u8(kind);
            w.write_f32(yaw);
            for q in quads {
                w.write_u8(q);
            }
            w.write_u8(aux);
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EntityFields {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub owner: u32,
    pub hull: f32,
    pub shield: f32,
    pub alive: bool,
    pub team: u8,
    pub kind: u8,
    pub yaw: f32,
    pub shield_quads: [u8; 4],
    pub aux: u8,
}

pub fn read_entity(r: &mut sim::FieldReader<'_>) -> Option<EntityFields> {
    Some(EntityFields {
        x: r.read_f32()?,
        y: r.read_f32()?,
        z: r.read_f32()?,
        owner: r.read_u32()?,
        hull: r.read_f32()?,
        shield: r.read_f32()?,
        alive: r.read_u8()? != 0,
        team: r.read_u8()?,
        kind: r.read_u8()?,
        yaw: r.read_f32()?,
        shield_quads: [r.read_u8()?, r.read_u8()?, r.read_u8()?, r.read_u8()?],
        aux: r.read_u8()?,
    })
}

#[cfg(test)]
mod tests {
    #[test]
    fn carrier_contact_stops_ship_at_hangar_side_wall() {
        let map = SpaceMap::test_fixture();
        // Start inside Aurora Bay 01 and cross the rear wall (carrier-local y = -170), in server axes.
        let from = map::aurora_to_server([-465.0, -220.0, -19.0]);
        let to = map::aurora_to_server([-465.0, -150.0, -19.0]);
        let hit = map
            .resolve_carrier_contact(from, to, DEFAULT_SHIP_RADIUS)
            .expect("rear wall");
        assert!(hit.normal.distance(-Vec3::X) < 1e-4, "{:?}", hit.normal);
        // Wall at local y = -170 minus ship radius (4) and 0.25 skin.
        let expected_x = map::aurora_to_server([-465.0, -174.25, -19.0]).x;
        assert!(
            (hit.position.x - expected_x).abs() < 1e-3,
            "{:?}",
            hit.position
        );
        assert!(
            map.resolve_carrier_contact(hit.position, hit.position, DEFAULT_SHIP_RADIUS)
                .is_none()
        );
        // Zero-length step already embedded in the 80 m divider is still resolved and ejected.
        let buried = map::aurora_to_server([-630.0, -220.0, -19.0]);
        let out = map
            .resolve_carrier_contact(buried, buried, DEFAULT_SHIP_RADIUS)
            .expect("embedded");
        assert!(
            map.resolve_carrier_contact(out.position, out.position, DEFAULT_SHIP_RADIUS)
                .is_none()
        );
        // Open air far from any hull.
        assert!(
            map.resolve_carrier_contact(Vec3::ZERO, Vec3::X, DEFAULT_SHIP_RADIUS)
                .is_none()
        );
    }

    use sim::Sim;

    use super::*;

    const ALICE: PlayerId = PlayerId(1);
    const BOB: PlayerId = PlayerId(2);

    fn config_with_obstacle(obs: Obstacle) -> SpaceConfig {
        let mut cfg = SpaceConfig::test_fixture();
        cfg.map = Some(Arc::new(SpaceMap::test_fixture().with_extra_obstacle(obs)));
        cfg
    }

    #[test]
    fn write_read_entity_roundtrip() {
        let mut sim =
            Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::test_fixture(), 7, 30);
        sim.join(ALICE, &JoinData::default());
        let id = sim.state.ship_of(ALICE).expect("ship").entity;
        let mut w = FieldWriter::default();
        sim.write_entity(id, &mut w);
        let mut r = sim::FieldReader::new(w.as_bytes());
        let f = read_entity(&mut r).expect("decoded");
        assert!(r.is_empty());
        assert_eq!(f.owner, ALICE.0);
        assert!(f.hull > 0.0);
        assert!(f.alive);
        assert!(read_entity(&mut sim::FieldReader::new(&w.as_bytes()[..12])).is_none());
    }

    #[test]
    fn angled_collision_reflects_with_speed_proportional_bounce() {
        let bounce_vel = |initial_vel: Vec3| -> Vec3 {
            let cfg = config_with_obstacle(Obstacle {
                center: [0.0, 0.0, -30.0],
                radius: 10.0,
                is_station: false,
            });
            let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 9, 30);
            sim.join(ALICE, &JoinData::default());
            let ship = sim.state.ships.get_mut(&ALICE).unwrap();
            ship.dock = DockState::default();
            let e = ship.entity;
            // Offset on +X so the ship strikes the right flank of the sphere at an angle.
            let ent = sim.world.get_mut(e).unwrap();
            ent.position = Vec3::new(9.0, 0.0, -18.0);
            ent.velocity = initial_vel;
            let _ = sim.tick(BTreeMap::new());
            sim.world.get(e).unwrap().velocity
        };

        let slow = bounce_vel(Vec3::new(0.0, 0.0, -50.0));
        let fast = bounce_vel(Vec3::new(0.0, 0.0, -150.0));
        // Glancing strike on +X flank must deflect outward (+X) and rebound (+Z).
        assert!(
            fast.x > 100.0 && fast.z > 5.0,
            "expected angled ricochet, got {fast:?}"
        );
        assert!(
            fast.length() > slow.length() * 2.5,
            "faster impact must bounce proportionally harder: fast={fast:?}, slow={slow:?}"
        );
    }

    #[test]
    fn six_dof_flight_boost_damping_and_ccd_collision() {
        let cfg = config_with_obstacle(Obstacle {
            center: [0.0, 0.0, -30.0],
            radius: 8.0,
            is_station: false,
        });
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 7, 30);
        sim.join(ALICE, &JoinData::default());
        place(&mut sim, ALICE, Vec3::ZERO);
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;

        let boost_forward = SpaceInput {
            thrust_z: 127,
            buttons: BTN_BOOST,
            ..SpaceInput::default()
        };
        let mut collided = false;
        for _ in 0..30 {
            let evs = sim.tick(BTreeMap::from([(ALICE, boost_forward)]));
            if evs
                .iter()
                .any(|e| matches!(e, SpaceEvent::Collision { player, .. } if *player == ALICE))
            {
                collided = true;
                break;
            }
        }
        assert!(
            collided,
            "fast boosted ship must trigger CCD obstacle collision"
        );
        // Ship must bounce away from the obstacle at z = -30 (+Z outward normal).
        let vel_after = sim.world.get(alice_e).unwrap().velocity;
        assert!(
            vel_after.z > 0.0,
            "ship must bounce away from obstacle, got vel={vel_after:?}"
        );

        // Release thrust: flight-assist damping slows the ship down.
        let speed_after = sim.world.get(alice_e).unwrap().velocity.length();
        for _ in 0..30 {
            sim.tick(BTreeMap::new());
        }
        assert!(sim.world.get(alice_e).unwrap().velocity.length() < speed_after);
    }

    #[test]
    fn laser_lag_comp_rewind_hits_past_position() {
        let mut sim =
            Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::test_fixture(), 9, 30);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());

        place(&mut sim, ALICE, Vec3::ZERO);
        place(&mut sim, BOB, Vec3::new(0.0, 0.0, -50.0));
        let bob_e = sim.state.ship_of(BOB).unwrap().entity;

        // Tick 0 and tick 1 record Bob at (0, 0, -50).
        sim.tick(BTreeMap::new());
        sim.tick(BTreeMap::new());
        // Move Bob laterally out of the line of fire on tick 2.
        sim.world.get_mut(bob_e).unwrap().position = Vec3::new(40.0, 0.0, -50.0);
        sim.tick(BTreeMap::new());

        // On tick 3, Alice fires with client_tick = 1 (within 200ms rewind window) and hits Bob's tick-1 position.
        let (ox, oy) = encode_aim_oct([0.0, 0.0, -1.0]);
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
            aim_oct_x: ox,
            aim_oct_y: oy,
            client_tick: 1,
            ..SpaceInput::default()
        };
        let evs = sim.tick(BTreeMap::from([(ALICE, fire)]));
        assert!(evs.iter().any(|e| matches!(
            e,
            SpaceEvent::Hit { attacker, victim, weapon: WeaponKind::Laser, .. }
            if *attacker == ALICE && *victim == BOB
        )));
    }

    #[test]
    fn laser_is_blocked_by_intervening_obstacle() {
        let cfg = config_with_obstacle(Obstacle {
            center: [0.0, 0.0, -25.0],
            radius: 8.0,
            is_station: false,
        });
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 9, 30);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());

        place(&mut sim, ALICE, Vec3::ZERO);
        place(&mut sim, BOB, Vec3::new(0.0, 0.0, -60.0));

        let (ox, oy) = encode_aim_oct([0.0, 0.0, -1.0]);
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
            aim_oct_x: ox,
            aim_oct_y: oy,
            ..SpaceInput::default()
        };
        let evs = sim.tick(BTreeMap::from([(ALICE, fire)]));
        assert!(
            !evs.iter().any(|e| matches!(
                e,
                SpaceEvent::Hit {
                    weapon: WeaponKind::Laser,
                    ..
                }
            )),
            "obstacle between attacker and victim must block hitscan laser"
        );
    }

    #[test]
    fn shield_regen_destruction_cargo_loss_and_carrier_respawn() {
        let cfg = SpaceConfig {
            max_shield: 30.0,
            max_hull: 50.0,
            laser_damage: 40.0,
            laser_cooldown: 0.05,
            laser_heat: 5.0,
            respawn_secs: 0.5,
            cargo_drop_ratio: 0.5,
            ..SpaceConfig::test_fixture()
        };
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 11, 30);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());
        place(&mut sim, ALICE, Vec3::ZERO);
        place(&mut sim, BOB, Vec3::new(0.0, 0.0, -40.0));

        let (ox, oy) = encode_aim_oct([0.0, 0.0, -1.0]);
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
            aim_oct_x: ox,
            aim_oct_y: oy,
            ..SpaceInput::default()
        };
        let mut broke = false;
        let mut destroyed_cargo = 0;
        let mut respawned = false;
        for _ in 0..40 {
            for ev in sim.tick(BTreeMap::from([(ALICE, fire)])) {
                match ev {
                    SpaceEvent::ShieldBroken { victim } if victim == BOB => broke = true,
                    SpaceEvent::Destroyed {
                        victim, cargo_lost, ..
                    } if victim == BOB => destroyed_cargo = cargo_lost,
                    SpaceEvent::Respawned { player, .. } if player == BOB => respawned = true,
                    _ => {}
                }
            }
        }
        assert!(broke);
        assert_eq!(destroyed_cargo, 50);
        assert!(respawned);
        assert!(sim.state.ship_of(BOB).unwrap().alive);
        assert_eq!(sim.state.ship_of(BOB).unwrap().cargo, 50);
    }

    #[test]
    fn deterministic_npcs_and_300_player_scale_smoke() {
        let run = || {
            let cfg = SpaceConfig {
                npc_patrols: 3,
                npc_pirates: 3,
                ..SpaceConfig::test_fixture()
            };
            let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 99, 30);
            for i in 1..=300u32 {
                sim.join(PlayerId(i), &JoinData::default());
            }
            for _ in 0..5 {
                sim.tick(BTreeMap::new());
            }
            let e = sim.state.ship_of(PlayerId(0x8000_0000)).unwrap().entity;
            sim.world
                .get(e)
                .unwrap()
                .position
                .to_array()
                .map(f32::to_bits)
        };
        assert_eq!(run(), run());
    }

    #[test]
    fn out_of_bounds_destroys_ship_after_timeout_and_resets_on_return() {
        let cfg = SpaceConfig {
            out_of_bounds_secs: 15.0,
            ..SpaceConfig::test_fixture()
        };
        let radius = cfg.map.as_ref().unwrap().arena_radius();
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 7, 10);
        sim.join(ALICE, &JoinData::default());
        place(&mut sim, ALICE, Vec3::new(radius + 50.0, 0.0, 0.0));
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;

        // Fly outside boundary for 5s, then return inside -> timer resets.
        for _ in 0..50 {
            sim.tick(BTreeMap::new());
        }
        assert!(sim.state.ship_of(ALICE).unwrap().alive);
        assert!(sim.state.ship_of(ALICE).unwrap().out_of_bounds_timer >= 4.9);

        sim.world.get_mut(alice_e).unwrap().position = Vec3::new(radius - 50.0, 0.0, 0.0);
        sim.tick(BTreeMap::new());
        assert_eq!(sim.state.ship_of(ALICE).unwrap().out_of_bounds_timer, 0.0);

        // Stay outside for the full 15s -> ship is destroyed.
        sim.world.get_mut(alice_e).unwrap().position = Vec3::new(radius + 50.0, 0.0, 0.0);
        let mut destroyed = false;
        for _ in 0..155 {
            for ev in sim.tick(BTreeMap::new()) {
                if matches!(ev, SpaceEvent::Destroyed { victim, .. } if victim == ALICE) {
                    destroyed = true;
                }
            }
        }
        assert!(destroyed);
        assert!(!sim.state.ship_of(ALICE).unwrap().alive);
    }

    #[test]
    fn default_laser_never_overheats_and_custom_heat_still_caps() {
        let mut sim =
            Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::test_fixture(), 7, 20);
        sim.join(ALICE, &JoinData::default());
        place(&mut sim, ALICE, open_space());
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
            ..SpaceInput::default()
        };
        let mut fired = 0_u32;
        for _ in 0..200 {
            for ev in sim.tick(BTreeMap::from([(ALICE, fire)])) {
                if matches!(
                    ev,
                    SpaceEvent::WeaponFired {
                        shooter,
                        weapon: WeaponKind::Laser
                    } if shooter == ALICE
                ) {
                    fired += 1;
                }
            }
        }
        assert_eq!(sim.state.ship_of(ALICE).unwrap().heat, 0.0);
        assert!(
            fired >= 25,
            "default laser should sustain continuous fire without overheating, got {fired} shots"
        );

        let custom_cfg = SpaceConfig {
            laser_heat: 60.0,
            laser_cooldown: 0.05,
            heat_cool_rate: 0.0,
            ..SpaceConfig::test_fixture()
        };
        let mut custom_sim = Sim::<SpaceRules>::new(&MapData::default(), custom_cfg, 7, 20);
        custom_sim.join(ALICE, &JoinData::default());
        place(&mut custom_sim, ALICE, open_space());
        let mut custom_fired = 0_u32;
        for _ in 0..20 {
            for ev in custom_sim.tick(BTreeMap::from([(ALICE, fire)])) {
                if matches!(
                    ev,
                    SpaceEvent::WeaponFired {
                        shooter,
                        weapon: WeaponKind::Laser
                    } if shooter == ALICE
                ) {
                    custom_fired += 1;
                }
            }
        }
        assert_eq!(
            custom_fired, 1,
            "custom laser_heat > 0 must still cap at max_heat"
        );
    }

    const BOT_NAME: &str = "BOT-02-7";

    fn carriers_sim() -> Sim<SpaceRules> {
        Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::test_fixture(), 5, 30)
    }

    fn join_named(sim: &mut Sim<SpaceRules>, p: PlayerId, name: &str) -> Vec3 {
        sim.join(
            p,
            &JoinData {
                name: name.to_owned(),
            },
        );
        let e = sim.state.ship_of(p).expect("ship").entity;
        sim.world.get(e).expect("entity").position
    }

    #[test]
    fn carriers_join_and_respawn_use_separate_deterministic_clear_spawns() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        let human = join_named(&mut sim, ALICE, "Pilot");
        let bot = join_named(&mut sim, BOB, BOT_NAME);
        assert_eq!(human, map.landed_pad(TEAM_AURORA, ALICE.0));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Landed
        );
        assert_eq!(bot, map.bot_spawn(BOB.0));
        assert_eq!(sim.state.ship_of(BOB).unwrap().dock.phase, DockPhase::None);
        assert!(human.distance(bot) > 1000.0);

        for (p, spawn, expected_phase) in [
            (ALICE, human, DockPhase::Landed),
            (BOB, bot, DockPhase::None),
        ] {
            let ship = sim.state.ships.get_mut(&p).unwrap();
            ship.alive = false;
            ship.respawn_timer = 0.0;
            ship.orientation = Quat::from_rotation_y(1.0);
            ship.dock = DockState::default();
            let e = ship.entity;
            sim.world.get_mut(e).unwrap().position = Vec3::splat(5.0);
            let evs = sim.tick(BTreeMap::new());
            assert!(evs.iter().any(|ev| matches!(
                ev, SpaceEvent::Respawned { player, position } if *player == p && *position == spawn
            )));
            let respawned = sim.state.ship_of(p).unwrap();
            assert_eq!(respawned.orientation, Quat::IDENTITY);
            assert_eq!(respawned.dock.phase, expected_phase);
        }
    }

    /// Aurora-local point and heading as server position, velocity direction and orientation.
    fn fly_at_hull(
        sim: &mut Sim<SpaceRules>,
        from_local: [f32; 3],
        dir_local: [f32; 3],
        speed: f32,
        buttons: u8,
    ) -> Vec<SpaceEvent> {
        let dir_server = Vec3::new(dir_local[1], dir_local[2], -dir_local[0]).normalize();
        let e = sim.state.ship_of(ALICE).unwrap().entity;
        sim.world.get_mut(e).unwrap().position = map::aurora_to_server(from_local);
        sim.world.get_mut(e).unwrap().velocity = dir_server * speed;
        let ship = sim.state.ships.get_mut(&ALICE).unwrap();
        ship.orientation = Quat::from_rotation_arc(-Vec3::Z, dir_server);
        ship.dock = DockState::default();
        let input = SpaceInput {
            thrust_z: 127,
            buttons,
            ..SpaceInput::default()
        };
        let mut events = Vec::new();
        for _ in 0..60 {
            events.extend(sim.tick(BTreeMap::from([(ALICE, input)])));
            if events
                .iter()
                .any(|ev| matches!(ev, SpaceEvent::Collision { .. }))
            {
                break;
            }
        }
        events
    }

    #[test]
    fn carriers_head_on_hull_ram_is_lethal_and_respawns_in_the_hangar() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "Pilot");
        let events = fly_at_hull(
            &mut sim,
            [1700.0, 0.0, -10.0],
            [-1.0, 0.0, 0.0],
            250.0,
            BTN_BOOST,
        );
        assert!(
            events
                .iter()
                .any(|e| matches!(e, SpaceEvent::Destroyed { victim, .. } if *victim == ALICE))
        );
        let mut respawned = None;
        for _ in 0..200 {
            for ev in sim.tick(BTreeMap::new()) {
                if let SpaceEvent::Respawned { player, position } = ev {
                    respawned = Some((player, position));
                }
            }
        }
        assert_eq!(
            respawned,
            Some((ALICE, map.landed_pad(TEAM_AURORA, ALICE.0)))
        );
    }

    #[test]
    fn carriers_glancing_hull_contact_is_harmless_and_moderate_impact_hurts() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        // Flank at x=500, ~6 degrees off parallel: normal speed well under the safe limit.
        let events = fly_at_hull(&mut sim, [300.0, 300.0, -20.0], [1.0, -0.09, 0.0], 200.0, 0);
        let impact = events
            .iter()
            .find_map(|e| match e {
                SpaceEvent::Collision { impact_speed, .. } => Some(*impact_speed),
                _ => None,
            })
            .expect("flank contact");
        assert!(impact <= 25.0, "{impact}");
        let ship = sim.state.ship_of(ALICE).unwrap();
        assert!(ship.alive && ship.shield == 100.0 && ship.hull == 100.0);

        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        let events = fly_at_hull(&mut sim, [500.0, 290.0, -20.0], [0.0, -1.0, 0.0], 100.0, 0);
        assert!(
            events
                .iter()
                .any(|e| matches!(e, SpaceEvent::Collision { .. }))
        );
        let ship = sim.state.ship_of(ALICE).unwrap();
        assert!(ship.alive && ship.shield < 100.0, "{}", ship.shield);
    }

    #[test]
    fn carriers_mode_hull_flight_ignores_sphere_proxies_but_keeps_asteroids() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        // Inside a coarse sphere but outside the real hull boxes: no contact.
        let events = fly_at_hull(&mut sim, [1200.0, 100.0, -130.0], [0.0, 0.0, -1.0], 10.0, 0);
        assert!(
            !events
                .iter()
                .any(|e| matches!(e, SpaceEvent::Collision { .. }))
        );

        let map = SpaceMap::test_fixture();
        let rock = map
            .obstacles()
            .iter()
            .find(|o| !o.is_station)
            .unwrap()
            .clone();
        let e = sim.state.ship_of(ALICE).unwrap().entity;
        let c = Vec3::from(rock.center);
        sim.world.get_mut(e).unwrap().position = c + Vec3::new(rock.radius + 12.0, 0.0, 0.0);
        sim.world.get_mut(e).unwrap().velocity = Vec3::new(-150.0, 0.0, 0.0);
        let mut hit = false;
        for _ in 0..10 {
            hit |= sim
                .tick(BTreeMap::new())
                .iter()
                .any(|ev| matches!(ev, SpaceEvent::Collision { .. }));
        }
        assert!(hit);
    }

    #[test]
    fn carriers_asteroid_crash_uses_hull_crash_damage() {
        let map = SpaceMap::test_fixture();
        let rock = map
            .obstacles()
            .iter()
            .find(|o| !o.is_station)
            .unwrap()
            .clone();
        let crash_at = |speed: f32| {
            let mut sim = carriers_sim();
            join_named(&mut sim, ALICE, "Pilot");
            let ship = sim.state.ships.get_mut(&ALICE).unwrap();
            ship.dock = DockState::default();
            let (e, full) = (ship.entity, ship.shield + ship.hull);
            let c = Vec3::from(rock.center);
            sim.world.get_mut(e).unwrap().position = c + Vec3::new(rock.radius + 4.0, 0.0, 0.0);
            sim.world.get_mut(e).unwrap().velocity = Vec3::new(-speed, 0.0, 0.0);
            for _ in 0..10 {
                sim.tick(BTreeMap::new());
            }
            let ship = sim.state.ship_of(ALICE).unwrap();
            (ship.alive, ship.shield + ship.hull, full)
        };
        let (alive, hp, full) = crash_at(70.0);
        assert!(
            alive && hp < full,
            "70 m/s must hurt like a hull crash: {hp}"
        );
        let (_, fast_hp, _) = crash_at(250.0);
        assert!(
            fast_hp < hp,
            "crash damage must grow with impact speed: {fast_hp} vs {hp}"
        );
    }

    #[test]
    fn same_sdk_bot_name_from_different_clients_never_overlaps_and_survives_reconnect() {
        let mut sim = carriers_sim();
        let first = join_named(&mut sim, PlayerId(2), "BOT-01-1");
        let second = join_named(&mut sim, PlayerId(3), "BOT-01-1");
        assert!(first.distance(second) >= 25.0, "{first} {second}");

        sim.leave(PlayerId(2));
        assert_eq!(join_named(&mut sim, PlayerId(2), "BOT-01-9"), first);
    }

    #[test]
    fn carriers_keep_fighter_combat_and_hulls_occlude_lasers() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "Pilot");
        join_named(&mut sim, BOB, "Rival");
        for p in [ALICE, BOB] {
            sim.state.ships.get_mut(&p).unwrap().dock = DockState::default();
        }
        let hull = map
            .obstacles()
            .iter()
            .rev()
            .find(|o| o.is_station)
            .expect("bastion sphere");
        let c = Vec3::from(hull.center);
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;
        let bob_e = sim.state.ship_of(BOB).unwrap().entity;
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
            ..SpaceInput::default()
        };
        let laser_hit = |evs: &[SpaceEvent]| {
            evs.iter().any(|e| {
                matches!(e, SpaceEvent::Hit { weapon: WeaponKind::Laser, victim, .. } if *victim == BOB)
            })
        };

        // Open space: Alice fires along her spawn aim direction at Bob 60 m ahead.
        let aim = sim.state.ship_of(ALICE).unwrap().aim_dir;
        let open = Vec3::new(c.x + 600.0, c.y + 700.0, c.z);
        sim.world.get_mut(alice_e).unwrap().position = open;
        sim.world.get_mut(bob_e).unwrap().position = open + aim * 60.0;
        assert!(laser_hit(&sim.tick(BTreeMap::from([(ALICE, fire)]))));

        // Through the end sphere of the chain: both sides along Alice's aim axis of the hull sphere.
        sim.world.get_mut(alice_e).unwrap().position = c - aim * 190.0;
        sim.world.get_mut(bob_e).unwrap().position = c + aim * 190.0;
        sim.world.get_mut(alice_e).unwrap().velocity = Vec3::ZERO;
        sim.world.get_mut(bob_e).unwrap().velocity = Vec3::ZERO;
        for _ in 0..2 {
            assert!(!laser_hit(&sim.tick(BTreeMap::from([(ALICE, fire)]))));
        }
    }
    fn team_of(sim: &Sim<SpaceRules>, p: u32) -> u8 {
        sim.state.ship_of(PlayerId(p)).unwrap().team
    }

    #[test]
    fn default_config_has_carriers_balance_values() {
        let c = SpaceConfig::test_fixture();
        assert!(c.map.is_some());
        assert_eq!(
            (c.max_speed, c.shield_regen_delay, c.shield_regen_per_sec),
            (130.0, 8.5, 14.0)
        );
        assert!((c.max_speed * c.boost_multiplier - 205.0).abs() < 1e-3);
        assert_eq!((c.missile_speed, c.missile_lock_range), (320.0, 700.0));
    }

    #[test]
    fn teams_balance_across_humans_and_bots_with_idempotent_rejoin_and_bombers() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        let names = [
            "Pilot", "BOT-01-1", "BOT-02-1", "Ace", "BOT-03-1", "BOT-04-1", "BOT-05-1", "BOT-06-1",
        ];
        for (i, name) in names.iter().enumerate() {
            let pid = i as u32 + 1;
            let pos = join_named(&mut sim, PlayerId(pid), name);
            let team = team_of(&sim, pid);
            assert_eq!(team, if i % 2 == 0 { 1 } else { 2 }, "{name}");
            let expected = if carriers::parse_sdk_bot_name(name).is_some() {
                Vec3::from(map.carrier_spawn(team, pid as usize))
            } else {
                map.landed_pad(team, pid)
            };
            assert_eq!(pos, expected);
        }
        join_named(&mut sim, PlayerId(3), "BOT-02-1");
        assert_eq!(team_of(&sim, 3), 1);
        for team in [1, 2] {
            let bots: Vec<_> = sim
                .state
                .ships
                .values()
                .filter(|s| s.team == team && s.is_bot)
                .collect();
            assert!(bots.iter().any(|s| s.kind == KIND_BOMBER), "team {team}");
        }
        for p in [1, 4] {
            assert_eq!(sim.state.ship_of(PlayerId(p)).unwrap().kind, KIND_FIGHTER);
        }
    }

    fn open_space() -> Vec3 {
        let map = SpaceMap::test_fixture();
        let hull = map.obstacles().iter().rev().find(|o| o.is_station).unwrap();
        Vec3::from(hull.center) + Vec3::new(600.0, 700.0, 0.0)
    }

    fn place(sim: &mut Sim<SpaceRules>, p: PlayerId, pos: Vec3) {
        let ship = sim.state.ships.get_mut(&p).unwrap();
        ship.dock = DockState::default();
        let e = ship.entity;
        let ent = sim.world.get_mut(e).unwrap();
        ent.position = pos;
        ent.velocity = Vec3::ZERO;
    }

    fn hits_on(evs: &[SpaceEvent], victim: PlayerId) -> bool {
        evs.iter()
            .any(|e| matches!(e, SpaceEvent::Hit { victim: v, .. } if *v == victim))
    }

    #[test]
    fn friendly_fire_is_blocked_for_lasers_and_missiles() {
        let (carol, rival) = (PlayerId(3), BOB);
        for (button, ticks) in [(BTN_FIRE_LASER, 1), (BTN_FIRE_MISSILE, 30)] {
            let mut sim = carriers_sim();
            join_named(&mut sim, ALICE, "Pilot");
            join_named(&mut sim, rival, "Rival");
            join_named(&mut sim, carol, "Mate");
            assert_eq!(
                (team_of(&sim, 1), team_of(&sim, 2), team_of(&sim, 3)),
                (1, 2, 1)
            );
            let aim = sim.state.ship_of(ALICE).unwrap().aim_dir;
            let open = open_space();
            place(&mut sim, ALICE, open);
            place(&mut sim, rival, open + aim * 2000.0);
            place(&mut sim, carol, open + aim * 60.0);
            let fire_ally = SpaceInput {
                buttons: button,
                missile_target: if button == BTN_FIRE_MISSILE {
                    carol.0
                } else {
                    0
                },
                ..SpaceInput::default()
            };
            let (mut ally_hit, mut foe_hit) = (false, false);
            for _ in 0..ticks {
                let evs = sim.tick(BTreeMap::from([(ALICE, fire_ally)]));
                ally_hit |= hits_on(&evs, carol);
            }
            assert!(!ally_hit && sim.state.ship_of(carol).unwrap().shield == 100.0);
            place(&mut sim, rival, open + aim * 60.0);
            place(&mut sim, carol, open + aim * 2000.0);
            sim.state.ships.get_mut(&ALICE).unwrap().laser_cd = 0.0;
            sim.state.ships.get_mut(&ALICE).unwrap().missile_cd = 0.0;
            let fire_foe = SpaceInput {
                buttons: button,
                missile_target: if button == BTN_FIRE_MISSILE {
                    rival.0
                } else {
                    0
                },
                ..SpaceInput::default()
            };
            for _ in 0..ticks {
                foe_hit |= hits_on(&sim.tick(BTreeMap::from([(ALICE, fire_foe)])), rival);
            }
            assert!(foe_hit, "enemy must still be hit");
        }
    }

    #[test]
    fn aim_oct_round_trips_across_the_sphere_and_reserves_zero() {
        assert_eq!(decode_aim_oct(0, 0), None);
        let mut dirs = vec![
            [0.0, 0.0, -1.0],
            [0.0, 0.0, 1.0],
            [1.0, 0.0, 0.0],
            [0.0, -1.0, 0.0],
        ];
        let n = 20_000;
        for i in 0..n {
            let z = 1.0 - 2.0 * (i as f32 + 0.5) / n as f32;
            let r = (1.0 - z * z).sqrt();
            let a = i as f32 * 2.399_963;
            dirs.push([r * a.cos(), r * a.sin(), z]);
        }
        for d in dirs {
            let (ox, oy) = encode_aim_oct(d);
            let back = Vec3::from(decode_aim_oct(ox, oy).expect("non-zero"));
            let want = Vec3::from(d);
            let deg = back.cross(want).length().atan2(back.dot(want)).to_degrees();
            assert!(deg < 0.01, "{d:?} -> {deg}");
        }
        let mut input = SpaceInput {
            aim_oct_x: i16::MIN,
            aim_oct_y: i16::MIN,
            ..SpaceInput::default()
        };
        SpaceRules::sanitize(&mut input, &SpaceConfig::test_fixture());
        assert_eq!((input.aim_oct_x, input.aim_oct_y), (-32767, -32767));
    }

    #[test]
    fn off_axis_aim_hits_without_rotating_the_thrust_frame() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        join_named(&mut sim, BOB, "Rival");
        let open = open_space();
        let dir = Vec3::new(1.0, 1.0, 0.5).normalize();
        place(&mut sim, ALICE, open);
        place(&mut sim, BOB, open + dir * 80.0);
        let (ox, oy) = encode_aim_oct(dir.to_array());
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
            aim_oct_x: ox,
            aim_oct_y: oy,
            ..SpaceInput::default()
        };
        assert!(hits_on(&sim.tick(BTreeMap::from([(ALICE, fire)])), BOB));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().orientation,
            Quat::IDENTITY
        );
    }

    #[test]
    fn hangar_collisions_slide_without_damage_but_outer_hull_hurts() {
        let boost = BTN_BOOST;
        // Spawned Aurora pilot faces lateral UE -Y (server -X) out of the hangar mouth.
        let mut facing_sim = carriers_sim();
        join_named(&mut facing_sim, ALICE, "Pilot");
        assert!(
            facing_sim
                .state
                .ship_of(ALICE)
                .unwrap()
                .aim_dir
                .distance(-Vec3::X)
                < 1e-4
        );
        // Aft wall, fore wall, floor, roof and rear wall of both Aurora bays at full boost.
        for bay_x in [-465.0, -795.0] {
            for dir in [
                [-1.0, 0.0, 0.0],
                [1.0, 0.0, 0.0],
                [0.0, 0.0, -1.0],
                [0.0, 0.0, 1.0],
                [0.0, 1.0, 0.0],
            ] {
                let mut sim = carriers_sim();
                join_named(&mut sim, ALICE, "Pilot");
                let events = fly_at_hull(&mut sim, [bay_x, -220.0, -19.0], dir, 205.0, boost);
                assert!(
                    events
                        .iter()
                        .any(|e| matches!(e, SpaceEvent::Collision { .. })),
                    "{bay_x} {dir:?}"
                );
                let ship = sim.state.ship_of(ALICE).unwrap();
                assert!(
                    ship.alive && ship.shield == 100.0 && ship.hull == 100.0,
                    "{bay_x} {dir:?}"
                );
                assert_eq!(ship.collision_stun, 0.0);
                let d = Vec3::new(dir[1], dir[2], -dir[0]);
                let vel = sim.world.get(ship.entity).unwrap().velocity;
                assert!(
                    vel.dot(d).abs() < 1e-2,
                    "{bay_x} {dir:?} still moving into the wall: {vel}"
                );
            }
        }
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        fly_at_hull(
            &mut sim,
            [500.0, 290.0, -20.0],
            [0.0, -1.0, 0.0],
            205.0,
            boost,
        );
        assert!(sim.state.ship_of(ALICE).unwrap().shield < 100.0);
    }

    #[test]
    fn sanitize_keeps_valid_shield_cmds_and_clamps_invalid_bits() {
        let cfg = SpaceConfig::test_fixture();
        for cmd in 0..=CMD_DOCK_TOGGLE {
            let mut input = SpaceInput {
                buttons: BTN_FIRE_LASER | (cmd << SHIELD_CMD_SHIFT),
                roll: 127,
                ..SpaceInput::default()
            };
            SpaceRules::sanitize(&mut input, &cfg);
            assert_eq!(
                (input.buttons & SHIELD_CMD_MASK) >> SHIELD_CMD_SHIFT,
                cmd,
                "cmd {cmd} must survive sanitize"
            );
            assert_ne!(input.buttons & BTN_FIRE_LASER, 0);
            assert_eq!(input.roll, 127);
        }
        let mut input = SpaceInput {
            buttons: BTN_BOOST | (7 << SHIELD_CMD_SHIFT),
            ..SpaceInput::default()
        };
        SpaceRules::sanitize(&mut input, &cfg);
        assert_eq!(
            (input.buttons & SHIELD_CMD_MASK) >> SHIELD_CMD_SHIFT,
            0,
            "invalid shield cmd 7 must clamp to 0"
        );
        assert_ne!(input.buttons & BTN_BOOST, 0);
    }

    #[test]
    fn carriers_fighter_survives_two_frontal_missiles() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "Alice");
        let cfg = sim.state.cfg.clone();
        let victim = sim.state.ships.get_mut(&ALICE).unwrap();
        victim.aim_dir = Vec3::X;
        let front = Some(Vec3::new(100.0, 0.0, 0.0));
        for _ in 0..2 {
            let (_, _, _, destroyed) = apply_damage(
                victim,
                Vec3::ZERO,
                Vec3::ZERO,
                front,
                cfg.missile_damage,
                &cfg,
                &map,
            );
            assert!(!destroyed);
        }
    }

    #[test]
    fn carriers_shield_quadrants_take_directional_damage_equalize_and_transfer() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "Alice");
        join_named(&mut sim, BOB, "Bob");
        let cfg = SpaceConfig {
            shield_damage_mult: 1.0,
            hull_damage_mult: 1.0,
            ..sim.state.cfg.clone()
        };
        let qmax = cfg.max_shield * 0.25;
        let victim = sim.state.ships.get_mut(&ALICE).unwrap();
        victim.aim_dir = Vec3::X;
        victim.roll_rad = 0.0;
        victim.set_full_shields(cfg.max_shield);
        assert_eq!(victim.shield_quads, [qmax; 4]);
        assert_eq!(victim.shield, cfg.max_shield);

        // Hit from directly in front (+X) with damage > quad_max -> overflows directly to hull.
        let (shield_dmg, hull_dmg, shield_broke, destroyed) = apply_damage(
            victim,
            Vec3::ZERO,
            Vec3::ZERO,
            Some(Vec3::new(100.0, 0.0, 0.0)),
            qmax + 15.0,
            &cfg,
            &map,
        );
        assert!((shield_dmg - qmax).abs() < 1e-4);
        assert!((hull_dmg - 15.0).abs() < 1e-4);
        assert!(shield_broke);
        assert!(!destroyed);
        assert_eq!(victim.shield_quads[0], 0.0);
        assert_eq!(victim.shield_quads[1], qmax);
        assert_eq!(victim.shield_quads[2], qmax);
        assert_eq!(victim.shield_quads[3], qmax);
        assert!((victim.shield - 3.0 * qmax).abs() < 1e-4);
        assert!((victim.hull - (cfg.max_hull - 15.0)).abs() < 1e-4);

        // Equalize spreads the remaining 3*qmax evenly across all 4 quadrants.
        apply_shield_cmd(victim, SHIELD_CMD_EQUALIZE, cfg.max_shield);
        for q in victim.shield_quads {
            assert!((q - 0.75 * qmax).abs() < 1e-4);
        }
        assert!((victim.shield - 3.0 * qmax).abs() < 1e-4);

        // Transfer to front pulls 25% of quad_max (evenly from the other 3) into front.
        apply_shield_cmd(victim, SHIELD_CMD_FRONT, cfg.max_shield);
        assert!((victim.shield_quads[0] - qmax).abs() < 1e-4);
        let expected_other = 0.75 * qmax - (0.25 * qmax / 3.0);
        for &idx in &[1usize, 2, 3] {
            assert!((victim.shield_quads[idx] - expected_other).abs() < 1e-4);
        }
        assert!((victim.shield - 3.0 * qmax).abs() < 1e-4);

        // A held/repeated input applies once; release then press applies again.
        let before = victim.shield_quads;
        handle_shield_input(victim, SHIELD_CMD_REAR, cfg.max_shield);
        let after_first = victim.shield_quads;
        assert_ne!(after_first, before);
        handle_shield_input(victim, SHIELD_CMD_REAR, cfg.max_shield);
        assert_eq!(victim.shield_quads, after_first);
        handle_shield_input(victim, SHIELD_CMD_NONE, cfg.max_shield);
        handle_shield_input(victim, SHIELD_CMD_REAR, cfg.max_shield);
        assert_ne!(victim.shield_quads, after_first);

        // Roll by +90 deg (right wing down): a hit from +Y (above world) now hits the left wing (index 2).
        victim.roll_rad = std::f32::consts::FRAC_PI_2;
        assert_eq!(
            hit_quadrant(victim, Vec3::ZERO, Vec3::ZERO, Vec3::new(0.0, 50.0, 0.0)),
            2
        );
    }

    #[test]
    fn wire_roundtrip_preserves_shield_quads_and_plasma_bolts() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Alice");
        let cfg = sim.state.cfg.clone();
        let qmax = cfg.max_shield * 0.25;
        let entity = {
            let ship = sim.state.ships.get_mut(&ALICE).unwrap();
            ship.shield_quads = [qmax, qmax * 0.5, qmax * 0.25, 0.0];
            ship.sync_shield();
            ship.entity
        };
        let mut fw = FieldWriter::default();
        SpaceRules::write_entity(&sim.state, &sim.world, entity, &mut fw);
        assert_eq!(fw.as_bytes().len(), 36);
        let fields = read_entity(&mut sim::FieldReader::new(fw.as_bytes())).unwrap();
        assert_eq!(fields.kind, KIND_FIGHTER);
        assert_eq!(fields.aux, DOCK_LANDED);
        assert_eq!(fields.shield_quads[0], 255);
        assert!((i16::from(fields.shield_quads[1]) - 128).abs() <= 1);
        assert!((i16::from(fields.shield_quads[2]) - 64).abs() <= 1);
        assert_eq!(fields.shield_quads[3], 0);

        // Plasma bolt round-trip.
        let bolt_vel = Vec3::new(0.0, 325.0, 562.9165);
        let bolt_ent = sim.world.spawn(sim::Entity {
            position: Vec3::new(10.0, 20.0, 30.0),
            velocity: bolt_vel,
            rotation: glam::Quat::IDENTITY,
            owner: None,
            replication: sim::Replication::default(),
        });
        sim.state.assault.bolts.insert(
            bolt_ent,
            assault::PlasmaBolt {
                turret: PlayerId(1002),
                team: TEAM_BASTION,
                ttl: 1.5,
                vel: bolt_vel,
            },
        );
        let mut bw = FieldWriter::default();
        SpaceRules::write_entity(&sim.state, &sim.world, bolt_ent, &mut bw);
        assert_eq!(bw.as_bytes().len(), 36);
        let bf = read_entity(&mut sim::FieldReader::new(bw.as_bytes())).unwrap();
        assert!(bf.alive);
        assert_eq!(bf.kind, KIND_PLASMA);
        assert_eq!(bf.team, TEAM_BASTION);
        assert_eq!(bf.owner, 1002);
        assert!((bf.hull - bolt_vel.length()).abs() < 1e-2);
        assert!((bf.shield - (bolt_vel.y / bolt_vel.length()).asin()).abs() < 1e-4);
        assert_eq!(bf.shield_quads, [0; 4]);
        assert_eq!(bf.aux, DOCK_NONE);
    }

    #[test]
    fn cmd6_edge_launches_and_exits_bay_within_bounded_ticks() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "AuroraPilot"); // TEAM_AURORA
        join_named(&mut sim, BOB, "BastionPilot"); // TEAM_BASTION
        let cfg = sim.state.cfg.clone();

        for (pid, team) in [(ALICE, TEAM_AURORA), (BOB, TEAM_BASTION)] {
            assert_eq!(
                sim.state.ship_of(pid).unwrap().dock.phase,
                DockPhase::Landed
            );
            let launch_dir = Vec3::from(map.launch_direction(team));
            let cmd6 = SpaceInput {
                buttons: CMD_DOCK_TOGGLE << SHIELD_CMD_SHIFT,
                ..SpaceInput::default()
            };
            sim.tick(BTreeMap::from([(pid, cmd6)]));
            let ship = sim.state.ship_of(pid).unwrap();
            assert_eq!(
                ship.dock.phase,
                DockPhase::None,
                "team {team} must launch on cmd 6"
            );
            assert!(
                !ship.dock.armed,
                "must disarm until leaving interior footprint"
            );
            let ent = sim.world.get(ship.entity).unwrap();
            let expected_vel = launch_dir * (DOCK_LAUNCH_SPEED_FRAC * cfg.max_speed);
            assert!(
                ent.velocity.distance(expected_vel) < 1e-2,
                "team {team} vel={:?} expected={:?}",
                ent.velocity,
                expected_vel
            );

            // Apply forward world-space thrust along launch_dir (matching UE client 0.7 throttle).
            let thrust = SpaceInput {
                thrust_x: (launch_dir.x * 90.0).round() as i8,
                thrust_y: (launch_dir.y * 90.0).round() as i8,
                thrust_z: (-launch_dir.z * 90.0).round() as i8,
                ..SpaceInput::default()
            };
            let mut exited = false;
            for _ in 0..90 {
                let evs = sim.tick(BTreeMap::from([(pid, thrust)]));
                assert!(
                    !evs.iter().any(
                        |ev| matches!(ev, SpaceEvent::Collision { player, .. } if *player == pid)
                    ),
                    "team {team} collided while launching"
                );
                let pos = sim
                    .world
                    .get(sim.state.ship_of(pid).unwrap().entity)
                    .unwrap()
                    .position;
                if !map.is_in_team_hangar_zone(team, pos) {
                    exited = true;
                    break;
                }
            }
            assert!(exited, "team {team} must exit hangar bay within 90 ticks");
            assert!(sim.state.ship_of(pid).unwrap().dock.armed);
        }
    }

    #[test]
    fn thrust_rising_edge_launches_with_world_dir_and_held_thrust_does_not() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "AuroraPilot");
        // Pressing W while facing Aurora's launch_dir (-X) sends world-space thrust_x = -127.
        let world_w = SpaceInput {
            thrust_x: -127,
            ..SpaceInput::default()
        };
        sim.tick(BTreeMap::from([(ALICE, world_w)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Landed,
            "throttle held through a respawn must not launch"
        );
        sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        sim.tick(BTreeMap::from([(ALICE, world_w)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::None
        );

        // Now test held thrust from before landing: land via L while holding thrust_x = -127.
        let mut sim2 = carriers_sim();
        join_named(&mut sim2, ALICE, "AuroraPilot");
        let pad = map.landed_pad(TEAM_AURORA, ALICE.0);
        let ship = sim2.state.ships.get_mut(&ALICE).unwrap();
        ship.dock = DockState::default();
        let e = ship.entity;
        sim2.world.get_mut(e).unwrap().position = pad + Vec3::new(0.0, 2.0, 0.0);
        // Trigger Approach while already holding world-space thrust.
        let land_while_thrusting = SpaceInput {
            thrust_x: -127,
            buttons: CMD_DOCK_TOGGLE << SHIELD_CMD_SHIFT,
            ..SpaceInput::default()
        };
        sim2.tick(BTreeMap::from([(ALICE, land_while_thrusting)]));
        assert_eq!(
            sim2.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Approach
        );
        // Keep holding thrust_x = -127 through touchdown and several ticks after.
        let mut landed = false;
        for _ in 0..60 {
            sim2.tick(BTreeMap::from([(ALICE, world_w)]));
            if sim2.state.ship_of(ALICE).unwrap().dock.phase == DockPhase::Landed {
                landed = true;
            }
        }
        assert!(landed, "ship must reach Landed");
        assert_eq!(
            sim2.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Landed,
            "held thrust from before landing must not immediately relaunch"
        );
        // Release thrust for 1 tick, then press again -> rising edge launches.
        sim2.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        assert_eq!(
            sim2.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Landed
        );
        sim2.tick(BTreeMap::from([(ALICE, world_w)]));
        assert_eq!(
            sim2.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::None
        );
    }

    #[test]
    fn dock_toggle_inside_footprint_lands_and_outside_is_ignored_and_auto_land_works() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "AuroraPilot");
        let cmd6 = SpaceInput {
            buttons: CMD_DOCK_TOGGLE << SHIELD_CMD_SHIFT,
            ..SpaceInput::default()
        };
        // Outside footprint: L is ignored.
        place(&mut sim, ALICE, open_space());
        sim.tick(BTreeMap::from([(ALICE, cmd6)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::None
        );
        // Release L.
        sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));

        // Inside footprint: L triggers Approach -> Landed in bounded ticks.
        let start = map::aurora_to_server([-465.0, -235.0, -20.0]);
        place(&mut sim, ALICE, start);
        sim.tick(BTreeMap::from([(ALICE, cmd6)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Approach
        );
        // Release L, then press L again during Approach -> cancels back to None with armed=false.
        sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        sim.tick(BTreeMap::from([(ALICE, cmd6)]));
        let ship = sim.state.ship_of(ALICE).unwrap();
        assert_eq!(ship.dock.phase, DockPhase::None);
        assert!(!ship.dock.armed);

        // Release L, trigger L again, and let Approach complete to Landed.
        sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        sim.tick(BTreeMap::from([(ALICE, cmd6)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Approach
        );
        for _ in 0..300 {
            sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
            if sim.state.ship_of(ALICE).unwrap().dock.phase == DockPhase::Landed {
                break;
            }
        }
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Landed
        );

        // Auto-land: armed ship hovering inside footprint with zero thrust for ~1 s enters Approach.
        place(&mut sim, ALICE, start);
        sim.state.ships.get_mut(&ALICE).unwrap().dock.armed = true;
        let mut entered_approach = false;
        for _ in 0..40 {
            sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
            if sim.state.ship_of(ALICE).unwrap().dock.phase == DockPhase::Approach {
                entered_approach = true;
                break;
            }
        }
        assert!(
            entered_approach,
            "armed slow hover inside footprint must auto-land"
        );
    }

    #[test]
    fn dock_protected_ship_takes_no_damage_and_is_excluded_from_missile_lock() {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "AuroraPilot"); // Landed inside Aurora interior
        join_named(&mut sim, BOB, "BastionPilot");
        let cfg = sim.state.cfg.clone();

        let alice_pos = sim
            .world
            .get(sim.state.ship_of(ALICE).unwrap().entity)
            .unwrap()
            .position;
        let (sd, hd, broke, dead) = apply_damage(
            sim.state.ships.get_mut(&ALICE).unwrap(),
            alice_pos,
            Vec3::ZERO,
            Some(alice_pos + Vec3::X * 20.0),
            999.0,
            &cfg,
            &map,
        );
        assert_eq!((sd, hd, broke, dead), (0.0, 0.0, false, false));
        assert_eq!(sim.state.ship_of(ALICE).unwrap().hull, cfg.max_hull);
        assert_eq!(sim.state.ship_of(ALICE).unwrap().shield, cfg.max_shield);

        // Enemy firing a missile right in front of landed Alice must not acquire lock.
        place(&mut sim, BOB, alice_pos - Vec3::X * 40.0);
        let (ox, oy) = encode_aim_oct(Vec3::X.to_array());
        let fire_missile = SpaceInput {
            buttons: BTN_FIRE_MISSILE,
            missile_target: ALICE.0,
            aim_oct_x: ox,
            aim_oct_y: oy,
            ..SpaceInput::default()
        };
        sim.tick(BTreeMap::from([(BOB, fire_missile)]));
        let missile = sim
            .state
            .projectiles
            .iter()
            .find(|p| p.owner == BOB && p.kind == WeaponKind::Missile)
            .expect("missile spawned");
        assert_eq!(
            missile.target, None,
            "dock-protected ship must be excluded from missile lock"
        );
    }

    #[test]
    fn docked_repair_restores_hull_and_shields_and_stops_on_launch() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "AuroraPilot");
        let cfg = sim.state.cfg.clone();
        {
            let ship = sim.state.ships.get_mut(&ALICE).unwrap();
            ship.hull = 50.0;
            ship.shield_quads = [5.0, 10.0, 0.0, 15.0];
            ship.sync_shield();
            ship.shield_delay = cfg.shield_regen_delay;
            ship.torpedo_ammo = 0;
        }
        // Tick 15 times while Landed (~0.5 s): hull and shields must increase and torpedoes refill.
        for _ in 0..15 {
            sim.tick(BTreeMap::new());
        }
        let (hull_mid, shield_mid, torps) = {
            let s = sim.state.ship_of(ALICE).unwrap();
            (s.hull, s.shield, s.torpedo_ammo)
        };
        assert!(
            hull_mid > 50.0 && hull_mid < cfg.max_hull,
            "hull={hull_mid}"
        );
        assert!(shield_mid > 30.0, "shield={shield_mid}");
        assert_eq!(torps, assault::TORPEDO_MAX_AMMO);

        // Launch before repair finishes -> hull repair stops immediately.
        let cmd6 = SpaceInput {
            buttons: CMD_DOCK_TOGGLE << SHIELD_CMD_SHIFT,
            ..SpaceInput::default()
        };
        sim.tick(BTreeMap::from([(ALICE, cmd6)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::None
        );
        let hull_at_launch = sim.state.ship_of(ALICE).unwrap().hull;
        for _ in 0..15 {
            sim.tick(BTreeMap::new());
        }
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().hull,
            hull_at_launch,
            "hull repair must stop on launch"
        );
    }

    #[test]
    fn missile_explicit_target_honoured_over_nearer_ship_and_invalid_goes_unguided() {
        let mut sim = carriers_sim();
        const CAROL: PlayerId = PlayerId(3);
        join_named(&mut sim, ALICE, "AuroraPilot");
        join_named(&mut sim, BOB, "BastionNear");
        join_named(&mut sim, CAROL, "BastionFar");
        sim.state.ships.get_mut(&ALICE).unwrap().team = TEAM_AURORA;
        sim.state.ships.get_mut(&BOB).unwrap().team = TEAM_BASTION;
        sim.state.ships.get_mut(&CAROL).unwrap().team = TEAM_BASTION;

        let base = open_space();
        place(&mut sim, ALICE, base);
        place(&mut sim, BOB, base + Vec3::X * 180.0);
        place(&mut sim, CAROL, base + Vec3::X * 320.0);

        let (nx, ny) = encode_aim_oct(Vec3::X.to_array());
        sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_MISSILE,
                missile_target: CAROL.0,
                nose_oct_x: nx,
                nose_oct_y: ny,
                ..SpaceInput::default()
            },
        )]));
        let first = sim
            .state
            .projectiles
            .iter()
            .find(|p| p.owner == ALICE && p.kind == WeaponKind::Missile)
            .expect("first missile");
        assert_eq!(
            first.target,
            Some(CAROL),
            "explicit missile_target must be honoured over nearer ship BOB"
        );

        // Reset cooldown and fire with an invalid target id (no silent retarget to BOB).
        sim.state.projectiles.clear();
        sim.state.ships.get_mut(&ALICE).unwrap().missile_cd = 0.0;
        sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_MISSILE,
                missile_target: 9999,
                nose_oct_x: nx,
                nose_oct_y: ny,
                ..SpaceInput::default()
            },
        )]));
        let second = sim
            .state
            .projectiles
            .iter()
            .find(|p| p.owner == ALICE && p.kind == WeaponKind::Missile)
            .expect("second missile");
        assert_eq!(
            second.target, None,
            "invalid missile_target must launch unguided without retargeting"
        );
    }

    #[test]
    fn missile_launches_along_nose_not_thrust() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "AuroraPilot");
        place(&mut sim, ALICE, open_space());
        let (nx, ny) = encode_aim_oct(Vec3::X.to_array());
        sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                thrust_z: 127,
                buttons: BTN_FIRE_MISSILE,
                missile_target: 9999,
                nose_oct_x: nx,
                nose_oct_y: ny,
                ..SpaceInput::default()
            },
        )]));
        let missile = sim
            .state
            .projectiles
            .iter()
            .find(|p| p.owner == ALICE && p.kind == WeaponKind::Missile)
            .expect("missile spawned");
        let dir = missile.velocity.normalize();
        assert!(
            dir.dot(Vec3::X) > 0.99,
            "missile must launch along nose (+X), got {dir}"
        );
    }

    #[test]
    fn turret_replicates_gun_aim_engaged_bit_and_slews_back_to_mount_normal() {
        let mut sim = carriers_sim();
        join_named(&mut sim, BOB, "BastionPilot");
        sim.state.ships.get_mut(&BOB).unwrap().team = TEAM_BASTION;

        let read_turret = |sim: &sim::Sim<SpaceRules>, tid: PlayerId| {
            let e = sim.state.ships[&tid].entity;
            let mut w = sim::FieldWriter::default();
            SpaceRules::write_entity(&sim.state, &sim.world, e, &mut w);
            read_entity(&mut sim::FieldReader::new(w.as_bytes())).expect("turret fields")
        };
        let dir_from_yaw_pitch = |yaw: f32, pitch: f32| {
            Vec3::new(
                pitch.cos() * yaw.cos(),
                pitch.sin(),
                pitch.cos() * yaw.sin(),
            )
        };

        let (&tid, t_pos, mount_n) = sim
            .state
            .ships
            .iter()
            .find_map(|(id, s)| {
                if s.kind == KIND_CARRIER_TURRET
                    && s.team == TEAM_AURORA
                    && s.aim_dir.normalize_or_zero().y > 0.5
                {
                    let pos = sim.world.get(s.entity)?.position;
                    Some((id, pos, s.aim_dir.normalize_or_zero()))
                } else {
                    None
                }
            })
            .expect("dorsal Aurora turret");

        // Far away enemy -> idle, not engaged, aim aligned with mount_normal.
        place(&mut sim, BOB, open_space());
        sim.tick(BTreeMap::new());
        let idle = read_turret(&sim, tid);
        assert_eq!(idle.aux & AUX_TURRET_ENGAGED, 0);
        assert!(dir_from_yaw_pitch(idle.yaw, idle.shield).dot(mount_n) > 0.99);

        // Place enemy in flak range off-axis -> turret engages and slews away from mount_normal.
        let target_offset = Vec3::X * 220.0 + mount_n * 180.0;
        place(&mut sim, BOB, t_pos + target_offset);
        for _ in 0..30 {
            place(&mut sim, BOB, t_pos + target_offset);
            sim.tick(BTreeMap::new());
        }
        let engaged = read_turret(&sim, tid);
        assert_ne!(
            engaged.aux & AUX_TURRET_ENGAGED,
            0,
            "turret with target in range must set AUX_TURRET_ENGAGED"
        );
        let engaged_dir = dir_from_yaw_pitch(engaged.yaw, engaged.shield);
        assert!(
            engaged_dir.dot(mount_n) < 0.95,
            "engaged turret must slew off mount_normal, got dot={}",
            engaged_dir.dot(mount_n)
        );

        // Move enemy away -> engaged bit clears and aim slews back to mount_normal.
        place(&mut sim, BOB, open_space());
        for _ in 0..60 {
            sim.tick(BTreeMap::new());
        }
        let returned = read_turret(&sim, tid);
        assert_eq!(returned.aux & AUX_TURRET_ENGAGED, 0);
        let returned_dir = dir_from_yaw_pitch(returned.yaw, returned.shield);
        assert!(
            returned_dir.dot(mount_n) > 0.99,
            "idle turret must slew back to mount_normal, got dot={}",
            returned_dir.dot(mount_n)
        );
    }

    #[test]
    fn exterior_dock_request_lands_ignores_far_or_behind_aborts_on_l_and_protects_only_in_footprint()
     {
        let mut sim = carriers_sim();
        let map = SpaceMap::test_fixture();
        join_named(&mut sim, ALICE, "AuroraPilot");
        let cfg = sim.state.cfg.clone();
        let cmd_dock = SpaceInput {
            buttons: CMD_DOCK_TOGGLE << SHIELD_CMD_SHIFT,
            ..SpaceInput::default()
        };

        let launch_dir = Vec3::from(map.launch_direction(TEAM_AURORA));
        let bay_mouth = map::aurora_to_server([-465.0, -350.0, -10.0]);
        let near_mouth = bay_mouth + launch_dir * 250.0;
        let far_mouth = bay_mouth + launch_dir * 750.0;
        let behind_hull = map::aurora_to_server([-465.0, 220.0, 0.0]);

        // Far (> 600 m) and behind hull are rejected.
        assert!(!map.can_request_dock(TEAM_AURORA, far_mouth));
        assert!(!map.can_request_dock(TEAM_AURORA, behind_hull));
        for p in [far_mouth, behind_hull] {
            place(&mut sim, ALICE, p);
            sim.tick(BTreeMap::from([(ALICE, cmd_dock)]));
            assert_eq!(
                sim.state.ship_of(ALICE).unwrap().dock.phase,
                DockPhase::None
            );
            sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        }

        // Near mouth: L initiates exterior approach with AUX_DOCK_EXTERIOR set.
        assert!(map.can_request_dock(TEAM_AURORA, near_mouth));
        place(&mut sim, ALICE, near_mouth);
        sim.tick(BTreeMap::from([(ALICE, cmd_dock)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Approach
        );
        let mut w = sim::FieldWriter::default();
        SpaceRules::write_entity(
            &sim.state,
            &sim.world,
            sim.state.ship_of(ALICE).unwrap().entity,
            &mut w,
        );
        let f = read_entity(&mut sim::FieldReader::new(w.as_bytes())).unwrap();
        assert_ne!(f.aux & AUX_DOCK_EXTERIOR, 0);

        // Outside interior footprint: NOT damage-protected during exterior approach.
        let pos_now = sim
            .world
            .get(sim.state.ship_of(ALICE).unwrap().entity)
            .unwrap()
            .position;
        let (sd, hd, _, _) = apply_damage(
            sim.state.ships.get_mut(&ALICE).unwrap(),
            pos_now,
            Vec3::ZERO,
            Some(pos_now + Vec3::X * 20.0),
            20.0,
            &cfg,
            &map,
        );
        assert!(
            sd + hd > 0.0,
            "ship outside interior footprint must take damage during exterior approach"
        );

        // Release L, tick a few frames to build velocity, then press L to abort keeping velocity.
        sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        for _ in 0..5 {
            sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        }
        let vel_before_abort = sim
            .world
            .get(sim.state.ship_of(ALICE).unwrap().entity)
            .unwrap()
            .velocity;
        assert!(vel_before_abort.length() > 10.0);
        sim.tick(BTreeMap::from([(ALICE, cmd_dock)]));
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::None
        );
        let vel_after_abort = sim
            .world
            .get(sim.state.ship_of(ALICE).unwrap().entity)
            .unwrap()
            .velocity;
        assert!(
            vel_after_abort.length() > 5.0,
            "aborting exterior approach must preserve ship velocity"
        );

        // Re-engage from near_mouth and let autopilot complete ToMouth -> IntoBay -> Descend -> Landed.
        sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
        place(&mut sim, ALICE, near_mouth);
        sim.tick(BTreeMap::from([(ALICE, cmd_dock)]));
        for _ in 0..600 {
            sim.tick(BTreeMap::from([(ALICE, SpaceInput::default())]));
            if sim.state.ship_of(ALICE).unwrap().dock.phase == DockPhase::Landed {
                break;
            }
        }
        assert_eq!(
            sim.state.ship_of(ALICE).unwrap().dock.phase,
            DockPhase::Landed
        );
        let landed_pos = sim
            .world
            .get(sim.state.ship_of(ALICE).unwrap().entity)
            .unwrap()
            .position;
        let (sd2, hd2, _, _) = apply_damage(
            sim.state.ships.get_mut(&ALICE).unwrap(),
            landed_pos,
            Vec3::ZERO,
            Some(landed_pos + Vec3::X * 20.0),
            99.0,
            &cfg,
            &map,
        );
        assert_eq!(
            (sd2, hd2),
            (0.0, 0.0),
            "landed ship inside footprint must be damage-protected"
        );
    }

    #[test]
    fn carriers_laser_gimbal_clamps_to_26_deg_from_nose_and_unclamped_without_nose() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "AuroraPilot");
        join_named(&mut sim, BOB, "BastionPilot");
        sim.state.ships.get_mut(&ALICE).unwrap().team = TEAM_AURORA;
        sim.state.ships.get_mut(&BOB).unwrap().team = TEAM_BASTION;

        let base = open_space();
        let nose_x = Vec3::X;
        let (nx, ny) = encode_aim_oct(nose_x.to_array());
        let laser_hit = |evs: &[SpaceEvent]| {
            evs.iter().any(|e| {
                matches!(e, SpaceEvent::Hit { weapon: WeaponKind::Laser, victim, .. } if *victim == BOB)
            })
        };

        // 60 deg off nose: clamped to 26 deg, so victim on the raw 60 deg line is missed.
        let aim_60 = Vec3::new(
            60.0_f32.to_radians().cos(),
            0.0,
            60.0_f32.to_radians().sin(),
        );
        let (a60x, a60y) = encode_aim_oct(aim_60.to_array());
        place(&mut sim, ALICE, base);
        place(&mut sim, BOB, base + aim_60 * 150.0);
        let evs_clamped = sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_LASER,
                aim_oct_x: a60x,
                aim_oct_y: a60y,
                nose_oct_x: nx,
                nose_oct_y: ny,
                ..SpaceInput::default()
            },
        )]));
        assert!(
            !laser_hit(&evs_clamped),
            "laser 60 deg off nose must be clamped and miss victim on raw 60 deg line"
        );

        // Same 60 deg shot with no nose (0, 0): unclamped, so it hits.
        sim.state.ships.get_mut(&ALICE).unwrap().laser_cd = 0.0;
        place(&mut sim, ALICE, base);
        place(&mut sim, BOB, base + aim_60 * 150.0);
        let evs_no_nose = sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_LASER,
                aim_oct_x: a60x,
                aim_oct_y: a60y,
                nose_oct_x: 0,
                nose_oct_y: 0,
                ..SpaceInput::default()
            },
        )]));
        assert!(
            laser_hit(&evs_no_nose),
            "laser without nose_oct must stay unclamped and hit"
        );

        // 10 deg off nose: inside 26 deg cone, so it hits.
        let aim_10 = Vec3::new(
            10.0_f32.to_radians().cos(),
            0.0,
            10.0_f32.to_radians().sin(),
        );
        let (a10x, a10y) = encode_aim_oct(aim_10.to_array());
        sim.state.ships.get_mut(&ALICE).unwrap().laser_cd = 0.0;
        place(&mut sim, ALICE, base);
        place(&mut sim, BOB, base + aim_10 * 150.0);
        let evs_10 = sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_LASER,
                aim_oct_x: a10x,
                aim_oct_y: a10y,
                nose_oct_x: nx,
                nose_oct_y: ny,
                ..SpaceInput::default()
            },
        )]));
        assert!(
            laser_hit(&evs_10),
            "laser 10 deg off nose must hit within 26 deg gimbal"
        );
    }

    #[test]
    fn carriers_laser_hit_radius_is_6m_for_fighters() {
        let laser_hit = |evs: &[SpaceEvent]| {
            evs.iter().any(|e| {
                matches!(e, SpaceEvent::Hit { weapon: WeaponKind::Laser, victim, .. } if *victim == BOB)
            })
        };

        // Carriers: 5 m perpendicular offset from fighter centre hits (radius 6 m).
        let mut csim = carriers_sim();
        join_named(&mut csim, ALICE, "AuroraPilot");
        join_named(&mut csim, BOB, "BastionPilot");
        csim.state.ships.get_mut(&ALICE).unwrap().team = TEAM_AURORA;
        csim.state.ships.get_mut(&BOB).unwrap().team = TEAM_BASTION;
        let base = open_space();
        place(&mut csim, ALICE, base);
        place(&mut csim, BOB, base + Vec3::new(100.0, 0.0, 5.0));
        let (ox, oy) = encode_aim_oct(Vec3::X.to_array());
        let cevs = csim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_LASER,
                aim_oct_x: ox,
                aim_oct_y: oy,
                nose_oct_x: ox,
                nose_oct_y: oy,
                ..SpaceInput::default()
            },
        )]));
        assert!(
            laser_hit(&cevs),
            "carriers laser passing 5 m from fighter centre must hit"
        );
    }

    #[test]
    fn space_config_validate_and_toml_roundtrip() {
        // Config with no map attached must fail validation loudly.
        let mut no_map = SpaceConfig::test_fixture();
        no_map.map = None;
        let missing_err = no_map.validate().unwrap_err();
        assert!(
            missing_err.contains("map: missing"),
            "unexpected error: {missing_err}"
        );

        let carriers_cfg = SpaceConfig::test_fixture();
        assert!(carriers_cfg.validate().is_ok());

        let mut bad_speed = carriers_cfg.clone();
        bad_speed.assault.flak.plasma_speed = 0.0;
        let err = bad_speed.validate().unwrap_err();
        assert!(
            err.contains("assault.flak.plasma_speed"),
            "unexpected error: {err}"
        );

        let mut bad_radius = carriers_cfg.clone();
        bad_radius.assault.subsystems.core.hit_radius = 1000.0;
        let err = bad_radius.validate().unwrap_err();
        assert!(
            err.contains("assault.subsystems.core.hit_radius"),
            "unexpected error: {err}"
        );

        let bad_rewind = SpaceConfig {
            rewind_max_ms: MAX_REWIND_MS + 1,
            ..SpaceConfig::test_fixture()
        };
        assert!(bad_rewind.validate().unwrap_err().contains("rewind_max_ms"));

        let bad_ship_r = SpaceConfig {
            ship_radius: MAX_SHIP_RADIUS + 1.0,
            ..SpaceConfig::test_fixture()
        };
        assert!(bad_ship_r.validate().unwrap_err().contains("ship_radius"));

        let bad_lock = SpaceConfig {
            missile_lock_range: MAX_MAP_RANGE + 1.0,
            ..SpaceConfig::test_fixture()
        };
        assert!(
            bad_lock
                .validate()
                .unwrap_err()
                .contains("missile_lock_range")
        );

        let bad_npcs = SpaceConfig {
            npc_patrols: MAX_NPCS,
            npc_pirates: 1,
            ..SpaceConfig::test_fixture()
        };
        assert!(bad_npcs.validate().unwrap_err().contains("npc_patrols"));

        let bad_proj_speed = SpaceConfig {
            ballistic_speed: MAX_MAP_RANGE + 1.0,
            ..SpaceConfig::test_fixture()
        };
        assert!(
            bad_proj_speed
                .validate()
                .unwrap_err()
                .contains("ballistic_speed")
        );

        let val = toml::Value::try_from(&carriers_cfg).expect("serialize SpaceConfig to toml");
        let roundtripped: SpaceConfig = val.try_into().expect("deserialize SpaceConfig from toml");
        assert_eq!(roundtripped, no_map);
    }

    #[test]
    fn strict_deserialization_and_moved_keys_warn() {
        assert!(
            toml::from_str::<SpaceConfig>("").is_err(),
            "empty TOML must not deserialize with runtime defaults"
        );

        let settings = config::settings::parse(SETTINGS_TOML).expect("parse settings.toml");
        for (key, value) in [
            ("obstacles", toml::Value::Array(Vec::new())),
            ("arena_radius", toml::Value::Float(3000.0)),
            ("carriers_spawns", toml::Value::Boolean(true)),
        ] {
            let mut table = config::settings::defaults_table(&settings);
            table.insert(key.to_owned(), value);
            let checked = config::settings::check(&settings, &table)
                .expect("unknown moved keys warn instead of failing");
            assert!(
                checked.unknown.contains(&format!("game.{key}")),
                "expected 'game.{key}' in unknown warnings, got: {:?}",
                checked.unknown
            );
        }
    }

    #[test]
    fn ammo_payload_roundtrip_and_validation() {
        for (m, t) in [(0, 0), (8, 6), (255, 255)] {
            let encoded = encode_ammo_payload(m, t);
            assert_eq!(encoded, vec![TAG_AMMO_V1, m, t]);
            assert_eq!(decode_ammo_payload(&encoded), Some((m, t)));
        }
        assert_eq!(decode_ammo_payload(&[]), None);
        assert_eq!(decode_ammo_payload(&[TAG_AMMO_V1, 8]), None);
        assert_eq!(decode_ammo_payload(&[TAG_AMMO_V1, 8, 6, 0]), None);
        assert_eq!(
            decode_ammo_payload(&[TAG_AMMO_V1.wrapping_add(1), 8, 6]),
            None
        );
        assert_eq!(decode_ammo_payload(&[0, 8, 6]), None);
    }

    #[test]
    fn drain_client_payloads_diffs_ammo_fire_resupply_and_reconnect() {
        let mut sim = carriers_sim();
        let alice = PlayerId(1);
        let bob = PlayerId(2);

        // No ship yet -> no payload.
        assert!(sim.drain_client_payloads(alice).is_empty());

        join_named(&mut sim, alice, "Alice");
        join_named(&mut sim, bob, "Bob");
        let max_m = sim.state.cfg.assault.missile_ammo;
        let max_t = sim.state.cfg.assault.torpedo.max_ammo;

        // First drain emits current ammo; unchanged subsequent drain emits nothing.
        let initial = sim.drain_client_payloads(alice);
        assert_eq!(initial.len(), 1);
        assert_eq!(decode_ammo_payload(&initial[0]), Some((max_m, max_t)));
        assert!(sim.drain_client_payloads(alice).is_empty());

        // Place Alice & Bob in open space and fire one missile -> decremented ammo emitted.
        let base = open_space();
        place(&mut sim, alice, base);
        place(&mut sim, bob, base + Vec3::new(0.0, 0.0, -250.0));
        let (ax, ay) = encode_aim_oct([0.0, 0.0, -1.0]);
        let fire = SpaceInput {
            buttons: BTN_FIRE_MISSILE,
            aim_oct_x: ax,
            aim_oct_y: ay,
            missile_target: bob.0,
            ..SpaceInput::default()
        };
        sim.tick(BTreeMap::from([(alice, fire)]));

        let after_fire = sim.drain_client_payloads(alice);
        assert_eq!(after_fire.len(), 1);
        assert_eq!(
            decode_ammo_payload(&after_fire[0]),
            Some((max_m - 1, max_t))
        );
        assert!(sim.drain_client_payloads(alice).is_empty());

        // Move Alice into her carrier resupply zone -> refill emitted.
        let map = SpaceMap::test_fixture();
        let team = sim.state.ships[&alice].team;
        let resupply_pos = Vec3::from(map.carrier_spawn(team, 0));
        place(&mut sim, alice, resupply_pos);
        sim.tick(BTreeMap::new());

        let after_resupply = sim.drain_client_payloads(alice);
        assert_eq!(after_resupply.len(), 1);
        assert_eq!(
            decode_ammo_payload(&after_resupply[0]),
            Some((max_m, max_t))
        );
        assert!(sim.drain_client_payloads(alice).is_empty());

        // Reconnect clears last-sent so ammo is re-emitted even when unchanged.
        SpaceRules::on_reconnect(&mut sim.state, alice);
        let after_reconnect = sim.drain_client_payloads(alice);
        assert_eq!(after_reconnect.len(), 1);
        assert_eq!(
            decode_ammo_payload(&after_reconnect[0]),
            Some((max_m, max_t))
        );
        assert!(sim.drain_client_payloads(alice).is_empty());
    }

    #[test]
    fn flak_aim_tolerance_validation() {
        let base = SpaceConfig::test_fixture();
        for bad in [
            0.0,
            -0.01,
            f32::NAN,
            f32::INFINITY,
            std::f32::consts::PI + 0.01,
        ] {
            let mut cfg = base.clone();
            cfg.assault.flak.aim_tolerance_rad = bad;
            let err = cfg.validate().unwrap_err();
            assert!(
                err.contains("assault.flak.aim_tolerance_rad"),
                "value {bad:?} gave unexpected error: {err}"
            );
        }
        for ok in [0.035, std::f32::consts::PI] {
            let mut cfg = base.clone();
            cfg.assault.flak.aim_tolerance_rad = ok;
            assert!(cfg.validate().is_ok(), "value {ok:?} should be valid");
        }
    }

    fn collect_scalar_leaf_paths(val: &toml::Value, prefix: &str, out: &mut BTreeSet<String>) {
        match val {
            toml::Value::Table(table) => {
                for (k, v) in table {
                    let next = if prefix.is_empty() {
                        k.clone()
                    } else {
                        format!("{prefix}.{k}")
                    };
                    collect_scalar_leaf_paths(v, &next, out);
                }
            }
            toml::Value::Integer(_)
            | toml::Value::Float(_)
            | toml::Value::Boolean(_)
            | toml::Value::String(_) => {
                out.insert(prefix.to_owned());
            }
            other => panic!("unexpected non-scalar config value at '{prefix}': {other:?}"),
        }
    }

    fn set_nested(table: &mut toml::Table, path: &str, value: toml::Value) {
        let mut parts = path.split('.');
        let mut cur = table;
        let mut seg = parts.next().expect("non-empty setting path");
        for next in parts {
            cur = cur
                .entry(seg.to_owned())
                .or_insert_with(|| toml::Value::Table(toml::Table::new()))
                .as_table_mut()
                .expect("intermediate path segment must be a table");
            seg = next;
        }
        cur.insert(seg.to_owned(), value);
    }

    #[test]
    fn settings_toml_covers_all_scalar_leaves_and_unreal_keys() {
        let settings = config::settings::parse(SETTINGS_TOML).expect("parse settings.toml");
        let setting_paths: BTreeSet<String> = settings.iter().map(|s| s.path.clone()).collect();

        let serialized =
            toml::Value::try_from(SpaceConfig::test_fixture()).expect("serialize test_fixture");
        let mut config_paths = BTreeSet::new();
        collect_scalar_leaf_paths(&serialized, "", &mut config_paths);

        assert_eq!(
            setting_paths, config_paths,
            "settings.toml paths must match SpaceConfig scalar leaves exactly"
        );

        let checked =
            config::settings::check(&settings, &config::settings::defaults_table(&settings))
                .expect("defaults_table must pass check()");
        assert!(
            checked.unknown.is_empty(),
            "defaults_table check() reported unknown keys: {:?}",
            checked.unknown
        );
        assert!(
            settings
                .iter()
                .any(|s| s.level == config::settings::Level::Basic),
            "settings.toml must classify at least one setting as basic"
        );

        // Verify all 30 keys read by SpaceArenaServerRules.cpp exist.
        const UNREAL_KEYS: &[&str] = &[
            "boost_multiplier",
            "laser_range",
            "max_hull",
            "max_shield",
            "max_speed",
            "missile_cooldown",
            "missile_lock_range",
            "missile_speed",
            "missile_ttl",
            "respawn_secs",
            "assault.match_secs",
            "assault.missile_ammo",
            "assault.resupply_range",
            "assault.round_reset_secs",
            "assault.flak.range",
            "assault.flak.slew_rad_s",
            "assault.torpedo.cooldown",
            "assault.torpedo.hit_radius",
            "assault.torpedo.hp",
            "assault.torpedo.lock_cos",
            "assault.torpedo.lock_range",
            "assault.torpedo.max_ammo",
            "assault.subsystems.shield_gen.hp",
            "assault.subsystems.shield_gen.hit_radius",
            "assault.subsystems.turret.hp",
            "assault.subsystems.turret.hit_radius",
            "assault.subsystems.engine.hp",
            "assault.subsystems.engine.hit_radius",
            "assault.subsystems.core.hp",
            "assault.subsystems.core.hit_radius",
        ];
        for key in UNREAL_KEYS {
            assert!(
                setting_paths.contains(*key),
                "Unreal key '{key}' missing from settings.toml"
            );
        }
    }

    #[test]
    fn settings_toml_numeric_bounds_validate() {
        let settings = config::settings::parse(SETTINGS_TOML).expect("parse settings.toml");
        let base_table = config::settings::defaults_table(&settings);
        let map = Arc::new(SpaceMap::test_fixture());

        for setting in &settings {
            let bounds = match (&setting.default, setting.min, setting.max) {
                (toml::Value::Integer(_), Some(lo), Some(hi)) => [
                    ("min", toml::Value::Integer(lo as i64)),
                    ("max", toml::Value::Integer(hi as i64)),
                ],
                (toml::Value::Float(_), Some(lo), Some(hi)) => [
                    ("min", toml::Value::Float(lo)),
                    ("max", toml::Value::Float(hi)),
                ],
                _ => continue,
            };

            for (edge, value) in bounds {
                let mut table = base_table.clone();
                set_nested(&mut table, &setting.path, value);
                let checked = config::settings::check(&settings, &table).unwrap_or_else(|e| {
                    panic!("setting '{}' at {edge} failed check(): {e}", setting.path)
                });
                assert!(checked.unknown.is_empty());
                let mut cfg: SpaceConfig = toml::Value::Table(checked.table)
                    .try_into()
                    .unwrap_or_else(|e| {
                        panic!(
                            "setting '{}' at {edge} failed deserialize: {e}",
                            setting.path
                        )
                    });
                cfg.map = Some(Arc::clone(&map));
                cfg.validate().unwrap_or_else(|e| {
                    panic!(
                        "setting '{}' at {edge} failed validate(): {e}",
                        setting.path
                    )
                });
            }
        }
    }

    #[test]
    fn carriers_npcs_stay_in_open_space_without_collision_spam() {
        for with_bot in [false, true] {
            let cfg = SpaceConfig {
                npc_patrols: 5,
                npc_pirates: 5,
                ..SpaceConfig::test_fixture()
            };
            let map = cfg.map.clone().expect("carriers map");
            let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 42, 30);
            if with_bot {
                join_named(&mut sim, ALICE, "Bot-Alpha");
            }
            let npc_ids: Vec<PlayerId> = (0..10u32).map(|i| PlayerId(0x8000_0000 + i)).collect();
            let mut prev_pos: BTreeMap<PlayerId, Vec3> = npc_ids
                .iter()
                .map(|&id| {
                    let e = sim.state.ship_of(id).unwrap().entity;
                    (id, sim.world.get(e).unwrap().position)
                })
                .collect();
            let mut total_moved: BTreeMap<PlayerId, f32> =
                npc_ids.iter().map(|&id| (id, 0.0)).collect();

            for tick in 0..4_000u32 {
                let events = sim.tick(BTreeMap::new());
                for ev in events {
                    match ev {
                        SpaceEvent::Collision { player, .. } if npc_ids.contains(&player) => {
                            panic!(
                                "with_bot={with_bot} tick={tick}: unexpected NPC collision {ev:?}"
                            );
                        }
                        SpaceEvent::Destroyed { victim, .. } if npc_ids.contains(&victim) => {
                            panic!(
                                "with_bot={with_bot} tick={tick}: unexpected NPC destruction {ev:?}"
                            );
                        }
                        _ => {}
                    }
                }
                for &id in &npc_ids {
                    let ship = sim.state.ship_of(id).unwrap();
                    assert_eq!(ship.out_of_bounds_timer, 0.0, "NPC {id:?} went OOB");
                    let pos = sim.world.get(ship.entity).unwrap().position;
                    assert!(
                        pos.length() < 2_200.0,
                        "with_bot={with_bot} tick={tick}: NPC {id:?} wandered too far: {pos:?}"
                    );
                    assert!(
                        !map.is_in_hangar_zone(pos.to_array()),
                        "with_bot={with_bot} tick={tick}: NPC {id:?} entered hangar zone: {pos:?}"
                    );
                    let prev = prev_pos.insert(id, pos).unwrap();
                    *total_moved.get_mut(&id).unwrap() += pos.distance(prev);
                }
            }
            for &id in &npc_ids {
                assert!(
                    total_moved[&id] > 1_000.0,
                    "with_bot={with_bot}: NPC {id:?} stalled, moved only {}",
                    total_moved[&id]
                );
            }
        }
    }

    #[test]
    fn npc_respawn_and_max_spawn_stay_outside_carrier_hangars() {
        let cfg = SpaceConfig {
            npc_patrols: 5,
            npc_pirates: 5,
            respawn_secs: 0.1,
            ..SpaceConfig::test_fixture()
        };
        let map = cfg.map.clone().expect("carriers map");
        for i in 0..MAX_NPCS {
            let pos = npc_spawn_pos(i, &map, cfg.ship_radius);
            assert!(
                !map.is_in_hangar_zone(pos.to_array()),
                "NPC spawn {i} landed in hangar zone: {pos:?}"
            );
            assert!(
                map.resolve_carrier_contact(pos, pos, cfg.ship_radius)
                    .is_none(),
                "NPC spawn {i} overlapped carrier hull: {pos:?}"
            );
        }

        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 7, 30);
        let pirate = PlayerId(0x8000_0005);
        let ship = sim.state.ships.get_mut(&pirate).unwrap();
        ship.alive = false;
        ship.respawn_timer = 0.0;
        let events = sim.tick(BTreeMap::new());
        assert!(
            events
                .iter()
                .any(|ev| matches!(ev, SpaceEvent::Respawned { player, .. } if *player == pirate))
        );
        let pos = sim
            .world
            .get(sim.state.ship_of(pirate).unwrap().entity)
            .unwrap()
            .position;
        assert!(
            !map.is_in_hangar_zone(pos.to_array()),
            "NPC respawned inside hangar zone: {pos:?}"
        );
        assert!(
            map.resolve_carrier_contact(pos, pos, DEFAULT_SHIP_RADIUS)
                .is_none(),
            "NPC respawned inside carrier hull: {pos:?}"
        );
    }
}
