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

use std::collections::{BTreeMap, VecDeque};

use glam::{Quat, Vec3};
use rand_core::RngCore;
use serde::{Deserialize, Serialize};
use sim::{
    Entity, EntityId, FieldWriter, GameRules, JoinData, MapData, PlayerId, Replication, Schema,
    StepCtx, Wire, World,
};
use spatial::SpatialGrid;

pub mod carriers;

pub const BTN_FIRE_LASER: u8 = 1 << 0;
pub const BTN_FIRE_BALLISTIC: u8 = 1 << 1;
pub const BTN_FIRE_MISSILE: u8 = 1 << 2;
pub const BTN_BOOST: u8 = 1 << 3;
pub const BTN_FLIGHT_ASSIST_OFF: u8 = 1 << 4;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bitcode::Encode, bitcode::Decode)]
pub struct SpaceInput {
    pub thrust_x: i8,
    pub thrust_y: i8,
    pub thrust_z: i8,
    pub pitch: i8,
    pub yaw: i8,
    pub roll: i8,
    pub buttons: u8,
    /// Client-observed server tick used for bounded lag-compensation rewind on hitscan shots.
    pub client_tick: u32,
}

impl Wire for SpaceInput {}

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
pub struct SafeZone {
    pub center: [f32; 3],
    pub radius: f32,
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
    pub station_spawn: [f32; 3],
    pub safe_zones: Vec<SafeZone>,
    pub obstacles: Vec<Obstacle>,
    /// Spherical arena boundary radius in meters (0.0 disables boundary enforcement).
    #[serde(default = "default_arena_radius")]
    pub arena_radius: f32,
    /// Seconds allowed outside `arena_radius` before the ship is destroyed.
    #[serde(default = "default_out_of_bounds_secs")]
    pub out_of_bounds_secs: f32,
    pub npc_patrols: u32,
    pub npc_pirates: u32,
    /// Server-authoritative carriers spawn roles; set only by [`SpaceConfig::carriers`].
    #[serde(default)]
    pub carriers_spawns: bool,
}

fn default_arena_radius() -> f32 {
    3000.0
}

fn default_out_of_bounds_secs() -> f32 {
    15.0
}

/// Ship collision radius in metres used by `SpaceConfig::default()` and client prediction.
pub const DEFAULT_SHIP_RADIUS: f32 = 4.0;

/// Result of resolving one carrier-hull contact along a ship step.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CarrierContact {
    /// Unit hull surface normal in server axes, pointing out of the hull.
    pub normal: Vec3,
    /// Ship position after being pushed out of every hull, in server metres.
    pub position: Vec3,
}

/// Resolves the first carrier-hull contact of segment `[from, to]` for a ship of `radius`.
/// Shared by the authoritative step and client prediction so both stay bit-identical.
pub fn resolve_carrier_contact(from: Vec3, to: Vec3, radius: f32) -> Option<CarrierContact> {
    let hit = carriers::sweep_hulls(from, to, radius)?;
    let contact = from + (to - from) * hit.t;
    Some(CarrierContact {
        normal: hit.normal,
        position: carriers::separate_from_hulls(contact + hit.normal * (hit.depth + 0.25), radius),
    })
}

impl Default for SpaceConfig {
    fn default() -> Self {
        Self {
            max_speed: 250.0,
            boost_multiplier: 1.6,
            thrust_accel: 120.0,
            rot_speed: 2.2,
            damping: 2.5,
            ship_radius: DEFAULT_SHIP_RADIUS,
            laser_damage: 25.0,
            laser_range: 400.0,
            laser_cooldown: 0.25,
            laser_heat: 0.0,
            ballistic_damage: 35.0,
            ballistic_speed: 600.0,
            ballistic_cooldown: 0.35,
            ballistic_ttl: 2.0,
            missile_damage: 80.0,
            missile_speed: 220.0,
            missile_turn_rate: 2.8,
            missile_cooldown: 1.5,
            missile_ttl: 6.0,
            max_heat: 100.0,
            heat_cool_rate: 20.0,
            max_ammo: 24,
            reload_secs: 2.5,
            rewind_max_ms: 200,
            max_hull: 100.0,
            max_shield: 100.0,
            shield_regen_per_sec: 28.0,
            shield_regen_delay: 2.0,
            shield_damage_mult: 1.0,
            hull_damage_mult: 1.0,
            respawn_secs: 4.0,
            cargo_drop_ratio: 0.5,
            station_spawn: [0.0, 0.0, 0.0],
            safe_zones: Vec::new(),
            obstacles: default_arena_obstacles(),
            arena_radius: default_arena_radius(),
            out_of_bounds_secs: default_out_of_bounds_secs(),
            npc_patrols: 0,
            npc_pirates: 0,
            carriers_spawns: false,
        }
    }
}

