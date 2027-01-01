use crate::bot_steering::{
    BotDifficulty, BotManeuver, DifficultyProfile, MAX_EST_SPEED, MIN_CMD_SPEED, SteeringContext,
    TELEPORT_SPEED_FACTOR, compute_arena_pull, compute_goal_direction_and_speed,
    compute_obstacle_avoidance, compute_outer_arena_pull, compute_separation,
    deterministic_aim_error, hash_u32, hash_unit_f32, lateral_axis, patrol_initial_heading,
    step_heading_smooth, v_add, v_clamp_len, v_dot, v_len, v_lerp, v_norm, v_scale, v_sub,
    velocity_to_thrust_at,
};
use crate::genre::{BTN_BOOST, BTN_FIRE, BTN_FIRE_MISSILE, BasicInput, DecodedEntity};
use rules_space::carriers::Hull;
use rules_space::{
    KIND_BOMBER, KIND_CARRIER_CORE, KIND_CARRIER_ENGINE, KIND_CARRIER_TURRET, KIND_FIGHTER,
    KIND_PLASMA, KIND_SHIELD_GEN, KIND_TORPEDO, SpaceMap, TEAM_AURORA,
};

const NORMAL_BOOST_BURST_MAX_SECS: f32 = 2.5;
const NORMAL_BOOST_COOLDOWN_SECS: f32 = 8.0;
const HUMAN_ENGAGE_RANGE: f32 = 1500.0;
const HUMAN_ENGAGE_HOLD_RANGE: f32 = 1750.0;
const HUMAN_CHASE_RANGE: f32 = 900.0;
const HUMAN_CHASE_MIN_SPEED: f32 = 40.0;
const HUMAN_CHASE_HUMAN_MIN_COS: f32 = 0.8;
const HUMAN_CHASE_BOT_MIN_COS: f32 = 0.3;
const HUMAN_CHASE_EASY_SPEED_CAP: f32 = 85.0;
const HUMAN_CHASE_NORMAL_SPEED_CAP: f32 = 95.0;
const HUMAN_COLLISION_PEEL_DIST: f32 = 55.0;
const HUMAN_COLLISION_PEEL_SECS: f32 = 0.9;
const LAUNCH_SPEED: f32 = 120.0;
const AURORA_LAUNCH_MAX_SECS: f32 = 6.0;
const BASTION_LAUNCH_SECS: f32 = 1.2;
const TARGET_LOCK_SECS: f32 = 4.0;
const MAX_DOGFIGHT_ATTACKERS: usize = 2;
const DOGFIGHT_CROWD_RADIUS: f32 = 350.0;
const TURN_FIGHT_DIST: f32 = 180.0;
const TURN_FIGHT_MAX_COS: f32 = 0.42;
const EXTEND_SECS: f32 = 3.0;
const TORPEDO_MIN_RANGE: f32 = 420.0;
const STERN_APPROACH_DIST: f32 = 580.0;

#[derive(Default, Clone, Copy)]
struct BotWeaponConfig {
    max_speed: Option<f32>,
    boost_multiplier: Option<f32>,
    missile_cooldown: Option<f32>,
    missile_lock_range: Option<f32>,
    torpedo_cooldown: Option<f32>,
    torpedo_lock_range: Option<f32>,
}

impl BotWeaponConfig {
    fn from_table(table: &toml::Table) -> Self {
        let f = |key: &str| {
            crate::session::lookup_config_f64(table, key)
                .ok()
                .map(|v| v as f32)
                .filter(|v| v.is_finite() && *v > 0.0)
        };
        Self {
            max_speed: f("max_speed"),
            boost_multiplier: f("boost_multiplier").filter(|v| *v >= 1.0),
            missile_cooldown: f("missile_cooldown"),
            missile_lock_range: f("missile_lock_range"),
            torpedo_cooldown: f("assault.torpedo.cooldown"),
            torpedo_lock_range: f("assault.torpedo.lock_range"),
        }
    }
}

/// Velocity override for the carriers map; replaces the dogfight maneuver machine for one tick.
struct CarrierPlan {
    dir: [f32; 3],
    speed: f32,
    boost: bool,
    /// Aurora hangar exit: no hull/arena steering, the doorway is straight ahead.
    clean_launch: bool,
    /// Launch: no firing.
    quiet: bool,
}

impl CarrierPlan {
    fn steer(dir: [f32; 3], speed: f32, boost: bool) -> Self {
        Self {
            dir,
            speed,
            boost,
            clean_launch: false,
            quiet: false,
        }
    }
}
use crate::session::axis_to_i8;

fn target_is_static_or_torpedo(e: DecodedEntity) -> bool {
    matches!(
        e.character,
        KIND_SHIELD_GEN
            | KIND_CARRIER_TURRET
            | KIND_CARRIER_CORE
            | KIND_TORPEDO
            | KIND_CARRIER_ENGINE
    )
}

fn is_stage1_subsystem(e: DecodedEntity) -> bool {
    matches!(
        e.character,
        KIND_SHIELD_GEN | KIND_CARRIER_TURRET | KIND_CARRIER_ENGINE
    )
}

fn shields_are_up(team: u8, entities: &[DecodedEntity]) -> bool {
    entities
        .iter()
        .any(|e| e.alive && e.team == team && e.character == KIND_SHIELD_GEN)
}

fn core_is_locked(team: u8, entities: &[DecodedEntity]) -> bool {
    entities.iter().any(|e| {
        e.alive && e.team == team && matches!(e.character, KIND_SHIELD_GEN | KIND_CARRIER_ENGINE)
    })
}

fn subsystem_is_immune(target: DecodedEntity, entities: &[DecodedEntity]) -> bool {
    match target.character {
        KIND_CARRIER_TURRET | KIND_CARRIER_ENGINE => shields_are_up(target.team, entities),
        KIND_CARRIER_CORE => core_is_locked(target.team, entities),
        _ => false,
    }
}

fn human_attacker_cap(difficulty: BotDifficulty) -> usize {
    match difficulty {
        BotDifficulty::Easy => 1,
        BotDifficulty::Normal => 2,
        BotDifficulty::Hard => usize::MAX,
    }
}

pub(crate) fn subsystem_outward(map: &SpaceMap, target: DecodedEntity) -> [f32; 3] {
    if is_stage1_subsystem(target)
        && let Some(normal) = map.outer_mount_normal([target.x, target.y, target.z].into())
    {
        return normal.to_array();
    }
    match target.character {
        KIND_CARRIER_ENGINE | KIND_SHIELD_GEN => [target.yaw.cos(), 0.0, target.yaw.sin()],
        KIND_CARRIER_TURRET => {
            if target.y < map.carrier_origin(map.hull_of_team(target.team)).y {
                [0.0, -1.0, 0.0]
            } else {
                [0.0, 1.0, 0.0]
            }
        }
        _ => [0.0, 0.0, 0.0],
    }
}

fn other_hull(hull: Hull) -> Hull {
    match hull {
        Hull::Aurora => Hull::Bastion,
        Hull::Bastion => Hull::Aurora,
    }
}

/// First surface point and distance on the target carrier hull along `from -> core_pos`.
fn core_hull_surface(
    map: &SpaceMap,
    from: [f32; 3],
    target: DecodedEntity,
) -> Option<([f32; 3], f32)> {
    let to = [target.x, target.y, target.z];
    let contact = map.sweep_hull(map.hull_of_team(target.team), from.into(), to.into(), 0.0)?;
    let hit_pt = v_lerp(from, to, contact.t);
    Some((hit_pt, v_len(v_sub(hit_pt, from))))
}

/// Distance from `pos` to the nearest hangar spawn of `team` (both side bays for Aurora).
fn min_home_dist(map: &SpaceMap, team: u8, pos: [f32; 3]) -> f32 {
    if team == TEAM_AURORA {
        v_len(v_sub(pos, map.carrier_spawn(TEAM_AURORA, 0)))
            .min(v_len(v_sub(pos, map.carrier_spawn(TEAM_AURORA, 1))))
    } else {
        v_len(v_sub(pos, map.carrier_spawn(team, 0)))
    }
}

/// Nearest accessible bomber rearm point for `team` (both side bays for Aurora, Bastion unchanged).
fn pick_rearm_point(map: &SpaceMap, team: u8, from: [f32; 3]) -> [f32; 3] {
    if team != TEAM_AURORA {
        return map.carrier_rearm_point(team);
    }
    [map.aurora_rearm_point(0), map.aurora_rearm_point(1)]
        .into_iter()
        .min_by(|&a, &b| {
            let a_blocked = map.raycast_hulls(from, a).is_some();
            let b_blocked = map.raycast_hulls(from, b).is_some();
            a_blocked
                .cmp(&b_blocked)
                .then_with(|| v_len(v_sub(a, from)).total_cmp(&v_len(v_sub(b, from))))
        })
        .unwrap_or_else(|| map.aurora_rearm_point(0))
}

fn outer_arena_radius(map: &SpaceMap) -> f32 {
    (map.arena_radius() - 600.0).max(200.0)
}

