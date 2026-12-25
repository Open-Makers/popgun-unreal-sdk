use std::net::SocketAddr;
use std::time::{Duration, Instant};

#[cfg(feature = "genre-space")]
use crate::bot_ai::SpaceBotAi;
#[cfg(feature = "genre-space")]
use crate::bot_steering::BotDifficulty;
use crate::genre::{
    BTN_BOOST, BTN_DRIFT, BTN_FIRE, BTN_FIRE_MISSILE, BasicInput, DecodedEntity, FpsControlInput,
};
use crate::session::{
    DEFAULT_RULES_NAME, NetStatsSnapshot, Session, axis_to_i8, resolve_server_addr,
};
use protocol::Control;

const MAX_LOCAL_BOTS: usize = 24;
const MAX_DT_SECS: f64 = 0.25;
#[cfg(feature = "genre-space")]
const BOT_RETRY_COOLDOWN: Duration = Duration::from_secs(2);

#[cfg(feature = "genre-space")]
struct LocalBot {
    session: Session,
    ai: SpaceBotAi,
}

pub struct PopgunClient {
    rules_name: String,
    player_name: String,
    status_text: String,
    session: Option<Session>,
    server_addr: Option<SocketAddr>,
    entities: Vec<DecodedEntity>,
    move_override: Option<(f32, f32, f32)>,
    aim_override: Option<(f32, f32)>,
    fire_input: bool,
    boost_input: bool,
    drift_input: bool,
    missile_input: bool,
    missile_latched: bool,
    fps_input: Option<FpsControlInput>,
    #[cfg(feature = "genre-space")]
    bots: Vec<LocalBot>,
    #[cfg(feature = "genre-space")]
    bot_difficulty: BotDifficulty,
    #[cfg(feature = "genre-space")]
    desired_bot_count: usize,
    #[cfg(feature = "genre-space")]
    bot_retry_at: Option<Instant>,
    #[cfg(feature = "genre-space")]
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
            server_addr: None,
            entities: Vec::new(),
            move_override: None,
            aim_override: None,
            fire_input: false,
            boost_input: false,
            drift_input: false,
            missile_input: false,
            missile_latched: false,
            fps_input: None,
            #[cfg(feature = "genre-space")]
            bots: Vec::new(),
            #[cfg(feature = "genre-space")]
            bot_difficulty: BotDifficulty::Normal,
            #[cfg(feature = "genre-space")]
            desired_bot_count: 0,
            #[cfg(feature = "genre-space")]
            bot_retry_at: None,
            #[cfg(feature = "genre-space")]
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
        self.disconnect();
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