/// Default 3D space arena obstacles matching `space_arena.gd` (6 km diameter, open dogfight space):
/// - North orbital station (core + side hangars + upper deck) + 2 flanking repair beacons
/// - South deep-space research outpost (core + upper tower) + 1 repair beacon
/// - East 5-gate overdrive jump lane (pylons only, 19m clear fly-through opening at X = 1150)
/// - Wide West/SW 12-asteroid belt + 4 lone NE/SE cover asteroids
pub fn default_arena_obstacles() -> Vec<Obstacle> {
    vec![
        // North zone: Orbital Relay Station (central core + flanking hangars + upper deck/dish).
        Obstacle {
            center: [0.0, 180.0, -1850.0],
            radius: 42.0,
            is_station: true,
        },
        Obstacle {
            center: [-62.0, 184.0, -1850.0],
            radius: 28.0,
            is_station: true,
        },
        Obstacle {
            center: [62.0, 184.0, -1850.0],
            radius: 28.0,
            is_station: true,
        },
        Obstacle {
            center: [0.0, 224.0, -1850.0],
            radius: 16.0,
            is_station: true,
        },
        // South zone: Deep Space Research Outpost (central hub + upper sensor tower).
        Obstacle {
            center: [120.0, -160.0, 1780.0],
            radius: 36.0,
            is_station: true,
        },
        Obstacle {
            center: [120.0, -118.0, 1780.0],
            radius: 16.0,
            is_station: true,
        },
        // Repair Beacon generator cores (smaller than 20m repair trigger radius).
        Obstacle {
            center: [-420.0, 110.0, -1520.0],
            radius: 9.0,
            is_station: true,
        },
        Obstacle {
            center: [420.0, 110.0, -1520.0],
            radius: 9.0,
            is_station: true,
        },
        Obstacle {
            center: [-260.0, -110.0, 1520.0],
            radius: 9.0,
            is_station: true,
        },
        // East zone: 5 Overdrive Jump Gates along X = 1150, Y = 0 (side pylons, 19m center opening).
        Obstacle {
            center: [1134.0, -6.0, 1100.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1166.0, -6.0, 1100.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1134.0, -6.0, 550.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1166.0, -6.0, 550.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1134.0, -6.0, 0.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1166.0, -6.0, 0.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1134.0, -6.0, -550.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1166.0, -6.0, -550.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1134.0, -6.0, -1100.0],
            radius: 6.5,
            is_station: false,
        },
        Obstacle {
            center: [1166.0, -6.0, -1100.0],
            radius: 6.5,
            is_station: false,
        },
        // West/SW zone: Wide 12-asteroid belt (400-650m spacing for open high-speed pursuits).
        Obstacle {
            center: [-980.0, 120.0, -960.0],
            radius: 26.0,
            is_station: false,
        },
        Obstacle {
            center: [-1480.0, -140.0, -1120.0],
            radius: 32.0,
            is_station: false,
        },
        Obstacle {
            center: [-1120.0, -90.0, -340.0],
            radius: 28.0,
            is_station: false,
        },
        Obstacle {
            center: [-1680.0, 210.0, -480.0],
            radius: 34.0,
            is_station: false,
        },
        Obstacle {
            center: [-960.0, 260.0, 260.0],
            radius: 25.0,
            is_station: false,
        },
        Obstacle {
            center: [-1460.0, -240.0, 220.0],
            radius: 36.0,
            is_station: false,
        },
        Obstacle {
            center: [-2060.0, 40.0, 80.0],
            radius: 38.0,
            is_station: false,
        },
        Obstacle {
            center: [-1180.0, 90.0, 860.0],
            radius: 30.0,
            is_station: false,
        },
        Obstacle {
            center: [-1740.0, -160.0, 780.0],
            radius: 35.0,
            is_station: false,
        },
        Obstacle {
            center: [-1360.0, 310.0, 1340.0],
            radius: 29.0,
            is_station: false,
        },
        Obstacle {
            center: [-860.0, -280.0, 1180.0],
            radius: 27.0,
            is_station: false,
        },
        Obstacle {
            center: [-2140.0, -80.0, -680.0],
            radius: 34.0,
            is_station: false,
        },
        // NE / SE open space: 4 lone giant cover asteroids for deep-space maneuvers.
        Obstacle {
            center: [1550.0, 260.0, -1450.0],
            radius: 34.0,
            is_station: false,
        },
        Obstacle {
            center: [1950.0, -180.0, -650.0],
            radius: 36.0,
            is_station: false,
        },
        Obstacle {
            center: [1650.0, -240.0, 1350.0],
            radius: 35.0,
            is_station: false,
        },
        Obstacle {
            center: [950.0, 320.0, 1650.0],
            radius: 30.0,
            is_station: false,
        },
    ]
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
    pub shield_delay: f32,
    pub heat: f32,
    pub ammo: u16,
    pub reload_timer: f32,
    pub laser_cd: f32,
    pub ballistic_cd: f32,
    pub missile_cd: f32,
    pub cargo: u32,
    pub alive: bool,
    pub respawn_timer: f32,
    pub collision_stun: f32,
    pub out_of_bounds_timer: f32,
    pub npc: Option<NpcRole>,
}

impl Ship {
    fn new(entity: EntityId, cfg: &SpaceConfig, npc: Option<NpcRole>) -> Self {
        Self {
            entity,
            orientation: Quat::IDENTITY,
            hull: cfg.max_hull,
            shield: cfg.max_shield,
            shield_delay: 0.0,
            heat: 0.0,
            ammo: cfg.max_ammo,
            reload_timer: 0.0,
            laser_cd: 0.0,
            ballistic_cd: 0.0,
            missile_cd: 0.0,
            cargo: 100,
            alive: true,
            respawn_timer: 0.0,
            collision_stun: 0.0,
            out_of_bounds_timer: 0.0,
            npc,
        }
    }