pub struct SpaceBotAi {
    seed: u64,
    difficulty: BotDifficulty,
    orbit_sign: f32,
    alt_bias: f32,
    preferred_up: [f32; 3],
    heading: [f32; 3],
    ang_vel: [f32; 3],
    cmd_speed: f32,
    maneuver: BotManeuver,
    state_timer: f32,
    state_duration: f32,
    stalemate_timer: f32,
    tail_timer: f32,
    damage_accum: f32,
    evade_cooldown: f32,
    burst_cooldown: f32,
    burst_fired: u8,
    maneuver_seq: u32,
    clock_secs: f32,
    break_dir: [f32; 3],
    cutback_dir: Option<[f32; 3]>,
    pass_side: [f32; 3],
    flank_timer: f32,
    flank_cooldown: f32,
    flank_sign: f32,
    last_snap_tick: Option<u32>,
    prev_alive: bool,
    prev_pos: Option<[f32; 3]>,
    vel: [f32; 3],
    prev_hp: f32,
    prev_shield: f32,
    tracked_target: Option<u64>,
    launch_phase: bool,
    launch_timer: f32,
    target_lock_timer: f32,
    turn_fight_timer: f32,
    extend_timer: f32,
    extend_dir: [f32; 3],
    /// Server-authoritative `(missiles, torpedoes)` from `Control::RulesData`; `None` => 0.
    space_ammo: Option<(u8, u8)>,
    weapons: BotWeaponConfig,
    torpedo_cd: f32,
    prev_human_pos: Option<[f32; 3]>,
    prev_human_tick: Option<u32>,
    human_vel: [f32; 3],
    last_target_tick: Option<u32>,
    prev_target_pos: Option<[f32; 3]>,
    target_vel: [f32; 3],
    last_target_dir: [f32; 3],
    team: u8,
    boost_burst_secs: f32,
    boost_cooldown_secs: f32,
    fire_solution_secs: f32,
}

impl SpaceBotAi {
    pub fn new(index: u32) -> Self {
        let seed = u64::from(index)
            .wrapping_mul(2_654_435_761)
            .wrapping_add(17);
        let orbit_sign = if index.is_multiple_of(2) { 1.0 } else { -1.0 };
        let h1 = hash_unit_f32(seed as u32);
        let alt_bias = (h1 - 0.5) * 2.0;
        let clock_secs = (seed % 97) as f32 * 0.37;
        let heading = patrol_initial_heading(clock_secs, orbit_sign);
        let difficulty = BotDifficulty::Normal;
        let cmd_speed = DifficultyProfile::for_difficulty(difficulty)
            .carriers()
            .patrol_speed;

        Self {
            seed,
            difficulty,
            orbit_sign,
            alt_bias,
            preferred_up: [0.0, orbit_sign, 0.0],
            heading,
            ang_vel: [0.0; 3],
            cmd_speed,
            maneuver: BotManeuver::Patrol,
            state_timer: 0.0,
            state_duration: 0.0,
            stalemate_timer: 0.0,
            tail_timer: 0.0,
            damage_accum: 0.0,
            evade_cooldown: 0.0,
            burst_cooldown: 0.0,
            burst_fired: 0,
            maneuver_seq: 0,
            clock_secs,
            break_dir: [orbit_sign, 0.35 * orbit_sign, 0.0],
            cutback_dir: None,
            pass_side: [0.0; 3],
            flank_timer: 0.0,
            flank_cooldown: 0.0,
            flank_sign: orbit_sign,
            last_snap_tick: None,
            prev_alive: false,
            prev_pos: None,
            vel: [0.0; 3],
            prev_hp: 100.0,
            prev_shield: 100.0,
            tracked_target: None,
            launch_phase: false,
            launch_timer: 0.0,
            target_lock_timer: 0.0,
            turn_fight_timer: 0.0,
            extend_timer: 0.0,
            extend_dir: [0.0, 0.0, -1.0],
            space_ammo: None,
            weapons: BotWeaponConfig::default(),
            torpedo_cd: 0.0,
            prev_human_pos: None,
            prev_human_tick: None,
            human_vel: [0.0; 3],
            last_target_tick: None,
            prev_target_pos: None,
            target_vel: [0.0; 3],
            last_target_dir: [0.0, 0.0, -1.0],
            team: 0,
            boost_burst_secs: 0.0,
            boost_cooldown_secs: 0.0,
            fire_solution_secs: 0.0,
        }
    }

    fn profile(&self, difficulty: BotDifficulty) -> DifficultyProfile {
        DifficultyProfile::for_difficulty(difficulty).carriers()
    }

    #[cfg(test)]
    pub(crate) fn tracked_target(&self) -> Option<u64> {
        self.tracked_target
    }

    #[cfg(test)]
    pub fn maneuver(&self) -> BotManeuver {
        self.maneuver
    }

    #[cfg(test)]
    pub(crate) fn set_heading(&mut self, dir: [f32; 3]) {
        self.heading = v_norm(dir);
    }

    #[cfg(test)]
    pub(crate) fn clear_launch_phase(&mut self) {
        self.launch_phase = false;
        self.prev_alive = true;
    }

    #[cfg(test)]
    pub(crate) fn has_subsystem_los(
        &self,
        map: &SpaceMap,
        from: [f32; 3],
        target: DecodedEntity,
    ) -> bool {
        self.subsystem_los_clear(map, from, target)
    }

    /// Syncs server-authoritative ammo and weapon config from the bot's own session.
    pub fn sync_server_state(
        &mut self,
        space_ammo: Option<(u8, u8)>,
        game_config: Option<&toml::Table>,
    ) {
        self.space_ammo = space_ammo;
        self.weapons = game_config
            .map(BotWeaponConfig::from_table)
            .unwrap_or_default();
    }

    fn missiles_remaining(&self) -> u8 {
        self.space_ammo.map_or(0, |(m, _)| m)
    }

    fn torpedoes_remaining(&self) -> u8 {
        self.space_ammo.map_or(0, |(_, t)| t)
    }

    fn needs_torpedo_rearm(&self) -> bool {
        self.space_ammo.is_some_and(|(_, t)| t == 0)
    }

    #[cfg(test)]
    pub(crate) fn set_torpedoes_remaining(&mut self, count: u8) {
        let missiles = self.space_ammo.map_or(0, |(m, _)| m);
        self.space_ammo = Some((missiles, count));
    }

    #[cfg(test)]
    pub(crate) fn set_missiles_remaining(&mut self, count: u8) {
        let torpedoes = self.space_ammo.map_or(0, |(_, t)| t);
        self.space_ammo = Some((count, torpedoes));
    }

    #[cfg(test)]
    pub(crate) fn cmd_speed(&self) -> f32 {
        self.cmd_speed
    }

    #[cfg(test)]
    pub(crate) fn is_human_chasing_entity(&self, me: DecodedEntity, human: DecodedEntity) -> bool {
        self.is_human_chasing(me, Some(human))
    }

