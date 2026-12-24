use crate::bot_steering::{
    BotDifficulty, BotManeuver, DifficultyProfile, MAX_EST_SPEED, RULE_MAX_SPEED, SteeringContext,
    TELEPORT_SPEED_FACTOR, compute_arena_pull, compute_desired_velocity,
    compute_obstacle_avoidance, compute_separation, v_add, v_clamp_len, v_cross, v_dot, v_len,
    v_lerp, v_norm, v_scale, v_sub, velocity_to_thrust,
};
use crate::genre::{BTN_BOOST, BTN_FIRE, BasicInput, DecodedEntity};
use crate::session::axis_to_i8;

pub struct SpaceBotAi {
    seed: u64,
    orbit_sign: f32,
    alt_bias: f32,
    speed_scale: f32,
    range_scale: f32,
    maneuver: BotManeuver,
    state_timer: f32,
    evade_cooldown: f32,
    burst_cooldown: f32,
    burst_fired: u8,
    clock_secs: f32,
    break_dir: [f32; 3],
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
}

impl SpaceBotAi {
    pub fn new(index: u32) -> Self {
        let seed = u64::from(index)
            .wrapping_mul(2_654_435_761)
            .wrapping_add(17);
        let orbit_sign = if index.is_multiple_of(2) { 1.0 } else { -1.0 };
        let h1 = ((seed.wrapping_mul(6364136223846793005).wrapping_add(1)) >> 33) as f32
            / (u32::MAX as f32 * 0.5);
        let h2 = ((seed.wrapping_mul(1442695040888963407).wrapping_add(7)) >> 33) as f32
            / (u32::MAX as f32 * 0.5);
        let alt_bias = (h1 - 0.5) * 2.0;
        let speed_scale = 0.90 + h1.clamp(0.0, 1.0) * 0.22;
        let range_scale = 0.92 + h2.clamp(0.0, 1.0) * 0.18;

        Self {
            seed,
            orbit_sign,
            alt_bias,
            speed_scale,
            range_scale,
            maneuver: BotManeuver::Patrol,
            state_timer: 0.0,
            evade_cooldown: 0.0,
            burst_cooldown: 0.0,
            burst_fired: 0,
            clock_secs: (seed % 97) as f32 * 0.37,
            break_dir: [orbit_sign, 0.35 * orbit_sign, 0.0],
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
        }
    }

