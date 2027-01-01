use std::collections::VecDeque;
#[cfg(not(target_arch = "wasm32"))]
use std::net::{SocketAddr, ToSocketAddrs};
#[cfg(not(target_arch = "wasm32"))]
use std::sync::atomic::{AtomicU64, Ordering};
#[cfg(not(target_arch = "wasm32"))]
use std::time::{Duration, Instant};

use crate::abi::PopgunMobaHud;
use crate::genre::{BasicInput, FpsControlInput, GenreCodec, InputBuffer, lookup_genre};
#[cfg(not(target_arch = "wasm32"))]
use net::{Channel, DEV_PRIVATE_KEY, DEV_PROTOCOL_ID, LinkStats, NetClient};
use protocol::{CORE_VERSION, Control, FullSnapshot, Hello, MapFile, Tick};

pub(crate) const DEFAULT_RULES_NAME: &str = "space";
#[cfg(not(target_arch = "wasm32"))]
const DEFAULT_PORT: u16 = 7777;
#[cfg(not(target_arch = "wasm32"))]
const LEAVE_GRACE: Duration = Duration::from_millis(300);
#[cfg(not(target_arch = "wasm32"))]
const LEAVE_PUMP_STEP: Duration = Duration::from_millis(10);
const TELEMETRY_WINDOW_SECS: f64 = 0.5;
const TELEMETRY_EMA_ALPHA: f64 = 0.35;

/// Shared wire/FFI channel contract for native and WASM/WebTransport hosts:
/// `0 = ReliableOrdered`, `1 = Unreliable`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub(crate) enum ChannelKind {
    ReliableOrdered = 0,
    Unreliable = 1,
}

impl TryFrom<u8> for ChannelKind {
    type Error = String;

    fn try_from(value: u8) -> Result<Self, Self::Error> {
        match value {
            0 => Ok(Self::ReliableOrdered),
            1 => Ok(Self::Unreliable),
            other => Err(format!("invalid channel id: {other}")),
        }
    }
}

