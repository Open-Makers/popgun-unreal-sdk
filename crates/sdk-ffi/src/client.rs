#[cfg(not(target_arch = "wasm32"))]
use std::net::SocketAddr;
#[cfg(any(feature = "genre-space", feature = "genre-moba"))]
use std::sync::Arc;
#[cfg(all(
    any(feature = "genre-space", feature = "genre-moba"),
    not(target_arch = "wasm32")
))]
use std::time::{Duration, Instant};

use crate::abi::PopgunMobaHud;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
use crate::bot_ai::SpaceBotAi;
#[cfg(all(feature = "genre-moba", not(target_arch = "wasm32")))]
use crate::bot_moba::MobaBotAi;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
use crate::bot_steering::BotDifficulty;
use crate::genre::{
    BTN_BOOST, BTN_DRIFT, BTN_FIRE, BTN_FIRE_MISSILE, BasicInput, DecodedEntity, FpsControlInput,
};
#[cfg(not(target_arch = "wasm32"))]
use crate::session::resolve_server_addr;
use crate::session::{ChannelKind, DEFAULT_RULES_NAME, NetStatsSnapshot, Session, axis_to_i8};
use protocol::{Control, MapFile};

const MAX_LOCAL_BOTS: usize = 24;
const MAX_DT_SECS: f64 = 0.25;
#[cfg(all(
    any(feature = "genre-space", feature = "genre-moba"),
    not(target_arch = "wasm32")
))]
const BOT_RETRY_COOLDOWN: Duration = Duration::from_secs(2);

#[cfg(all(
    any(feature = "genre-space", feature = "genre-moba"),
    not(target_arch = "wasm32")
))]
enum BotBrain {
    #[cfg(feature = "genre-space")]
    Space(Box<SpaceBotAi>),
    #[cfg(feature = "genre-moba")]
    Moba(MobaBotAi),
}

#[cfg(all(
    any(feature = "genre-space", feature = "genre-moba"),
    not(target_arch = "wasm32")
))]
struct LocalBot {
    session: Session,
    brain: BotBrain,
    #[cfg(feature = "genre-moba")]
    entities: Vec<DecodedEntity>,
}

/// Quantizes a finite octahedral aim in `[-1, 1]^2` for the carriers map; `(0, 0)` is reserved by
/// the server for "unset", so a straight `+Y` aim is nudged to `(1, 0)`.
pub(crate) fn carrier_aim_oct(aim: Option<(f32, f32)>, carriers: bool) -> (i16, i16) {
    let Some((ax, ay)) = aim.filter(|&(x, y)| carriers && x.is_finite() && y.is_finite()) else {
        return (0, 0);
    };
    let quantize = |v: f32| (v.clamp(-1.0, 1.0) * f32::from(i16::MAX)).round() as i16;
    match (quantize(ax), quantize(ay)) {
        (0, 0) => (1, 0),
        oct => oct,
    }
}

pub struct PopgunClient {
    rules_name: String,
    player_name: String,
    status_text: String,
    session: Option<Session>,
    #[cfg(feature = "genre-space")]
    space_map: Option<Arc<rules_space::SpaceMap>>,
    #[cfg(feature = "genre-moba")]
    moba_map: Option<Arc<rules_moba::MobaMap>>,
    #[cfg(not(target_arch = "wasm32"))]
    server_addr: Option<SocketAddr>,
    orphan_leave_tx: Option<Vec<u8>>,
    entities: Vec<DecodedEntity>,
    latest_moba_hud: Option<PopgunMobaHud>,
    move_override: Option<(f32, f32, f32)>,
    aim_override: Option<(f32, f32)>,
    fire_input: bool,
    boost_input: bool,
    drift_input: bool,
    missile_input: bool,
    missile_latched: bool,
    space_shield_cmd_burst: u8,
    space_shield_cmd_ticks: u8,
    space_roll_rad: f32,
    space_missile_target: u32,
    space_nose_override: Option<(f32, f32)>,
    fps_input: Option<FpsControlInput>,
    #[cfg(all(
        any(feature = "genre-space", feature = "genre-moba"),
        not(target_arch = "wasm32")
    ))]
    bots: Vec<LocalBot>,
    #[cfg(all(
        any(feature = "genre-space", feature = "genre-moba"),
        not(target_arch = "wasm32")
    ))]
    bot_difficulty: u8,
    #[cfg(all(
        any(feature = "genre-space", feature = "genre-moba"),
        not(target_arch = "wasm32")
    ))]
    desired_bot_count: usize,
    #[cfg(all(
        any(feature = "genre-space", feature = "genre-moba"),
        not(target_arch = "wasm32")
    ))]
    bot_retry_at: Option<Instant>,
    #[cfg(all(
        any(feature = "genre-space", feature = "genre-moba"),
        not(target_arch = "wasm32")
    ))]
    next_bot_serial: u32,
}