    #[cfg(test)]
    pub fn maneuver(&self) -> BotManeuver {
        self.maneuver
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
        self.clock_secs += dt;
        self.state_timer = (self.state_timer - dt).max(0.0);
        self.evade_cooldown = (self.evade_cooldown - dt).max(0.0);
        self.burst_cooldown = (self.burst_cooldown - dt).max(0.0);

        let Some(me) = entities
            .iter()
            .copied()
            .find(|e| e.owner == self_owner && e.alive)
        else {
            self.reset_kinematics();
            return (BasicInput::default(), 0);
        };

        let profile = DifficultyProfile::for_difficulty(difficulty);
        let took_damage = self.update_self_kinematics(me, snapshot_tick, tick_hz);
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
        self.update_maneuver(me_pos, target, took_damage, profile);

        let (target_heading, target_speed) = self.target_heading();
        let steering_ctx = SteeringContext {
            maneuver: self.maneuver,
            orbit_sign: self.orbit_sign,
            alt_bias: self.alt_bias,
            speed_scale: self.speed_scale,
            range_scale: self.range_scale,
            clock_secs: self.clock_secs,
            break_dir: self.break_dir,
            target_vel: self.target_vel,
            target_heading,
            target_speed,
        };
        let (mut desired_vel, want_boost) =
            compute_desired_velocity(&steering_ctx, me_pos, target, profile);

        let sep = compute_separation(me, entities);
        let sep_weight = if self.maneuver == BotManeuver::TailChase {
            42.0
        } else {
            58.0
        };
        desired_vel = v_add(desired_vel, v_scale(sep, sep_weight));

        let bound = compute_arena_pull(me_pos);
        desired_vel = v_add(desired_vel, v_scale(bound, 95.0));

        let obs_push = compute_obstacle_avoidance(&self.obstacles, me_pos);
        desired_vel = v_add(desired_vel, v_scale(obs_push, 140.0));

        let boost_active = want_boost && profile.use_boost;
        let max_v = profile.evade_speed * self.speed_scale * if boost_active { 1.45 } else { 1.0 };
        desired_vel = v_clamp_len(desired_vel, max_v);

        let thrust_vel = if boost_active {
            v_scale(desired_vel, 1.0 / 1.6)
        } else {
            desired_vel
        };
        let (tx, ty, tz) = velocity_to_thrust(thrust_vel);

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
            let to_t = v_sub([t.x, t.y, t.z], me_pos);
            let dist = v_len(to_t);
            if dist > 0.1 {
                let dir = v_scale(to_t, 1.0 / dist);
                input.aim_x = axis_to_i8(dir[0]);
                input.aim_y = axis_to_i8(-dir[2]);
                let my_spd = v_len(self.vel);
                let nose_aligned = if my_spd > 15.0 {
                    v_dot(v_scale(self.vel, 1.0 / my_spd), dir) >= profile.fire_min_cos
                } else {
                    true
                };
                let offensive = matches!(
                    self.maneuver,
                    BotManeuver::TailChase | BotManeuver::Intercept
                );
                if offensive
                    && nose_aligned
                    && dist <= profile.fire_range
                    && self.burst_cooldown <= 0.0
                    && (u64::from(bot_tick) + self.seed).is_multiple_of(profile.fire_cadence)
                {
                    input.buttons |= BTN_FIRE;
                    self.burst_fired += 1;
                    if self.burst_fired >= profile.burst_shots {
                        self.burst_fired = 0;
                        self.burst_cooldown = profile.burst_cooldown;
                    }
                }
            }
        }

