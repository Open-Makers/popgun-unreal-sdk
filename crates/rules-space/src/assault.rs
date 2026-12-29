//! Carrier Assault: staged carrier subsystems, shootable torpedoes, AA flak and the match loop.
//!
//! Subsystems and torpedoes are ordinary `SpaceState::ships` entries with a non-ship `kind`
//! (`hull` carries their hit points, `shield` stays `0`), so replication needs no new wire field.

use std::collections::BTreeMap;

use glam::{Quat, Vec3};
use sim::{Entity, EntityId, PlayerId, Replication, World};

use crate::{
    KIND_BOMBER, KIND_CARRIER_CORE, KIND_CARRIER_TURRET, KIND_SHIELD_GEN, KIND_TORPEDO, Ship,
    SpaceConfig, SpaceEvent, SpaceState, TEAM_AURORA, TEAM_BASTION, WeaponKind, apply_damage,
    carriers, destroy_ship, respawn_ship, segment_point_dist_sq, sphere_sweep_hit,
};

const SUBSYSTEM_ID_BASE: u32 = 0x8100_0000;
const TORPEDO_ID_BASE: u32 = 0x9000_0000;
const TORPEDO_ID_MASK: u32 = 0x0FFF_FFFF;

pub const MATCH_SECS: f32 = 540.0;
const ROUND_RESET_SECS: f32 = 8.0;

pub const TORPEDO_MAX_AMMO: u8 = 2;
pub(crate) const TORPEDO_COOLDOWN: f32 = 12.0;
const TORPEDO_SPEED: f32 = 85.0;
const TORPEDO_TURN_RATE: f32 = 0.8;
const TORPEDO_HP: f32 = 30.0;
const TORPEDO_DAMAGE: f32 = 700.0;
const TORPEDO_TTL: f32 = 11.0;
const TORPEDO_LOCK_COS: f32 = 0.80;
const TORPEDO_LOCK_RANGE: f32 = 700.0;
const TORPEDO_BODY_RADIUS: f32 = 2.0;
const RESUPPLY_RANGE: f32 = 180.0;

const FLAK_RANGE: f32 = 480.0;
const FLAK_DAMAGE: f32 = 6.0;
const FLAK_PERIOD_TICKS: u64 = 15;

const LASER_CORE_ARMOR: f32 = 0.35;
const LASER_SHIELD_GEN_ARMOR: f32 = 0.55;
const LASER_TURRET_ARMOR: f32 = 0.65;
/// Grazing tolerance (metres) so shots landing on a deck-mounted subsystem sphere are not eaten by
/// the adjacent hull plate beneath its mount.
const SUBSYSTEM_HULL_GRAZE_M: f32 = 4.0;

/// Largest `kind_hit_radius`; spatial queries must reach this far to find any entity.
pub const MAX_HIT_RADIUS: f32 = 45.0;

pub fn kind_hit_radius(cfg: &SpaceConfig, kind: u8) -> f32 {
    match kind {
        KIND_SHIELD_GEN => 35.0,
        KIND_CARRIER_TURRET => 28.0,
        KIND_CARRIER_CORE => MAX_HIT_RADIUS,
        KIND_TORPEDO => 8.0,
        _ => cfg.ship_radius,
    }
}

pub fn kind_max_hp(cfg: &SpaceConfig, kind: u8) -> f32 {
    match kind {
        KIND_SHIELD_GEN => 600.0,
        KIND_CARRIER_TURRET => 350.0,
        KIND_CARRIER_CORE => 2800.0,
        KIND_TORPEDO => TORPEDO_HP,
        _ => cfg.max_hull,
    }
}

/// Ray-sphere hit test for a carrier subsystem that allows grazing the deck directly beneath the
/// mount while still blocking shots fired through the opposite side of the carrier hull.
pub(crate) fn subsystem_segment_hit(
    origin: Vec3,
    full_end: Vec3,
    hull_t: f32,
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
    if entry_t * seg_len <= hull_t * seg_len + SUBSYSTEM_HULL_GRAZE_M {
        Some(entry_t * seg_len)
    } else {
        None
    }
}

