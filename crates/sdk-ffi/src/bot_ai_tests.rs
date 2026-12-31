use crate::bot_ai::SpaceBotAi;
use crate::bot_steering::{
    BotDifficulty, BotManeuver, DifficultyProfile, MIN_CMD_SPEED, RULE_MAX_SPEED,
    compute_arena_pull, compute_obstacle_avoidance, rotate_toward, step_heading_smooth, v_add,
    v_clamp_len, v_dot, v_len, v_lerp, v_norm, v_scale, v_sub, velocity_to_thrust,
};
use crate::genre::{BTN_BOOST, BTN_FIRE, BTN_FIRE_MISSILE, BasicInput, DecodedEntity};

fn mk_ship(owner: u32, pos: [f32; 3], hp: f32, shield: f32) -> DecodedEntity {
    DecodedEntity {
        id: u64::from(owner),
        x: pos[0],
        y: pos[1],
        z: pos[2],
        yaw: 0.0,
        pitch: 0.0,
        owner,
        team: 0,
        hp,
        shield,
        alive: true,
        shot_seq: 0,
        weapon: 0,
        character: 0,
        aux: 0,
    }
}

fn thrust_to_vel(inp: BasicInput, vert: i8) -> [f32; 3] {
    let local = v_clamp_len(
        [
            f32::from(inp.move_x.max(-127)) / 127.0,
            f32::from(vert.max(-127)) / 127.0,
            -f32::from(inp.move_y.max(-127)) / 127.0,
        ],
        1.0,
    );
    v_scale(local, RULE_MAX_SPEED)
}

fn thrust_to_vel_with_boost(inp: BasicInput, vert: i8) -> [f32; 3] {
    let boost = if (inp.buttons & BTN_BOOST) != 0 {
        1.6
    } else {
        1.0
    };
    v_scale(thrust_to_vel(inp, vert), boost)
}

fn step_bot_kinematics(
    pos: &mut [f32; 3],
    vel: &mut [f32; 3],
    inp: BasicInput,
    vert: i8,
    dt: f32,
) -> f32 {
    let target_vel = thrust_to_vel_with_boost(inp, vert);
    let boosted = (inp.buttons & BTN_BOOST) != 0;
    let cap = if boosted {
        RULE_MAX_SPEED * 1.6
    } else {
        RULE_MAX_SPEED
    };
    *vel = v_clamp_len(v_lerp(*vel, target_vel, (6.0 * dt).min(1.0)), cap);
    *pos = v_add(*pos, v_scale(*vel, dt));
    if boosted { v_len(target_vel) } else { 0.0 }
}

fn step_player_chaser(
    pos: &mut [f32; 3],
    dir: &mut [f32; 3],
    ang_vel: &mut [f32; 3],
    target_pos: [f32; 3],
    dt: f32,
) {
    let to_target = v_sub(target_pos, *pos);
    let aim = v_scale(to_target, 1.0 / v_len(to_target).max(0.1));
    *dir = step_heading_smooth(*dir, ang_vel, aim, 1.45, 5.5, [0.0, 1.0, 0.0], dt);
    *pos = v_add(*pos, v_scale(*dir, 130.0 * dt));
}

fn is_target_visible(player_pos: [f32; 3], player_dir: [f32; 3], target_pos: [f32; 3]) -> bool {
    let offset = v_sub(target_pos, player_pos);
    let dist = v_len(offset).max(0.1);
    v_dot(player_dir, v_scale(offset, 1.0 / dist)) >= 0.70 && (25.0..=240.0).contains(&dist)
}

#[test]
fn velocity_to_thrust_scales_proportionally_below_max_speed() {
    let (tx, ty, tz) = velocity_to_thrust([0.0, 0.0, -125.0]);
    assert_eq!(tx, 0);
    assert_eq!(ty, 0);
    assert!(
        (62..=65).contains(&tz),
        "expected ~half forward thrust, got {tz}"
    );
}

#[test]
fn bot_closes_from_far_range_and_evades_on_damage() {
    let mut ai = SpaceBotAi::new(1);
    let dt = 1.0 / 30.0;
    let mut pos = [0.0_f32, 0.0, -320.0];
    let mut vel = [0.0_f32; 3];

    let mut tick = 0_u32;
    for _ in 0..120 {
        tick += 1;
        let entities = [
            mk_ship(1, [0.0, 0.0, 0.0], 100.0, 100.0),
            mk_ship(2, pos, 100.0, 100.0),
        ];
        let (inp, vert) = ai.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &entities,
        );
        let target_vel = thrust_to_vel(inp, vert);
        vel = v_lerp(vel, target_vel, (6.0 * dt).min(1.0));
        pos = v_add(pos, v_scale(vel, dt));
        if v_len(pos) < 160.0 && ai.maneuver() == BotManeuver::Attack {
            break;
        }
    }

    let dist = v_len(pos);
    assert!(
        dist < 175.0,
        "bot should close inside dogfight range (<175m), got {dist:.1}m"
    );

    tick += 1;
    let damaged = [
        mk_ship(1, [0.0, 0.0, 0.0], 100.0, 100.0),
        mk_ship(2, pos, 80.0, 50.0),
    ];
    let _ = ai.step(
        dt,
        2,
        Some(1),
        BotDifficulty::Normal,
        tick,
        30,
        tick,
        &damaged,
    );
    assert_eq!(ai.maneuver(), BotManeuver::Evade);
}

#[test]
fn easy_bot_under_tail_pursuit_is_catchable_and_turns_smoothly() {
    let mut ai = SpaceBotAi::new(0);
    let dt = 1.0 / 30.0;
    let profile = DifficultyProfile::for_difficulty(BotDifficulty::Easy);

    let mut bot_pos = [0.0_f32, 0.0, -100.0];
    let mut bot_vel = [0.0_f32, 0.0, -105.0];
    let mut player_pos = [0.0_f32, 0.0, -20.0];

    let mut prev_dir: Option<[f32; 3]> = None;
    let mut saw_defensive = false;
    let mut min_defensive_speed = f32::MAX;

    for tick in 1..=180u32 {
        // Player chases directly behind bot at cruise speed (~210 m/s).
        let to_bot = v_sub(bot_pos, player_pos);
        let p_dir = v_norm(to_bot);
        player_pos = v_add(player_pos, v_scale(p_dir, 140.0 * dt));

        let entities = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let (inp, vert) = ai.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &entities,
        );
        assert_eq!(
            inp.buttons & BTN_BOOST,
            0,
            "Easy bot must never use afterburner boost"
        );

        let cmd_vel = thrust_to_vel(inp, vert);
        let cmd_spd = v_len(cmd_vel);
        assert!(
            cmd_spd <= 135.0,
            "Easy bot speed must stay <= 135 m/s so player can catch it, got {cmd_spd:.1} m/s"
        );

        let cur_dir = v_norm(cmd_vel);
        if let Some(prev) = prev_dir {
            let step_angle = v_dot(prev, cur_dir).clamp(-1.0, 1.0).acos();
            // Account for i8 thrust quantization (~0.05 rad) on top of max_turn_rate_rad * dt.
            assert!(
                step_angle <= profile.max_turn_rate_rad * dt + 0.06,
                "Easy angular step {step_angle:.4} rad exceeded bound {:.4} rad",
                profile.max_turn_rate_rad * dt
            );
        }
        prev_dir = Some(cur_dir);

        if matches!(
            ai.maneuver(),
            BotManeuver::ContinuousTurn | BotManeuver::Evade | BotManeuver::GetAway
        ) {
            saw_defensive = true;
            min_defensive_speed = min_defensive_speed.min(cmd_spd);
        }

        bot_vel = v_lerp(bot_vel, cmd_vel, (6.0 * dt).min(1.0));
        bot_pos = v_add(bot_pos, v_scale(bot_vel, dt));
    }

    assert!(
        saw_defensive,
        "Easy bot under tail pursuit should enter ContinuousTurn or Evade"
    );
    assert!(
        min_defensive_speed <= 108.0,
        "Easy bot should slow toward evade_speed (~100 m/s), min was {min_defensive_speed:.1} m/s"
    );
}

