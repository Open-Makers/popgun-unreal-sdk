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
}

pub trait InputBuffer: Send {
    fn push_basic(&mut self, tick: Tick, ack: Tick, input: BasicInput, vertical: i8) -> Vec<u8>;

    fn push_fps(&mut self, _tick: Tick, _ack: Tick, _input: FpsControlInput) -> Option<Vec<u8>> {
        None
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
        SpaceInput {
            thrust_x: input.move_x,
            thrust_y,
            thrust_z: input.move_y,
            pitch: 0,
            yaw: 0,
            roll: 0,
            buttons,
            client_tick,
        }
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
            Some(DecodedEntity {
                id,
                x: f.x,
                y: f.y,
                z: f.z,
                yaw: 0.0,
                pitch: 0.0,
                owner: f.owner,
                team: 0,
                hp: f.hull,
                shield: f.shield,
                alive: f.alive,
                shot_seq: 0,
                weapon: 0,
                character: 0,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(SpaceBuf(Vec::new()))
        }
    }

    #[cfg(test)]
    mod tests {
        use super::*;

        #[test]
        fn to_space_input_maps_missile_without_bleeding_other_flags() {
            let space = to_space_input(
                BasicInput {
                    buttons: BTN_FIRE_MISSILE,
                    ..BasicInput::default()
                },
                0,
                42,
            );
            assert_ne!(space.buttons & SPACE_BTN_FIRE_MISSILE, 0);
            assert_eq!(space.buttons & SPACE_BTN_FLIGHT_ASSIST_OFF, 0);
            assert_eq!(space.buttons & SPACE_BTN_BOOST, 0);
            assert_eq!(space.buttons & SPACE_BTN_FIRE_LASER, 0);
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
    use super::*;
    use rules_moba::{MobaCommand, MobaInput};

    pub struct MobaCodec;
    struct MobaBuf(Vec<MobaInput>);

    impl InputBuffer for MobaBuf {
        fn push_basic(
            &mut self,
            tick: Tick,
            ack: Tick,
            input: BasicInput,
            _vertical: i8,
        ) -> Vec<u8> {
            let command = if input.move_x == 0 && input.move_y == 0 {
                MobaCommand::Idle
            } else {
                MobaCommand::MoveTo {
                    x_dm: i32::from(input.move_x),
                    z_dm: -i32::from(input.move_y),
                }
            };
            push_capped(&mut self.0, MobaInput { command });
            protocol::encode(&protocol::Input {
                tick,
                ack_snapshot_tick: ack,
                inputs: self.0.clone(),
            })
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
                yaw: 0.0,
                pitch: 0.0,
                owner: 0,
                team: f.team,
                hp: f.hp as f32,
                shield: 0.0,
                alive: f.hp > 0,
                shot_seq: 0,
                weapon: 0,
                character: 0,
            })
        }

        fn make_input_buffer(&self) -> Box<dyn InputBuffer> {
            Box::new(MobaBuf(Vec::new()))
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