#[cfg(not(target_arch = "wasm32"))]
impl From<ChannelKind> for Channel {
    fn from(kind: ChannelKind) -> Self {
        match kind {
            ChannelKind::ReliableOrdered => Self::ReliableOrdered,
            ChannelKind::Unreliable => Self::Unreliable,
        }
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub(crate) struct LinkMetrics {
    pub rtt_secs: f32,
    pub packet_loss: f32,
    pub bytes_sent: u64,
    pub bytes_received: u64,
}

#[cfg(not(target_arch = "wasm32"))]
impl From<LinkStats> for LinkMetrics {
    fn from(stats: LinkStats) -> Self {
        Self {
            rtt_secs: stats.rtt.as_secs_f32(),
            packet_loss: stats.packet_loss as f32,
            bytes_sent: stats.bytes_sent,
            bytes_received: stats.bytes_received,
        }
    }
}

const MAX_QUEUE_LEN: usize = 256;
const MAX_PACKET_BYTES: usize = 1 << 20;
const PING_INTERVAL_SECS: f64 = 1.0;

pub(crate) struct PacketPump {
    rx_reliable: VecDeque<Vec<u8>>,
    rx_unreliable: VecDeque<Vec<u8>>,
    tx_reliable: VecDeque<Vec<u8>>,
    tx_unreliable: VecDeque<Vec<u8>>,
    connected: bool,
    disconnected: bool,
    clock_secs: f64,
    next_ping_at_secs: f64,
    rtt_secs: f32,
    bytes_sent: u64,
    bytes_received: u64,
}

impl PacketPump {
    pub(crate) fn new() -> Self {
        Self {
            rx_reliable: VecDeque::new(),
            rx_unreliable: VecDeque::new(),
            tx_reliable: VecDeque::new(),
            tx_unreliable: VecDeque::new(),
            connected: true,
            disconnected: false,
            clock_secs: 0.0,
            next_ping_at_secs: PING_INTERVAL_SECS,
            rtt_secs: 0.0,
            bytes_sent: 0,
            bytes_received: 0,
        }
    }

    pub(crate) fn push_rx(&mut self, channel: ChannelKind, data: &[u8]) -> Result<(), String> {
        if self.disconnected {
            return Err("pump is disconnected".into());
        }
        if data.is_empty() {
            return Err("empty packet".into());
        }
        if data.len() > MAX_PACKET_BYTES {
            if channel == ChannelKind::ReliableOrdered {
                self.disconnected = true;
            }
            return Err(format!("packet exceeds max size ({} bytes)", data.len()));
        }
        self.bytes_received = self.bytes_received.saturating_add(data.len() as u64);
        match channel {
            ChannelKind::ReliableOrdered => {
                if self.rx_reliable.len() >= MAX_QUEUE_LEN {
                    self.disconnected = true;
                    return Err("reliable rx queue overflow".into());
                }
                self.rx_reliable.push_back(data.to_vec());
            }
            ChannelKind::Unreliable => {
                // Drop oldest unreliable frame so the newest snapshot wins under backpressure.
                if self.rx_unreliable.len() >= MAX_QUEUE_LEN {
                    self.rx_unreliable.pop_front();
                }
                self.rx_unreliable.push_back(data.to_vec());
            }
        }
        Ok(())
    }

    pub(crate) fn queue_tx(&mut self, channel: ChannelKind, bytes: Vec<u8>) {
        if self.disconnected {
            return;
        }
        match channel {
            ChannelKind::ReliableOrdered => {
                if self.tx_reliable.len() >= MAX_QUEUE_LEN {
                    self.disconnected = true;
                } else {
                    self.tx_reliable.push_back(bytes);
                }
            }
            ChannelKind::Unreliable => {
                if self.tx_unreliable.len() >= MAX_QUEUE_LEN {
                    self.tx_unreliable.pop_front();
                }
                self.tx_unreliable.push_back(bytes);
            }
        }
    }

    pub(crate) fn pop_tx(&mut self, out_channel: &mut u8, out_buf: &mut [u8]) -> i32 {
        // Reliable control frames take priority over unreliable inputs.
        let (channel, front_len) = if let Some(front) = self.tx_reliable.front() {
            (ChannelKind::ReliableOrdered, front.len())
        } else if let Some(front) = self.tx_unreliable.front() {
            (ChannelKind::Unreliable, front.len())
        } else {
            return 0;
        };

        if front_len > out_buf.len() {
            return -(front_len as i32);
        }

        let pkt = match channel {
            ChannelKind::ReliableOrdered => self.tx_reliable.pop_front(),
            ChannelKind::Unreliable => self.tx_unreliable.pop_front(),
        };
        let Some(pkt) = pkt else {
            return 0;
        };
        *out_channel = channel as u8;
        out_buf[..pkt.len()].copy_from_slice(&pkt);
        self.bytes_sent = self.bytes_sent.saturating_add(pkt.len() as u64);
        pkt.len() as i32
    }
}

pub(crate) enum Transport {
    #[cfg(not(target_arch = "wasm32"))]
    Udp(Box<NetClient>),
    Pump(PacketPump),
}

impl Transport {
    pub(crate) fn pump(&self) -> Option<&PacketPump> {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(_) => None,
            Self::Pump(pump) => Some(pump),
        }
    }

    pub(crate) fn pump_mut(&mut self) -> Option<&mut PacketPump> {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(_) => None,
            Self::Pump(pump) => Some(pump),
        }
    }

