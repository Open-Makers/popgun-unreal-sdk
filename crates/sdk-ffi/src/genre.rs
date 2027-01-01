use crate::abi::PopgunMobaHud;
#[cfg(any(
    feature = "genre-space",
    feature = "genre-fps",
    feature = "genre-moba",
    feature = "genre-survival",
    feature = "genre-test"
))]
use protocol::INPUT_REDUNDANCY;
use protocol::Tick;
#[cfg(any(
    feature = "genre-space",
    feature = "genre-fps",
    feature = "genre-moba",
    feature = "genre-survival",
    feature = "genre-test"
))]
use sim::FieldReader;

pub const BTN_FIRE: u8 = 1 << 0;
pub const BTN_BOOST: u8 = 1 << 1;
pub const BTN_DRIFT: u8 = 1 << 2;
pub const BTN_FIRE_MISSILE: u8 = 1 << 3;

pub const FPS_FLAG_FIRE: u8 = 1 << 0;
pub const FPS_FLAG_JUMP: u8 = 1 << 1;
pub const FPS_FLAG_SPRINT: u8 = 1 << 2;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct BasicInput {
    pub move_x: i8,
    pub move_y: i8,
    pub aim_x: i8,
    pub aim_y: i8,
    pub buttons: u8,
    /// Octahedral 3D aim (`(0, 0)` = unset); consumed by the space `carriers` map only.
    pub aim_oct_x: i16,
    pub aim_oct_y: i16,
    /// Space shield command (`0` none, `1` equalize, `2..=5` transfer to front/rear/left/right).
    pub space_shield_cmd: u8,
    /// Space ship absolute roll angle (`round(roll_rad / PI * 127)` in `[-127, 127]`).
    pub space_roll: i8,
    /// Explicit space missile target owner id (`0` = server cone search / torpedo target).
    pub space_missile_target: u32,
    /// Octahedral 3D ship nose direction (`(0, 0)` = unset); sent on all space maps.
    pub space_nose_oct_x: i16,
    pub space_nose_oct_y: i16,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FpsControlInput {
    pub move_forward: i8,
    pub move_right: i8,
    pub yaw_mrad: i16,
    pub pitch_mrad: i16,
    pub buttons: u8,
    pub client_tick: Option<u32>,
    pub weapon: u8,
    pub character: u8,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DecodedEntity {
    pub id: u64,
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub yaw: f32,
    pub pitch: f32,
    pub owner: u32,
    pub team: u8,
    pub hp: f32,
    pub shield: f32,
    pub alive: bool,
    pub shot_seq: u8,
    pub weapon: u8,
    pub character: u8,
    pub aux: u8,
}

pub trait InputBuffer: Send {
    fn push_basic(&mut self, tick: Tick, ack: Tick, input: BasicInput, vertical: i8) -> Vec<u8>;

    fn push_fps(&mut self, _tick: Tick, _ack: Tick, _input: FpsControlInput) -> Option<Vec<u8>> {
        None
    }

    fn queue_moba_command(&mut self, _cmd_kind: u8, _arg0: i32, _arg1: i32, _arg2: i32) -> bool {
        false
    }
}

pub trait GenreCodec: Send + Sync {
    fn name(&self) -> &'static str;
    fn rules_version(&self) -> u16;
    fn decode_entity(&self, id: u64, data: &[u8]) -> Option<DecodedEntity>;
    fn make_input_buffer(&self) -> Box<dyn InputBuffer>;
    fn is_fps(&self) -> bool {
        false
    }
    /// Whether the local player may treat `e` (one of its own entities) as its controllable ship.
    fn is_controllable_own(&self, _e: &DecodedEntity) -> bool {
        true
    }
    fn decode_moba_hud(&self, _payload: &[u8]) -> Option<PopgunMobaHud> {
        None
    }

    fn decode_space_ammo(&self, _payload: &[u8]) -> Option<(u8, u8)> {
        None
    }
}

#[cfg(any(
    feature = "genre-space",
    feature = "genre-fps",
    feature = "genre-moba",
    feature = "genre-survival",
    feature = "genre-test"
))]
fn push_capped<T>(buf: &mut Vec<T>, item: T) {
    buf.push(item);
    if buf.len() > INPUT_REDUNDANCY {
        buf.remove(0);
    }
}