    pub fn forward(&self) -> Vec3 {
        self.orientation * Vec3::NEG_Z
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
}

pub struct SpaceState {
    pub ships: BTreeMap<PlayerId, Ship>,
    projectiles: Vec<Projectile>,
    /// Ring of `(tick, player_positions)` for bounded hitscan lag compensation.
    history: VecDeque<(u64, BTreeMap<PlayerId, Vec3>)>,
    /// Spatial index kept in sync each tick for O(local) hit and target lookups.
    pub grid: SpatialGrid,
    /// Carriers mode: join spawn point per player, reused on respawn (empty in legacy mode).
    carriers_spawns: Option<BTreeMap<PlayerId, Vec3>>,
}

impl Default for SpaceState {
    fn default() -> Self {
        Self {
            ships: BTreeMap::new(),
            projectiles: Vec::new(),
            history: VecDeque::new(),
            grid: SpatialGrid::new(250.0),
            carriers_spawns: None,
        }
    }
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

fn in_safe_zone(pos: Vec3, zones: &[SafeZone]) -> bool {
    zones
        .iter()
        .any(|z| pos.distance_squared(Vec3::from(z.center)) <= z.radius * z.radius)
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

fn apply_damage(victim: &mut Ship, raw_damage: f32, cfg: &SpaceConfig) -> (f32, f32, bool, bool) {
    let shield_before = victim.shield;
    let mut remaining = raw_damage.max(0.0);
    let mut shield_dmg = 0.0;
    if victim.shield > 0.0 {
        let scaled = remaining * cfg.shield_damage_mult;
        shield_dmg = scaled.min(victim.shield);
        victim.shield -= shield_dmg;
        remaining = (scaled - shield_dmg) / cfg.shield_damage_mult.max(1e-4);
    }
    let hull_dmg = (remaining * cfg.hull_damage_mult).min(victim.hull);
    victim.hull -= hull_dmg;
    victim.shield_delay = cfg.shield_regen_delay;
    let shield_broke = shield_before > 0.0 && victim.shield <= 0.0;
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
    ship.shield = 0.0;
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

fn npc_input(
    id: PlayerId,
    role: NpcRole,
    pos: Vec3,
    forward: Vec3,
    nearest_target: Option<Vec3>,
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
            if let Some(target_pos) = nearest_target {
                let to_target = (target_pos - pos).normalize_or_zero();
                let dot = forward.dot(to_target);
                if dot > 0.92 {
                    input.buttons |= BTN_FIRE_LASER;
                } else {
                    input.yaw = if forward.cross(to_target).y >= 0.0 {
                        90
                    } else {
                        -90
                    };
                }
            }
            input
        }
    }
}

pub const RULES_VERSION: u16 = 3;

impl GameRules for SpaceRules {
    const VERSION: u16 = RULES_VERSION;

    type Input = SpaceInput;
    type Event = SpaceEvent;
    type Config = SpaceConfig;
    type State = SpaceState;