fn is_subsystem(kind: u8) -> bool {
    (KIND_SHIELD_GEN..=KIND_CARRIER_CORE).contains(&kind)
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct TorpedoFlight {
    pub shooter: PlayerId,
    /// Synthetic owner of the torpedo entity, never the shooter (keeps `is_own` filters honest).
    pub owner: PlayerId,
    pub target: EntityId,
    pub ttl: f32,
}

pub(crate) struct Assault {
    pub remaining_match_secs: f32,
    pub round_reset_timer: Option<f32>,
    pub torpedoes: BTreeMap<EntityId, TorpedoFlight>,
    next_torpedo_seq: u32,
}

impl Default for Assault {
    fn default() -> Self {
        Self {
            remaining_match_secs: MATCH_SECS,
            round_reset_timer: None,
            torpedoes: BTreeMap::new(),
            next_torpedo_seq: 0,
        }
    }
}

impl Assault {
    pub fn frozen(&self) -> bool {
        self.round_reset_timer.is_some()
    }
}

/// Spawns 4 static subsystems per carrier: shield generator, 2 turrets, core.
pub(crate) fn spawn_subsystems(st: &mut SpaceState, world: &mut World, cfg: &SpaceConfig) {
    const KINDS: [u8; 4] = [
        KIND_SHIELD_GEN,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_CORE,
    ];
    let mut index = 0;
    for team in [TEAM_AURORA, TEAM_BASTION] {
        let anchors = carriers::subsystem_anchors(carriers::hull_of_team(team));
        for (kind, (pos, approach_dir)) in KINDS.into_iter().zip(anchors) {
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
            ship.shield = 0.0;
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

/// Applies armor to a hit on a subsystem or torpedo (subsystems can be hit in any order), emitting its events.
pub(crate) fn hit_static(
    ships: &mut BTreeMap<PlayerId, Ship>,
    frozen: bool,
    cfg: &SpaceConfig,
    attacker: PlayerId,
    victim: PlayerId,
    strike: Strike,
    events: &mut Vec<SpaceEvent>,
) {
    let Some(&Ship { kind, .. }) = ships.get(&victim) else {
        return;
    };
    let (raw, weapon) = match strike {
        Strike::Torpedo => (TORPEDO_DAMAGE, WeaponKind::Missile),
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
    let armor = match (kind, strike) {
        (KIND_CARRIER_TURRET, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            LASER_TURRET_ARMOR
        }
        (KIND_SHIELD_GEN, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            LASER_SHIELD_GEN_ARMOR
        }
        (KIND_CARRIER_CORE, Strike::Weapon(WeaponKind::Laser | WeaponKind::Ballistic)) => {
            LASER_CORE_ARMOR
        }
        _ => 1.0,
    };
    let shielded = is_subsystem(kind) && frozen;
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
    pos: Vec3,
    los_target: Vec3,
}

/// Alive subsystems a torpedo can currently hurt (none while the round is frozen).
pub(crate) fn vulnerable_targets(st: &SpaceState, world: &World) -> Vec<TorpedoTarget> {
    if st.assault.frozen() {
        return Vec::new();
    }
    st.ships
        .iter()
        .filter(|(_, s)| s.alive && is_subsystem(s.kind))
        .filter_map(|(_, s)| {
            let pos = world.get(s.entity)?.position;
            let outward = s.aim_dir.normalize_or_zero();
            let radius = kind_hit_radius(&st.cfg, s.kind);
            Some(TorpedoTarget {
                entity: s.entity,
                team: s.team,
                pos,
                los_target: pos + outward * (radius * 0.6),
            })
        })
        .collect()
}

fn asteroid_blocks(cfg: &SpaceConfig, from: Vec3, to: Vec3, pad: f32) -> bool {
    cfg.obstacles.iter().filter(|o| !o.is_station).any(|o| {
        let r = o.radius + pad;
        segment_point_dist_sq(from, to, Vec3::from(o.center)) <= r * r
    })
}

/// Best enemy target inside the lock cone with a clear line of sight to it.
pub(crate) fn pick_torpedo_target(
    targets: &[TorpedoTarget],
    cfg: &SpaceConfig,
    team: u8,
    from: Vec3,
    aim: Vec3,
) -> Option<TorpedoTarget> {
    targets
        .iter()
        .filter(|t| t.team != team)
        .filter_map(|t| {
            let to = t.pos - from;
            let dist = to.length();
            let cos = aim.dot(to / dist.max(1e-3));
            let clear = carriers::raycast_hulls(from.to_array(), t.los_target.to_array()).is_none()
                && !asteroid_blocks(cfg, from, t.los_target, 0.0);
            (dist <= TORPEDO_LOCK_RANGE && cos >= TORPEDO_LOCK_COS && clear).then_some((cos, *t))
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
) {
    let Some(src) = st.ships.get(&shooter) else {
        return;
    };
    let team = src.team;
    let Some(pos) = world.get(src.entity).map(|e| e.position) else {
        return;
    };
    let dir = src.aim_dir.normalize_or_zero();
    let a = &mut st.assault;
    let owner = loop {
        let candidate = PlayerId(TORPEDO_ID_BASE + (a.next_torpedo_seq & TORPEDO_ID_MASK));
        a.next_torpedo_seq = a.next_torpedo_seq.wrapping_add(1) & TORPEDO_ID_MASK;
        if !st.ships.contains_key(&candidate) {
            break candidate;
        }
    };
    let start = pos + dir * (cfg.ship_radius + 3.0);
    let entity = world.spawn(Entity {
        owner: Some(owner),
        position: start,
        velocity: dir * TORPEDO_SPEED,
        replication: Replication::REPLICATED,
        ..Entity::default()
    });
    let mut ship = Ship::new(entity, cfg, None);
    ship.kind = KIND_TORPEDO;
    ship.team = team;
    ship.hull = TORPEDO_HP;
    ship.shield = 0.0;
    ship.aim_dir = dir;
    st.grid.upsert(u64::from(owner.0), start);
    st.ships.insert(owner, ship);
    a.torpedoes.insert(
        entity,
        TorpedoFlight {
            shooter,
            owner,
            target: target.entity,
            ttl: TORPEDO_TTL,
        },
    );
}

/// Refills torpedoes of an alive pilot flying near its own carrier spawn or inside its own hangar.
pub(crate) fn resupply(ship: &mut Ship, pos: Vec3) {
    let home = Vec3::from(carriers::carrier_spawn(ship.team, 0));
    if pos.distance(home) <= RESUPPLY_RANGE || carriers::is_in_team_hangar_zone(ship.team, pos) {
        ship.torpedo_ammo = TORPEDO_MAX_AMMO;
        ship.torpedo_cooldown_timer = 0.0;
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

/// Flies every torpedo one tick: homing, despawn on death/expiry, impact on subsystem,
/// enemy hull or asteroid.
pub(crate) fn step_torpedoes(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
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
        let mut dir = vel.normalize_or_zero();
        if let Some(target_pos) = st
            .ships
            .values()
            .find(|t| t.entity == flight.target)
            .filter(|t| t.alive)
            .and_then(|t| world.get(t.entity))
            .map(|e| e.position)
        {
            dir = turn_toward(
                dir,
                (target_pos - pos).normalize_or_zero(),
                TORPEDO_TURN_RATE * dt,
            );
        }
        let next = pos + dir * TORPEDO_SPEED * dt;

        let enemy_hull = match carriers::hull_of_team(team) {
            carriers::Hull::Aurora => carriers::Hull::Bastion,
            carriers::Hull::Bastion => carriers::Hull::Aurora,
        };
        let hull_t = carriers::sweep_hull(enemy_hull, pos, next, TORPEDO_BODY_RADIUS).map(|c| c.t);
        let asteroid_t = cfg
            .obstacles
            .iter()
            .filter(|o| !o.is_station)
            .filter_map(|o| {
                sphere_sweep_hit(
                    pos,
                    next,
                    Vec3::from(o.center),
                    o.radius + TORPEDO_BODY_RADIUS,
                )
                .map(|(t, _)| t)
            })
            .min_by(f32::total_cmp);
        let block_t = hull_t
            .into_iter()
            .chain(asteroid_t)
            .min_by(f32::total_cmp)
            .unwrap_or(f32::INFINITY);
        let subsystem = st
            .ships
            .iter()
            .filter(|(_, s)| s.alive && is_subsystem(s.kind) && s.team != team)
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
        } else if block_t.is_finite() {
            remove_torpedo(st, world, entity, flight.owner);
        } else {
            if let Some(e) = world.get_mut(entity) {
                e.position = next;
                e.velocity = dir * TORPEDO_SPEED;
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
/// with AA flak: within `FLAK_RANGE`, above the firing hemisphere (allowing `-0.15` deck-edge
/// depression), and with clear line of sight past carrier hulls.
pub fn turret_can_hit_flak(turret_pos: Vec3, turret_up: Vec3, target_pos: Vec3) -> bool {
    let delta = target_pos - turret_pos;
    let dist_sq = delta.length_squared();
    if dist_sq > FLAK_RANGE * FLAK_RANGE {
        return false;
    }
    let dist = dist_sq.sqrt();
    if dist > 1e-3 && delta.dot(turret_up) < -0.15 * dist {
        return false;
    }
    let muzzle = turret_pos + turret_up * 2.0;
    carriers::raycast_hulls(muzzle.to_array(), target_pos.to_array()).is_none()
}

/// Server AA flak: each alive enemy turret with range, hemisphere and hull LOS chips enemy
/// fighters and bombers. Hangar zones, allies, subsystems and torpedoes are never hit.
pub(crate) fn apply_flak(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
    tick: u64,
    events: &mut Vec<SpaceEvent>,
) {
    if !tick.is_multiple_of(FLAK_PERIOD_TICKS) || st.assault.frozen() {
        return;
    }
    let mut turrets: [Vec<(PlayerId, Vec3, Vec3)>; 2] = [Vec::new(), Vec::new()];
    for (&id, s) in &st.ships {
        if s.alive
            && s.kind == KIND_CARRIER_TURRET
            && (TEAM_AURORA..=TEAM_BASTION).contains(&s.team)
            && let Some(e) = world.get(s.entity)
        {
            turrets[usize::from(s.team - TEAM_AURORA)].push((
                id,
                e.position,
                s.aim_dir.normalize_or_zero(),
            ));
        }
    }
    for (&id, ship) in &mut st.ships {
        if !ship.alive
            || ship.kind > KIND_BOMBER
            || !(TEAM_AURORA..=TEAM_BASTION).contains(&ship.team)
        {
            continue;
        }
        let enemy_team = if ship.team == TEAM_AURORA {
            TEAM_BASTION
        } else {
            TEAM_AURORA
        };
        let Some(pos) = world.get(ship.entity).map(|e| e.position) else {
            continue;
        };
        if carriers::is_in_team_hangar_zone(ship.team, pos) {
            continue;
        }
        let enemy_turrets = &turrets[usize::from(enemy_team - TEAM_AURORA)];
        let mut first_gunner = None;
        let mut hitting_count = 0usize;
        for &(turret_id, turret_pos, turret_up) in enemy_turrets {
            if turret_can_hit_flak(turret_pos, turret_up, pos) {
                first_gunner.get_or_insert(turret_id);
                hitting_count += 1;
            }
        }
        let Some(gunner) = first_gunner else {
            continue;
        };
        let (shield_damage, hull_damage, broke, dead) =
            apply_damage(ship, FLAK_DAMAGE * hitting_count as f32, cfg);
        events.push(SpaceEvent::Hit {
            attacker: gunner,
            victim: id,
            weapon: WeaponKind::Ballistic,
            shield_damage,
            hull_damage,
        });
        if broke {
            events.push(SpaceEvent::ShieldBroken { victim: id });
        }
        if dead {
            destroy_ship(id, Some(gunner), ship, world, cfg, events);
        }
    }
}

fn core_of(ships: &BTreeMap<PlayerId, Ship>, team: u8) -> Option<PlayerId> {
    ships
        .iter()
        .find(|(_, s)| s.kind == KIND_CARRIER_CORE && s.team == team)
        .map(|(&id, _)| id)
}

/// `(core hp, summed stage-1 hp)` used by the timeout tie-breaker.
fn strength(ships: &BTreeMap<PlayerId, Ship>, team: u8) -> (f32, f32) {
    let core = core_of(ships, team)
        .and_then(|id| ships.get(&id))
        .map_or(0.0, |s| s.hull);
    let stage1 = ships
        .values()
        .filter(|s| {
            s.alive && s.team == team && matches!(s.kind, KIND_SHIELD_GEN | KIND_CARRIER_TURRET)
        })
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
    dt: f32,
    events: &mut Vec<SpaceEvent>,
) {
    if let Some(left) = st.assault.round_reset_timer {
        let left = left - dt;
        if left > 0.0 {
            st.assault.round_reset_timer = Some(left);
        } else {
            reset_round(st, world, cfg, events);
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
    st.assault.round_reset_timer = Some(ROUND_RESET_SECS);
}

fn reset_round(
    st: &mut SpaceState,
    world: &mut World,
    cfg: &SpaceConfig,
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
    for (&id, ship) in st.ships.iter_mut().filter(|(_, s)| s.kind <= KIND_BOMBER) {
        let spawn = st
            .carriers_spawns
            .as_ref()
            .and_then(|spawns| spawns.get(&id))
            .copied()
            .unwrap_or_else(|| Vec3::from(carriers::carrier_spawn(ship.team, id.0 as usize)));
        respawn_ship(id, ship, spawn, true, world, &mut st.grid, cfg, events);
    }
    st.assault.remaining_match_secs = MATCH_SECS;
    st.assault.round_reset_timer = None;
}

#[cfg(test)]
mod tests {
    use sim::{FieldReader, FieldWriter, GameRules, JoinData, MapData, Sim};

    use super::*;
    use crate::{
        BTN_FIRE_LASER, BTN_FIRE_MISSILE, SpaceInput, SpaceRules, encode_aim_oct, read_entity,
    };

    const ALICE: PlayerId = PlayerId(1);
    const BOB: PlayerId = PlayerId(2);
    const KINDS: [u8; 4] = [
        KIND_SHIELD_GEN,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_TURRET,
        KIND_CARRIER_CORE,
    ];

    /// Alice flies for Aurora, Bob for Bastion.
    fn duel() -> Sim<SpaceRules> {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 5, 30);
        for (p, name) in [(ALICE, "Alice"), (BOB, "Bob")] {
            sim.join(p, &JoinData { name: name.into() });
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

    fn kind_of(sim: &Sim<SpaceRules>, id: PlayerId) -> u8 {
        sim.state.ships[&id].kind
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

    /// Alice hovers 600 m above Bastion's `kind` subsystem and releases a torpedo at it.
    fn fire_torpedo_at(sim: &mut Sim<SpaceRules>, kind: u8) -> (PlayerId, Vec3) {
        let target = subsystem(sim, TEAM_BASTION, kind);
        let target_pos = pos_of(sim, target);
        let from = target_pos + Vec3::Y * 600.0;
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
        let sim = duel();
        let asteroids: Vec<_> = sim
            .state
            .cfg
            .obstacles
            .iter()
            .filter(|o| !o.is_station)
            .collect();
        assert_eq!(asteroids.len(), 16);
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
                assert!(
                    carriers::sweep_hulls(pos, pos, 0.0).is_none(),
                    "{id:?} buried"
                );
                assert!(
                    carriers::raycast_hulls(pos.to_array(), (pos + outward).to_array()).is_none(),
                    "{id:?} under an overhang"
                );
                let start = pos + outward * 600.0;
                let t_sphere = sphere_sweep_hit(start, pos, pos, radius).unwrap().0;
                let t_hull = carriers::raycast_hulls(start.to_array(), pos.to_array())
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
            }
        }
    }

    #[test]
    fn core_is_damageable_in_any_order_and_armor_scales_laser_damage() {
        let mut sim = duel();
        let cfg = sim.state.cfg.clone();
        let (gen_id, turrets, core) = (
            subsystem(&sim, TEAM_BASTION, KIND_SHIELD_GEN),
            subsystems(&sim, TEAM_BASTION)[1..3].to_vec(),
            subsystem(&sim, TEAM_BASTION, KIND_CARRIER_CORE),
        );
        let hit = |sim: &mut Sim<SpaceRules>, id, strike| {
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
            before - hp(sim, id)
        };
        let laser = Strike::Weapon(WeaponKind::Laser);
        assert_eq!(hit(&mut sim, turrets[0], laser), cfg.laser_damage * 0.65);
        assert_eq!(hit(&mut sim, gen_id, laser), cfg.laser_damage * 0.55);
        // Core takes full torpedo and armored laser damage even while shield gen & turrets are alive.
        assert!((hit(&mut sim, core, laser) - cfg.laser_damage * 0.35).abs() < 1e-4);
        assert_eq!(hit(&mut sim, core, Strike::Torpedo), 700.0);
        assert_eq!(
            hit(&mut sim, core, Strike::Weapon(WeaponKind::Missile)),
            cfg.missile_damage
        );
    }

    #[test]
    fn low_level_side_shot_hits_exposed_upper_subsystem_while_ventral_shot_is_blocked_for_both_carriers()
     {
        for (target_team, shooter) in [(TEAM_AURORA, BOB), (TEAM_BASTION, ALICE)] {
            let mut sim = duel();
            let gen_id = subsystem(&sim, target_team, KIND_SHIELD_GEN);
            let gen_pos = pos_of(&sim, gen_id);
            let gen_up = sim.state.ships[&gen_id].aim_dir.normalize();
            let radius = kind_hit_radius(&sim.state.cfg, KIND_SHIELD_GEN);

            // Find a clear lateral direction outside the carrier flank at or below sphere center height.
            let aim_target = gen_pos + gen_up * (radius * 0.65);
            let side_dir = [Vec3::X, -Vec3::X, Vec3::Z, -Vec3::Z]
                .into_iter()
                .find(|d| {
                    let candidate = gen_pos + *d * 340.0 - gen_up * 5.0;
                    carriers::raycast_hulls(candidate.to_array(), aim_target.to_array()).is_none()
                })
                .expect(
                    "at least one lateral side has clear LOS to upper half of subsystem sphere",
                );
            let low_side_origin = gen_pos + side_dir * 340.0 - gen_up * 5.0;
            assert!(
                low_side_origin.y <= gen_pos.y,
                "shooter must be at or below subsystem center Y"
            );

            place(&mut sim, shooter, low_side_origin);
            let before = hp(&sim, gen_id);
            let shot = aim_at(low_side_origin, aim_target, BTN_FIRE_LASER);
            tick_with(&mut sim, &[(shooter, shot)]);
            assert!(
                hp(&sim, gen_id) < before,
                "team {target_team} low/level side shot should hit upper half of subsystem (before={before}, after={})",
                hp(&sim, gen_id)
            );

            // Ventral shot from deep underneath the carrier belly must still be blocked.
            let after_side = hp(&sim, gen_id);
            let ventral_origin = gen_pos - gen_up * 320.0;
            place(&mut sim, shooter, ventral_origin);
            let ventral_shot = aim_at(ventral_origin, gen_pos, BTN_FIRE_LASER);
            tick_with(&mut sim, &[(shooter, ventral_shot)]);
            assert_eq!(
                hp(&sim, gen_id),
                after_side,
                "team {target_team} ventral shot from underneath belly must be blocked"
            );
        }
    }

    #[test]
    fn resupply_is_team_scoped_and_clears_torpedo_cooldown() {
        let mut sim = duel();
        let bastion_bay = Vec3::from(carriers::carrier_spawn(TEAM_BASTION, 0));
        let aurora_bay = Vec3::from(carriers::carrier_spawn(TEAM_AURORA, 0));
        assert!(carriers::is_in_team_hangar_zone(TEAM_BASTION, bastion_bay));
        assert!(!carriers::is_in_team_hangar_zone(TEAM_AURORA, bastion_bay));
        assert!(carriers::is_in_team_hangar_zone(TEAM_AURORA, aurora_bay));
        assert!(!carriers::is_in_team_hangar_zone(TEAM_BASTION, aurora_bay));

        // Aurora ship inside Bastion's bay must NOT resupply or clear cooldown.
        {
            let alice = sim.state.ships.get_mut(&ALICE).unwrap();
            alice.torpedo_ammo = 0;
            alice.torpedo_cooldown_timer = TORPEDO_COOLDOWN;
            resupply(alice, bastion_bay);
            assert_eq!(
                alice.torpedo_ammo, 0,
                "Aurora must not resupply in Bastion's bay"
            );
            assert_eq!(alice.torpedo_cooldown_timer, TORPEDO_COOLDOWN);
        }

        // Aurora ship inside Aurora's own bay MUST refill ammo AND clear torpedo cooldown.
        {
            let alice = sim.state.ships.get_mut(&ALICE).unwrap();
            resupply(alice, aurora_bay);
            assert_eq!(alice.torpedo_ammo, TORPEDO_MAX_AMMO);
            assert_eq!(alice.torpedo_cooldown_timer, 0.0);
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
            (0..30)
                .map(|_| flak_hits(&tick_with(sim, &[]), victim))
                .sum::<usize>()
        };
        place(&mut sim, BOB, aurora_gen + Vec3::Y * 300.0);
        assert!(run(&mut sim, BOB) >= 2, "enemy inside 480 m takes flak");
        place(&mut sim, BOB, aurora_gen + Vec3::Y * 800.0);
        assert_eq!(run(&mut sim, BOB), 0, "out of range");
        place(
            &mut sim,
            BOB,
            Vec3::from(carriers::carrier_spawn(TEAM_AURORA, 0)),
        );
        assert_eq!(run(&mut sim, BOB), 0, "hangar is safe");
        place(&mut sim, ALICE, aurora_gen + Vec3::Y * 300.0);
        assert_eq!(run(&mut sim, ALICE), 0, "friendly");
        place(&mut sim, BOB, aurora_gen + Vec3::Y * 300.0);
        for turret in &subsystems(&sim, TEAM_AURORA)[1..3] {
            set_alive(&mut sim, *turret, false);
        }
        assert_eq!(run(&mut sim, BOB), 0, "no turrets, no flak");

        // A Bastion torpedo crossing Aurora's flak envelope is untouched.
        let mut sim = duel();
        let target = subsystem(&sim, TEAM_AURORA, KIND_SHIELD_GEN);
        let target_pos = pos_of(&sim, target);
        let from = target_pos + Vec3::Y * 600.0;
        place(&mut sim, BOB, from);
        tick_with(
            &mut sim,
            &[(BOB, aim_at(from, target_pos, BTN_FIRE_MISSILE))],
        );
        let owner = sim.state.assault.torpedoes.values().next().unwrap().owner;
        for _ in 0..90 {
            tick_with(&mut sim, &[]);
            assert_eq!(hp(&sim, owner), TORPEDO_HP);
        }
    }

    #[test]
    fn flak_requires_per_turret_range_hemisphere_and_hull_los() {
        let mut sim = duel();
        let gen_pos = pos_of(&sim, subsystem(&sim, TEAM_BASTION, KIND_SHIELD_GEN));
        let turrets: Vec<PlayerId> = subsystems(&sim, TEAM_BASTION)
            .into_iter()
            .filter(|&id| kind_of(&sim, id) == KIND_CARRIER_TURRET)
            .collect();
        assert_eq!(turrets.len(), 2);
        let (t0_pos, t1_pos) = (pos_of(&sim, turrets[0]), pos_of(&sim, turrets[1]));
        let turret_up = sim.state.ships[&turrets[0]].aim_dir.normalize();
        let t_mid = (t0_pos + t1_pos) * 0.5;

        let measure_flak_damage = |sim: &mut Sim<SpaceRules>, pos: Vec3| -> f32 {
            let cfg = sim.state.cfg.clone();
            let ship = sim.state.ships.get_mut(&ALICE).unwrap();
            ship.alive = true;
            ship.shield = cfg.max_shield;
            ship.hull = cfg.max_hull;
            place(sim, ALICE, pos);
            let before = cfg.max_shield + cfg.max_hull;
            for _ in 0..FLAK_PERIOD_TICKS {
                tick_with(sim, &[]);
            }
            let ship = &sim.state.ships[&ALICE];
            before - (ship.shield + ship.hull)
        };

        // a) Far along hull (120 m above Bastion's bow shield gen): out of range of both turrets.
        let far_pos = gen_pos + turret_up * 120.0;
        assert!((far_pos - t0_pos).length() > FLAK_RANGE);
        assert!((far_pos - t1_pos).length() > FLAK_RANGE);
        assert_eq!(
            measure_flak_damage(&mut sim, far_pos),
            0.0,
            "far along hull takes 0 flak"
        );

        // b) Ventral / below keel within 480 m: rejected by turret firing hemisphere.
        let ventral_pos = t_mid - turret_up * 260.0;
        assert!((ventral_pos - t0_pos).length() <= FLAK_RANGE);
        assert!((ventral_pos - t1_pos).length() <= FLAK_RANGE);
        assert_eq!(
            measure_flak_damage(&mut sim, ventral_pos),
            0.0,
            "ventral below keel takes 0 flak"
        );

        // c) Hull-occluded within 480 m above horizon (behind Bastion's bridge tower).
        let to_gen = gen_pos - t_mid;
        let forward = (to_gen - turret_up * to_gen.dot(turret_up)).normalize();
        let occ_pos = t_mid + forward * 465.0 + turret_up * 20.0;
        assert!((occ_pos - t0_pos).length() <= FLAK_RANGE);
        assert!((occ_pos - t1_pos).length() <= FLAK_RANGE);
        assert!((occ_pos - t0_pos).dot(turret_up) >= 0.0);
        assert!((occ_pos - t1_pos).dot(turret_up) >= 0.0);
        assert!(
            carriers::raycast_hulls((t0_pos + turret_up * 2.0).to_array(), occ_pos.to_array())
                .is_some(),
            "turret 0 must be hull-occluded"
        );
        assert!(
            carriers::raycast_hulls((t1_pos + turret_up * 2.0).to_array(), occ_pos.to_array())
                .is_some(),
            "turret 1 must be hull-occluded"
        );
        assert_eq!(
            measure_flak_damage(&mut sim, occ_pos),
            0.0,
            "hull-occluded fighter takes 0 flak"
        );

        // d) Single-turret vs dual-turret damage.
        let lateral_outward = (t0_pos - t1_pos).normalize();
        let single_pos = t0_pos + lateral_outward * 430.0 + turret_up * 120.0;
        assert!(turret_can_hit_flak(t0_pos, turret_up, single_pos));
        assert!(!turret_can_hit_flak(t1_pos, turret_up, single_pos));
        assert_eq!(
            measure_flak_damage(&mut sim, single_pos),
            FLAK_DAMAGE,
            "single turret in range deals FLAK_DAMAGE"
        );

        let dual_pos = t_mid + turret_up * 250.0;
        assert!(turret_can_hit_flak(t0_pos, turret_up, dual_pos));
        assert!(turret_can_hit_flak(t1_pos, turret_up, dual_pos));
        assert_eq!(
            measure_flak_damage(&mut sim, dual_pos),
            2.0 * FLAK_DAMAGE,
            "both turrets in range deal 2 * FLAK_DAMAGE"
        );
    }

    #[test]
    fn torpedo_is_synthetic_owned_damages_shootable_and_reloads() {
        let mut sim = duel();
        let (target, _) = fire_torpedo_at(&mut sim, KIND_SHIELD_GEN);
        assert_eq!(sim.state.ships[&ALICE].torpedo_ammo, 1);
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
        assert_eq!(hp(&sim, target), 0.0);
        assert!(!sim.state.ships[&target].alive);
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
            let gunner = ahead - Vec3::Y * 100.0; // dead ahead, so a straight missile closes the gap
            place(&mut sim, BOB, gunner);
            for _ in 0..40 {
                let shot = aim_at(gunner, pos_of(&sim, torpedo), button);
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
        sim.state.ships.get_mut(&ALICE).unwrap().torpedo_ammo = 0;
        let home = Vec3::from(carriers::carrier_spawn(TEAM_AURORA, 0));
        place(&mut sim, ALICE, home + Vec3::new(0.0, 0.0, 100.0));
        tick_with(&mut sim, &[]);
        assert_eq!(sim.state.ships[&ALICE].torpedo_ammo, TORPEDO_MAX_AMMO);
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

        // Exact tie (core and stage 1) is a draw; both cores fall and torpedoes are cleared.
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
    }

    fn steer(from: Vec3, to: Vec3, team: u8) -> SpaceInput {
        let mut dir = (to - from).normalize_or_zero();
        if carriers::is_in_hangar_zone(from.to_array()) {
            dir = Vec3::from(carriers::launch_direction(team));
        } else if let Some(hit) = carriers::sweep_hulls(from, from + dir * 80.0, 10.0) {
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
    fn pilot(sim: &Sim<SpaceRules>, p: PlayerId, home: &BTreeMap<u8, Vec3>) -> SpaceInput {
        let (ship, pos) = (&sim.state.ships[&p], pos_of(sim, p));
        let team = ship.team;
        let foe = |s: &Ship| s.alive && s.team != team && s.team != 0;
        let mut input = steer(pos, home[&team], team);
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
                    && carriers::raycast_hulls(pos.to_array(), t.pos.to_array()).is_none()
            });
            if let Some(t) = nearest {
                input = SpaceInput::default();
                let aim = aim_at(pos, t.pos, 0);
                input.aim_oct_x = aim.aim_oct_x;
                input.aim_oct_y = aim.aim_oct_y;
                let dir = (t.pos - pos).normalize();
                if pick_torpedo_target(&targets, &sim.state.cfg, team, pos, dir).is_some() {
                    input.buttons |= BTN_FIRE_MISSILE;
                }
            }
            return input;
        }
        let guard = home[&team] * 0.0
            + pos_of(sim, subsystem(sim, team, KIND_CARRIER_CORE))
            + Vec3::Y * 120.0;
        let prey = sim
            .state
            .ships
            .values()
            .filter(|s| foe(s) && s.kind != KIND_CARRIER_CORE && !is_subsystem(s.kind))
            .filter_map(|s| Some((s, sim.world.get(s.entity)?.position)))
            .filter(|(_, at)| at.distance(guard) < GUARD_RADIUS)
            .min_by(|a, b| a.1.distance(pos).total_cmp(&b.1.distance(pos)));
        input = steer(pos, guard, team);
        if let Some((_, at)) = prey {
            input = steer(pos, at, team);
            let aim = aim_at(pos, at, 0);
            input.aim_oct_x = aim.aim_oct_x;
            input.aim_oct_y = aim.aim_oct_y;
            if at.distance(pos) < 350.0 {
                input.buttons |= BTN_FIRE_LASER | BTN_FIRE_MISSILE;
            }
        }
        input
    }

    /// Sorties are abstracted: a bomber out of torpedoes reappears at its carrier after a
    /// turnaround, and an armed one is placed on a torpedo run 620 m above its target.
    fn stage_bombers(sim: &mut Sim<SpaceRules>, tick: u32, home: &BTreeMap<u8, Vec3>) {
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
                if let Some(t) = targets.iter().rfind(|t| t.team != team)
                    && (t.pos.distance(pos) > 640.0
                        || carriers::raycast_hulls(pos.to_array(), t.pos.to_array()).is_some())
                {
                    place(sim, p, t.pos + Vec3::Y * 620.0);
                }
            }
        }
    }

    const GUARD_RADIUS: f32 = 450.0;

    #[test]
    fn four_v_four_assault_breaks_a_carrier_in_four_to_nine_minutes() {
        let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 11, 30);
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
            (
                TEAM_AURORA,
                Vec3::from(carriers::carrier_spawn(TEAM_AURORA, 0)),
            ),
            (
                TEAM_BASTION,
                Vec3::from(carriers::carrier_spawn(TEAM_BASTION, 0)),
            ),
        ]);
        let cores: Vec<_> = [TEAM_AURORA, TEAM_BASTION]
            .iter()
            .map(|&t| subsystem(&sim, t, KIND_CARRIER_CORE))
            .collect();
        let mut fallen_at = None;
        for tick in 1..=16_200u32 {
            stage_bombers(&mut sim, tick, &home);
            let inputs: Vec<_> = (1..=8)
                .map(|p| (PlayerId(p), pilot(&sim, PlayerId(p), &home)))
                .collect();
            tick_with(&mut sim, &inputs);
            if cores.iter().any(|&c| !sim.state.ships[&c].alive) {
                fallen_at = Some(tick);
                break;
            }
        }
        let fallen_at = fallen_at.expect("a carrier must fall before the clock runs out");
        assert!(
            (7200..=16_200).contains(&fallen_at),
            "core fell at tick {fallen_at}"
        );
        assert!(
            sim.state.assault.remaining_match_secs > 0.0,
            "must be a kill, not a timeout"
        );
    }
}