    pub fn disconnect(&mut self) {
        #[cfg(feature = "genre-space")]
        {
            for mut bot in self.bots.drain(..) {
                bot.session.disconnect();
            }
            self.bot_retry_at = None;
        }
        if let Some(mut session) = self.session.take() {
            session.disconnect();
        }
        self.server_addr = None;
        self.entities.clear();
        self.missile_input = false;
        self.missile_latched = false;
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

    #[cfg(test)]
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

    pub fn configure_bots(&mut self, count: u32, difficulty: u8) {
        #[cfg(feature = "genre-space")]
        {
            self.desired_bot_count = (count as usize).min(MAX_LOCAL_BOTS);
            self.bot_difficulty = BotDifficulty::from_u8(difficulty);
            self.reconcile_bots();
        }
        #[cfg(not(feature = "genre-space"))]
        {
            let _ = (count, difficulty, MAX_LOCAL_BOTS);
        }
    }

    pub fn bot_count(&self) -> u32 {
        #[cfg(feature = "genre-space")]
        {
            self.bots.len() as u32
        }
        #[cfg(not(feature = "genre-space"))]
        {
            0
        }
    }

    #[cfg(feature = "genre-space")]
    fn reconcile_bots(&mut self) {
        let Some(addr) = self.server_addr else {
            return;
        };
        if self.rules_name != "space" {
            return;
        }
        while self.bots.len() > self.desired_bot_count {
            if let Some(mut bot) = self.bots.pop() {
                bot.session.disconnect();
            }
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
            let slot = self.bots.len() as u32 + 1;
            let name = format!("BOT-{slot:02}-{serial}");
            match Session::connect(addr, &self.rules_name, &name) {
                Ok(session) => self.bots.push(LocalBot {
                    session,
                    ai: SpaceBotAi::new(serial),
                }),
                Err(_) => {
                    self.bot_retry_at = Some(Instant::now() + BOT_RETRY_COOLDOWN);
                    break;
                }
            }
        }
    }

    pub fn poll(&mut self, raw_dt: f64) {
        if !raw_dt.is_finite() || raw_dt < 0.0 {
            return;
        }
        let dt_secs = raw_dt.min(MAX_DT_SECS);
        let dt = Duration::from_secs_f64(dt_secs);

        let mut drop_session = false;
        if let Some(session) = &mut self.session {
            if let Err(err) = session.net.update(dt) {
                self.status_text = format!("net error: {err}");
                drop_session = true;
            } else if session.net.is_disconnected() {
                self.status_text = "disconnected".to_owned();
                drop_session = true;
            } else {
                if session.net.is_connected() && !session.hello_sent {
                    session.send_hello();
                    session.hello_sent = true;
                    self.status_text = "handshake".to_owned();
                }

                session.handle_controls();
                if let Some(reason) = session.rejected.take() {
                    self.status_text = format!("rejected: {reason}");
                    drop_session = true;
                } else {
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
                        let step_dt = 1.0 / f64::from(session.tick_hz.max(1));
                        session.send_accumulator += dt_secs;
                        if session.send_accumulator >= step_dt {
                            session.send_accumulator %= step_dt;
                            if session.codec.is_fps() {
                                if let Some(fps) = self.fps_input {
                                    session.send_fps_input(fps);
                                }
                            } else {
                                let (mx, my, mz) = self.move_override.unwrap_or((0.0, 0.0, 0.0));
                                let (ax, ay) = self.aim_override.unwrap_or((0.0, 0.0));
                                let buttons = Self::take_outbound_buttons(
                                    self.fire_input,
                                    self.boost_input,
                                    self.drift_input,
                                    self.missile_input,
                                    &mut self.missile_latched,
                                );
                                let input = BasicInput {
                                    move_x: axis_to_i8(mx),
                                    move_y: axis_to_i8(mz),
                                    aim_x: axis_to_i8(ax),
                                    aim_y: axis_to_i8(ay),
                                    buttons,
                                };
                                session.send_basic_input(input, axis_to_i8(my));
                            }
                        }
                    }

                    let stats = session.net.link_stats();
                    session.telemetry.sample(Instant::now(), stats);
                    let _ = session.net.flush();
                }
            }
        }

        if drop_session {
            self.disconnect();
        } else {
            #[cfg(feature = "genre-space")]
            {
                let mut pruned_any = false;
                self.bots.retain_mut(|bot| {
                    if bot.session.net.update(dt).is_err() || bot.session.net.is_disconnected() {
                        bot.session.disconnect();
                        pruned_any = true;
                        return false;
                    }
                    if bot.session.net.is_connected() && !bot.session.hello_sent {
                        bot.session.send_hello();
                        bot.session.hello_sent = true;
                    }
                    bot.session.handle_controls();
                    if bot.session.rejected.is_some() {
                        bot.session.disconnect();
                        pruned_any = true;
                        return false;
                    }
                    true
                });
                if pruned_any {
                    self.bot_retry_at = Some(Instant::now() + BOT_RETRY_COOLDOWN);
                }
                if self.is_connected() && self.bots.len() != self.desired_bot_count {
                    self.reconcile_bots();
                }
                let difficulty = self.bot_difficulty;
                let own_player_id = self.session.as_ref().and_then(|s| s.player_id);
                let snapshot_tick = self.session.as_ref().map_or(0, |s| s.last_snapshot_tick);
                let world_snapshot = &self.entities;
                for bot in &mut self.bots {
                    let _ = bot.session.drain_latest_snapshot();
                    if bot.session.welcomed {
                        let step_dt = 1.0 / f64::from(bot.session.tick_hz.max(1));
                        bot.session.send_accumulator += dt_secs;
                        let mut steps = 0u32;
                        while bot.session.send_accumulator >= step_dt && steps < 4 {
                            bot.session.send_accumulator -= step_dt;
                            steps += 1;
                            let owner = bot.session.player_id.unwrap_or(0);
                            let (input, vertical) = bot.ai.step(
                                step_dt as f32,
                                owner,
                                own_player_id,
                                difficulty,
                                snapshot_tick,
                                bot.session.tick_hz,
                                bot.session.tick,
                                world_snapshot,
                            );
                            bot.session.send_basic_input(input, vertical);
                        }
                        if bot.session.send_accumulator >= step_dt {
                            bot.session.send_accumulator %= step_dt;
                        }
                    }
                    let _ = bot.session.net.flush();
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

    pub fn entities(&self) -> &[DecodedEntity] {
        &self.entities
    }

    pub fn is_local_bot_owner(&self, owner: u32) -> bool {
        #[cfg(feature = "genre-space")]
        {
            self.bots.iter().any(|b| b.session.player_id == Some(owner))
        }
        #[cfg(not(feature = "genre-space"))]
        {
            let _ = owner;
            false
        }
    }

    pub fn net_stats(&self) -> NetStatsSnapshot {
        let Some(session) = &self.session else {
            return NetStatsSnapshot::default();
        };
        let link = session.net.link_stats();
        NetStatsSnapshot {
            rtt_ms: link.rtt.as_secs_f64() * 1000.0,
            packet_loss: link.packet_loss,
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
