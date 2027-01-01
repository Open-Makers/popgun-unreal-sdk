use crate::abi::{POPGUN_MOBA_CMD_BUY_ITEM, POPGUN_MOBA_CMD_CAST_ABILITY, POPGUN_MOBA_CMD_MOVE_TO};
use crate::genre::DecodedEntity;
use crate::session::Session;

const DECISION_INTERVAL_SECS: f32 = 0.25;
const SHOP_PROXIMITY_M: f32 = 12.0;
const RETREAT_HP_RATIO: f32 = 0.28;
const RETREAT_RESUME_HP_RATIO: f32 = 0.75;
const FOUNTAIN_ARRIVE_M: f32 = 6.0;
const MAX_FOUNTAIN_WAIT_SECS: f32 = 5.0;
const RETREAT_COOLDOWN_SECS: f32 = 15.0;
const COMBAT_RANGE_M: f32 = 14.0;
const ATTACK_RANGE_M: f32 = 4.0;
const WAYPOINT_REACH_M: f32 = 8.0;
const MANA_COST_Q: f32 = 45.0;
const MANA_COST_W: f32 = 80.0;
const MANA_COST_E: f32 = 60.0;
const MANA_COST_R: f32 = 120.0;

const BUILD_ORDER: [(u16, u32); 4] = [(1, 350), (2, 300), (3, 400), (4, 450)];

pub(crate) struct MobaBotAi {
    lane: u8,
    decision_accum: f32,
    last_match_epoch: Option<u16>,
    reached_lane_corner: bool,
    active_move_dm: Option<(i32, i32)>,
    last_pos: Option<(f32, f32)>,
    stall_ticks: u8,
    retreating: bool,
    fountain_wait_secs: f32,
    retreat_cooldown_secs: f32,
}

impl MobaBotAi {
    pub(crate) fn new(bot_index: usize) -> Self {
        Self {
            lane: (bot_index % 3) as u8,
            decision_accum: DECISION_INTERVAL_SECS,
            last_match_epoch: None,
            reached_lane_corner: false,
            active_move_dm: None,
            last_pos: None,
            stall_ticks: 0,
            retreating: false,
            fountain_wait_secs: 0.0,
            retreat_cooldown_secs: 0.0,
        }
    }

    fn reset_nav_state(&mut self) {
        self.reached_lane_corner = false;
        self.active_move_dm = None;
        self.last_pos = None;
        self.stall_ticks = 0;
        self.retreating = false;
        self.fountain_wait_secs = 0.0;
        self.retreat_cooldown_secs = 0.0;
    }

    fn hold_position(&mut self, session: &mut Session, hero: &DecodedEntity) {
        if self.active_move_dm.take().is_some() {
            self.stall_ticks = 0;
            session.queue_moba_command(
                POPGUN_MOBA_CMD_MOVE_TO,
                meters_to_dm(hero.x),
                meters_to_dm(hero.z),
                0,
            );
        }
    }

    fn issue_move(&mut self, session: &mut Session, x_dm: i32, z_dm: i32) {
        let same_dest = self
            .active_move_dm
            .is_some_and(|(lx, lz)| (lx - x_dm).abs() <= 15 && (lz - z_dm).abs() <= 15);
        if same_dest && self.stall_ticks < 4 {
            return;
        }
        self.active_move_dm = Some((x_dm, z_dm));
        self.stall_ticks = 0;
        session.queue_moba_command(POPGUN_MOBA_CMD_MOVE_TO, x_dm, z_dm, 0);
    }

