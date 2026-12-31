use crate::genre::DecodedEntity;
use crate::session::axis_to_i8;

pub(crate) const MAX_EST_SPEED: f32 = 400.0;
pub(crate) const TELEPORT_SPEED_FACTOR: f32 = 1.6;
pub(crate) const RULE_MAX_SPEED: f32 = 250.0;
pub(crate) const MIN_CMD_SPEED: f32 = 40.0;
const SEPARATION_RADIUS: f32 = 30.0;
const ARENA_SOFT_ALTITUDE: f32 = 90.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BotDifficulty {
    Easy = 0,
    Normal = 1,
    Hard = 2,
}

impl BotDifficulty {
    pub fn from_u8(raw: u8) -> Self {
        match raw {
            0 => Self::Easy,
            2 => Self::Hard,
            _ => Self::Normal,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BotManeuver {
    Patrol,
    Attack,
    GetBehind,
    GetAway,
    Evade,
    ContinuousTurn,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct DifficultyProfile {
    pub(crate) difficulty: BotDifficulty,
    pub(crate) patrol_speed: f32,
    pub(crate) attack_speed: f32,
    pub(crate) evade_speed: f32,
    pub(crate) max_turn_rate_rad: f32,
    pub(crate) turn_smoothing_rate: f32,
    pub(crate) speed_accel: f32,
    pub(crate) tail_patience_secs: f32,
    pub(crate) stalemate_secs: f32,
    pub(crate) evade_damage_threshold: f32,
    pub(crate) evade_cooldown: f32,
    pub(crate) evade_weave_amp: f32,
    pub(crate) evade_side_weight: f32,
    pub(crate) close_pass_dist: f32,
    pub(crate) close_pass_climb: f32,
    pub(crate) head_on_min_speed: f32,
    pub(crate) lateral_joust_offset: f32,
    pub(crate) arena_soft_radius: f32,
    pub(crate) brake_trap: bool,
    pub(crate) allow_boost: bool,
    pub(crate) predict_lag_factor: f32,
    pub(crate) aim_error_m: f32,
    pub(crate) fire_range: f32,
    pub(crate) fire_min_cos: f32,
    pub(crate) fire_cadence: u64,
    pub(crate) burst_shots: u8,
    pub(crate) burst_pause_secs: f32,
    pub(crate) fire_delay_secs: f32,
}

impl DifficultyProfile {
    pub(crate) fn for_difficulty(d: BotDifficulty) -> Self {
        match d {
            BotDifficulty::Easy => Self {
                difficulty: d,
                patrol_speed: 80.0,
                attack_speed: 95.0,
                evade_speed: 92.0,
                max_turn_rate_rad: 0.54,
                turn_smoothing_rate: 2.1,
                speed_accel: 52.0,
                tail_patience_secs: 6.5,
                stalemate_secs: 7.5,
                evade_damage_threshold: 95.0,
                evade_cooldown: 9.5,
                evade_weave_amp: 0.0,
                evade_side_weight: 0.35,
                close_pass_dist: 72.0,
                close_pass_climb: 0.18,
                head_on_min_speed: 65.0,
                lateral_joust_offset: 60.0,
                arena_soft_radius: 210.0,
                brake_trap: false,
                allow_boost: false,
                predict_lag_factor: 0.35,
                aim_error_m: 3.6,
                fire_range: 175.0,
                fire_min_cos: 0.90,
                fire_cadence: 12,
                burst_shots: 3,
                burst_pause_secs: 1.25,
                fire_delay_secs: 0.0,
            },
            BotDifficulty::Normal => Self {
                difficulty: d,
                patrol_speed: 112.0,
                attack_speed: 135.0,
                evade_speed: 134.0,
                max_turn_rate_rad: 1.24,
                turn_smoothing_rate: 4.5,
                speed_accel: 85.0,
                tail_patience_secs: 2.8,
                stalemate_secs: 4.8,
                evade_damage_threshold: 55.0,
                evade_cooldown: 5.0,
                evade_weave_amp: 0.04,
                evade_side_weight: 0.45,
                close_pass_dist: 64.0,
                close_pass_climb: 0.22,
                head_on_min_speed: 78.0,
                lateral_joust_offset: 36.0,
                arena_soft_radius: 250.0,
                brake_trap: false,
                allow_boost: false,
                predict_lag_factor: 0.72,
                aim_error_m: 1.8,
                fire_range: 245.0,
                fire_min_cos: 0.86,
                fire_cadence: 8,
                burst_shots: 4,
                burst_pause_secs: 0.80,
                fire_delay_secs: 0.0,
            },
            BotDifficulty::Hard => Self {
                difficulty: d,
                patrol_speed: 140.0,
                attack_speed: 155.0,
                evade_speed: 136.0,
                max_turn_rate_rad: 1.65,
                turn_smoothing_rate: 6.8,
                speed_accel: 145.0,
                tail_patience_secs: 0.75,
                stalemate_secs: 2.8,
                evade_damage_threshold: 15.0,
                evade_cooldown: 2.6,
                evade_weave_amp: 0.10,
                evade_side_weight: 0.54,
                close_pass_dist: 64.0,
                close_pass_climb: 0.24,
                head_on_min_speed: 82.0,
                lateral_joust_offset: 38.0,
                arena_soft_radius: 285.0,
                brake_trap: true,
                allow_boost: true,
                predict_lag_factor: 1.0,
                aim_error_m: 0.55,
                fire_range: 285.0,
                fire_min_cos: 0.82,
                fire_cadence: 5,
                burst_shots: 6,
                burst_pause_secs: 0.45,
                fire_delay_secs: 0.0,
            },
        }
    }

    pub(crate) fn carriers(mut self) -> Self {
        match self.difficulty {
            BotDifficulty::Easy => {
                self.fire_min_cos = 0.985;
                self.aim_error_m = 14.0;
                self.fire_delay_secs = 2.0;
            }
            BotDifficulty::Normal => {
                self.patrol_speed = 100.0;
                self.attack_speed = 105.0;
                self.evade_speed = 120.0;
                self.fire_min_cos = 0.990;
                self.tail_patience_secs = 5.0;
                self.stalemate_secs = 7.0;
                self.aim_error_m = 11.0;
                self.fire_delay_secs = 1.0;
            }
            BotDifficulty::Hard => {
                self.patrol_speed = 118.0;
                self.attack_speed = 120.0;
                self.evade_speed = 128.0;
                self.fire_min_cos = 0.990;
                self.tail_patience_secs = 2.5;
                self.stalemate_secs = 4.5;
                self.aim_error_m = 7.0;
                self.fire_delay_secs = 0.0;
            }
        }
        self
    }
}

pub(crate) struct SteeringContext {
    pub(crate) maneuver: BotManeuver,
    pub(crate) state_progress: f32,
    pub(crate) tail_holding: bool,
    pub(crate) boost_active: bool,
    pub(crate) carriers_map: bool,
    pub(crate) heading: [f32; 3],
    pub(crate) bot_vel: [f32; 3],
    pub(crate) preferred_up: [f32; 3],
    pub(crate) orbit_sign: f32,
    pub(crate) alt_bias: f32,
    pub(crate) clock_secs: f32,
    pub(crate) break_dir: [f32; 3],
    pub(crate) cutback_dir: Option<[f32; 3]>,
    pub(crate) pass_side: [f32; 3],
    pub(crate) flank_side: f32,
    pub(crate) target_vel: [f32; 3],
    pub(crate) target_heading: [f32; 3],
    pub(crate) target_speed: f32,
    pub(crate) aim_error: [f32; 3],
}

pub(crate) fn compute_goal_direction_and_speed(
    ctx: &SteeringContext,
    me_pos: [f32; 3],
    target: Option<DecodedEntity>,
    profile: DifficultyProfile,
) -> ([f32; 3], f32) {
    let Some(t) = target else {
        return (patrol_goal_dir(ctx, me_pos), profile.patrol_speed);
    };

    let t_pos = [t.x, t.y, t.z];
    let to_t = v_sub(t_pos, me_pos);
    let dist = v_len(to_t).max(0.1);
    let dir_to_target = v_scale(to_t, 1.0 / dist);
    let dot_to_target = v_dot(ctx.heading, dir_to_target);

    // During tail patience window, hold a steady forward path at a catchable speed matched
    // toward the pursuer so the player gets a real shooting window without instant overshoot.
    if ctx.tail_holding {
        let hold_dir = v_norm([ctx.heading[0], ctx.heading[1] * 0.85, ctx.heading[2]]);
        let hold_cap = if ctx.carriers_map {
            profile.attack_speed.min(124.0)
        } else {
            profile.attack_speed.clamp(118.0, 124.0)
        };
        let hold_min = profile.patrol_speed.min(hold_cap);
        let hold_speed = (ctx.target_speed * 0.90).clamp(hold_min, hold_cap);
        return (hold_dir, hold_speed);
    }

    let target_to_bot = v_scale(dir_to_target, -1.0);
    let facing_me = v_dot(ctx.target_heading, target_to_bot);
    let head_on = facing_me > 0.20 && dot_to_target > -0.15;
    let eased_attack_speed = if head_on && dist < 330.0 {
        let rel_closing = v_dot(v_sub(ctx.bot_vel, ctx.target_vel), dir_to_target);
        let approach_t = ((330.0 - dist) / 140.0).clamp(0.0, 1.0);
        let closing_t = ((rel_closing - 100.0) / 85.0).clamp(0.0, 1.0);
        let ease = (approach_t * 0.80 + closing_t * 0.55).clamp(0.0, 1.0);
        profile.attack_speed - (profile.attack_speed - profile.head_on_min_speed) * ease
    } else {
        profile.attack_speed
    };
    let defensive_speed = if head_on && dist < 180.0 {
        profile.evade_speed.min(eased_attack_speed)
    } else {
        profile.evade_speed
    };

    match ctx.maneuver {
        BotManeuver::Patrol => (patrol_goal_dir(ctx, me_pos), profile.patrol_speed),
        BotManeuver::Attack => {
            if ctx.flank_side.abs() > 0.1 {
                let side = v_scale(lateral_axis(dir_to_target), ctx.flank_side);
                let flank_pt = v_add(
                    t_pos,
                    v_add(
                        v_scale(side, 100.0),
                        v_add(
                            v_scale(dir_to_target, -115.0),
                            [0.0, 28.0 * ctx.alt_bias, 0.0],
                        ),
                    ),
                );
                let flank_speed = if dist > 220.0 {
                    profile.attack_speed * 0.92
                } else {
                    (profile.attack_speed * 0.84).max(profile.patrol_speed)
                };
                return (v_norm(v_sub(flank_pt, me_pos)), flank_speed);
            }

            let lead_t = if ctx.carriers_map {
                0.0
            } else {
                let lead_scale = if head_on && dist < 150.0 {
                    ((dist - 50.0) / 100.0).clamp(0.15, 1.0)
                } else {
                    1.0
                };
                (dist / 240.0).min(1.5) * profile.predict_lag_factor * lead_scale
            };
            let mut lead_pt = v_add(v_add(t_pos, v_scale(ctx.target_vel, lead_t)), ctx.aim_error);

            // Commit straighter on the outer gun run, then open smoothly to pass clearance near the merge.
            let in_joust_range = if ctx.carriers_map {
                dist < 110.0
            } else {
                dist <= 260.0
            };
            if profile.lateral_joust_offset > 0.0 && facing_me > 0.15 && in_joust_range {
                let perp = v_sub(
                    ctx.pass_side,
                    v_scale(dir_to_target, v_dot(ctx.pass_side, dir_to_target)),
                );
                let side = if v_len(perp) > 0.25 {
                    v_norm(perp)
                } else {
                    v_scale(lateral_axis(dir_to_target), ctx.orbit_sign)
                };
                let pass_t = ((240.0 - dist) / 80.0).clamp(0.35, 1.0);
                let offset = profile.lateral_joust_offset * pass_t;
                let vert_offset = offset * 0.28 * ctx.alt_bias;
                lead_pt = v_add(
                    lead_pt,
                    v_add(v_scale(side, offset), [0.0, vert_offset, 0.0]),
                );
            }

            (v_norm(v_sub(lead_pt, me_pos)), eased_attack_speed)
        }
        BotManeuver::GetBehind => {
            let t_fwd = ctx.target_heading;
            let side = lateral_axis(t_fwd);
            let behind_pt = v_add(
                v_sub(t_pos, v_scale(t_fwd, 48.0)),
                v_add(
                    v_scale(side, 20.0 * ctx.orbit_sign),
                    [0.0, 12.0 * ctx.alt_bias, 0.0],
                ),
            );
            (v_norm(v_sub(behind_pt, me_pos)), eased_attack_speed)
        }
        BotManeuver::GetAway => {
            let speed = if ctx.boost_active {
                (profile.evade_speed * 0.82).min(125.0)
            } else {
                profile.evade_speed
            };
            (v_norm(ctx.break_dir), speed)
        }
        BotManeuver::Evade => {
            let closing_fast = ctx.target_speed > 60.0
                && v_dot(ctx.target_heading, v_scale(dir_to_target, -1.0)) > 0.55;
            if profile.brake_trap
                && dist < 68.0
                && dot_to_target < -0.20
                && closing_fast
                && ctx.state_progress < 0.40
            {
                return (v_norm(ctx.break_dir), 65.0);
            }

            if let Some(cutback) = ctx.cutback_dir {
                let dir = if ctx.state_progress < 0.34 {
                    v_norm(ctx.break_dir)
                } else {
                    v_norm(cutback)
                };
                return (dir, defensive_speed);
            }

            let axis = v_norm(ctx.break_dir);
            let u = lateral_axis(axis);
            let v = v_norm(v_cross(axis, u));
            let phase = ctx.clock_secs * 2.2 * ctx.orbit_sign;
            let weave = v_add(
                v_scale(u, phase.sin() * profile.evade_weave_amp),
                v_scale(v, (phase * 1.37).cos() * profile.evade_weave_amp),
            );
            (v_norm(v_add(axis, weave)), defensive_speed)
        }
        BotManeuver::ContinuousTurn => {
            // Bounded 3D banked break that rolls out onto latched break_dir instead of circling.
            let turn_side = v_norm(v_cross(ctx.heading, ctx.preferred_up));
            let bank_w = 0.55 * (1.0 - ctx.state_progress * 0.85);
            let bank_dir = v_norm(v_add(
                v_scale(turn_side, bank_w),
                v_scale(v_norm(ctx.break_dir), 1.0 - bank_w * 0.5),
            ));
            (bank_dir, defensive_speed)
        }
    }
}

pub(crate) fn lateral_axis(forward: [f32; 3]) -> [f32; 3] {
    let up_ref = if forward[1].abs() > 0.88 {
        [1.0, 0.0, 0.0]
    } else {
        [0.0, 1.0, 0.0]
    };
    v_norm(v_cross(forward, up_ref))
}

fn patrol_goal_dir(ctx: &SteeringContext, me_pos: [f32; 3]) -> [f32; 3] {
    let a = ctx.clock_secs * 0.35 * ctx.orbit_sign;
    let goal = [
        a.cos() * 190.0,
        (a * 1.4).sin() * 45.0,
        (a * 2.0).sin() * 140.0,
    ];
    v_norm(v_sub(goal, me_pos))
}

pub(crate) fn patrol_initial_heading(clock_secs: f32, orbit_sign: f32) -> [f32; 3] {
    let a = clock_secs * 0.35 * orbit_sign;
    let rate = 0.35 * orbit_sign;
    let tangent = [
        -a.sin() * 190.0 * rate,
        (a * 1.4).cos() * 45.0 * 1.4 * rate,
        (a * 2.0).cos() * 140.0 * 2.0 * rate,
    ];
    v_norm(tangent)
}

/// Advances unit heading `forward` toward `goal_dir` using smoothed 3D angular velocity
/// (`ang_vel`, rad/s) and Rodrigues' rotation formula. Never linearly blends unit vectors,
/// so 180-degree reversals accelerate smoothly around a deterministic orthogonal axis.
pub(crate) fn step_heading_smooth(
    forward: [f32; 3],
    ang_vel: &mut [f32; 3],
    goal_dir: [f32; 3],
    max_turn_rate_rad: f32,
    turn_smoothing_rate: f32,
    preferred_up: [f32; 3],
    dt: f32,
) -> [f32; 3] {
    let fwd = v_norm(forward);
    let tgt = v_norm(goal_dir);
    let cos_theta = v_dot(fwd, tgt).clamp(-1.0, 1.0);
    let mut angle = cos_theta.acos();

    let c = v_cross(fwd, tgt);
    let axis = if v_len(c) > 1e-5 {
        v_norm(c)
    } else if cos_theta < 0.0 {
        let up_perp = v_sub(preferred_up, v_scale(fwd, v_dot(preferred_up, fwd)));
        if v_len(up_perp) > 1e-4 {
            v_norm(up_perp)
        } else {
            let fallback_ref = if fwd[0].abs() < 0.9 {
                [1.0, 0.0, 0.0]
            } else {
                [0.0, 0.0, 1.0]
            };
            v_norm(v_cross(fwd, fallback_ref))
        }
    } else {
        angle = 0.0;
        [0.0, 1.0, 0.0]
    };

    let desired_rate = (angle * 3.2).min(max_turn_rate_rad);
    let desired_ang_vel = v_scale(axis, desired_rate);
    let alpha = 1.0 - (-turn_smoothing_rate * dt).exp();
    *ang_vel = v_clamp_len(v_lerp(*ang_vel, desired_ang_vel, alpha), max_turn_rate_rad);

    let omega_mag = v_len(*ang_vel);
    if omega_mag < 1e-5 {
        return fwd;
    }
    let omega_hat = v_scale(*ang_vel, 1.0 / omega_mag);
    let (sin_t, cos_t) = (omega_mag * dt).sin_cos();
    let dot_ov = v_dot(omega_hat, fwd);
    let rotated = v_add(
        v_add(v_scale(fwd, cos_t), v_scale(v_cross(omega_hat, fwd), sin_t)),
        v_scale(omega_hat, dot_ov * (1.0 - cos_t)),
    );
    v_norm(rotated)
}

/// Rotates unit vector `current` toward `target` by at most `max_angle` radians.
/// Uses `preferred_up` to pick a deterministic banking plane for 180-degree reversals.
#[cfg(test)]
pub(crate) fn rotate_toward(
    current: [f32; 3],
    target: [f32; 3],
    max_angle: f32,
    preferred_up: [f32; 3],
) -> [f32; 3] {
    let cur = v_norm(current);
    let tgt = v_norm(target);
    let cos_theta = v_dot(cur, tgt).clamp(-1.0, 1.0);
    let angle = cos_theta.acos();
    if angle <= max_angle || angle < 1e-5 {
        return tgt;
    }

    let raw_axis = v_cross(cur, tgt);
    let axis = if v_len(raw_axis) > 1e-4 {
        v_norm(raw_axis)
    } else {
        let up_perp = v_sub(preferred_up, v_scale(cur, v_dot(preferred_up, cur)));
        if v_len(up_perp) > 1e-4 {
            v_norm(up_perp)
        } else {
            let fallback_ref = if cur[0].abs() < 0.9 {
                [1.0, 0.0, 0.0]
            } else {
                [0.0, 0.0, 1.0]
            };
            v_norm(v_cross(cur, fallback_ref))
        }
    };

    let (sin_a, cos_a) = max_angle.sin_cos();
    let rotated = v_add(v_scale(cur, cos_a), v_scale(v_cross(axis, cur), sin_a));
    v_norm(rotated)
}

pub(crate) fn hash_u32(mut x: u32) -> u32 {
    x ^= x >> 16;
    x = x.wrapping_mul(0x7feb_352d);
    x ^= x >> 15;
    x = x.wrapping_mul(0x846c_a68b);
    x ^= x >> 16;
    x
}

pub(crate) fn hash_unit_f32(x: u32) -> f32 {
    (hash_u32(x) >> 8) as f32 * (1.0 / 16_777_216.0)
}

pub(crate) fn deterministic_aim_error(seed: u32, bot_tick: u32, error_m: f32) -> [f32; 3] {
    const BUCKET_TICKS: u32 = 10;
    let bucket = bot_tick / BUCKET_TICKS;
    let t = (bot_tick % BUCKET_TICKS) as f32 / BUCKET_TICKS as f32;
    let smooth = t * t * (3.0 - 2.0 * t);
    let sample = |b: u32| {
        let h = seed ^ b.wrapping_mul(0x9e37_79b9);
        let dx = hash_unit_f32(h) * 2.0 - 1.0;
        let dy = hash_unit_f32(h.wrapping_add(1)) * 2.0 - 1.0;
        let dz = hash_unit_f32(h.wrapping_add(2)) * 2.0 - 1.0;
        v_scale(v_clamp_len([dx, dy, dz], 1.0), error_m)
    };
    v_lerp(sample(bucket), sample(bucket.wrapping_add(1)), smooth)
}

pub(crate) fn compute_obstacle_avoidance(
    obstacles: &[rules_space::Obstacle],
    pos: [f32; 3],
) -> [f32; 3] {
    let mut push = [0.0_f32; 3];
    for obs in obstacles {
        let away = v_sub(pos, obs.center);
        let dist_sq = v_dot(away, away);
        let avoid_r = obs.radius + 75.0;
        if dist_sq < avoid_r * avoid_r && dist_sq > 0.01 {
            let d = dist_sq.sqrt();
            let weight = (avoid_r - d) / avoid_r;
            push = v_add(push, v_scale(away, weight / d));
        }
    }
    v_clamp_len(push, 1.8)
}

#[cfg(test)]
pub fn velocity_to_thrust(desired_vel: [f32; 3]) -> (i8, i8, i8) {
    velocity_to_thrust_at(desired_vel, RULE_MAX_SPEED)
}

pub fn velocity_to_thrust_at(desired_vel: [f32; 3], max_speed: f32) -> (i8, i8, i8) {
    let cmd = v_clamp_len(v_scale(desired_vel, 1.0 / max_speed), 1.0);
    (axis_to_i8(cmd[0]), axis_to_i8(cmd[1]), axis_to_i8(-cmd[2]))
}

pub(crate) fn compute_separation(me: DecodedEntity, entities: &[DecodedEntity]) -> [f32; 3] {
    let me_pos = [me.x, me.y, me.z];
    let mut push = [0.0_f32; 3];
    for &other in entities {
        if !other.alive || other.owner == me.owner {
            continue;
        }
        let away = v_sub(me_pos, [other.x, other.y, other.z]);
        let d = v_len(away);
        if d > 0.01 && d < SEPARATION_RADIUS {
            let weight = (SEPARATION_RADIUS - d) / SEPARATION_RADIUS;
            push = v_add(push, v_scale(away, weight / d));
        }
    }
    v_clamp_len(push, 1.5)
}

pub(crate) fn compute_arena_pull(pos: [f32; 3], soft_radius: f32) -> [f32; 3] {
    let mut pull = [0.0_f32; 3];
    let horiz = pos[0].hypot(pos[2]);
    if horiz > soft_radius {
        let excess = ((horiz - soft_radius) / 90.0).min(1.8);
        pull[0] -= (pos[0] / horiz) * excess;
        pull[2] -= (pos[2] / horiz) * excess;
    }
    if pos[1].abs() > ARENA_SOFT_ALTITUDE {
        let excess = ((pos[1].abs() - ARENA_SOFT_ALTITUDE) / 55.0).min(1.8);
        pull[1] -= pos[1].signum() * excess;
    }
    pull
}

/// Spherical world-arena boundary pull matching `rules_space::arena_radius` without applying
/// the low-altitude patrol ceiling (`ARENA_SOFT_ALTITUDE`) on top of target-relative pull.
pub(crate) fn compute_outer_arena_pull(pos: [f32; 3], soft_radius: f32) -> [f32; 3] {
    let dist = v_len(pos);
    if dist > soft_radius {
        let excess = ((dist - soft_radius) / 90.0).min(1.8);
        v_scale(pos, -excess / dist)
    } else {
        [0.0; 3]
    }
}

pub(crate) fn v_add(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}

pub(crate) fn v_sub(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

pub(crate) fn v_scale(a: [f32; 3], s: f32) -> [f32; 3] {
    [a[0] * s, a[1] * s, a[2] * s]
}

pub(crate) fn v_dot(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

pub(crate) fn v_cross(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}

pub(crate) fn v_len(a: [f32; 3]) -> f32 {
    v_dot(a, a).sqrt()
}

pub(crate) fn v_norm(a: [f32; 3]) -> [f32; 3] {
    let l = v_len(a);
    if l < 1e-5 {
        [0.0, 0.0, -1.0]
    } else {
        v_scale(a, 1.0 / l)
    }
}

pub(crate) fn v_clamp_len(a: [f32; 3], max_len: f32) -> [f32; 3] {
    let l = v_len(a);
    if l > max_len && l > 1e-5 {
        v_scale(a, max_len / l)
    } else {
        a
    }
}

pub(crate) fn v_lerp(a: [f32; 3], b: [f32; 3], t: f32) -> [f32; 3] {
    [
        a[0] + (b[0] - a[0]) * t,
        a[1] + (b[1] - a[1]) * t,
        a[2] + (b[2] - a[2]) * t,
    ]
}