#[cfg(feature = "genre-space")]
mod space {
    use super::*;
    use rules_space::{
        BTN_BOOST as SPACE_BTN_BOOST, BTN_FIRE_LASER as SPACE_BTN_FIRE_LASER,
        BTN_FIRE_MISSILE as SPACE_BTN_FIRE_MISSILE,
        BTN_FLIGHT_ASSIST_OFF as SPACE_BTN_FLIGHT_ASSIST_OFF, SpaceInput,
    };

    pub struct SpaceCodec;
    struct SpaceBuf(Vec<SpaceInput>);

    fn to_space_input(input: BasicInput, thrust_y: i8, client_tick: u32) -> SpaceInput {
        let mut buttons = 0;
        if (input.buttons & BTN_FIRE) != 0 {
            buttons |= SPACE_BTN_FIRE_LASER;
        }
        if (input.buttons & BTN_FIRE_MISSILE) != 0 {
            buttons |= SPACE_BTN_FIRE_MISSILE;
        }
        if (input.buttons & BTN_BOOST) != 0 {
            buttons |= SPACE_BTN_BOOST;
        }
        if (input.buttons & BTN_DRIFT) != 0 {
            buttons |= SPACE_BTN_FLIGHT_ASSIST_OFF;
        }
        let shield_cmd = input.space_shield_cmd.min(rules_space::CMD_DOCK_TOGGLE);
        buttons |= (shield_cmd << rules_space::SHIELD_CMD_SHIFT) & rules_space::SHIELD_CMD_MASK;
        SpaceInput {
            thrust_x: input.move_x,
            thrust_y,
            thrust_z: input.move_y,
            pitch: 0,
            yaw: 0,
            roll: input.space_roll,
            buttons,
            aim_oct_x: input.aim_oct_x,
            aim_oct_y: input.aim_oct_y,
            missile_target: input.space_missile_target,
            nose_oct_x: input.space_nose_oct_x,
            nose_oct_y: input.space_nose_oct_y,
            client_tick,
        }
    }

    fn q4(v: u8) -> u8 {
        ((u16::from(v) + 8) / 17).min(15) as u8
    }