    pub(crate) fn step(
        &mut self,
        dt_secs: f32,
        session: &mut Session,
        entities: &[DecodedEntity],
        difficulty: u8,
        map: &rules_moba::MobaMap,
    ) {
        self.decision_accum += dt_secs;
        if self.decision_accum < DECISION_INTERVAL_SECS {
            return;
        }
        self.decision_accum -= DECISION_INTERVAL_SECS;

        let owner = session.player_id.unwrap_or(0);
        if owner == 0 {
            return;
        }
        let Some(hero) = entities
            .iter()
            .find(|e| e.owner == owner && (e.character & 0x03) == 0)
        else {
            return;
        };
        if !hero.alive || hero.hp <= 0.0 {
            self.reset_nav_state();
            return;
        }

        let hud = session.latest_moba_hud().copied();
        if let Some(h) = hud {
            if self
                .last_match_epoch
                .is_some_and(|prev| prev != h.match_epoch)
            {
                self.reset_nav_state();
            }
            self.last_match_epoch = Some(h.match_epoch);
        }

        let moved = self
            .last_pos
            .map_or(f32::INFINITY, |(px, pz)| hypot2(hero.x - px, hero.z - pz));
        self.last_pos = Some((hero.x, hero.z));
        if moved < 0.15 {
            self.stall_ticks = self.stall_ticks.saturating_add(1);
        } else {
            self.stall_ticks = 0;
        }
        if self.retreat_cooldown_secs > 0.0 {
            self.retreat_cooldown_secs =
                (self.retreat_cooldown_secs - DECISION_INTERVAL_SECS).max(0.0);
        }

        let my_team = hud.map_or(hero.team, |h| {
            if h.local_team != 0 {
                h.local_team
            } else {
                hero.team
            }
        });
        let enemy_team = if my_team == 2 { 1 } else { 2 };
        let fountain = map.base_pos(my_team);
        let enemy_core = map.core_pos(enemy_team);

        let dist_to_fountain = hypot2(hero.x - fountain.x, hero.z - fountain.y);
        // Fallback if a surviving hero was teleported back to base before the new match_epoch HUD arrived.
        if moved.is_finite() && moved > 25.0 && dist_to_fountain <= FOUNTAIN_ARRIVE_M {
            self.reached_lane_corner = false;
            self.active_move_dm = None;
        }
        if dist_to_fountain < SHOP_PROXIMITY_M
            && let Some(h) = hud
            && h.items.contains(&0)
        {
            for (item_id, cost) in BUILD_ORDER {
                if !h.items.contains(&item_id) && h.gold >= cost {
                    session.queue_moba_command(POPGUN_MOBA_CMD_BUY_ITEM, i32::from(item_id), 0, 0);
                    return;
                }
            }
        }

        let max_hp = hud.map_or(600.0_f32, |h| h.max_hp.max(1.0));
        let hp_ratio = hero.hp / max_hp;
        if !self.retreating && hp_ratio < RETREAT_HP_RATIO && self.retreat_cooldown_secs <= 0.0 {
            self.retreating = true;
            self.fountain_wait_secs = 0.0;
            self.reached_lane_corner = false;
        }
        if self.retreating {
            if dist_to_fountain <= FOUNTAIN_ARRIVE_M {
                self.fountain_wait_secs += DECISION_INTERVAL_SECS;
            }
            if hp_ratio >= RETREAT_RESUME_HP_RATIO
                || self.fountain_wait_secs >= MAX_FOUNTAIN_WAIT_SECS
            {
                self.retreating = false;
                self.fountain_wait_secs = 0.0;
                self.active_move_dm = None;
                if hp_ratio < RETREAT_RESUME_HP_RATIO {
                    self.retreat_cooldown_secs = RETREAT_COOLDOWN_SECS;
                }
            } else {
                let fx = meters_to_dm(fountain.x);
                let fz = meters_to_dm(fountain.y);
                if difficulty >= 1
                    && dist_to_fountain > FOUNTAIN_ARRIVE_M
                    && hero.shield >= MANA_COST_E
                    && hud.is_some_and(|h| h.cooldown_remaining[2] <= 0.05)
                {
                    self.active_move_dm = None;
                    session.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, 2, fx, fz);
                } else if dist_to_fountain > 2.5 {
                    self.issue_move(session, fx, fz);
                } else {
                    self.hold_position(session, hero);
                }
                return;
            }
        }

        let mut best_target: Option<(&DecodedEntity, f32)> = None;
        for e in entities {
            if e.team == 0 || e.team == my_team || !e.alive || e.hp <= 0.0 {
                continue;
            }
            let dist = hypot2(e.x - hero.x, e.z - hero.z);
            if dist > COMBAT_RANGE_M {
                continue;
            }
            let is_hero = (e.character & 0x03) == 0;
            let better = match best_target {
                None => true,
                Some((cur, cur_dist)) => {
                    let cur_is_hero = (cur.character & 0x03) == 0;
                    (is_hero && !cur_is_hero) || (is_hero == cur_is_hero && dist < cur_dist)
                }
            };
            if better {
                best_target = Some((e, dist));
            }
        }

