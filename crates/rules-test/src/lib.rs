//! Minimal genre rules used to exercise the kernel in tests: dots flying on a plane.

use std::collections::BTreeMap;
use std::fmt;

use glam::Vec3;
use sim::{
    Entity, EntityId, FieldWriter, GameRules, JoinData, MapData, PlayerId, Replication, Schema,
    StepCtx, Wire, World,
};

pub const BUTTON_FIRE: u8 = 1 << 0;
pub const MAX_HP: u8 = 100;
const LASER_DAMAGE: u8 = 20;
const FIRE_COOLDOWN_SECS: f32 = 0.18;
const FIRE_RANGE: f32 = 55.0;
const HIT_RADIUS: f32 = 2.6;
const RESPAWN_DELAY_SECS: f32 = 3.5;

/// Raw player input: movement axes and optional aim vector in -127..=127 (x = right, y = forward),
/// plus a buttons bitmask. When `(aim_x, aim_y)` is `(0, 0)`, facing follows ship velocity.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bitcode::Encode, bitcode::Decode)]
pub struct DotInput {
    pub move_x: i8,
    pub move_y: i8,
    pub aim_x: i8,
    pub aim_y: i8,
    pub buttons: u8,
}

impl Wire for DotInput {}

/// Gameplay events emitted by `DotRules` during simulation ticks.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DotEvent {
    Hit {
        attacker: PlayerId,
        victim: PlayerId,
        damage: u8,
        hp_left: u8,
    },
    Killed {
        attacker: PlayerId,
        victim: PlayerId,
    },
    Respawned {
        player: PlayerId,
    },
}

impl fmt::Display for DotEvent {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match *self {
            Self::Hit {
                attacker,
                victim,
                damage,
                hp_left,
            } => write!(
                f,
                "player hit attacker={} victim={} damage={} hp_left={}",
                attacker.0, victim.0, damage, hp_left
            ),
            Self::Killed { attacker, victim } => write!(
                f,
                "player killed attacker={} victim={}",
                attacker.0, victim.0
            ),
            Self::Respawned { player } => write!(f, "player respawned player={}", player.0),
        }
    }
}

impl Wire for DotEvent {}

#[derive(Clone, Debug, PartialEq)]
pub struct DotConfig {
    pub max_speed: f32,
    pub accel: f32,
    /// Half-extent of the square plane; dots wrap around its edges.
    pub half_extent: f32,
}

impl Default for DotConfig {
    fn default() -> Self {
        Self {
            max_speed: 10.0,
            accel: 40.0,
            half_extent: 50.0,
        }
    }
}

impl Schema for DotConfig {}

pub struct DotRules;

struct ShipState {
    entity: EntityId,
    hp: u8,
    alive: bool,
    respawn_timer: f32,
    fire_cooldown: f32,
    facing: Vec3,
}

impl ShipState {
    fn new(entity: EntityId) -> Self {
        Self {
            entity,
            hp: MAX_HP,
            alive: true,
            respawn_timer: 0.0,
            fire_cooldown: 0.0,
            facing: Vec3::new(0.0, 0.0, -1.0),
        }
    }
}

#[derive(Default)]
pub struct DotState {
    ships: BTreeMap<PlayerId, ShipState>,
}

impl DotState {
    pub fn dot_of(&self, p: PlayerId) -> Option<EntityId> {
        self.ships.get(&p).map(|s| s.entity)
    }

    pub fn hp_of(&self, p: PlayerId) -> Option<u8> {
        self.ships.get(&p).map(|s| s.hp)
    }

    pub fn is_alive(&self, p: PlayerId) -> bool {
        self.ships.get(&p).is_some_and(|s| s.alive)
    }
}

/// Maps an i8 axis to -1.0..=1.0 (-128 is treated as -127).
fn axis(v: i8) -> f32 {
    f32::from(v.max(-127)) / 127.0
}

fn wrap(v: f32, half: f32) -> f32 {
    (v + half).rem_euclid(2.0 * half) - half
}

fn wrap_delta(to: f32, from: f32, half: f32) -> f32 {
    (to - from + half).rem_euclid(2.0 * half) - half
}