impl Default for PopgunClient {
    fn default() -> Self {
        Self::new()
    }
}

impl PopgunClient {
    pub fn new() -> Self {
        Self {
            rules_name: DEFAULT_RULES_NAME.to_owned(),
            player_name: String::new(),
            status_text: "disconnected".to_owned(),
            session: None,
            #[cfg(feature = "genre-space")]
            space_map: None,
            #[cfg(feature = "genre-moba")]
            moba_map: None,
            #[cfg(not(target_arch = "wasm32"))]
            server_addr: None,
            orphan_leave_tx: None,
            entities: Vec::new(),
            latest_moba_hud: None,
            move_override: None,
            aim_override: None,
            fire_input: false,
            boost_input: false,
            drift_input: false,
            missile_input: false,
            missile_latched: false,
            space_shield_cmd_burst: 0,
            space_shield_cmd_ticks: 0,
            space_roll_rad: 0.0,
            space_missile_target: 0,
            space_nose_override: None,
            fps_input: None,
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            bots: Vec::new(),
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            bot_difficulty: 1,
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            desired_bot_count: 0,
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            bot_retry_at: None,
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            next_bot_serial: 0,
        }
    }

    pub fn set_rules_name(&mut self, name: &str) {
        let trimmed = name.trim();
        if !trimmed.is_empty() {
            self.rules_name = trimmed.to_owned();
        }
    }

    pub fn set_player_name(&mut self, name: &str) {
        self.player_name = name.trim().to_owned();
        if let Some(session) = &mut self.session
            && session.welcomed
            && !self.player_name.is_empty()
        {
            session.player_name = self.player_name.clone();
            session.send_control(&Control::SetPlayerName {
                name: self.player_name.clone(),
            });
        }
    }

    pub fn connect(&mut self, addr: &str) -> Result<(), String> {
        #[cfg(not(target_arch = "wasm32"))]
        {
            self.disconnect();
            self.orphan_leave_tx = None;
            let socket_addr = match resolve_server_addr(addr) {
                Ok(a) => a,
                Err(msg) => {
                    self.status_text = msg.clone();
                    return Err(msg);
                }
            };
            let session = match Session::connect(socket_addr, &self.rules_name, &self.player_name) {
                Ok(s) => s,
                Err(e) => {
                    let msg = format!("error: connect failed: {e}");
                    self.status_text = msg.clone();
                    return Err(msg);
                }
            };
            let display = addr.trim();
            self.server_addr = Some(socket_addr);
            self.session = Some(session);
            self.status_text = format!("connecting to {display}");
            Ok(())
        }
        #[cfg(target_arch = "wasm32")]
        {
            let _ = addr;
            self.disconnect();
            self.orphan_leave_tx = None;
            self.status_text =
                "error: direct UDP unsupported on wasm32; use popgun_client_connect_pump"
                    .to_owned();
            Err(self.status_text.clone())
        }
    }

    pub fn connect_pump(&mut self) -> Result<(), String> {
        self.disconnect();
        self.orphan_leave_tx = None;
        let session = match Session::connect_pump(&self.rules_name, &self.player_name) {
            Ok(s) => s,
            Err(e) => {
                let msg = format!("error: connect_pump failed: {e}");
                self.status_text = msg.clone();
                return Err(msg);
            }
        };
        self.session = Some(session);
        self.status_text = "handshaking".to_owned();
        Ok(())
    }