#[test]
fn reversal_rotates_smoothly_without_stalling_through_zero() {
    let cur = [0.0_f32, 0.0, -1.0];
    let opposite = [0.0_f32, 0.0, 1.0];
    let max_step = 1.15 * (1.0 / 30.0);
    let mut heading = cur;

    for _ in 0..90 {
        let next = rotate_toward(heading, opposite, max_step, [0.0, 1.0, 0.0]);
        let len = v_len(next);
        assert!(
            (len - 1.0).abs() < 1e-4,
            "rotated heading must stay unit length, got {len}"
        );
        let step_angle = v_dot(heading, next).clamp(-1.0, 1.0).acos();
        assert!(
            step_angle <= max_step + 1e-4,
            "angular step {step_angle:.4} exceeded {max_step:.4}"
        );
        heading = next;
    }
    assert!(
        v_dot(heading, opposite) > 0.99,
        "heading should complete 180-degree reversal smoothly"
    );

    // Also verify SpaceBotAi::step never drops speed below MIN_CMD_SPEED during a 180-degree turn.
    let mut ai = SpaceBotAi::new(3);
    let dt = 1.0 / 30.0;
    let bot_pos = [0.0_f32, 0.0, 0.0];
    let target_pos = [0.0_f32, 0.0, 200.0];
    for tick in 1..=90u32 {
        let entities = [
            mk_ship(1, target_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let (inp, vert) = ai.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &entities,
        );
        let spd = v_len(thrust_to_vel(inp, vert));
        assert!(
            spd >= MIN_CMD_SPEED - 3.0,
            "speed must never collapse through zero during reversal, got {spd:.1} m/s"
        );
    }
}

#[test]
fn close_pass_enters_get_away_and_hard_uses_boost() {
    let mut ai = SpaceBotAi::new(2);
    let dt = 1.0 / 30.0;

    // First align bot heading toward target at 150m, then move target to 45m directly ahead.
    let bot_pos = [0.0_f32, 0.0, 0.0];
    let mut target_pos = [0.0_f32, 0.0, -150.0];
    let mut tick = 0_u32;
    for _ in 0..60 {
        tick += 1;
        let entities = [
            mk_ship(1, target_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let _ = ai.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Hard,
            tick,
            30,
            tick,
            &entities,
        );
    }

    target_pos = [0.0, 0.0, -45.0];
    tick += 1;
    let entities = [
        mk_ship(1, target_pos, 100.0, 100.0),
        mk_ship(2, bot_pos, 100.0, 100.0),
    ];
    let (inp, _) = ai.step(
        dt,
        2,
        Some(1),
        BotDifficulty::Hard,
        tick,
        30,
        tick,
        &entities,
    );
    assert_eq!(ai.maneuver(), BotManeuver::GetAway);
    assert_ne!(
        inp.buttons & BTN_BOOST,
        0,
        "Hard bot should engage BTN_BOOST during GetAway extension"
    );
}

#[test]
fn stalemate_breaker_triggers_when_target_stays_off_nose() {
    let mut ai = SpaceBotAi::new(4);
    let dt = 1.0 / 30.0;
    let bot_pos = [0.0_f32, 0.0, 0.0];
    let mut broke_stalemate = false;

    // Keep target orbiting behind/beside bot at 150m (outside tail-threat 145m radius,
    // inside stalemate 190m radius) so dot_to_target stays < 0.35.
    let mut last_dir = [0.0_f32, 0.0, -1.0];
    for tick in 1..=200u32 {
        let target_pos = v_scale(last_dir, -150.0);
        let entities = [
            mk_ship(1, target_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let (inp, vert) = ai.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Hard,
            tick,
            30,
            tick,
            &entities,
        );
        last_dir = v_norm(thrust_to_vel(inp, vert));
        if matches!(
            ai.maneuver(),
            BotManeuver::GetAway | BotManeuver::ContinuousTurn
        ) {
            broke_stalemate = true;
            break;
        }
    }

    assert!(
        broke_stalemate,
        "bot should break turn-fight stalemate into GetAway or ContinuousTurn"
    );
}

#[test]
fn obstacle_avoidance_and_arena_bounds_steer_bot_safely() {
    let obstacles = rules_space::default_arena_obstacles();
    assert!(!obstacles.is_empty());
    let obs = &obstacles[0];
    let near_obs = v_add(obs.center, [obs.radius + 15.0, 0.0, 0.0]);
    let push = compute_obstacle_avoidance(std::slice::from_ref(obs), near_obs);
    assert!(
        push[0] > 0.5,
        "obstacle avoidance should push away from obstacle center (+X), got {push:?}"
    );

    let out_of_bounds = [580.0_f32, 0.0, 0.0];
    let pull = compute_arena_pull(out_of_bounds, 350.0);
    assert!(
        pull[0] < -0.5,
        "arena pull should steer out-of-bounds ship back toward origin (-X), got {pull:?}"
    );

    // End-to-end check: a bot patrolling far outside the arena turns back toward origin.
    let mut ai = SpaceBotAi::new(5);
    let dt = 1.0 / 30.0;
    let mut last_vel = [0.0_f32; 3];
    for tick in 1..=90u32 {
        let entities = [mk_ship(2, out_of_bounds, 100.0, 100.0)];
        let (inp, vert) = ai.step(
            dt,
            2,
            None,
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &entities,
        );
        last_vel = thrust_to_vel(inp, vert);
    }
    assert!(
        last_vel[0] < -30.0,
        "out-of-bounds bot should steer back toward arena (-X), got {last_vel:?}"
    );
}

#[test]
fn bot_fires_salvo_bursts_with_cooling_window() {
    let mut ai = SpaceBotAi::new(2);
    let dt = 1.0 / 30.0;
    let mut player_pos = [0.0_f32, 0.0, -140.0];
    let player_vel = [0.0_f32, 0.0, -90.0];
    let mut bot_pos = [0.0_f32, 0.0, 0.0];

    let mut shots = 0_u32;
    let mut saw_first_shot = false;
    let mut quiet_streak = 0_u32;
    let mut max_quiet_after_shot = 0_u32;

    for tick in 1..=210u32 {
        player_pos = v_add(player_pos, v_scale(player_vel, dt));
        bot_pos = v_add(bot_pos, v_scale(player_vel, dt));
        let entities = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let (inp, _) = ai.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &entities,
        );
        if inp.buttons & BTN_FIRE != 0 {
            shots += 1;
            saw_first_shot = true;
            quiet_streak = 0;
        } else if saw_first_shot {
            quiet_streak += 1;
            max_quiet_after_shot = max_quiet_after_shot.max(quiet_streak);
        }
    }

    assert!(shots >= 4, "expected at least one full salvo, got {shots}");
    assert!(
        max_quiet_after_shot >= 20,
        "expected >=20 quiet ticks (~0.8s burst pause) between salvos, got {max_quiet_after_shot}"
    );
}

#[test]
fn tail_patience_scales_by_difficulty() {
    let dt = 1.0 / 30.0;
    let is_defensive = |m: BotManeuver| {
        matches!(
            m,
            BotManeuver::Evade | BotManeuver::ContinuousTurn | BotManeuver::GetAway
        )
    };

    let time_to_break = |difficulty: BotDifficulty, max_secs: f32| -> Option<f32> {
        let mut ai = SpaceBotAi::new(0);
        let mut bot_pos = [0.0_f32, 0.0, 0.0];
        let mut bot_dir = [0.0_f32, 0.0, -1.0];
        let max_ticks = (max_secs / dt).round() as u32;

        for tick in 1..=max_ticks {
            let attacker_pos = v_sub(bot_pos, v_scale(bot_dir, 80.0));
            let entities = [
                mk_ship(1, attacker_pos, 100.0, 100.0),
                mk_ship(2, bot_pos, 100.0, 100.0),
            ];
            let (inp, vert) = ai.step(dt, 2, Some(1), difficulty, tick, 30, tick, &entities);
            if is_defensive(ai.maneuver()) {
                return Some(tick as f32 * dt);
            }
            bot_dir = v_norm(thrust_to_vel(inp, vert));
            bot_pos = v_add(bot_pos, v_scale(bot_dir, 85.0 * dt));
        }
        None
    };

    assert!(
        time_to_break(BotDifficulty::Easy, 4.5).is_none(),
        "Easy bot must NOT break into defensive maneuvers during 4.5s of tail pursuit"
    );
    let normal_t = time_to_break(BotDifficulty::Normal, 4.5)
        .expect("Normal bot should break off tail pursuit within 4.5s");
    let hard_t = time_to_break(BotDifficulty::Hard, 2.0)
        .expect("Hard bot should break off tail pursuit quickly");

    assert!(
        hard_t <= 1.1,
        "Hard bot should break off tail pursuit within ~1.0s, took {hard_t:.2}s"
    );
    assert!(
        normal_t > hard_t + 1.0,
        "Normal tail patience ({normal_t:.2}s) must exceed Hard ({hard_t:.2}s)"
    );
}

#[test]
fn damage_threshold_before_evading_scales_by_difficulty() {
    let dt = 1.0 / 30.0;
    let bot_pos = [0.0_f32, 0.0, 0.0];
    let target_pos = [0.0_f32, 0.0, -140.0];

    // Easy: single 25-dmg hit must NOT trigger Evade; sustained >= 85 dmg MUST trigger Evade.
    let mut easy = SpaceBotAi::new(1);
    let mut shield = 100.0_f32;
    let mut hp = 100.0_f32;
    for tick in 1..=3u32 {
        let entities = [
            mk_ship(1, target_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, hp, shield),
        ];
        let _ = easy.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &entities,
        );
    }
    shield -= 25.0;
    let entities = [
        mk_ship(1, target_pos, 100.0, 100.0),
        mk_ship(2, bot_pos, hp, shield),
    ];
    let _ = easy.step(dt, 2, Some(1), BotDifficulty::Easy, 4, 30, 4, &entities);
    assert_ne!(
        easy.maneuver(),
        BotManeuver::Evade,
        "Single 25-dmg hit must not trigger Evade on Easy"
    );

    // Apply three more 25-dmg hits (total 100 dmg >= 85 threshold).
    for (i, tick) in (5..=7u32).enumerate() {
        if i < 2 {
            shield -= 25.0;
        } else {
            hp -= 25.0;
        }
        let entities = [
            mk_ship(1, target_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, hp, shield),
        ];
        let _ = easy.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &entities,
        );
    }
    assert_eq!(
        easy.maneuver(),
        BotManeuver::Evade,
        "Sustained >= 85 dmg must trigger Evade on Easy"
    );

    // Hard: single 25-dmg hit immediately triggers Evade.
    let mut hard = SpaceBotAi::new(1);
    for tick in 1..=3u32 {
        let entities = [
            mk_ship(1, target_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let _ = hard.step(
            dt,
            2,
            Some(1),
            BotDifficulty::Hard,
            tick,
            30,
            tick,
            &entities,
        );
    }
    let hit_entities = [
        mk_ship(1, target_pos, 100.0, 100.0),
        mk_ship(2, bot_pos, 100.0, 75.0),
    ];
    let _ = hard.step(dt, 2, Some(1), BotDifficulty::Hard, 4, 30, 4, &hit_entities);
    assert_eq!(
        hard.maneuver(),
        BotManeuver::Evade,
        "Single 25-dmg hit must trigger Evade on Hard"
    );
}

#[test]
fn turn_rate_hierarchy_and_180_smoothness() {
    let dt = 1.0 / 30.0;
    let measure_turned_1s = |difficulty: BotDifficulty, goal: [f32; 3]| -> f32 {
        let profile = DifficultyProfile::for_difficulty(difficulty);
        let start = [0.0_f32, 0.0, -1.0];
        let mut fwd = start;
        let mut ang_vel = [0.0_f32; 3];
        for _ in 0..30 {
            fwd = step_heading_smooth(
                fwd,
                &mut ang_vel,
                goal,
                profile.max_turn_rate_rad,
                profile.turn_smoothing_rate,
                [0.0, 1.0, 0.0],
                dt,
            );
            assert!(
                fwd.iter().all(|v| v.is_finite()),
                "heading must never contain NaN/inf"
            );
            assert!(
                (v_len(fwd) - 1.0).abs() < 1e-4,
                "heading must remain unit length"
            );
        }
        v_dot(start, fwd).clamp(-1.0, 1.0).acos()
    };

    // 180-degree reversal over 1.0s: Easy < Normal < Hard <= 1.86 rad.
    let goal_180 = [0.0_f32, 0.0, 1.0];
    let easy_180 = measure_turned_1s(BotDifficulty::Easy, goal_180);
    let normal_180 = measure_turned_1s(BotDifficulty::Normal, goal_180);
    let hard_180 = measure_turned_1s(BotDifficulty::Hard, goal_180);
    assert!(
        easy_180 > 0.25 && easy_180 < normal_180 && normal_180 < hard_180 && hard_180 <= 1.86,
        "expected 0.25 < Easy ({easy_180:.3}) < Normal ({normal_180:.3}) < Hard ({hard_180:.3}) <= 1.86"
    );

    // 90-degree turn over 1.0s: Easy < Normal < Hard.
    let goal_90 = [1.0_f32, 0.0, 0.0];
    let easy_90 = measure_turned_1s(BotDifficulty::Easy, goal_90);
    let normal_90 = measure_turned_1s(BotDifficulty::Normal, goal_90);
    let hard_90 = measure_turned_1s(BotDifficulty::Hard, goal_90);
    assert!(
        easy_90 < normal_90 && normal_90 < hard_90,
        "expected 90-deg turn Easy ({easy_90:.3}) < Normal ({normal_90:.3}) < Hard ({hard_90:.3})"
    );

    // Exact 180-degree reversal smoothly sweeps through 90 degrees and converges to [0, 0, 1].
    let profile = DifficultyProfile::for_difficulty(BotDifficulty::Easy);
    let mut fwd = [0.0_f32, 0.0, -1.0];
    let mut ang_vel = [0.0_f32; 3];
    let mut passed_90 = false;
    for _ in 0..240 {
        fwd = step_heading_smooth(
            fwd,
            &mut ang_vel,
            goal_180,
            profile.max_turn_rate_rad,
            profile.turn_smoothing_rate,
            [0.0, 1.0, 0.0],
            dt,
        );
        if fwd[0].abs() > 0.9 {
            passed_90 = true;
        }
    }
    assert!(
        passed_90,
        "exact 180-degree reversal must sweep smoothly through 90 degrees"
    );
    assert!(
        v_dot(fwd, goal_180) > 0.99,
        "exact 180-degree reversal must converge to goal, got {fwd:?}"
    );
}

struct Duel {
    pre_pass_visible_s: f32,
    visible_s: f32,
    max_streak_s: f32,
    min_distance: f32,
    max_separation: f32,
    reengaged: bool,
    vertical_span: f32,
    turn_flips: u32,
    peak_boost_speed: f32,
}

fn sim_duel(seed: u32, diff: BotDifficulty, head_on: bool) -> Duel {
    let (mut bot_pos, bot_init_dir, bot_init_speed, mut player_pos, player_init_dir, ticks) =
        if head_on {
            (
                [0.0, 0.0, -180.0],
                [0.0, 0.0, 1.0],
                95.0,
                [0.0, 0.0, 180.0],
                [0.0, 0.0, -1.0],
                420,
            )
        } else {
            (
                [0.0, 0.0, 0.0],
                [0.0, 0.0, -1.0],
                110.0,
                [0.0, 0.0, 100.0],
                [0.0, 0.0, -1.0],
                540,
            )
        };
    let dt = 1.0 / 30.0;
    let mut ai = SpaceBotAi::new(seed);
    ai.set_heading(bot_init_dir);
    let mut bot_vel = v_scale(bot_init_dir, bot_init_speed);
    let mut player_dir = player_init_dir;
    let mut player_ang_vel = [0.0; 3];
    let (mut pre_pass_visible, mut visible_ticks, mut streak_ticks, mut max_streak_ticks) =
        (0_u32, 0_u32, 0_u32, 0_u32);
    let (mut min_distance, mut max_separation, mut peak_boost_speed) = (f32::MAX, 0.0_f32, 0.0_f32);
    let (mut passed, mut separated, mut reengaged) = (false, false, false);
    let (mut min_y, mut max_y) = (bot_pos[1], bot_pos[1]);
    let (mut prev_horiz_dir, mut yaw_accum, mut turn_sign, mut turn_flips) =
        (None::<[f32; 2]>, 0.0_f32, 0_i8, 0_u32);

    for tick in 1..=ticks {
        step_player_chaser(
            &mut player_pos,
            &mut player_dir,
            &mut player_ang_vel,
            bot_pos,
            dt,
        );

        let ents = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
        ];
        let (inp, vert) = ai.step(dt, 2, Some(1), diff, tick, 30, tick, &ents);
        let boost_spd = step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);
        peak_boost_speed = peak_boost_speed.max(boost_spd);

        min_y = min_y.min(bot_pos[1]);
        max_y = max_y.max(bot_pos[1]);
        let dist_now = v_len(v_sub(bot_pos, player_pos)).max(0.1);
        min_distance = min_distance.min(dist_now);
        if is_target_visible(player_pos, player_dir, bot_pos) {
            visible_ticks += 1;
            pre_pass_visible += u32::from(!passed);
            streak_ticks += 1;
            max_streak_ticks = max_streak_ticks.max(streak_ticks);
        } else {
            streak_ticks = 0;
        }
        if dist_now < 80.0 {
            passed = true;
        } else if passed {
            max_separation = max_separation.max(dist_now);
            separated |= max_separation >= 115.0;
            let attacking = matches!(ai.maneuver(), BotManeuver::Attack | BotManeuver::GetBehind);
            reengaged |= separated && dist_now < max_separation - 20.0 && attacking;
        }
        let horiz_speed = bot_vel[0].hypot(bot_vel[2]);
        if horiz_speed > 25.0 {
            let horiz_dir = [bot_vel[0] / horiz_speed, bot_vel[2] / horiz_speed];
            if let Some(prev) = prev_horiz_dir {
                let delta_yaw = (prev[0] * horiz_dir[1] - prev[1] * horiz_dir[0])
                    .clamp(-1.0, 1.0)
                    .asin();
                if delta_yaw.abs() > 0.002 {
                    yaw_accum = if yaw_accum * delta_yaw < 0.0 {
                        delta_yaw
                    } else {
                        yaw_accum + delta_yaw
                    };
                    if yaw_accum.abs() >= 0.30 {
                        let sign = if yaw_accum > 0.0 { 1 } else { -1 };
                        turn_flips += u32::from(turn_sign != 0 && sign != turn_sign);
                        turn_sign = sign;
                    }
                }
            }
            prev_horiz_dir = Some(horiz_dir);
        }
    }
    Duel {
        pre_pass_visible_s: pre_pass_visible as f32 * dt,
        visible_s: visible_ticks as f32 * dt,
        max_streak_s: max_streak_ticks as f32 * dt,
        min_distance,
        max_separation,
        reengaged,
        vertical_span: max_y - min_y,
        turn_flips,
        peak_boost_speed,
    }
}