    impl InputBuffer for SpaceBuf {
        fn push_basic(
            &mut self,
            tick: Tick,
            ack: Tick,
            input: BasicInput,
            vertical: i8,
        ) -> Vec<u8> {
            push_capped(&mut self.0, to_space_input(input, vertical, ack));
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.0.clone(),
            })
        }
    }

    impl GenreCodec for SpaceCodec {
        fn name(&self) -> &'static str {
            "space"
        }

        fn rules_version(&self) -> u16 {
            rules_space::RULES_VERSION
        }

        fn decode_entity(&self, id: u64, data: &[u8]) -> Option<DecodedEntity> {
            let f = rules_space::read_entity(&mut FieldReader::new(data))?;
            let (pitch, hp, shield, shot_seq, weapon) = if f.kind == rules_space::KIND_PLASMA
                || f.kind == rules_space::KIND_CARRIER_TURRET
            {
                (f.shield, f.hull, 0.0, 0, 0)
            } else {
                let shot_seq = (q4(f.shield_quads[0]) << 4) | q4(f.shield_quads[1]);
                let weapon = (q4(f.shield_quads[2]) << 4) | q4(f.shield_quads[3]);
                (0.0, f.hull, f.shield, shot_seq, weapon)
            };
            Some(DecodedEntity {
                id,
                x: f.x,
                y: f.y,
                z: f.z,
                yaw: f.yaw,
                pitch,
                owner: f.owner,
                team: f.team,
                hp,
                shield,
                alive: f.alive,
                shot_seq,
                weapon,
                character: f.kind,
                aux: f.aux,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(SpaceBuf(Vec::new()))
        }

        fn is_controllable_own(&self, e: &DecodedEntity) -> bool {
            e.character <= rules_space::KIND_BOMBER
        }

        fn decode_space_ammo(&self, payload: &[u8]) -> Option<(u8, u8)> {
            rules_space::decode_ammo_payload(payload)
        }
    }

    #[cfg(test)]
    mod tests {
        use super::*;
        use sim::FieldWriter;

        #[test]
        fn to_space_input_maps_missile_without_bleeding_other_flags() {
            let space = to_space_input(
                BasicInput {
                    buttons: BTN_FIRE_MISSILE,
                    space_missile_target: 77,
                    space_nose_oct_x: 1234,
                    space_nose_oct_y: -5678,
                    ..BasicInput::default()
                },
                0,
                42,
            );
            assert_ne!(space.buttons & SPACE_BTN_FIRE_MISSILE, 0);
            assert_eq!(space.buttons & SPACE_BTN_FLIGHT_ASSIST_OFF, 0);
            assert_eq!(space.buttons & SPACE_BTN_BOOST, 0);
            assert_eq!(space.buttons & SPACE_BTN_FIRE_LASER, 0);
            assert_eq!(space.missile_target, 77);
            assert_eq!((space.nose_oct_x, space.nose_oct_y), (1234, -5678));
        }

        #[test]
        fn decode_entity_unpacks_turret_pitch_and_aux() {
            let mut w = FieldWriter::default();
            w.write_f32(1.0);
            w.write_f32(2.0);
            w.write_f32(3.0);
            w.write_u32(0); // owner
            w.write_f32(80.0); // hull
            w.write_f32(0.45); // pitch encoded in shield slot
            w.write_u8(1); // alive
            w.write_u8(rules_space::TEAM_AURORA);
            w.write_u8(rules_space::KIND_CARRIER_TURRET);
            w.write_f32(1.25); // yaw
            for _ in 0..4 {
                w.write_u8(0);
            }
            w.write_u8(rules_space::AUX_TURRET_ENGAGED);
            let decoded = SpaceCodec
                .decode_entity(9, w.as_bytes())
                .expect("decoded turret");
            assert_eq!(decoded.character, rules_space::KIND_CARRIER_TURRET);
            assert!((decoded.yaw - 1.25).abs() < 1e-5);
            assert!((decoded.pitch - 0.45).abs() < 1e-5);
            assert_eq!(decoded.shield, 0.0);
            assert_eq!(decoded.aux, rules_space::AUX_TURRET_ENGAGED);
        }

        #[test]
        fn to_space_input_maps_shield_cmd_and_roll() {
            let space = to_space_input(
                BasicInput {
                    space_shield_cmd: rules_space::SHIELD_CMD_LEFT,
                    space_roll: -64,
                    ..BasicInput::default()
                },
                0,
                99,
            );
            assert_eq!(
                (space.buttons & rules_space::SHIELD_CMD_MASK) >> rules_space::SHIELD_CMD_SHIFT,
                rules_space::SHIELD_CMD_LEFT
            );
            assert_eq!(space.roll, -64);

            let dock = to_space_input(
                BasicInput {
                    space_shield_cmd: rules_space::CMD_DOCK_TOGGLE,
                    ..BasicInput::default()
                },
                0,
                100,
            );
            assert_eq!(
                (dock.buttons & rules_space::SHIELD_CMD_MASK) >> rules_space::SHIELD_CMD_SHIFT,
                rules_space::CMD_DOCK_TOGGLE
            );
            let clamped = to_space_input(
                BasicInput {
                    space_shield_cmd: 7,
                    ..BasicInput::default()
                },
                0,
                101,
            );
            assert_eq!(
                (clamped.buttons & rules_space::SHIELD_CMD_MASK) >> rules_space::SHIELD_CMD_SHIFT,
                rules_space::CMD_DOCK_TOGGLE
            );
        }

        #[test]
        fn decode_entity_packs_shield_quads_and_decodes_plasma_bolts() {
            let mut fw = FieldWriter::default();
            fw.write_f32(10.0);
            fw.write_f32(20.0);
            fw.write_f32(30.0);
            fw.write_u32(7);
            fw.write_f32(80.0);
            fw.write_f32(60.0);
            fw.write_u8(1);
            fw.write_u8(1);
            fw.write_u8(rules_space::KIND_FIGHTER);
            fw.write_f32(0.5);
            fw.write_u8(255); // front -> 15
            fw.write_u8(170); // rear  -> 10
            fw.write_u8(85); // left   -> 5
            fw.write_u8(0); // right   -> 0
            fw.write_u8(rules_space::DOCK_LANDED);
            let ship = SpaceCodec.decode_entity(1, fw.as_bytes()).unwrap();
            assert_eq!(ship.shot_seq, (15 << 4) | 10);
            assert_eq!(ship.weapon, 5 << 4);
            assert_eq!(ship.pitch, 0.0);
            assert_eq!(ship.shield, 60.0);
            assert_eq!(ship.aux, rules_space::DOCK_LANDED);

            let mut bw = FieldWriter::default();
            bw.write_f32(1.0);
            bw.write_f32(2.0);
            bw.write_f32(3.0);
            bw.write_u32(42);
            bw.write_f32(650.0); // speed
            bw.write_f32(-0.35); // pitch rad
            bw.write_u8(1);
            bw.write_u8(2);
            bw.write_u8(rules_space::KIND_PLASMA);
            bw.write_f32(1.1);
            for _ in 0..4 {
                bw.write_u8(0);
            }
            bw.write_u8(0);
            let bolt = SpaceCodec.decode_entity(2, bw.as_bytes()).unwrap();
            assert_eq!(bolt.character, rules_space::KIND_PLASMA);
            assert_eq!(bolt.hp, 650.0);
            assert_eq!(bolt.pitch, -0.35);
            assert_eq!(bolt.shield, 0.0);
            assert_eq!(bolt.shot_seq, 0);
            assert_eq!(bolt.weapon, 0);
            assert_eq!(bolt.aux, 0);
        }
    }
}