    pub fn push_packet(&mut self, channel: u8, data: &[u8]) -> Result<(), String> {
        let kind = match ChannelKind::try_from(channel) {
            Ok(k) => k,
            Err(e) => {
                self.status_text = format!("error: {e}");
                return Err(e);
            }
        };
        let Some(pump) = self.session.as_mut().and_then(|s| s.net.pump_mut()) else {
            let msg = "no active pump session".to_owned();
            self.status_text = format!("error: {msg}");
            return Err(msg);
        };
        if let Err(e) = pump.push_rx(kind, data) {
            self.status_text = format!("error: {e}");
            return Err(e);
        }
        Ok(())
    }

    /// Pops the next outbound packet from the active pump (or a pending
    /// `Control::Leave` queued during `disconnect`). Returns `0` when no
    /// packet is queued, a positive byte count on success, or `-needed_len`
    /// without consuming the packet if `out_buf` is too small.
    pub fn pop_packet(&mut self, out_channel: &mut u8, out_buf: &mut [u8]) -> i32 {
        if let Some(pump) = self.session.as_mut().and_then(|s| s.net.pump_mut()) {
            return pump.pop_tx(out_channel, out_buf);
        }
        if let Some(pkt) = self.orphan_leave_tx.as_ref() {
            if pkt.len() > out_buf.len() {
                return -(pkt.len() as i32);
            }
            if let Some(pkt) = self.orphan_leave_tx.take() {
                *out_channel = ChannelKind::ReliableOrdered as u8;
                out_buf[..pkt.len()].copy_from_slice(&pkt);
                return pkt.len() as i32;
            }
        }
        0
    }

    fn close_session(&mut self) {
        #[cfg(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        ))]
        let mut closing_bots = {
            self.bot_retry_at = None;
            std::mem::take(&mut self.bots)
        };
        let mut closing_session = self.session.take();
        let emit_orphan_leave = closing_session.as_ref().is_some_and(|session| {
            session.hello_sent && session.net.pump().is_some() && !session.net.is_disconnected()
        });
        {
            let mut sessions: Vec<&mut Session> = Vec::new();
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            for bot in &mut closing_bots {
                sessions.push(&mut bot.session);
            }
            if let Some(session) = closing_session.as_mut() {
                sessions.push(session);
            }
            Session::disconnect_many(&mut sessions);
        }
        if emit_orphan_leave {
            self.orphan_leave_tx = Some(protocol::encode(&Control::Leave));
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            self.server_addr = None;
        }
        self.entities.clear();
        self.latest_moba_hud = None;
        self.missile_input = false;
        self.missile_latched = false;
        self.space_shield_cmd_burst = 0;
        self.space_shield_cmd_ticks = 0;
        self.space_roll_rad = 0.0;
        self.space_missile_target = 0;
        self.space_nose_override = None;
    }

    pub fn disconnect(&mut self) {
        self.close_session();
        self.status_text = "disconnected".to_owned();
    }

    pub fn set_move_override_3d(&mut self, x: f32, y: f32, z: f32) {
        self.move_override = Some((x, y, z));
    }

    pub fn clear_move_override(&mut self) {
        self.move_override = None;
    }

    pub fn set_aim_override(&mut self, x: f32, y: f32) {
        self.aim_override = Some((x, y));
    }

    pub fn clear_aim_override(&mut self) {
        self.aim_override = None;
    }

    pub fn set_fire_input(&mut self, pressed: bool) {
        self.fire_input = pressed;
    }

    pub fn set_boost_input(&mut self, pressed: bool) {
        self.boost_input = pressed;
    }

    pub fn set_drift_input(&mut self, pressed: bool) {
        self.drift_input = pressed;
    }

    pub fn set_missile_input(&mut self, pressed: bool) {
        self.missile_input = pressed;
        if pressed {
            self.missile_latched = true;
        }
    }

    pub fn set_space_shield_cmd(&mut self, cmd: u8) {
        if cmd != 0 {
            self.space_shield_cmd_burst = cmd;
            self.space_shield_cmd_ticks = 5;
        }
    }

    pub fn set_space_roll(&mut self, roll_rad: f32) {
        self.space_roll_rad = if roll_rad.is_finite() { roll_rad } else { 0.0 };
    }

    pub fn set_space_missile_target(&mut self, owner_id: u32) {
        self.space_missile_target = owner_id;
    }