    #[allow(clippy::too_many_arguments)]
    pub fn step(
        &mut self,
        dt: f32,
        self_owner: u32,
        own_player_id: Option<u32>,
        difficulty: BotDifficulty,
        snapshot_tick: u32,
        tick_hz: u16,
        bot_tick: u32,
        entities: &[DecodedEntity],
        map: &SpaceMap,
    ) -> (BasicInput, i8) {
        let dt = dt.clamp(0.001, 0.25);
        self.difficulty = difficulty;
        self.clock_secs += dt;
        self.state_timer = (self.state_timer - dt).max(0.0);
        self.evade_cooldown = (self.evade_cooldown - dt).max(0.0);
        self.burst_cooldown = (self.burst_cooldown - dt).max(0.0);
        self.flank_cooldown = (self.flank_cooldown - dt).max(0.0);
        self.damage_accum = (self.damage_accum - 18.0 * dt).max(0.0);

        let Some(me) = entities
            .iter()
            .copied()
            .find(|e| e.owner == self_owner && e.alive && e.character <= KIND_BOMBER)
        else {
            self.reset_kinematics(map);
            return (BasicInput::default(), 0);
        };
        if me.team == 0 {
            return (BasicInput::default(), 0);
        }
        let (Some(max_speed), Some(boost_multiplier)) =
            (self.weapons.max_speed, self.weapons.boost_multiplier)
        else {
            return (BasicInput::default(), 0);
        };
        self.target_lock_timer += dt;

        let boost_speed = max_speed * boost_multiplier;
        let profile = self.profile(difficulty);
        let damage_drop =
            self.update_self_kinematics(me, snapshot_tick, tick_hz, profile, boost_speed, map);
        self.damage_accum += damage_drop;
        let human = self.update_human_kinematics(
            own_player_id,
            entities,
            snapshot_tick,
            tick_hz,
            boost_speed,
        );
        let human_chasing = self.is_human_chasing(me, human);
        let target = self.pick_carrier_target(me, own_player_id, entities, map);

        if let Some(t) = target {
            self.update_target_kinematics(t, snapshot_tick, tick_hz, boost_speed);
        } else {
            self.tracked_target = None;
            self.last_target_tick = None;
            self.prev_target_pos = None;
            self.target_vel = [0.0; 3];
            self.fire_solution_secs = 0.0;
        }

        let targeting_human =
            target.is_some_and(|t| own_player_id == Some(t.owner) && t.character <= KIND_BOMBER);
        let suppress_human_extend = self.difficulty != BotDifficulty::Hard && targeting_human;

        let me_pos = [me.x, me.y, me.z];
        let outer_radius = outer_arena_radius(map);
        let plan = self.carrier_plan(
            me,
            target,
            dt,
            profile,
            suppress_human_extend,
            human_chasing,
            max_speed,
            map,
        );
        let (tail_holding, flank_side) = if plan.is_some() {
            (false, 0.0)
        } else {
            let tail_holding = self.update_maneuver(
                me_pos,
                target,
                dt,
                bot_tick,
                profile,
                suppress_human_extend,
                outer_radius,
            );
            let flank_side =
                self.update_flank_stagger(me, target, entities, tail_holding, dt, bot_tick);
            (tail_holding, flank_side)
        };

        let dist_to_target = target
            .map(|t| v_len(v_sub([t.x, t.y, t.z], me_pos)))
            .unwrap_or(f32::INFINITY);
        let state_elapsed = (self.state_duration - self.state_timer).max(0.0);
        let state_progress = if self.state_duration > 1e-3 {
            (state_elapsed / self.state_duration).clamp(0.0, 1.0)
        } else {
            0.0
        };
        let raw_boost = if human_chasing {
            false
        } else {
            plan.as_ref().map_or(
                profile.allow_boost
                    && self.maneuver == BotManeuver::GetAway
                    && state_elapsed < 0.55
                    && dist_to_target < 135.0,
                |p| p.boost,
            )
        };
        let boost_active = self.resolve_carriers_boost(raw_boost, dt);

        let (target_heading, target_speed) = self.target_heading();
        let aim_error = deterministic_aim_error(self.seed as u32, bot_tick, profile.aim_error_m);
        let steering_ctx = SteeringContext {
            maneuver: self.maneuver,
            state_progress,
            tail_holding,
            boost_active,
            heading: self.heading,
            bot_vel: self.vel,
            preferred_up: self.preferred_up,
            orbit_sign: self.orbit_sign,
            alt_bias: self.alt_bias,
            clock_secs: self.clock_secs,
            break_dir: self.break_dir,
            cutback_dir: self.cutback_dir,
            pass_side: self.pass_side,
            flank_side,
            target_vel: self.target_vel,
            target_heading,
            target_speed,
            aim_error,
        };
        let (mut goal_dir, mut goal_speed) = match &plan {
            Some(p) => (p.dir, p.speed),
            None => compute_goal_direction_and_speed(&steering_ctx, me_pos, target, profile),
        };
        if human_chasing && !self.launch_phase {
            let chase_cap = match self.difficulty {
                BotDifficulty::Easy => HUMAN_CHASE_EASY_SPEED_CAP,
                BotDifficulty::Normal => HUMAN_CHASE_NORMAL_SPEED_CAP,
                BotDifficulty::Hard => f32::INFINITY,
            };
            goal_speed = goal_speed.min(chase_cap);
        }
        let clean_launch = plan.as_ref().is_some_and(|p| p.clean_launch);
        let quiet = plan.as_ref().is_some_and(|p| p.quiet);

        let sep = compute_separation(me, entities);
        let rearming =
            !self.launch_phase && me.character == KIND_BOMBER && self.needs_torpedo_rearm();
        let bound = if rearming {
            compute_outer_arena_pull(me_pos, outer_radius)
        } else if let Some(t) = target {
            let rel = v_sub(me_pos, [t.x, t.y, t.z]);
            let engagement_pull = compute_arena_pull(rel, profile.arena_soft_radius + 70.0);
            let outer_arena_pull = compute_outer_arena_pull(me_pos, outer_radius);
            v_add(v_scale(engagement_pull, 0.9), outer_arena_pull)
        } else {
            compute_arena_pull(me_pos, profile.arena_soft_radius)
        };
        // Inside the hangar a full-strength shove would push the outer bots into the side walls.
        goal_dir = v_add(goal_dir, v_scale(sep, if clean_launch { 0.2 } else { 0.8 }));
        if !clean_launch {
            goal_dir = v_add(goal_dir, v_scale(bound, 1.8));
            let obs_push = compute_obstacle_avoidance(map.obstacles(), me_pos);
            goal_dir = v_add(goal_dir, v_scale(obs_push, 2.2));
            if !self.launch_phase && !map.is_in_hangar_zone(me_pos) {
                let mut lookahead = (self.cmd_speed * 1.8).max(180.0);
                if rearming {
                    let rearm = pick_rearm_point(map, me.team, me_pos);
                    lookahead = lookahead.min(v_len(v_sub(rearm, me_pos)).max(45.0));
                }
                let heading_probe = map.probe_hull_clearance(
                    me_pos,
                    v_add(me_pos, v_scale(self.heading, lookahead)),
                    30.0,
                );
                let goal_probe = map.probe_hull_clearance(
                    me_pos,
                    v_add(me_pos, v_scale(v_norm(goal_dir), lookahead)),
                    30.0,
                );
                let hit = match (heading_probe, goal_probe) {
                    (Some(a), Some(b)) => Some(if a.0 <= b.0 { a } else { b }),
                    (a, b) => a.or(b),
                };
                if let Some((t, normal)) = hit {
                    // On a subsystem strafe run, peel off instead of hovering against the hull.
                    if t < 0.65
                        && let Some(tgt) = target
                        && target_is_static_or_torpedo(tgt)
                        && tgt.character != KIND_TORPEDO
                    {
                        self.start_extend(me_pos, [tgt.x, tgt.y, tgt.z], EXTEND_SECS);
                        goal_dir = v_add(self.extend_dir, v_scale(normal, 3.0));
                    } else if t < 0.35 {
                        // Imminent hull contact: prioritize immediate normal breakaway.
                        goal_dir = normal;
                    } else {
                        let weight = 2.5 + (1.0 - t) * 6.0;
                        let inward = v_dot(goal_dir, normal);
                        if inward < 0.0 {
                            goal_dir = v_sub(goal_dir, v_scale(normal, inward));
                        }
                        goal_dir = v_add(goal_dir, v_scale(normal, weight));
                    }
                }
            }
        }
        goal_dir = v_norm(goal_dir);

        self.heading = step_heading_smooth(
            self.heading,
            &mut self.ang_vel,
            goal_dir,
            profile.max_turn_rate_rad,
            profile.turn_smoothing_rate,
            self.preferred_up,
            dt,
        );

        let (effective_goal_speed, effective_max_speed) = if boost_active {
            // Server multiplies thrust by `max_speed * boost_multiplier` when BTN_BOOST is set;
            // normalize against the boosted cap so commanded speed matches actual speed.
            (goal_speed * boost_multiplier, max_speed * boost_multiplier)
        } else {
            (goal_speed, max_speed)
        };
        let speed_rate = if effective_goal_speed < self.cmd_speed {
            profile.speed_accel * 2.2
        } else {
            profile.speed_accel
        };
        let max_delta = speed_rate * dt;
        let delta_spd = (effective_goal_speed - self.cmd_speed).clamp(-max_delta, max_delta);
        self.cmd_speed = (self.cmd_speed + delta_spd).clamp(MIN_CMD_SPEED, effective_max_speed);

        let desired_vel = v_scale(self.heading, self.cmd_speed);
        let (tx, ty, tz) = velocity_to_thrust_at(desired_vel, effective_max_speed);
        let (nose_oct_x, nose_oct_y) = {
            let (ox, oy) = rules_space::encode_aim_oct(self.heading);
            if (ox, oy) == (0, 0) { (1, 0) } else { (ox, oy) }
        };
        let mut input = BasicInput {
            move_x: tx,
            move_y: tz,
            aim_x: 0,
            aim_y: 0,
            buttons: 0,
            aim_oct_x: 0,
            aim_oct_y: 0,
            space_shield_cmd: 0,
            space_roll: 0,
            space_missile_target: 0,
            space_nose_oct_x: nose_oct_x,
            space_nose_oct_y: nose_oct_y,
        };
        if boost_active {
            input.buttons |= BTN_BOOST;
        }

        if let Some(t) = target {
            let t_pos = [t.x, t.y, t.z];
            let to_t = v_sub(t_pos, me_pos);
            let dist = v_len(to_t);
            if dist > 0.1 {
                let lead_pt = v_add(t_pos, aim_error);
                let dir_to_lead = v_norm(v_sub(lead_pt, me_pos));
                input.aim_x = axis_to_i8(dir_to_lead[0]);
                input.aim_y = axis_to_i8(-dir_to_lead[2]);
                let (ox, oy) = rules_space::encode_aim_oct(dir_to_lead);
                // `(0, 0)` means "no aim" to the server.
                (input.aim_oct_x, input.aim_oct_y) =
                    if (ox, oy) == (0, 0) { (1, 0) } else { (ox, oy) };
                if quiet {
                    return (input, ty);
                }
                if target_is_static_or_torpedo(t) {
                    self.fire_at_carrier_target(
                        &mut input,
                        me,
                        t,
                        entities,
                        dist,
                        v_dot(self.heading, dir_to_lead),
                        bot_tick,
                        profile,
                        map,
                    );
                    return (input, ty);
                }

                let offensive =
                    matches!(self.maneuver, BotManeuver::Attack | BotManeuver::GetBehind);
                let on_solution = offensive
                    && dist <= profile.fire_range
                    && v_dot(self.heading, dir_to_lead) >= profile.fire_min_cos;
                if profile.fire_delay_secs > 0.0 {
                    if on_solution {
                        self.fire_solution_secs =
                            (self.fire_solution_secs + dt).min(profile.fire_delay_secs);
                    } else {
                        self.fire_solution_secs = (self.fire_solution_secs - 2.0 * dt).max(0.0);
                    }
                }
                let fire_ready = profile.fire_delay_secs <= 0.0
                    || self.fire_solution_secs >= profile.fire_delay_secs - 1e-4;
                if on_solution
                    && fire_ready
                    && self.burst_cooldown <= 0.0
                    && (u64::from(bot_tick) + self.seed).is_multiple_of(profile.fire_cadence)
                {
                    input.buttons |= BTN_FIRE;
                    self.turn_fight_timer = 0.0;
                    self.burst_fired += 1;
                    if self.burst_fired >= profile.burst_shots {
                        self.burst_fired = 0;
                        self.burst_cooldown = profile.burst_pause_secs;
                    }
                }
            }
        }

        (input, ty)
    }