#[cfg(feature = "genre-fps")]
mod fps {
    use super::*;
    use rules_fps::{
        BTN_FIRE as FPS_BTN_FIRE, BTN_JUMP as FPS_BTN_JUMP, BTN_SPRINT as FPS_BTN_SPRINT, FpsInput,
    };

    pub struct FpsCodec;
    struct FpsBuf(Vec<FpsInput>);

    fn translate_buttons(flags: u8) -> u8 {
        let mut buttons = 0;
        if (flags & FPS_FLAG_FIRE) != 0 {
            buttons |= FPS_BTN_FIRE;
        }
        if (flags & FPS_FLAG_JUMP) != 0 {
            buttons |= FPS_BTN_JUMP;
        }
        if (flags & FPS_FLAG_SPRINT) != 0 {
            buttons |= FPS_BTN_SPRINT;
        }
        buttons
    }

    impl InputBuffer for FpsBuf {
        fn push_basic(
            &mut self,
            tick: Tick,
            ack: Tick,
            input: BasicInput,
            _vertical: i8,
        ) -> Vec<u8> {
            push_capped(
                &mut self.0,
                FpsInput {
                    move_forward: input.move_y,
                    move_right: input.move_x,
                    yaw_mrad: 0,
                    pitch_mrad: 0,
                    buttons: if (input.buttons & BTN_FIRE) != 0 {
                        FPS_BTN_FIRE
                    } else {
                        0
                    },
                    client_tick: Some(ack),
                    weapon: 0,
                    character: 0,
                },
            );
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.0.clone(),
            })
        }

        fn push_fps(&mut self, tick: Tick, ack: Tick, input: FpsControlInput) -> Option<Vec<u8>> {
            push_capped(
                &mut self.0,
                FpsInput {
                    move_forward: input.move_forward,
                    move_right: input.move_right,
                    yaw_mrad: input.yaw_mrad,
                    pitch_mrad: input.pitch_mrad,
                    buttons: translate_buttons(input.buttons),
                    client_tick: input.client_tick,
                    weapon: input.weapon,
                    character: input.character,
                },
            );
            Some(protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.0.clone(),
            }))
        }
    }

    impl GenreCodec for FpsCodec {
        fn name(&self) -> &'static str {
            "fps"
        }

        fn rules_version(&self) -> u16 {
            rules_fps::RULES_VERSION
        }

        fn decode_entity(&self, id: u64, data: &[u8]) -> Option<DecodedEntity> {
            let f = rules_fps::read_entity(&mut FieldReader::new(data))?;
            Some(DecodedEntity {
                id,
                x: f.x,
                y: f.y,
                z: f.z,
                yaw: f.yaw,
                pitch: f.pitch,
                owner: f.player_id,
                team: f.team,
                hp: f32::from(f.health),
                shield: f32::from(f.armor),
                alive: f.alive,
                shot_seq: f.shot_seq,
                weapon: f.weapon,
                character: f.character,
                aux: 0,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(FpsBuf(Vec::new()))
        }

        fn is_fps(&self) -> bool {
            true
        }
    }
}