        if let Some((target, dist)) = best_target {
            let tx = meters_to_dm(target.x);
            let tz = meters_to_dm(target.z);
            let target_is_hero = (target.character & 0x03) == 0;
            if let Some(h) = hud {
                if difficulty >= 1
                    && target_is_hero
                    && hero.shield >= MANA_COST_R
                    && h.cooldown_remaining[3] <= 0.05
                    && dist <= COMBAT_RANGE_M
                {
                    self.hold_position(session, hero);
                    session.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, 3, tx, tz);
                    return;
                }
                if hero.shield >= MANA_COST_Q && h.cooldown_remaining[0] <= 0.05 && dist <= 13.5 {
                    self.hold_position(session, hero);
                    session.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, 0, tx, tz);
                    return;
                }
                if hero.shield >= MANA_COST_W && h.cooldown_remaining[1] <= 0.05 && dist <= 9.5 {
                    self.hold_position(session, hero);
                    session.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, 1, tx, tz);
                    return;
                }
            }
            if dist > ATTACK_RANGE_M {
                self.issue_move(session, tx, tz);
            } else {
                self.hold_position(session, hero);
            }
            return;
        }

        let lane_corner = map.lane_corner(self.lane);
        if hypot2(hero.x - lane_corner.x, hero.z - lane_corner.y) < WAYPOINT_REACH_M {
            self.reached_lane_corner = true;
        }
        let dest = if self.reached_lane_corner {
            enemy_core
        } else {
            lane_corner
        };
        self.issue_move(session, meters_to_dm(dest.x), meters_to_dm(dest.y));
    }
}

fn hypot2(dx: f32, dz: f32) -> f32 {
    (dx * dx + dz * dz).sqrt()
}