    /// Carrier bots launch out of the hangar along its axis instead of the patrol seed heading.
    fn begin_launch(&mut self, map: &SpaceMap) {
        self.heading = map.launch_direction(self.team);
        self.ang_vel = [0.0; 3];
        self.launch_phase = true;
        self.launch_timer = 0.0;
    }

    fn start_extend(&mut self, me_pos: [f32; 3], threat_pos: [f32; 3], secs: f32) {
        let away = v_norm(v_sub(me_pos, threat_pos));
        let side = v_scale(lateral_axis(away), self.orbit_sign);
        self.extend_dir = v_norm(v_add(
            v_scale(away, 0.8),
            v_add(v_scale(side, 0.5), [0.0, 0.2 * self.alt_bias.signum(), 0.0]),
        ));
        self.extend_timer = secs;
        self.turn_fight_timer = 0.0;
    }

    /// Carriers-mode boost policy: Easy never boosts; Normal gets a 2.5 s burst then >= 8 s
    /// cooldown; Hard is unchanged.
    fn resolve_carriers_boost(&mut self, raw_boost: bool, dt: f32) -> bool {
        match self.difficulty {
            BotDifficulty::Easy => {
                self.boost_burst_secs = 0.0;
                self.boost_cooldown_secs = 0.0;
                false
            }
            BotDifficulty::Normal => {
                if self.boost_cooldown_secs > 0.0 {
                    self.boost_cooldown_secs = (self.boost_cooldown_secs - dt).max(0.0);
                    self.boost_burst_secs = 0.0;
                    return false;
                }
                if raw_boost {
                    if self.boost_burst_secs + dt <= NORMAL_BOOST_BURST_MAX_SECS + 1e-4 {
                        self.boost_burst_secs += dt;
                        return true;
                    }
                    self.boost_burst_secs = 0.0;
                    self.boost_cooldown_secs = NORMAL_BOOST_COOLDOWN_SECS;
                    return false;
                }
                if self.boost_burst_secs > 0.0 {
                    self.boost_burst_secs = 0.0;
                    self.boost_cooldown_secs = NORMAL_BOOST_COOLDOWN_SECS;
                }
                false
            }
            BotDifficulty::Hard => raw_boost,
        }
    }

    fn extend_plan(
        &self,
        profile: DifficultyProfile,
        human_chasing: bool,
        max_speed: f32,
    ) -> CarrierPlan {
        let speed = if human_chasing {
            profile.attack_speed
        } else {
            max_speed
        };
        CarrierPlan::steer(self.extend_dir, speed, !human_chasing)
    }

    /// Carriers-map overrides in priority order: hangar launch, bomber rearm, boost extend,
    /// direct assault on torpedoes/subsystems. `None` leaves the dogfight machine in charge.
    #[allow(clippy::too_many_arguments)]
    fn carrier_plan(
        &mut self,
        me: DecodedEntity,
        target: Option<DecodedEntity>,
        dt: f32,
        profile: DifficultyProfile,
        suppress_human_extend: bool,
        human_chasing: bool,
        max_speed: f32,
        map: &SpaceMap,
    ) -> Option<CarrierPlan> {
        let me_pos = [me.x, me.y, me.z];
        self.torpedo_cd = (self.torpedo_cd - dt).max(0.0);
        self.extend_timer = (self.extend_timer - dt).max(0.0);

        if self.launch_phase {
            self.launch_timer += dt;
            let aurora = me.team == TEAM_AURORA;
            let cleared = if aurora {
                me_pos[0] <= map.aurora_hangar_clear_x()
                    || self.launch_timer >= AURORA_LAUNCH_MAX_SECS
            } else {
                self.launch_timer >= BASTION_LAUNCH_SECS
            };
            if cleared {
                self.launch_phase = false;
            } else {
                return Some(CarrierPlan {
                    dir: if aurora {
                        map.aurora_launch_direction()
                    } else {
                        map.launch_direction(me.team)
                    },
                    speed: LAUNCH_SPEED,
                    boost: false,
                    clean_launch: aurora,
                    quiet: true,
                });
            }
        }

        if me.character == KIND_BOMBER && self.needs_torpedo_rearm() {
            let home = pick_rearm_point(map, me.team, me_pos);
            let to_home = v_sub(home, me_pos);
            let far = v_len(to_home) > 400.0;
            return Some(CarrierPlan::steer(
                v_norm(to_home),
                if far { max_speed } else { profile.attack_speed },
                far,
            ));
        }

        if suppress_human_extend {
            self.extend_timer = 0.0;
            self.turn_fight_timer = 0.0;
            return None;
        }

        if self.extend_timer > 0.0 {
            return Some(self.extend_plan(profile, human_chasing, max_speed));
        }

        let t = target?;
        let t_pos = [t.x, t.y, t.z];
        let to_t = v_sub(t_pos, me_pos);
        let dist = v_len(to_t).max(0.1);
        let dir = v_scale(to_t, 1.0 / dist);

        if !target_is_static_or_torpedo(t) {
            // A turn fight that never gets the nose on target is broken with a boosted extension.
            if dist < TURN_FIGHT_DIST && v_dot(self.heading, dir) < TURN_FIGHT_MAX_COS {
                self.turn_fight_timer += dt;
            } else {
                self.turn_fight_timer = 0.0;
            }
            if self.turn_fight_timer > profile.stalemate_secs {
                let secs = 2.5 + hash_unit_f32((self.seed as u32) ^ me.id as u32);
                self.start_extend(me_pos, t_pos, secs);
                return Some(self.extend_plan(profile, human_chasing, max_speed));
            }
            return None;
        }

        if t.character == KIND_TORPEDO {
            let lead = v_add(t_pos, v_scale(self.target_vel, (dist / max_speed).min(3.0)));
            let boost = dist > 150.0;
            return Some(CarrierPlan::steer(
                v_norm(v_sub(lead, me_pos)),
                if boost {
                    max_speed
                } else {
                    profile.attack_speed
                },
                boost,
            ));
        }

        let extend_dist = if me.character == KIND_BOMBER {
            320.0
        } else {
            200.0
        };
        if t.character == KIND_CARRIER_ENGINE {
            let outward = subsystem_outward(map, t);
            let from_engine = v_sub(me_pos, t_pos);
            let aft_cos = v_dot(from_engine, outward) / dist;
            if aft_cos < 0.45 || !self.subsystem_los_clear(map, me_pos, t) {
                let perp = [-outward[2], 0.0, outward[0]];
                let lat = v_dot(from_engine, perp);
                let waypoint = if aft_cos < 0.0 && lat.abs() < 380.0 {
                    let side = if lat.abs() > 10.0 {
                        lat.signum()
                    } else {
                        self.orbit_sign
                    };
                    v_add(
                        v_add(t_pos, v_scale(outward, 260.0)),
                        v_scale(perp, side * 450.0),
                    )
                } else {
                    v_add(t_pos, v_scale(outward, STERN_APPROACH_DIST))
                };
                let to_wp = v_sub(waypoint, me_pos);
                let wp_dist = v_len(to_wp);
                let boost = wp_dist > 400.0;
                return Some(CarrierPlan::steer(
                    v_norm(to_wp),
                    if boost {
                        max_speed
                    } else {
                        profile.attack_speed
                    },
                    boost,
                ));
            }
        }

        let effective_dist = if t.character == KIND_CARRIER_CORE {
            core_hull_surface(map, me_pos, t).map_or(dist, |(_, d)| d)
        } else {
            dist
        };
        if effective_dist < extend_dist {
            self.start_extend(me_pos, t_pos, EXTEND_SECS);
            return Some(self.extend_plan(profile, human_chasing, max_speed));
        }
        Some(CarrierPlan::steer(dir, profile.attack_speed, false))
    }