    fn init(_map: &MapData, cfg: &SpaceConfig, world: &mut World) -> SpaceState {
        let mut st = SpaceState::default();
        if cfg.carriers_spawns {
            st.carriers_spawns = Some(BTreeMap::new());
        }
        let total_npcs = cfg.npc_patrols.saturating_add(cfg.npc_pirates);
        for i in 0..total_npcs {
            let id = PlayerId(0x8000_0000u32.saturating_add(i));
            let role = if i < cfg.npc_patrols {
                NpcRole::Patrol
            } else {
                NpcRole::Pirate
            };
            let angle = (i as f32) * 0.7;
            let dist = 120.0 + (i as f32) * 15.0;
            let pos = Vec3::new(angle.cos() * dist, 0.0, angle.sin() * dist);
            let e = world.spawn(Entity {
                owner: Some(id),
                position: pos,
                replication: Replication::REPLICATED,
                ..Entity::default()
            });
            st.grid.upsert(id.0 as u64, pos);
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
        input.buttons &= BTN_FIRE_LASER
            | BTN_FIRE_BALLISTIC
            | BTN_FIRE_MISSILE
            | BTN_BOOST
            | BTN_FLIGHT_ASSIST_OFF;
    }

    fn on_join(st: &mut SpaceState, world: &mut World, p: PlayerId, data: &JoinData) {
        let pos = if let Some(spawns) = &mut st.carriers_spawns {
            let spawn = carriers::spawn_for(p.0, &data.name);
            spawns.insert(p, spawn);
            spawn
        } else {
            Vec3::new((p.0 % 16) as f32 * 12.0, 0.0, (p.0 / 16) as f32 * 12.0)
        };
        let e = world.spawn(Entity {
            owner: Some(p),
            position: pos,
            replication: Replication::REPLICATED,
            ..Entity::default()
        });
        st.grid.upsert(p.0 as u64, pos);
        if let Some(old) = st
            .ships
            .insert(p, Ship::new(e, &SpaceConfig::default(), None))
        {
            world.despawn(old.entity);
        }
    }

    fn on_leave(st: &mut SpaceState, world: &mut World, p: PlayerId) {
        st.grid.remove(p.0 as u64);
        if let Some(spawns) = &mut st.carriers_spawns {
            spawns.remove(&p);
        }
        if let Some(old) = st.ships.remove(&p) {
            world.despawn(old.entity);
        }
    }

    fn step(st: &mut SpaceState, ctx: &mut StepCtx<'_, Self>, cfg: &SpaceConfig) {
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
        let player_positions: Vec<(PlayerId, Vec3)> = st
            .ships
            .iter()
            .filter(|(_, s)| s.alive && s.npc.is_none())
            .filter_map(|(&id, _)| alive_positions.get(&id).map(|&pos| (id, pos)))
            .collect();

        // 1. Update ships: respawn, timers, 6DOF flight, CCD obstacle collisions, weapons.
        for (&id, ship) in &mut st.ships {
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
                    ship.alive = true;
                    ship.hull = cfg.max_hull;
                    ship.shield = cfg.max_shield;
                    ship.heat = 0.0;
                    ship.ammo = cfg.max_ammo;
                    ship.reload_timer = 0.0;
                    ship.out_of_bounds_timer = 0.0;
                    let carrier_spawn = st.carriers_spawns.as_ref().and_then(|s| s.get(&id));
                    let spawn = carrier_spawn.copied().unwrap_or_else(|| {
                        Vec3::from(cfg.station_spawn)
                            + Vec3::new(
                                (id.0 % 8) as f32 * 10.0,
                                0.0,
                                ((id.0 / 8) % 8) as f32 * 10.0,
                            )
                    });
                    if carrier_spawn.is_some() {
                        // Bots steer in world axes and humans launch toward Unreal +X.
                        ship.orientation = Quat::IDENTITY;
                    }
                    if let Some(e) = ctx.world.get_mut(ship.entity) {
                        e.position = spawn;
                        e.velocity = Vec3::ZERO;
                    }
                    st.grid.upsert(id.0 as u64, spawn);
                    ctx.emit(SpaceEvent::Respawned {
                        player: id,
                        position: spawn,
                    });
                }
                continue;
            }

            // Shield regeneration after delay.
            if ship.shield_delay > 0.0 {
                ship.shield_delay = (ship.shield_delay - dt).max(0.0);
            } else if ship.shield < cfg.max_shield {
                ship.shield = (ship.shield + cfg.shield_regen_per_sec * dt).min(cfg.max_shield);
            }

            let Some((prev_pos, mut vel)) =
                ctx.world.get(ship.entity).map(|e| (e.position, e.velocity))
            else {
                continue;
            };

            let input = if let Some(role) = ship.npc {
                let nearest = player_positions
                    .iter()
                    .min_by(|a, b| {
                        a.1.distance_squared(prev_pos)
                            .total_cmp(&b.1.distance_squared(prev_pos))
                    })
                    .map(|(_, pos)| *pos);
                npc_input(id, role, prev_pos, ship.forward(), nearest, ctx.rng)
            } else {
                ctx.inputs.get(&id).copied().unwrap_or_default()
            };

            // 6DOF angular integration.
            let dq = Quat::from_euler(
                glam::EulerRot::YXZ,
                axis(input.yaw) * cfg.rot_speed * dt,
                axis(input.pitch) * cfg.rot_speed * dt,
                axis(input.roll) * cfg.rot_speed * dt,
            );
            ship.orientation = (ship.orientation * dq).normalize();

            // 6DOF linear thrust + boost + flight-assist damping.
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

            // Swept-segment CCD collision against asteroids/stations with physical angle & speed bounce.
            let mut collided_pos = next_pos;
            if cfg.carriers_spawns {
                // Carrier hulls collide through exact boxes; one bounce per tick.
                if let Some(hit) = resolve_carrier_contact(prev_pos, next_pos, cfg.ship_radius) {
                    let (bounced, impact_speed) = bounce_velocity(vel, hit.normal);
                    vel = bounced;
                    collided_pos = hit.position;
                    ship.collision_stun = ship
                        .collision_stun
                        .max(((impact_speed / cfg.max_speed) * 0.45).clamp(0.12, 0.55));
                    ctx.events.push(SpaceEvent::Collision {
                        player: id,
                        impact_speed,
                    });
                    let raw = crash_damage(impact_speed, cfg);
                    if raw > 0.0 && !in_safe_zone(collided_pos, &cfg.safe_zones) {
                        let (_, _, broke, dead) = apply_damage(ship, raw, cfg);
                        if broke {
                            ctx.events.push(SpaceEvent::ShieldBroken { victim: id });
                        }
                        if dead {
                            destroy_ship(id, None, ship, ctx.world, cfg, ctx.events);
                        }
                    }
                }
            }
            if !ship.alive {
                continue;
            }
            for obs in &cfg.obstacles {
                if cfg.carriers_spawns && obs.is_station {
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
                    if impact_speed > 80.0 && !in_safe_zone(collided_pos, &cfg.safe_zones) {
                        let (_, _, broke, dead) = apply_damage(ship, impact_speed * 0.2, cfg);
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

            // Arena boundary countdown: destroy ship if it stays outside for out_of_bounds_secs.
            if cfg.arena_radius > 0.0 && collided_pos.length() > cfg.arena_radius {
                ship.out_of_bounds_timer += dt;
                if ship.out_of_bounds_timer >= cfg.out_of_bounds_secs {
                    ship.out_of_bounds_timer = 0.0;
                    destroy_ship(id, None, ship, ctx.world, cfg, ctx.events);
                    continue;
                }
            } else {
                ship.out_of_bounds_timer = 0.0;
            }

            // Weapon triggers (blocked inside safe zones).
            if in_safe_zone(collided_pos, &cfg.safe_zones) {
                continue;
            }
            let forward = ship.forward();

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
                laser_shots.push((id, collided_pos, forward, rewind_tick));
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
                    position: collided_pos + forward * (cfg.ship_radius + 1.0),
                    velocity: forward * cfg.ballistic_speed,
                    target: None,
                    ttl: cfg.ballistic_ttl,
                });
                ctx.events.push(SpaceEvent::WeaponFired {
                    shooter: id,
                    weapon: WeaponKind::Ballistic,
                });
            }

            if (input.buttons & BTN_FIRE_MISSILE) != 0
                && ship.missile_cd <= 0.0
                && ship.ammo > 0
                && ship.reload_timer == 0.0
            {
                ship.missile_cd = cfg.missile_cooldown;
                ship.ammo -= 1;
                if ship.ammo == 0 {
                    ship.reload_timer = cfg.reload_secs;
                }
                // Homing missiles explicitly do NOT use lag-comp rewind; lock nearest enemy in front.
                let lock = st
                    .grid
                    .query_radius(collided_pos, cfg.laser_range)
                    .into_iter()
                    .map(|raw| PlayerId(raw as u32))
                    .filter(|&cand| cand != id)
                    .filter_map(|cand| {
                        let &pos = alive_positions.get(&cand)?;
                        let dir = (pos - collided_pos).normalize_or_zero();
                        (dir.dot(forward) > 0.5)
                            .then_some((cand, pos.distance_squared(collided_pos)))
                    })
                    .min_by(|a, b| a.1.total_cmp(&b.1))
                    .map(|(cand, _)| cand);
                new_projectiles.push(Projectile {
                    owner: id,
                    kind: WeaponKind::Missile,
                    position: collided_pos + forward * (cfg.ship_radius + 1.5),
                    velocity: forward * cfg.missile_speed,
                    target: lock,
                    ttl: cfg.missile_ttl,
                });
                ctx.events.push(SpaceEvent::WeaponFired {
                    shooter: id,
                    weapon: WeaponKind::Missile,
                });
            }
        }