fn meters_to_dm(m: f32) -> i32 {
    (m * 10.0).round() as i32
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::genre::BasicInput;
    use std::collections::BTreeMap;

    const THREE_LANE_TOML: &str = include_str!("../../../maps/three-lane.toml");

    fn test_moba_map() -> rules_moba::MobaMap {
        rules_moba::MobaMap::from_toml(THREE_LANE_TOML).expect("parse three-lane.toml")
    }

    fn test_moba_config() -> rules_moba::MobaConfig {
        rules_moba::MobaConfig::test_fixture()
    }

    fn make_hero_entity(owner: u32, team: u8, x: f32, z: f32, hp: f32, mana: f32) -> DecodedEntity {
        DecodedEntity {
            id: 1,
            x,
            y: 0.0,
            z,
            yaw: 0.0,
            pitch: 0.0,
            owner,
            team,
            hp,
            shield: mana,
            alive: true,
            shot_seq: 0,
            weapon: 0,
            character: 0,
            aux: 0,
        }
    }

    fn drain_last_moba_cmd(session: &mut Session) -> Option<rules_moba::MobaInput> {
        session.send_basic_input(BasicInput::default(), 0);
        let pump = session.net.pump_mut().expect("pump transport");
        let mut ch = 0_u8;
        let mut buf = [0_u8; 2048];
        let mut last = None;
        loop {
            let n = pump.pop_tx(&mut ch, &mut buf);
            if n <= 0 {
                break;
            }
            if ch == 1
                && let Ok(frame) =
                    protocol::decode::<protocol::Input<rules_moba::MobaInput>>(&buf[..n as usize])
                && let Some(inp) = frame.inputs.last()
            {
                last = Some(*inp);
            }
        }
        last
    }

    #[test]
    fn mid_lane_bot_progresses_past_center_and_dedups_active_move() {
        let map = test_moba_map();
        let mut sim = sim::Sim::<rules_moba::MobaRules>::new(
            &sim::MapData::default(),
            test_moba_config(),
            1,
            30,
        );
        let p1 = sim::PlayerId(1);
        sim.join(p1, &sim::JoinData::default());
        let h1 = sim.state.players[&p1];
        // Isolate lane pathing from enemy minions/towers while keeping Cores alive.
        sim.state.units.retain(|&id, u| id == h1 || u.hp >= 3000.0);
        sim.state.wave_timer = 999.0;

        let mut session = Session::connect_pump("moba", "BOT-MID").expect("pump session");
        session.player_id = Some(p1.0);
        session.welcomed = true;

        let mut bot = MobaBotAi::new(1); // lane 1 = Mid (0, 0) -> (46, 46)
        let dt = 1.0 / 30.0;
        let mut last_seen_seq = 0_u16;
        let mut distinct_move_cmds = 0_u32;

        for _ in 0..600 {
            let pos = sim.world.get(h1).unwrap().position;
            let u = &sim.state.units[&h1];
            let entities = [make_hero_entity(p1.0, u.team, pos.x, pos.z, u.hp, u.mana)];
            bot.step(dt, &mut session, &entities, 1, &map);

            let mut inputs = BTreeMap::new();
            if let Some(inp) = drain_last_moba_cmd(&mut session) {
                if inp.cmd_seq != last_seen_seq {
                    last_seen_seq = inp.cmd_seq;
                    if matches!(inp.command, rules_moba::MobaCommand::MoveTo { .. }) {
                        distinct_move_cmds += 1;
                    }
                }
                inputs.insert(p1, inp);
            }
            sim.tick(inputs);
        }

        let end_pos = sim.world.get(h1).unwrap().position;
        let dist_from_spawn = hypot2(end_pos.x - (-50.0), end_pos.z - (-50.0));
        assert!(
            dist_from_spawn > 80.0,
            "expected mid-lane bot to travel >80m past center in 20s, got ({}, {}) dist={dist_from_spawn}",
            end_pos.x,
            end_pos.z
        );
        assert!(
            distinct_move_cmds <= 6,
            "expected unchanged lane MoveTo to be deduplicated instead of spammed at 4Hz, got {distinct_move_cmds}"
        );
    }

    #[test]
    fn low_hp_retreat_recovers_after_fountain_wait_even_without_regen() {
        let map = test_moba_map();
        let mut session = Session::connect_pump("moba", "BOT-TOP").expect("pump session");
        session.player_id = Some(1);
        session.welcomed = true;

        let mut bot = MobaBotAi::new(0); // lane 0 = Top (-50, 50)
        // Step 1: low HP (120 / 600 = 20% < 28%) out in lane triggers retreat toward (-50, -50).
        let out_in_lane = [make_hero_entity(1, 1, -50.0, -10.0, 120.0, 0.0)];
        bot.step(0.25, &mut session, &out_in_lane, 1, &map);
        assert!(bot.retreating);
        let cmd = drain_last_moba_cmd(&mut session).expect("retreat MoveTo");
        assert_eq!(
            cmd.command,
            rules_moba::MobaCommand::MoveTo {
                x_dm: -500,
                z_dm: -500,
            }
        );

        // Step 2: arrive at fountain (-50, -50) with HP still stuck at 120 (zero-regen fallback).
        let at_fountain = [make_hero_entity(1, 1, -50.0, -50.0, 120.0, 0.0)];
        for _ in 0..20 {
            bot.step(0.25, &mut session, &at_fountain, 1, &map);
            let _ = drain_last_moba_cmd(&mut session);
        }
        assert!(
            !bot.retreating,
            "expected bot to exit retreat after MAX_FOUNTAIN_WAIT_SECS instead of idling forever"
        );

        // Next decision tick must resume pushing Top lane (-50, 50).
        bot.step(0.25, &mut session, &at_fountain, 1, &map);
        let resume = drain_last_moba_cmd(&mut session).expect("lane MoveTo after retreat timeout");
        assert_eq!(
            resume.command,
            rules_moba::MobaCommand::MoveTo {
                x_dm: -500,
                z_dm: 500,
            }
        );
    }

    #[test]
    fn rematch_epoch_reset_restores_side_lane_routing_for_surviving_bot() {
        let map = test_moba_map();
        let mut session = Session::connect_pump("moba", "BOT-TOP").expect("pump session");
        session.player_id = Some(1);
        session.welcomed = true;
        session.latest_moba_hud = Some(crate::abi::PopgunMobaHud {
            local_team: 1,
            max_hp: 600.0,
            match_epoch: 1,
            ..Default::default()
        });

        let mut bot = MobaBotAi::new(0); // lane 0 = Top (-50, 50) -> (46, 46)
        // Reach top-lane corner (-50, 50) during match 1 -> pushes enemy Core (46, 46).
        let at_corner = [make_hero_entity(1, 1, -50.0, 50.0, 600.0, 300.0)];
        bot.step(0.25, &mut session, &at_corner, 1, &map);
        assert!(bot.reached_lane_corner);
        let cmd1 = drain_last_moba_cmd(&mut session).expect("push core MoveTo");
        assert_eq!(
            cmd1.command,
            rules_moba::MobaCommand::MoveTo {
                x_dm: 460,
                z_dm: 460,
            }
        );

        // Automatic rematch resets match_epoch = 2 and teleports surviving hero to (-50, -50).
        session.latest_moba_hud.as_mut().unwrap().match_epoch = 2;
        let at_fountain = [make_hero_entity(1, 1, -50.0, -50.0, 600.0, 300.0)];
        bot.step(0.25, &mut session, &at_fountain, 1, &map);
        assert!(
            !bot.reached_lane_corner,
            "match_epoch increment must clear reached_lane_corner"
        );
        let cmd2 = drain_last_moba_cmd(&mut session).expect("rematch top-lane MoveTo");
        assert_eq!(
            cmd2.command,
            rules_moba::MobaCommand::MoveTo {
                x_dm: -500,
                z_dm: 500,
            }
        );
    }

    #[test]
    fn entering_attack_range_cancels_active_server_route_once() {
        let map = test_moba_map();
        let mut sim = sim::Sim::<rules_moba::MobaRules>::new(
            &sim::MapData::default(),
            test_moba_config(),
            1,
            30,
        );
        let p1 = sim::PlayerId(1);
        let p2 = sim::PlayerId(2);
        sim.join(p1, &sim::JoinData::default());
        sim.join(p2, &sim::JoinData::default());
        let hero_ent = sim.state.players[&p1];
        let enemy_ent = sim.state.players[&p2];
        sim.state
            .units
            .retain(|&id, u| id == hero_ent || id == enemy_ent || u.hp >= 3000.0);
        sim.state.wave_timer = 999.0;

        if let Some(p) = sim.world.get_mut(hero_ent) {
            p.position.x = -20.0;
            p.position.z = -20.0;
        }
        if let Some(p) = sim.world.get_mut(enemy_ent) {
            p.position.x = 40.0;
            p.position.z = 40.0;
        }

        let mut session = Session::connect_pump("moba", "BOT-MID").expect("pump session");
        session.player_id = Some(p1.0);
        session.welcomed = true;
        let mut bot = MobaBotAi::new(1);

        // 1. No enemy nearby -> bot orders a lane march toward (0, 0).
        let march_entities = [make_hero_entity(p1.0, 1, -20.0, -20.0, 600.0, 0.0)];
        bot.step(0.25, &mut session, &march_entities, 1, &map);
        let march_cmd = drain_last_moba_cmd(&mut session).expect("lane MoveTo");
        assert_eq!(
            march_cmd.command,
            rules_moba::MobaCommand::MoveTo { x_dm: 0, z_dm: 0 }
        );
        let mut inputs = BTreeMap::new();
        inputs.insert(p1, march_cmd);
        sim.tick(inputs);

        // 2. Enemy steps within ATTACK_RANGE_M (4.0m <= 5.2m) -> bot sends a stop MoveTo at its
        //    current position so the server cancels the active lane route instead of walking past.
        if let Some(p) = sim.world.get_mut(enemy_ent) {
            p.position.x = -17.2;
            p.position.z = -17.2;
        }
        let hero_pos = sim.world.get(hero_ent).expect("hero").position;
        let in_range_entities = [
            make_hero_entity(p1.0, 1, hero_pos.x, hero_pos.z, 600.0, 0.0),
            DecodedEntity {
                id: 2,
                ..make_hero_entity(p2.0, 2, -17.2, -17.2, 600.0, 0.0)
            },
        ];
        bot.step(0.25, &mut session, &in_range_entities, 1, &map);
        let stop_cmd = drain_last_moba_cmd(&mut session).expect("stop MoveTo");
        assert_eq!(
            stop_cmd.command,
            rules_moba::MobaCommand::MoveTo {
                x_dm: meters_to_dm(hero_pos.x),
                z_dm: meters_to_dm(hero_pos.z),
            }
        );

        let mut stop_inputs = BTreeMap::new();
        stop_inputs.insert(p1, stop_cmd);
        sim.tick(stop_inputs);
        let stopped_pos = sim.world.get(hero_ent).expect("hero").position;
        for _ in 0..15 {
            sim.tick(BTreeMap::new());
        }
        let after_pos = sim.world.get(hero_ent).expect("hero").position;
        assert!(
            hypot2(after_pos.x - stopped_pos.x, after_pos.z - stopped_pos.z) < 0.25,
            "hero must hold position in attack range instead of marching along old route"
        );

        // 3. Subsequent ticks while still in attack range do not spam redundant MoveTo commands.
        bot.step(0.25, &mut session, &in_range_entities, 1, &map);
        assert_eq!(bot.active_move_dm, None);
    }
}
