//! Carrier Assault: staged carrier subsystems, shootable torpedoes, AA flak and the match loop.
//!
//! Subsystems and torpedoes are ordinary `SpaceState::ships` entries with a non-ship `kind`
//! (`hull` carries their hit points, `shield` stays `0`), so replication needs no new wire field.

use std::collections::BTreeMap;

use glam::{Quat, Vec3};
use serde::{Deserialize, Serialize};
use sim::{Entity, EntityId, PlayerId, Replication, World};

use crate::{
    KIND_BOMBER, KIND_CARRIER_CORE, KIND_CARRIER_ENGINE, KIND_CARRIER_TURRET, KIND_FIGHTER,
    KIND_SHIELD_GEN, KIND_TORPEDO, Ship, SpaceConfig, SpaceEvent, SpaceMap, SpaceState,
    TEAM_AURORA, TEAM_BASTION, WeaponKind, apply_damage, carriers, destroy_ship, respawn_ship,
    segment_point_dist_sq, sphere_sweep_hit,
};

const SUBSYSTEM_ID_BASE: u32 = 0x8100_0000;
const TORPEDO_ID_BASE: u32 = 0x9000_0000;
const TORPEDO_ID_MASK: u32 = 0x0FFF_FFFF;

pub const MATCH_SECS: f32 = 540.0;
pub const TORPEDO_MAX_AMMO: u8 = 6;
pub const MISSILE_MAX_AMMO: u8 = 8;
pub const TORPEDO_COOLDOWN: f32 = 4.0;
/// Largest default `kind_hit_radius`; kept for external callers (bot AI / Unreal client).
pub const MAX_HIT_RADIUS: f32 = 45.0;