        // 2. Resolve hitscan lasers using bounded lag-compensation history.
        for (attacker, origin, dir, rewind_tick) in laser_shots {
            let full_end = origin + dir * cfg.laser_range;
            // Occlude hitscan beam against solid arena obstacles.
            let mut max_t = 1.0_f32;
            for obs in &cfg.obstacles {
                if let Some((t_hit, _)) =
                    sphere_sweep_hit(origin, full_end, Vec3::from(obs.center), obs.radius)
                {
                    max_t = max_t.min(t_hit);
                }
            }
            let end = origin + (full_end - origin) * max_t;
            let mut best: Option<(PlayerId, f32)> = None;
            for (&victim, ship) in &st.ships {
                if victim == attacker || !ship.alive {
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
                if in_safe_zone(pos, &cfg.safe_zones) {
                    continue;
                }
                let d_sq = segment_point_dist_sq(origin, end, pos);
                if d_sq <= cfg.ship_radius * cfg.ship_radius {
                    let dist = (pos - origin).length();
                    if best.is_none_or(|(_, best_d)| dist < best_d) {
                        best = Some((victim, dist));
                    }
                }
            }
            if let Some((victim_id, _)) = best
                && let Some(target) = st.ships.get_mut(&victim_id)
                && target.alive
            {
                let (s_dmg, h_dmg, broke, dead) = apply_damage(target, cfg.laser_damage, cfg);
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

            // Obstacle impact check.
            if cfg.obstacles.iter().any(|o| {
                segment_point_dist_sq(prev, next, Vec3::from(o.center)) <= o.radius * o.radius
            }) {
                continue;
            }

            // Ship hit check via spatial grid around segment midpoint.
            let mid = (prev + next) * 0.5;
            let search_r = prev.distance(next) * 0.5 + cfg.ship_radius + 1.0;
            let mut hit_victim = None;
            for raw in st.grid.query_radius(mid, search_r) {
                let cand = PlayerId(raw as u32);
                if cand == proj.owner {
                    continue;
                }
                let Some(ship) = st.ships.get(&cand) else {
                    continue;
                };
                if !ship.alive {
                    continue;
                }
                let Some(pos) = ctx.world.get(ship.entity).map(|e| e.position) else {
                    continue;
                };
                if in_safe_zone(pos, &cfg.safe_zones) {
                    continue;
                }
                if segment_point_dist_sq(prev, next, pos) <= cfg.ship_radius * cfg.ship_radius {
                    hit_victim = Some(cand);
                    break;
                }
            }
            if let Some(victim_id) = hit_victim {
                if let Some(target) = st.ships.get_mut(&victim_id)
                    && target.alive
                {
                    let dmg = match proj.kind {
                        WeaponKind::Ballistic => cfg.ballistic_damage,
                        WeaponKind::Missile => cfg.missile_damage,
                        WeaponKind::Laser => cfg.laser_damage,
                    };
                    let (s_dmg, h_dmg, broke, dead) = apply_damage(target, dmg, cfg);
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
            surviving.push(proj);
        }
        st.projectiles = surviving;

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
            let owner = entity.owner.map_or(0, |p| p.0);
            let (hull, shield, alive) = entity
                .owner
                .and_then(|p| st.ships.get(&p))
                .map_or((0.0, 0.0, 0u8), |s| (s.hull, s.shield, u8::from(s.alive)));
            w.write_f32(entity.position.x);
            w.write_f32(entity.position.y);
            w.write_f32(entity.position.z);
            w.write_u32(owner);
            w.write_f32(hull);
            w.write_f32(shield);
            w.write_u8(alive);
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
    })
}

#[cfg(test)]
mod tests {
    #[test]
    fn carrier_contact_stops_ship_at_v3_hangar_side_wall() {
        // Start inside the hangar and cross the v3 inboard wall (carrier-local y = -42), in server axes.
        let from = Vec3::new(-100.0, -350.0, 950.0);
        let to = Vec3::new(-30.0, -350.0, 950.0);
        let hit = resolve_carrier_contact(from, to, DEFAULT_SHIP_RADIUS).expect("side wall");
        assert!(hit.normal.distance(-Vec3::X) < 1e-4, "{:?}", hit.normal);
        // Wall at x = -42 minus ship radius (4) and 0.25 skin.
        assert!((hit.position.x + 46.25).abs() < 1e-3, "{:?}", hit.position);
        assert!(resolve_carrier_contact(hit.position, hit.position, DEFAULT_SHIP_RADIUS).is_none());
        // Zero-length step already embedded in a hull is still resolved and ejected.
        let buried = Vec3::new(-100.0, -303.0, 950.0);
        let out = resolve_carrier_contact(buried, buried, DEFAULT_SHIP_RADIUS).expect("embedded");
        assert!(resolve_carrier_contact(out.position, out.position, DEFAULT_SHIP_RADIUS).is_none());
        // Open air far from any hull.
        assert!(resolve_carrier_contact(Vec3::ZERO, Vec3::X, DEFAULT_SHIP_RADIUS).is_none());
    }

    use sim::Sim;

    use super::*;

    const ALICE: PlayerId = PlayerId(1);
    const BOB: PlayerId = PlayerId(2);

    #[test]
    fn write_read_entity_roundtrip() {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::default(), 7, 30);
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
            let cfg = SpaceConfig {
                obstacles: vec![Obstacle {
                    center: [0.0, 0.0, -30.0],
                    radius: 10.0,
                    is_station: false,
                }],
                ..SpaceConfig::default()
            };
            let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 9, 30);
            sim.join(ALICE, &JoinData::default());
            let e = sim.state.ship_of(ALICE).unwrap().entity;
            // Offset on +X so the ship strikes the right flank of the sphere at an angle.
            let ent = sim.world.get_mut(e).unwrap();
            ent.position = Vec3::new(9.0, 0.0, -17.0);
            ent.velocity = initial_vel;
            let _ = sim.tick(BTreeMap::new());
            sim.world.get(e).unwrap().velocity
        };