#[cfg(feature = "genre-moba")]
mod moba {
    use std::collections::VecDeque;

    use super::*;
    use crate::abi::{
        POPGUN_MOBA_CMD_BUY_ITEM, POPGUN_MOBA_CMD_CAST_ABILITY, POPGUN_MOBA_CMD_MOVE_TO,
    };
    use rules_moba::{MobaCommand, MobaHudSnapshot, MobaInput};

    const MOBA_QUEUE_CAP: usize = 16;
    const MOBA_BURST_TICKS: u8 = 8;
    const MOBA_PREEMPT_REMAINING: u8 = 6;

    pub struct MobaCodec;

    struct MobaBuf {
        recent: Vec<MobaInput>,
        queue: VecDeque<MobaInput>,
        active_cmd: Option<(MobaInput, u8)>,
        next_cmd_seq: u16,
        used_command_api: bool,
    }

    impl MobaBuf {
        fn new() -> Self {
            Self {
                recent: Vec::new(),
                queue: VecDeque::new(),
                active_cmd: None,
                next_cmd_seq: 1,
                used_command_api: false,
            }
        }

        fn alloc_seq(&mut self) -> u16 {
            let seq = self.next_cmd_seq;
            self.next_cmd_seq = if seq == u16::MAX { 1 } else { seq + 1 };
            seq
        }

        fn clamp_dm(v: i32) -> i32 {
            i32::from(v.clamp(i32::from(i16::MIN), i32::from(i16::MAX)) as i16)
        }