    pub fn set_space_nose(&mut self, oct_x: f32, oct_y: f32) {
        self.space_nose_override = if oct_x.is_finite() && oct_y.is_finite() {
            Some((oct_x, oct_y))
        } else {
            None
        };
    }

    pub(crate) fn encode_space_roll(roll_rad: f32) -> i8 {
        if !roll_rad.is_finite() {
            return 0;
        }
        ((roll_rad / std::f32::consts::PI) * 127.0)
            .round()
            .clamp(-127.0, 127.0) as i8
    }

    #[cfg(all(test, not(target_arch = "wasm32")))]
    pub(crate) fn drain_outbound_buttons(&mut self) -> u8 {
        Self::take_outbound_buttons(
            self.fire_input,
            self.boost_input,
            self.drift_input,
            self.missile_input,
            &mut self.missile_latched,
        )
    }

    pub(crate) fn take_outbound_buttons(
        fire_input: bool,
        boost_input: bool,
        drift_input: bool,
        missile_input: bool,
        missile_latched: &mut bool,
    ) -> u8 {
        let mut buttons = 0u8;
        if fire_input {
            buttons |= BTN_FIRE;
        }
        if boost_input {
            buttons |= BTN_BOOST;
        }
        if drift_input {
            buttons |= BTN_DRIFT;
        }
        if missile_input || std::mem::take(missile_latched) {
            buttons |= BTN_FIRE_MISSILE;
        }
        buttons
    }

    pub fn set_fps_input(&mut self, input: FpsControlInput) {
        self.fps_input = Some(input);
    }

    pub fn clear_fps_input(&mut self) {
        self.fps_input = None;
    }

    pub fn send_moba_command(&mut self, cmd_kind: u8, arg0: i32, arg1: i32, arg2: i32) -> bool {
        let Some(session) = &mut self.session else {
            return false;
        };
        if !session.welcomed {
            return false;
        }
        session.queue_moba_command(cmd_kind, arg0, arg1, arg2)
    }

    pub fn moba_hud(&self) -> Option<&PopgunMobaHud> {
        self.latest_moba_hud.as_ref()
    }

    pub fn rules_name(&self) -> &str {
        &self.rules_name
    }

    pub fn set_map_bytes(&mut self, bytes: &[u8]) -> u8 {
        #[cfg(not(any(feature = "genre-space", feature = "genre-moba")))]
        let _ = bytes;
        match self.rules_name.as_str() {
            #[cfg(feature = "genre-space")]
            "space" => {
                let Ok(text) = std::str::from_utf8(bytes) else {
                    return 1;
                };
                let Ok(map) = rules_space::SpaceMap::from_toml(text) else {
                    return 1;
                };
                if map.validate().is_err() {
                    return 1;
                }
                if let Some(session) = self.session.as_ref().filter(|s| s.welcomed)
                    && map.content_hash() != session.map_hash
                {
                    return 2;
                }
                self.space_map = Some(Arc::new(map));
                0
            }
            #[cfg(feature = "genre-moba")]
            "moba" => {
                let Ok(text) = std::str::from_utf8(bytes) else {
                    return 1;
                };
                let Ok(map) = rules_moba::MobaMap::from_toml(text) else {
                    return 1;
                };
                if let Some(session) = self.session.as_ref().filter(|s| s.welcomed)
                    && map.content_hash() != session.map_hash
                {
                    return 2;
                }
                self.moba_map = Some(Arc::new(map));
                0
            }
            _ => 1,
        }
    }

    #[cfg(feature = "genre-space")]
    pub fn space_map(&self) -> Option<&rules_space::SpaceMap> {
        self.space_map.as_deref()
    }

    pub fn game_config(&self) -> Option<&toml::Table> {
        self.session.as_ref().and_then(|s| s.game_config.as_ref())
    }

    pub fn space_ammo(&self) -> Option<(u8, u8)> {
        self.session.as_ref().and_then(|s| s.space_ammo)
    }

    pub fn configure_bots(&mut self, count: u32, difficulty: u8) {
        #[cfg(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        ))]
        {
            self.desired_bot_count = (count as usize).min(MAX_LOCAL_BOTS);
            self.bot_difficulty = difficulty;
            self.reconcile_bots();
        }
        #[cfg(not(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        )))]
        {
            let _ = (count, difficulty, MAX_LOCAL_BOTS);
        }
    }

