#[cfg(not(target_arch = "wasm32"))]
use std::net::SocketAddr;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
use std::time::{Duration, Instant};

#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
use crate::bot_ai::SpaceBotAi;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
use crate::bot_steering::BotDifficulty;
use crate::genre::{
    BTN_BOOST, BTN_DRIFT, BTN_FIRE, BTN_FIRE_MISSILE, BasicInput, DecodedEntity, FpsControlInput,
};
#[cfg(not(target_arch = "wasm32"))]
use crate::session::resolve_server_addr;
use crate::session::{ChannelKind, DEFAULT_RULES_NAME, NetStatsSnapshot, Session, axis_to_i8};
use protocol::Control;

const MAX_LOCAL_BOTS: usize = 24;
const MAX_DT_SECS: f64 = 0.25;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
const BOT_RETRY_COOLDOWN: Duration = Duration::from_secs(2);

#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
struct LocalBot {
    session: Session,
    ai: SpaceBotAi,
}

pub struct PopgunClient {
    rules_name: String,
    player_name: String,
    status_text: String,
    session: Option<Session>,
    #[cfg(not(target_arch = "wasm32"))]
    server_addr: Option<SocketAddr>,
    orphan_leave_tx: Option<Vec<u8>>,
    entities: Vec<DecodedEntity>,
    move_override: Option<(f32, f32, f32)>,
    aim_override: Option<(f32, f32)>,
    fire_input: bool,
    boost_input: bool,
    drift_input: bool,
    missile_input: bool,
    missile_latched: bool,
    fps_input: Option<FpsControlInput>,
    #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
    bots: Vec<LocalBot>,
    #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
    bot_difficulty: BotDifficulty,
    #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
    desired_bot_count: usize,
    #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
    bot_retry_at: Option<Instant>,
    #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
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
            #[cfg(not(target_arch = "wasm32"))]
            server_addr: None,
            orphan_leave_tx: None,
            entities: Vec::new(),
            move_override: None,
            aim_override: None,
            fire_input: false,
            boost_input: false,
            drift_input: false,
            missile_input: false,
            missile_latched: false,
            fps_input: None,
            #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
            bots: Vec::new(),
            #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
            bot_difficulty: BotDifficulty::Normal,
            #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
            desired_bot_count: 0,
            #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
            bot_retry_at: None,
            #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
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

    pub fn disconnect(&mut self) {
        #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
        {
            for mut bot in self.bots.drain(..) {
                bot.session.disconnect();
            }
            self.bot_retry_at = None;
        }
        if let Some(mut session) = self.session.take() {
            let emit_orphan_leave = session.hello_sent
                && session.net.pump().is_some()
                && !session.net.is_disconnected();
            session.disconnect();
            if emit_orphan_leave {
                self.orphan_leave_tx = Some(protocol::encode(&Control::Leave));
            }
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            self.server_addr = None;
        }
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

    pub fn configure_bots(&mut self, count: u32, difficulty: u8) {
        #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
        {
            self.desired_bot_count = (count as usize).min(MAX_LOCAL_BOTS);
            self.bot_difficulty = BotDifficulty::from_u8(difficulty);
            self.reconcile_bots();
        }
        #[cfg(not(all(feature = "genre-space", not(target_arch = "wasm32"))))]
        {
            let _ = (count, difficulty, MAX_LOCAL_BOTS);
        }
    }

    pub fn bot_count(&self) -> u32 {
        #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
        {
            self.bots.len() as u32
        }
        #[cfg(not(all(feature = "genre-space", not(target_arch = "wasm32"))))]
        {
            0
        }
    }

    #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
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

    pub fn poll(&mut self, dt_secs: f64) {
        if !dt_secs.is_finite() || dt_secs < 0.0 {
            return;
        }
        let clamped_dt = dt_secs.min(MAX_DT_SECS);

        let mut drop_session = false;
        if let Some(session) = &mut self.session {
            if let Err(err) = session.net.update(dt_secs) {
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

                    let stats = session.net.link_metrics();
                    session.telemetry.sample(dt_secs, stats);
                    session.net.flush();
                }
            }
        }

        if drop_session {
            self.disconnect();
        } else {
            #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
            {
                let mut pruned_any = false;
                self.bots.retain_mut(|bot| {
                    if bot.session.net.update(clamped_dt).is_err()
                        || bot.session.net.is_disconnected()
                    {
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
                        bot.ai.sync_map(&bot.session.map_name, bot.session.map_hash);
                        let step_dt = 1.0 / f64::from(bot.session.tick_hz.max(1));
                        bot.session.send_accumulator += clamped_dt;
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

    pub fn entities(&self) -> &[DecodedEntity] {
        &self.entities
    }

    pub fn is_local_bot_owner(&self, owner: u32) -> bool {
        #[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
        {
            self.bots.iter().any(|b| b.session.player_id == Some(owner))
        }
        #[cfg(not(all(feature = "genre-space", not(target_arch = "wasm32"))))]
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
