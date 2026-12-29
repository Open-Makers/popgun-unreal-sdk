use crate::bot_steering::{
    BotDifficulty, BotManeuver, DifficultyProfile, MAX_EST_SPEED, MIN_CMD_SPEED, RULE_MAX_SPEED,
    SteeringContext, TELEPORT_SPEED_FACTOR, compute_arena_pull, compute_goal_direction_and_speed,
    compute_obstacle_avoidance, compute_outer_arena_pull, compute_separation,
    deterministic_aim_error, hash_u32, hash_unit_f32, lateral_axis, patrol_initial_heading,
    step_heading_smooth, v_add, v_clamp_len, v_dot, v_len, v_lerp, v_norm, v_scale, v_sub,
    velocity_to_thrust,
};
use crate::genre::{BTN_BOOST, BTN_FIRE, BasicInput, DecodedEntity};
use crate::session::axis_to_i8;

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
    tracked_target: Option<u32>,
    last_target_tick: Option<u32>,
    prev_target_pos: Option<[f32; 3]>,
    target_vel: [f32; 3],
    last_target_dir: [f32; 3],
    obstacles: Vec<rules_space::Obstacle>,
    carriers_map: bool,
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
        let cmd_speed = DifficultyProfile::for_difficulty(difficulty).patrol_speed;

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
            last_target_tick: None,
            prev_target_pos: None,
            target_vel: [0.0; 3],
            last_target_dir: [0.0, 0.0, -1.0],
            obstacles: rules_space::default_arena_obstacles(),
            carriers_map: false,
        }
    }

    /// Selects the obstacle list from the bot's own `Welcome` map; allocates only on a change.
    pub fn sync_map(&mut self, map_name: &str, map_hash: u64) {
        let carriers = rules_space::carriers::is_carriers_map(map_name, map_hash);
        if carriers != self.carriers_map {
            self.carriers_map = carriers;
            self.launch_if_carriers();
            self.obstacles = if carriers {
                rules_space::carriers::carriers_obstacles()
            } else {
                rules_space::default_arena_obstacles()
            };
        }
    }

    #[cfg(test)]
    pub(crate) fn obstacles(&self) -> &[rules_space::Obstacle] {
        &self.obstacles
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
    pub(crate) fn is_flanking(&self) -> bool {
        self.flank_timer > 0.0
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
            .find(|e| e.owner == self_owner && e.alive)
        else {
            self.reset_kinematics();
            return (BasicInput::default(), 0);
        };

        let profile = DifficultyProfile::for_difficulty(difficulty);
        let damage_drop = self.update_self_kinematics(me, snapshot_tick, tick_hz, profile);
        self.damage_accum += damage_drop;
        let target = self.pick_target(me, own_player_id, entities);

        if let Some(t) = target {
            self.update_target_kinematics(t, snapshot_tick, tick_hz);
        } else {
            self.tracked_target = None;
            self.last_target_tick = None;
            self.prev_target_pos = None;
            self.target_vel = [0.0; 3];
        }

        let me_pos = [me.x, me.y, me.z];
        let tail_holding = self.update_maneuver(me_pos, target, dt, bot_tick, profile);
        let flank_side =
            self.update_flank_stagger(me, target, entities, tail_holding, dt, bot_tick);

        let dist_to_target = target
            .map(|t| v_len(v_sub([t.x, t.y, t.z], me_pos)))
            .unwrap_or(f32::INFINITY);
        let state_elapsed = (self.state_duration - self.state_timer).max(0.0);
        let state_progress = if self.state_duration > 1e-3 {
            (state_elapsed / self.state_duration).clamp(0.0, 1.0)
        } else {
            0.0
        };
        let boost_active = profile.allow_boost
            && self.maneuver == BotManeuver::GetAway
            && state_elapsed < 0.55
            && dist_to_target < 135.0;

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
        let (mut goal_dir, goal_speed) =
            compute_goal_direction_and_speed(&steering_ctx, me_pos, target, profile);

        let sep = compute_separation(me, entities);
        let bound = if let Some(t) = target {
            let rel = v_sub(me_pos, [t.x, t.y, t.z]);
            let engagement_pull = compute_arena_pull(rel, profile.arena_soft_radius + 70.0);
            let outer_arena_pull = compute_outer_arena_pull(me_pos, 2500.0);
            v_add(v_scale(engagement_pull, 0.9), outer_arena_pull)
        } else {
            compute_arena_pull(me_pos, profile.arena_soft_radius)
        };
        let obs_push = compute_obstacle_avoidance(&self.obstacles, me_pos);
        goal_dir = v_add(goal_dir, v_scale(sep, 0.8));
        goal_dir = v_add(goal_dir, v_scale(bound, 1.8));
        goal_dir = v_add(goal_dir, v_scale(obs_push, 2.2));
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

        let speed_rate = if goal_speed < self.cmd_speed {
            profile.speed_accel * 2.2
        } else {
            profile.speed_accel
        };
        let max_delta = speed_rate * dt;
        let delta_spd = (goal_speed - self.cmd_speed).clamp(-max_delta, max_delta);
        self.cmd_speed = (self.cmd_speed + delta_spd).clamp(MIN_CMD_SPEED, RULE_MAX_SPEED);

        let out_speed = if boost_active {
            self.cmd_speed.min(125.0)
        } else {
            self.cmd_speed
        };
        let desired_vel = v_scale(self.heading, out_speed);
        let (tx, ty, tz) = velocity_to_thrust(desired_vel);
        let mut input = BasicInput {
            move_x: tx,
            move_y: tz,
            aim_x: 0,
            aim_y: 0,
            buttons: 0,
        };
        if boost_active {
            input.buttons |= BTN_BOOST;
        }

        if let Some(t) = target {
            let t_pos = [t.x, t.y, t.z];
            let to_t = v_sub(t_pos, me_pos);
            let dist = v_len(to_t);
            if dist > 0.1 {
                let lead_t = (dist / 240.0).min(1.5) * profile.predict_lag_factor;
                let lead_pt = v_add(v_add(t_pos, v_scale(self.target_vel, lead_t)), aim_error);
                let dir_to_lead = v_norm(v_sub(lead_pt, me_pos));
                input.aim_x = axis_to_i8(dir_to_lead[0]);
                input.aim_y = axis_to_i8(-dir_to_lead[2]);

                let offensive =
                    matches!(self.maneuver, BotManeuver::Attack | BotManeuver::GetBehind);
                if offensive
                    && dist <= profile.fire_range
                    && v_dot(self.heading, dir_to_lead) >= profile.fire_min_cos
                    && self.burst_cooldown <= 0.0
                    && (u64::from(bot_tick) + self.seed).is_multiple_of(profile.fire_cadence)
                {
                    input.buttons |= BTN_FIRE;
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
    fn launch_if_carriers(&mut self) {
        if self.carriers_map {
            self.heading = rules_space::carriers::bot_launch_direction();
            self.ang_vel = [0.0; 3];
        }
    }

    fn reset_kinematics(&mut self) {
        self.prev_alive = false;
        self.prev_pos = None;
        self.vel = [0.0; 3];
        self.ang_vel = [0.0; 3];
        self.cmd_speed = DifficultyProfile::for_difficulty(self.difficulty).patrol_speed;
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
        self.launch_if_carriers();
    }

    fn update_self_kinematics(
        &mut self,
        me: DecodedEntity,
        snapshot_tick: u32,
        tick_hz: u16,
        profile: DifficultyProfile,
    ) -> f32 {
        let me_pos = [me.x, me.y, me.z];
        if !self.prev_alive && me.alive {
            self.prev_alive = true;
            self.prev_pos = Some(me_pos);
            self.vel = [0.0; 3];
            self.ang_vel = [0.0; 3];
            self.cmd_speed = profile.patrol_speed;
            self.tail_timer = 0.0;
            self.damage_accum = 0.0;
            self.prev_hp = me.hp;
            self.prev_shield = me.shield;
            self.last_snap_tick = Some(snapshot_tick);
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
            let max_jump = RULE_MAX_SPEED * TELEPORT_SPEED_FACTOR * snap_dt.max(0.05);
            if v_len(delta) > max_jump {
                self.vel = [0.0; 3];
            } else {
                let inst = v_clamp_len(v_scale(delta, 1.0 / snap_dt.max(0.01)), MAX_EST_SPEED);
                self.vel = v_lerp(self.vel, inst, 0.55);
            }
        }
        self.prev_pos = Some(me_pos);
        damage_drop
    }

    fn update_target_kinematics(
        &mut self,
        target: DecodedEntity,
        snapshot_tick: u32,
        tick_hz: u16,
    ) {
        let t_pos = [target.x, target.y, target.z];
        if self.tracked_target != Some(target.owner) {
            self.tracked_target = Some(target.owner);
            self.last_target_tick = Some(snapshot_tick);
            self.prev_target_pos = Some(t_pos);
            self.target_vel = [0.0; 3];
            self.pass_side = [0.0; 3];
            self.stalemate_timer = 0.0;
            self.tail_timer = 0.0;
            self.flank_timer = 0.0;
            self.flank_cooldown = 0.0;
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
            let max_jump = RULE_MAX_SPEED * TELEPORT_SPEED_FACTOR * snap_dt.max(0.05) * 4.0;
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

    fn pick_target(
        &self,
        me: DecodedEntity,
        own_player_id: Option<u32>,
        entities: &[DecodedEntity],
    ) -> Option<DecodedEntity> {
        let me_pos = [me.x, me.y, me.z];
        let rival_count = entities
            .iter()
            .filter(|e| e.alive && e.owner != me.owner)
            .count();
        let primary_hunter = (self.seed % 4) != 3 || rival_count <= 3;

        let mut best: Option<(f32, DecodedEntity)> = None;
        for &e in entities {
            if !e.alive || e.owner == me.owner {
                continue;
            }
            let dist = v_len(v_sub([e.x, e.y, e.z], me_pos));
            let is_human = Some(e.owner) == own_player_id;
            let mut score = if is_human {
                if primary_hunter {
                    dist * 0.05
                } else {
                    dist * 0.65
                }
            } else if primary_hunter && own_player_id.is_some() {
                dist + 400.0
            } else {
                dist + 45.0
            };
            if self.tracked_target == Some(e.owner) {
                score -= 25.0;
            }
            if best.is_none_or(|(bs, _)| score < bs) {
                best = Some((score, e));
            }
        }
        best.map(|(_, e)| e)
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

    fn update_maneuver(
        &mut self,
        me_pos: [f32; 3],
        target: Option<DecodedEntity>,
        dt: f32,
        bot_tick: u32,
        profile: DifficultyProfile,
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
            self.enter_defensive(BotManeuver::Evade, me_pos, t_pos, dur, profile);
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
                BotDifficulty::Normal => match seq % 3 {
                    0 => (BotManeuver::GetAway, 2.6 + dur_roll * 0.4),
                    1 => (BotManeuver::Evade, 2.9),
                    _ => (BotManeuver::ContinuousTurn, 2.6),
                },
                BotDifficulty::Hard => match seq % 4 {
                    0 | 2 => (BotManeuver::Evade, 3.0),
                    1 => (BotManeuver::GetAway, 2.5 + dur_roll * 0.4),
                    _ => (BotManeuver::ContinuousTurn, 2.6),
                },
            };
            self.enter_defensive(maneuver, me_pos, t_pos, dur, profile);
            if maneuver == BotManeuver::GetAway {
                self.evade_cooldown = dur + profile.evade_cooldown;
            }
            return false;
        }

        let close_merge = dist < profile.close_pass_dist && dot_to_target > 0.15;
        let collision_risk = dist < 34.0 && !tail_holding;
        let tail_ram_risk = dist < 24.0 && tail_holding;
        let evade_head_on_ram =
            self.maneuver == BotManeuver::Evade && dist < 38.0 && dot_to_target > 0.35;
        let can_break_close = !matches!(self.maneuver, BotManeuver::GetAway | BotManeuver::Evade)
            || evade_head_on_ram;
        if (close_merge || collision_risk || tail_ram_risk) && can_break_close {
            let dur = match self.difficulty {
                BotDifficulty::Easy => 3.3 + dur_roll * 0.4,
                BotDifficulty::Normal => 2.8 + dur_roll * 0.4,
                BotDifficulty::Hard => 4.7 + dur_roll * 0.4,
            };
            self.enter_defensive(BotManeuver::GetAway, me_pos, t_pos, dur, profile);
            return false;
        }

        // End GetAway early only after a real committed extension so passes are legible and
        // trackable before the bot turns back in for a counter-attack.
        if self.maneuver == BotManeuver::GetAway {
            let elapsed = self.state_duration - self.state_timer;
            let (min_elapsed, exit_dist) = match self.difficulty {
                BotDifficulty::Easy => (2.8, 280.0),
                BotDifficulty::Normal => (2.5, 295.0),
                BotDifficulty::Hard => (3.3, 330.0),
            };
            if elapsed >= min_elapsed && dist > exit_dist {
                self.state_timer = 0.0;
            }
        }

        if dot_to_target > 0.65 {
            self.stalemate_timer = 0.0;
        } else if in_defensive || tail_holding || self.flank_timer > 0.0 {
            // Do not accumulate stalemate while executing a committed break, flank setup, or tail hold.
        } else if dist < 190.0 && dot_to_target < 0.35 {
            self.stalemate_timer += dt;
        }

        if self.stalemate_timer >= profile.stalemate_secs && !in_defensive {
            let dur = match self.difficulty {
                BotDifficulty::Easy => 2.6,
                BotDifficulty::Normal => 2.5,
                BotDifficulty::Hard => 2.4,
            };
            self.enter_defensive(BotManeuver::GetAway, me_pos, t_pos, dur, profile);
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
            if !other.alive || other.owner == me.owner || other.owner == t.owner {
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

    fn enter_defensive(
        &mut self,
        maneuver: BotManeuver,
        my_pos: [f32; 3],
        target_pos: [f32; 3],
        duration: f32,
        profile: DifficultyProfile,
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
            compute_outer_arena_pull(my_pos, 2500.0),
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
                if is_feint {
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
            _ => ((0.68, 0.58, 0.28), None),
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