    pub(crate) fn update(&mut self, dt_secs: f64) -> Result<(), String> {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => net
                .update(Duration::from_secs_f64(dt_secs))
                .map_err(|e| e.to_string()),
            Self::Pump(pump) => {
                pump.clock_secs += dt_secs;
                Ok(())
            }
        }
    }

    pub(crate) fn is_connected(&self) -> bool {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => net.is_connected(),
            Self::Pump(pump) => pump.connected && !pump.disconnected,
        }
    }

    pub(crate) fn is_disconnected(&self) -> bool {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => net.is_disconnected(),
            Self::Pump(pump) => pump.disconnected,
        }
    }

    pub(crate) fn send(&mut self, ch: ChannelKind, bytes: Vec<u8>) {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => net.send(ch.into(), bytes),
            Self::Pump(pump) => pump.queue_tx(ch, bytes),
        }
    }

    pub(crate) fn receive(&mut self, ch: ChannelKind) -> Option<Vec<u8>> {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => net.receive(ch.into()),
            Self::Pump(pump) => match ch {
                ChannelKind::ReliableOrdered => pump.rx_reliable.pop_front(),
                ChannelKind::Unreliable => pump.rx_unreliable.pop_front(),
            },
        }
    }

    pub(crate) fn flush(&mut self) {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => {
                let _ = net.flush();
            }
            Self::Pump(_) => {}
        }
    }

    pub(crate) fn disconnect(&mut self) {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => net.disconnect(),
            Self::Pump(pump) => {
                pump.connected = false;
                pump.disconnected = true;
            }
        }
    }

    pub(crate) fn link_metrics(&self) -> LinkMetrics {
        match self {
            #[cfg(not(target_arch = "wasm32"))]
            Self::Udp(net) => LinkMetrics::from(net.link_stats()),
            Self::Pump(pump) => LinkMetrics {
                rtt_secs: pump.rtt_secs,
                packet_loss: 0.0,
                bytes_sent: pump.bytes_sent,
                bytes_received: pump.bytes_received,
            },
        }
    }
}

#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn resolve_server_addr(addr: &str) -> Result<SocketAddr, String> {
    let trimmed = addr.trim();
    if trimmed.is_empty() {
        return Err("error: empty server address (expected host[:port] or ip[:port])".into());
    }
    let with_port = if trimmed.contains(':') {
        trimmed.to_owned()
    } else {
        format!("{trimmed}:{DEFAULT_PORT}")
    };
    if let Ok(sock) = with_port.parse::<SocketAddr>() {
        return match sock {
            SocketAddr::V4(_) => Ok(sock),
            SocketAddr::V6(_) => Err(format!(
                "error: IPv6 address '{trimmed}' is not supported (use IPv4 or hostname)"
            )),
        };
    }
    let resolved = with_port
        .to_socket_addrs()
        .map_err(|e| format!("error: failed to resolve '{trimmed}' (expected host[:port]): {e}"))?;
    let mut saw_v6 = false;
    for sock in resolved {
        if sock.is_ipv4() {
            return Ok(sock);
        }
        saw_v6 = true;
    }
    if saw_v6 {
        Err(format!(
            "error: host '{trimmed}' resolved only to IPv6, but client requires IPv4"
        ))
    } else {
        Err(format!("error: no addresses resolved for '{trimmed}'"))
    }
}

#[cfg(not(target_arch = "wasm32"))]
static NEXT_CLIENT_ID: AtomicU64 = AtomicU64::new(1);

#[cfg(not(target_arch = "wasm32"))]
fn next_client_id() -> u64 {
    let seq = NEXT_CLIENT_ID.fetch_add(1, Ordering::Relaxed);
    let pid = u64::from(std::process::id());
    ((pid << 32) ^ seq).max(1)
}

pub(crate) fn axis_to_i8(v: f32) -> i8 {
    if !v.is_finite() {
        return 0;
    }
    (v.clamp(-1.0, 1.0) * 127.0).round() as i8
}

#[derive(Clone, Copy, Debug, Default)]
pub struct NetStatsSnapshot {
    pub rtt_ms: f64,
    pub packet_loss: f64,
    pub rx_kbps: f64,
    pub tx_kbps: f64,
    pub snapshot_hz: f64,
    pub input_hz: f64,
    pub snapshot_tick: u32,
    pub server_tick_hz: u16,
    pub connected: bool,
    pub connecting: bool,
}