        (input, ty)
    }

    fn reset_kinematics(&mut self) {
        self.prev_alive = false;
        self.prev_pos = None;
        self.vel = [0.0; 3];
        self.last_snap_tick = None;
        self.last_target_tick = None;
        self.maneuver = BotManeuver::Patrol;
        self.state_timer = 0.0;
        self.burst_cooldown = 0.0;
        self.burst_fired = 0;
    }

    fn update_self_kinematics(
        &mut self,
        me: DecodedEntity,
        snapshot_tick: u32,
        tick_hz: u16,
    ) -> bool {
        let me_pos = [me.x, me.y, me.z];
        if !self.prev_alive && me.alive {
            self.prev_alive = true;
            self.prev_pos = Some(me_pos);
            self.vel = [0.0; 3];
            self.prev_hp = me.hp;
            self.prev_shield = me.shield;
            self.last_snap_tick = Some(snapshot_tick);
            return false;
        }

        let took_damage = me.shield + 0.5 < self.prev_shield || me.hp + 0.5 < self.prev_hp;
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
                return took_damage;
            }
            _ => return took_damage,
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
        took_damage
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
                    dist * 0.22
                } else {
                    dist * 0.65
                }
            } else if primary_hunter && own_player_id.is_some() {
                dist + 240.0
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
        took_damage: bool,
        profile: DifficultyProfile,
    ) {
        let Some(t) = target else {
            self.maneuver = BotManeuver::Patrol;
            self.state_timer = 0.0;
            return;
        };
        let t_pos = [t.x, t.y, t.z];
        let to_t = v_sub(t_pos, me_pos);
        let dist = v_len(to_t);
        let (t_heading, t_spd) = self.target_heading();
        let aspect_dot = if dist > 0.1 {
            v_dot(v_scale(to_t, -1.0 / dist), t_heading)
        } else {
            1.0
        };

        if took_damage && self.evade_cooldown <= 0.0 && self.maneuver != BotManeuver::Evade {
            self.enter_evade(me_pos, t_pos, profile);
            return;
        }

        let my_spd = v_len(self.vel);
        if self.evade_cooldown <= 0.0
            && self.maneuver != BotManeuver::Evade
            && self.maneuver != BotManeuver::BreakOff
            && dist < 120.0
            && my_spd > 20.0
        {
            let my_fwd = v_scale(self.vel, 1.0 / my_spd);
            let dir_to_t = v_norm(to_t);
            let t_closing = t_spd > 20.0
                && v_dot(
                    v_scale(self.target_vel, 1.0 / t_spd),
                    v_scale(dir_to_t, -1.0),
                ) > 0.72;
            if v_dot(my_fwd, dir_to_t) < -0.55 && t_closing {
                self.enter_evade(me_pos, t_pos, profile);
                return;
            }
        }

        match self.maneuver {
            BotManeuver::Intercept if dist < 48.0 => {
                self.enter_break_off(me_pos, t_pos);
                return;
            }
            BotManeuver::TailChase if dist < 34.0 || (dist < 56.0 && aspect_dot > 0.35) => {
                self.enter_break_off(me_pos, t_pos);
                return;
            }
            _ => {}
        }

        if self.state_timer > 0.0 {
            return;
        }

        match self.maneuver {
            BotManeuver::Patrol => {
                self.maneuver = if dist > 260.0 {
                    BotManeuver::Intercept
                } else {
                    BotManeuver::TailChase
                };
                self.state_timer = 2.0;
            }
            BotManeuver::Intercept => {
                if dist < 260.0 {
                    self.maneuver = BotManeuver::TailChase;
                    self.state_timer = 3.8;
                } else {
                    self.state_timer = 0.6;
                }
            }
            BotManeuver::TailChase => {
                if dist > 320.0 {
                    self.maneuver = BotManeuver::Intercept;
                    self.state_timer = 1.4;
                } else if aspect_dot > 0.45 && dist < 135.0 {
                    self.enter_break_off(me_pos, t_pos);
                } else {
                    self.state_timer = 3.2;
                }
            }
            BotManeuver::BreakOff | BotManeuver::Evade => {
                if ((self.clock_secs * 10.0) as u64 + self.seed).is_multiple_of(3) {
                    self.orbit_sign = -self.orbit_sign;
                }
                self.maneuver = if dist > 260.0 {
                    BotManeuver::Intercept
                } else {
                    BotManeuver::TailChase
                };
                self.state_timer = 3.0;
            }
        }
    }

    fn enter_break_off(&mut self, my_pos: [f32; 3], target_pos: [f32; 3]) {
        let away = v_norm(v_sub(my_pos, target_pos));
        let side = v_norm(v_cross(away, [0.0, 1.0, 0.0]));
        let climb = if self.alt_bias >= 0.0 { 0.65 } else { -0.65 };
        self.alt_bias = -self.alt_bias;
        self.break_dir = v_norm(v_add(
            v_add(v_scale(away, 0.55), v_scale(side, 0.85 * self.orbit_sign)),
            [0.0, climb, 0.0],
        ));
        self.maneuver = BotManeuver::BreakOff;
        self.state_timer = 1.75;
    }

    fn enter_evade(&mut self, my_pos: [f32; 3], target_pos: [f32; 3], profile: DifficultyProfile) {
        let away = v_norm(v_sub(my_pos, target_pos));
        let side = v_norm(v_cross(away, [0.0, 1.0, 0.0]));
        self.break_dir = v_norm(v_add(
            v_scale(away, 0.45),
            v_scale(side, 0.90 * self.orbit_sign),
        ));
        self.maneuver = BotManeuver::Evade;
        self.state_timer = 1.85;
        self.evade_cooldown = profile.evade_cooldown + 1.85;
    }
}