#[test]
fn aligned_head_on_approach_disengage_and_reengage() {
    for diff in [
        BotDifficulty::Easy,
        BotDifficulty::Normal,
        BotDifficulty::Hard,
    ] {
        for seed in 0..3u32 {
            let duel = sim_duel(seed, diff, true);
            assert!(
                duel.pre_pass_visible_s >= 0.70,
                "{diff:?} s{seed} pre_pass_visible_s={:.2}",
                duel.pre_pass_visible_s
            );
            if diff != BotDifficulty::Easy {
                assert!(
                    duel.min_distance >= 12.0,
                    "{diff:?} s{seed} min_distance={:.1}",
                    duel.min_distance
                );
            }
            assert!(
                duel.max_separation >= 115.0 && duel.reengaged,
                "{diff:?} s{seed} max_separation={:.1} reengaged={}",
                duel.max_separation,
                duel.reengaged
            );
            assert!(
                duel.peak_boost_speed <= 125.0 * 1.6 + 3.0,
                "{diff:?} s{seed} peak_boost_speed={:.1}",
                duel.peak_boost_speed
            );
        }
    }
}

#[test]
fn tail_chase_window_variety_and_altitude_reattack() {
    let mut easy_streak_sum = 0.0_f32;
    for diff in [
        BotDifficulty::Easy,
        BotDifficulty::Normal,
        BotDifficulty::Hard,
    ] {
        let (mut total_flips, mut max_vertical_span) = (0_u32, 0.0_f32);
        for seed in 0..3u32 {
            let duel = sim_duel(seed, diff, false);
            assert!(
                duel.visible_s >= 3.5,
                "{diff:?} s{seed} visible_s={:.2}",
                duel.visible_s
            );
            if diff == BotDifficulty::Easy {
                easy_streak_sum += duel.max_streak_s;
            }
            total_flips += duel.turn_flips;
            max_vertical_span = max_vertical_span.max(duel.vertical_span);
        }
        assert!(
            max_vertical_span >= 45.0,
            "{diff:?} max_vertical_span={max_vertical_span:.1}"
        );
        let min_flips = if diff == BotDifficulty::Easy { 2 } else { 4 };
        assert!(
            total_flips >= min_flips,
            "{diff:?} total_flips={total_flips}"
        );
    }
    assert!(
        easy_streak_sum / 3.0 >= 4.5,
        "Easy mean streak={:.2}",
        easy_streak_sum / 3.0
    );

    let mut ai = SpaceBotAi::new(7);
    ai.set_heading([0.0, 0.0, -1.0]);
    let ents = [
        mk_ship(1, [0.0, 160.0, -120.0], 100.0, 100.0),
        mk_ship(2, [0.0, 80.0, 0.0], 100.0, 100.0),
    ];
    let mut vert = 0_i8;
    for tick in 1..=30 {
        vert = ai
            .step(
                1.0 / 30.0,
                2,
                Some(1),
                BotDifficulty::Normal,
                tick,
                30,
                tick,
                &ents,
            )
            .1;
    }
    assert!(
        vert > 10,
        "bot at y=80m must climb toward y=160m, got vert={vert}"
    );
}

#[test]
fn three_bot_normal_staggers_close_pressure_and_keeps_target_playable() {
    let dt = 1.0 / 30.0;
    let mut player_pos = [0.0_f32, 0.0, 180.0];
    let mut player_dir = [0.0_f32, 0.0, -1.0];
    let mut player_ang_vel = [0.0_f32; 3];
    let mut bot_pos = [
        [0.0_f32, 0.0, -90.0],
        [-110.0_f32, 18.0, -145.0],
        [125.0_f32, -15.0, -195.0],
    ];
    let mut bot_vel = [0, 1, 2].map(|i| v_scale(v_norm(v_sub(player_pos, bot_pos[i])), 110.0));
    let mut bots = [SpaceBotAi::new(0), SpaceBotAi::new(1), SpaceBotAi::new(2)];
    for i in 0..3 {
        bots[i].set_heading(v_norm(bot_vel[i]));
    }

    let (mut visible_ticks, mut streak, mut max_streak) = (0_u32, 0_u32, 0_u32);
    let (mut sim_close_ticks, mut engaging_ticks) = (0_u32, 0_u32);
    let (mut spread_sum, mut spread_cnt) = (0.0_f32, 0_u32);

    for tick in 1..=600_u32 {
        step_player_chaser(
            &mut player_pos,
            &mut player_dir,
            &mut player_ang_vel,
            bot_pos[1],
            dt,
        );

        let ents = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos[0], 100.0, 100.0),
            mk_ship(3, bot_pos[1], 100.0, 100.0),
            mk_ship(4, bot_pos[2], 100.0, 100.0),
        ];
        let mut close_count = 0_u32;
        let mut active_attackers = 0_u32;
        let mut near_dirs = Vec::with_capacity(3);
        for i in 0..3 {
            let (inp, vert) = bots[i].step(
                dt,
                (i + 2) as u32,
                Some(1),
                BotDifficulty::Normal,
                tick,
                30,
                tick,
                &ents,
            );
            step_bot_kinematics(&mut bot_pos[i], &mut bot_vel[i], inp, vert, dt);

            let offset = v_sub(bot_pos[i], player_pos);
            let dist = v_len(offset);
            close_count += u32::from(dist < 110.0);
            active_attackers += u32::from(
                dist < 240.0
                    && matches!(
                        bots[i].maneuver(),
                        BotManeuver::Attack | BotManeuver::GetBehind
                    ),
            );
            if dist < 220.0 {
                near_dirs.push(v_norm(offset));
            }
        }
        sim_close_ticks += u32::from(close_count >= 2);
        engaging_ticks += u32::from(active_attackers >= 1);
        if near_dirs.len() >= 2 {
            let min_ang = (0..near_dirs.len())
                .flat_map(|a| ((a + 1)..near_dirs.len()).map(move |b| (a, b)))
                .map(|(a, b)| v_dot(near_dirs[a], near_dirs[b]).clamp(-1.0, 1.0).acos())
                .fold(f32::MAX, f32::min);
            spread_sum += min_ang;
            spread_cnt += 1;
        }
        if is_target_visible(player_pos, player_dir, bot_pos[1]) {
            visible_ticks += 1;
            streak += 1;
            max_streak = max_streak.max(streak);
        } else {
            streak = 0;
        }
    }

    let visible_s = visible_ticks as f32 * dt;
    let max_streak_s = max_streak as f32 * dt;
    let sim_close_s = sim_close_ticks as f32 * dt;
    let engaging_s = engaging_ticks as f32 * dt;
    let avg_spread_deg = (spread_sum / spread_cnt.max(1) as f32).to_degrees();
    assert!(
        visible_s >= 14.0 && max_streak_s >= 10.0,
        "vis={visible_s:.2}s streak={max_streak_s:.2}s"
    );
    assert!(
        sim_close_s <= 3.5,
        "simultaneous <110m pile-up={sim_close_s:.2}s"
    );
    assert!(engaging_s >= 17.0, "at least one engaging={engaging_s:.2}s");
    assert!(
        avg_spread_deg >= 65.0,
        "approach spread={avg_spread_deg:.1}deg"
    );
}

#[test]
fn flank_stagger_total_order_prevents_cyclic_handoff() {
    let dt = 1.0 / 30.0;
    // Distances 120/126/132 with owners 4/3/2 form a 3-cycle under the old non-transitive band.
    let ents = [
        mk_ship(1, [0.0, 0.0, 0.0], 100.0, 100.0),
        mk_ship(4, [0.0, 0.0, -120.0], 100.0, 100.0),
        mk_ship(3, [0.0, 0.0, -126.0], 100.0, 100.0),
        mk_ship(2, [0.0, 0.0, -132.0], 100.0, 100.0),
    ];
    let mut bots = [
        (4_u32, SpaceBotAi::new(0)),
        (3_u32, SpaceBotAi::new(1)),
        (2_u32, SpaceBotAi::new(2)),
    ];
    for (owner, bot) in &mut bots {
        bot.set_heading([0.0, 0.0, 1.0]);
        let _ = bot.step(dt, *owner, Some(1), BotDifficulty::Normal, 1, 30, 1, &ents);
    }
    let flanking: Vec<(u32, bool)> = bots.iter().map(|(o, b)| (*o, b.is_flanking())).collect();
    // Bucket 12 (owners 3, 4) beats bucket 13 (owner 2); within bucket 12, owner 3 attacks.
    assert_eq!(
        flanking,
        vec![(4, true), (3, false), (2, true)],
        "strict total order must elect exactly one primary attacker with no cycle"
    );
}

#[test]
fn normal_tail_evade_executes_opposite_lateral_feint() {
    let dt = 1.0 / 30.0;
    let mut saw_opposite_feint = false;
    for seed in 0..12_u32 {
        let mut ai = SpaceBotAi::new(seed);
        let init_dir = [0.0_f32, 0.0, -1.0];
        ai.set_heading(init_dir);
        let mut bot_pos = [0.0_f32, 0.0, 150.0];
        let mut bot_vel = v_scale(init_dir, 95.0);
        let mut evade_lat_axis = None::<[f32; 3]>;
        let mut peak_cmd_lat = 0.0_f32;

        for tick in 1..=155_u32 {
            let bot_dir = v_norm(bot_vel);
            let attacker_pos = v_sub(bot_pos, v_scale(bot_dir, 80.0));
            let ents = [
                mk_ship(1, attacker_pos, 100.0, 100.0),
                mk_ship(2, bot_pos, 100.0, 100.0),
            ];
            let (inp, vert) = ai.step(dt, 2, Some(1), BotDifficulty::Normal, tick, 30, tick, &ents);
            let cmd_vel = thrust_to_vel_with_boost(inp, vert);
            step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);

            if evade_lat_axis.is_none() && ai.maneuver() == BotManeuver::Evade {
                let away = v_norm(v_sub(bot_pos, attacker_pos));
                evade_lat_axis = Some(v_norm([-away[2], 0.0, away[0]]));
            }
            if let Some(lat_axis) = evade_lat_axis {
                if ai.maneuver() != BotManeuver::Evade {
                    break;
                }
                let cmd_lat = v_dot(cmd_vel, lat_axis);
                if peak_cmd_lat == 0.0
                    || (cmd_lat * peak_cmd_lat.signum() > peak_cmd_lat.abs()
                        && (peak_cmd_lat.abs() < 50.0 || cmd_lat.signum() == peak_cmd_lat.signum()))
                {
                    peak_cmd_lat = cmd_lat;
                }
                // Opposite sign vs initial break side (non-feint stays > +50 m/s on same side).
                if peak_cmd_lat.abs() >= 50.0 && cmd_lat * peak_cmd_lat.signum() <= -5.0 {
                    saw_opposite_feint = true;
                    break;
                }
            }
        }
        if saw_opposite_feint {
            break;
        }
    }
    assert!(
        saw_opposite_feint,
        "Normal tail evade must execute a feint with actual opposite lateral movement"
    );
}

#[test]
fn target_switch_clears_tail_timer_across_normal_threshold() {
    let dt = 1.0 / 30.0;
    let run_tail = |switch_at_tick: Option<u32>| -> bool {
        let mut ai = SpaceBotAi::new(3);
        let init_dir = [0.0_f32, 0.0, -1.0];
        ai.set_heading(init_dir);
        let mut bot_pos = [0.0_f32, 0.0, 150.0];
        let mut bot_vel = v_scale(init_dir, 95.0);
        // Normal tail_patience_secs is 2.4s (72 ticks); 90 ticks = 3.0s crosses it unless cleared.
        for tick in 1..=90_u32 {
            let target_id = if switch_at_tick.is_some_and(|s| tick > s) {
                9
            } else {
                1
            };
            let attacker_pos = v_sub(bot_pos, v_scale(v_norm(bot_vel), 75.0));
            let ents = [
                mk_ship(target_id, attacker_pos, 100.0, 100.0),
                mk_ship(2, bot_pos, 100.0, 100.0),
            ];
            let (inp, vert) = ai.step(
                dt,
                2,
                Some(target_id),
                BotDifficulty::Normal,
                tick,
                30,
                tick,
                &ents,
            );
            step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);
            if matches!(
                ai.maneuver(),
                BotManeuver::Evade | BotManeuver::GetAway | BotManeuver::ContinuousTurn
            ) {
                return true;
            }
        }
        false
    };

    assert!(
        run_tail(None),
        "3.0s of unbroken tail pursuit must cross Normal's 2.4s threshold"
    );
    assert!(
        !run_tail(Some(54)),
        "switching target at 1.8s (before 2.4s) and trailing 1.2s more must clear tail_timer"
    );
}

const LOCK_MIN_DIST: f32 = 4.0;
const LOCK_MAX_DIST: f32 = 400.0;
const LOCK_MIN_COS: f32 = 0.951_056_5; // cos(18 deg)
const LOCK_WINDOW_TICKS: u32 = 60; // 2.0 s at 30 Hz (1.15s acquisition + 0.85s reaction)
const REACTION_DELAY_TICKS: usize = 8; // ~267 ms at 30 Hz

fn has_clear_los(a: [f32; 3], b: [f32; 3], obstacles: &[rules_space::Obstacle]) -> bool {
    let ab = v_sub(b, a);
    let ab_len_sq = v_dot(ab, ab);
    if ab_len_sq <= 1e-6 {
        return true;
    }
    for obs in obstacles {
        let ao = v_sub(obs.center, a);
        let t = (v_dot(ao, ab) / ab_len_sq).clamp(0.0, 1.0);
        let closest = v_add(a, v_scale(ab, t));
        let d = v_sub(closest, obs.center);
        if v_dot(d, d) <= obs.radius * obs.radius {
            return false;
        }
    }
    true
}