    /// Torpedo intercept, bomber torpedo runs and laser passes against subsystems and unlocked core.
    #[allow(clippy::too_many_arguments)]
    fn fire_at_carrier_target(
        &mut self,
        input: &mut BasicInput,
        me: DecodedEntity,
        target: DecodedEntity,
        entities: &[DecodedEntity],
        dist: f32,
        cos: f32,
        bot_tick: u32,
        profile: DifficultyProfile,
        map: &SpaceMap,
    ) {
        let cadence = (u64::from(bot_tick) + self.seed).is_multiple_of(profile.fire_cadence);
        if target.character == KIND_TORPEDO {
            if dist < 450.0 && cos >= 0.90 && cadence {
                input.buttons |= BTN_FIRE;
            }
            if self.missiles_remaining() > 0
                && target.owner != 0
                && let (Some(lock_range), Some(cooldown)) = (
                    self.weapons.missile_lock_range,
                    self.weapons.missile_cooldown,
                )
                && dist < lock_range
                && cos >= 0.94
                && self.torpedo_cd <= 0.0
            {
                input.buttons |= BTN_FIRE_MISSILE;
                input.space_missile_target = target.owner;
                self.torpedo_cd = cooldown;
            }
            return;
        }
        if subsystem_is_immune(target, entities) {
            return;
        }
        let me_pos = [me.x, me.y, me.z];
        let effective_dist = if target.character == KIND_CARRIER_CORE {
            let Some((_, surface_dist)) = core_hull_surface(map, me_pos, target) else {
                return;
            };
            surface_dist
        } else {
            dist
        };
        if !self.subsystem_los_clear(map, me_pos, target) {
            return;
        }
        if me.character == KIND_BOMBER
            && self.torpedoes_remaining() > 0
            && self.torpedo_cd <= 0.0
            && let (Some(lock_range), Some(cooldown)) = (
                self.weapons.torpedo_lock_range,
                self.weapons.torpedo_cooldown,
            )
            && (TORPEDO_MIN_RANGE..=lock_range).contains(&effective_dist)
            && cos >= 0.94
        {
            input.buttons |= BTN_FIRE_MISSILE;
            self.torpedo_cd = cooldown + 0.2;
            self.start_extend(me_pos, [target.x, target.y, target.z], EXTEND_SECS);
        }
        if effective_dist <= 420.0 && cos >= 0.94 && cadence {
            input.buttons |= BTN_FIRE;
        }
    }

    fn segment_blocked_by_asteroid(map: &SpaceMap, from: [f32; 3], to: [f32; 3]) -> bool {
        let ab = v_sub(to, from);
        let ab_sq = v_dot(ab, ab);
        map.obstacles().iter().filter(|o| !o.is_station).any(|o| {
            let t = if ab_sq > 1e-6 {
                (v_dot(v_sub(o.center, from), ab) / ab_sq).clamp(0.0, 1.0)
            } else {
                0.0
            };
            let closest = v_add(from, v_scale(ab, t));
            let d = v_sub(closest, o.center);
            v_dot(d, d) <= o.radius * o.radius
        })
    }

    /// Mirrors server `pick_torpedo_target` LOS check against `pos + outward * (radius * 0.6)`,
    /// and for an unlocked internal core checks surface LOS to `hull_of_team(target.team)`.
    fn subsystem_los_clear(&self, map: &SpaceMap, from: [f32; 3], target: DecodedEntity) -> bool {
        if target.character == KIND_CARRIER_CORE {
            let Some((surface_pt, _)) = core_hull_surface(map, from, target) else {
                return false;
            };
            let other = other_hull(map.hull_of_team(target.team));
            if map
                .sweep_hull(other, from.into(), surface_pt.into(), 0.0)
                .is_some()
            {
                return false;
            }
            return !Self::segment_blocked_by_asteroid(map, from, surface_pt);
        }
        let radius = match target.character {
            KIND_SHIELD_GEN => 35.0,
            KIND_CARRIER_TURRET => 28.0,
            KIND_CARRIER_ENGINE => 32.0,
            _ => 0.0,
        };
        let outward = subsystem_outward(map, target);
        let los_target = v_add(
            [target.x, target.y, target.z],
            v_scale(outward, radius * 0.6),
        );
        if map.raycast_hulls(from, los_target).is_some() {
            return false;
        }
        !Self::segment_blocked_by_asteroid(map, from, los_target)
    }

    fn reset_kinematics(&mut self, map: &SpaceMap) {
        self.prev_alive = false;
        self.prev_pos = None;
        self.vel = [0.0; 3];
        self.ang_vel = [0.0; 3];
        self.cmd_speed = self.profile(self.difficulty).patrol_speed;
        self.last_snap_tick = None;
        self.last_target_tick = None;
        self.maneuver = BotManeuver::Patrol;
        self.cutback_dir = None;
        self.state_timer = 0.0;
        self.state_duration = 0.0;
        self.stalemate_timer = 0.0;
        self.tail_timer = 0.0;
        self.damage_accum = 0.0;
        self.burst_cooldown = 0.0;
        self.burst_fired = 0;
        self.pass_side = [0.0; 3];
        self.flank_timer = 0.0;
        self.flank_cooldown = 0.0;
        self.boost_burst_secs = 0.0;
        self.boost_cooldown_secs = 0.0;
        self.fire_solution_secs = 0.0;
        self.prev_human_pos = None;
        self.prev_human_tick = None;
        self.human_vel = [0.0; 3];
        self.begin_launch(map);
    }

    fn on_respawn(
        &mut self,
        me: DecodedEntity,
        me_pos: [f32; 3],
        snapshot_tick: u32,
        profile: DifficultyProfile,
        map: &SpaceMap,
    ) {
        self.prev_alive = true;
        self.team = me.team;
        if map.is_in_team_hangar_zone(me.team, me_pos.into()) {
            self.begin_launch(map);
        } else {
            self.launch_phase = false;
        }
        self.torpedo_cd = 0.0;
        self.extend_timer = 0.0;
        self.turn_fight_timer = 0.0;
        self.boost_burst_secs = 0.0;
        self.boost_cooldown_secs = 0.0;
        self.fire_solution_secs = 0.0;
        self.prev_pos = Some(me_pos);
        self.vel = [0.0; 3];
        self.ang_vel = [0.0; 3];
        self.cmd_speed = profile.patrol_speed;
        self.tail_timer = 0.0;
        self.damage_accum = 0.0;
        self.prev_hp = me.hp;
        self.prev_shield = me.shield;
        self.last_snap_tick = Some(snapshot_tick);
    }

    fn update_self_kinematics(
        &mut self,
        me: DecodedEntity,
        snapshot_tick: u32,
        tick_hz: u16,
        profile: DifficultyProfile,
        boost_speed: f32,
        map: &SpaceMap,
    ) -> f32 {
        let me_pos = [me.x, me.y, me.z];
        if !self.prev_alive && me.alive {
            self.on_respawn(me, me_pos, snapshot_tick, profile, map);
            return 0.0;
        }

        let damage_drop = (self.prev_hp - me.hp).max(0.0) + (self.prev_shield - me.shield).max(0.0);
        self.prev_hp = me.hp;
        self.prev_shield = me.shield;
        self.prev_alive = true;

        let snap_dt = match self.last_snap_tick {
            Some(prev) if snapshot_tick > prev => {
                (snapshot_tick - prev) as f32 / f32::from(tick_hz.max(1))
            }
            None => {
                self.last_snap_tick = Some(snapshot_tick);
                self.prev_pos = Some(me_pos);
                return damage_drop;
            }
            _ => return damage_drop,
        };
        self.last_snap_tick = Some(snapshot_tick);

        if let Some(prev) = self.prev_pos {
            let delta = v_sub(me_pos, prev);
            let max_jump = boost_speed * TELEPORT_SPEED_FACTOR * snap_dt.max(0.05);
            if v_len(delta) > max_jump {
                // Round resets (and missed dead snapshots) respawn alive ships straight back into
                // their carrier hangar without a `!me.alive` frame; re-enter launch phase so the
                // bot exits the bay instead of steering through the hangar walls.
                if map.is_in_team_hangar_zone(me.team, me_pos.into()) {
                    self.on_respawn(me, me_pos, snapshot_tick, profile, map);
                    return 0.0;
                }
                self.vel = [0.0; 3];
            } else {
                let inst = v_clamp_len(v_scale(delta, 1.0 / snap_dt.max(0.01)), MAX_EST_SPEED);
                self.vel = v_lerp(self.vel, inst, 0.55);
            }
        }
        self.prev_pos = Some(me_pos);
        damage_drop
    }