    pub fn bot_count(&self) -> u32 {
        #[cfg(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        ))]
        {
            self.bots.len() as u32
        }
        #[cfg(not(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        )))]
        {
            0
        }
    }

    #[cfg(all(
        any(feature = "genre-space", feature = "genre-moba"),
        not(target_arch = "wasm32")
    ))]
    fn reconcile_bots(&mut self) {
        let Some(addr) = self.server_addr else {
            return;
        };
        let supports_bots = match self.rules_name.as_str() {
            #[cfg(feature = "genre-space")]
            "space" => true,
            #[cfg(feature = "genre-moba")]
            "moba" => true,
            _ => false,
        };
        if !supports_bots {
            return;
        }
        if self.bots.len() > self.desired_bot_count {
            let mut removed: Vec<_> = self.bots.drain(self.desired_bot_count..).collect();
            let mut sessions: Vec<&mut Session> =
                removed.iter_mut().map(|bot| &mut bot.session).collect();
            Session::disconnect_many(&mut sessions);
        }
        if let Some(retry_at) = self.bot_retry_at {
            if Instant::now() < retry_at {
                return;
            }
            self.bot_retry_at = None;
        }
        while self.bots.len() < self.desired_bot_count {
            self.next_bot_serial = self.next_bot_serial.wrapping_add(1).max(1);
            let serial = self.next_bot_serial;
            let bot_index = self.bots.len();
            let slot = bot_index as u32 + 1;
            let name = format!("BOT-{slot:02}-{serial}");
            let brain = match self.rules_name.as_str() {
                #[cfg(feature = "genre-space")]
                "space" => BotBrain::Space(Box::new(SpaceBotAi::new(serial))),
                #[cfg(feature = "genre-moba")]
                "moba" => BotBrain::Moba(MobaBotAi::new(bot_index)),
                _ => break,
            };
            match Session::connect(addr, &self.rules_name, &name) {
                Ok(session) => self.bots.push(LocalBot {
                    session,
                    brain,
                    #[cfg(feature = "genre-moba")]
                    entities: Vec::new(),
                }),
                Err(_) => {
                    self.bot_retry_at = Some(Instant::now() + BOT_RETRY_COOLDOWN);
                    break;
                }
            }
        }
    }

    pub fn poll(&mut self, dt_secs: f64) {
        if !dt_secs.is_finite() || dt_secs < 0.0 {
            return;
        }
        let clamped_dt = dt_secs.min(MAX_DT_SECS);

        let mut drop_session = false;
        if let Some(session) = &mut self.session {
            let net_res = session.net.update(dt_secs);
            session.handle_controls();
            #[cfg(feature = "genre-space")]
            if session.welcomed
                && self
                    .space_map
                    .as_ref()
                    .is_some_and(|m| m.content_hash() != session.map_hash)
            {
                self.space_map = None;
            }
            #[cfg(feature = "genre-moba")]
            if session.welcomed
                && self
                    .moba_map
                    .as_ref()
                    .is_some_and(|m| m.content_hash() != session.map_hash)
            {
                self.moba_map = None;
            }
            if let Some(reason) = session.rejected.take() {
                self.status_text = format!("rejected: {reason}");
                drop_session = true;
            } else if let Err(err) = net_res {
                self.status_text = format!("net error: {err}");
                drop_session = true;
            } else if session.net.is_disconnected() {
                self.status_text = if session.welcomed {
                    "disconnected".to_owned()
                } else {
                    "connection timed out".to_owned()
                };
                drop_session = true;
            } else {
                if session.net.is_connected() && !session.hello_sent {
                    session.send_hello();
                    session.hello_sent = true;
                    self.status_text = "handshake".to_owned();
                }

                if let Some(hud) = session.latest_moba_hud() {
                    self.latest_moba_hud = Some(*hud);
                }

                let (latest, received) = session.drain_latest_snapshot();
                session.telemetry.record_snapshots(received);

                if let Some(snap) = latest {
                    self.entities.clear();
                    for ent in &snap.entities {
                        if let Some(decoded) = session.codec.decode_entity(ent.id, &ent.data) {
                            self.entities.push(decoded);
                        }
                    }
                }

                if session.welcomed {
                    if let Some(pid) = session.player_id {
                        self.status_text = format!("connected (player #{pid})");
                    }
                    session.maybe_send_pump_ping();
                    let step_dt = 1.0 / f64::from(session.tick_hz.max(1));
                    session.send_accumulator += clamped_dt;
                    if session.send_accumulator >= step_dt {
                        session.send_accumulator %= step_dt;
                        if session.codec.is_fps() {
                            if let Some(fps) = self.fps_input {
                                session.send_fps_input(fps);
                            }
                        } else {
                            let (mx, my, mz) = self.move_override.unwrap_or((0.0, 0.0, 0.0));
                            let (ax, ay) = self.aim_override.unwrap_or((0.0, 0.0));
                            let (aim_oct_x, aim_oct_y) =
                                carrier_aim_oct(self.aim_override, session.codec.name() == "space");
                            let buttons = Self::take_outbound_buttons(
                                self.fire_input,
                                self.boost_input,
                                self.drift_input,
                                self.missile_input,
                                &mut self.missile_latched,
                            );
                            let (
                                space_shield_cmd,
                                space_roll,
                                space_missile_target,
                                space_nose_oct_x,
                                space_nose_oct_y,
                            ) = if session.codec.name() == "space" {
                                let cmd = if self.space_shield_cmd_ticks > 0 {
                                    self.space_shield_cmd_ticks -= 1;
                                    let c = self.space_shield_cmd_burst;
                                    if self.space_shield_cmd_ticks == 0 {
                                        self.space_shield_cmd_burst = 0;
                                    }
                                    c
                                } else {
                                    0
                                };
                                let (nx, ny) = carrier_aim_oct(self.space_nose_override, true);
                                (
                                    cmd,
                                    Self::encode_space_roll(self.space_roll_rad),
                                    self.space_missile_target,
                                    nx,
                                    ny,
                                )
                            } else {
                                self.space_shield_cmd_burst = 0;
                                self.space_shield_cmd_ticks = 0;
                                (0, 0, 0, 0, 0)
                            };
                            let input = BasicInput {
                                move_x: axis_to_i8(mx),
                                move_y: axis_to_i8(mz),
                                aim_x: axis_to_i8(ax),
                                aim_y: axis_to_i8(ay),
                                buttons,
                                aim_oct_x,
                                aim_oct_y,
                                space_shield_cmd,
                                space_roll,
                                space_missile_target,
                                space_nose_oct_x,
                                space_nose_oct_y,
                            };
                            session.send_basic_input(input, axis_to_i8(my));
                        }
                    }
                }

                let stats = session.net.link_metrics();
                session.telemetry.sample(dt_secs, stats);
                session.net.flush();
            }
        }

        if drop_session {
            self.close_session();
        } else {
            #[cfg(all(
                any(feature = "genre-space", feature = "genre-moba"),
                not(target_arch = "wasm32")
            ))]
            {
                let mut pruned = Vec::new();
                let mut i = 0;
                while i < self.bots.len() {
                    let bot = &mut self.bots[i];
                    let should_prune = if bot.session.net.update(clamped_dt).is_err()
                        || bot.session.net.is_disconnected()
                    {
                        true
                    } else {
                        if bot.session.net.is_connected() && !bot.session.hello_sent {
                            bot.session.send_hello();
                            bot.session.hello_sent = true;
                        }
                        bot.session.handle_controls();
                        bot.session.rejected.is_some()
                    };
                    if should_prune {
                        pruned.push(self.bots.remove(i));
                    } else {
                        i += 1;
                    }
                }
                if !pruned.is_empty() {
                    let mut sessions: Vec<&mut Session> =
                        pruned.iter_mut().map(|bot| &mut bot.session).collect();
                    Session::disconnect_many(&mut sessions);
                    self.bot_retry_at = Some(Instant::now() + BOT_RETRY_COOLDOWN);
                }
                if self.is_connected() && self.bots.len() != self.desired_bot_count {
                    self.reconcile_bots();
                }
                #[cfg(feature = "genre-space")]
                let difficulty = BotDifficulty::from_u8(self.bot_difficulty);
                #[cfg(feature = "genre-space")]
                let own_player_id = self.session.as_ref().and_then(|s| s.player_id);
                #[cfg(feature = "genre-space")]
                let snapshot_tick = self.session.as_ref().map_or(0, |s| s.last_snapshot_tick);
                #[cfg(feature = "genre-space")]
                let world_snapshot = &self.entities;
                for bot in &mut self.bots {
                    let (latest, _) = bot.session.drain_latest_snapshot();
                    #[cfg(feature = "genre-moba")]
                    if matches!(bot.brain, BotBrain::Moba(_))
                        && let Some(snap) = latest
                    {
                        bot.entities.clear();
                        for ent in &snap.entities {
                            if let Some(decoded) =
                                bot.session.codec.decode_entity(ent.id, &ent.data)
                            {
                                bot.entities.push(decoded);
                            }
                        }
                    }
                    #[cfg(not(feature = "genre-moba"))]
                    let _ = latest;

                    if bot.session.welcomed {
                        #[cfg(feature = "genre-space")]
                        let bot_map = if matches!(bot.brain, BotBrain::Space(_)) {
                            let Some(map) = self
                                .space_map
                                .as_deref()
                                .filter(|m| m.content_hash() == bot.session.map_hash)
                            else {
                                bot.session.net.flush();
                                continue;
                            };
                            Some(map)
                        } else {
                            None
                        };
                        #[cfg(feature = "genre-moba")]
                        let bot_moba_map = if matches!(bot.brain, BotBrain::Moba(_)) {
                            let Some(map) = self
                                .moba_map
                                .as_deref()
                                .filter(|m| m.content_hash() == bot.session.map_hash)
                            else {
                                bot.session.net.flush();
                                continue;
                            };
                            Some(map)
                        } else {
                            None
                        };
                        #[cfg(feature = "genre-space")]
                        if let BotBrain::Space(ai) = &mut bot.brain {
                            ai.sync_server_state(
                                bot.session.space_ammo,
                                bot.session.game_config.as_ref(),
                            );
                        }
                        let step_dt = 1.0 / f64::from(bot.session.tick_hz.max(1));
                        bot.session.send_accumulator += clamped_dt;
                        let mut steps = 0u32;
                        while bot.session.send_accumulator >= step_dt && steps < 4 {
                            bot.session.send_accumulator -= step_dt;
                            steps += 1;
                            match &mut bot.brain {
                                #[cfg(feature = "genre-space")]
                                BotBrain::Space(ai) => {
                                    if let Some(map) = bot_map {
                                        let owner = bot.session.player_id.unwrap_or(0);
                                        let (input, vertical) = ai.step(
                                            step_dt as f32,
                                            owner,
                                            own_player_id,
                                            difficulty,
                                            snapshot_tick,
                                            bot.session.tick_hz,
                                            bot.session.tick,
                                            world_snapshot,
                                            map,
                                        );
                                        bot.session.send_basic_input(input, vertical);
                                    }
                                }
                                #[cfg(feature = "genre-moba")]
                                BotBrain::Moba(ai) => {
                                    if let Some(map) = bot_moba_map {
                                        ai.step(
                                            step_dt as f32,
                                            &mut bot.session,
                                            &bot.entities,
                                            self.bot_difficulty,
                                            map,
                                        );
                                        bot.session.send_basic_input(BasicInput::default(), 0);
                                    }
                                }
                            }
                        }
                        if bot.session.send_accumulator >= step_dt {
                            bot.session.send_accumulator %= step_dt;
                        }
                    }
                    bot.session.net.flush();
                }
            }
        }
    }

    pub fn is_connected(&self) -> bool {
        self.session.as_ref().is_some_and(|s| s.welcomed)
    }

    pub fn is_connecting(&self) -> bool {
        self.session.as_ref().is_some_and(|s| !s.welcomed)
    }

    pub fn player_id(&self) -> u32 {
        self.session.as_ref().and_then(|s| s.player_id).unwrap_or(0)
    }

    pub fn snapshot_tick(&self) -> u32 {
        self.session.as_ref().map_or(0, |s| s.last_snapshot_tick)
    }

    pub fn status_text(&self) -> &str {
        &self.status_text
    }

    pub fn map_name(&self) -> &str {
        self.session.as_ref().map_or("", |s| s.map_name.as_str())
    }

    pub fn map_hash(&self) -> u64 {
        self.session.as_ref().map_or(0, |s| s.map_hash)
    }

    pub fn map_epoch(&self) -> u16 {
        self.session.as_ref().map_or(0, |s| s.map_epoch)
    }

    pub fn map_file(&self) -> Option<&MapFile> {
        self.session.as_ref().and_then(|s| s.map_file.as_ref())
    }

    pub fn entities(&self) -> &[DecodedEntity] {
        &self.entities
    }

    pub fn is_local_bot_owner(&self, owner: u32) -> bool {
        #[cfg(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        ))]
        {
            self.bots.iter().any(|b| b.session.player_id == Some(owner))
        }
        #[cfg(not(all(
            any(feature = "genre-space", feature = "genre-moba"),
            not(target_arch = "wasm32")
        )))]
        {
            let _ = owner;
            false
        }
    }

    pub fn net_stats(&self) -> NetStatsSnapshot {
        let Some(session) = &self.session else {
            return NetStatsSnapshot::default();
        };
        NetStatsSnapshot {
            rtt_ms: session.telemetry.rtt_ms,
            packet_loss: session.telemetry.packet_loss,
            rx_kbps: session.telemetry.kb_in_per_sec,
            tx_kbps: session.telemetry.kb_out_per_sec,
            snapshot_hz: session.telemetry.snapshots_per_sec,
            input_hz: session.telemetry.inputs_per_sec,
            snapshot_tick: session.last_snapshot_tick,
            server_tick_hz: session.tick_hz,
            connected: session.welcomed,
            connecting: !session.welcomed,
        }
    }
}