fn is_lock_eligible(
    player_pos: [f32; 3],
    player_dir: [f32; 3],
    target_pos: [f32; 3],
    obstacles: &[rules_space::Obstacle],
) -> bool {
    let offset = v_sub(target_pos, player_pos);
    let dist = v_len(offset);
    if !(dist > LOCK_MIN_DIST && dist <= LOCK_MAX_DIST) {
        return false;
    }
    let dir = v_scale(offset, 1.0 / dist);
    v_dot(player_dir, dir) >= LOCK_MIN_COS && has_clear_los(player_pos, target_pos, obstacles)
}

#[derive(Debug, Default)]
struct LockStats {
    chances: u32,
    longest_streak_s: f32,
    longest_dry_gap_s: f32,
    max_dist_m: f32,
    shots_fired: u32,
    offensive_s: f32,
}

fn finalize_lock_stats(
    windows: &[(u32, u32)],
    longest_streak_ticks: u32,
    total_ticks: u32,
    max_dist_m: f32,
    shots_fired: u32,
    offensive_ticks: u32,
    dt: f32,
) -> LockStats {
    let mut longest_dry = 0_u32;
    let mut cursor = 0_u32;
    for &(start, end) in windows {
        longest_dry = longest_dry.max(start.saturating_sub(cursor));
        cursor = end;
    }
    longest_dry = longest_dry.max(total_ticks.saturating_sub(cursor));
    let chances = windows
        .iter()
        .map(|&(start, end)| (end.saturating_sub(start)) / LOCK_WINDOW_TICKS)
        .sum();
    LockStats {
        chances,
        longest_streak_s: longest_streak_ticks as f32 * dt,
        longest_dry_gap_s: longest_dry as f32 * dt,
        max_dist_m,
        shots_fired,
        offensive_s: offensive_ticks as f32 * dt,
    }
}

fn sim_lock_scenario(
    bot_inits: &[(u32, [f32; 3], [f32; 3])],
    tracked: usize,
    diff: BotDifficulty,
    player_start: [f32; 3],
    player_init_dir: [f32; 3],
    ticks: u32,
) -> LockStats {
    let dt = 1.0 / 30.0;
    let obstacles = rules_space::default_arena_obstacles();
    let mut bots: Vec<SpaceBotAi> = bot_inits
        .iter()
        .map(|&(seed, _, init_vel)| {
            let mut ai = SpaceBotAi::new(seed);
            ai.set_heading(v_norm(init_vel));
            ai
        })
        .collect();
    let mut bot_pos: Vec<[f32; 3]> = bot_inits.iter().map(|&(_, pos, _)| pos).collect();
    let mut bot_vel: Vec<[f32; 3]> = bot_inits.iter().map(|&(_, _, vel)| vel).collect();
    let mut player_pos = player_start;
    let mut player_dir = player_init_dir;
    let mut player_ang_vel = [0.0_f32; 3];
    let mut history = std::collections::VecDeque::from([bot_pos[tracked]; REACTION_DELAY_TICKS]);

    let mut windows: Vec<(u32, u32)> = Vec::new();
    let mut streak_start: Option<u32> = None;
    let mut longest_streak = 0_u32;
    let mut max_dist = 0.0_f32;
    let mut shots = 0_u32;
    let mut offensive_ticks = 0_u32;

    for tick in 1..=ticks {
        let delayed_target = history.pop_front().unwrap_or(bot_pos[tracked]);
        history.push_back(bot_pos[tracked]);
        step_player_chaser(
            &mut player_pos,
            &mut player_dir,
            &mut player_ang_vel,
            delayed_target,
            dt,
        );

        let mut ents = Vec::with_capacity(bots.len() + 1);
        ents.push(mk_ship(1, player_pos, 100.0, 100.0));
        for (i, &pos) in bot_pos.iter().enumerate() {
            ents.push(mk_ship((i + 2) as u32, pos, 100.0, 100.0));
        }

        let mut any_offensive = false;
        for i in 0..bots.len() {
            let (inp, vert) =
                bots[i].step(dt, (i + 2) as u32, Some(1), diff, tick, 30, tick, &ents);
            step_bot_kinematics(&mut bot_pos[i], &mut bot_vel[i], inp, vert, dt);
            if (inp.buttons & BTN_FIRE) != 0 {
                shots += 1;
            }
            let d = v_len(v_sub(bot_pos[i], player_pos));
            if matches!(
                bots[i].maneuver(),
                BotManeuver::Attack | BotManeuver::GetBehind
            ) && d <= 300.0
            {
                any_offensive = true;
            }
        }
        if any_offensive {
            offensive_ticks += 1;
        }
        let dist = v_len(v_sub(bot_pos[tracked], player_pos));
        max_dist = max_dist.max(dist);

        if is_lock_eligible(player_pos, player_dir, bot_pos[tracked], &obstacles) {
            let start = *streak_start.get_or_insert(tick);
            longest_streak = longest_streak.max(tick - start + 1);
        } else if let Some(start) = streak_start.take() {
            let len = tick - start;
            if len >= LOCK_WINDOW_TICKS {
                windows.push((start, tick));
            }
        }
    }
    if let Some(start) = streak_start {
        let len = ticks + 1 - start;
        if len >= LOCK_WINDOW_TICKS {
            windows.push((start, ticks + 1));
        }
    }

    finalize_lock_stats(
        &windows,
        longest_streak,
        ticks,
        max_dist,
        shots,
        offensive_ticks,
        dt,
    )
}

fn sim_lock_duel(
    seed: u32,
    diff: BotDifficulty,
    bot_start: [f32; 3],
    bot_init_vel: [f32; 3],
    player_start: [f32; 3],
    player_init_dir: [f32; 3],
    ticks: u32,
) -> LockStats {
    sim_lock_scenario(
        &[(seed, bot_start, bot_init_vel)],
        0,
        diff,
        player_start,
        player_init_dir,
        ticks,
    )
}

fn sim_lock_three_bot(seed_base: u32, diff: BotDifficulty, ticks: u32) -> LockStats {
    let player_pos = [0.0_f32, 0.0, 180.0];
    let player_dir = [0.0_f32, 0.0, -1.0];
    let starts = [
        [0.0_f32, 0.0, -90.0],
        [-110.0_f32, 18.0, -145.0],
        [125.0_f32, -15.0, -195.0],
    ];
    let inits = [0, 1, 2].map(|i| {
        let vel = v_scale(v_norm(v_sub(player_pos, starts[i])), 110.0);
        (seed_base + i as u32, starts[i], vel)
    });
    sim_lock_scenario(&inits, 1, diff, player_pos, player_dir, ticks)
}

#[test]
fn strict_missile_lock_windows_and_engagement_across_difficulties() {
    let ticks = 900_u32; // 30 s at 30 Hz
    for diff in [
        BotDifficulty::Easy,
        BotDifficulty::Normal,
        BotDifficulty::Hard,
    ] {
        let max_dry = match diff {
            BotDifficulty::Easy => 18.0,
            BotDifficulty::Normal => 14.0,
            BotDifficulty::Hard => 18.0,
        };
        let max_far_dry = match diff {
            BotDifficulty::Easy => 18.0,
            BotDifficulty::Normal => 14.0,
            BotDifficulty::Hard => 24.5,
        };
        let min_three_bot_shots = match diff {
            BotDifficulty::Easy => 2,
            BotDifficulty::Normal => 40,
            BotDifficulty::Hard => 70,
        };

        for seed in 0..3_u32 {
            let head_on = sim_lock_duel(
                seed,
                diff,
                [0.0, 0.0, -180.0],
                [0.0, 0.0, 95.0],
                [0.0, 0.0, 180.0],
                [0.0, 0.0, -1.0],
                ticks,
            );
            let tail = sim_lock_duel(
                seed,
                diff,
                [0.0, 0.0, 0.0],
                [0.0, 0.0, -110.0],
                [0.0, 0.0, 100.0],
                [0.0, 0.0, -1.0],
                ticks,
            );
            let far = sim_lock_duel(
                seed,
                diff,
                [1200.0, 0.0, -900.0],
                [0.0, 0.0, 100.0],
                [1200.0, 0.0, -600.0],
                [0.0, 0.0, -1.0],
                ticks,
            );
            let three = sim_lock_three_bot(seed * 3, diff, ticks);

            for (label, stats, dry_cap) in [
                ("head_on", &head_on, max_dry),
                ("tail", &tail, max_dry),
                ("far", &far, max_far_dry),
                ("3bot", &three, max_dry),
            ] {
                assert!(
                    stats.chances >= 2 && stats.longest_streak_s >= 2.0,
                    "{diff:?} seed {seed} {label}: expected >=2 uninterrupted 2.0s lock chances, got {stats:?}"
                );
                assert!(
                    stats.longest_dry_gap_s <= dry_cap,
                    "{diff:?} seed {seed} {label}: dry gap {:.2}s exceeded {dry_cap:.1}s ({stats:?})",
                    stats.longest_dry_gap_s
                );
                assert!(
                    stats.max_dist_m <= 420.0,
                    "{diff:?} seed {seed} {label}: bot drifted to {:.0}m ({stats:?})",
                    stats.max_dist_m
                );
                assert!(
                    stats.offensive_s >= 12.0,
                    "{diff:?} seed {seed} {label}: offensive pressure {:.1}s too passive ({stats:?})",
                    stats.offensive_s
                );
            }
            assert!(
                head_on.shots_fired >= 1 && far.shots_fired >= 1,
                "{diff:?} seed {seed}: expected head-on/far gun pressure (head_on={}, far={})",
                head_on.shots_fired,
                far.shots_fired
            );
            assert!(
                three.shots_fired >= min_three_bot_shots,
                "{diff:?} seed {seed}: 3bot shots={} < {min_three_bot_shots}",
                three.shots_fired
            );
        }
    }
}

fn measure_2610m_three_bot_recovery(diff: BotDifficulty, player_turns_back: bool) -> (f32, f32) {
    let dt = 1.0 / 30.0;
    let max_ticks = 1200_u32; // 40 s at 30 Hz
    let mut player_pos = [0.0_f32, 0.0, 2610.0];
    let mut player_dir = [0.0_f32, 0.0, 1.0]; // facing away initially
    let mut player_ang_vel = [0.0_f32; 3];
    let mut bot_pos = [
        [0.0_f32, 0.0, 0.0],
        [-20.0_f32, 15.0, 25.0],
        [22.0_f32, -12.0, -18.0],
    ];
    let mut bot_vel = [[0.0_f32; 3]; 3];
    let mut bots = [SpaceBotAi::new(0), SpaceBotAi::new(1), SpaceBotAi::new(2)];
    let mut reached_at = [None::<f32>; 3];

    for tick in 1..=max_ticks {
        if player_turns_back {
            step_player_chaser(
                &mut player_pos,
                &mut player_dir,
                &mut player_ang_vel,
                bot_pos[0],
                dt,
            );
        }

        let ents = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos[0], 100.0, 100.0),
            mk_ship(3, bot_pos[1], 100.0, 100.0),
            mk_ship(4, bot_pos[2], 100.0, 100.0),
        ];
        for i in 0..3 {
            let (inp, vert) =
                bots[i].step(dt, (i + 2) as u32, Some(1), diff, tick, 30, tick, &ents);
            step_bot_kinematics(&mut bot_pos[i], &mut bot_vel[i], inp, vert, dt);
            let dist = v_len(v_sub(bot_pos[i], player_pos));
            if reached_at[i].is_none() && dist <= LOCK_MAX_DIST {
                reached_at[i] = Some(tick as f32 * dt);
            }
        }
        if reached_at.iter().all(Option::is_some) {
            break;
        }
    }

    let first = reached_at
        .iter()
        .flatten()
        .copied()
        .fold(f32::INFINITY, f32::min);
    let last = reached_at
        .iter()
        .map(|t| t.unwrap_or(f32::INFINITY))
        .fold(0.0_f32, f32::max);
    (first, last)
}

#[test]
fn far_separation_2610m_recovery_and_high_altitude_pull() {
    for diff in [
        BotDifficulty::Easy,
        BotDifficulty::Normal,
        BotDifficulty::Hard,
    ] {
        let (stat_first, stat_all) = measure_2610m_three_bot_recovery(diff, false);
        let (turn_first, turn_all) = measure_2610m_three_bot_recovery(diff, true);
        eprintln!(
            "2610m 3bot {diff:?}: stationary first={stat_first:.2}s all={stat_all:.2}s | turn_back first={turn_first:.2}s all={turn_all:.2}s"
        );
        assert!(
            stat_all <= 30.0,
            "{diff:?} stationary 2610m: expected all 3 bots within 400m in <=30s, got first={stat_first:.2}s all={stat_all:.2}s"
        );
        assert!(
            turn_all <= 15.0,
            "{diff:?} turn_back 2610m: expected all 3 bots within 400m in <=15s, got first={turn_first:.2}s all={turn_all:.2}s"
        );
    }

    // Verify outer arena pull does not impose the low-altitude patrol ceiling at y=400m
    // and that target-relative vertical behavior is translation-invariant inside 2500m.
    let outer = crate::bot_steering::compute_outer_arena_pull([0.0, 400.0, 0.0], 2500.0);
    assert_eq!(outer, [0.0, 0.0, 0.0]);

    let run_at_altitude = |alt_y: f32| -> f32 {
        let dt = 1.0 / 30.0;
        let mut ai = SpaceBotAi::new(1);
        let mut bot_pos = [1200.0_f32, alt_y, -900.0];
        let mut bot_vel = [0.0_f32, 0.0, 100.0];
        ai.set_heading([0.0, 0.0, 1.0]);
        let player_pos = [1200.0_f32, alt_y, -660.0];
        let mut sum_rel_y = 0.0_f32;
        for tick in 1..=300_u32 {
            let ents = [
                mk_ship(1, player_pos, 100.0, 100.0),
                mk_ship(2, bot_pos, 100.0, 100.0),
            ];
            let (inp, vert) = ai.step(dt, 2, Some(1), BotDifficulty::Normal, tick, 30, tick, &ents);
            step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);
            sum_rel_y += bot_pos[1] - alt_y;
        }
        sum_rel_y / 300.0
    };
    let mean_rel_y_0 = run_at_altitude(0.0);
    let mean_rel_y_400 = run_at_altitude(400.0);
    assert!(
        (mean_rel_y_400 - mean_rel_y_0).abs() < 1.0,
        "expected no world-Y altitude drag at y=400m (mean_rel_y_0={mean_rel_y_0:.2}, mean_rel_y_400={mean_rel_y_400:.2})"
    );
}