    fn update_human_kinematics(
        &mut self,
        own_player_id: Option<u32>,
        entities: &[DecodedEntity],
        snapshot_tick: u32,
        tick_hz: u16,
        boost_speed: f32,
    ) -> Option<DecodedEntity> {
        let human = own_player_id.and_then(|owner| {
            entities
                .iter()
                .copied()
                .find(|e| e.alive && e.owner == owner && e.character <= KIND_BOMBER)
        });
        let Some(h) = human else {
            self.prev_human_pos = None;
            self.prev_human_tick = None;
            self.human_vel = [0.0; 3];
            return None;
        };

        let h_pos = [h.x, h.y, h.z];
        let snap_dt = match self.prev_human_tick {
            Some(prev) if snapshot_tick == prev => return Some(h),
            Some(prev) if snapshot_tick > prev => {
                (snapshot_tick - prev) as f32 / f32::from(tick_hz.max(1))
            }
            _ => {
                self.prev_human_pos = Some(h_pos);
                self.prev_human_tick = Some(snapshot_tick);
                self.human_vel = [0.0; 3];
                return Some(h);
            }
        };

        if let Some(prev) = self.prev_human_pos {
            let delta = v_sub(h_pos, prev);
            // Respawn or teleport jump: reset velocity instead of poisoning chase detection.
            if v_len(delta) > boost_speed * snap_dt * 1.5 {
                self.human_vel = [0.0; 3];
            } else {
                self.human_vel = v_clamp_len(v_scale(delta, 1.0 / snap_dt), MAX_EST_SPEED);
            }
        }
        self.prev_human_pos = Some(h_pos);
        self.prev_human_tick = Some(snapshot_tick);
        Some(h)
    }

    fn is_human_chasing(&self, me: DecodedEntity, human: Option<DecodedEntity>) -> bool {
        if self.difficulty == BotDifficulty::Hard {
            return false;
        }
        let Some(h) = human else {
            return false;
        };
        if !h.alive || h.team == 0 || h.team == me.team {
            return false;
        }
        let h_to_bot = v_sub([me.x, me.y, me.z], [h.x, h.y, h.z]);
        let dist = v_len(h_to_bot);
        if dist <= 1e-3 || dist > HUMAN_CHASE_RANGE {
            return false;
        }
        let human_speed = v_len(self.human_vel);
        let bot_speed = v_len(self.vel);
        if human_speed <= HUMAN_CHASE_MIN_SPEED || bot_speed <= 1e-3 {
            return false;
        }
        let h_to_bot_dir = v_scale(h_to_bot, 1.0 / dist);
        let human_vel_dir = v_scale(self.human_vel, 1.0 / human_speed);
        let bot_vel_dir = v_scale(self.vel, 1.0 / bot_speed);
        v_dot(human_vel_dir, h_to_bot_dir) > HUMAN_CHASE_HUMAN_MIN_COS
            && v_dot(bot_vel_dir, h_to_bot_dir) > HUMAN_CHASE_BOT_MIN_COS
    }

    fn update_target_kinematics(
        &mut self,
        target: DecodedEntity,
        snapshot_tick: u32,
        tick_hz: u16,
        boost_speed: f32,
    ) {
        let t_pos = [target.x, target.y, target.z];
        if self.tracked_target != Some(target.id) {
            self.tracked_target = Some(target.id);
            self.target_lock_timer = 0.0;
            self.last_target_tick = Some(snapshot_tick);
            self.prev_target_pos = Some(t_pos);
            self.target_vel = [0.0; 3];
            self.pass_side = [0.0; 3];
            self.stalemate_timer = 0.0;
            self.tail_timer = 0.0;
            self.flank_timer = 0.0;
            self.flank_cooldown = 0.0;
            self.fire_solution_secs = 0.0;
            return;
        }
        let snap_dt = match self.last_target_tick {
            Some(prev) if snapshot_tick > prev => {
                (snapshot_tick - prev) as f32 / f32::from(tick_hz.max(1))
            }
            None => {
                self.last_target_tick = Some(snapshot_tick);
                self.prev_target_pos = Some(t_pos);
                return;
            }
            _ => return,
        };
        self.last_target_tick = Some(snapshot_tick);

        let Some(prev) = self.prev_target_pos else {
            self.prev_target_pos = Some(t_pos);
            return;
        };
        let delta = v_sub(t_pos, prev);
        let d = v_len(delta);
        if d > 1e-3 {
            let max_jump = boost_speed * TELEPORT_SPEED_FACTOR * snap_dt.max(0.05) * 4.0;
            if d > max_jump {
                self.target_vel = [0.0; 3];
            } else {
                let inst = v_clamp_len(v_scale(delta, 1.0 / snap_dt.max(0.01)), MAX_EST_SPEED);
                self.target_vel = v_lerp(self.target_vel, inst, 0.35);
                if v_len(self.target_vel) > 15.0 {
                    self.last_target_dir = v_norm(self.target_vel);
                }
            }
            self.prev_target_pos = Some(t_pos);
        } else {
            self.target_vel = v_scale(self.target_vel, 0.92);
        }
    }

    /// Carrier Assault targeting: Easy/Normal fighters prioritize (1) torpedoes, (2) a nearby
    /// human player up to the per-difficulty attacker cap, (3) enemy shield generators, then
    /// existing fighter logic. Bombers and Hard fighters follow shield-stage immunity rules.
    fn pick_carrier_target(
        &self,
        me: DecodedEntity,
        own_player_id: Option<u32>,
        entities: &[DecodedEntity],
        map: &SpaceMap,
    ) -> Option<DecodedEntity> {
        let me_pos = [me.x, me.y, me.z];
        let dist_to = |e: &DecodedEntity| v_len(v_sub([e.x, e.y, e.z], me_pos));
        let enemies = || {
            entities.iter().copied().filter(|e| {
                e.alive
                    && e.team != 0
                    && e.team != me.team
                    && e.character != KIND_PLASMA
                    && (e.aux & 0b11) == 0
            })
        };
        let nearest = |it: &mut dyn Iterator<Item = DecodedEntity>| {
            it.min_by(|a, b| dist_to(a).total_cmp(&dist_to(b)))
        };
        let weakest = |it: &mut dyn Iterator<Item = DecodedEntity>| {
            it.min_by(|a, b| {
                (dist_to(a) + a.hp + a.shield).total_cmp(&(dist_to(b) + b.hp + b.shield))
            })
        };
        let is_ship = |e: &DecodedEntity| e.character <= KIND_BOMBER;

        if me.character == KIND_BOMBER {
            return weakest(&mut enemies().filter(|e| e.character == KIND_SHIELD_GEN))
                .or_else(|| {
                    weakest(&mut enemies().filter(|e| {
                        e.character == KIND_CARRIER_ENGINE && !subsystem_is_immune(*e, entities)
                    }))
                })
                .or_else(|| {
                    nearest(&mut enemies().filter(|e| {
                        e.character == KIND_CARRIER_CORE && !core_is_locked(e.team, entities)
                    }))
                })
                .or_else(|| {
                    weakest(&mut enemies().filter(|e| {
                        e.character == KIND_CARRIER_TURRET && !subsystem_is_immune(*e, entities)
                    }))
                })
                .or_else(|| nearest(&mut enemies().filter(is_ship)));
        }

        if let Some(torpedo) = nearest(&mut enemies().filter(|e| e.character == KIND_TORPEDO)) {
            return Some(torpedo);
        }

        let mut excluded_human_id: Option<u64> = None;
        if self.difficulty != BotDifficulty::Hard {
            if let Some(human_owner) = own_player_id
                && let Some(human) = enemies().find(|e| {
                    let engage_range = if self.tracked_target == Some(e.id) {
                        HUMAN_ENGAGE_HOLD_RANGE
                    } else {
                        HUMAN_ENGAGE_RANGE
                    };
                    is_ship(e)
                        && e.owner == human_owner
                        && dist_to(e) <= engage_range
                        && !map.is_in_team_hangar_zone(e.team, [e.x, e.y, e.z].into())
                })
            {
                let human_pos = [human.x, human.y, human.z];
                let d_me = v_sub(me_pos, human_pos);
                let my_dist_sq = v_dot(d_me, d_me);
                let closer_allies = entities
                    .iter()
                    .filter(|f| {
                        f.alive
                            && f.team == me.team
                            && f.character == KIND_FIGHTER
                            && f.id != me.id
                            && (f.aux & 0b11) == 0
                            && {
                                let d = v_sub([f.x, f.y, f.z], human_pos);
                                let d_sq = v_dot(d, d);
                                d_sq < my_dist_sq || (d_sq == my_dist_sq && f.id < me.id)
                            }
                    })
                    .count();
                if closer_allies < human_attacker_cap(self.difficulty) {
                    return Some(human);
                }
                excluded_human_id = Some(human.id);
            }

            if let Some(shield_gen) =
                nearest(&mut enemies().filter(|e| e.character == KIND_SHIELD_GEN))
            {
                return Some(shield_gen);
            }
        }

        let near_home = |e: &DecodedEntity| min_home_dist(map, me.team, [e.x, e.y, e.z]) < 1200.0;
        if let Some(bomber) = nearest(&mut enemies().filter(|e| {
            e.character == KIND_BOMBER && near_home(e) && Some(e.id) != excluded_human_id
        })) {
            return Some(bomber);
        }

        let locked = self
            .tracked_target
            .and_then(|id| enemies().find(|e| e.id == id && Some(e.id) != excluded_human_id));
        if let Some(locked) =
            locked.filter(|e| is_ship(e) && self.target_lock_timer < TARGET_LOCK_SECS)
        {
            return Some(locked);
        }
        let crowded = |e: &DecodedEntity| {
            let engaging = entities
                .iter()
                .filter(|f| {
                    f.alive
                        && f.team == me.team
                        && f.character == KIND_FIGHTER
                        && f.id != me.id
                        && v_len(v_sub([f.x, f.y, f.z], [e.x, e.y, e.z]))
                            < DOGFIGHT_CROWD_RADIUS.min(dist_to(e))
                })
                .count();
            engaging >= MAX_DOGFIGHT_ATTACKERS
        };
        let score = |e: &DecodedEntity| {
            let crowd_penalty = if e.character == KIND_FIGHTER && crowded(e) {
                600.0
            } else {
                0.0
            };
            let lock_bonus = if self.tracked_target == Some(e.id) {
                25.0
            } else {
                0.0
            };
            dist_to(e) + crowd_penalty - lock_bonus
        };
        let best_ship = enemies()
            .filter(|e| is_ship(e) && Some(e.id) != excluded_human_id)
            .min_by(|a, b| score(a).total_cmp(&score(b)));
        best_ship
            .or_else(|| nearest(&mut enemies().filter(|e| e.character == KIND_SHIELD_GEN)))
            .or_else(|| {
                nearest(&mut enemies().filter(|e| {
                    e.character == KIND_CARRIER_TURRET && !subsystem_is_immune(*e, entities)
                }))
            })
            .or_else(|| {
                nearest(
                    &mut enemies()
                        .filter(|e| is_stage1_subsystem(*e) && !subsystem_is_immune(*e, entities)),
                )
            })
            .or_else(|| {
                nearest(&mut enemies().filter(|e| {
                    e.character == KIND_CARRIER_CORE && !core_is_locked(e.team, entities)
                }))
            })
    }