impl Drop for PopgunClient {
    fn drop(&mut self) {
        self.disconnect();
    }
}

#[cfg(all(test, feature = "genre-moba"))]
mod tests {
    use super::*;
    use protocol::RejectReason;

    #[test]
    fn reject_status_persists_after_poll_and_same_tick_disconnect() {
        let mut client = PopgunClient::new();
        client.set_rules_name("moba");
        client.connect_pump().expect("connect_pump");
        client.poll(0.016);
        assert!(client.is_connecting());

        let reject = protocol::encode(&Control::Reject {
            reason: RejectReason::RulesMismatch,
        });
        client
            .push_packet(ChannelKind::ReliableOrdered as u8, &reject)
            .expect("push reject");
        // Simulate server closing the transport in the same packet batch as Reject.
        client.session.as_mut().expect("session").net.disconnect();

        client.poll(0.016);
        assert!(!client.is_connected());
        assert!(!client.is_connecting());
        assert_eq!(client.status_text(), "rejected: RulesMismatch");

        // Status must survive subsequent idle polls.
        client.poll(0.016);
        client.poll(0.016);
        assert!(!client.is_connected());
        assert!(!client.is_connecting());
        assert_eq!(client.status_text(), "rejected: RulesMismatch");
    }

    #[test]
    fn explicit_disconnect_resets_status_text() {
        let mut client = PopgunClient::new();
        client.set_rules_name("moba");
        client.connect_pump().expect("connect_pump");
        client.poll(0.016);

        let reject = protocol::encode(&Control::Reject {
            reason: RejectReason::RulesMismatch,
        });
        client
            .push_packet(ChannelKind::ReliableOrdered as u8, &reject)
            .expect("push reject");
        client.poll(0.016);
        assert_eq!(client.status_text(), "rejected: RulesMismatch");

        client.disconnect();
        assert!(!client.is_connected());
        assert!(!client.is_connecting());
        assert_eq!(client.status_text(), "disconnected");
    }

    #[test]
    fn disconnect_before_welcome_reports_connection_timed_out() {
        let mut client = PopgunClient::new();
        client.set_rules_name("moba");
        client.connect_pump().expect("connect_pump");
        client.poll(0.016);

        client.session.as_mut().expect("session").net.disconnect();
        client.poll(0.016);

        assert!(!client.is_connected());
        assert!(!client.is_connecting());
        assert_eq!(client.status_text(), "connection timed out");

        client.poll(0.016);
        assert_eq!(client.status_text(), "connection timed out");
    }
}