#[test]
fn bot_obstacles_follow_own_welcome_map_without_reallocating() {
    use rules_space::carriers::{CARRIERS_MAP_HASH, carriers_obstacles};
    let legacy = rules_space::default_arena_obstacles();
    let mut ai = SpaceBotAi::new(1);
    assert_eq!(ai.obstacles(), legacy.as_slice());

    for (name, hash) in [("carriers", 0), ("empty", CARRIERS_MAP_HASH), ("", 0)] {
        ai.sync_map(name, hash);
        assert_eq!(ai.obstacles(), legacy.as_slice(), "{name}/{hash}");
    }

    ai.sync_map("carriers", CARRIERS_MAP_HASH);
    assert_eq!(ai.obstacles(), carriers_obstacles().as_slice());
    let ptr = ai.obstacles().as_ptr();
    ai.sync_map("carriers", CARRIERS_MAP_HASH);
    assert_eq!(ai.obstacles().as_ptr(), ptr);

    ai.sync_map("empty", 0);
    assert_eq!(ai.obstacles(), legacy.as_slice());
}

#[test]
fn carriers_bots_converge_on_enemies_without_entering_hulls() {
    use rules_space::carriers::{CARRIERS_MAP, CARRIERS_MAP_HASH, carriers_obstacles};
    use rules_space::{SpaceConfig, SpaceInput, SpaceRules};
    use sim::{JoinData, MapData, PlayerId, Sim};
    use std::collections::BTreeMap;

    let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 3, 30);
    let human = PlayerId(1);
    sim.join(
        human,
        &JoinData {
            name: "Pilot".to_owned(),
        },
    );
    let bot_ids: Vec<PlayerId> = (1..=3u32).map(|s| PlayerId(10 + s)).collect();
    let mut bots: Vec<SpaceBotAi> = Vec::new();
    for (i, id) in bot_ids.iter().enumerate() {
        let slot = i as u32 + 1;
        sim.join(
            *id,
            &JoinData {
                name: format!("BOT-{slot:02}-{slot}"),
            },
        );
        let mut ai = SpaceBotAi::new(slot);
        ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
        bots.push(ai);
    }
    assert_eq!(bots[0].obstacles(), carriers_obstacles().as_slice());

    let entities = |sim: &Sim<SpaceRules>| -> Vec<DecodedEntity> {
        std::iter::once(&human)
            .chain(bot_ids.iter())
            .map(|id| {
                let ship = sim.state.ship_of(*id).expect("ship");
                let p = sim.world.get(ship.entity).expect("entity").position;
                DecodedEntity {
                    team: ship.team,
                    ..mk_ship(id.0, p.to_array(), ship.hull, ship.shield)
                }
            })
            .collect()
    };
    let dt = 1.0 / 30.0;
    let mut closest = [f32::INFINITY; 3];
    let mut deepest_hull_overlap = 0.0_f32;
    for tick in 1..=(30 * 120u32) {
        let snap = entities(&sim);
        let mut inputs = BTreeMap::new();
        for ((id, ai), best) in bot_ids.iter().zip(&mut bots).zip(&mut closest) {
            let (inp, vert) = ai.step(
                dt,
                id.0,
                Some(human.0),
                BotDifficulty::Normal,
                tick,
                30,
                tick,
                &snap,
            );
            inputs.insert(
                *id,
                SpaceInput {
                    thrust_x: inp.move_x,
                    thrust_y: vert,
                    thrust_z: inp.move_y,
                    ..SpaceInput::default()
                },
            );
            // Teams decide hostility, so each bot converges on the nearest enemy ship.
            let me = snap.iter().find(|e| e.owner == id.0).unwrap();
            for foe in snap.iter().filter(|e| e.team != me.team) {
                *best = best.min(v_len(v_sub([me.x, me.y, me.z], [foe.x, foe.y, foe.z])));
            }
            // Flight collides with exact hull boxes; the coarse spheres only steer the AI.
            deepest_hull_overlap = deepest_hull_overlap.max(
                rules_space::carriers::hull_penetration([me.x, me.y, me.z], 4.0),
            );
        }
        sim.tick(inputs);
    }
    assert!(
        closest.iter().all(|&d| d < 400.0),
        "bots must converge on enemy ships, closest approaches {closest:?}"
    );
    assert!(
        deepest_hull_overlap < 1.0,
        "bots must not penetrate hull boxes, overlap {deepest_hull_overlap}"
    );
}

#[test]
fn carriers_first_bot_launches_clear_of_its_hull_and_same_slot_bots_do_not_overlap() {
    use rules_space::carriers::{CARRIERS_MAP, CARRIERS_MAP_HASH};
    use rules_space::{SpaceConfig, SpaceEvent, SpaceInput, SpaceRules};
    use sim::{JoinData, MapData, PlayerId, Sim};
    use std::collections::BTreeMap;

    let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 3, 30);
    sim.join(
        PlayerId(1),
        &JoinData {
            name: "Pilot".to_owned(),
        },
    );
    // Two SDK clients each start their first bot as BOT-01-1.
    let ids = [PlayerId(2), PlayerId(3)];
    let mut bots = Vec::new();
    for id in ids {
        sim.join(
            id,
            &JoinData {
                name: "BOT-01-1".to_owned(),
            },
        );
        let mut ai = SpaceBotAi::new(1);
        ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
        bots.push(ai);
    }
    let pos = |sim: &Sim<SpaceRules>, id: PlayerId| {
        let ship = sim.state.ship_of(id).expect("ship");
        sim.world
            .get(ship.entity)
            .expect("entity")
            .position
            .to_array()
    };
    assert!(v_len(v_sub(pos(&sim, ids[0]), pos(&sim, ids[1]))) >= 25.0);

    let dt = 1.0 / 30.0;
    for tick in 1..=(30 * 10u32) {
        let snap: Vec<DecodedEntity> = std::iter::once(PlayerId(1))
            .chain(ids)
            .map(|id| {
                let ship = sim.state.ship_of(id).expect("ship");
                DecodedEntity {
                    team: ship.team,
                    ..mk_ship(id.0, pos(&sim, id), ship.hull, ship.shield)
                }
            })
            .collect();
        let mut inputs = BTreeMap::new();
        for (id, ai) in ids.iter().zip(&mut bots) {
            let (inp, vert) = ai.step(
                dt,
                id.0,
                Some(1),
                BotDifficulty::Normal,
                tick,
                30,
                tick,
                &snap,
            );
            inputs.insert(
                *id,
                SpaceInput {
                    thrust_x: inp.move_x,
                    thrust_y: vert,
                    thrust_z: inp.move_y,
                    ..SpaceInput::default()
                },
            );
        }
        let events = sim.tick(inputs);
        assert!(
            !events
                .iter()
                .any(|e| matches!(e, SpaceEvent::Collision { .. })),
            "bot scraped a hull during launch at tick {tick}"
        );
    }
}

fn mk_unit(owner: u32, pos: [f32; 3], team: u8, character: u8) -> DecodedEntity {
    DecodedEntity {
        team,
        character,
        ..mk_ship(owner, pos, 100.0, 100.0)
    }
}

fn carriers_bot(index: u32) -> SpaceBotAi {
    use rules_space::carriers::{CARRIERS_MAP, CARRIERS_MAP_HASH};
    let mut ai = SpaceBotAi::new(index);
    ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
    ai
}

fn step_carriers_bot(ai: &mut SpaceBotAi, tick: u32, entities: &[DecodedEntity]) -> BasicInput {
    ai.step(
        1.0 / 30.0,
        1,
        None,
        BotDifficulty::Normal,
        tick,
        30,
        tick,
        entities,
    )
    .0
}

#[test]
fn carriers_aurora_bots_launch_out_of_the_hangar_unharmed() {
    use rules_space::carriers::{CARRIERS_MAP, CARRIERS_MAP_HASH, carrier_spawn};
    use rules_space::{SpaceConfig, SpaceEvent, SpaceInput, SpaceRules, TEAM_AURORA};
    use sim::{JoinData, MapData, PlayerId, Sim};
    use std::collections::BTreeMap;

    let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 3, 30);
    // Team balancing alternates Aurora/Bastion; interleave ids so Aurora gets both even (bay 0)
    // and odd (bay 1) slots.
    let ids: Vec<PlayerId> = [0, 10, 1, 11, 2, 12, 3, 13]
        .into_iter()
        .map(PlayerId)
        .collect();
    for id in &ids {
        sim.join(
            *id,
            &JoinData {
                name: format!("BOT-{:02}-{}", id.0 + 1, id.0 + 1),
            },
        );
    }
    let aurora: Vec<PlayerId> = ids
        .iter()
        .copied()
        .filter(|id| sim.state.ship_of(*id).expect("ship").team == TEAM_AURORA)
        .collect();
    assert_eq!(aurora.len(), 4);
    assert!(
        aurora.iter().any(|id| id.0 % 2 == 0),
        "expected even bay slot"
    );
    assert!(
        aurora.iter().any(|id| id.0 % 2 == 1),
        "expected odd bay slot"
    );
    let mut bots: Vec<SpaceBotAi> = aurora
        .iter()
        .map(|id| {
            let mut ai = SpaceBotAi::new(id.0 + 1);
            ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
            ai
        })
        .collect();

    let snapshot = |sim: &Sim<SpaceRules>| -> Vec<DecodedEntity> {
        ids.iter()
            .map(|id| {
                let ship = sim.state.ship_of(*id).expect("ship");
                let p = sim.world.get(ship.entity).expect("entity").position;
                DecodedEntity {
                    team: ship.team,
                    character: ship.kind,
                    ..mk_ship(id.0, p.to_array(), ship.hull, ship.shield)
                }
            })
            .collect()
    };
    let dt = 1.0 / 30.0;
    for tick in 1..=240u32 {
        let snap = snapshot(&sim);
        let mut inputs = BTreeMap::new();
        for (id, ai) in aurora.iter().zip(&mut bots) {
            let (inp, vert) = ai.step(dt, id.0, None, BotDifficulty::Normal, tick, 30, tick, &snap);
            inputs.insert(
                *id,
                SpaceInput {
                    thrust_x: inp.move_x,
                    thrust_y: vert,
                    thrust_z: inp.move_y,
                    aim_oct_x: inp.aim_oct_x,
                    aim_oct_y: inp.aim_oct_y,
                    ..SpaceInput::default()
                },
            );
        }
        let events = sim.tick(inputs);
        assert!(
            !events
                .iter()
                .any(|e| matches!(e, SpaceEvent::Collision { .. })),
            "hull collision during launch at tick {tick}"
        );
    }
    let clear_x = rules_space::carriers::aurora_hangar_clear_x();
    for (id, e) in aurora
        .iter()
        .map(|id| (id, snapshot(&sim).into_iter().find(|e| e.owner == id.0)))
    {
        let e = e.expect("entity");
        let spawn_x = carrier_spawn(TEAM_AURORA, id.0 as usize)[0];
        assert!(
            e.x <= clear_x,
            "bot {} stuck in hangar at x={} (spawn x={spawn_x}, clear x={clear_x})",
            id.0,
            e.x
        );
        assert_eq!(e.hp, 100.0);
    }
}