    fn target_heading(&self) -> ([f32; 3], f32) {
        let t_spd = v_len(self.target_vel);
        let heading = if t_spd > 15.0 {
            v_scale(self.target_vel, 1.0 / t_spd)
        } else {
            self.last_target_dir
        };
        (heading, t_spd)
    }

    #[allow(clippy::too_many_arguments)]
    fn update_maneuver(
        &mut self,
        me_pos: [f32; 3],
        target: Option<DecodedEntity>,
        dt: f32,
        bot_tick: u32,
        profile: DifficultyProfile,
        suppress_human_extend: bool,
        outer_radius: f32,
    ) -> bool {
        let Some(t) = target else {
            self.maneuver = BotManeuver::Patrol;
            self.cutback_dir = None;
            self.state_timer = 0.0;
            self.state_duration = 0.0;
            self.stalemate_timer = 0.0;
            self.tail_timer = 0.0;
            self.pass_side = [0.0; 3];
            return false;
        };

        let t_pos = [t.x, t.y, t.z];
        let to_t = v_sub(t_pos, me_pos);
        let dist = v_len(to_t).max(0.1);
        let dir_to_target = v_scale(to_t, 1.0 / dist);
        let dot_to_target = v_dot(self.heading, dir_to_target);
        let (target_fwd, target_speed) = self.target_heading();
        let target_to_bot = v_scale(dir_to_target, -1.0);
        let in_target_front = v_dot(target_fwd, target_to_bot);
        let attacker_on_tail =
            dist < 145.0 && dot_to_target < -0.20 && target_speed > 20.0 && in_target_front > 0.55;

        let roll = hash_unit_f32((self.seed as u32) ^ bot_tick);
        let dur_roll = hash_unit_f32((self.seed as u32).wrapping_add(13) ^ bot_tick);
        let in_defensive = matches!(
            self.maneuver,
            BotManeuver::Evade | BotManeuver::ContinuousTurn | BotManeuver::GetAway
        );

        // Do not let an active GetBehind keep steering straight through a head-on player.
        if self.maneuver == BotManeuver::GetBehind && in_target_front > 0.35 {
            self.maneuver = BotManeuver::Attack;
            self.state_timer = 1.5;
            self.state_duration = 1.5;
        }

        // Latch a stable lateral pass plane on head-on approach so offset never flips or drops
        // mid-merge; clear it once separated or leaving Attack.
        if self.maneuver == BotManeuver::Attack && in_target_front > 0.15 && dist <= 285.0 {
            if v_len(self.pass_side) < 0.1 {
                self.pass_side = v_scale(lateral_axis(dir_to_target), self.orbit_sign);
            }
        } else if self.maneuver != BotManeuver::Attack || dist > 300.0 || in_target_front < -0.15 {
            self.pass_side = [0.0; 3];
        }

        if attacker_on_tail && !in_defensive {
            if self.evade_cooldown <= 0.0 {
                self.tail_timer += dt;
            }
        } else {
            self.tail_timer = (self.tail_timer - 1.5 * dt).max(0.0);
        }
        let tail_holding =
            attacker_on_tail && !in_defensive && self.tail_timer < profile.tail_patience_secs;

        if self.damage_accum >= profile.evade_damage_threshold
            && self.evade_cooldown <= 0.0
            && !in_defensive
        {
            let dur = match self.difficulty {
                BotDifficulty::Easy => 2.2,
                BotDifficulty::Normal => 2.8,
                BotDifficulty::Hard => 2.9,
            };
            self.enter_defensive(
                BotManeuver::Evade,
                me_pos,
                t_pos,
                dur,
                profile,
                suppress_human_extend,
                outer_radius,
            );
            return false;
        }

        if attacker_on_tail
            && self.tail_timer >= profile.tail_patience_secs
            && self.evade_cooldown <= 0.0
            && !in_defensive
        {
            let seq = self.maneuver_seq.wrapping_add(self.seed as u32);
            let (maneuver, dur) = match self.difficulty {
                BotDifficulty::Easy => {
                    if roll < 0.55 {
                        (BotManeuver::ContinuousTurn, 2.6 + dur_roll * 0.5)
                    } else {
                        (BotManeuver::Evade, 2.3)
                    }
                }
                BotDifficulty::Normal => {
                    if suppress_human_extend {
                        if seq.is_multiple_of(2) {
                            (BotManeuver::Evade, 2.9)
                        } else {
                            (BotManeuver::ContinuousTurn, 2.6)
                        }
                    } else {
                        match seq % 3 {
                            0 => (BotManeuver::GetAway, 2.6 + dur_roll * 0.4),
                            1 => (BotManeuver::Evade, 2.9),
                            _ => (BotManeuver::ContinuousTurn, 2.6),
                        }
                    }
                }
                BotDifficulty::Hard => match seq % 4 {
                    0 | 2 => (BotManeuver::Evade, 3.0),
                    1 => (BotManeuver::GetAway, 2.5 + dur_roll * 0.4),
                    _ => (BotManeuver::ContinuousTurn, 2.6),
                },
            };
            self.enter_defensive(
                maneuver,
                me_pos,
                t_pos,
                dur,
                profile,
                suppress_human_extend,
                outer_radius,
            );
            if maneuver == BotManeuver::GetAway {
                self.evade_cooldown = dur + profile.evade_cooldown;
            }
            return false;
        }

        let close_merge = if suppress_human_extend {
            dist < HUMAN_COLLISION_PEEL_DIST && dot_to_target > 0.15
        } else {
            dist < profile.close_pass_dist && dot_to_target > 0.15
        };
        let collision_risk = dist < 34.0 && !tail_holding;
        let tail_ram_risk = dist < 24.0 && tail_holding;
        let evade_head_on_ram =
            self.maneuver == BotManeuver::Evade && dist < 38.0 && dot_to_target > 0.35;
        let can_break_close = !matches!(self.maneuver, BotManeuver::GetAway | BotManeuver::Evade)
            || evade_head_on_ram;
        if (close_merge || collision_risk || tail_ram_risk) && can_break_close {
            let dur = if suppress_human_extend {
                HUMAN_COLLISION_PEEL_SECS
            } else {
                match self.difficulty {
                    BotDifficulty::Easy => 3.3 + dur_roll * 0.4,
                    BotDifficulty::Normal => 2.8 + dur_roll * 0.4,
                    BotDifficulty::Hard => 4.7 + dur_roll * 0.4,
                }
            };
            self.enter_defensive(
                BotManeuver::GetAway,
                me_pos,
                t_pos,
                dur,
                profile,
                suppress_human_extend,
                outer_radius,
            );
            return false;
        }

        // End GetAway early only after a real committed extension so passes are legible and
        // trackable before the bot turns back in for a counter-attack.
        if self.maneuver == BotManeuver::GetAway {
            let elapsed = self.state_duration - self.state_timer;
            let (min_elapsed, exit_dist) = if suppress_human_extend {
                (0.45, 95.0)
            } else {
                match self.difficulty {
                    BotDifficulty::Easy => (2.8, 280.0),
                    BotDifficulty::Normal => (2.5, 295.0),
                    BotDifficulty::Hard => (3.3, 330.0),
                }
            };
            if elapsed >= min_elapsed && dist > exit_dist {
                self.state_timer = 0.0;
            }
        }

        if suppress_human_extend || dot_to_target > 0.65 {
            self.stalemate_timer = 0.0;
        } else if in_defensive || tail_holding || self.flank_timer > 0.0 {
            // Do not accumulate stalemate while executing a committed break, flank setup, or tail hold.
        } else if dist < 190.0 && dot_to_target < 0.35 {
            self.stalemate_timer += dt;
        }

        if !suppress_human_extend && self.stalemate_timer >= profile.stalemate_secs && !in_defensive
        {
            let dur = match self.difficulty {
                BotDifficulty::Easy => 2.6,
                BotDifficulty::Normal => 2.5,
                BotDifficulty::Hard => 2.4,
            };
            self.enter_defensive(
                BotManeuver::GetAway,
                me_pos,
                t_pos,
                dur,
                profile,
                suppress_human_extend,
                outer_radius,
            );
            return false;
        }

        if self.state_timer > 0.0 {
            return tail_holding;
        }

        if in_defensive {
            if hash_u32((self.seed as u32) ^ bot_tick).is_multiple_of(2) {
                self.orbit_sign = -self.orbit_sign;
                self.preferred_up = [0.0, self.orbit_sign, 0.0];
            }
            self.pass_side = [0.0; 3];
            self.cutback_dir = None;
        }

        // Reserve GetBehind for true rear-hemisphere pursuit — never preempt head-on or abeam Attack passes.
        if self.difficulty != BotDifficulty::Easy
            && target_speed > 25.0
            && (110.0..240.0).contains(&dist)
            && in_target_front < 0.0
        {
            self.maneuver = BotManeuver::GetBehind;
            self.state_timer = 2.0;
            self.state_duration = 2.0;
        } else {
            self.maneuver = BotManeuver::Attack;
            let attack_dur = match self.difficulty {
                BotDifficulty::Easy => 2.4,
                BotDifficulty::Normal => 2.0,
                BotDifficulty::Hard => 1.8,
            };
            self.state_timer = attack_dur;
            self.state_duration = attack_dur;
        }
        tail_holding
    }