        fn encode_frame(&mut self, tick: Tick, ack: Tick) -> Vec<u8> {
            let can_advance = self.active_cmd.is_none()
                || matches!(
                    self.active_cmd,
                    Some((
                        MobaInput {
                            command: MobaCommand::MoveTo { .. },
                            ..
                        },
                        _
                    ))
                )
                || self
                    .active_cmd
                    .as_ref()
                    .is_some_and(|(_, rem)| *rem <= MOBA_PREEMPT_REMAINING);

            if !self.queue.is_empty()
                && can_advance
                && let Some(cmd) = self.queue.pop_front()
            {
                self.active_cmd = Some((cmd, MOBA_BURST_TICKS));
            }

            let emitted = if let Some((cmd, rem)) = self.active_cmd.as_mut() {
                let out = *cmd;
                *rem = rem.saturating_sub(1);
                if *rem == 0 {
                    self.active_cmd = None;
                }
                out
            } else {
                MobaInput {
                    cmd_seq: 0,
                    command: MobaCommand::Idle,
                }
            };

            push_capped(&mut self.recent, emitted);
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.recent.clone(),
            })
        }
    }

    impl InputBuffer for MobaBuf {
        fn push_basic(
            &mut self,
            tick: Tick,
            ack: Tick,
            input: BasicInput,
            _vertical: i8,
        ) -> Vec<u8> {
            if self.used_command_api {
                return self.encode_frame(tick, ack);
            }
            let command = if input.move_x == 0 && input.move_y == 0 {
                MobaCommand::Idle
            } else {
                MobaCommand::MoveTo {
                    x_dm: i32::from(input.move_x),
                    z_dm: -i32::from(input.move_y),
                }
            };
            push_capped(
                &mut self.recent,
                MobaInput {
                    cmd_seq: 0,
                    command,
                },
            );
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.recent.clone(),
            })
        }

        fn queue_moba_command(&mut self, cmd_kind: u8, arg0: i32, arg1: i32, arg2: i32) -> bool {
            let command = match cmd_kind {
                POPGUN_MOBA_CMD_MOVE_TO => MobaCommand::MoveTo {
                    x_dm: Self::clamp_dm(arg0),
                    z_dm: Self::clamp_dm(arg1),
                },
                POPGUN_MOBA_CMD_CAST_ABILITY => {
                    if !(0..4).contains(&arg0) {
                        return false;
                    }
                    MobaCommand::CastAbility {
                        slot: arg0 as u8,
                        x_dm: Self::clamp_dm(arg1),
                        z_dm: Self::clamp_dm(arg2),
                    }
                }
                POPGUN_MOBA_CMD_BUY_ITEM => {
                    if arg0 <= 0 || arg0 > i32::from(u16::MAX) {
                        return false;
                    }
                    MobaCommand::BuyItem {
                        item_id: arg0 as u16,
                    }
                }
                _ => return false,
            };

            self.used_command_api = true;
            let cmd_seq = self.alloc_seq();
            let item = MobaInput { cmd_seq, command };

            if matches!(command, MobaCommand::MoveTo { .. })
                && let Some(back) = self.queue.back_mut()
                && matches!(back.command, MobaCommand::MoveTo { .. })
            {
                *back = item;
                return true;
            }

            if self.queue.len() >= MOBA_QUEUE_CAP {
                if let Some(pos) = self
                    .queue
                    .iter()
                    .position(|m| matches!(m.command, MobaCommand::MoveTo { .. }))
                {
                    self.queue.remove(pos);
                } else {
                    self.queue.pop_front();
                }
            }
            self.queue.push_back(item);
            true
        }
    }

    impl GenreCodec for MobaCodec {
        fn name(&self) -> &'static str {
            "moba"
        }

        fn rules_version(&self) -> u16 {
            rules_moba::RULES_VERSION
        }

        fn decode_entity(&self, id: u64, data: &[u8]) -> Option<DecodedEntity> {
            let f = rules_moba::read_entity(&mut FieldReader::new(data))?;
            Some(DecodedEntity {
                id,
                x: f.x,
                y: 0.0,
                z: f.z,
                yaw: f.yaw,
                pitch: 0.0,
                owner: f.owner,
                team: f.team,
                hp: f.hp as f32,
                shield: f.mana,
                alive: f.hp > 0,
                shot_seq: f.cast_seq,
                weapon: f.status_flags,
                character: (f.kind & 0x03) | (f.level.min(63) << 2),
                aux: 0,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(MobaBuf::new())
        }

        fn decode_moba_hud(&self, payload: &[u8]) -> Option<PopgunMobaHud> {
            let s = protocol::decode::<MobaHudSnapshot>(payload).ok()?;
            Some(PopgunMobaHud {
                gold: s.gold,
                xp: s.xp,
                team1_kills: s.team1_kills,
                team2_kills: s.team2_kills,
                wave_number: s.wave_number,
                max_hp: s.max_hp,
                max_mana: s.max_mana,
                wave_timer_secs: s.wave_timer_secs,
                respawn_timer_secs: s.respawn_timer_secs,
                rematch_timer_secs: s.rematch_timer_secs,
                cooldown_remaining: s.cooldown_remaining,
                items: s.items,
                match_epoch: s.match_epoch,
                attack_damage: s.attack_damage,
                move_speed_dm: s.move_speed_dm,
                local_team: s.local_team,
                winner_team: s.winner_team,
                level: s.level,
                status_flags: s.status_flags,
                team1_core_hp_pct: s.team1_core_hp_pct,
                team2_core_hp_pct: s.team2_core_hp_pct,
            })
        }
    }

    #[cfg(test)]
    mod tests {
        use super::*;

        fn decode_frame(bytes: &[u8]) -> protocol::Input<MobaInput> {
            protocol::decode::<protocol::Input<MobaInput>>(bytes).expect("decode MobaInput frame")
        }

        #[test]
        fn moba_buf_coalesces_move_to_and_suppresses_basic_input() {
            let mut buf = MobaBuf::new();
            assert!(buf.queue_moba_command(POPGUN_MOBA_CMD_MOVE_TO, 100, 200, 0));
            assert!(buf.queue_moba_command(POPGUN_MOBA_CMD_MOVE_TO, 300, -400, 0));
            assert_eq!(buf.queue.len(), 1);
            assert_eq!(
                buf.queue[0],
                MobaInput {
                    cmd_seq: 2,
                    command: MobaCommand::MoveTo {
                        x_dm: 300,
                        z_dm: -400
                    },
                }
            );

            // BasicInput with non-zero movement must be ignored once command API was used.
            let non_zero_basic = BasicInput {
                move_x: 127,
                move_y: 127,
                ..BasicInput::default()
            };
            let frame = decode_frame(&buf.push_basic(1, 0, non_zero_basic, 0));
            assert_eq!(frame.inputs.len(), 1);
            assert_eq!(
                frame.inputs[0],
                MobaInput {
                    cmd_seq: 2,
                    command: MobaCommand::MoveTo {
                        x_dm: 300,
                        z_dm: -400
                    },
                }
            );
        }

        #[test]
        fn moba_buf_burst_repeats_and_preserves_input_redundancy() {
            let mut buf = MobaBuf::new();
            assert!(buf.queue_moba_command(POPGUN_MOBA_CMD_BUY_ITEM, 1, 0, 0));
            assert!(buf.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, 0, 50, -50));

            let mut emitted_cmds = Vec::new();
            for tick in 1..=12 {
                let frame = decode_frame(&buf.push_basic(tick, 0, BasicInput::default(), 0));
                assert!(frame.inputs.len() <= INPUT_REDUNDANCY);
                assert_eq!(frame.inputs.len(), (tick as usize).min(INPUT_REDUNDANCY));
                emitted_cmds.push(*frame.inputs.last().expect("last input"));
            }

            // BuyItem stays active for 2 ticks (rem 8->7, 7->6), then CastAbility takes over for 8 ticks, then Idle.
            assert_eq!(emitted_cmds[0].command, MobaCommand::BuyItem { item_id: 1 });
            assert_eq!(emitted_cmds[1].command, MobaCommand::BuyItem { item_id: 1 });
            for item in &emitted_cmds[2..10] {
                assert_eq!(
                    item.command,
                    MobaCommand::CastAbility {
                        slot: 0,
                        x_dm: 50,
                        z_dm: -50
                    }
                );
            }
            assert_eq!(emitted_cmds[10].command, MobaCommand::Idle);
            assert_eq!(emitted_cmds[10].cmd_seq, 0);
            assert_eq!(emitted_cmds[11].command, MobaCommand::Idle);
        }

        #[test]
        fn moba_buf_validates_args_and_clamps_coordinates() {
            let mut buf = MobaBuf::new();
            assert!(!buf.queue_moba_command(99, 0, 0, 0));
            assert!(!buf.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, -1, 0, 0));
            assert!(!buf.queue_moba_command(POPGUN_MOBA_CMD_CAST_ABILITY, 4, 0, 0));
            assert!(!buf.queue_moba_command(POPGUN_MOBA_CMD_BUY_ITEM, 0, 0, 0));
            assert!(!buf.queue_moba_command(POPGUN_MOBA_CMD_BUY_ITEM, 70_000, 0, 0));
            assert!(!buf.used_command_api);

            assert!(buf.queue_moba_command(POPGUN_MOBA_CMD_MOVE_TO, 999_999, -999_999, 0));
            assert_eq!(
                buf.queue[0].command,
                MobaCommand::MoveTo {
                    x_dm: i32::from(i16::MAX),
                    z_dm: i32::from(i16::MIN),
                }
            );
        }
    }
}