#[test]
fn carriers_aurora_bots_relaunch_after_alive_respawn_teleport() {
    use rules_space::carriers::{CARRIERS_MAP, CARRIERS_MAP_HASH, carrier_spawn};
    use rules_space::{SpaceConfig, SpaceEvent, SpaceInput, SpaceRules, TEAM_AURORA};
    use sim::{JoinData, MapData, PlayerId, Sim};
    use std::collections::BTreeMap;

    let mut sim = Sim::<SpaceRules>::new(&MapData::default(), SpaceConfig::carriers(), 3, 30);
    let ids: Vec<PlayerId> = [0, 10, 1, 11, 2, 12, 3, 13]
        .into_iter()
        .map(PlayerId)
        .collect();
    for id in &ids {
        sim.join(
            *id,
            &JoinData {
                name: format!("BOT-{:02}-{}", id.0 + 1, id.0 + 1),
            },
        );
    }
    let aurora: Vec<PlayerId> = ids
        .iter()
        .copied()
        .filter(|id| sim.state.ship_of(*id).expect("ship").team == TEAM_AURORA)
        .collect();
    let mut bots: Vec<SpaceBotAi> = aurora
        .iter()
        .map(|id| {
            let mut ai = SpaceBotAi::new(id.0 + 1);
            ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
            ai
        })
        .collect();

    let snapshot = |sim: &Sim<SpaceRules>| -> Vec<DecodedEntity> {
        ids.iter()
            .map(|id| {
                let ship = sim.state.ship_of(*id).expect("ship");
                let p = sim.world.get(ship.entity).expect("entity").position;
                DecodedEntity {
                    team: ship.team,
                    character: ship.kind,
                    ..mk_ship(id.0, p.to_array(), ship.hull, ship.shield)
                }
            })
            .collect()
    };
    let dt = 1.0 / 30.0;

    // First launch out of the hangar so every bot finishes launch_phase and enters open space.
    for tick in 1..=240u32 {
        let snap = snapshot(&sim);
        let mut inputs = BTreeMap::new();
        for (id, ai) in aurora.iter().zip(&mut bots) {
            let (inp, vert) = ai.step(dt, id.0, None, BotDifficulty::Normal, tick, 30, tick, &snap);
            inputs.insert(
                *id,
                SpaceInput {
                    thrust_x: inp.move_x,
                    thrust_y: vert,
                    thrust_z: inp.move_y,
                    aim_oct_x: inp.aim_oct_x,
                    aim_oct_y: inp.aim_oct_y,
                    ..SpaceInput::default()
                },
            );
        }
        sim.tick(inputs);
    }

    // Mirror assault::reset_round: teleport alive bots straight back to their Aurora hangar
    // spawn with zero velocity and no dead frame.
    for &id in &aurora {
        let entity = sim.state.ship_of(id).expect("ship").entity;
        let e = sim.world.get_mut(entity).expect("entity");
        e.position = carrier_spawn(TEAM_AURORA, id.0 as usize).into();
        e.velocity = Default::default();
    }

    let mut collisions = 0usize;
    for tick in 241..=480u32 {
        let snap = snapshot(&sim);
        let mut inputs = BTreeMap::new();
        for (id, ai) in aurora.iter().zip(&mut bots) {
            let (inp, vert) = ai.step(dt, id.0, None, BotDifficulty::Normal, tick, 30, tick, &snap);
            inputs.insert(
                *id,
                SpaceInput {
                    thrust_x: inp.move_x,
                    thrust_y: vert,
                    thrust_z: inp.move_y,
                    aim_oct_x: inp.aim_oct_x,
                    aim_oct_y: inp.aim_oct_y,
                    ..SpaceInput::default()
                },
            );
        }
        let events = sim.tick(inputs);
        collisions += events
            .iter()
            .filter(|e| matches!(e, SpaceEvent::Collision { .. }))
            .count();
    }

    assert_eq!(
        collisions, 0,
        "bots should re-enter hangar launch cleanly after an alive round-reset respawn"
    );
    let clear_x = rules_space::carriers::aurora_hangar_clear_x();
    for id in &aurora {
        let e = snapshot(&sim)
            .into_iter()
            .find(|e| e.owner == id.0)
            .expect("entity");
        assert!(
            e.x <= clear_x,
            "bot {} stuck in Aurora hangar after round-reset respawn at x={} (clear_x={clear_x})",
            id.0,
            e.x
        );
    }
}

#[test]
fn carriers_bomber_prefers_subsystems_then_core_and_fires_torpedo_in_window() {
    let mut bomber = mk_unit(1, [0.0, 0.0, 0.0], 1, 1);
    let fighter = mk_unit(2, [100.0, 0.0, 0.0], 2, 0);
    let mut shield_gen = mk_unit(3, [0.0, 0.0, -500.0], 2, 2);
    let core = mk_unit(4, [0.0, 0.0, -450.0], 2, 4);

    let mut ai = carriers_bot(1);
    ai.set_heading([0.0, 0.0, -1.0]);
    let inp = step_carriers_bot(&mut ai, 1, &[bomber, fighter, shield_gen, core]);
    assert_eq!(
        ai.tracked_target(),
        Some(3),
        "shield gen outranks fighter and core"
    );
    assert_ne!(
        inp.buttons & BTN_FIRE_MISSILE,
        0,
        "torpedo inside the 420-680 m window"
    );

    shield_gen.alive = false;
    let mut ai = carriers_bot(1);
    step_carriers_bot(&mut ai, 1, &[bomber, fighter, shield_gen, core]);
    assert_eq!(
        ai.tracked_target(),
        Some(4),
        "core once stage-1 subsystems are down"
    );

    bomber.character = 0;
    let mut ai = carriers_bot(1);
    step_carriers_bot(&mut ai, 1, &[bomber, fighter, shield_gen, core]);
    assert_eq!(
        ai.tracked_target(),
        Some(2),
        "interceptor ignores subsystems while a fighter lives"
    );
}

#[test]
fn carriers_locked_core_is_never_targeted_or_shot_while_any_stage1_lives() {
    use rules_space::{
        KIND_BOMBER, KIND_CARRIER_CORE, KIND_CARRIER_ENGINE, KIND_CARRIER_TURRET, KIND_FIGHTER,
        KIND_SHIELD_GEN, TEAM_AURORA, TEAM_BASTION,
    };

    let core_pos = rules_space::carriers::bastion_to_server([0.0, 0.0, 0.0]).to_array();
    let far_bow = rules_space::carriers::bastion_to_server([3000.0, 0.0, 0.0]).to_array();
    let bow_hit = rules_space::carriers::sweep_hull(
        rules_space::carriers::Hull::Bastion,
        far_bow.into(),
        core_pos.into(),
        0.0,
    )
    .expect("ray from bow hits Bastion hull");
    let surface_pt = v_lerp(far_bow, core_pos, bow_hit.t);
    let bow_dir = v_norm(v_sub(far_bow, core_pos));
    // 520 m from Bastion's bow surface: inside torpedo window if unlocked, but locked here.
    let bot_pos = v_add(surface_pt, v_scale(bow_dir, 520.0));

    let bomber = mk_unit(1, bot_pos, TEAM_AURORA, KIND_BOMBER);
    let fighter = mk_unit(1, bot_pos, TEAM_AURORA, KIND_FIGHTER);
    let core = mk_unit(10, core_pos, TEAM_BASTION, KIND_CARRIER_CORE);

    // Build all 8 stage-1 subsystems (2 shield gens, 2 turrets, 4 stern engines).
    let mut stage1 = vec![
        mk_unit(
            2,
            [core_pos[0], core_pos[1] + 200.0, core_pos[2]],
            TEAM_BASTION,
            KIND_SHIELD_GEN,
        ),
        mk_unit(
            3,
            [core_pos[0], core_pos[1] + 220.0, core_pos[2]],
            TEAM_BASTION,
            KIND_SHIELD_GEN,
        ),
        mk_unit(
            4,
            [core_pos[0], core_pos[1] + 240.0, core_pos[2]],
            TEAM_BASTION,
            KIND_CARRIER_TURRET,
        ),
        mk_unit(
            5,
            [core_pos[0], core_pos[1] + 260.0, core_pos[2]],
            TEAM_BASTION,
            KIND_CARRIER_TURRET,
        ),
        mk_unit(
            6,
            [core_pos[0] + 1500.0, core_pos[1], core_pos[2]],
            TEAM_BASTION,
            KIND_CARRIER_ENGINE,
        ),
        mk_unit(
            7,
            [core_pos[0] + 1520.0, core_pos[1], core_pos[2]],
            TEAM_BASTION,
            KIND_CARRIER_ENGINE,
        ),
        mk_unit(
            8,
            [core_pos[0] + 1540.0, core_pos[1], core_pos[2]],
            TEAM_BASTION,
            KIND_CARRIER_ENGINE,
        ),
        mk_unit(
            9,
            [core_pos[0] + 1560.0, core_pos[1], core_pos[2]],
            TEAM_BASTION,
            KIND_CARRIER_ENGINE,
        ),
    ];

    // Kill the first 7 subsystems, leaving only a single stern engine alive (farther than core).
    for sub in stage1.iter_mut().take(7) {
        sub.alive = false;
    }

    let mut snap = vec![bomber, core];
    snap.extend_from_slice(&stage1);
    let aim_core = v_norm(v_sub(core_pos, bot_pos));
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    for tick in 1..=3u32 {
        ai.set_heading(aim_core);
        let inp = step_carriers_bot(&mut ai, tick, &snap);
        assert_eq!(
            ai.tracked_target(),
            Some(9),
            "bomber must target remaining stern engine before locked core"
        );
        assert_eq!(
            inp.buttons & (BTN_FIRE | BTN_FIRE_MISSILE),
            0,
            "bomber must not shoot while core is locked and stern engine is out of LOS/range"
        );
    }

    // Fighter with no ships/turrets alive must also pick the remaining stern engine, never locked core.
    let mut fighter_snap = vec![fighter, core];
    fighter_snap.extend_from_slice(&stage1);
    let mut f_ai = carriers_bot(2);
    f_ai.clear_launch_phase();
    for tick in 1..=3u32 {
        f_ai.set_heading(aim_core);
        let f_inp = step_carriers_bot(&mut f_ai, tick, &fighter_snap);
        assert_eq!(
            f_ai.tracked_target(),
            Some(9),
            "fighter must target remaining stern engine, never locked core"
        );
        assert_eq!(f_inp.buttons & (BTN_FIRE | BTN_FIRE_MISSILE), 0);
    }

    // Once all 8 stage-1 subsystems are destroyed, both bomber and fighter target the unlocked core.
    stage1[7].alive = false;
    let mut unlocked_snap = vec![bomber, core];
    unlocked_snap.extend_from_slice(&stage1);
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    step_carriers_bot(&mut ai, 1, &unlocked_snap);
    assert_eq!(ai.tracked_target(), Some(10));

    let mut unlocked_fighter_snap = vec![fighter, core];
    unlocked_fighter_snap.extend_from_slice(&stage1);
    let mut f_ai = carriers_bot(2);
    f_ai.clear_launch_phase();
    step_carriers_bot(&mut f_ai, 1, &unlocked_fighter_snap);
    assert_eq!(f_ai.tracked_target(), Some(10));
}

#[test]
fn carriers_unlocked_core_uses_hull_surface_range_and_los() {
    use rules_space::carriers::{Hull, bastion_to_server, sweep_hull};
    use rules_space::{KIND_BOMBER, KIND_CARRIER_CORE, KIND_FIGHTER, TEAM_AURORA, TEAM_BASTION};

    let core_pos = bastion_to_server([0.0, 0.0, 0.0]).to_array();
    let far_bow = bastion_to_server([3000.0, 0.0, 0.0]).to_array();
    let bow_hit = sweep_hull(Hull::Bastion, far_bow.into(), core_pos.into(), 0.0)
        .expect("ray from bow hits Bastion hull");
    let surface_pt = v_lerp(far_bow, core_pos, bow_hit.t);
    let bow_dir = v_norm(v_sub(far_bow, core_pos));
    let core = mk_unit(10, core_pos, TEAM_BASTION, KIND_CARRIER_CORE);

    // Bomber at 520 m from Bastion's bow surface (center distance > 1500 m, outside TORPEDO_WINDOW).
    let torpedo_pos = v_add(surface_pt, v_scale(bow_dir, 520.0));
    assert!(
        v_len(v_sub(core_pos, torpedo_pos)) > 1000.0,
        "center distance must exceed TORPEDO_WINDOW to prove surface range is used"
    );
    let bomber = mk_unit(1, torpedo_pos, TEAM_AURORA, KIND_BOMBER);
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    assert!(ai.has_subsystem_los(torpedo_pos, core));
    let aim_torpedo = v_norm(v_sub(core_pos, torpedo_pos));
    let mut fired_torpedo = false;
    for tick in 1..=3u32 {
        ai.set_heading(aim_torpedo);
        let inp = step_carriers_bot(&mut ai, tick, &[bomber, core]);
        assert_eq!(ai.tracked_target(), Some(10));
        if inp.buttons & BTN_FIRE_MISSILE != 0 {
            fired_torpedo = true;
            break;
        }
    }
    assert!(
        fired_torpedo,
        "bomber should fire torpedo at unlocked hull using surface distance"
    );

    // Fighter at 300 m from Bastion's bow surface (center distance > 1300 m, outside 420 m laser range).
    let laser_pos = v_add(surface_pt, v_scale(bow_dir, 300.0));
    let fighter = mk_unit(1, laser_pos, TEAM_AURORA, KIND_FIGHTER);
    let mut f_ai = carriers_bot(1);
    f_ai.clear_launch_phase();
    f_ai.set_heading(v_norm(v_sub(core_pos, laser_pos)));
    let mut fired_laser = false;
    for tick in 1..=10u32 {
        f_ai.set_heading(v_norm(v_sub(core_pos, laser_pos)));
        let f_inp = step_carriers_bot(&mut f_ai, tick, &[fighter, core]);
        if f_inp.buttons & BTN_FIRE != 0 {
            fired_laser = true;
            break;
        }
    }
    assert!(
        fired_laser,
        "fighter should fire laser at unlocked hull using surface distance"
    );

    // Other carrier hull (Aurora) between shooter and Bastion's hull blocks surface LOS.
    let aurora_pos = rules_space::carriers::aurora_to_server([0.0, 0.0, 0.0]).to_array();
    let behind_aurora = v_add(
        aurora_pos,
        v_scale(v_norm(v_sub(aurora_pos, core_pos)), 1800.0),
    );
    assert!(
        !ai.has_subsystem_los(behind_aurora, core),
        "other carrier hull must block LOS to unlocked core surface"
    );
}