pub(crate) struct NetTelemetry {
    window_elapsed_secs: f64,
    prev_bytes_sent: u64,
    prev_bytes_received: u64,
    snapshots_in_window: u32,
    inputs_in_window: u32,
    pub(crate) rtt_ms: f64,
    pub(crate) packet_loss: f64,
    pub(crate) kb_in_per_sec: f64,
    pub(crate) kb_out_per_sec: f64,
    pub(crate) snapshots_per_sec: f64,
    pub(crate) inputs_per_sec: f64,
    initialized: bool,
}

impl NetTelemetry {
    pub(crate) fn new() -> Self {
        Self {
            window_elapsed_secs: 0.0,
            prev_bytes_sent: 0,
            prev_bytes_received: 0,
            snapshots_in_window: 0,
            inputs_in_window: 0,
            rtt_ms: 0.0,
            packet_loss: 0.0,
            kb_in_per_sec: 0.0,
            kb_out_per_sec: 0.0,
            snapshots_per_sec: 0.0,
            inputs_per_sec: 0.0,
            initialized: false,
        }
    }

    pub(crate) fn record_snapshots(&mut self, count: u32) {
        self.snapshots_in_window = self.snapshots_in_window.saturating_add(count);
    }

    pub(crate) fn record_input(&mut self) {
        self.inputs_in_window = self.inputs_in_window.saturating_add(1);
    }

    pub(crate) fn sample(&mut self, dt_secs: f64, stats: LinkMetrics) {
        self.rtt_ms = f64::from(stats.rtt_secs) * 1_000.0;
        self.packet_loss = f64::from(stats.packet_loss);
        self.window_elapsed_secs += dt_secs;
        if self.window_elapsed_secs < TELEMETRY_WINDOW_SECS {
            return;
        }
        let secs = self.window_elapsed_secs;
        let bytes_in = stats
            .bytes_received
            .saturating_sub(self.prev_bytes_received);
        let bytes_out = stats.bytes_sent.saturating_sub(self.prev_bytes_sent);
        let raw_kb_in = (bytes_in as f64) / 1024.0 / secs;
        let raw_kb_out = (bytes_out as f64) / 1024.0 / secs;
        let raw_snaps = f64::from(self.snapshots_in_window) / secs;
        let raw_inputs = f64::from(self.inputs_in_window) / secs;

        if !self.initialized {
            self.kb_in_per_sec = raw_kb_in;
            self.kb_out_per_sec = raw_kb_out;
            self.snapshots_per_sec = raw_snaps;
            self.inputs_per_sec = raw_inputs;
            self.initialized = true;
        } else {
            let a = TELEMETRY_EMA_ALPHA;
            self.kb_in_per_sec = self.kb_in_per_sec * (1.0 - a) + raw_kb_in * a;
            self.kb_out_per_sec = self.kb_out_per_sec * (1.0 - a) + raw_kb_out * a;
            self.snapshots_per_sec = self.snapshots_per_sec * (1.0 - a) + raw_snaps * a;
            self.inputs_per_sec = self.inputs_per_sec * (1.0 - a) + raw_inputs * a;
        }

        self.window_elapsed_secs = 0.0;
        self.prev_bytes_sent = stats.bytes_sent;
        self.prev_bytes_received = stats.bytes_received;
        self.snapshots_in_window = 0;
        self.inputs_in_window = 0;
    }
}

pub(crate) struct Session {
    pub(crate) net: Transport,
    pub(crate) rules_name: String,
    pub(crate) player_name: String,
    pub(crate) codec: &'static dyn GenreCodec,
    pub(crate) hello_sent: bool,
    pub(crate) welcomed: bool,
    pub(crate) rejected: Option<String>,
    pub(crate) player_id: Option<u32>,
    pub(crate) tick_hz: u16,
    pub(crate) tick: Tick,
    pub(crate) last_snapshot_tick: Tick,
    pub(crate) map_name: String,
    pub(crate) map_hash: u64,
    pub(crate) map_epoch: u16,
    pub(crate) map_file: Option<MapFile>,
    pub(crate) game_config: Option<toml::Table>,
    pub(crate) space_ammo: Option<(u8, u8)>,
    recent_inputs: Box<dyn InputBuffer>,
    pub(crate) latest_moba_hud: Option<PopgunMobaHud>,
    pub(crate) send_accumulator: f64,
    pub(crate) telemetry: NetTelemetry,
}