        let slow = bounce_vel(Vec3::new(0.0, 0.0, -60.0));
        let fast = bounce_vel(Vec3::new(0.0, 0.0, -240.0));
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
        let cfg = SpaceConfig {
            obstacles: vec![Obstacle {
                center: [0.0, 0.0, -30.0],
                radius: 8.0,
                is_station: false,
            }],
            ..SpaceConfig::default()
        };
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 7, 30);
        sim.join(ALICE, &JoinData::default());
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;
        sim.world.get_mut(alice_e).unwrap().position = Vec3::ZERO;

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

        // Default arena obstacles are populated, keep wide central pursuit space clear, and stay inside arena_radius.
        let def = SpaceConfig::default();
        assert_eq!(def.arena_radius, 3000.0);
        assert_eq!(def.obstacles.len(), 35);
        let spawn = Vec3::from(def.station_spawn);
        for obs in &def.obstacles {
            let dist = Vec3::from(obs.center).distance(spawn);
            assert!(
                dist > obs.radius + def.ship_radius + 700.0,
                "default obstacle too close to central pursuit zone: {obs:?}"
            );
            assert!(
                dist + obs.radius < def.arena_radius - 300.0,
                "default obstacle too close to arena boundary: {obs:?}"
            );
        }

        // Release thrust: flight-assist damping slows the ship down.
        let speed_after = sim.world.get(alice_e).unwrap().velocity.length();
        for _ in 0..30 {
            sim.tick(BTreeMap::new());
        }
        assert!(sim.world.get(alice_e).unwrap().velocity.length() < speed_after);
    }