fn respawn_position(player: PlayerId, tick: u64, half: f32) -> Vec3 {
    let angle = ((player.0 as u64).wrapping_mul(137).wrapping_add(tick) % 360) as f32;
    let rad = angle.to_radians();
    let radius = (half * 0.4).min(18.0);
    Vec3::new(rad.cos() * radius, 0.0, rad.sin() * radius)
}

pub const RULES_VERSION: u16 = 3;

impl GameRules for DotRules {
    const VERSION: u16 = RULES_VERSION;

    type Input = DotInput;
    type Event = DotEvent;
    type Config = DotConfig;
    type State = DotState;

    fn init(_map: &MapData, _cfg: &DotConfig, _world: &mut World) -> DotState {
        DotState::default()
    }

    fn sanitize(input: &mut DotInput, _cfg: &DotConfig) {
        input.move_x = input.move_x.max(-127);
        input.move_y = input.move_y.max(-127);
        input.aim_x = input.aim_x.max(-127);
        input.aim_y = input.aim_y.max(-127);
        input.buttons &= BUTTON_FIRE;
    }

    fn on_join(st: &mut DotState, world: &mut World, p: PlayerId, _data: &JoinData) {
        let dot = world.spawn(Entity {
            owner: Some(p),
            replication: Replication::REPLICATED,
            ..Entity::default()
        });
        if let Some(old) = st.ships.insert(p, ShipState::new(dot)) {
            world.despawn(old.entity);
        }
    }

    fn on_leave(st: &mut DotState, world: &mut World, p: PlayerId) {
        if let Some(old) = st.ships.remove(&p) {
            world.despawn(old.entity);
        }
    }

    fn step(st: &mut DotState, ctx: &mut StepCtx<'_, Self>, cfg: &DotConfig) {
        let mut shooters: Vec<(PlayerId, Vec3, Vec3)> = Vec::new();

        for (&p, ship) in &mut st.ships {
            ship.fire_cooldown = (ship.fire_cooldown - ctx.dt).max(0.0);

            if !ship.alive {
                ship.respawn_timer -= ctx.dt;
                if ship.respawn_timer <= 0.0 {
                    ship.alive = true;
                    ship.hp = MAX_HP;
                    ship.respawn_timer = 0.0;
                    if let Some(e) = ctx.world.get_mut(ship.entity) {
                        e.position = respawn_position(p, ctx.tick, cfg.half_extent);
                        e.velocity = Vec3::ZERO;
                    }
                    ctx.emit(DotEvent::Respawned { player: p });
                }
                continue;
            }

            let input = ctx.inputs.get(&p).copied().unwrap_or_default();
            let Some(e) = ctx.world.get_mut(ship.entity) else {
                continue;
            };
            let wish =
                Vec3::new(axis(input.move_x), 0.0, -axis(input.move_y)).clamp_length_max(1.0);
            e.velocity = (e.velocity + wish * cfg.accel * ctx.dt).clamp_length_max(cfg.max_speed);
            e.position += e.velocity * ctx.dt;
            e.position.x = wrap(e.position.x, cfg.half_extent);
            e.position.z = wrap(e.position.z, cfg.half_extent);

            let aim = Vec3::new(axis(input.aim_x), 0.0, -axis(input.aim_y));
            if aim.length_squared() > 0.04 {
                ship.facing = aim.normalize();
            } else if e.velocity.length_squared() > 0.04 {
                ship.facing = e.velocity.normalize();
            } else if wish.length_squared() > 0.04 {
                ship.facing = wish.normalize();
            }

            if (input.buttons & BUTTON_FIRE) != 0 && ship.fire_cooldown <= 0.0 {
                ship.fire_cooldown = FIRE_COOLDOWN_SECS;
                shooters.push((p, e.position, ship.facing));
            }
        }

        for (attacker, origin, dir) in shooters {
            let mut closest: Option<(PlayerId, f32)> = None;
            for (&victim, ship) in &st.ships {
                if victim == attacker || !ship.alive {
                    continue;
                }
                let Some(e) = ctx.world.get(ship.entity) else {
                    continue;
                };
                let dx = wrap_delta(e.position.x, origin.x, cfg.half_extent);
                let dz = wrap_delta(e.position.z, origin.z, cfg.half_extent);
                let forward = dx * dir.x + dz * dir.z;
                if forward <= 0.0 || forward > FIRE_RANGE {
                    continue;
                }
                let lateral = (dx * dir.z - dz * dir.x).abs();
                if lateral <= HIT_RADIUS && closest.is_none_or(|(_, best)| forward < best) {
                    closest = Some((victim, forward));
                }
            }

            if let Some((victim, _)) = closest
                && let Some(target) = st.ships.get_mut(&victim)
                && target.alive
            {
                target.hp = target.hp.saturating_sub(LASER_DAMAGE);
                let hp_left = target.hp;
                ctx.emit(DotEvent::Hit {
                    attacker,
                    victim,
                    damage: LASER_DAMAGE,
                    hp_left,
                });
                if target.hp == 0 {
                    target.alive = false;
                    target.respawn_timer = RESPAWN_DELAY_SECS;
                    if let Some(e) = ctx.world.get_mut(target.entity) {
                        e.velocity = Vec3::ZERO;
                    }
                    ctx.emit(DotEvent::Killed { attacker, victim });
                }
            }
        }
    }