#[cfg(feature = "genre-survival")]
mod survival_genre {
    use super::*;
    use rules_survival::{BTN_JUMP as SURVIVAL_BTN_JUMP, SurvivalAction, SurvivalInput};

    pub struct SurvivalCodec;
    struct SurvivalBuf(Vec<SurvivalInput>);

    impl InputBuffer for SurvivalBuf {
        fn push_basic(
            &mut self,
            tick: Tick,
            ack: Tick,
            input: BasicInput,
            _vertical: i8,
        ) -> Vec<u8> {
            push_capped(
                &mut self.0,
                SurvivalInput {
                    move_x: input.move_x,
                    move_z: -input.move_y,
                    buttons: if (input.buttons & BTN_FIRE) != 0 {
                        SURVIVAL_BTN_JUMP
                    } else {
                        0
                    },
                    action_seq: 0,
                    action: SurvivalAction::None,
                },
            );
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.0.clone(),
            })
        }
    }

    impl GenreCodec for SurvivalCodec {
        fn name(&self) -> &'static str {
            "survival"
        }

        fn rules_version(&self) -> u16 {
            rules_survival::RULES_VERSION
        }

        fn decode_entity(&self, id: u64, data: &[u8]) -> Option<DecodedEntity> {
            let f = rules_survival::read_entity(&mut FieldReader::new(data))?;
            Some(DecodedEntity {
                id,
                x: f.x,
                y: f.y,
                z: f.z,
                yaw: f.yaw,
                pitch: 0.0,
                owner: f.owner,
                team: f.team,
                hp: f.hp,
                shield: f.stamina,
                alive: f.alive,
                shot_seq: f.shot_seq,
                weapon: f.weapon,
                character: f.kind,
                aux: 0,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(SurvivalBuf(Vec::new()))
        }
    }
}