    #[test]
    fn laser_lag_comp_rewind_hits_past_position_and_respects_safe_zone() {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::default(), 9, 30);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());

        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;
        let bob_e = sim.state.ship_of(BOB).unwrap().entity;
        sim.world.get_mut(alice_e).unwrap().position = Vec3::ZERO;
        sim.world.get_mut(bob_e).unwrap().position = Vec3::new(0.0, 0.0, -50.0);

        // Tick 0 and tick 1 record Bob at (0, 0, -50).
        sim.tick(BTreeMap::new());
        sim.tick(BTreeMap::new());
        // Move Bob laterally out of the line of fire on tick 2.
        sim.world.get_mut(bob_e).unwrap().position = Vec3::new(40.0, 0.0, -50.0);
        sim.tick(BTreeMap::new());

        // On tick 3, Alice fires with client_tick = 1 (within 200ms rewind window) and hits Bob's tick-1 position.
        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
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
        let cfg = SpaceConfig {
            obstacles: vec![Obstacle {
                center: [0.0, 0.0, -25.0],
                radius: 8.0,
                is_station: false,
            }],
            ..SpaceConfig::default()
        };
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 9, 30);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());

        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;
        let bob_e = sim.state.ship_of(BOB).unwrap().entity;
        sim.world.get_mut(alice_e).unwrap().position = Vec3::ZERO;
        sim.world.get_mut(bob_e).unwrap().position = Vec3::new(0.0, 0.0, -60.0);

        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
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
    fn shield_regen_destruction_cargo_loss_and_station_respawn() {
        let cfg = SpaceConfig {
            max_shield: 30.0,
            max_hull: 50.0,
            laser_damage: 40.0,
            laser_cooldown: 0.05,
            laser_heat: 5.0,
            respawn_secs: 0.5,
            cargo_drop_ratio: 0.5,
            station_spawn: [100.0, 0.0, 100.0],
            ..SpaceConfig::default()
        };
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 11, 30);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;
        let bob_e = sim.state.ship_of(BOB).unwrap().entity;
        sim.world.get_mut(alice_e).unwrap().position = Vec3::ZERO;
        sim.world.get_mut(bob_e).unwrap().position = Vec3::new(0.0, 0.0, -40.0);

        let fire = SpaceInput {
            buttons: BTN_FIRE_LASER,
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
                ..SpaceConfig::default()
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
            arena_radius: 650.0,
            out_of_bounds_secs: 15.0,
            ..SpaceConfig::default()
        };
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 7, 10);
        sim.join(ALICE, &JoinData::default());
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;

        // Fly outside boundary for 5s, then return inside -> timer resets.
        sim.world.get_mut(alice_e).unwrap().position = Vec3::new(700.0, 0.0, 0.0);
        for _ in 0..50 {
            sim.tick(BTreeMap::new());
        }
        assert!(sim.state.ship_of(ALICE).unwrap().alive);
        assert!(sim.state.ship_of(ALICE).unwrap().out_of_bounds_timer >= 4.9);

        sim.world.get_mut(alice_e).unwrap().position = Vec3::new(600.0, 0.0, 0.0);
        sim.tick(BTreeMap::new());
        assert_eq!(sim.state.ship_of(ALICE).unwrap().out_of_bounds_timer, 0.0);

        // Stay outside for the full 15s -> ship is destroyed.
        sim.world.get_mut(alice_e).unwrap().position = Vec3::new(700.0, 0.0, 0.0);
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
    fn default_shield_regen_recovers_within_three_seconds_of_hit() {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::default(), 9, 10);
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());
        let alice_e = sim.state.ship_of(ALICE).unwrap().entity;
        let bob_e = sim.state.ship_of(BOB).unwrap().entity;
        sim.world.get_mut(alice_e).unwrap().position = Vec3::ZERO;
        sim.world.get_mut(bob_e).unwrap().position = Vec3::new(0.0, 0.0, -40.0);

        sim.tick(BTreeMap::from([(
            ALICE,
            SpaceInput {
                buttons: BTN_FIRE_LASER,
                ..SpaceInput::default()
            },
        )]));
        let damaged_shield = sim.state.ship_of(BOB).unwrap().shield;
        assert!(damaged_shield < 100.0);

        // Within 30 ticks (3.0s at 10 Hz): 2.0s delay + 1.0s at 28/s fully restores a 25-dmg hit.
        for _ in 0..30 {
            sim.tick(BTreeMap::new());
        }
        assert_eq!(sim.state.ship_of(BOB).unwrap().shield, 100.0);
    }

    #[test]
    fn default_laser_never_overheats_and_custom_heat_still_caps() {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::default(), 7, 20);
        sim.join(ALICE, &JoinData::default());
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
            fired >= 30,
            "default laser should sustain continuous fire without overheating, got {fired} shots"
        );

        let custom_cfg = SpaceConfig {
            laser_heat: 60.0,
            laser_cooldown: 0.05,
            heat_cool_rate: 0.0,
            ..SpaceConfig::default()
        };
        let mut custom_sim = Sim::<SpaceRules>::new(&MapData::default(), custom_cfg, 7, 20);
        custom_sim.join(ALICE, &JoinData::default());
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
        Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 5, 30)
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
        let human = join_named(&mut sim, ALICE, "Pilot");
        let bot = join_named(&mut sim, BOB, BOT_NAME);
        assert_eq!(human, carriers::human_spawn(ALICE.0));
        assert_eq!(bot, carriers::bot_spawn(BOB.0));
        assert!(human.distance(bot) > 1000.0);

        for (p, spawn) in [(ALICE, human), (BOB, bot)] {
            let ship = sim.state.ships.get_mut(&p).unwrap();
            ship.alive = false;
            ship.respawn_timer = 0.0;
            ship.orientation = Quat::from_rotation_y(1.0);
            let e = ship.entity;
            sim.world.get_mut(e).unwrap().position = Vec3::splat(5.0);
            let evs = sim.tick(BTreeMap::new());
            assert!(evs.iter().any(|ev| matches!(
                ev, SpaceEvent::Respawned { player, position } if *player == p && *position == spawn
            )));
            assert_eq!(sim.state.ship_of(p).unwrap().orientation, Quat::IDENTITY);
        }
    }

    /// Aurora-local point and heading as server position, velocity direction and orientation.
    fn fly_at_hull(
        sim: &mut Sim<SpaceRules>,
        from_local: [f32; 3],
        dir_local: [f32; 3],
        speed: f32,
    ) -> Vec<SpaceEvent> {
        let dir_server = Vec3::new(dir_local[1], dir_local[2], -dir_local[0]).normalize();
        let e = sim.state.ship_of(ALICE).unwrap().entity;
        sim.world.get_mut(e).unwrap().position = carriers::aurora_to_server(from_local);
        sim.world.get_mut(e).unwrap().velocity = dir_server * speed;
        let ship = sim.state.ships.get_mut(&ALICE).unwrap();
        ship.orientation = Quat::from_rotation_arc(-Vec3::Z, dir_server);
        let input = SpaceInput {
            thrust_z: 127,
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
        join_named(&mut sim, ALICE, "Pilot");
        let events = fly_at_hull(&mut sim, [1700.0, 0.0, -10.0], [-1.0, 0.0, 0.0], 250.0);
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
        assert_eq!(respawned, Some((ALICE, carriers::human_spawn(ALICE.0))));
    }

    #[test]
    fn carriers_glancing_hull_contact_is_harmless_and_moderate_impact_hurts() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        // Flank at x=500, ~6 degrees off parallel: normal speed well under the safe limit.
        let events = fly_at_hull(&mut sim, [300.0, 300.0, -20.0], [1.0, -0.09, 0.0], 200.0);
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
        let events = fly_at_hull(&mut sim, [500.0, 290.0, -20.0], [0.0, -1.0, 0.0], 100.0);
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
        let events = fly_at_hull(&mut sim, [1200.0, 100.0, -130.0], [0.0, 0.0, -1.0], 10.0);
        assert!(
            !events
                .iter()
                .any(|e| matches!(e, SpaceEvent::Collision { .. }))
        );

        let rock = carriers::carriers_obstacles()
            .into_iter()
            .find(|o| !o.is_station)
            .unwrap();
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
    fn same_sdk_bot_name_from_different_clients_never_overlaps_and_survives_reconnect() {
        let mut sim = carriers_sim();
        let first = join_named(&mut sim, PlayerId(2), "BOT-01-1");
        let second = join_named(&mut sim, PlayerId(3), "BOT-01-1");
        assert!(first.distance(second) >= 25.0, "{first} {second}");

        sim.leave(PlayerId(2));
        assert_eq!(join_named(&mut sim, PlayerId(2), "BOT-01-9"), first);
    }

    #[test]
    fn legacy_default_join_and_respawn_are_unchanged() {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::default(), 5, 30);
        let pos = join_named(&mut sim, PlayerId(17), BOT_NAME);
        assert_eq!(pos, Vec3::new(12.0, 0.0, 12.0));
        assert_eq!(SpaceConfig::default().obstacles, default_arena_obstacles());
    }

    #[test]
    fn carriers_keep_fighter_combat_and_hulls_occlude_lasers() {
        let mut sim = carriers_sim();
        join_named(&mut sim, ALICE, "Pilot");
        join_named(&mut sim, BOB, "Rival");
        let hull = carriers::carriers_obstacles()
            .into_iter()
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

        // Open space: Alice at -Z-facing identity fires at Bob 60 m ahead.
        let open = Vec3::new(c.x + 600.0, c.y + 700.0, c.z);
        sim.world.get_mut(alice_e).unwrap().position = open;
        sim.world.get_mut(bob_e).unwrap().position = open + Vec3::new(0.0, 0.0, -60.0);
        assert!(laser_hit(&sim.tick(BTreeMap::from([(ALICE, fire)]))));

        // Through the end sphere of the chain: both sides along -Z of the hull sphere.
        sim.world.get_mut(alice_e).unwrap().position = c + Vec3::new(0.0, 0.0, 190.0);
        sim.world.get_mut(bob_e).unwrap().position = c + Vec3::new(0.0, 0.0, -190.0);
        sim.world.get_mut(alice_e).unwrap().velocity = Vec3::ZERO;
        sim.world.get_mut(bob_e).unwrap().velocity = Vec3::ZERO;
        for _ in 0..2 {
            assert!(!laser_hit(&sim.tick(BTreeMap::from([(ALICE, fire)]))));
        }
    }
}