impl Session {
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn connect(
        addr: SocketAddr,
        rules_name: &str,
        player_name: &str,
    ) -> Result<Self, String> {
        let trimmed = rules_name.trim();
        let resolved = if trimmed.is_empty() {
            DEFAULT_RULES_NAME
        } else {
            trimmed
        };
        let codec = lookup_genre(resolved)?;
        let client_id = next_client_id();
        let net = NetClient::connect_dev(addr, DEV_PROTOCOL_ID, client_id, &DEV_PRIVATE_KEY)
            .map_err(|e| e.to_string())?;
        Ok(Self {
            net: Transport::Udp(Box::new(net)),
            rules_name: resolved.to_owned(),
            player_name: player_name.trim().to_owned(),
            codec,
            hello_sent: false,
            welcomed: false,
            rejected: None,
            player_id: None,
            tick_hz: 30,
            tick: 0,
            last_snapshot_tick: 0,
            map_name: String::new(),
            map_hash: 0,
            map_epoch: 0,
            map_file: None,
            game_config: None,
            space_ammo: None,
            recent_inputs: codec.make_input_buffer(),
            latest_moba_hud: None,
            send_accumulator: 0.0,
            telemetry: NetTelemetry::new(),
        })
    }

    pub(crate) fn connect_pump(rules_name: &str, player_name: &str) -> Result<Self, String> {
        let trimmed = rules_name.trim();
        let resolved = if trimmed.is_empty() {
            DEFAULT_RULES_NAME
        } else {
            trimmed
        };
        let codec = lookup_genre(resolved)?;
        Ok(Self {
            net: Transport::Pump(PacketPump::new()),
            rules_name: resolved.to_owned(),
            player_name: player_name.trim().to_owned(),
            codec,
            hello_sent: false,
            welcomed: false,
            rejected: None,
            player_id: None,
            tick_hz: 30,
            tick: 0,
            last_snapshot_tick: 0,
            map_name: String::new(),
            map_hash: 0,
            map_epoch: 0,
            map_file: None,
            game_config: None,
            space_ammo: None,
            recent_inputs: codec.make_input_buffer(),
            latest_moba_hud: None,
            send_accumulator: 0.0,
            telemetry: NetTelemetry::new(),
        })
    }

    pub(crate) fn disconnect_many(sessions: &mut [&mut Self]) {
        #[cfg(not(target_arch = "wasm32"))]
        {
            let mut awaiting_close: Vec<usize> = Vec::new();
            for (idx, session) in sessions.iter_mut().enumerate() {
                if session.hello_sent
                    && session.welcomed
                    && session.rejected.is_none()
                    && session.net.pump().is_none()
                    && session.net.is_connected()
                    && !session.net.is_disconnected()
                {
                    session.send_control(&Control::Leave);
                    session.net.flush();
                    awaiting_close.push(idx);
                } else {
                    if session.hello_sent {
                        session.send_control(&Control::Leave);
                        session.net.flush();
                    }
                    session.net.disconnect();
                    session.net.flush();
                }
            }

            if !awaiting_close.is_empty() {
                let deadline = Instant::now() + LEAVE_GRACE;
                let mut last = Instant::now();
                while Instant::now() < deadline && !awaiting_close.is_empty() {
                    let remaining = deadline.saturating_duration_since(Instant::now());
                    std::thread::sleep(LEAVE_PUMP_STEP.min(remaining));
                    let now = Instant::now();
                    let dt = now.saturating_duration_since(last).as_secs_f64();
                    last = now;
                    awaiting_close.retain(|&idx| {
                        let session = &mut sessions[idx];
                        if session.net.update(dt).is_err() || session.net.is_disconnected() {
                            return false;
                        }
                        session.net.flush();
                        true
                    });
                }
                for idx in awaiting_close {
                    sessions[idx].net.disconnect();
                    sessions[idx].net.flush();
                }
            }
        }
        #[cfg(target_arch = "wasm32")]
        {
            for session in sessions.iter_mut() {
                if session.hello_sent {
                    session.send_control(&Control::Leave);
                    session.net.flush();
                }
                session.net.disconnect();
                session.net.flush();
            }
        }
    }