    fn update_flank_stagger(
        &mut self,
        me: DecodedEntity,
        target: Option<DecodedEntity>,
        entities: &[DecodedEntity],
        tail_holding: bool,
        dt: f32,
        bot_tick: u32,
    ) -> f32 {
        let Some(t) = target else {
            self.flank_timer = 0.0;
            return 0.0;
        };
        if self.maneuver != BotManeuver::Attack || tail_holding {
            self.flank_timer = 0.0;
            return 0.0;
        }

        let me_pos = [me.x, me.y, me.z];
        let t_pos = [t.x, t.y, t.z];
        let my_dist = v_len(v_sub(me_pos, t_pos));
        let my_rank = ((my_dist / 10.0) as u32, me.owner);
        let rival_closer = entities.iter().any(|other| {
            if !other.alive || other.owner == me.owner || other.id == t.id {
                return false;
            }
            let other_dist = v_len(v_sub([other.x, other.y, other.z], t_pos));
            other_dist < 175.0 && ((other_dist / 10.0) as u32, other.owner) < my_rank
        });

        let was_flanking = self.flank_timer > 0.0;
        self.flank_timer = (self.flank_timer - dt).max(0.0);

        if was_flanking {
            if !rival_closer || my_dist < 95.0 {
                self.flank_timer = 0.0;
                return 0.0;
            }
            if self.flank_timer <= 0.0 {
                self.flank_cooldown = 2.2 + hash_unit_f32((self.seed as u32) ^ bot_tick) * 0.8;
                return 0.0;
            }
            return self.flank_sign;
        }

        if rival_closer && self.flank_cooldown <= 0.0 && (105.0..=320.0).contains(&my_dist) {
            let dur = 2.0 + hash_unit_f32((self.seed as u32).wrapping_add(31) ^ bot_tick);
            self.flank_timer = dur;
            self.flank_sign = if (self.seed as u32)
                .wrapping_add(self.maneuver_seq)
                .is_multiple_of(2)
            {
                1.0
            } else {
                -1.0
            };
            self.pass_side = [0.0; 3];
            return self.flank_sign;
        }

        0.0
    }

    fn vertical_sign(&self, rel_y: f32) -> f32 {
        if rel_y > 30.0 {
            -1.0
        } else if rel_y < -30.0 || self.alt_bias >= 0.0 {
            1.0
        } else {
            -1.0
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn enter_defensive(
        &mut self,
        maneuver: BotManeuver,
        my_pos: [f32; 3],
        target_pos: [f32; 3],
        duration: f32,
        profile: DifficultyProfile,
        turning_fight: bool,
        outer_radius: f32,
    ) {
        self.maneuver_seq = self.maneuver_seq.wrapping_add(1);
        let away = v_norm(v_sub(my_pos, target_pos));
        let side = lateral_axis(away);
        let v_sign = self.vertical_sign(my_pos[1] - target_pos[1]);
        self.alt_bias = -self.alt_bias;
        let pull = v_add(
            v_scale(
                compute_arena_pull(v_sub(my_pos, target_pos), profile.arena_soft_radius + 70.0),
                0.7,
            ),
            compute_outer_arena_pull(my_pos, outer_radius),
        );
        let orbit = self.orbit_sign;
        let make_dir = |(fwd, lat, vert): (f32, f32, f32)| {
            let raw = v_add(
                v_scale(away, fwd),
                v_add(v_scale(side, lat * orbit), [0.0, vert * v_sign, 0.0]),
            );
            v_norm(v_add(raw, pull))
        };

        let seq = self.maneuver_seq.wrapping_add(self.seed as u32);
        let (weights, cutback_weights) = match maneuver {
            BotManeuver::GetAway => {
                let close_now = v_len(v_sub(my_pos, target_pos)) < profile.close_pass_dist;
                let pick = seq % 4;
                let w = match (self.difficulty, pick) {
                    (BotDifficulty::Easy, 0 | 1) if !close_now => (0.88, 0.36, 0.12),
                    (BotDifficulty::Easy, 0..=2) | (_, 1) => (0.76, 0.54, profile.close_pass_climb),
                    (_, 0) => (0.86, 0.40, 0.14),
                    _ => (0.78, 0.48, profile.close_pass_climb + 0.10),
                };
                (w, None)
            }
            BotManeuver::Evade => {
                let sw = profile.evade_side_weight;
                let pick = hash_u32(seq ^ 0x9e37_79b9) % 3;
                let is_feint = (self.difficulty == BotDifficulty::Normal && pick == 0)
                    || (self.difficulty == BotDifficulty::Hard && pick != 2);
                if turning_fight {
                    // Turning fight against the human: break laterally instead of running away.
                    if is_feint {
                        ((0.25, 0.90, 0.24), Some((0.30, -0.85, -0.22)))
                    } else if (self.difficulty == BotDifficulty::Easy && pick != 0)
                        || (self.difficulty == BotDifficulty::Normal && pick == 1)
                    {
                        ((0.30, 0.88, 0.30), None)
                    } else {
                        ((0.35, 0.85, 0.20), None)
                    }
                } else if is_feint {
                    ((0.68, sw, 0.24), Some((0.76, -sw * 0.85, -0.22)))
                } else if (self.difficulty == BotDifficulty::Easy && pick != 0)
                    || (self.difficulty == BotDifficulty::Normal && pick == 1)
                    || self.difficulty == BotDifficulty::Hard
                {
                    ((0.78, sw * 0.72, 0.30), None)
                } else {
                    ((0.84, sw * 0.65, 0.20), None)
                }
            }
            _ => {
                if turning_fight {
                    ((0.25, 0.92, 0.28), None)
                } else {
                    ((0.68, 0.58, 0.28), None)
                }
            }
        };

        self.break_dir = make_dir(weights);
        self.cutback_dir = cutback_weights.map(make_dir);
        self.maneuver = maneuver;
        self.state_timer = duration;
        self.state_duration = duration;
        self.stalemate_timer = 0.0;
        self.tail_timer = 0.0;
        self.pass_side = [0.0; 3];
        self.flank_timer = 0.0;
        if matches!(maneuver, BotManeuver::Evade | BotManeuver::ContinuousTurn) {
            self.evade_cooldown = duration + profile.evade_cooldown;
        }
        if maneuver == BotManeuver::Evade {
            self.damage_accum = 0.0;
        }
    }
}
