use crate::bot_ai::SpaceBotAi;
use crate::bot_steering::{
    BotDifficulty, BotManeuver, RULE_MAX_SPEED, v_add, v_clamp_len, v_dot, v_len, v_lerp, v_scale,
    v_sub, velocity_to_thrust,
};
use crate::genre::{BTN_BOOST, BTN_FIRE, DecodedEntity};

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
    }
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

    for tick in 1..=180u32 {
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
        let local = v_clamp_len(
            [
                f32::from(inp.move_x.max(-127)) / 127.0,
                f32::from(vert.max(-127)) / 127.0,
                -f32::from(inp.move_y.max(-127)) / 127.0,
            ],
            1.0,
        );
        let target_vel = v_scale(local, RULE_MAX_SPEED);
        vel = v_lerp(vel, target_vel, (6.0 * dt).min(1.0));
        pos = v_add(pos, v_scale(vel, dt));
    }

    let dist = v_len(pos);
    assert!(
        dist < 175.0,
        "bot should close inside dogfight range (<175m), got {dist:.1}m"
    );

    let damaged = [
        mk_ship(1, [0.0, 0.0, 0.0], 100.0, 100.0),
        mk_ship(2, pos, 80.0, 50.0),
    ];
    let _ = ai.step(
        dt,
        2,
        Some(1),
        BotDifficulty::Normal,
        181,
        30,
        181,
        &damaged,
    );
    assert_eq!(ai.maneuver(), BotManeuver::Evade);
}

#[test]
fn bot_converts_onto_moving_players_six_and_prioritizes_human() {
    let mut ai = SpaceBotAi::new(0);
    let dt = 1.0 / 30.0;
    let mut player_pos = [0.0_f32, 0.0, 0.0];
    let player_vel = [0.0_f32, 0.0, -135.0];
    let mut bot_pos = [15.0_f32, 0.0, -220.0];
    let mut bot_vel = [0.0_f32; 3];
    let mut shots_fired = 0_u32;

    for tick in 1..=210u32 {
        player_pos = v_add(player_pos, v_scale(player_vel, dt));
        let decoy_pos = v_add(bot_pos, [38.0, 10.0, -15.0]);
        let entities = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
            mk_ship(3, decoy_pos, 100.0, 100.0),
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
        if inp.buttons & BTN_FIRE != 0 {
            shots_fired += 1;
        }
        let local = v_clamp_len(
            [
                f32::from(inp.move_x.max(-127)) / 127.0,
                f32::from(vert.max(-127)) / 127.0,
                -f32::from(inp.move_y.max(-127)) / 127.0,
            ],
            1.0,
        );
        let boost = if inp.buttons & BTN_BOOST != 0 {
            1.6
        } else {
            1.0
        };
        let target_vel = v_scale(local, RULE_MAX_SPEED * boost);
        bot_vel = v_lerp(bot_vel, target_vel, (6.0 * dt).min(1.0));
        bot_pos = v_add(bot_pos, v_scale(bot_vel, dt));
    }

    let from_player = v_sub(bot_pos, player_pos);
    let dist = v_len(from_player);
    let player_fwd = [0.0_f32, 0.0, -1.0];
    let aspect = v_dot(v_scale(from_player, 1.0 / dist), player_fwd);
    assert!(
        aspect < -0.30,
        "bot should settle in player's rear 6-o'clock cone (aspect < -0.30), got {aspect:.2} at dist {dist:.1}m"
    );
    assert!(
        (45.0..=170.0).contains(&dist),
        "bot should hold stern pursuit range, got {dist:.1}m"
    );
    assert!(
        shots_fired >= 3,
        "bot should fire on player's six, got {shots_fired}"
    );
}

#[test]
fn bot_holds_stationary_players_six_without_ramming_break_off() {
    let mut ai = SpaceBotAi::new(1);
    let dt = 1.0 / 30.0;
    let player_pos = [0.0_f32, 0.0, 0.0];
    let mut bot_pos = [35.0_f32, 0.0, -160.0];
    let mut bot_vel = [0.0_f32; 3];

    for tick in 1..=240u32 {
        let entities = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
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
        let local = v_clamp_len(
            [
                f32::from(inp.move_x.max(-127)) / 127.0,
                f32::from(vert.max(-127)) / 127.0,
                -f32::from(inp.move_y.max(-127)) / 127.0,
            ],
            1.0,
        );
        let boost = if inp.buttons & BTN_BOOST != 0 {
            1.6
        } else {
            1.0
        };
        let target_vel = v_scale(local, RULE_MAX_SPEED * boost);
        bot_vel = v_lerp(bot_vel, target_vel, (6.0 * dt).min(1.0));
        bot_pos = v_add(bot_pos, v_scale(bot_vel, dt));
    }

    let dist = v_len(bot_pos);
    assert!(
        bot_pos[2] > 35.0,
        "bot should hold behind stationary player (+Z is 6 o'clock for -Z default heading), got {bot_pos:?}"
    );
    assert!(
        (42.0..=140.0).contains(&dist),
        "bot should hold range without ramming (<34m), got {dist:.1}m"
    );
    assert_eq!(ai.maneuver(), BotManeuver::TailChase);

    let speed_after_settle = v_len(bot_vel);
    assert!(
        speed_after_settle > 8.0,
        "bot should keep weaving behind stationary player instead of parking at 0 m/s, got {speed_after_settle:.1} m/s"
    );
}

#[test]
fn bot_fires_salvo_bursts_with_cooling_window_for_shield_regen() {
    let mut ai = SpaceBotAi::new(2);
    let dt = 1.0 / 30.0;
    let mut player_pos = [0.0_f32, 0.0, 0.0];
    let player_vel = [0.0_f32, 0.0, -90.0];
    let mut bot_pos = [0.0_f32, 0.0, 90.0];
    let mut bot_vel = [0.0_f32, 0.0, -90.0];

    let mut shots = 0_u32;
    let mut saw_first_shot = false;
    let mut quiet_streak = 0_u32;
    let mut max_quiet_after_shot = 0_u32;

    for tick in 1..=210u32 {
        player_pos = v_add(player_pos, v_scale(player_vel, dt));
        bot_pos = v_add(bot_pos, v_scale(bot_vel, dt));
        let entities = [
            mk_ship(1, player_pos, 100.0, 100.0),
            mk_ship(2, bot_pos, 100.0, 100.0),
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
        if inp.buttons & BTN_FIRE != 0 {
            shots += 1;
            saw_first_shot = true;
            quiet_streak = 0;
        } else if saw_first_shot {
            quiet_streak += 1;
            max_quiet_after_shot = max_quiet_after_shot.max(quiet_streak);
        }
        let local = v_clamp_len(
            [
                f32::from(inp.move_x.max(-127)) / 127.0,
                f32::from(vert.max(-127)) / 127.0,
                -f32::from(inp.move_y.max(-127)) / 127.0,
            ],
            1.0,
        );
        bot_vel = v_lerp(bot_vel, v_scale(local, RULE_MAX_SPEED), (6.0 * dt).min(1.0));
    }

    assert!(shots >= 4, "expected at least one full salvo, got {shots}");
    assert!(
        max_quiet_after_shot >= 65,
        "expected >=65 quiet ticks (>2.1s) between salvos for shield regen, got {max_quiet_after_shot}"
    );
}