    pub(crate) fn send_control(&mut self, msg: &Control) {
        self.net
            .send(ChannelKind::ReliableOrdered, protocol::encode(msg));
    }

    pub(crate) fn send_hello(&mut self) {
        if !self.player_name.is_empty() {
            self.send_control(&Control::SetPlayerName {
                name: self.player_name.clone(),
            });
        }
        self.send_control(&Control::Hello(Hello {
            core_version: CORE_VERSION,
            rules_name: self.rules_name.clone(),
            rules_version: self.codec.rules_version(),
        }));
    }

    pub(crate) fn maybe_send_pump_ping(&mut self) {
        let client_time = if let Some(pump) = self.net.pump_mut()
            && pump.clock_secs >= pump.next_ping_at_secs
        {
            pump.next_ping_at_secs = pump.clock_secs + PING_INTERVAL_SECS;
            Some((pump.clock_secs * 1000.0) as u64 as u32)
        } else {
            None
        };
        if let Some(client_time) = client_time {
            self.send_control(&Control::Ping { client_time });
        }
    }

    pub(crate) fn handle_controls(&mut self) {
        while let Some(bytes) = self.net.receive(ChannelKind::ReliableOrdered) {
            match protocol::decode::<Control>(&bytes) {
                Ok(Control::Welcome(w)) => {
                    self.welcomed = true;
                    self.player_id = Some(w.player_id);
                    self.tick_hz = w.tick_hz.max(1);
                    self.tick = w.server_tick;
                    self.map_name = w.map_name;
                    self.map_hash = w.map_hash;
                    self.map_epoch = w.map_epoch;
                    self.map_file = None;
                    self.game_config = None;
                    self.space_ammo = None;
                }
                Ok(Control::MapChange {
                    map_name,
                    map_hash,
                    map_epoch,
                    start_tick,
                }) => {
                    self.map_name = map_name;
                    self.map_hash = map_hash;
                    self.map_epoch = map_epoch;
                    self.map_file = None;
                    self.tick = start_tick;
                    self.last_snapshot_tick = 0;
                }
                Ok(Control::MapFile(f)) => {
                    self.map_file = f.validate().is_ok().then_some(f);
                }
                Ok(Control::GameConfig(text)) => {
                    self.game_config = (text.len() <= protocol::MAX_GAME_CONFIG_BYTES)
                        .then(|| text.parse::<toml::Table>().ok())
                        .flatten();
                }
                Ok(Control::Pong { client_time, .. }) => {
                    if let Some(pump) = self.net.pump_mut() {
                        let now_ms = (pump.clock_secs * 1000.0) as u64 as u32;
                        let rtt_ms = now_ms.wrapping_sub(client_time);
                        pump.rtt_secs = (rtt_ms as f32) * 0.001;
                    }
                }
                Ok(Control::Reject { reason }) => {
                    self.rejected = Some(format!("{reason:?}"));
                }
                Ok(Control::RulesData(payload)) => {
                    if let Some(hud) = self.codec.decode_moba_hud(&payload) {
                        self.latest_moba_hud = Some(hud);
                    }
                    if let Some(ammo) = self.codec.decode_space_ammo(&payload) {
                        self.space_ammo = Some(ammo);
                    }
                }
                _ => {}
            }
        }
    }

    pub(crate) fn queue_moba_command(
        &mut self,
        cmd_kind: u8,
        arg0: i32,
        arg1: i32,
        arg2: i32,
    ) -> bool {
        self.recent_inputs
            .queue_moba_command(cmd_kind, arg0, arg1, arg2)
    }

    pub(crate) fn latest_moba_hud(&self) -> Option<&PopgunMobaHud> {
        self.latest_moba_hud.as_ref()
    }
}