#[test]
fn carriers_stern_engine_los_and_accessible_approach_run() {
    use rules_space::carriers::{
        CARRIERS_MAP, CARRIERS_MAP_HASH, bastion_to_server, hull_penetration,
    };
    use rules_space::{KIND_BOMBER, KIND_CARRIER_ENGINE, TEAM_AURORA, TEAM_BASTION};

    let engine_pos = bastion_to_server([-1460.0, 70.0, 62.0]).to_array();
    let aft_ref = bastion_to_server([-1461.0, 70.0, 62.0]).to_array();
    let outward = v_norm(v_sub(aft_ref, engine_pos));
    let engine_yaw = outward[2].atan2(outward[0]);
    let engine = DecodedEntity {
        yaw: engine_yaw,
        hp: 500.0,
        shield: 0.0,
        ..mk_unit(2, engine_pos, TEAM_BASTION, KIND_CARRIER_ENGINE)
    };

    let mut ai = SpaceBotAi::new(3);
    ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
    ai.clear_launch_phase();

    // Clear LOS from behind the stern along outward [cos(yaw), 0, sin(yaw)].
    let aft_pos = v_add(engine_pos, v_scale(outward, 500.0));
    assert!(
        ai.has_subsystem_los(aft_pos, engine),
        "stern engine should have clear LOS from aft along outward yaw"
    );

    // Occluded from Bastion's forward starboard flank through the hull.
    let mut bot_pos = bastion_to_server([-600.0, 420.0, 62.0]).to_array();
    assert_eq!(hull_penetration(bot_pos, 4.0), 0.0);
    assert!(
        !ai.has_subsystem_los(bot_pos, engine),
        "stern engine LOS should be blocked from forward flank"
    );

    let mut bot_vel = v_scale(outward, 80.0);
    ai.set_heading(v_norm(bot_vel));
    let dt = 1.0 / 30.0;
    let mut max_overlap = 0.0_f32;
    let mut fired_torpedo = false;
    for tick in 1..=780u32 {
        let me = mk_unit(1, bot_pos, TEAM_AURORA, KIND_BOMBER);
        let (inp, vert) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &[me, engine],
        );
        if inp.buttons & BTN_FIRE_MISSILE != 0 {
            fired_torpedo = true;
            break;
        }
        step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);
        max_overlap = max_overlap.max(hull_penetration(bot_pos, 4.0));
    }
    assert!(
        fired_torpedo,
        "bomber should navigate to an accessible stern run and fire a torpedo at the engine"
    );
    assert!(
        max_overlap < 1.0,
        "bomber penetrated Bastion hull during stern engine run: overlap {max_overlap:.2} m"
    );
}

#[test]
fn carriers_interceptor_prioritizes_enemy_torpedo() {
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, 0);
    let fighter = mk_unit(2, [0.0, 0.0, -80.0], 2, 0);
    let torpedo = mk_unit(3, [300.0, 0.0, 0.0], 2, 5);
    let mut ai = carriers_bot(1);
    let inp = step_carriers_bot(&mut ai, 1, &[me, fighter, torpedo]);
    assert_eq!(ai.tracked_target(), Some(3));
    assert_ne!(inp.buttons & BTN_BOOST, 0);
}

#[test]
fn carriers_turn_fight_stalemate_triggers_boost_extend() {
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, 0);
    let enemy = mk_unit(2, [150.0, 0.0, 0.0], 2, 0);
    let mut ai = carriers_bot(1);
    let mut first_boost = None;
    for tick in 1..=260u32 {
        ai.set_heading([-1.0, 0.0, 0.0]);
        let inp = step_carriers_bot(&mut ai, tick, &[me, enemy]);
        if inp.buttons & BTN_BOOST != 0 {
            first_boost = Some(tick);
            break;
        }
    }
    let tick = first_boost.expect("boost extend");
    assert!(tick > 210, "extend before 7.0 s of stalemate (tick {tick})");
    assert!(tick <= 230, "extend too late (tick {tick})");
}

#[test]
fn carriers_bots_avoid_bastion_bridge_and_flanks_without_penetrating() {
    use rules_space::carriers::{
        CARRIERS_MAP, CARRIERS_MAP_HASH, aurora_rearm_point, carrier_rearm_point, hull_penetration,
        probe_hull_clearance,
    };
    use rules_space::{TEAM_AURORA, TEAM_BASTION};

    // Both teams' bomber rearm points (both Aurora bays + Bastion) must sit physically clear of
    // the carrier hull (ship radius 4 m).
    for (label, home) in [
        ("aurora bay 0", aurora_rearm_point(0)),
        ("aurora bay 1", aurora_rearm_point(1)),
        ("bastion", carrier_rearm_point(TEAM_BASTION)),
    ] {
        assert_eq!(
            hull_penetration(home, 4.0),
            0.0,
            "{label} rearm point must be physically clear of carrier hull"
        );
    }

    // Place a fighter outside Bastion's flank heading straight toward the hull toward an enemy on
    // the far side; predictive hull avoidance must steer around.
    let mut ai = SpaceBotAi::new(2);
    ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
    let bastion_center = rules_space::carriers::bastion_to_server([0.0, 0.0, 0.0]);
    let mut bot_pos = [
        bastion_center.x + 660.0,
        bastion_center.y + 40.0,
        bastion_center.z,
    ];
    assert_eq!(
        hull_penetration(bot_pos, 4.0),
        0.0,
        "test bot must start outside Bastion hull"
    );
    let mut bot_vel = [-120.0_f32, 0.0, 0.0];
    ai.set_heading(v_norm(bot_vel));
    let target_pos = [
        bastion_center.x - 380.0,
        bastion_center.y + 20.0,
        bastion_center.z,
    ];
    let dt = 1.0 / 30.0;
    let mut max_overlap = 0.0_f32;
    let mut saw_probe = false;
    for tick in 1..=240u32 {
        if probe_hull_clearance(
            bot_pos,
            v_add(bot_pos, v_scale(v_norm(bot_vel), 150.0)),
            26.0,
        )
        .is_some()
        {
            saw_probe = true;
        }
        let me = mk_unit(1, bot_pos, TEAM_AURORA, 0);
        let foe = mk_unit(2, target_pos, TEAM_BASTION, 0);
        let (inp, vert) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &[me, foe],
        );
        step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);
        max_overlap = max_overlap.max(hull_penetration(bot_pos, 4.0));
    }
    assert!(saw_probe, "test path should engage predictive hull probe");
    assert!(
        max_overlap < 1.0,
        "bot penetrated Bastion hull during flank pass: overlap {max_overlap:.2} m"
    );
}

#[test]
fn carriers_flank_shield_gen_outward_normal_and_los() {
    use rules_space::carriers::{Hull, subsystem_anchors};
    use rules_space::{KIND_SHIELD_GEN, TEAM_AURORA, TEAM_BASTION};

    let ai = carriers_bot(1);
    for (team, hull) in [(TEAM_AURORA, Hull::Aurora), (TEAM_BASTION, Hull::Bastion)] {
        let anchors = subsystem_anchors(hull);
        for (idx, &(pos, normal)) in anchors.iter().take(2).enumerate() {
            let shield_gen = DecodedEntity {
                yaw: normal.z.atan2(normal.x),
                hp: 600.0,
                shield: 0.0,
                ..mk_unit(20 + idx as u32, pos.to_array(), team, KIND_SHIELD_GEN)
            };
            let outward = crate::bot_ai::subsystem_outward(shield_gen);
            assert!(
                outward[1].abs() < 1e-4 && v_dot(outward, normal.to_array()) > 0.999,
                "{hull:?} shield gen {idx} outward {outward:?} != {normal:?}"
            );
            let open_side = v_add(pos.to_array(), v_scale(outward, 400.0));
            let opposite_side = v_sub(pos.to_array(), v_scale(outward, 400.0));
            assert!(
                ai.has_subsystem_los(open_side, shield_gen),
                "{hull:?} shield gen {idx} must have clear LOS from open flank"
            );
            assert!(
                !ai.has_subsystem_los(opposite_side, shield_gen),
                "{hull:?} shield gen {idx} must be occluded from opposite flank"
            );
        }
    }
}

#[test]
fn carriers_aurora_bomber_with_zero_torpedoes_rearms_without_hull_collision() {
    use rules_space::carriers::{
        CARRIERS_MAP, CARRIERS_MAP_HASH, aurora_rearm_point, carrier_spawn, hull_penetration,
    };
    use rules_space::{TEAM_AURORA, TEAM_BASTION};

    assert!(
        v_len(v_sub(aurora_rearm_point(0), aurora_rearm_point(1))) > 1.0,
        "Aurora bay 0 and bay 1 rearm points must be distinct"
    );

    for slot in [0u32, 1u32] {
        let spawn = carrier_spawn(TEAM_AURORA, slot as usize);
        let rearm = aurora_rearm_point(slot);
        assert_eq!(
            hull_penetration(rearm, 30.0),
            0.0,
            "Aurora bay {slot} bomber rearm point must be clear of carrier hull even at probe radius"
        );
        assert!(
            v_len(v_sub(rearm, spawn)) < 180.0,
            "Aurora bay {slot} bomber rearm point must lie within RESUPPLY_RANGE (180 m)"
        );

        let mut ai = SpaceBotAi::new(7 + slot);
        ai.sync_map(CARRIERS_MAP, CARRIERS_MAP_HASH);
        ai.clear_launch_phase();
        ai.set_torpedoes_remaining(0);

        // Start 500 m outside this bay's -X mouth so the bomber selects and rearms at this bay.
        let mut bot_pos = [rearm[0] - 500.0, rearm[1] - 40.0, rearm[2]];
        assert_eq!(hull_penetration(bot_pos, 4.0), 0.0);
        let mut bot_vel = [80.0_f32, 0.0, 0.0];
        ai.set_heading(v_norm(bot_vel));
        let enemy = mk_unit(2, [0.0, 0.0, 0.0], TEAM_BASTION, 0);

        let dt = 1.0 / 30.0;
        let mut max_overlap = 0.0_f32;
        let mut rearmed = false;
        for tick in 1..=360u32 {
            let me = mk_unit(1, bot_pos, TEAM_AURORA, 1);
            let (inp, vert) = ai.step(
                dt,
                1,
                None,
                BotDifficulty::Normal,
                tick,
                30,
                tick,
                &[me, enemy],
            );
            step_bot_kinematics(&mut bot_pos, &mut bot_vel, inp, vert, dt);
            max_overlap = max_overlap.max(hull_penetration(bot_pos, 4.0));
            if ai.torpedoes_remaining() > 0 {
                rearmed = true;
                break;
            }
        }
        assert!(
            rearmed,
            "Aurora bomber should reach bay {slot} rearm radius and refill torpedoes (end={bot_pos:?}, rearm={rearm:?}, spawn={spawn:?}, dist_spawn={:.1}, dist_rearm={:.1})",
            v_len(v_sub(bot_pos, spawn)),
            v_len(v_sub(bot_pos, rearm)),
        );
        assert!(
            v_len(v_sub(bot_pos, spawn)) < 180.0,
            "Aurora bomber should rearm at nearest bay {slot}"
        );
        assert!(
            max_overlap < 1.0,
            "Aurora bomber collided with carrier hull while rearming at bay {slot}: overlap {max_overlap:.2} m"
        );
    }
}

#[test]
fn bot_ai_ignores_docked_enemies() {
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, 0);
    let docked_near = DecodedEntity {
        aux: rules_space::DOCK_LANDED,
        ..mk_unit(2, [0.0, 0.0, -80.0], 2, 0)
    };
    let flying_far = mk_unit(3, [0.0, 0.0, -300.0], 2, 0);
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    step_carriers_bot(&mut ai, 1, &[me, docked_near, flying_far]);
    assert_eq!(
        ai.tracked_target(),
        Some(3),
        "bot AI must ignore docked enemy (aux != 0) and target airborne enemy"
    );

    let mut ai_only_docked = carriers_bot(1);
    ai_only_docked.clear_launch_phase();
    step_carriers_bot(&mut ai_only_docked, 1, &[me, docked_near]);
    assert_eq!(
        ai_only_docked.tracked_target(),
        None,
        "bot AI must not target a lone docked enemy"
    );
}

#[test]
fn carriers_normal_bot_tail_chasing_straight_target_fires() {
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    ai.set_heading([1.0, 0.0, 0.0]);
    let dt = 1.0 / 30.0;
    let mut fired = 0u32;
    for tick in 1..=60u32 {
        let t = tick as f32 * dt;
        let me = mk_unit(1, [80.0 * t, 0.0, 0.0], 1, 0);
        let enemy = mk_unit(2, [150.0 + 80.0 * t, 0.0, 0.0], 2, 0);
        let inp = step_carriers_bot(&mut ai, tick, &[me, enemy]);
        if inp.buttons & BTN_FIRE != 0 {
            fired += 1;
        }
    }
    assert!(
        fired > 0,
        "carriers Normal bot tail-chasing a straight-flying target must fire"
    );
}

#[test]
fn carriers_normal_bot_does_not_fire_30_deg_off_nose() {
    let angle = 30.0_f32.to_radians();
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, 0);
    let enemy = mk_unit(2, [150.0 * angle.cos(), 0.0, 150.0 * angle.sin()], 2, 0);
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    for tick in 1..=60u32 {
        ai.set_heading([1.0, 0.0, 0.0]);
        let inp = step_carriers_bot(&mut ai, tick, &[me, enemy]);
        assert_eq!(
            inp.buttons & BTN_FIRE,
            0,
            "target 30 deg off nose must not trigger fire (tick {tick})"
        );
    }
}