const TURRET_PIVOT_LIFT: f32 = 7.0;
const TURRET_BARREL_LEN: f32 = 20.0;
const PLASMA_HIT_PAD: f32 = 1.5;
/// Grazing tolerance (metres) so shots landing on an outer subsystem sphere are not eaten by the
/// adjacent hull plate beneath/behind its mount.
const SUBSYSTEM_HULL_GRAZE_M: f32 = 4.0;
/// Hitscan laser hit sphere radius (metres) for fighters and bombers in Carrier Assault.
const CARRIERS_LASER_SHIP_RADIUS: f32 = 6.0;

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AssaultConfig {
    pub match_secs: f32,
    pub round_reset_secs: f32,
    pub resupply_range: f32,
    pub missile_ammo: u8,
    pub torpedo: TorpedoConfig,
    pub flak: FlakConfig,
    pub subsystems: SubsystemStats,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TorpedoConfig {
    pub max_ammo: u8,
    pub cooldown: f32,
    pub speed: f32,
    pub turn_rate: f32,
    pub hp: f32,
    pub hit_radius: f32,
    pub damage: f32,
    pub ttl: f32,
    pub lock_cos: f32,
    pub lock_range: f32,
    pub body_radius: f32,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FlakConfig {
    pub range: f32,
    pub plasma_speed: f32,
    pub plasma_damage: f32,
    pub cooldown: f32,
    pub slew_rad_s: f32,
    pub aim_tolerance_rad: f32,
    pub max_per_target: u32,
    pub lead_factor_min: f32,
    pub lead_factor_max: f32,
}

impl FlakConfig {
    pub fn plasma_ttl(&self) -> f32 {
        self.range / self.plasma_speed + 0.3
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct KindStats {
    pub hp: f32,
    pub hit_radius: f32,
    pub laser_armor: f32,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct SubsystemStats {
    pub shield_gen: KindStats,
    pub turret: KindStats,
    pub engine: KindStats,
    pub core: KindStats,
}

impl AssaultConfig {
    /// Largest hit sphere radius across subsystems, torpedoes and `ship_radius` (spatial broadphase bound).
    pub fn max_hit_radius(&self, ship_radius: f32) -> f32 {
        [
            ship_radius,
            self.torpedo.hit_radius,
            self.subsystems.shield_gen.hit_radius,
            self.subsystems.turret.hit_radius,
            self.subsystems.engine.hit_radius,
            self.subsystems.core.hit_radius,
        ]
        .into_iter()
        .fold(0.0_f32, f32::max)
    }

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
        let range = |name: &str, v: f32, lo: f32, hi: f32| {
            if v.is_finite() && (lo..=hi).contains(&v) {
                Ok(())
            } else {
                Err(format!("{name} must be in [{lo}, {hi}]"))
            }
        };
        let hit_radius = |name: &str, v: f32| {
            if v.is_finite() && v > 0.0 && v <= 250.0 {
                Ok(())
            } else {
                Err(format!("{name} must be in (0, 250]"))
            }
        };
        let kind_stats = |prefix: &str, s: &KindStats| {
            pos(&format!("{prefix}.hp"), s.hp)?;
            hit_radius(&format!("{prefix}.hit_radius"), s.hit_radius)?;
            range(&format!("{prefix}.laser_armor"), s.laser_armor, 0.0, 10.0)
        };

        pos("assault.match_secs", self.match_secs)?;
        non_neg("assault.round_reset_secs", self.round_reset_secs)?;
        non_neg("assault.resupply_range", self.resupply_range)?;

        let t = &self.torpedo;
        pos("assault.torpedo.cooldown", t.cooldown)?;
        pos("assault.torpedo.speed", t.speed)?;
        pos("assault.torpedo.turn_rate", t.turn_rate)?;
        pos("assault.torpedo.hp", t.hp)?;
        hit_radius("assault.torpedo.hit_radius", t.hit_radius)?;
        non_neg("assault.torpedo.damage", t.damage)?;
        pos("assault.torpedo.ttl", t.ttl)?;
        range("assault.torpedo.lock_cos", t.lock_cos, -1.0, 1.0)?;
        pos("assault.torpedo.lock_range", t.lock_range)?;
        hit_radius("assault.torpedo.body_radius", t.body_radius)?;

        let f = &self.flak;
        pos("assault.flak.range", f.range)?;
        pos("assault.flak.plasma_speed", f.plasma_speed)?;
        non_neg("assault.flak.plasma_damage", f.plasma_damage)?;
        pos("assault.flak.cooldown", f.cooldown)?;
        pos("assault.flak.slew_rad_s", f.slew_rad_s)?;
        if !(f.aim_tolerance_rad.is_finite()
            && f.aim_tolerance_rad > 0.0
            && f.aim_tolerance_rad <= std::f32::consts::PI)
        {
            return Err("assault.flak.aim_tolerance_rad must be in (0, PI]".into());
        }
        if f.max_per_target < 1 {
            return Err("assault.flak.max_per_target must be >= 1".into());
        }
        non_neg("assault.flak.lead_factor_min", f.lead_factor_min)?;
        non_neg("assault.flak.lead_factor_max", f.lead_factor_max)?;
        if f.lead_factor_min > f.lead_factor_max {
            return Err(
                "assault.flak.lead_factor_min must be <= assault.flak.lead_factor_max".into(),
            );
        }

        kind_stats("assault.subsystems.shield_gen", &self.subsystems.shield_gen)?;
        kind_stats("assault.subsystems.turret", &self.subsystems.turret)?;
        kind_stats("assault.subsystems.engine", &self.subsystems.engine)?;
        kind_stats("assault.subsystems.core", &self.subsystems.core)?;
        Ok(())
    }
}

pub fn kind_hit_radius(cfg: &SpaceConfig, kind: u8) -> f32 {
    let sub = &cfg.assault.subsystems;
    match kind {
        KIND_SHIELD_GEN => sub.shield_gen.hit_radius,
        KIND_CARRIER_TURRET => sub.turret.hit_radius,
        KIND_CARRIER_ENGINE => sub.engine.hit_radius,
        KIND_CARRIER_CORE => sub.core.hit_radius,
        KIND_TORPEDO => cfg.assault.torpedo.hit_radius,
        _ => cfg.ship_radius,
    }
}

pub fn laser_hit_radius(cfg: &SpaceConfig, kind: u8) -> f32 {
    if matches!(kind, KIND_FIGHTER | KIND_BOMBER) {
        CARRIERS_LASER_SHIP_RADIUS
    } else {
        kind_hit_radius(cfg, kind)
    }
}

pub fn kind_max_hp(cfg: &SpaceConfig, kind: u8) -> f32 {
    let sub = &cfg.assault.subsystems;
    match kind {
        KIND_SHIELD_GEN => sub.shield_gen.hp,
        KIND_CARRIER_TURRET => sub.turret.hp,
        KIND_CARRIER_ENGINE => sub.engine.hp,
        KIND_CARRIER_CORE => sub.core.hp,
        KIND_TORPEDO => cfg.assault.torpedo.hp,
        _ => cfg.max_hull,
    }
}

/// Ray-sphere hit test for an outer carrier subsystem that allows grazing the host hull plate
/// beneath/behind the mount while blocking shots through the opposite hull or a friendly hull.
pub(crate) fn subsystem_segment_hit(
    origin: Vec3,
    full_end: Vec3,
    hull_t: f32,
    allow_hull_graze: bool,
    pos: Vec3,
    outward: Vec3,
    radius: f32,
) -> Option<f32> {
    let (entry_t, _) = sphere_sweep_hit(origin, full_end, pos, radius)?;
    let hit_pos = origin.lerp(full_end, entry_t);
    if outward.length_squared() > 1e-4 && (hit_pos - pos).dot(outward) < -SUBSYSTEM_HULL_GRAZE_M {
        return None;
    }
    let seg_len = origin.distance(full_end);
    let graze = if allow_hull_graze {
        SUBSYSTEM_HULL_GRAZE_M
    } else {
        0.0
    };
    if entry_t * seg_len <= hull_t * seg_len + graze {
        Some(entry_t * seg_len)
    } else {
        None
    }
}

/// Explicit outer subsystem kinds (excludes `KIND_TORPEDO` and `KIND_CARRIER_CORE`).
pub(crate) fn is_outer_subsystem(kind: u8) -> bool {
    matches!(
        kind,
        KIND_SHIELD_GEN | KIND_CARRIER_TURRET | KIND_CARRIER_ENGINE
    )
}

/// Explicit carrier subsystem kinds (excludes `KIND_TORPEDO`).
pub(crate) fn is_subsystem(kind: u8) -> bool {
    is_outer_subsystem(kind) || kind == KIND_CARRIER_CORE
}

/// True while at least one shield generator of `team` is still alive.
pub(crate) fn shields_up(ships: &BTreeMap<PlayerId, Ship>, team: u8) -> bool {
    ships
        .values()
        .any(|s| s.alive && s.team == team && s.kind == KIND_SHIELD_GEN)
}

/// Central unlock gate: a carrier's internal core is damageable once all same-team shield
/// generators and rear engines are destroyed (turrets are optional defense).
pub(crate) fn core_unlocked(ships: &BTreeMap<PlayerId, Ship>, team: u8) -> bool {
    !ships.values().any(|s| {
        s.alive && s.team == team && matches!(s.kind, KIND_SHIELD_GEN | KIND_CARRIER_ENGINE)
    })
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct TorpedoFlight {
    pub shooter: PlayerId,
    /// Synthetic owner of the torpedo entity, never the shooter (keeps `is_own` filters honest).
    pub owner: PlayerId,
    pub target: EntityId,
    pub target_pos: Vec3,
    pub speed: f32,
    pub ttl: f32,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct TurretState {
    /// Current gun aim direction (separate from `Ship.aim_dir`, which stores the mount normal).
    pub aim: Vec3,
    pub cooldown: f32,
    pub target: Option<PlayerId>,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct PlasmaBolt {
    pub turret: PlayerId,
    pub team: u8,
    pub ttl: f32,
    pub vel: Vec3,
}

pub(crate) struct Assault {
    pub remaining_match_secs: f32,
    pub round_reset_timer: Option<f32>,
    pub torpedoes: BTreeMap<EntityId, TorpedoFlight>,
    pub turrets: BTreeMap<PlayerId, TurretState>,
    pub bolts: BTreeMap<EntityId, PlasmaBolt>,
    next_torpedo_seq: u32,
    flak_tick: u32,
}

impl Assault {
    pub fn new(cfg: &AssaultConfig) -> Self {
        Self {
            remaining_match_secs: cfg.match_secs,
            round_reset_timer: None,
            torpedoes: BTreeMap::new(),
            turrets: BTreeMap::new(),
            bolts: BTreeMap::new(),
            next_torpedo_seq: 0,
            flak_tick: 0,
        }
    }

    pub fn frozen(&self) -> bool {
        self.round_reset_timer.is_some()
    }
}

/// Spawns 19 static subsystems per carrier: 2 shield generators, 12 turrets (4 dorsal, 2 ventral,
/// 4 flank, 2 stern), 4 rear engines, and 1 internal core at carrier local `[0, 0, 0]`.
pub(crate) fn spawn_subsystems(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    map: &SpaceMap,
) {
    const KINDS: [u8; carriers::SUBSYSTEM_ANCHOR_COUNT] = [
        KIND_SHIELD_GEN,
        KIND_SHIELD_GEN,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_CORE,
    ];
    let mut index = 0;
    for team in [TEAM_AURORA, TEAM_BASTION] {
        let anchors = map.subsystem_anchors(map.hull_of_team(team));
        for (kind, &(pos, approach_dir)) in KINDS.into_iter().zip(anchors) {
            let id = PlayerId(SUBSYSTEM_ID_BASE + index);
            index += 1;
            let entity = world.spawn(Entity {
                owner: Some(id),
                position: pos,
                replication: Replication::REPLICATED,
                ..Entity::default()
            });
            let mut ship = Ship::new(entity, cfg, None);
            ship.kind = kind;
            ship.team = team;
            ship.hull = kind_max_hp(cfg, kind);
            ship.clear_shields();
            ship.aim_dir = approach_dir;
            st.grid.upsert(u64::from(id.0), pos);
            st.ships.insert(id, ship);
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub(crate) enum Strike {
    Weapon(WeaponKind),
    Torpedo,
}

/// Applies armor, the shield-stage gate, and the central core-unlock gate to a hit on a subsystem
/// or torpedo, emitting its events. Shield generators are always damageable; turrets and engines
/// take 0 hull damage while any same-team shield generator is alive; the internal core is gated
/// until all same-team shield generators and engines are dead.
pub(crate) fn hit_static(
    ships: &mut BTreeMap<PlayerId, Ship>,
    frozen: bool,
    cfg: &SpaceConfig,
    attacker: PlayerId,
    victim: PlayerId,
    strike: Strike,
    events: &mut Vec<SpaceEvent>,
) {
    let Some(&Ship { kind, team, .. }) = ships.get(&victim) else {
        return;
    };
    let (raw, weapon) = match strike {
        Strike::Torpedo => (cfg.assault.torpedo.damage, WeaponKind::Missile),
        Strike::Weapon(w) => (
            match w {
                WeaponKind::Laser => cfg.laser_damage,
                WeaponKind::Ballistic => cfg.ballistic_damage,
                WeaponKind::Missile => cfg.missile_damage,
            },
            w,
        ),
    };
    // Primary (laser and ballistic) fire is armored; missiles and torpedoes are not.
    let sub = &cfg.assault.subsystems;
    let armor = match (kind, strike) {
        (KIND_CARRIER_TURRET, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            sub.turret.laser_armor
        }
        (KIND_SHIELD_GEN, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            sub.shield_gen.laser_armor
        }
        (KIND_CARRIER_ENGINE, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            sub.engine.laser_armor
        }
        (KIND_CARRIER_CORE, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            sub.core.laser_armor
        }
        _ => 1.0,
    };
    let shielded = (is_subsystem(kind) && frozen)
        || (matches!(kind, KIND_CARRIER_TURRET | KIND_CARRIER_ENGINE) && shields_up(ships, team))
        || (kind == KIND_CARRIER_CORE && !core_unlocked(ships, team));
    let Some(target) = ships.get_mut(&victim).filter(|s| s.alive) else {
        return;
    };
    let hull_damage = if shielded {
        0.0
    } else {
        (raw * armor).min(target.hull)
    };
    target.hull -= hull_damage;
    events.push(SpaceEvent::Hit {
        attacker,
        victim,
        weapon,
        shield_damage: 0.0,
        hull_damage,
    });
    if target.hull <= 0.0 {
        target.alive = false;
        events.push(SpaceEvent::Destroyed {
            attacker: Some(attacker),
            victim,
            cargo_lost: 0,
        });
    }
}

#[derive(Clone, Copy)]
pub(crate) struct TorpedoTarget {
    pub entity: EntityId,
    team: u8,
    kind: u8,
    pos: Vec3,
    los_target: Vec3,
    aim_point: Vec3,
}

/// Alive subsystems a torpedo can currently hurt (none while the round is frozen; turrets and
/// engines only once same-team shield generators are down; internal cores once shield generators
/// and engines are destroyed).
pub(crate) fn vulnerable_targets(st: &SpaceState, world: &World) -> Vec<TorpedoTarget> {
    if st.assault.frozen() {
        return Vec::new();
    }
    st.ships
        .iter()
        .filter(|(_, s)| {
            if !s.alive {
                return false;
            }
            match s.kind {
                KIND_SHIELD_GEN => true,
                KIND_CARRIER_TURRET | KIND_CARRIER_ENGINE => !shields_up(&st.ships, s.team),
                KIND_CARRIER_CORE => core_unlocked(&st.ships, s.team),
                _ => false,
            }
        })
        .filter_map(|(_, s)| {
            let pos = world.get(s.entity)?.position;
            let outward = s.aim_dir.normalize_or_zero();
            let radius = kind_hit_radius(&st.cfg, s.kind);
            Some(TorpedoTarget {
                entity: s.entity,
                team: s.team,
                kind: s.kind,
                pos,
                los_target: pos + outward * (radius * 0.6),
                aim_point: pos,
            })
        })
        .collect()
}

fn asteroid_blocks(map: &SpaceMap, from: Vec3, to: Vec3, pad: f32) -> bool {
    map.obstacles().iter().filter(|o| !o.is_station).any(|o| {
        let r = o.radius + pad;
        segment_point_dist_sq(from, to, Vec3::from(o.center)) <= r * r
    })
}

/// Best enemy target inside the lock cone with a clear line of sight to it.
/// For an unlocked internal core, range and LOS are evaluated against the hostile hull contact
/// rather than the carrier's interior center.
pub(crate) fn pick_torpedo_target(
    targets: &[TorpedoTarget],
    cfg: &SpaceConfig,
    map: &SpaceMap,
    team: u8,
    from: Vec3,
    aim: Vec3,
) -> Option<TorpedoTarget> {
    let aim = aim.normalize_or_zero();
    let lock_range = cfg.assault.torpedo.lock_range;
    let lock_cos = cfg.assault.torpedo.lock_cos;
    targets
        .iter()
        .filter(|t| t.team != team)
        .filter_map(|&t| {
            if t.kind == KIND_CARRIER_CORE {
                let target_hull = map.hull_of_team(t.team);
                let ray_end = from + aim * lock_range;
                if let Some(hit) = map.raycast_hulls(from.to_array(), ray_end.to_array())
                    && hit.hull == target_hull
                {
                    let contact = from.lerp(ray_end, hit.t);
                    if !asteroid_blocks(map, from, contact, 0.0) {
                        return Some((
                            1.0_f32,
                            TorpedoTarget {
                                aim_point: contact,
                                ..t
                            },
                        ));
                    }
                }
                if let Some(hit) = map.raycast_hulls(from.to_array(), t.pos.to_array())
                    && hit.hull == target_hull
                {
                    let contact = from.lerp(t.pos, hit.t);
                    let to = contact - from;
                    let dist = to.length();
                    let cos = aim.dot(to / dist.max(1e-3));
                    let clear = !asteroid_blocks(map, from, contact, 0.0);
                    if dist <= lock_range && cos >= lock_cos && clear {
                        return Some((
                            cos,
                            TorpedoTarget {
                                aim_point: contact,
                                ..t
                            },
                        ));
                    }
                }
                return None;
            }
            let to = t.pos - from;
            let dist = to.length();
            let cos = aim.dot(to / dist.max(1e-3));
            let clear = map
                .raycast_hulls(from.to_array(), t.los_target.to_array())
                .is_none()
                && !asteroid_blocks(map, from, t.los_target, 0.0);
            (dist <= lock_range && cos >= lock_cos && clear).then_some((cos, t))
        })
        .max_by(|a, b| a.0.total_cmp(&b.0))
        .map(|(_, t)| t)
}

pub(crate) fn spawn_torpedo(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    shooter: PlayerId,
    target: &TorpedoTarget,
    nose: Option<Vec3>,
) {
    let Some(src) = st.ships.get(&shooter) else {
        return;
    };
    let team = src.team;
    let Some((pos, shooter_vel)) = world.get(src.entity).map(|e| (e.position, e.velocity)) else {
        return;
    };
    let aim_dir = src.aim_dir.normalize_or_zero();
    let shooter_speed = shooter_vel.length();
    let launch_dir = if let Some(n) = nose {
        n
    } else if shooter_speed > 10.0 {
        let vel_dir = shooter_vel / shooter_speed;
        if vel_dir.dot(aim_dir) >= 0.5 {
            vel_dir
        } else {
            aim_dir
        }
    } else {
        aim_dir
    };
    let torp = &cfg.assault.torpedo;
    let launch_speed = torp.speed.max(shooter_vel.dot(launch_dir) + 30.0);
    let a = &mut st.assault;
    let owner = loop {
        let candidate = PlayerId(TORPEDO_ID_BASE + (a.next_torpedo_seq & TORPEDO_ID_MASK));
        a.next_torpedo_seq = a.next_torpedo_seq.wrapping_add(1) & TORPEDO_ID_MASK;
        if !st.ships.contains_key(&candidate) {
            break candidate;
        }
    };
    let start = pos + launch_dir * (cfg.ship_radius + 3.0);
    let entity = world.spawn(Entity {
        owner: Some(owner),
        position: start,
        velocity: launch_dir * launch_speed,
        replication: Replication::REPLICATED,
        ..Entity::default()
    });
    let mut ship = Ship::new(entity, cfg, None);
    ship.kind = KIND_TORPEDO;
    ship.team = team;
    ship.hull = torp.hp;
    ship.clear_shields();
    ship.aim_dir = launch_dir;
    st.grid.upsert(u64::from(owner.0), start);
    st.ships.insert(owner, ship);
    a.torpedoes.insert(
        entity,
        TorpedoFlight {
            shooter,
            owner,
            target: target.entity,
            target_pos: target.aim_point,
            speed: launch_speed,
            ttl: torp.ttl,
        },
    );
}

/// Refills torpedoes and missiles of an alive pilot flying near its own carrier spawn or inside
/// its own hangar. Does not reset `missile_cd` because resupply runs every tick in-zone.
pub(crate) fn resupply(ship: &mut Ship, pos: Vec3, cfg: &SpaceConfig, map: &SpaceMap) {
    if map.is_in_team_resupply_zone(ship.team, pos, cfg.assault.resupply_range) {
        ship.torpedo_ammo = cfg.assault.torpedo.max_ammo;
        ship.torpedo_cooldown_timer = 0.0;
        ship.missile_ammo = cfg.assault.missile_ammo;
    }
}

fn remove_torpedo(st: &mut SpaceState, world: &mut World, entity: EntityId, owner: PlayerId) {
    world.despawn(entity);
    st.ships.remove(&owner);
    st.grid.remove(u64::from(owner.0));
    st.assault.torpedoes.remove(&entity);
}

fn turn_toward(dir: Vec3, desired: Vec3, max_angle: f32) -> Vec3 {
    if desired == Vec3::ZERO {
        return dir;
    }
    let angle = dir.dot(desired).clamp(-1.0, 1.0).acos();
    if angle <= max_angle {
        return desired;
    }
    let turn = Quat::from_rotation_arc(dir, desired);
    (Quat::IDENTITY.slerp(turn, max_angle / angle) * dir).normalize_or_zero()
}

/// Flies every torpedo one tick: homing, despawn on death/expiry, nearest-surface impact on outer
/// subsystem, friendly/hostile carrier hull (damaging unlocked enemy core on hostile hull contact)
/// or asteroid.
pub(crate) fn step_torpedoes(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    map: &SpaceMap,
    dt: f32,
    events: &mut Vec<SpaceEvent>,
) {
    let flights: Vec<(EntityId, TorpedoFlight)> =
        st.assault.torpedoes.iter().map(|(&e, &f)| (e, f)).collect();
    for (entity, mut flight) in flights {
        let Some(body) = st.ships.get(&flight.owner) else {
            remove_torpedo(st, world, entity, flight.owner);
            continue;
        };
        let team = body.team;
        flight.ttl -= dt;
        let Some((pos, vel)) = world.get(entity).map(|e| (e.position, e.velocity)) else {
            remove_torpedo(st, world, entity, flight.owner);
            continue;
        };
        if !body.alive || flight.ttl <= 0.0 {
            remove_torpedo(st, world, entity, flight.owner);
            continue;
        }
        let torp = &cfg.assault.torpedo;
        let mut dir = vel.normalize_or_zero();
        if st
            .ships
            .values()
            .any(|t| t.entity == flight.target && t.alive)
        {
            dir = turn_toward(
                dir,
                (flight.target_pos - pos).normalize_or_zero(),
                torp.turn_rate * dt,
            );
        }
        let next = pos + dir * flight.speed * dt;

        let hull_hit = map.sweep_hulls(pos, next, torp.body_radius);
        let hull_t = hull_hit.map_or(f32::INFINITY, |c| c.t);
        let obs_t = map
            .obstacles()
            .iter()
            .filter(|o| !o.is_station)
            .filter_map(|o| {
                sphere_sweep_hit(pos, next, Vec3::from(o.center), o.radius + torp.body_radius)
                    .map(|(t, _)| t)
            })
            .min_by(f32::total_cmp)
            .unwrap_or(f32::INFINITY);
        let block_t = hull_t.min(obs_t);
        let subsystem = st
            .ships
            .iter()
            .filter(|(_, s)| s.alive && is_outer_subsystem(s.kind) && s.team != team)
            .filter_map(|(&id, s)| {
                let center = world.get(s.entity)?.position;
                let (t, _) = sphere_sweep_hit(pos, next, center, kind_hit_radius(cfg, s.kind))?;
                Some((t, id))
            })
            .min_by(|a, b| a.0.total_cmp(&b.0));

        if let Some((t, victim)) = subsystem
            && t <= block_t
        {
            let frozen = st.assault.frozen();
            hit_static(
                &mut st.ships,
                frozen,
                cfg,
                flight.shooter,
                victim,
                Strike::Torpedo,
                events,
            );
            remove_torpedo(st, world, entity, flight.owner);
        } else if let Some(hit) = hull_hit
            && hull_t < obs_t
        {
            let hit_team = map.team_of_hull(hit.hull);
            if hit_team != team
                && core_unlocked(&st.ships, hit_team)
                && let Some(core_id) = core_of(&st.ships, hit_team)
            {
                let frozen = st.assault.frozen();
                hit_static(
                    &mut st.ships,
                    frozen,
                    cfg,
                    flight.shooter,
                    core_id,
                    Strike::Torpedo,
                    events,
                );
            }
            remove_torpedo(st, world, entity, flight.owner);
        } else if obs_t.is_finite() {
            remove_torpedo(st, world, entity, flight.owner);
        } else {
            if let Some(e) = world.get_mut(entity) {
                e.position = next;
                e.velocity = dir * flight.speed;
            }
            if let Some(body) = st.ships.get_mut(&flight.owner) {
                body.aim_dir = dir;
            }
            st.grid.upsert(u64::from(flight.owner.0), next);
            st.assault.torpedoes.insert(entity, flight);
        }
    }
}

/// Whether a carrier turret at `turret_pos` (deck normal `turret_up`) can hit `target_pos`
/// with AA flak: within `flak.range`, above the firing hemisphere (allowing `-0.15` deck-edge
/// depression), and with clear line of sight past carrier hulls.
pub fn turret_can_hit_flak(
    flak: &FlakConfig,
    map: &SpaceMap,
    turret_pos: Vec3,
    turret_up: Vec3,
    target_pos: Vec3,
) -> bool {
    let delta = target_pos - turret_pos;
    let dist_sq = delta.length_squared();
    if dist_sq > flak.range * flak.range {
        return false;
    }
    let dist = dist_sq.sqrt();
    if dist > 1e-3 && delta.dot(turret_up) < -0.15 * dist {
        return false;
    }
    let pivot = turret_pos + turret_up * TURRET_PIVOT_LIFT;
    map.raycast_hulls(pivot.to_array(), target_pos.to_array())
        .is_none()
}

fn solve_intercept_time(dp: Vec3, v_t: Vec3, speed: f32) -> Option<f32> {
    let a = v_t.length_squared() - speed * speed;
    let b = 2.0 * dp.dot(v_t);
    let c = dp.length_squared();
    if a.abs() < 1e-4 {
        if b.abs() < 1e-4 {
            return None;
        }
        let t = -c / b;
        return (t > 0.0).then_some(t);
    }
    let disc = b * b - 4.0 * a * c;
    if disc < 0.0 {
        return None;
    }
    let sqrt_d = disc.sqrt();
    let t1 = (-b - sqrt_d) / (2.0 * a);
    let t2 = (-b + sqrt_d) / (2.0 * a);
    match (t1 > 0.0, t2 > 0.0) {
        (true, true) => Some(t1.min(t2)),
        (true, false) => Some(t1),
        (false, true) => Some(t2),
        (false, false) => None,
    }
}

/// Deterministic per-shot lead-time multiplier in `[flak.lead_factor_min, flak.lead_factor_max]`
/// derived from `(flak_tick, turret_id)` via SplitMix64 finalizer (pure, no wall-clock or RNG).
fn turret_lead_factor(flak_tick: u32, turret_id: PlayerId, flak: &FlakConfig) -> f32 {
    let mut x = (u64::from(flak_tick) << 32) ^ u64::from(turret_id.0);
    x = x.wrapping_add(0x9E37_79B9_7F4A_7C15);
    x = (x ^ (x >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    x = (x ^ (x >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    x ^= x >> 31;
    let u = ((x >> 40) as f32) / ((1u32 << 24) as f32);
    flak.lead_factor_min + u * (flak.lead_factor_max - flak.lead_factor_min)
}

/// Server plasma AA flak: steps existing plasma bolts with relative-motion swept hit tests, then
/// slews alive carrier turrets toward sticky lead targets and fires new bolts when aligned.
pub(crate) fn step_plasma_flak(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    map: &SpaceMap,
    dt: f32,
    prev_positions: &BTreeMap<PlayerId, Vec3>,
    events: &mut Vec<SpaceEvent>,
) {
    let flak = &cfg.assault.flak;
    let plasma_ttl = flak.plasma_ttl();
    let max_per_target = flak.max_per_target as usize;
    // 1. Advance existing plasma bolts in deterministic EntityId order.
    let hit_radius = cfg.ship_radius + PLASMA_HIT_PAD;
    let bolts: Vec<(EntityId, PlasmaBolt)> =
        st.assault.bolts.iter().map(|(&e, &b)| (e, b)).collect();
    for (bolt_id, mut bolt) in bolts {
        bolt.ttl -= dt;
        let Some(prev_bolt) = world.get(bolt_id).map(|e| e.position) else {
            st.assault.bolts.remove(&bolt_id);
            continue;
        };
        if bolt.ttl <= 0.0 {
            world.despawn(bolt_id);
            st.assault.bolts.remove(&bolt_id);
            continue;
        }
        let bolt_disp = bolt.vel * dt;
        let next_bolt = prev_bolt + bolt_disp;
        let hull_t = map
            .raycast_hulls(prev_bolt.to_array(), next_bolt.to_array())
            .map_or(1.0, |h| h.t);

        let mut best: Option<(PlayerId, f32, Vec3, Vec3)> = None;
        for (&cand, ship) in &st.ships {
            if !ship.alive
                || ship.kind > KIND_BOMBER
                || ship.team == bolt.team
                || !(TEAM_AURORA..=TEAM_BASTION).contains(&ship.team)
            {
                continue;
            }
            let Some((cur_pos, cur_vel)) = world.get(ship.entity).map(|e| (e.position, e.velocity))
            else {
                continue;
            };
            if map.is_in_team_hangar_zone(ship.team, cur_pos) {
                continue;
            }
            let prev_ship = prev_positions.get(&cand).copied().unwrap_or(cur_pos);
            let target_disp = cur_pos - prev_ship;
            let rel_end = prev_bolt + (bolt_disp - target_disp);
            if let Some((t, _)) = sphere_sweep_hit(prev_bolt, rel_end, prev_ship, hit_radius)
                && t <= hull_t
                && best.is_none_or(|(_, bt, _, _)| t < bt)
            {
                best = Some((cand, t, cur_pos, cur_vel));
            }
        }

        if let Some((victim_id, _, v_pos, v_vel)) = best {
            if let Some(target) = st.ships.get_mut(&victim_id)
                && target.alive
            {
                let (shield_damage, hull_damage, broke, dead) = apply_damage(
                    target,
                    v_pos,
                    v_vel,
                    Some(prev_bolt),
                    flak.plasma_damage,
                    cfg,
                    map,
                );
                events.push(SpaceEvent::Hit {
                    attacker: bolt.turret,
                    victim: victim_id,
                    weapon: WeaponKind::Ballistic,
                    shield_damage,
                    hull_damage,
                });
                if broke {
                    events.push(SpaceEvent::ShieldBroken { victim: victim_id });
                }
                if dead {
                    destroy_ship(victim_id, Some(bolt.turret), target, world, cfg, events);
                }
            }
            world.despawn(bolt_id);
            st.assault.bolts.remove(&bolt_id);
            continue;
        }
        if hull_t < 1.0 {
            world.despawn(bolt_id);
            st.assault.bolts.remove(&bolt_id);
            continue;
        }
        if let Some(e) = world.get_mut(bolt_id) {
            e.position = next_bolt;
            e.velocity = bolt.vel;
        }
        st.assault.bolts.insert(bolt_id, bolt);
    }

    if st.assault.frozen() {
        return;
    }

    st.assault.flak_tick = st.assault.flak_tick.wrapping_add(1);
    let flak_tick = st.assault.flak_tick;

    // 2. Collect alive turrets and valid hostile targets, then cap simultaneous turrets per target.
    let mut turrets: Vec<(PlayerId, u8, Vec3, Vec3)> = Vec::new();
    let mut targets: BTreeMap<PlayerId, (u8, Vec3, Vec3)> = BTreeMap::new();
    for (&id, s) in &st.ships {
        if !s.alive || !(TEAM_AURORA..=TEAM_BASTION).contains(&s.team) {
            continue;
        }
        let Some(e) = world.get(s.entity) else {
            continue;
        };
        if s.kind == KIND_CARRIER_TURRET {
            turrets.push((id, s.team, e.position, s.aim_dir.normalize_or_zero()));
        } else if s.kind <= KIND_BOMBER
            && !map.is_in_team_hangar_zone(s.team, e.position)
            && !crate::is_dock_protected(s, e.position, map)
        {
            targets.insert(id, (s.team, e.position, e.velocity));
        }
    }

    // For each turret, precompute valid enemy targets sorted closest-first, then sort turrets
    // closest-first (tie-broken by PlayerId) so the nearest MAX_TURRETS_PER_TARGET turrets claim
    // each target deterministically and excess turrets pick another target or idle.
    struct TurretCandidate {
        id: PlayerId,
        team: u8,
        pos: Vec3,
        mount_normal: Vec3,
        valid: Vec<(f32, PlayerId)>,
    }
    let mut turret_candidates: Vec<TurretCandidate> = turrets
        .into_iter()
        .map(|(id, team, pos, mount_normal)| {
            let mut valid: Vec<(f32, PlayerId)> = targets
                .iter()
                .filter(|&(_, &(t_team, t_pos, _))| {
                    t_team != team && turret_can_hit_flak(flak, map, pos, mount_normal, t_pos)
                })
                .map(|(&tid, &(_, t_pos, _))| (t_pos.distance_squared(pos), tid))
                .collect();
            valid.sort_by(|a, b| a.0.total_cmp(&b.0).then_with(|| a.1.cmp(&b.1)));
            TurretCandidate {
                id,
                team,
                pos,
                mount_normal,
                valid,
            }
        })
        .collect();
    turret_candidates.sort_by(|a, b| {
        let da = a.valid.first().map_or(f32::INFINITY, |x| x.0);
        let db = b.valid.first().map_or(f32::INFINITY, |x| x.0);
        da.total_cmp(&db).then_with(|| a.id.cmp(&b.id))
    });

    let mut engaged: BTreeMap<(u8, PlayerId), usize> = BTreeMap::new();
    for TurretCandidate {
        id: turret_id,
        team: turret_team,
        pos: turret_pos,
        mount_normal,
        valid,
    } in turret_candidates
    {
        let ts = st.assault.turrets.entry(turret_id).or_insert(TurretState {
            aim: mount_normal,
            cooldown: 0.0,
            target: None,
        });
        ts.cooldown = (ts.cooldown - dt).max(0.0);

        // Keep sticky target if still valid and under per-carrier engagement cap; otherwise take
        // the closest uncapped target.
        let sticky_ok = ts.target.filter(|&tid| {
            valid.iter().any(|&(_, vid)| vid == tid)
                && *engaged.get(&(turret_team, tid)).unwrap_or(&0) < max_per_target
        });
        ts.target = sticky_ok.or_else(|| {
            valid
                .iter()
                .map(|&(_, tid)| tid)
                .find(|&tid| *engaged.get(&(turret_team, tid)).unwrap_or(&0) < max_per_target)
        });
        if let Some(tid) = ts.target {
            *engaged.entry((turret_team, tid)).or_insert(0) += 1;
        }

        let Some(tid) = ts.target else {
            ts.aim = turn_toward(ts.aim, mount_normal, flak.slew_rad_s * dt);
            continue;
        };
        let &(_, target_pos, target_vel) = &targets[&tid];
        let pivot = turret_pos + mount_normal * TURRET_PIVOT_LIFT;
        let dp = target_pos - pivot;
        let intercept_t = solve_intercept_time(dp, target_vel, flak.plasma_speed);
        let lead_pos = intercept_t.map_or(target_pos, |t| target_pos + target_vel * t);
        let desired = (lead_pos - pivot).normalize_or_zero();
        ts.aim = turn_toward(ts.aim, desired, flak.slew_rad_s * dt);
        let muzzle = pivot + ts.aim * TURRET_BARREL_LEN;

        if ts.cooldown <= 0.0
            && let Some(t_int) = intercept_t
            && t_int <= plasma_ttl
            && ts.aim.dot(mount_normal) >= -0.15
            && map
                .raycast_hulls(pivot.to_array(), muzzle.to_array())
                .is_none()
        {
            let angle_err = ts.aim.dot(desired).clamp(-1.0, 1.0).acos();
            if angle_err <= flak.aim_tolerance_rad {
                let lead_factor = turret_lead_factor(flak_tick, turret_id, flak);
                let shot_pos = target_pos + target_vel * (t_int * lead_factor);
                let shot_dir = (shot_pos - pivot).normalize_or_zero();
                let fire_dir = if shot_dir.length_squared() > 0.5 {
                    shot_dir
                } else {
                    ts.aim
                };
                let vel = fire_dir * flak.plasma_speed;
                let bolt_entity = world.spawn(Entity {
                    owner: None,
                    position: muzzle,
                    velocity: vel,
                    replication: Replication::REPLICATED,
                    ..Entity::default()
                });
                st.assault.bolts.insert(
                    bolt_entity,
                    PlasmaBolt {
                        turret: turret_id,
                        team: turret_team,
                        ttl: plasma_ttl,
                        vel,
                    },
                );
                ts.cooldown = flak.cooldown;
            }
        }
    }
}

pub(crate) fn core_of(ships: &BTreeMap<PlayerId, Ship>, team: u8) -> Option<PlayerId> {
    ships
        .iter()
        .find(|(_, s)| s.kind == KIND_CARRIER_CORE && s.team == team)
        .map(|(&id, _)| id)
}

/// `(core hp, summed outer-subsystem hp)` used by the timeout tie-breaker.
fn strength(ships: &BTreeMap<PlayerId, Ship>, team: u8) -> (f32, f32) {
    let core = core_of(ships, team)
        .and_then(|id| ships.get(&id))
        .map_or(0.0, |s| s.hull);
    let stage1 = ships
        .values()
        .filter(|s| s.alive && s.team == team && is_outer_subsystem(s.kind))
        .map(|s| s.hull)
        .sum();
    (core, stage1)
}

fn kill_core(ships: &mut BTreeMap<PlayerId, Ship>, team: u8, events: &mut Vec<SpaceEvent>) {
    if let Some(id) = core_of(ships, team)
        && let Some(core) = ships.get_mut(&id)
        && core.alive
    {
        core.hull = 0.0;
        core.alive = false;
        events.push(SpaceEvent::Destroyed {
            attacker: None,
            victim: id,
            cargo_lost: 0,
        });
    }
}

/// Match clock, timeout tie-breaker, round freeze and in-place reset.
pub(crate) fn update_round(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    map: &SpaceMap,
    dt: f32,
    events: &mut Vec<SpaceEvent>,
) {
    if let Some(left) = st.assault.round_reset_timer {
        let left = left - dt;
        if left > 0.0 {
            st.assault.round_reset_timer = Some(left);
        } else {
            reset_round(st, world, cfg, map, events);
        }
        return;
    }
    let a = &mut st.assault;
    a.remaining_match_secs = (a.remaining_match_secs - dt).max(0.0);
    let core_down = [TEAM_AURORA, TEAM_BASTION]
        .into_iter()
        .any(|team| core_of(&st.ships, team).is_some_and(|id| !st.ships[&id].alive));
    if !core_down && st.assault.remaining_match_secs <= 0.0 {
        let (aurora, bastion) = (
            strength(&st.ships, TEAM_AURORA),
            strength(&st.ships, TEAM_BASTION),
        );
        match aurora.partial_cmp(&bastion) {
            Some(std::cmp::Ordering::Greater) => kill_core(&mut st.ships, TEAM_BASTION, events),
            Some(std::cmp::Ordering::Less) => kill_core(&mut st.ships, TEAM_AURORA, events),
            _ => {
                kill_core(&mut st.ships, TEAM_AURORA, events);
                kill_core(&mut st.ships, TEAM_BASTION, events);
            }
        }
    } else if !core_down {
        return;
    }
    st.assault.round_reset_timer = Some(cfg.assault.round_reset_secs);
}

fn reset_round(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    map: &SpaceMap,
    events: &mut Vec<SpaceEvent>,
) {
    for ship in st.ships.values_mut().filter(|s| is_subsystem(s.kind)) {
        ship.hull = kind_max_hp(cfg, ship.kind);
        ship.alive = true;
    }
    st.projectiles.clear();
    let flights: Vec<(EntityId, PlayerId)> = st
        .assault
        .torpedoes
        .iter()
        .map(|(&e, f)| (e, f.owner))
        .collect();
    for (entity, owner) in flights {
        remove_torpedo(st, world, entity, owner);
    }
    let bolt_ids: Vec<EntityId> = st.assault.bolts.keys().copied().collect();
    for entity in bolt_ids {
        world.despawn(entity);
    }
    st.assault.bolts.clear();
    st.assault.turrets.clear();
    for (&id, ship) in st.ships.iter_mut().filter(|(_, s)| s.kind <= KIND_BOMBER) {
        let spawn = st
            .carriers_spawns
            .get(&id)
            .copied()
            .unwrap_or_else(|| Vec3::from(map.carrier_spawn(ship.team, id.0 as usize)));
        let pad = st.carriers_pads.get(&id).copied();
        respawn_ship(id, ship, spawn, pad, map, world, &mut st.grid, cfg, events);
    }
    st.assault.remaining_match_secs = cfg.assault.match_secs;
    st.assault.round_reset_timer = None;
}

#[cfg(test)]
mod tests {
    use sim::{FieldReader, FieldWriter, GameRules, JoinData, MapData, Sim};

    use super::*;
    use crate::{
        BTN_FIRE_BALLISTIC, BTN_FIRE_LASER, BTN_FIRE_MISSILE, SpaceInput, SpaceRules,
        encode_aim_oct, read_entity,
    };

    const ALICE: PlayerId = PlayerId(1);
    const BOB: PlayerId = PlayerId(2);
    const KINDS: [u8; carriers::SUBSYSTEM_ANCHOR_COUNT] = [
        KIND_SHIELD_GEN,
        KIND_SHIELD_GEN,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_ENGINE,
        KIND_CARRIER_CORE,
    ];

    /// Alice flies for Aurora, Bob for Bastion.
    fn duel() -> Sim<SpaceRules> {
        let mut sim =
            Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::test_fixture(), 5, 30);
        for (p, name) in [(ALICE, "Alice"), (BOB, "Bob")] {
            sim.join(p, &JoinData { name: name.into() });
            if let Some(ship) = sim.state.ships.get_mut(&p) {
                ship.dock = crate::DockState::default();
            }
        }
        sim
    }

    fn subsystems(sim: &Sim<SpaceRules>, team: u8) -> Vec<PlayerId> {
        sim.state
            .ships
            .iter()
            .filter(|(_, s)| is_subsystem(s.kind) && s.team == team)
            .map(|(&id, _)| id)
            .collect()
    }

    fn outer_subsystems(sim: &Sim<SpaceRules>, team: u8) -> Vec<PlayerId> {
        sim.state
            .ships
            .iter()
            .filter(|(_, s)| is_outer_subsystem(s.kind) && s.team == team)
            .map(|(&id, _)| id)
            .collect()
    }

    fn kind_of(sim: &Sim<SpaceRules>, id: PlayerId) -> u8 {
        sim.state.ships[&id].kind
    }

    fn subsystems_of_kind(sim: &Sim<SpaceRules>, team: u8, kind: u8) -> Vec<PlayerId> {
        subsystems(sim, team)
            .into_iter()
            .filter(|&id| kind_of(sim, id) == kind)
            .collect()
    }

    fn kill_kind(sim: &mut Sim<SpaceRules>, team: u8, kind: u8) {
        for id in subsystems_of_kind(sim, team, kind) {
            set_alive(sim, id, false);
        }
    }

    fn subsystem(sim: &Sim<SpaceRules>, team: u8, kind: u8) -> PlayerId {
        *subsystems(sim, team)
            .iter()
            .find(|&&id| kind_of(sim, id) == kind)
            .unwrap()
    }

    fn pos_of(sim: &Sim<SpaceRules>, id: PlayerId) -> Vec3 {
        sim.world.get(sim.state.ships[&id].entity).unwrap().position
    }

    fn place(sim: &mut Sim<SpaceRules>, id: PlayerId, pos: Vec3) {
        let e = sim.world.get_mut(sim.state.ships[&id].entity).unwrap();
        e.position = pos;
        e.velocity = Vec3::ZERO;
    }

    fn set_alive(sim: &mut Sim<SpaceRules>, id: PlayerId, alive: bool) {
        let ship = sim.state.ships.get_mut(&id).unwrap();
        ship.alive = alive;
        ship.hull = if alive {
            kind_max_hp(&sim.state.cfg, ship.kind)
        } else {
            0.0
        };
    }

    fn hp(sim: &Sim<SpaceRules>, id: PlayerId) -> f32 {
        sim.state.ships[&id].hull
    }

    fn aim_at(from: Vec3, to: Vec3, buttons: u8) -> SpaceInput {
        let (ox, oy) = encode_aim_oct((to - from).normalize().to_array());
        SpaceInput {
            aim_oct_x: ox,
            aim_oct_y: oy,
            buttons,
            ..SpaceInput::default()
        }
    }

    fn tick_with(sim: &mut Sim<SpaceRules>, inputs: &[(PlayerId, SpaceInput)]) -> Vec<SpaceEvent> {
        sim.tick(inputs.iter().copied().collect())
    }

    /// Alice hovers 600 m along the outward normal of Bastion's `kind` subsystem and releases a torpedo at it.
    fn fire_torpedo_at(sim: &mut Sim<SpaceRules>, kind: u8) -> (PlayerId, Vec3) {
        let target = subsystem(sim, TEAM_BASTION, kind);
        let target_pos = pos_of(sim, target);
        let outward = sim.state.ships[&target].aim_dir.normalize();
        let from = target_pos + outward * 600.0;
        place(sim, ALICE, from);
        tick_with(sim, &[(ALICE, aim_at(from, target_pos, BTN_FIRE_MISSILE))]);
        (target, from)
    }

    fn unfreeze(sim: &mut Sim<SpaceRules>) -> u32 {
        let mut ticks = 0;
        while sim.state.assault.frozen() && ticks < 400 {
            tick_with(sim, &[]);
            ticks += 1;
        }
        ticks
    }

    #[test]
    fn subsystems_sit_on_exposed_hull_surfaces() {
        assert!(is_subsystem(KIND_SHIELD_GEN) && is_outer_subsystem(KIND_SHIELD_GEN));
        assert!(is_subsystem(KIND_CARRIER_TURRET) && is_outer_subsystem(KIND_CARRIER_TURRET));
        assert!(is_subsystem(KIND_CARRIER_ENGINE) && is_outer_subsystem(KIND_CARRIER_ENGINE));
        assert!(is_subsystem(KIND_CARRIER_CORE) && !is_outer_subsystem(KIND_CARRIER_CORE));
        assert!(!is_subsystem(KIND_TORPEDO) && !is_outer_subsystem(KIND_TORPEDO));

        let sim = duel();
        let map = SpaceMap::test_fixture();
        let asteroids: Vec<_> = map.obstacles().iter().filter(|o| !o.is_station).collect();
        assert_eq!(asteroids.len(), 16);
        let wire = |id: PlayerId| {
            let mut w = FieldWriter::default();
            SpaceRules::write_entity(&sim.state, &sim.world, sim.state.ships[&id].entity, &mut w);
            read_entity(&mut FieldReader::new(w.as_bytes())).unwrap()
        };
        for team in [TEAM_AURORA, TEAM_BASTION] {
            let ids = subsystems(&sim, team);
            assert_eq!(
                ids.iter().map(|&i| kind_of(&sim, i)).collect::<Vec<_>>(),
                KINDS
            );
            for id in ids {
                let (pos, ship) = (pos_of(&sim, id), &sim.state.ships[&id]);
                let (radius, outward) = (kind_hit_radius(&sim.state.cfg, ship.kind), ship.aim_dir);
                assert!(id.0 >= SUBSYSTEM_ID_BASE && ship.shield == 0.0 && !ship.is_bot);
                if ship.kind == KIND_CARRIER_CORE {
                    let expected = if team == TEAM_AURORA {
                        crate::map::aurora_to_server([0.0; 3])
                    } else {
                        crate::map::bastion_to_server([0.0; 3])
                    };
                    assert!(
                        pos.distance(expected) < 1e-3,
                        "core must sit at carrier local [0,0,0]"
                    );
                    assert!(
                        map.hull_penetration(pos.to_array(), 1.0) > 10.0,
                        "internal core must sit inside its carrier hull"
                    );
                    continue;
                }
                assert!(map.sweep_hulls(pos, pos, 0.0).is_none(), "{id:?} buried");
                assert!(
                    map.raycast_hulls(pos.to_array(), (pos + outward).to_array())
                        .is_none(),
                    "{id:?} under an overhang"
                );
                let start = pos + outward * 600.0;
                let t_sphere = sphere_sweep_hit(start, pos, pos, radius).unwrap().0;
                let t_hull = map
                    .raycast_hulls(start.to_array(), pos.to_array())
                    .map_or(f32::INFINITY, |h| h.t);
                assert!(t_sphere < t_hull, "{id:?} shielded by hull");
                for a in &asteroids {
                    let center = Vec3::from(a.center);
                    assert!(sphere_sweep_hit(start, pos, center, a.radius).is_none());
                    assert!(
                        pos.distance(center) > a.radius + radius,
                        "{id:?} in asteroid"
                    );
                }
                if matches!(ship.kind, KIND_CARRIER_ENGINE | KIND_SHIELD_GEN) {
                    let fields = wire(id);
                    let rep_dir = Vec3::new(fields.yaw.cos(), 0.0, fields.yaw.sin());
                    assert!(
                        rep_dir.dot(outward) > 0.999,
                        "team {team} kind {} yaw {} did not replicate outward {outward:?}",
                        ship.kind,
                        fields.yaw
                    );
                }
            }
        }
    }

    #[test]
    fn shield_stage_gates_subsystems_and_gens_plus_engines_unlock_core() {
        let mut sim = duel();
        let cfg = sim.state.cfg.clone();
        let gens = subsystems_of_kind(&sim, TEAM_BASTION, KIND_SHIELD_GEN);
        let turrets = subsystems_of_kind(&sim, TEAM_BASTION, KIND_CARRIER_TURRET);
        let engines = subsystems_of_kind(&sim, TEAM_BASTION, KIND_CARRIER_ENGINE);
        let core = subsystem(&sim, TEAM_BASTION, KIND_CARRIER_CORE);
        assert_eq!(gens.len(), 2);
        assert_eq!(turrets.len(), 12);
        assert_eq!(engines.len(), 4);
        assert_eq!(
            outer_subsystems(&sim, TEAM_BASTION).len(),
            carriers::OUTER_ANCHOR_COUNT
        );
        assert_eq!(kind_max_hp(&cfg, KIND_CARRIER_ENGINE), 500.0);
        assert_eq!(kind_hit_radius(&cfg, KIND_CARRIER_ENGINE), 32.0);

        let hit = |sim: &mut Sim<SpaceRules>, id, strike| -> (f32, Vec<SpaceEvent>) {
            let before = hp(sim, id);
            let mut events = Vec::new();
            hit_static(
                &mut sim.state.ships,
                false,
                &cfg,
                ALICE,
                id,
                strike,
                &mut events,
            );
            (before - hp(sim, id), events)
        };
        let laser = Strike::Weapon(WeaponKind::Laser);
        let ballistic = Strike::Weapon(WeaponKind::Ballistic);

        // Stage 1 (shields up): shield gens take armored damage (0.8), while turrets, engines,
        // and core take 0 hull damage (still emitting Hit events with hull_damage == 0.0).
        assert!(shields_up(&sim.state.ships, TEAM_BASTION));
        assert!(!core_unlocked(&sim.state.ships, TEAM_BASTION));
        let (gen_dmg, _) = hit(&mut sim, gens[0], laser);
        assert!((gen_dmg - cfg.laser_damage * 0.8).abs() < 1e-4);

        for (target, strike) in [
            (turrets[0], laser),
            (turrets[0], Strike::Torpedo),
            (engines[0], laser),
            (engines[0], Strike::Torpedo),
            (core, laser),
            (core, Strike::Torpedo),
        ] {
            let (dmg, evs) = hit(&mut sim, target, strike);
            assert_eq!(
                dmg, 0.0,
                "shielded target {target:?} must take 0 hull damage"
            );
            assert!(
                evs.iter().any(|e| matches!(
                    e,
                    SpaceEvent::Hit { victim, hull_damage, .. }
                        if *victim == target && *hull_damage == 0.0
                )),
                "shielded hit on {target:?} must still emit 0-damage Hit event"
            );
        }

        // vulnerable_targets only exposes Bastion's shield gens while shields are up.
        let bastion_vuln = |sim: &Sim<SpaceRules>| -> Vec<u8> {
            vulnerable_targets(&sim.state, &sim.world)
                .into_iter()
                .filter(|t| t.team == TEAM_BASTION)
                .map(|t| t.kind)
                .collect()
        };
        assert!(
            bastion_vuln(&sim).iter().all(|&k| k == KIND_SHIELD_GEN)
                && bastion_vuln(&sim).len() == 2,
            "only shield gens should be vulnerable while shields are up"
        );

        // Destroying only 1 of 2 shield gens keeps shields up.
        set_alive(&mut sim, gens[0], false);
        assert!(shields_up(&sim.state.ships, TEAM_BASTION));
        assert_eq!(hit(&mut sim, turrets[0], laser).0, 0.0);
        assert_eq!(hit(&mut sim, engines[0], laser).0, 0.0);

        // Stage 2 (both shield gens dead): turrets and engines take armored damage; core stays locked.
        set_alive(&mut sim, gens[1], false);
        assert!(!shields_up(&sim.state.ships, TEAM_BASTION));
        assert!(!core_unlocked(&sim.state.ships, TEAM_BASTION));
        assert!((hit(&mut sim, turrets[0], laser).0 - cfg.laser_damage * 0.65).abs() < 1e-4);
        assert!((hit(&mut sim, engines[0], laser).0 - cfg.laser_damage * 0.60).abs() < 1e-4);
        assert!(
            (hit(&mut sim, engines[0], ballistic).0 - cfg.ballistic_damage * 0.60).abs() < 1e-4
        );
        let stage2_vuln = bastion_vuln(&sim);
        assert!(stage2_vuln.contains(&KIND_CARRIER_TURRET));
        assert!(stage2_vuln.contains(&KIND_CARRIER_ENGINE));
        assert!(!stage2_vuln.contains(&KIND_CARRIER_CORE));

        // Kill 3 of 4 engines: core stays locked.
        for &eid in &engines[..3] {
            set_alive(&mut sim, eid, false);
        }
        assert!(!core_unlocked(&sim.state.ships, TEAM_BASTION));
        assert_eq!(hit(&mut sim, core, laser).0, 0.0);
        assert_eq!(hit(&mut sim, core, ballistic).0, 0.0);
        assert_eq!(
            hit(&mut sim, core, Strike::Weapon(WeaponKind::Missile)).0,
            0.0
        );
        assert_eq!(hit(&mut sim, core, Strike::Torpedo).0, 0.0);

        // Stage 3: killing the 4th engine unlocks the core EVEN WITH all 12 turrets still alive.
        set_alive(&mut sim, engines[3], false);
        assert!(turrets.iter().all(|&id| sim.state.ships[&id].alive));
        assert!(core_unlocked(&sim.state.ships, TEAM_BASTION));
        assert!(bastion_vuln(&sim).contains(&KIND_CARRIER_CORE));
        assert!((hit(&mut sim, core, laser).0 - cfg.laser_damage * 0.35).abs() < 1e-4);
        assert!((hit(&mut sim, core, ballistic).0 - cfg.ballistic_damage * 0.35).abs() < 1e-4);
        assert_eq!(
            hit(&mut sim, core, Strike::Weapon(WeaponKind::Missile)).0,
            cfg.missile_damage
        );
        assert_eq!(
            hit(&mut sim, core, Strike::Torpedo).0,
            cfg.assault.torpedo.damage
        );
    }

    #[test]
    fn unlocked_core_takes_hull_contact_damage_for_both_carriers_and_respects_occlusion() {
        let map = SpaceMap::test_fixture();
        for (target_team, shooter, defender) in
            [(TEAM_AURORA, BOB, ALICE), (TEAM_BASTION, ALICE, BOB)]
        {
            let mut sim = duel();
            let cfg = sim.state.cfg.clone();
            let to_server = |local: [f32; 3]| {
                if target_team == TEAM_AURORA {
                    crate::map::aurora_to_server(local)
                } else {
                    crate::map::bastion_to_server(local)
                }
            };
            let core_id = subsystem(&sim, target_team, KIND_CARRIER_CORE);
            let engines = subsystems_of_kind(&sim, target_team, KIND_CARRIER_ENGINE);
            // Bow hull target far from carrier center [0,0,0] (> laser_range and > torpedo.lock_range).
            let bow_hull = to_server([950.0, 0.0, 0.0]);
            let shooter_pos = bow_hull + Vec3::Y * 320.0;
            assert!(shooter_pos.distance(pos_of(&sim, core_id)) > cfg.laser_range);
            assert!(shooter_pos.distance(pos_of(&sim, core_id)) > cfg.assault.torpedo.lock_range);

            // Keep defender far away while testing hull contact.
            place(&mut sim, defender, Vec3::new(0.0, 2500.0, 0.0));
            place(&mut sim, shooter, shooter_pos);

            // Shield gens + 3 of 4 engines dead -> 1 engine alive -> core locked; hull shots &
            // torpedo lock must fail.
            kill_kind(&mut sim, target_team, KIND_SHIELD_GEN);
            for &id in &engines[..3] {
                set_alive(&mut sim, id, false);
            }
            let core_before = hp(&sim, core_id);
            tick_with(
                &mut sim,
                &[(shooter, aim_at(shooter_pos, bow_hull, BTN_FIRE_LASER))],
            );
            assert_eq!(
                hp(&sim, core_id),
                core_before,
                "locked core ignores hull laser"
            );
            let targets = vulnerable_targets(&sim.state, &sim.world);
            assert!(
                pick_torpedo_target(
                    &targets,
                    &cfg,
                    &map,
                    sim.state.ships[&shooter].team,
                    shooter_pos,
                    (bow_hull - shooter_pos).normalize(),
                )
                .is_none(),
                "locked core cannot be torpedo-locked"
            );

            // Kill 4th engine -> core unlocks even with all 12 turrets alive!
            set_alive(&mut sim, engines[3], false);

            // 1) Laser hits hostile hull at bow (far from center) -> damages core.
            place(&mut sim, shooter, shooter_pos);
            sim.state.ships.get_mut(&shooter).unwrap().laser_cd = 0.0;
            let before = hp(&sim, core_id);
            tick_with(
                &mut sim,
                &[(shooter, aim_at(shooter_pos, bow_hull, BTN_FIRE_LASER))],
            );
            assert!(
                (before - hp(&sim, core_id) - cfg.laser_damage * 0.35).abs() < 1e-3,
                "team {target_team} hull laser should damage unlocked core"
            );

            // 2) Nearest surface: enemy fighter in front of hull absorbs laser instead of hull/core.
            let screen_pos = shooter_pos.lerp(bow_hull, 0.45);
            place(&mut sim, defender, screen_pos);
            place(&mut sim, shooter, shooter_pos);
            sim.state.ships.get_mut(&shooter).unwrap().laser_cd = 0.0;
            let core_before_screen = hp(&sim, core_id);
            let def_before = sim.state.ships[&defender].shield + sim.state.ships[&defender].hull;
            tick_with(
                &mut sim,
                &[(shooter, aim_at(shooter_pos, bow_hull, BTN_FIRE_LASER))],
            );
            assert_eq!(hp(&sim, core_id), core_before_screen);
            assert!(
                sim.state.ships[&defender].shield + sim.state.ships[&defender].hull < def_before
            );
            place(&mut sim, defender, Vec3::new(0.0, 2500.0, 0.0));

            // 3) Ballistic projectile hitting hostile hull damages unlocked core.
            place(&mut sim, shooter, shooter_pos);
            let before_bal = hp(&sim, core_id);
            tick_with(
                &mut sim,
                &[(shooter, aim_at(shooter_pos, bow_hull, BTN_FIRE_BALLISTIC))],
            );
            for _ in 0..40 {
                tick_with(&mut sim, &[]);
                if hp(&sim, core_id) < before_bal {
                    break;
                }
            }
            assert!(
                (before_bal - hp(&sim, core_id) - cfg.ballistic_damage * 0.35).abs() < 1e-3,
                "team {target_team} ballistic hit on hostile hull should damage unlocked core"
            );

            // 4) Missile projectile (non-zero missile_target in carriers mode) hitting hostile
            // hull damages unlocked core; torpedo_ammo = 0 with missile_target = 0 must NOT fire.
            place(&mut sim, shooter, shooter_pos);
            sim.state.ships.get_mut(&shooter).unwrap().torpedo_ammo = 0;
            sim.state.ships.get_mut(&shooter).unwrap().missile_cd = 0.0;
            let before_mis = hp(&sim, core_id);
            let mut mis_shot = aim_at(shooter_pos, bow_hull, BTN_FIRE_MISSILE);
            mis_shot.missile_target = core_id.0;
            tick_with(&mut sim, &[(shooter, mis_shot)]);
            for _ in 0..60 {
                tick_with(&mut sim, &[]);
                if hp(&sim, core_id) < before_mis {
                    break;
                }
            }
            assert!(
                (before_mis - hp(&sim, core_id) - cfg.missile_damage).abs() < 1e-3,
                "team {target_team} missile hit on hostile hull should damage unlocked core"
            );

            // 5) Torpedo locks unlocked core via bow hull contact (center is > 700 m away) & hits.
            place(&mut sim, shooter, shooter_pos);
            sim.state.ships.get_mut(&shooter).unwrap().torpedo_ammo = TORPEDO_MAX_AMMO;
            sim.state
                .ships
                .get_mut(&shooter)
                .unwrap()
                .torpedo_cooldown_timer = 0.0;
            let before_torp = hp(&sim, core_id);
            tick_with(
                &mut sim,
                &[(shooter, aim_at(shooter_pos, bow_hull, BTN_FIRE_MISSILE))],
            );
            assert_eq!(sim.state.assault.torpedoes.len(), 1);
            for _ in 0..150 {
                tick_with(&mut sim, &[]);
                if hp(&sim, core_id) < before_torp {
                    break;
                }
            }
            let torp_dmg = cfg.assault.torpedo.damage;
            assert!(
                (before_torp - hp(&sim, core_id) - torp_dmg).abs() < 1e-3,
                "team {target_team} torpedo on unlocked bow hull should deal {torp_dmg}"
            );

            // 6) Asteroid between shooter and bow hull blocks laser, ballistic, and torpedo lock.
            let mid = shooter_pos.lerp(bow_hull, 0.5);
            let blocked_map = SpaceMap::test_fixture().with_extra_obstacle(crate::Obstacle {
                center: mid.to_array(),
                radius: 40.0,
                is_station: false,
            });
            let mut blocked_cfg = SpaceConfig::test_fixture();
            blocked_cfg.map = Some(std::sync::Arc::new(blocked_map));
            let mut blocked = Sim::<SpaceRules>::new(&MapData::default(), blocked_cfg, 5, 30);
            for (p, name) in [(ALICE, "Alice"), (BOB, "Bob")] {
                blocked.join(p, &JoinData { name: name.into() });
                if let Some(ship) = blocked.state.ships.get_mut(&p) {
                    ship.dock = crate::DockState::default();
                }
            }
            for &id in &outer_subsystems(&blocked, target_team) {
                set_alive(&mut blocked, id, false);
            }
            place(&mut blocked, shooter, shooter_pos);
            let core_blocked = hp(&blocked, core_id);
            tick_with(
                &mut blocked,
                &[(
                    shooter,
                    aim_at(
                        shooter_pos,
                        bow_hull,
                        BTN_FIRE_LASER | BTN_FIRE_BALLISTIC | BTN_FIRE_MISSILE,
                    ),
                )],
            );
            assert!(
                blocked.state.assault.torpedoes.is_empty(),
                "asteroid must block torpedo lock on unlocked core"
            );
            for _ in 0..40 {
                tick_with(&mut blocked, &[]);
            }
            assert_eq!(
                hp(&blocked, core_id),
                core_blocked,
                "asteroid must block laser and ballistic hits on unlocked core"
            );
        }

        // 7) Friendly hull blocks torpedo flight (cannot shoot through friendly carrier hull).
        let mut sim = duel();
        for &id in &outer_subsystems(&sim, TEAM_BASTION) {
            set_alive(&mut sim, id, false);
        }
        let aurora_deck = crate::map::aurora_to_server([0.0, 0.0, 0.0]);
        let start = aurora_deck + Vec3::Y * 220.0;
        let fake_target = TorpedoTarget {
            entity: sim.state.ships[&subsystem(&sim, TEAM_BASTION, KIND_CARRIER_CORE)].entity,
            team: TEAM_BASTION,
            kind: KIND_CARRIER_CORE,
            pos: aurora_deck - Vec3::Y * 220.0,
            los_target: aurora_deck - Vec3::Y * 220.0,
            aim_point: aurora_deck - Vec3::Y * 220.0,
        };
        place(&mut sim, ALICE, start);
        sim.state.ships.get_mut(&ALICE).unwrap().aim_dir = -Vec3::Y;
        let cfg = sim.state.cfg.clone();
        spawn_torpedo(
            &mut sim.state,
            &mut sim.world,
            &cfg,
            ALICE,
            &fake_target,
            None,
        );
        assert_eq!(sim.state.assault.torpedoes.len(), 1);
        for _ in 0..120 {
            tick_with(&mut sim, &[]);
            if sim.state.assault.torpedoes.is_empty() {
                break;
            }
        }
        assert!(
            sim.state.assault.torpedoes.is_empty(),
            "torpedo hitting friendly hull must despawn"
        );
        assert_eq!(
            hp(&sim, subsystem(&sim, TEAM_BASTION, KIND_CARRIER_CORE)),
            2800.0
        );
    }

    #[test]
    fn low_level_side_shot_hits_exposed_upper_subsystem_while_ventral_shot_is_blocked_for_both_carriers()
     {
        let map = SpaceMap::test_fixture();
        for (target_team, shooter) in [(TEAM_AURORA, BOB), (TEAM_BASTION, ALICE)] {
            let mut sim = duel();
            kill_kind(&mut sim, target_team, KIND_SHIELD_GEN);
            let turret_id = subsystem(&sim, target_team, KIND_CARRIER_TURRET);
            let turret_pos = pos_of(&sim, turret_id);
            let turret_up = sim.state.ships[&turret_id].aim_dir.normalize();
            let radius = kind_hit_radius(&sim.state.cfg, KIND_CARRIER_TURRET);

            // Find a clear lateral direction outside the carrier flank at or below sphere center height.
            let aim_target = turret_pos + turret_up * (radius * 0.65);
            let side_dir = [Vec3::X, -Vec3::X, Vec3::Z, -Vec3::Z]
                .into_iter()
                .find(|d| {
                    let candidate = turret_pos + *d * 340.0 - turret_up * 5.0;
                    map.raycast_hulls(candidate.to_array(), aim_target.to_array())
                        .is_none()
                })
                .expect(
                    "at least one lateral side has clear LOS to upper half of subsystem sphere",
                );
            let low_side_origin = turret_pos + side_dir * 340.0 - turret_up * 5.0;
            assert!(
                low_side_origin.y <= turret_pos.y,
                "shooter must be at or below subsystem center Y"
            );

            place(&mut sim, shooter, low_side_origin);
            let before = hp(&sim, turret_id);
            let shot = aim_at(low_side_origin, aim_target, BTN_FIRE_LASER);
            tick_with(&mut sim, &[(shooter, shot)]);
            assert!(
                hp(&sim, turret_id) < before,
                "team {target_team} low/level side shot should hit upper half of subsystem (before={before}, after={})",
                hp(&sim, turret_id)
            );

            // Ventral shot from deep underneath the carrier belly must still be blocked.
            let after_side = hp(&sim, turret_id);
            let ventral_origin = turret_pos - turret_up * 320.0;
            place(&mut sim, shooter, ventral_origin);
            let ventral_shot = aim_at(ventral_origin, turret_pos, BTN_FIRE_LASER);
            tick_with(&mut sim, &[(shooter, ventral_shot)]);
            assert_eq!(
                hp(&sim, turret_id),
                after_side,
                "team {target_team} ventral shot from underneath belly must be blocked"
            );
        }
    }

    #[test]
    fn resupply_is_team_scoped_and_clears_torpedo_cooldown() {
        let mut sim = duel();
        let map = SpaceMap::test_fixture();
        let bastion_bay = Vec3::from(map.carrier_spawn(TEAM_BASTION, 0));
        let aurora_bay0 = Vec3::from(map.carrier_spawn(TEAM_AURORA, 0));
        let aurora_bay1 = Vec3::from(map.carrier_spawn(TEAM_AURORA, 1));
        let aurora_rearm0 = Vec3::from(map.aurora_rearm_point(0));
        let aurora_rearm1 = Vec3::from(map.aurora_rearm_point(1));
        let aurora_divider = crate::map::aurora_to_server([-630.0, -360.0, -19.0]);
        assert!(map.is_in_team_hangar_zone(TEAM_BASTION, bastion_bay));
        assert!(!map.is_in_team_hangar_zone(TEAM_AURORA, bastion_bay));
        assert!(map.is_in_team_hangar_zone(TEAM_AURORA, aurora_bay0));
        assert!(map.is_in_team_hangar_zone(TEAM_AURORA, aurora_bay1));
        assert!(!map.is_in_team_hangar_zone(TEAM_BASTION, aurora_bay0));
        assert!(!map.is_in_team_hangar_zone(TEAM_AURORA, aurora_divider));

        // Aurora ship inside Bastion's bay or at the 80 m divider must NOT resupply.
        let cfg = sim.state.cfg.clone();
        for blocked in [bastion_bay, aurora_divider] {
            let alice = sim.state.ships.get_mut(&ALICE).unwrap();
            alice.torpedo_ammo = 0;
            alice.torpedo_cooldown_timer = TORPEDO_COOLDOWN;
            resupply(alice, blocked, &cfg, &map);
            assert_eq!(
                alice.torpedo_ammo, 0,
                "Aurora must not resupply at {blocked}"
            );
            assert_eq!(alice.torpedo_cooldown_timer, TORPEDO_COOLDOWN);
        }

        // Aurora ship inside either bay or at either mouth rearm point MUST refill ammo & cooldown.
        for allowed in [aurora_bay0, aurora_bay1, aurora_rearm0, aurora_rearm1] {
            let alice = sim.state.ships.get_mut(&ALICE).unwrap();
            alice.torpedo_ammo = 0;
            alice.torpedo_cooldown_timer = TORPEDO_COOLDOWN;
            resupply(alice, allowed, &cfg, &map);
            assert_eq!(alice.torpedo_ammo, TORPEDO_MAX_AMMO, "at {allowed}");
            assert_eq!(alice.torpedo_cooldown_timer, 0.0, "at {allowed}");
        }
    }

    #[test]
    fn laser_hits_exposed_subsystem_from_open_side_and_is_blocked_from_opposite_hull() {
        let mut sim = duel();
        let gen_id = subsystem(&sim, TEAM_BASTION, KIND_SHIELD_GEN);
        let gen_pos = pos_of(&sim, gen_id);
        let gen_up = sim.state.ships[&gen_id].aim_dir;
        // Approach from above/dorsal open side: laser must hit and damage the Shield Gen even if
        // the aim ray continues into the carrier deck right beneath the subsystem mount.
        let open_shooter = gen_pos + gen_up * 260.0;
        place(&mut sim, ALICE, open_shooter);
        let before = hp(&sim, gen_id);
        let shot = aim_at(open_shooter, gen_pos, BTN_FIRE_LASER);
        tick_with(&mut sim, &[(ALICE, shot)]);
        assert!(
            hp(&sim, gen_id) < before,
            "dorsal shot should damage Shield Gen (before={before}, after={})",
            hp(&sim, gen_id)
        );

        // Approach from deep beneath the opposite hull side: hull must occlude the Shield Gen.
        let after_open = hp(&sim, gen_id);
        let occluded_shooter = gen_pos - gen_up * 320.0;
        place(&mut sim, ALICE, occluded_shooter);
        let occluded_shot = aim_at(occluded_shooter, gen_pos, BTN_FIRE_LASER);
        tick_with(&mut sim, &[(ALICE, occluded_shot)]);
        assert_eq!(
            hp(&sim, gen_id),
            after_open,
            "ventral shot through carrier hull must be occluded"
        );
    }

    #[test]
    fn flak_hits_enemies_in_range_but_never_hangar_allies_or_torpedoes() {
        let mut sim = duel();
        let aurora_gen = pos_of(&sim, subsystem(&sim, TEAM_AURORA, KIND_SHIELD_GEN));
        let flak_hits = |evs: &[SpaceEvent], victim| {
            evs.iter()
                .filter(|e| matches!(e, SpaceEvent::Hit { victim: v, .. } if *v == victim))
                .count()
        };
        let run = |sim: &mut Sim<SpaceRules>, victim| {
            (0..120)
                .map(|_| flak_hits(&tick_with(sim, &[]), victim))
                .sum::<usize>()
        };
        place(&mut sim, BOB, aurora_gen + Vec3::Y * 300.0);
        assert!(
            run(&mut sim, BOB) >= 2,
            "enemy inside 960 m takes plasma flak"
        );

        let mut sim = duel();
        place(&mut sim, BOB, aurora_gen + Vec3::Y * 1200.0);
        assert_eq!(run(&mut sim, BOB), 0, "out of range (> 960 m)");

        let mut sim = duel();
        let map = SpaceMap::test_fixture();
        place(&mut sim, BOB, Vec3::from(map.carrier_spawn(TEAM_AURORA, 0)));
        assert_eq!(run(&mut sim, BOB), 0, "hangar is safe");

        let mut sim = duel();
        place(&mut sim, ALICE, aurora_gen + Vec3::Y * 300.0);
        assert_eq!(run(&mut sim, ALICE), 0, "friendly");

        let mut sim = duel();
        place(&mut sim, BOB, aurora_gen + Vec3::Y * 300.0);
        for turret in subsystems(&sim, TEAM_AURORA) {
            if kind_of(&sim, turret) == KIND_CARRIER_TURRET {
                set_alive(&mut sim, turret, false);
            }
        }
        assert_eq!(run(&mut sim, BOB), 0, "no turrets, no flak");

        // A Bastion torpedo crossing Aurora's flak envelope is untouched.
        let mut sim = duel();
        let target = subsystem(&sim, TEAM_AURORA, KIND_SHIELD_GEN);
        let target_pos = pos_of(&sim, target);
        let outward = sim.state.ships[&target].aim_dir.normalize();
        let from = target_pos + outward * 600.0;
        place(&mut sim, BOB, from);
        tick_with(
            &mut sim,
            &[(BOB, aim_at(from, target_pos, BTN_FIRE_MISSILE))],
        );
        let owner = sim.state.assault.torpedoes.values().next().unwrap().owner;
        let torp_hp = sim.state.cfg.assault.torpedo.hp;
        for _ in 0..90 {
            tick_with(&mut sim, &[]);
            assert_eq!(hp(&sim, owner), torp_hp);
        }
    }

    #[test]
    fn flak_requires_per_turret_range_hemisphere_hull_los_and_jinking_evades_bolts() {
        let mut sim = duel();
        let turrets: Vec<PlayerId> = subsystems(&sim, TEAM_BASTION)
            .into_iter()
            .filter(|&id| kind_of(&sim, id) == KIND_CARRIER_TURRET)
            .collect();
        assert_eq!(turrets.len(), 12);
        let dorsal: Vec<PlayerId> = turrets
            .iter()
            .copied()
            .filter(|&id| sim.state.ships[&id].aim_dir.y > 0.5)
            .collect();
        let ventral: Vec<PlayerId> = turrets
            .iter()
            .copied()
            .filter(|&id| sim.state.ships[&id].aim_dir.y < -0.5)
            .collect();
        assert_eq!(dorsal.len(), 4);
        assert_eq!(ventral.len(), 2);

        let count_hits = |sim: &mut Sim<SpaceRules>,
                          ticks: usize,
                          mut input_fn: Box<dyn FnMut(usize) -> SpaceInput>|
         -> usize {
            let mut hits = 0;
            for t in 0..ticks {
                let inp = input_fn(t);
                let evs = tick_with(sim, &[(ALICE, inp)]);
                hits += evs
                    .iter()
                    .filter(|e| matches!(e, SpaceEvent::Hit { victim, .. } if *victim == ALICE))
                    .count();
                if let Some(ship) = sim.state.ships.get_mut(&ALICE) {
                    ship.alive = true;
                    ship.hull = sim.state.cfg.max_hull;
                    ship.set_full_shields(sim.state.cfg.max_shield);
                }
            }
            hits
        };

        // 1. Ventral below keel is now covered by the 2 ventral turrets.
        let v_mid = (pos_of(&sim, ventral[0]) + pos_of(&sim, ventral[1])) * 0.5;
        let ventral_pos = v_mid - Vec3::Y * 320.0;
        place(&mut sim, ALICE, ventral_pos);
        let ventral_hits = count_hits(&mut sim, 120, Box::new(|_| SpaceInput::default()));
        assert!(
            ventral_hits >= 2,
            "ventral fighter must take plasma flak, got {ventral_hits}"
        );

        // 2. Hull-occluded position: place Alice on the ventral side with only dorsal turrets alive.
        let mut sim = duel();
        for &tid in &turrets {
            if !dorsal.contains(&tid) {
                set_alive(&mut sim, tid, false);
            }
        }
        place(&mut sim, ALICE, ventral_pos);
        let occ_hits = count_hits(&mut sim, 90, Box::new(|_| SpaceInput::default()));
        assert_eq!(
            occ_hits, 0,
            "dorsal turrets cannot fire through carrier hull"
        );

        // 3. Straight-flying fighter at range gets hit; hard-jinking fighter takes far fewer hits.
        let d_mid = (pos_of(&sim, dorsal[0]) + pos_of(&sim, dorsal[1])) * 0.5;
        let start_pos = d_mid + Vec3::Y * 520.0 - Vec3::X * 260.0;

        let mut straight_sim = duel();
        place(&mut straight_sim, ALICE, start_pos);
        straight_sim
            .world
            .get_mut(straight_sim.state.ships[&ALICE].entity)
            .unwrap()
            .velocity = Vec3::new(80.0, 0.0, 0.0);
        let straight_hits = count_hits(
            &mut straight_sim,
            150,
            Box::new(|_| SpaceInput {
                thrust_x: 127,
                ..SpaceInput::default()
            }),
        );

        let mut jink_sim = duel();
        place(&mut jink_sim, ALICE, start_pos);
        let jink_hits = count_hits(
            &mut jink_sim,
            150,
            Box::new(|t| {
                let sign = if (t / 12).is_multiple_of(2) {
                    127
                } else {
                    -127
                };
                SpaceInput {
                    thrust_x: 64,
                    thrust_y: sign,
                    thrust_z: sign,
                    buttons: crate::BTN_BOOST,
                    ..SpaceInput::default()
                }
            }),
        );
        assert!(
            straight_hits >= 3,
            "straight-flying fighter at 520 m should be hit repeatedly, got {straight_hits}"
        );
        assert!(
            jink_hits < straight_hits,
            "jinking fighter ({jink_hits}) should take fewer hits than straight ({straight_hits})"
        );
    }

    #[test]
    fn torpedo_is_synthetic_owned_damages_shootable_and_reloads() {
        let mut sim = duel();
        let (target, _) = fire_torpedo_at(&mut sim, KIND_SHIELD_GEN);
        assert_eq!(sim.state.ships[&ALICE].torpedo_ammo, TORPEDO_MAX_AMMO - 1);
        assert_eq!(
            sim.state.ships[&ALICE].torpedo_cooldown_timer,
            TORPEDO_COOLDOWN
        );
        let (&entity, flight) = sim.state.assault.torpedoes.iter().next().unwrap();
        assert!(
            flight.owner.0 >= TORPEDO_ID_BASE && flight.owner != ALICE && flight.shooter == ALICE
        );
        assert_eq!(sim.world.get(entity).unwrap().owner, Some(flight.owner));
        assert_eq!(kind_of(&sim, flight.owner), KIND_TORPEDO);
        for _ in 0..300 {
            tick_with(&mut sim, &[]);
        }
        assert_eq!(
            hp(&sim, target),
            600.0 - sim.state.cfg.assault.torpedo.damage
        );
        assert!(sim.state.ships[&target].alive);
        assert!(sim.state.assault.torpedoes.is_empty() && sim.world.get(entity).is_none());

        for button in [BTN_FIRE_LASER, BTN_FIRE_MISSILE] {
            let mut sim = duel();
            let (target, _) = fire_torpedo_at(&mut sim, KIND_SHIELD_GEN);
            let (&entity, flight) = sim.state.assault.torpedoes.iter().next().unwrap();
            let torpedo = flight.owner;
            for _ in 0..4 {
                tick_with(&mut sim, &[]);
            }
            place(&mut sim, ALICE, Vec3::new(2500.0, 0.0, 0.0)); // keep the shooter out of Bob's lock cone
            let ahead = pos_of(&sim, torpedo);
            let outward = sim.state.ships[&target].aim_dir.normalize();
            let gunner = ahead - outward * 100.0; // dead ahead, so a straight missile closes the gap
            place(&mut sim, BOB, gunner);
            for _ in 0..40 {
                let mut shot = aim_at(gunner, pos_of(&sim, torpedo), button);
                if button == BTN_FIRE_MISSILE {
                    shot.missile_target = torpedo.0;
                }
                tick_with(&mut sim, &[(BOB, shot)]);
                if sim.world.get(entity).is_none() {
                    break;
                }
            }
            assert!(sim.world.get(entity).is_none(), "shot down with {button}");
            assert!(!sim.state.assault.torpedoes.contains_key(&entity));
            assert!(!sim.state.ships.contains_key(&torpedo));
            assert_eq!(hp(&sim, target), 600.0);
        }

        let mut sim = duel();
        let map = SpaceMap::test_fixture();
        sim.state.ships.get_mut(&ALICE).unwrap().torpedo_ammo = 0;
        let home = Vec3::from(map.carrier_spawn(TEAM_AURORA, 0));
        place(&mut sim, ALICE, home + Vec3::new(0.0, 0.0, 100.0));
        tick_with(&mut sim, &[]);
        assert_eq!(sim.state.ships[&ALICE].torpedo_ammo, TORPEDO_MAX_AMMO);
    }

    #[test]
    fn torpedo_launches_along_velocity_when_within_60_deg_else_aim_dir() {
        // Case 1: velocity > 10 m/s and within 60 deg of aim_dir -> launches along velocity dir.
        let mut sim = duel();
        kill_kind(&mut sim, TEAM_BASTION, KIND_SHIELD_GEN);
        let target = subsystem(&sim, TEAM_BASTION, KIND_CARRIER_TURRET);
        let target_pos = pos_of(&sim, target);
        let from = target_pos + Vec3::Y * 600.0;
        place(&mut sim, ALICE, from);
        // Aim straight down (-Y); fly at ~30 deg off -Y with speed 160 m/s.
        let vel_dir = Vec3::new(0.5, -(0.75_f32).sqrt(), 0.0).normalize();
        let ship_ent = sim.state.ships[&ALICE].entity;
        sim.world.get_mut(ship_ent).unwrap().velocity = vel_dir * 160.0;
        tick_with(
            &mut sim,
            &[(ALICE, aim_at(from, target_pos, BTN_FIRE_MISSILE))],
        );
        let (&ent, flight) = sim.state.assault.torpedoes.iter().next().unwrap();
        let launched_vel = sim.world.get(ent).unwrap().velocity;
        assert!(
            launched_vel.normalize().dot(vel_dir) > 0.90,
            "expected torpedo to launch near shooter vel_dir {vel_dir:?}, got {:?}",
            launched_vel.normalize()
        );
        assert!(
            flight.speed >= sim.state.cfg.assault.torpedo.speed,
            "launch speed must be at least torpedo.speed"
        );

        // Case 2: velocity > 10 m/s but > 60 deg from aim_dir -> launches along aim_dir.
        let mut sim = duel();
        kill_kind(&mut sim, TEAM_BASTION, KIND_SHIELD_GEN);
        let target = subsystem(&sim, TEAM_BASTION, KIND_CARRIER_TURRET);
        let target_pos = pos_of(&sim, target);
        let from = target_pos + Vec3::Y * 600.0;
        place(&mut sim, ALICE, from);
        let ship_ent = sim.state.ships[&ALICE].entity;
        sim.world.get_mut(ship_ent).unwrap().velocity = Vec3::new(100.0, 0.0, 0.0); // 90 deg from -Y
        tick_with(
            &mut sim,
            &[(ALICE, aim_at(from, target_pos, BTN_FIRE_MISSILE))],
        );
        let (&ent, _) = sim.state.assault.torpedoes.iter().next().unwrap();
        let launched_dir = sim.world.get(ent).unwrap().velocity.normalize();
        let aim_dir = (target_pos - from).normalize();
        assert!(
            launched_dir.dot(aim_dir) > 0.90,
            "expected torpedo to launch near aim_dir {aim_dir:?}, got {launched_dir:?}"
        );
    }

    #[test]
    fn match_clock_tiebreak_and_in_place_reset() {
        let mut sim = duel();
        let ids: Vec<_> = [TEAM_AURORA, TEAM_BASTION]
            .iter()
            .flat_map(|&t| subsystems(&sim, t))
            .collect();
        let entities: Vec<_> = ids.iter().map(|id| sim.state.ships[id].entity).collect();
        let core = |sim: &Sim<SpaceRules>, team| subsystem(sim, team, KIND_CARRIER_CORE);
        let wire = |sim: &Sim<SpaceRules>, id: PlayerId| {
            let mut w = FieldWriter::default();
            SpaceRules::write_entity(&sim.state, &sim.world, sim.state.ships[&id].entity, &mut w);
            read_entity(&mut FieldReader::new(w.as_bytes())).unwrap()
        };
        for _ in 0..30 {
            tick_with(&mut sim, &[]);
        }
        let aurora_core = core(&sim, TEAM_AURORA);
        let fields = wire(&sim, aurora_core);
        assert!((fields.shield - 539.0).abs() < 1e-3, "{}", fields.shield);
        assert_eq!(sim.state.ships[&aurora_core].shield, 0.0);

        // Timeout: Aurora's core is healthier, so Bastion loses and the round freezes for 8 s.
        sim.state.assault.remaining_match_secs = 0.01;
        let bastion_core = core(&sim, TEAM_BASTION);
        sim.state.ships.get_mut(&bastion_core).unwrap().hull -= 100.0;
        tick_with(&mut sim, &[]);
        assert!(!sim.state.ships[&bastion_core].alive && sim.state.ships[&aurora_core].alive);
        assert!(sim.state.assault.frozen());
        let (turret, mut events) = (
            subsystem(&sim, TEAM_BASTION, KIND_CARRIER_TURRET),
            Vec::new(),
        );
        hit_static(
            &mut sim.state.ships,
            true,
            &sim.state.cfg.clone(),
            ALICE,
            turret,
            Strike::Torpedo,
            &mut events,
        );
        assert_eq!(hp(&sim, turret), 350.0, "frozen");
        let frozen_ticks = unfreeze(&mut sim);
        assert!((238..=241).contains(&frozen_ticks), "{frozen_ticks}");
        assert_eq!(sim.state.assault.remaining_match_secs, MATCH_SECS);
        assert!(ids.iter().all(|id| sim.state.ships[id].alive
            && hp(&sim, *id) == kind_max_hp(&sim.state.cfg, kind_of(&sim, *id))));
        assert_eq!(
            ids.iter()
                .map(|id| sim.state.ships[id].entity)
                .collect::<Vec<_>>(),
            entities
        );

        // Exact tie (core and outer subsystems) is a draw; both cores fall and torpedoes are cleared.
        assert_eq!(
            sim.state.ships[&ALICE].dock.phase,
            crate::DockPhase::Landed,
            "round reset returns human pilots to their hangar pad"
        );
        sim.state.ships.get_mut(&ALICE).unwrap().dock = crate::DockState::default();
        fire_torpedo_at(&mut sim, KIND_SHIELD_GEN);
        assert_eq!(sim.state.assault.torpedoes.len(), 1);
        sim.state.assault.remaining_match_secs = 0.01;
        tick_with(&mut sim, &[]);
        assert!(!sim.state.ships[&aurora_core].alive && !sim.state.ships[&bastion_core].alive);
        unfreeze(&mut sim);
        assert!(
            sim.state.assault.torpedoes.is_empty()
                && sim.state.ships.values().all(|s| s.kind != KIND_TORPEDO)
        );
        assert_eq!(sim.state.ships[&ALICE].torpedo_ammo, TORPEDO_MAX_AMMO);
        assert!(sim.state.ships[&aurora_core].alive && sim.state.ships[&bastion_core].alive);

        // Timeout tie-break includes engine HP when both cores are undamaged.
        let bastion_engine = subsystem(&sim, TEAM_BASTION, KIND_CARRIER_ENGINE);
        sim.state.ships.get_mut(&bastion_engine).unwrap().hull -= 50.0;
        sim.state.assault.remaining_match_secs = 0.01;
        tick_with(&mut sim, &[]);
        assert!(!sim.state.ships[&bastion_core].alive && sim.state.ships[&aurora_core].alive);
        unfreeze(&mut sim);
        assert!(sim.state.ships[&bastion_core].alive && hp(&sim, bastion_engine) == 500.0);
    }

    fn steer(map: &SpaceMap, from: Vec3, to: Vec3, team: u8) -> SpaceInput {
        let mut dir = (to - from).normalize_or_zero();
        if map.is_in_hangar_zone(from.to_array()) {
            dir = Vec3::from(map.launch_direction(team));
        } else if let Some(hit) = map.sweep_hulls(from, from + dir * 80.0, 10.0) {
            dir = (dir + hit.normal * 2.0).normalize();
        }
        let scale = ((to - from).length() / 80.0).min(1.0) * 127.0;
        SpaceInput {
            thrust_x: (dir.x * scale) as i8,
            thrust_y: (dir.y * scale) as i8,
            thrust_z: (-dir.z * scale) as i8,
            ..SpaceInput::default()
        }
    }

    /// Bombers run torpedoes at the weakest enemy subsystem and resupply at home;
    /// fighters guard their own carrier and hunt torpedoes and raiders that come close.
    fn pilot(
        sim: &Sim<SpaceRules>,
        map: &SpaceMap,
        tick: u32,
        p: PlayerId,
        home: &BTreeMap<u8, Vec3>,
    ) -> SpaceInput {
        let (ship, pos) = (&sim.state.ships[&p], pos_of(sim, p));
        let team = ship.team;
        let foe = |s: &Ship| s.alive && s.team != team && s.team != 0;
        let mut input = steer(map, pos, home[&team], team);
        if !ship.alive {
            return input;
        }
        if ship.kind == KIND_BOMBER {
            if ship.torpedo_ammo == 0 {
                return SpaceInput::default();
            }
            let targets = vulnerable_targets(&sim.state, &sim.world);
            let nearest = targets.iter().rfind(|t| {
                t.team != team
                    && t.pos.distance(pos) <= 640.0
                    && (t.kind == KIND_CARRIER_CORE
                        || map
                            .raycast_hulls(pos.to_array(), t.los_target.to_array())
                            .is_none())
            });
            if let Some(t) = nearest {
                let to_t = (t.pos - pos).normalize_or_zero();
                // Fly a moving/jinking run perpendicular to the target to evade plasma flak.
                let side = to_t.cross(Vec3::Y).normalize_or_zero();
                let side = if side.length_squared() > 0.1 {
                    side
                } else {
                    Vec3::X
                };
                let jink = if ((tick / 15) + p.0).is_multiple_of(2) {
                    1.0
                } else {
                    -1.0
                };
                let move_dir = (side * jink + Vec3::Y * (0.3 * jink)).normalize();
                input = SpaceInput {
                    thrust_x: (move_dir.x * 127.0) as i8,
                    thrust_y: (move_dir.y * 127.0) as i8,
                    thrust_z: (-move_dir.z * 127.0) as i8,
                    ..SpaceInput::default()
                };
                let aim = aim_at(pos, t.pos, 0);
                input.aim_oct_x = aim.aim_oct_x;
                input.aim_oct_y = aim.aim_oct_y;
                input.buttons |= BTN_FIRE_LASER;
                if pick_torpedo_target(&targets, &sim.state.cfg, map, team, pos, to_t).is_some() {
                    input.buttons |= BTN_FIRE_MISSILE;
                }
            }
            return input;
        }
        let guard = home[&team] * 0.0
            + pos_of(sim, subsystem(sim, team, KIND_CARRIER_CORE))
            + Vec3::Y * 260.0;
        let prey = sim
            .state
            .ships
            .iter()
            .filter(|(_, s)| foe(s) && s.kind != KIND_CARRIER_CORE && !is_subsystem(s.kind))
            .filter_map(|(&pid, s)| Some((pid, sim.world.get(s.entity)?.position)))
            .filter(|(_, at)| at.distance(guard) < GUARD_RADIUS)
            .min_by(|a, b| a.1.distance(pos).total_cmp(&b.1.distance(pos)));
        input = steer(map, pos, guard, team);
        if let Some((prey_id, at)) = prey {
            input = steer(map, pos, at, team);
            let aim = aim_at(pos, at, 0);
            input.aim_oct_x = aim.aim_oct_x;
            input.aim_oct_y = aim.aim_oct_y;
            if at.distance(pos) < 350.0 {
                input.buttons |= BTN_FIRE_LASER | BTN_FIRE_MISSILE;
                input.missile_target = prey_id.0;
            }
        }
        input
    }

    /// Sorties are abstracted: a bomber out of torpedoes reappears at its carrier after a
    /// turnaround, and an armed one is placed on a torpedo run 620 m off its target's outward face.
    fn stage_bombers(
        sim: &mut Sim<SpaceRules>,
        map: &SpaceMap,
        tick: u32,
        home: &BTreeMap<u8, Vec3>,
    ) {
        const TURNAROUND_TICKS: u32 = 2100;
        for p in (1..=8).map(PlayerId) {
            let ship = &sim.state.ships[&p];
            if ship.kind != KIND_BOMBER || !ship.alive {
                continue;
            }
            let (team, ammo) = (ship.team, ship.torpedo_ammo);
            if ammo == 0 && tick.is_multiple_of(TURNAROUND_TICKS) {
                place(sim, p, home[&team]);
            } else if ammo > 0 {
                let pos = pos_of(sim, p);
                let targets = vulnerable_targets(&sim.state, &sim.world);
                if let Some(t) = targets.iter().rfind(|t| t.team != team) {
                    let blocked = t.kind != KIND_CARRIER_CORE
                        && map
                            .raycast_hulls(pos.to_array(), t.los_target.to_array())
                            .is_some();
                    if t.pos.distance(pos) > 640.0 || blocked {
                        let outward = sim
                            .state
                            .ships
                            .values()
                            .find(|s| s.entity == t.entity)
                            .map_or(Vec3::Y, |s| s.aim_dir.normalize_or_zero());
                        place(sim, p, t.pos + outward * 620.0);
                    }
                }
            }
        }
    }

    const GUARD_RADIUS: f32 = 450.0;

    #[test]
    fn four_v_four_assault_breaks_a_carrier_in_four_to_nine_minutes() {
        let mut sim =
            Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::test_fixture(), 11, 30);
        let map = SpaceMap::test_fixture();
        for p in 1..=8 {
            sim.join(
                PlayerId(p),
                &JoinData {
                    name: format!("P{p}"),
                },
            );
        }
        for p in 1..=8u32 {
            sim.state.ships.get_mut(&PlayerId(p)).unwrap().kind = if p <= 4 {
                KIND_BOMBER
            } else {
                crate::KIND_FIGHTER
            };
        }
        let home = BTreeMap::from([
            (TEAM_AURORA, Vec3::from(map.carrier_spawn(TEAM_AURORA, 0))),
            (TEAM_BASTION, Vec3::from(map.carrier_spawn(TEAM_BASTION, 0))),
        ]);
        let cores: Vec<_> = [TEAM_AURORA, TEAM_BASTION]
            .iter()
            .map(|&t| subsystem(&sim, t, KIND_CARRIER_CORE))
            .collect();
        let mut fallen_at = None;
        for tick in 1..=16_200u32 {
            stage_bombers(&mut sim, &map, tick, &home);
            let inputs: Vec<_> = (1..=8)
                .map(|p| {
                    let id = PlayerId(p);
                    // Pilots respawn landed: release throttle for a tick so the next press launches.
                    let landed = sim.state.ships[&id].dock.phase == crate::DockPhase::Landed;
                    let input = if landed && tick % 2 == 0 {
                        SpaceInput::default()
                    } else {
                        pilot(&sim, &map, tick, id, &home)
                    };
                    (id, input)
                })
                .collect();
            tick_with(&mut sim, &inputs);
            if cores.iter().any(|&c| !sim.state.ships[&c].alive) {
                fallen_at = Some(tick);
                break;
            }
        }
        let fallen_at = fallen_at.expect("a carrier must fall before the clock runs out");
        assert!(
            (3000..=16_200).contains(&fallen_at),
            "core fell at tick {fallen_at}"
        );
        assert!(
            sim.state.assault.remaining_match_secs > 0.0,
            "must be a kill, not a timeout"
        );
    }

    #[test]
    fn turret_coverage_reaches_all_five_directions_for_both_carriers() {
        let map = SpaceMap::test_fixture();
        for (hull, to_server, stern_x) in [
            (
                carriers::Hull::Aurora,
                crate::map::aurora_to_server as fn([f32; 3]) -> Vec3,
                -1380.0_f32,
            ),
            (
                carriers::Hull::Bastion,
                crate::map::bastion_to_server as fn([f32; 3]) -> Vec3,
                -1460.0_f32,
            ),
        ] {
            let anchors = map.subsystem_anchors(hull);
            let turrets = &anchors[carriers::ANCHOR_TURRETS];
            // Up, down, port, starboard are 800 m from carrier origin; aft is 800 m aft of the
            // stern transom (since carrier length extends to x ≈ -1380..-1460).
            let probes = [
                ("up", to_server([0.0, 0.0, 800.0])),
                ("down", to_server([0.0, 0.0, -800.0])),
                ("port", to_server([0.0, -800.0, 0.0])),
                ("starboard", to_server([0.0, 800.0, 0.0])),
                ("aft", to_server([stern_x - 800.0, 0.0, 0.0])),
            ];
            let flak = SpaceConfig::test_fixture().assault.flak;
            for (label, probe) in probes {
                let hitters = turrets
                    .iter()
                    .filter(|&&(pos, normal)| turret_can_hit_flak(&flak, &map, pos, normal, probe))
                    .count();
                assert!(
                    hitters >= 2,
                    "{hull:?} {label} probe {probe:?} only covered by {hitters} turrets (expected >= 2)"
                );
            }
        }
    }

    #[test]
    fn shield_generators_have_reachable_attack_positions_under_low_flak() {
        let flak = SpaceConfig::test_fixture().assault.flak;
        let map = SpaceMap::test_fixture();
        for hull in [carriers::Hull::Aurora, carriers::Hull::Bastion] {
            let anchors = map.subsystem_anchors(hull);
            let turrets = &anchors[carriers::ANCHOR_TURRETS];
            for (i, &(gen_pos, gen_n)) in anchors[carriers::ANCHOR_SHIELDS].iter().enumerate() {
                let up = Vec3::Y;
                let fwd = gen_n.cross(up).normalize();
                let mut found = false;
                for dist in [350.0_f32, 500.0, 650.0] {
                    for (ax, ay) in [
                        (0.0_f32, 0.0_f32),
                        (0.35, 0.0),
                        (-0.35, 0.0),
                        (0.0, 0.35),
                        (0.0, -0.35),
                    ] {
                        let dir = (gen_n + fwd * ax + up * ay).normalize();
                        let pos = gen_pos + dir * dist;
                        if map
                            .raycast_hulls(pos.to_array(), gen_pos.to_array())
                            .is_some()
                        {
                            continue;
                        }
                        let hitters = turrets
                            .iter()
                            .filter(|&&(tpos, tn)| turret_can_hit_flak(&flak, &map, tpos, tn, pos))
                            .count();
                        if hitters <= 3 {
                            found = true;
                            break;
                        }
                    }
                    if found {
                        break;
                    }
                }
                assert!(
                    found,
                    "{hull:?} shield gen {i} has no attack position 300-700 m out with <= 3 turrets"
                );
            }
        }
    }

    #[test]
    fn turret_engagement_cap_limits_simultaneous_fire_per_target() {
        let mut sim = duel();
        let map = SpaceMap::test_fixture();
        let flak = sim.state.cfg.assault.flak.clone();
        let max_per_target = flak.max_per_target as usize;
        let turrets = subsystems_of_kind(&sim, TEAM_AURORA, KIND_CARRIER_TURRET);
        // Elevated starboard position above Aurora mid-deck where all 4 dorsal + 2 starboard
        // flank turrets (6 total) have clear LOS (> max_per_target).
        let probe = crate::map::aurora_to_server([200.0, 500.0, 450.0]);
        let los_count = turrets
            .iter()
            .filter(|&&id| {
                turret_can_hit_flak(
                    &flak,
                    &map,
                    pos_of(&sim, id),
                    sim.state.ships[&id].aim_dir,
                    probe,
                )
            })
            .count();
        assert!(
            los_count > max_per_target,
            "test setup needs > {max_per_target} turrets with LOS, got {los_count}"
        );

        place(&mut sim, BOB, probe);
        // Let turrets slew onto Bob for 3 s, then observe one volley window (< flak.cooldown).
        for _ in 0..90 {
            place(&mut sim, BOB, probe);
            tick_with(&mut sim, &[]);
            if let Some(ship) = sim.state.ships.get_mut(&BOB) {
                ship.alive = true;
                ship.hull = sim.state.cfg.max_hull;
                ship.set_full_shields(sim.state.cfg.max_shield);
            }
        }
        let mut max_engaged_tick = 0usize;
        let mut distinct_shooters = std::collections::BTreeSet::new();
        let mut seen_bolts = std::collections::BTreeSet::new();
        let volley_ticks = ((flak.cooldown * 30.0).floor() as usize).saturating_sub(1);
        for _ in 0..volley_ticks {
            place(&mut sim, BOB, probe);
            tick_with(&mut sim, &[]);
            let engaged_now = sim
                .state
                .assault
                .turrets
                .values()
                .filter(|ts| ts.target == Some(BOB))
                .count();
            max_engaged_tick = max_engaged_tick.max(engaged_now);
            for (&bolt_id, bolt) in &sim.state.assault.bolts {
                if seen_bolts.insert(bolt_id) && bolt.team == TEAM_AURORA {
                    distinct_shooters.insert(bolt.turret);
                }
            }
            if let Some(ship) = sim.state.ships.get_mut(&BOB) {
                ship.alive = true;
                ship.hull = sim.state.cfg.max_hull;
                ship.set_full_shields(sim.state.cfg.max_shield);
            }
        }
        assert!(
            max_engaged_tick <= max_per_target,
            "at most {max_per_target} turrets may engage Bob at once, saw {max_engaged_tick}"
        );
        assert!(
            !distinct_shooters.is_empty() && distinct_shooters.len() <= max_per_target,
            "at most {max_per_target} turrets may fire per volley window, saw {}",
            distinct_shooters.len()
        );
    }

    #[test]
    fn jinking_fighter_evades_majority_of_flak_compared_to_straight_flight() {
        // Measure bolt hit fraction at ~600 m above Bastion's dorsal deck:
        // straight flight at 130 m/s vs jinking (lateral direction reversal every ~1 s, ~0.5 g).
        let run = |jink: bool| -> (usize, usize) {
            let mut sim = duel();
            let start = crate::map::bastion_to_server([-300.0, 0.0, 700.0]);
            let fwd_axis = (crate::map::bastion_to_server([300.0, 0.0, 700.0]) - start).normalize();
            let lat_axis = Vec3::Y.cross(fwd_axis).normalize();
            place(&mut sim, ALICE, start);

            let mut seen_bolts = std::collections::BTreeSet::new();
            let mut hits = 0usize;
            // Symmetric lateral jink: starts at -12.5 m/s and reverses at ±25 m/s^2 (~20% of
            // fighter thrust_accel) every 1 s so lateral velocity oscillates cleanly across 0.
            let mut lat_vel = if jink { -12.5_f32 } else { 0.0_f32 };
            let dt = 1.0 / 30.0;
            // Warm up turret slew for 45 ticks, then measure over 180 ticks (6 s) + 30 drain ticks.
            for t in 0..255usize {
                let measuring = (45..225).contains(&t);
                if jink {
                    let sign = if ((t / 30) % 2) == 0 { 1.0 } else { -1.0 };
                    lat_vel = (lat_vel + sign * 25.0 * dt).clamp(-25.0, 25.0);
                }
                let vel = fwd_axis * 130.0 + lat_axis * lat_vel;
                let e = sim.world.get_mut(sim.state.ships[&ALICE].entity).unwrap();
                e.velocity = vel;
                if t == 45 {
                    e.position = start;
                }
                let evs = tick_with(&mut sim, &[]);
                if measuring {
                    for (&bid, bolt) in &sim.state.assault.bolts {
                        if bolt.team == TEAM_BASTION {
                            seen_bolts.insert(bid);
                        }
                    }
                }
                if t >= 45 {
                    hits += evs
                        .iter()
                        .filter(|e| matches!(e, SpaceEvent::Hit { victim, .. } if *victim == ALICE))
                        .count();
                }
                if let Some(ship) = sim.state.ships.get_mut(&ALICE) {
                    ship.alive = true;
                    ship.hull = sim.state.cfg.max_hull;
                    ship.set_full_shields(sim.state.cfg.max_shield);
                }
            }
            (hits, seen_bolts.len())
        };

        let (straight_hits, straight_bolts) = run(false);
        let (jink_hits, jink_bolts) = run(true);
        assert!(
            straight_bolts >= 10,
            "too few straight bolts: {straight_bolts}"
        );
        assert!(jink_bolts >= 10, "too few jink bolts: {jink_bolts}");
        let straight_frac = straight_hits as f32 / straight_bolts as f32;
        let jink_frac = jink_hits as f32 / jink_bolts as f32;
        eprintln!(
            "flak_jink_metrics: straight={straight_hits}/{straight_bolts} ({:.1}%), jink={jink_hits}/{jink_bolts} ({:.1}%)",
            straight_frac * 100.0,
            jink_frac * 100.0
        );
        assert!(
            straight_frac > jink_frac + 0.15,
            "straight hit fraction ({straight_frac:.2}) must clearly exceed jinking ({jink_frac:.2})"
        );
        assert!(
            jink_frac <= 0.40,
            "jinking hit fraction ({jink_frac:.2}) must be <= 0.40"
        );
    }

    #[test]
    fn assault_config_overrides_core_hp_and_match_timer() {
        let mut cfg = SpaceConfig::test_fixture();
        cfg.assault.subsystems.core.hp = 4200.0;
        cfg.assault.match_secs = 180.0;
        let sim = Sim::<SpaceRules>::new(&MapData::default(), cfg, 1, 30);
        let core = subsystem(&sim, TEAM_BASTION, KIND_CARRIER_CORE);
        assert_eq!(hp(&sim, core), 4200.0);
        assert_eq!(kind_max_hp(&sim.state.cfg, KIND_CARRIER_CORE), 4200.0);
        assert_eq!(sim.state.assault.remaining_match_secs, 180.0);
    }

    #[test]
    fn resupply_zone_refills_missile_ammo_without_resetting_cooldown() {
        let mut sim = duel();
        let map = SpaceMap::test_fixture();
        let spawn = Vec3::from(map.carrier_spawn(TEAM_AURORA, 0));
        let bob_pos = spawn + Vec3::X * 200.0;
        place(&mut sim, ALICE, spawn);
        place(&mut sim, BOB, bob_pos);
        // Aim Alice directly at Bob and hold BTN_FIRE_MISSILE for 60 ticks while in resupply zone.
        let mut fire = aim_at(spawn, bob_pos, BTN_FIRE_MISSILE);
        fire.missile_target = BOB.0;
        let dt = 1.0_f32 / 30.0;
        let max_expected = ((60.0 * dt) / sim.state.cfg.missile_cooldown).ceil() as usize;
        let mut fired = 0usize;
        for _ in 0..60 {
            place(&mut sim, ALICE, spawn);
            place(&mut sim, BOB, bob_pos);
            if let Some(ship) = sim.state.ships.get_mut(&BOB) {
                ship.alive = true;
                ship.hull = sim.state.cfg.max_hull;
                ship.set_full_shields(sim.state.cfg.max_shield);
            }
            let evs = tick_with(&mut sim, &[(ALICE, fire)]);
            fired += evs
                .iter()
                .filter(|e| {
                    matches!(
                        e,
                        SpaceEvent::WeaponFired {
                            shooter,
                            weapon: WeaponKind::Missile,
                        } if *shooter == ALICE
                    )
                })
                .count();
        }
        assert!(fired >= 1, "expected at least one missile to fire");
        assert!(
            fired <= max_expected,
            "resupply must not reset missile_cd: fired {fired} missiles in 60 ticks (max {max_expected})"
        );
        assert_eq!(
            sim.state.ships[&ALICE].missile_ammo,
            sim.state.cfg.assault.missile_ammo
        );
    }

    #[test]
    fn carriers_missiles_are_finite_independent_of_cannon_and_refill_on_resupply_and_respawn() {
        let mut sim = duel();
        let max_ammo = sim.state.cfg.assault.missile_ammo;
        assert_eq!(max_ammo, MISSILE_MAX_AMMO);
        assert_eq!(sim.state.ships[&ALICE].missile_ammo, max_ammo);

        let open = Vec3::new(0.0, 2000.0, 0.0);
        let bob_pos = open + Vec3::X * 200.0;
        place(&mut sim, ALICE, open);
        place(&mut sim, BOB, bob_pos);

        // No silent unguided-missile fallback when missile_target == 0 and torpedo cannot fire.
        sim.state.ships.get_mut(&ALICE).unwrap().torpedo_ammo = 0;
        let unguided = aim_at(open, bob_pos, BTN_FIRE_MISSILE);
        let evs = tick_with(&mut sim, &[(ALICE, unguided)]);
        assert!(
            !evs.iter().any(|e| matches!(
                e,
                SpaceEvent::WeaponFired {
                    shooter,
                    weapon: WeaponKind::Missile,
                } if *shooter == ALICE
            )),
            "missile_target == 0 must not fall back to unguided homing missile in carriers mode"
        );
        assert_eq!(sim.state.ships[&ALICE].missile_ammo, max_ammo);

        // Fire all missile_ammo shots while cannon magazine is empty and mid-reload.
        let mut fire = aim_at(open, bob_pos, BTN_FIRE_MISSILE);
        fire.missile_target = BOB.0;
        for shot in 0..max_ammo {
            {
                let alice = sim.state.ships.get_mut(&ALICE).unwrap();
                alice.ammo = 0;
                alice.reload_timer = 5.0;
                alice.missile_cd = 0.0;
            }
            place(&mut sim, ALICE, open);
            place(&mut sim, BOB, bob_pos);
            let evs = tick_with(&mut sim, &[(ALICE, fire)]);
            assert!(
                evs.iter().any(|e| matches!(
                    e,
                    SpaceEvent::WeaponFired {
                        shooter,
                        weapon: WeaponKind::Missile,
                    } if *shooter == ALICE
                )),
                "shot {} should fire independently of ballistic ammo/reload",
                shot + 1
            );
            assert_eq!(sim.state.ships[&ALICE].missile_ammo, max_ammo - shot - 1);
        }

        // Next shot must be blocked with missile_ammo == 0.
        sim.state.ships.get_mut(&ALICE).unwrap().missile_cd = 0.0;
        let evs = tick_with(&mut sim, &[(ALICE, fire)]);
        assert!(
            !evs.iter().any(|e| matches!(
                e,
                SpaceEvent::WeaponFired {
                    shooter,
                    weapon: WeaponKind::Missile,
                } if *shooter == ALICE
            )),
            "depleted missile_ammo must block further missiles"
        );

        // Resupply refills missile_ammo.
        let map = SpaceMap::test_fixture();
        let home = Vec3::from(map.carrier_spawn(TEAM_AURORA, 0));
        place(&mut sim, ALICE, home);
        tick_with(&mut sim, &[]);
        assert_eq!(sim.state.ships[&ALICE].missile_ammo, max_ammo);

        // Respawn resets missile_ammo.
        sim.state.ships.get_mut(&ALICE).unwrap().missile_ammo = 1;
        {
            let alice = sim.state.ships.get_mut(&ALICE).unwrap();
            alice.alive = false;
            alice.respawn_timer = 0.01;
        }
        tick_with(&mut sim, &[]);
        assert_eq!(sim.state.ships[&ALICE].missile_ammo, max_ammo);

        // missile_ammo = 0 disables missiles cleanly.
        let mut disabled_cfg = SpaceConfig::test_fixture();
        disabled_cfg.assault.missile_ammo = 0;
        let mut disabled = Sim::<SpaceRules>::new(&MapData::default(), disabled_cfg, 1, 30);
        for (p, n) in [(ALICE, "a"), (BOB, "b")] {
            disabled.join(p, &JoinData { name: n.into() });
        }
        place(&mut disabled, ALICE, open);
        place(&mut disabled, BOB, bob_pos);
        let evs = tick_with(&mut disabled, &[(ALICE, fire)]);
        assert!(
            !evs.iter().any(|e| matches!(
                e,
                SpaceEvent::WeaponFired {
                    shooter,
                    weapon: WeaponKind::Missile,
                } if *shooter == ALICE
            )),
            "missile_ammo == 0 must disable missiles"
        );
    }

    #[test]
    fn straight_flying_fighter_flak_time_to_death_from_800_500_300m() {
        let mut results = Vec::new();
        for start_dist in [800.0_f32, 500.0, 300.0] {
            let mut sim = duel();
            // Approach Bastion's dorsal turret cluster straight-in at 130 m/s from start_dist
            // above the dorsal deck (z ≈ 140 in carrier-local coords).
            let deck_target = crate::map::bastion_to_server([0.0, 0.0, 140.0]);
            let dorsal_up =
                (crate::map::bastion_to_server([0.0, 0.0, 240.0]) - deck_target).normalize();
            let start_pos = deck_target + dorsal_up * start_dist;
            let approach_vel = -dorsal_up * 130.0;
            place(&mut sim, ALICE, start_pos);

            let mut death_tick = None;
            let mut hits = 0usize;
            let mut max_engaged = 0usize;
            let mut final_dist = start_dist;
            for tick in 1..=300u32 {
                {
                    let e = sim.world.get_mut(sim.state.ships[&ALICE].entity).unwrap();
                    e.velocity = approach_vel;
                }
                let evs = tick_with(&mut sim, &[]);
                hits += evs
                    .iter()
                    .filter(|e| matches!(e, SpaceEvent::Hit { victim, .. } if *victim == ALICE))
                    .count();
                let engaged = sim
                    .state
                    .assault
                    .turrets
                    .values()
                    .filter(|t| t.target == Some(ALICE))
                    .count();
                max_engaged = max_engaged.max(engaged);
                if !sim.state.ships[&ALICE].alive {
                    death_tick = Some(tick);
                    break;
                }
                final_dist = pos_of(&sim, ALICE).distance(deck_target);
                if final_dist <= 30.0 {
                    break;
                }
            }
            let ttd_secs = death_tick.map(|t| t as f32 / 30.0);
            let ship = &sim.state.ships[&ALICE];
            let shield_sum: f32 = ship.shield_quads.iter().sum();
            eprintln!(
                "flak_straight_ttd: start={start_dist:.0}m speed=130m/s -> ttd={ttd_secs:?}s hits={hits} max_engaged={max_engaged} final_dist={final_dist:.1}m rem_hull={:.1} rem_shield={:.1}",
                ship.hull, shield_sum
            );
            results.push((start_dist, ttd_secs));
        }

        // From 800 m straight-line at 130 m/s, fighter must survive at least 3.0 s.
        if let Some(ttd_800) = results[0].1 {
            assert!(
                ttd_800 >= 3.0,
                "fighter from 800 m straight-line died too fast: {ttd_800:.2} s"
            );
        }
    }
}