/// Resolves a dotted TOML path to an `f64`.
/// Returns `Err(2)` if any segment is missing or an intermediate segment is not a table,
/// and `Err(3)` if the leaf value is not float/integer/bool.
pub(crate) fn lookup_config_f64(table: &toml::Table, key: &str) -> Result<f64, u8> {
    let mut parts = key.split('.');
    let first = parts.next().ok_or(2u8)?;
    let mut cur = table.get(first).ok_or(2u8)?;
    for seg in parts {
        let Some(sub) = cur.as_table() else {
            return Err(2);
        };
        cur = sub.get(seg).ok_or(2u8)?;
    }
    match cur {
        toml::Value::Float(v) => Ok(*v),
        toml::Value::Integer(v) => Ok(*v as f64),
        toml::Value::Boolean(v) => Ok(if *v { 1.0 } else { 0.0 }),
        toml::Value::String(_)
        | toml::Value::Array(_)
        | toml::Value::Table(_)
        | toml::Value::Datetime(_) => Err(3),
    }
}

impl Session {
    pub(crate) fn drain_latest_snapshot(&mut self) -> (Option<FullSnapshot>, u32) {
        let mut latest: Option<FullSnapshot> = None;
        let mut received = 0u32;
        while let Some(bytes) = self.net.receive(ChannelKind::Unreliable) {
            if let Ok(snap) = protocol::decode::<FullSnapshot>(&bytes)
                && snap.map_epoch == self.map_epoch
            {
                received = received.saturating_add(1);
                if snap.tick >= self.last_snapshot_tick {
                    self.last_snapshot_tick = snap.tick;
                    latest = Some(snap);
                }
            }
        }
        (latest, received)
    }

    pub(crate) fn send_basic_input(&mut self, input: BasicInput, vertical: i8) {
        self.tick = self.tick.wrapping_add(1);
        let payload =
            self.recent_inputs
                .push_basic(self.tick, self.last_snapshot_tick, input, vertical);
        self.net.send(ChannelKind::Unreliable, payload);
        self.telemetry.record_input();
    }

    pub(crate) fn send_fps_input(&mut self, input: FpsControlInput) {
        self.tick = self.tick.wrapping_add(1);
        if let Some(payload) =
            self.recent_inputs
                .push_fps(self.tick, self.last_snapshot_tick, input)
        {
            self.net.send(ChannelKind::Unreliable, payload);
            self.telemetry.record_input();
        }
    }
}

#[cfg(all(test, not(target_arch = "wasm32"), feature = "genre-space"))]
mod tests {
    use super::*;
    use net::{NetServer, ServerNetEvent};
    use std::net::{IpAddr, Ipv4Addr};
    use std::sync::Arc;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::time::Instant;

    #[test]
    fn udp_disconnect_delivers_leave_before_transport_close() {
        let loopback = SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 0);
        let mut server =
            NetServer::bind(loopback, vec![], DEV_PROTOCOL_ID, DEV_PRIVATE_KEY).expect("bind");
        let addr = server.local_addr().expect("addr");

        let mut session = Session::connect(addr, "space", "bot-1").expect("connect");
        let dt = Duration::from_millis(16);
        let deadline = Instant::now() + Duration::from_secs(3);
        let mut client_id = None;
        let mut saw_hello = false;

        while !saw_hello && Instant::now() < deadline {
            session.net.update(dt.as_secs_f64()).expect("client update");
            if session.net.is_connected() && !session.hello_sent {
                session.send_hello();
                session.hello_sent = true;
            }
            session.net.flush();

            for ev in server.update(dt).expect("server update") {
                if let ServerNetEvent::Connected(cid) = ev {
                    client_id = Some(cid);
                }
            }
            if let Some(cid) = client_id {
                while let Some(bytes) = server.receive(cid, Channel::ReliableOrdered) {
                    if matches!(protocol::decode::<Control>(&bytes), Ok(Control::Hello(_))) {
                        saw_hello = true;
                    }
                }
            }
            server.flush();
            std::thread::sleep(Duration::from_millis(5));
        }
        assert!(saw_hello, "client should complete Hello");
        session.welcomed = true;