#[test]
fn carriers_normal_bot_plain_chase_has_no_boost_and_capped_thrust() {
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    ai.set_heading([1.0, 0.0, 0.0]);
    let dt = 1.0 / 30.0;
    let max_thrust_frac = 120.0 / 130.0;
    for tick in 1..=30u32 {
        let t = tick as f32 * dt;
        let me = mk_unit(1, [80.0 * t, 0.0, 0.0], 1, 0);
        let enemy = mk_unit(2, [220.0 + 80.0 * t, 0.0, 0.0], 2, 0);
        let (inp, vert) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &[me, enemy],
        );
        assert_eq!(
            inp.buttons & BTN_BOOST,
            0,
            "plain chase must not boost (tick {tick})"
        );
        let thrust_mag = ((f32::from(inp.move_x.max(-127)) / 127.0).powi(2)
            + (f32::from(vert.max(-127)) / 127.0).powi(2)
            + (f32::from(inp.move_y.max(-127)) / 127.0).powi(2))
        .sqrt();
        assert!(
            thrust_mag <= max_thrust_frac + 1e-3,
            "plain chase thrust {thrust_mag:.3} exceeds {max_thrust_frac:.3} (tick {tick})"
        );
    }
}

#[test]
fn carriers_normal_bot_laser_aim_misses_6m_sphere_frequently() {
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, 0);
    let target_pos = [150.0, 0.0, 0.0];
    let enemy = mk_unit(2, target_pos, 2, 0);
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    let mut shots = 0u32;
    let mut misses = 0u32;
    for tick in 1..=1200u32 {
        ai.set_heading([1.0, 0.0, 0.0]);
        let inp = step_carriers_bot(&mut ai, tick, &[me, enemy]);
        if inp.buttons & BTN_FIRE != 0 {
            shots += 1;
            let aim = rules_space::decode_aim_oct(inp.aim_oct_x, inp.aim_oct_y)
                .expect("carriers laser shot must encode aim_oct");
            let proj = v_dot(target_pos, aim);
            let miss_dist = v_len(v_sub(target_pos, v_scale(aim, proj)));
            if miss_dist > 6.0 {
                misses += 1;
            }
        }
    }
    assert!(shots >= 80, "expected >= 80 shots, got {shots}");
    // Normal aim_error_m = 11.0 must miss a 6 m sphere often enough to be outflown
    // (the old 1.8 m error never missed).
    let miss_rate = misses as f32 / shots as f32;
    assert!(
        miss_rate > 0.25,
        "expected >25% misses on 6 m sphere at 150 m, got {misses}/{shots} ({:.1}%)",
        miss_rate * 100.0
    );
}

#[test]
fn carriers_easy_never_boosts_in_extend_stalemate_or_intercept() {
    use rules_space::{KIND_BOMBER, KIND_FIGHTER, KIND_SHIELD_GEN, KIND_TORPEDO};

    let dt = 1.0 / 30.0;

    // 1. Torpedo intercept >150 m (would normally request boost=true).
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, KIND_FIGHTER);
    let torp = mk_unit(2, [500.0, 0.0, 0.0], 2, KIND_TORPEDO);
    for tick in 1..=120u32 {
        let (inp, _) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &[me, torp],
        );
        assert_eq!(
            inp.buttons & BTN_BOOST,
            0,
            "Easy carriers bot must never boost on torpedo intercept (tick {tick})"
        );
    }

    // 2. Turn-fight stalemate against an enemy fighter.
    let mut ai = carriers_bot(2);
    ai.clear_launch_phase();
    let enemy = mk_unit(2, [0.0, 0.0, 120.0], 2, KIND_FIGHTER);
    for tick in 1..=360u32 {
        ai.set_heading([1.0, 0.0, 0.0]);
        let (inp, _) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &[me, enemy],
        );
        assert_eq!(
            inp.buttons & BTN_BOOST,
            0,
            "Easy carriers bot must never boost on stalemate extend (tick {tick})"
        );
    }

    // 3. Bomber post-pass extend on a close subsystem.
    let mut ai = carriers_bot(3);
    ai.clear_launch_phase();
    let bomber = mk_unit(1, [0.0, 0.0, 0.0], 1, KIND_BOMBER);
    let shield_gen = mk_unit(2, [100.0, 0.0, 0.0], 2, KIND_SHIELD_GEN);
    for tick in 1..=180u32 {
        let (inp, _) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &[bomber, shield_gen],
        );
        assert_eq!(
            inp.buttons & BTN_BOOST,
            0,
            "Easy carriers bomber must never boost on extend (tick {tick})"
        );
    }
}

#[test]
fn carriers_normal_boost_burst_and_cooldown_budget() {
    use rules_space::{KIND_FIGHTER, KIND_TORPEDO};

    let dt = 1.0 / 30.0;
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, KIND_FIGHTER);
    let torp = mk_unit(2, [600.0, 0.0, 0.0], 2, KIND_TORPEDO);

    let mut cur_burst = 0u32;
    let mut max_burst = 0u32;
    let mut cur_gap = 0u32;
    let mut min_gap_between_bursts = u32::MAX;
    let mut saw_first_burst = false;
    let mut saw_second_burst = false;

    for tick in 1..=600u32 {
        let (inp, _) = ai.step(
            dt,
            1,
            None,
            BotDifficulty::Normal,
            tick,
            30,
            tick,
            &[me, torp],
        );
        let boosted = (inp.buttons & BTN_BOOST) != 0;
        if boosted {
            if saw_first_burst && cur_burst == 0 {
                min_gap_between_bursts = min_gap_between_bursts.min(cur_gap);
                saw_second_burst = true;
            }
            saw_first_burst = true;
            cur_gap = 0;
            cur_burst += 1;
            max_burst = max_burst.max(cur_burst);
        } else {
            cur_burst = 0;
            if saw_first_burst {
                cur_gap += 1;
            }
        }
    }

    assert!(
        saw_second_burst,
        "Normal bot should boost again after cooldown"
    );
    assert!(
        max_burst <= 75,
        "Normal boost burst must be <= 2.5 s (75 ticks), got {max_burst} ticks"
    );
    assert!(
        min_gap_between_bursts >= 240,
        "Normal boost cooldown must be >= 8.0 s (240 ticks), got {min_gap_between_bursts} ticks"
    );
}

#[test]
fn carriers_easy_and_normal_target_nearby_human_with_attacker_cap() {
    use rules_space::{KIND_FIGHTER, KIND_SHIELD_GEN};

    let dt = 1.0 / 30.0;
    let human = mk_unit(10, [0.0, 0.0, 0.0], 2, KIND_FIGHTER);
    let shield_gen = mk_unit(20, [400.0, 0.0, 0.0], 2, KIND_SHIELD_GEN);
    let bot1 = mk_unit(1, [300.0, 0.0, 0.0], 1, KIND_FIGHTER);
    let bot2 = mk_unit(2, [500.0, 0.0, 0.0], 1, KIND_FIGHTER);
    let bot3 = mk_unit(3, [700.0, 0.0, 0.0], 1, KIND_FIGHTER);
    let snap = [bot1, bot2, bot3, human, shield_gen];

    // Easy cap = 1: closest fighter (1) targets human (10), others fall through to shield gen (20).
    let mut easy_targets = Vec::new();
    for id in [1u32, 2, 3] {
        let mut ai = carriers_bot(id);
        ai.clear_launch_phase();
        ai.step(dt, id, Some(10), BotDifficulty::Easy, 1, 30, 1, &snap);
        easy_targets.push(ai.tracked_target());
    }
    assert_eq!(easy_targets, vec![Some(10), Some(20), Some(20)]);

    // Normal cap = 2: two closest fighters (1, 2) target human (10), third (3) targets shield gen (20).
    let mut normal_targets = Vec::new();
    for id in [1u32, 2, 3] {
        let mut ai = carriers_bot(id);
        ai.clear_launch_phase();
        ai.step(dt, id, Some(10), BotDifficulty::Normal, 1, 30, 1, &snap);
        normal_targets.push(ai.tracked_target());
    }
    assert_eq!(normal_targets, vec![Some(10), Some(10), Some(20)]);

    // Beyond 1.5 km, Easy fighter skips the human and picks the shield gen.
    let far_human = mk_unit(10, [1900.0, 0.0, 0.0], 2, KIND_FIGHTER);
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    ai.step(
        dt,
        1,
        Some(10),
        BotDifficulty::Easy,
        1,
        30,
        1,
        &[bot1, far_human, shield_gen],
    );
    assert_eq!(ai.tracked_target(), Some(20));
}

#[test]
fn carriers_easy_fire_delay_and_jinking_recovery() {
    use rules_space::KIND_FIGHTER;

    let dt = 1.0 / 30.0;
    let me = mk_unit(1, [0.0, 0.0, 0.0], 1, KIND_FIGHTER);
    let ahead = mk_unit(2, [140.0, 0.0, 0.0], 2, KIND_FIGHTER);
    let off_nose = mk_unit(2, [0.0, 0.0, 140.0], 2, KIND_FIGHTER);

    // Continuous solution: first shot must not occur before 2.0 s (tick 60).
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    let mut first_shot_tick = None;
    for tick in 1..=120u32 {
        ai.set_heading([1.0, 0.0, 0.0]);
        let (inp, _) = ai.step(
            dt,
            1,
            Some(2),
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &[me, ahead],
        );
        if inp.buttons & BTN_FIRE != 0 {
            first_shot_tick = Some(tick);
            break;
        }
    }
    let first = first_shot_tick.expect("Easy bot must fire after accumulating 2.0 s solution");
    assert!(
        first >= 60,
        "Easy bot fired too early at tick {first} (< 60 / 2.0 s)"
    );

    // Jinking target: on-solution for 12 ticks, off-solution for 3 ticks (net +6 ticks per 15-tick
    // cycle with 2x decay) must still be shot within a bounded time.
    let mut ai = carriers_bot(1);
    ai.clear_launch_phase();
    let mut jink_shot_tick = None;
    for tick in 1..=240u32 {
        ai.set_heading([1.0, 0.0, 0.0]);
        let enemy = if (tick - 1) % 15 < 12 {
            ahead
        } else {
            off_nose
        };
        let (inp, _) = ai.step(
            dt,
            1,
            Some(2),
            BotDifficulty::Easy,
            tick,
            30,
            tick,
            &[me, enemy],
        );
        if inp.buttons & BTN_FIRE != 0 {
            jink_shot_tick = Some(tick);
            break;
        }
    }
    assert!(
        jink_shot_tick.is_some(),
        "Easy bot must still shoot a jinking target within 8 s despite brief solution drops"
    );
}

#[test]
fn carriers_shield_stage_immunity_and_core_unlock() {
    use rules_space::{
        KIND_BOMBER, KIND_CARRIER_CORE, KIND_CARRIER_ENGINE, KIND_CARRIER_TURRET, KIND_FIGHTER,
        KIND_SHIELD_GEN, TEAM_AURORA, TEAM_BASTION,
    };

    let dt = 1.0 / 30.0;
    let fighter = mk_unit(1, [0.0, 0.0, 0.0], TEAM_AURORA, KIND_FIGHTER);
    let bomber = mk_unit(1, [0.0, 0.0, 0.0], TEAM_AURORA, KIND_BOMBER);
    // Turret and core are closer than the shield gen and engine so priority must override distance.
    let turret = mk_unit(10, [200.0, 0.0, 0.0], TEAM_BASTION, KIND_CARRIER_TURRET);
    let engine = mk_unit(11, [350.0, 0.0, 0.0], TEAM_BASTION, KIND_CARRIER_ENGINE);
    let shield_gen = mk_unit(12, [500.0, 0.0, 0.0], TEAM_BASTION, KIND_SHIELD_GEN);
    let core = mk_unit(13, [150.0, 0.0, 0.0], TEAM_BASTION, KIND_CARRIER_CORE);

    // Stage 1: shield gen alive -> both fighter and bomber pick shield gen (12).
    for (unit, diff) in [
        (fighter, BotDifficulty::Easy),
        (fighter, BotDifficulty::Hard),
        (bomber, BotDifficulty::Normal),
    ] {
        let mut ai = carriers_bot(1);
        ai.clear_launch_phase();
        ai.step(
            dt,
            1,
            None,
            diff,
            1,
            30,
            1,
            &[unit, turret, engine, shield_gen, core],
        );
        assert_eq!(
            ai.tracked_target(),
            Some(12),
            "must pick shield gen while any enemy shield gen lives"
        );
    }

    // Stage 2: shield gen dead, engine + turret alive -> turret/engine eligible, core still locked.
    let mut dead_gen = shield_gen;
    dead_gen.alive = false;
    let mut f_ai = carriers_bot(1);
    f_ai.clear_launch_phase();
    f_ai.step(
        dt,
        1,
        None,
        BotDifficulty::Normal,
        1,
        30,
        1,
        &[fighter, turret, engine, dead_gen, core],
    );
    assert_eq!(
        f_ai.tracked_target(),
        Some(10),
        "fighter picks turret once shield gens are dead"
    );

    let mut b_ai = carriers_bot(2);
    b_ai.clear_launch_phase();
    b_ai.step(
        dt,
        1,
        None,
        BotDifficulty::Normal,
        1,
        30,
        1,
        &[bomber, turret, engine, dead_gen, core],
    );
    assert_eq!(
        b_ai.tracked_target(),
        Some(11),
        "bomber picks engine once shield gens are dead"
    );

    // Stage 3: shield gen AND engine dead, turret still alive -> core unlocks (turrets no longer lock core).
    let mut dead_engine = engine;
    dead_engine.alive = false;
    let mut b_ai = carriers_bot(3);
    b_ai.clear_launch_phase();
    b_ai.step(
        dt,
        1,
        None,
        BotDifficulty::Normal,
        1,
        30,
        1,
        &[bomber, turret, dead_engine, dead_gen, core],
    );
    assert_eq!(
        b_ai.tracked_target(),
        Some(13),
        "bomber must target unlocked core once shield gens and engines are dead, even with turrets alive"
    );
}
