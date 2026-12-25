use crate::genre::DecodedEntity;
use crate::session::axis_to_i8;

pub(crate) const MAX_EST_SPEED: f32 = 400.0;
pub(crate) const TELEPORT_SPEED_FACTOR: f32 = 1.6;
pub(crate) const RULE_MAX_SPEED: f32 = 250.0;
const SEPARATION_RADIUS: f32 = 30.0;
const ARENA_SOFT_RADIUS: f32 = 420.0;
const ARENA_SOFT_ALTITUDE: f32 = 150.0;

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
    Intercept,
    TailChase,
    BreakOff,
    Evade,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct DifficultyProfile {
    pub(crate) cruise_speed: f32,
    pub(crate) attack_speed: f32,
    pub(crate) evade_speed: f32,
    pub(crate) desired_range: f32,
    pub(crate) lead_factor: f32,
    pub(crate) use_boost: bool,
    pub(crate) evade_cooldown: f32,
    pub(crate) fire_cadence: u64,
    pub(crate) fire_range: f32,
    pub(crate) fire_min_cos: f32,
    pub(crate) burst_shots: u8,
    pub(crate) burst_cooldown: f32,
}

impl DifficultyProfile {
    pub(crate) fn for_difficulty(d: BotDifficulty) -> Self {
        match d {
            BotDifficulty::Easy => Self {
                cruise_speed: 112.0,
                attack_speed: 165.0,
                evade_speed: 195.0,
                desired_range: 96.0,
                lead_factor: 0.45,
                use_boost: false,
                evade_cooldown: 5.0,
                fire_cadence: 24,
                fire_range: 210.0,
                fire_min_cos: 0.68,
                burst_shots: 3,
                burst_cooldown: 2.8,
            },
            BotDifficulty::Normal => Self {
                cruise_speed: 138.0,
                attack_speed: 205.0,
                evade_speed: 235.0,
                desired_range: 84.0,
                lead_factor: 0.80,
                use_boost: true,
                evade_cooldown: 3.5,
                fire_cadence: 14,
                fire_range: 265.0,
                fire_min_cos: 0.60,
                burst_shots: 4,
                burst_cooldown: 2.6,
            },
            BotDifficulty::Hard => Self {
                cruise_speed: 158.0,
                attack_speed: 235.0,
                evade_speed: 250.0,
                desired_range: 76.0,
                lead_factor: 1.0,
                use_boost: true,
                evade_cooldown: 2.6,
                fire_cadence: 9,
                fire_range: 310.0,
                fire_min_cos: 0.52,
                burst_shots: 5,
                burst_cooldown: 2.4,
            },
        }
    }
}

pub(crate) struct SteeringContext {
    pub(crate) maneuver: BotManeuver,
    pub(crate) orbit_sign: f32,
    pub(crate) alt_bias: f32,
    pub(crate) speed_scale: f32,
    pub(crate) range_scale: f32,
    pub(crate) clock_secs: f32,
    pub(crate) break_dir: [f32; 3],
    pub(crate) target_vel: [f32; 3],
    pub(crate) target_heading: [f32; 3],
    pub(crate) target_speed: f32,
}