        let saw_leave = Arc::new(AtomicBool::new(false));
        let stop = Arc::new(AtomicBool::new(false));
        let saw_leave_srv = Arc::clone(&saw_leave);
        let stop_srv = Arc::clone(&stop);

        // Run a 30 Hz server loop on a background thread while the client calls disconnect_many().
        let server_thread = std::thread::spawn(move || {
            let tick = Duration::from_millis(33);
            let deadline = Instant::now() + Duration::from_secs(2);
            while !stop_srv.load(Ordering::Relaxed) && Instant::now() < deadline {
                let _ = server.update(tick);
                for cid in server.clients() {
                    while let Some(bytes) = server.receive(cid, Channel::ReliableOrdered) {
                        if matches!(protocol::decode::<Control>(&bytes), Ok(Control::Leave)) {
                            saw_leave_srv.store(true, Ordering::SeqCst);
                            server.disconnect(cid);
                        }
                    }
                }
                server.flush();
                std::thread::sleep(tick);
            }
        });

        Session::disconnect_many(&mut [&mut session]);
        stop.store(true, Ordering::Relaxed);
        server_thread.join().expect("server thread");

        assert!(
            saw_leave.load(Ordering::SeqCst),
            "server must receive Control::Leave before the UDP connection closes"
        );
        assert!(
            session.net.is_disconnected(),
            "client transport must be disconnected after disconnect_many()"
        );
    }

    #[test]
    fn udp_disconnect_is_bounded_when_server_is_silent() {
        let loopback = SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 0);
        let mut server =
            NetServer::bind(loopback, vec![], DEV_PROTOCOL_ID, DEV_PRIVATE_KEY).expect("bind");
        let addr = server.local_addr().expect("addr");

        let mut session = Session::connect(addr, "space", "bot-2").expect("connect");
        let dt = Duration::from_millis(16);
        let deadline = Instant::now() + Duration::from_secs(3);
        while !session.hello_sent && Instant::now() < deadline {
            session.net.update(dt.as_secs_f64()).expect("client update");
            if session.net.is_connected() && !session.hello_sent {
                session.send_hello();
                session.hello_sent = true;
            }
            session.net.flush();
            let _ = server.update(dt);
            server.flush();
            std::thread::sleep(Duration::from_millis(5));
        }
        assert!(session.hello_sent, "client should connect");
        session.welcomed = true;

        // Drop the server so nobody replies to Control::Leave.
        drop(server);

        let start = Instant::now();
        Session::disconnect_many(&mut [&mut session]);
        let elapsed = start.elapsed();

        assert!(
            elapsed < Duration::from_secs(1),
            "disconnect_many() must not block indefinitely, took {elapsed:?}"
        );
        assert!(session.net.is_disconnected());
    }

    #[test]
    fn udp_disconnect_skips_grace_wait_when_rejected() {
        let loopback = SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 0);
        let mut server =
            NetServer::bind(loopback, vec![], DEV_PROTOCOL_ID, DEV_PRIVATE_KEY).expect("bind");
        let addr = server.local_addr().expect("addr");

        let mut session = Session::connect(addr, "space", "bot-3").expect("connect");
        let dt = Duration::from_millis(16);
        let deadline = Instant::now() + Duration::from_secs(3);
        while !session.hello_sent && Instant::now() < deadline {
            session.net.update(dt.as_secs_f64()).expect("client update");
            if session.net.is_connected() && !session.hello_sent {
                session.send_hello();
                session.hello_sent = true;
            }
            session.net.flush();
            let _ = server.update(dt);
            server.flush();
            std::thread::sleep(Duration::from_millis(5));
        }
        assert!(session.hello_sent, "client should connect");
        session.rejected = Some("ServerFull".to_owned());

        // Drop the server so it stays silent after rejecting the bot.
        drop(server);

        let start = Instant::now();
        Session::disconnect_many(&mut [&mut session]);
        let elapsed = start.elapsed();

        assert!(
            elapsed < Duration::from_millis(50),
            "rejected session must skip grace wait, took {elapsed:?}"
        );
        assert!(session.net.is_disconnected());
    }
}
