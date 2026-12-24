use std::net::{SocketAddr, ToSocketAddrs};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

use crate::genre::{BasicInput, FpsControlInput, GenreCodec, InputBuffer, lookup_genre};
use net::{Channel, DEV_PRIVATE_KEY, DEV_PROTOCOL_ID, LinkStats, NetClient};
use protocol::{CORE_VERSION, Control, FullSnapshot, Hello, Tick};

pub(crate) const DEFAULT_RULES_NAME: &str = "space";
const DEFAULT_PORT: u16 = 7777;
const TELEMETRY_WINDOW: Duration = Duration::from_millis(500);
const TELEMETRY_EMA_ALPHA: f64 = 0.35;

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

static NEXT_CLIENT_ID: AtomicU64 = AtomicU64::new(1);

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
    window_start: Instant,
    prev_bytes_sent: u64,
    prev_bytes_received: u64,
    snapshots_in_window: u32,
    inputs_in_window: u32,
    pub(crate) kb_in_per_sec: f64,
    pub(crate) kb_out_per_sec: f64,
    pub(crate) snapshots_per_sec: f64,
    pub(crate) inputs_per_sec: f64,
    initialized: bool,
}

impl NetTelemetry {
    pub(crate) fn new(now: Instant) -> Self {
        Self {
            window_start: now,
            prev_bytes_sent: 0,
            prev_bytes_received: 0,
            snapshots_in_window: 0,
            inputs_in_window: 0,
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

    pub(crate) fn sample(&mut self, now: Instant, link: LinkStats) {
        let elapsed = now.saturating_duration_since(self.window_start);
        if elapsed < TELEMETRY_WINDOW {
            return;
        }
        let secs = elapsed.as_secs_f64();
        let bytes_in = link.bytes_received.saturating_sub(self.prev_bytes_received);
        let bytes_out = link.bytes_sent.saturating_sub(self.prev_bytes_sent);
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

        self.window_start = now;
        self.prev_bytes_sent = link.bytes_sent;
        self.prev_bytes_received = link.bytes_received;
        self.snapshots_in_window = 0;
        self.inputs_in_window = 0;
    }
}

pub(crate) struct Session {
    pub(crate) net: NetClient,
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
    recent_inputs: Box<dyn InputBuffer>,
    pub(crate) send_accumulator: f64,
    pub(crate) telemetry: NetTelemetry,
}

impl Session {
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
            net,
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
            recent_inputs: codec.make_input_buffer(),
            send_accumulator: 0.0,
            telemetry: NetTelemetry::new(Instant::now()),
        })
    }

    pub(crate) fn disconnect(&mut self) {
        if self.hello_sent {
            self.send_control(&Control::Leave);
            let _ = self.net.flush();
        }
        self.net.disconnect();
        let _ = self.net.flush();
    }

    pub(crate) fn send_control(&mut self, msg: &Control) {
        self.net
            .send(Channel::ReliableOrdered, protocol::encode(msg));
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

    pub(crate) fn handle_controls(&mut self) {
        while let Some(bytes) = self.net.receive(Channel::ReliableOrdered) {
            match protocol::decode::<Control>(&bytes) {
                Ok(Control::Welcome(w)) => {
                    self.welcomed = true;
                    self.player_id = Some(w.player_id);
                    self.tick_hz = w.tick_hz.max(1);
                    self.tick = w.server_tick;
                    self.map_name = w.map_name;
                    self.map_hash = w.map_hash;
                    self.map_epoch = w.map_epoch;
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
                    self.tick = start_tick;
                    self.last_snapshot_tick = 0;
                }
                Ok(Control::Reject { reason }) => {
                    self.rejected = Some(format!("{reason:?}"));
                }
                _ => {}
            }
        }
    }

    pub(crate) fn drain_latest_snapshot(&mut self) -> (Option<FullSnapshot>, u32) {
        let mut latest: Option<FullSnapshot> = None;
        let mut received = 0u32;
        while let Some(bytes) = self.net.receive(Channel::Unreliable) {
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
        self.net.send(Channel::Unreliable, payload);
        self.telemetry.record_input();
    }

    pub(crate) fn send_fps_input(&mut self, input: FpsControlInput) {
        self.tick = self.tick.wrapping_add(1);
        if let Some(payload) =
            self.recent_inputs
                .push_fps(self.tick, self.last_snapshot_tick, input)
        {
            self.net.send(Channel::Unreliable, payload);
            self.telemetry.record_input();
        }
    }
}