pub(crate) fn compute_desired_velocity(
    ctx: &SteeringContext,
    me_pos: [f32; 3],
    target: Option<DecodedEntity>,
    profile: DifficultyProfile,
) -> ([f32; 3], bool) {
    let cruise = profile.cruise_speed * ctx.speed_scale;
    let attack = profile.attack_speed * ctx.speed_scale;
    let evade = profile.evade_speed * ctx.speed_scale;
    let desired_range = (profile.desired_range * ctx.range_scale).max(80.0);

    let Some(t) = target else {
        let a = ctx.clock_secs * 0.35 * ctx.orbit_sign;
        let goal = [
            a.cos() * 190.0,
            (a * 1.4).sin() * 45.0,
            (a * 2.0).sin() * 140.0,
        ];
        return (v_scale(v_norm(v_sub(goal, me_pos)), cruise * 0.8), false);
    };

    let t_pos = [t.x, t.y, t.z];
    let to_t = v_sub(t_pos, me_pos);
    let dist = v_len(to_t).max(0.1);
    let los = v_scale(to_t, 1.0 / dist);
    let lead_time = (dist / 240.0).min(1.6) * profile.lead_factor;
    let lead_point = v_add(t_pos, v_scale(ctx.target_vel, lead_time));

    match ctx.maneuver {
        BotManeuver::Patrol => {
            let a = ctx.clock_secs * 0.4 * ctx.orbit_sign;
            let goal = [a.cos() * 180.0, (a * 1.3).sin() * 40.0, a.sin() * 180.0];
            (v_scale(v_norm(v_sub(goal, me_pos)), cruise * 0.85), false)
        }
        BotManeuver::Intercept => {
            let t_heading = ctx.target_heading;
            let up_ref = if t_heading[1].abs() > 0.9 {
                [1.0, 0.0, 0.0]
            } else {
                [0.0, 1.0, 0.0]
            };
            let side = v_norm(v_cross(t_heading, up_ref));
            let stern_entry = v_add(
                v_sub(lead_point, v_scale(t_heading, desired_range * 0.85)),
                v_add(
                    v_scale(side, 46.0 * ctx.orbit_sign),
                    [0.0, 22.0 * ctx.alt_bias, 0.0],
                ),
            );
            let dir = v_norm(v_sub(stern_entry, me_pos));
            let boost = dist > 210.0;
            (
                v_scale(dir, attack * if boost { 1.25 } else { 1.05 }),
                boost,
            )
        }
        BotManeuver::TailChase => {
            let t_heading = ctx.target_heading;
            let t_spd = ctx.target_speed;
            let up_ref = if t_heading[1].abs() > 0.9 {
                [1.0, 0.0, 0.0]
            } else {
                [0.0, 1.0, 0.0]
            };
            let side = v_norm(v_cross(t_heading, up_ref));
            let stern_dist = desired_range.clamp(68.0, 115.0);
            let aspect_dot = v_dot(v_scale(los, -1.0), t_heading);

            if aspect_dot > -0.22 {
                let entry_pt = v_add(
                    v_sub(t_pos, v_scale(t_heading, stern_dist * 0.80)),
                    v_add(
                        v_scale(side, stern_dist * 1.15 * ctx.orbit_sign),
                        [0.0, 20.0 * ctx.alt_bias, 0.0],
                    ),
                );
                let dir = v_norm(v_sub(entry_pt, me_pos));
                let boost = dist > 165.0 || t_spd > attack * 0.78;
                let vel = v_add(
                    v_scale(ctx.target_vel, 0.80),
                    v_scale(dir, attack * if boost { 1.15 } else { 0.95 }),
                );
                (vel, boost)
            } else {
                let weave = if t_spd < 15.0 {
                    let phase = ctx.clock_secs * 1.15 * ctx.orbit_sign;
                    (
                        phase.sin() * 26.0,
                        (phase * 1.35).cos() * 14.0,
                        (phase * 0.80).sin() * 12.0,
                    )
                } else {
                    (0.0, 0.0, 0.0)
                };
                let six_point = v_add(
                    v_sub(t_pos, v_scale(t_heading, stern_dist + weave.2)),
                    v_add(
                        v_scale(side, 22.0 * ctx.orbit_sign + weave.0),
                        [0.0, 14.0 * ctx.alt_bias + weave.1, 0.0],
                    ),
                );
                let to_six = v_sub(six_point, me_pos);
                let six_dist = v_len(to_six);
                let aim_dir = v_norm(v_sub(lead_point, me_pos));

                if six_dist > 42.0 || dist > stern_dist + 34.0 {
                    let boost = dist > stern_dist + 50.0
                        || (t_spd > attack * 0.75 && dist > stern_dist + 18.0);
                    let close_spd =
                        (six_dist * 1.65).clamp(42.0, attack * if boost { 1.15 } else { 0.88 });
                    let slot_dir = v_norm(v_add(to_six, v_scale(aim_dir, 22.0)));
                    let vel = v_add(ctx.target_vel, v_scale(slot_dir, close_spd));
                    (vel, boost)
                } else {
                    let range_err = (dist - (stern_dist + weave.2)).clamp(-24.0, 55.0);
                    let raw_pursuit = t_spd + range_err * 1.45;
                    let boost = raw_pursuit > RULE_MAX_SPEED * 0.92;
                    let max_pursuit = if boost {
                        RULE_MAX_SPEED * 1.50
                    } else {
                        RULE_MAX_SPEED
                    };
                    let pursuit_spd = raw_pursuit.clamp(0.0, max_pursuit);
                    let trim = v_scale(to_six, if t_spd < 15.0 { 1.35 } else { 0.55 });
                    (v_add(v_scale(aim_dir, pursuit_spd), trim), boost)
                }
            }
        }
        BotManeuver::BreakOff => {
            let boost = dist < 65.0;
            (v_scale(ctx.break_dir, evade), boost)
        }
        BotManeuver::Evade => {
            let axis = v_norm(ctx.break_dir);
            let up_ref = if axis[1].abs() > 0.85 {
                [1.0, 0.0, 0.0]
            } else {
                [0.0, 1.0, 0.0]
            };
            let u = v_norm(v_cross(axis, up_ref));
            let v = v_norm(v_cross(axis, u));
            let spin = ctx.clock_secs * 3.8 * ctx.orbit_sign;
            let helix = v_add(v_scale(u, spin.cos() * 0.65), v_scale(v, spin.sin() * 0.65));
            (v_scale(v_norm(v_add(axis, helix)), evade), true)
        }
    }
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

pub fn velocity_to_thrust(desired_vel: [f32; 3]) -> (i8, i8, i8) {
    let cmd = v_clamp_len(v_scale(desired_vel, 1.0 / RULE_MAX_SPEED), 1.0);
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

pub(crate) fn compute_arena_pull(pos: [f32; 3]) -> [f32; 3] {
    let mut pull = [0.0_f32; 3];
    let horiz = pos[0].hypot(pos[2]);
    if horiz > ARENA_SOFT_RADIUS {
        let excess = ((horiz - ARENA_SOFT_RADIUS) / 160.0).min(1.5);
        pull[0] -= (pos[0] / horiz) * excess;
        pull[2] -= (pos[2] / horiz) * excess;
    }
    if pos[1].abs() > ARENA_SOFT_ALTITUDE {
        let excess = ((pos[1].abs() - ARENA_SOFT_ALTITUDE) / 90.0).min(1.5);
        pull[1] -= pos[1].signum() * excess;
    }
    pull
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