#[cfg(feature = "genre-test")]
mod test_genre {
    use super::*;
    use rules_test::DotInput;

    pub struct TestCodec;
    struct TestBuf(Vec<DotInput>);

    impl InputBuffer for TestBuf {
        fn push_basic(
            &mut self,
            tick: Tick,
            ack: Tick,
            input: BasicInput,
            _vertical: i8,
        ) -> Vec<u8> {
            push_capped(
                &mut self.0,
                DotInput {
                    move_x: input.move_x,
                    move_y: input.move_y,
                    aim_x: input.aim_x,
                    aim_y: input.aim_y,
                    buttons: input.buttons,
                },
            );
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.0.clone(),
            })
        }
    }

    impl GenreCodec for TestCodec {
        fn name(&self) -> &'static str {
            "test"
        }

        fn rules_version(&self) -> u16 {
            rules_test::RULES_VERSION
        }

        fn decode_entity(&self, id: u64, data: &[u8]) -> Option<DecodedEntity> {
            let f = rules_test::read_entity(&mut FieldReader::new(data))?;
            Some(DecodedEntity {
                id,
                x: f.x,
                y: 0.0,
                z: f.z,
                yaw: 0.0,
                pitch: 0.0,
                owner: f.owner,
                team: 0,
                hp: f32::from(f.hp),
                shield: 0.0,
                alive: f.alive,
                shot_seq: 0,
                weapon: 0,
                character: 0,
                aux: 0,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(TestBuf(Vec::new()))
        }
    }
}

pub fn compiled_genres() -> &'static [&'static dyn GenreCodec] {
    &[
        #[cfg(feature = "genre-space")]
        &space::SpaceCodec,
        #[cfg(feature = "genre-fps")]
        &fps::FpsCodec,
        #[cfg(feature = "genre-moba")]
        &moba::MobaCodec,
        #[cfg(feature = "genre-survival")]
        &survival_genre::SurvivalCodec,
        #[cfg(feature = "genre-test")]
        &test_genre::TestCodec,
    ]
}

pub fn lookup_genre(name: &str) -> Result<&'static dyn GenreCodec, String> {
    let trimmed = name.trim();
    for codec in compiled_genres() {
        if codec.name() == trimmed {
            return Ok(*codec);
        }
    }
    let available: Vec<&str> = compiled_genres().iter().map(|c| c.name()).collect();
    Err(format!(
        "rules '{trimmed}' is not compiled into this sdk-ffi build (compiled genres: [{}])",
        available.join(", ")
    ))
}