    fn write_entity(st: &DotState, world: &World, e: EntityId, w: &mut FieldWriter) {
        if let Some(entity) = world.get(e) {
            let owner_id = entity.owner.map_or(0, |p| p.0);
            let (hp, alive) = entity
                .owner
                .and_then(|p| st.ships.get(&p))
                .map_or((MAX_HP, 1u8), |s| (s.hp, u8::from(s.alive)));
            w.write_f32(entity.position.x);
            w.write_f32(entity.position.z);
            w.write_u32(owner_id);
            w.write_u8(hp);
            w.write_u8(alive);
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct EntityFields {
    pub x: f32,
    pub z: f32,
    pub owner: u32,
    pub hp: u8,
    pub alive: bool,
}

pub fn read_entity(r: &mut sim::FieldReader<'_>) -> Option<EntityFields> {
    Some(EntityFields {
        x: r.read_f32()?,
        z: r.read_f32()?,
        owner: r.read_u32()?,
        hp: r.read_u8()?,
        alive: r.read_u8()? != 0,
    })
}

#[cfg(test)]
mod tests {
    use sim::Sim;

    use super::*;

    const ALICE: PlayerId = PlayerId(1);

    #[test]
    fn write_read_entity_roundtrip() {
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        let id = sim.state.dot_of(ALICE).expect("dot exists");
        let mut w = FieldWriter::default();
        sim.write_entity(id, &mut w);
        let mut r = sim::FieldReader::new(w.as_bytes());
        let f = read_entity(&mut r).expect("decoded");
        assert!(r.is_empty());
        assert_eq!(f.owner, ALICE.0);
        assert_eq!(f.hp, MAX_HP);
        assert!(f.alive);
        assert!(read_entity(&mut sim::FieldReader::new(&w.as_bytes()[..4])).is_none());
    }

    fn new_sim() -> Sim<DotRules> {
        Sim::new(&MapData::default(), DotConfig::default(), 7, 30)
    }

    fn forward(ticks: usize, sim: &mut Sim<DotRules>) {
        let input = DotInput {
            move_y: 127,
            ..DotInput::default()
        };
        for _ in 0..ticks {
            sim.tick(BTreeMap::from([(ALICE, input)]));
        }
    }

    fn position(sim: &Sim<DotRules>) -> Vec3 {
        let dot = sim.state.dot_of(ALICE).expect("dot exists");
        sim.world.get(dot).expect("entity exists").position
    }

    #[test]
    fn join_spawns_dot_that_moves_under_input() {
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        assert_eq!(sim.world.len(), 1);

        forward(15, &mut sim);

        let pos = position(&sim);
        assert!(pos.z < -1.0, "forward input moves along -z, got {pos}");
        assert_eq!(pos.x, 0.0);
    }

    #[test]
    fn speed_is_capped() {
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        forward(300, &mut sim);
        let dot = sim.state.dot_of(ALICE).expect("dot exists");
        let speed = sim.world.get(dot).expect("entity exists").velocity.length();
        assert!(speed <= DotConfig::default().max_speed + 1e-4);
    }

    #[test]
    fn position_wraps_at_bounds() {
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        forward(600, &mut sim);
        let half = DotConfig::default().half_extent;
        assert!(position(&sim).z.abs() <= half);
    }

    #[test]
    fn leave_despawns_dot() {
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        sim.leave(ALICE);
        assert!(sim.world.is_empty());
        assert!(sim.state.dot_of(ALICE).is_none());
    }

    #[test]
    fn aim_direction_overrides_velocity_when_firing() {
        const BOB: PlayerId = PlayerId(2);
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());

        // Move Bob east to x = +15, z = 0.
        let bob_dot = sim.state.dot_of(BOB).unwrap();
        sim.world.get_mut(bob_dot).unwrap().position = Vec3::new(15.0, 0.0, 0.0);

        // Alice strafes north (-Z) while aiming east (+X) and firing.
        let input = DotInput {
            move_x: 0,
            move_y: 127,
            aim_x: 127,
            aim_y: 0,
            buttons: BUTTON_FIRE,
        };
        let events = sim.tick(BTreeMap::from([(ALICE, input)]));
        assert!(
            events
                .iter()
                .any(|e| matches!(e, DotEvent::Hit { attacker, victim, .. } if *attacker == ALICE && *victim == BOB)),
            "expected Alice to hit Bob using aim_x/aim_y despite moving north, got {events:?}"
        );
        assert_eq!(sim.state.hp_of(BOB), Some(MAX_HP - LASER_DAMAGE));
    }

    #[test]
    fn write_entity_emits_position_owner_and_health() {
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        forward(5, &mut sim);
        let dot = sim.state.dot_of(ALICE).expect("dot exists");
        let mut w = FieldWriter::default();
        sim.write_entity(dot, &mut w);
        let pos = position(&sim);
        let mut expected = [
            pos.x.to_le_bytes(),
            pos.z.to_le_bytes(),
            ALICE.0.to_le_bytes(),
        ]
        .concat();
        expected.push(MAX_HP);
        expected.push(1);
        assert_eq!(w.as_bytes(), expected.as_slice());
    }

    #[test]
    fn firing_hits_kills_and_respawns_target_with_events() {
        const BOB: PlayerId = PlayerId(2);
        let mut sim = new_sim();
        sim.join(ALICE, &JoinData::default());
        sim.join(BOB, &JoinData::default());

        // Move BOB ahead of ALICE along -Z (ALICE's default facing).
        let bob_dot = sim.state.dot_of(BOB).expect("bob exists");
        sim.world.get_mut(bob_dot).expect("bob entity").position = Vec3::new(0.0, 0.0, -10.0);

        let fire = DotInput {
            buttons: BUTTON_FIRE,
            ..DotInput::default()
        };

        let mut hits = 0;
        let mut killed = false;
        let mut respawned = false;

        // 150 ticks at 30 Hz = 5 seconds, enough for 5 shots (100 dmg) + 3.5s respawn.
        for _ in 0..200 {
            let events = sim.tick(BTreeMap::from([(ALICE, fire)]));
            for ev in events {
                match ev {
                    DotEvent::Hit {
                        attacker, victim, ..
                    } if attacker == ALICE && victim == BOB => hits += 1,
                    DotEvent::Killed { attacker, victim } if attacker == ALICE && victim == BOB => {
                        killed = true;
                    }
                    DotEvent::Respawned { player } if player == BOB => respawned = true,
                    _ => {}
                }
            }
        }

        assert_eq!(hits, 5);
        assert!(killed);
        assert!(respawned);
        assert!(sim.state.is_alive(BOB));
        assert_eq!(sim.state.hp_of(BOB), Some(MAX_HP));
    }

    #[test]
    fn replay_is_deterministic() {
        let run = || {
            let mut sim = new_sim();
            sim.join(ALICE, &JoinData::default());
            for t in 0..200i32 {
                let input = DotInput {
                    move_x: (t * 7 % 255 - 127) as i8,
                    move_y: (t * 13 % 255 - 127) as i8,
                    ..DotInput::default()
                };
                sim.tick(BTreeMap::from([(ALICE, input)]));
            }
            position(&sim).to_array().map(f32::to_bits)
        };
        assert_eq!(run(), run());
    }
}
