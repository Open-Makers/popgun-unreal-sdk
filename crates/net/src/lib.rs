//! Gameplay transport: thin adapter over renet + netcode (ADR 0001).
//!
//! Payloads are opaque bytes; encoding lives in `protocol`. Connect tokens are built locally
//! from a shared private key for S0; later the control plane issues them (the key then stays
//! shared between control plane and nodes, and the token carries the gateway address).
use renet::{
    ClientId, ConnectionConfig, DefaultChannel, DisconnectReason, RenetClient, RenetServer,
    ServerEvent,
};
use renet_netcode::{
    ClientAuthentication, ConnectToken, NetcodeClientTransport, NetcodeServerTransport,
    NetcodeTransportError, ServerAuthentication, ServerConfig,
};
use std::net::{SocketAddr, UdpSocket};
use std::time::{Duration, SystemTime, SystemTimeError};

pub mod sim;

pub use renet_netcode::NETCODE_KEY_BYTES;

const MAX_CLIENTS: usize = 64;
const TOKEN_EXPIRE_SECS: u64 = 300;
const TOKEN_TIMEOUT_SECS: i32 = 15;

/// DEV ONLY: protocol id shared by the dev server, bot and Godot client. Never ship.
pub const DEV_PROTOCOL_ID: u64 = 0x504F_5047_554E_0001;
/// DEV ONLY: well-known private key for locally built connect tokens. Never ship.
pub const DEV_PRIVATE_KEY: PrivateKey = *b"popgun-dev-only-key-0123456789ab";
/// Bit 63 is reserved for WebTransport client IDs so they never collide with netcode UDP IDs.
pub const WT_CLIENT_ID_BIT: u64 = 1 << 63;

/// Private key shared by token issuer and servers.
pub type PrivateKey = [u8; NETCODE_KEY_BYTES];

#[derive(Debug, thiserror::Error)]
pub enum NetError {
    #[error("socket error: {0}")]
    Io(#[from] std::io::Error),
    #[error("system clock error: {0}")]
    Clock(#[from] SystemTimeError),
    #[error("netcode transport error: {0}")]
    Transport(#[from] NetcodeTransportError),
    #[error("server has no bound address")]
    NoAddress,
    #[error("connect token error: {0}")]
    Token(String),
}

/// Control messages go reliable ordered; input and snapshots go unreliable.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Channel {
    ReliableOrdered,
    Unreliable,
}

impl From<Channel> for DefaultChannel {
    fn from(channel: Channel) -> Self {
        match channel {
            Channel::ReliableOrdered => DefaultChannel::ReliableOrdered,
            Channel::Unreliable => DefaultChannel::Unreliable,
        }
    }
}

/// Link quality; byte counters are kept by the adapter because renet's per-second stats can be NaN.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct LinkStats {
    pub rtt: Duration,
    /// Fraction in `0.0..=1.0`.
    pub packet_loss: f64,
    pub bytes_sent: u64,
    pub bytes_received: u64,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ServerNetEvent {
    Connected(u64),
    Disconnected(u64, String),
}

fn unix_now() -> Result<Duration, SystemTimeError> {
    SystemTime::now().duration_since(SystemTime::UNIX_EPOCH)
}

/// Builds a connect token locally (S0 dev flow).
pub fn dev_connect_token(
    protocol_id: u64,
    client_id: u64,
    server_addr: SocketAddr,
    private_key: &PrivateKey,
) -> Result<ConnectToken, NetError> {
    let client_id = client_id & !WT_CLIENT_ID_BIT;
    ConnectToken::generate(
        unix_now()?,
        protocol_id,
        TOKEN_EXPIRE_SECS,
        client_id,
        TOKEN_TIMEOUT_SECS,
        vec![server_addr],
        None,
        private_key,
    )
    .map_err(|e| NetError::Token(e.to_string()))
}

pub struct NetServer {
    server: RenetServer,
    transport: NetcodeServerTransport,
    stats: std::collections::BTreeMap<u64, LinkStats>,
}

impl NetServer {
    /// Binds `addr`; `public_addrs` are the addresses clients put in their connect
    /// tokens (empty = the bound address).
    pub fn bind(
        addr: SocketAddr,
        public_addrs: Vec<SocketAddr>,
        protocol_id: u64,
        private_key: PrivateKey,
    ) -> Result<Self, NetError> {
        Self::bind_with_max_clients(addr, public_addrs, protocol_id, private_key, MAX_CLIENTS)
    }

    /// Binds `addr` with an explicit netcode client cap (`max_clients.max(1)`).
    pub fn bind_with_max_clients(
        addr: SocketAddr,
        public_addrs: Vec<SocketAddr>,
        protocol_id: u64,
        private_key: PrivateKey,
        max_clients: usize,
    ) -> Result<Self, NetError> {
        let socket = UdpSocket::bind(addr)?;
        disable_udp_connreset(&socket)?;
        let public_addresses = if public_addrs.is_empty() {
            vec![socket.local_addr()?]
        } else {
            public_addrs
        };
        let config = ServerConfig {
            current_time: unix_now()?,
            max_clients: max_clients.max(1),
            protocol_id,
            public_addresses,
            authentication: ServerAuthentication::Secure { private_key },
        };
        Ok(Self {
            server: RenetServer::new(ConnectionConfig::default()),
            transport: NetcodeServerTransport::new(config, socket)?,
            stats: Default::default(),
        })
    }

    pub fn local_addr(&self) -> Result<SocketAddr, NetError> {
        self.transport
            .addresses()
            .first()
            .copied()
            .ok_or(NetError::NoAddress)
    }

    pub fn update(&mut self, dt: Duration) -> Result<Vec<ServerNetEvent>, NetError> {
        self.server.update(dt);
        self.transport.update(dt, &mut self.server)?;
        let mut events = Vec::new();
        while let Some(event) = self.server.get_event() {
            match event {
                ServerEvent::ClientConnected { client_id } => {
                    if (client_id & WT_CLIENT_ID_BIT) != 0 {
                        // Bit 63 is reserved for WebTransport sessions; reject immediately
                        // without surfacing Connected so Instance never mixes namespaces.
                        self.server.disconnect(client_id);
                        continue;
                    }
                    self.stats.insert(client_id, LinkStats::default());
                    events.push(ServerNetEvent::Connected(client_id));
                }
                ServerEvent::ClientDisconnected { client_id, reason } => {
                    if (client_id & WT_CLIENT_ID_BIT) != 0 {
                        // Suppress follow-up disconnect for rejected bit-63 tokens so Instance
                        // cannot drop a live WebTransport client sharing the same numeric ID.
                        self.stats.remove(&client_id);
                        continue;
                    }
                    events.push(ServerNetEvent::Disconnected(client_id, describe(&reason)));
                }
            }
        }
        Ok(events)
    }

    pub fn send(&mut self, client: u64, channel: Channel, bytes: Vec<u8>) {
        if let Some(stats) = self.stats.get_mut(&client) {
            stats.bytes_sent += bytes.len() as u64;
        }
        self.server.send_message(client, channel_id(channel), bytes);
    }

    pub fn broadcast(&mut self, channel: Channel, bytes: &[u8]) {
        for client in self.clients() {
            self.send(client, channel, bytes.to_vec());
        }
    }

    pub fn receive(&mut self, client: u64, channel: Channel) -> Option<Vec<u8>> {
        let bytes = self.server.receive_message(client, channel_id(channel))?;
        if let Some(stats) = self.stats.get_mut(&client) {
            stats.bytes_received += bytes.len() as u64;
        }
        Some(bytes.to_vec())
    }

    pub fn flush(&mut self) {
        self.transport.send_packets(&mut self.server);
    }

    pub fn disconnect(&mut self, client: u64) {
        self.server.disconnect(client);
    }

    pub fn disconnect_all(&mut self) {
        self.server.disconnect_all();
        self.transport.disconnect_all(&mut self.server);
    }

    pub fn clients(&self) -> Vec<u64> {
        self.server
            .clients_id()
            .into_iter()
            .filter(|id| (*id & WT_CLIENT_ID_BIT) == 0)
            .collect()
    }

    pub fn link_stats(&self, client: u64) -> Option<LinkStats> {
        let info = self.server.network_info(client).ok()?;
        let counted = self.stats.get(&client)?;
        Some(LinkStats {
            rtt: secs(info.rtt),
            packet_loss: info.packet_loss,
            ..*counted
        })
    }
}

pub struct NetClient {
    client: RenetClient,
    transport: NetcodeClientTransport,
    counted: LinkStats,
}

impl NetClient {
    pub fn connect(token: ConnectToken) -> Result<Self, NetError> {
        let socket = UdpSocket::bind("0.0.0.0:0")?;
        disable_udp_connreset(&socket)?;
        let transport = NetcodeClientTransport::new(
            unix_now()?,
            ClientAuthentication::Secure {
                connect_token: token,
            },
            socket,
        )
        .map_err(|e| NetError::Token(e.to_string()))?;
        Ok(Self {
            client: RenetClient::new(ConnectionConfig::default()),
            transport,
            counted: LinkStats::default(),
        })
    }

    /// Dev flow: builds the token locally from the shared private key.
    pub fn connect_dev(
        server_addr: SocketAddr,
        protocol_id: u64,
        client_id: u64,
        private_key: &PrivateKey,
    ) -> Result<Self, NetError> {
        let client_id = client_id & !WT_CLIENT_ID_BIT;
        Self::connect(dev_connect_token(
            protocol_id,
            client_id,
            server_addr,
            private_key,
        )?)
    }

    pub fn update(&mut self, dt: Duration) -> Result<(), NetError> {
        if self.is_disconnected() {
            return Ok(());
        }
        self.client.update(dt);
        self.transport.update(dt, &mut self.client)?;
        Ok(())
    }

    pub fn is_connected(&self) -> bool {
        self.client.is_connected()
    }

    pub fn is_disconnected(&self) -> bool {
        self.client.is_disconnected() || self.transport.disconnect_reason().is_some()
    }

    pub fn send(&mut self, channel: Channel, bytes: Vec<u8>) {
        self.counted.bytes_sent += bytes.len() as u64;
        self.client.send_message(channel_id(channel), bytes);
    }

    pub fn receive(&mut self, channel: Channel) -> Option<Vec<u8>> {
        let bytes = self.client.receive_message(channel_id(channel))?;
        self.counted.bytes_received += bytes.len() as u64;
        Some(bytes.to_vec())
    }

    pub fn flush(&mut self) -> Result<(), NetError> {
        if self.is_disconnected() {
            return Ok(());
        }
        self.transport.send_packets(&mut self.client)?;
        Ok(())
    }

    /// Notifies the server and drops the connection.
    pub fn disconnect(&mut self) {
        self.transport.disconnect();
    }

    pub fn link_stats(&self) -> LinkStats {
        LinkStats {
            rtt: secs(self.client.rtt()),
            packet_loss: self.client.packet_loss(),
            ..self.counted
        }
    }

    pub fn client_id(&self) -> ClientId {
        self.transport.client_id()
    }
}

fn channel_id(channel: Channel) -> DefaultChannel {
    channel.into()
}

fn secs(value: f64) -> Duration {
    Duration::try_from_secs_f64(value).unwrap_or_default()
}

fn describe(reason: &DisconnectReason) -> String {
    reason.to_string()
}

/// Winsock enables `SIO_UDP_CONNRESET` by default, turning ICMP Port Unreachable into
/// `WSAECONNRESET` (`os error 10054`) on the next `recv_from`, which `renet_netcode` client
/// treats as a fatal transport error. Disable it so UDP matches Unix semantics.
#[cfg(windows)]
fn disable_udp_connreset(socket: &UdpSocket) -> std::io::Result<()> {
    use std::ffi::c_void;
    use std::os::windows::io::AsRawSocket;

    const SIO_UDP_CONNRESET: u32 = 0x9800_000C;
    const SOCKET_ERROR: i32 = -1;

    #[link(name = "ws2_32")]
    unsafe extern "system" {
        fn WSAIoctl(
            s: usize,
            io_control_code: u32,
            in_buffer: *const c_void,
            in_buffer_len: u32,
            out_buffer: *mut c_void,
            out_buffer_len: u32,
            bytes_returned: *mut u32,
            overlapped: *mut c_void,
            completion_routine: *mut c_void,
        ) -> i32;
    }

    let enable: u32 = 0;
    let mut bytes_returned: u32 = 0;
    // SAFETY: `socket` is a live bound Winsock `SOCKET`, and `enable` / `bytes_returned`
    // outlive this synchronous `WSAIoctl` call.
    let rc = unsafe {
        WSAIoctl(
            socket.as_raw_socket() as usize,
            SIO_UDP_CONNRESET,
            (&raw const enable).cast::<c_void>(),
            std::mem::size_of::<u32>() as u32,
            std::ptr::null_mut(),
            0,
            &raw mut bytes_returned,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
        )
    };
    if rc == SOCKET_ERROR {
        return Err(std::io::Error::last_os_error());
    }
    Ok(())
}

#[cfg(not(windows))]
fn disable_udp_connreset(_socket: &UdpSocket) -> std::io::Result<()> {
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::{IpAddr, Ipv4Addr};
    use std::time::Instant;

    #[test]
    fn dev_connect_token_and_connect_dev_clear_wt_client_id_bit() {
        let mut server = NetServer::bind(
            SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 0),
            vec![],
            DEV_PROTOCOL_ID,
            DEV_PRIVATE_KEY,
        )
        .expect("bind server");
        let addr = server.local_addr().expect("local addr");

        let raw_id = WT_CLIENT_ID_BIT | 0x1234;
        let mut client =
            NetClient::connect_dev(addr, DEV_PROTOCOL_ID, raw_id, &DEV_PRIVATE_KEY).expect("dev");
        assert_eq!(client.client_id(), 0x1234);
        assert_eq!(client.client_id() & WT_CLIENT_ID_BIT, 0);

        let deadline = Instant::now() + Duration::from_secs(2);
        let mut connected_id = None;
        while Instant::now() < deadline && connected_id.is_none() {
            let dt = Duration::from_millis(16);
            client.update(dt).expect("client update");
            client.flush().expect("client flush");
            for ev in server.update(dt).expect("server update") {
                if let ServerNetEvent::Connected(id) = ev {
                    connected_id = Some(id);
                }
            }
            server.flush();
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(connected_id, Some(0x1234));
    }

    #[test]
    fn net_server_rejects_raw_wt_bit_connect_token_without_events() {
        let mut server = NetServer::bind(
            SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 0),
            vec![],
            DEV_PROTOCOL_ID,
            DEV_PRIVATE_KEY,
        )
        .expect("bind server");
        let addr = server.local_addr().expect("local addr");

        let forged_id = WT_CLIENT_ID_BIT | 77;
        let token = ConnectToken::generate(
            unix_now().expect("unix now"),
            DEV_PROTOCOL_ID,
            TOKEN_EXPIRE_SECS,
            forged_id,
            TOKEN_TIMEOUT_SECS,
            vec![addr],
            None,
            &DEV_PRIVATE_KEY,
        )
        .expect("raw token");

        let mut client = NetClient::connect(token).expect("connect raw token");
        assert_eq!(client.client_id(), forged_id);

        let deadline = Instant::now() + Duration::from_secs(2);
        let mut observed_events = Vec::new();
        let mut client_disconnected = false;
        while Instant::now() < deadline {
            let dt = Duration::from_millis(16);
            client.update(dt).expect("client update");
            client.flush().expect("client flush");
            observed_events.extend(server.update(dt).expect("server update"));
            server.flush();
            assert!(
                !server.clients().contains(&forged_id),
                "bit-63 client must never appear in NetServer::clients()"
            );
            if client.is_disconnected() {
                client_disconnected = true;
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }

        // Pump a few more ticks to ensure the server-side disconnect event is also suppressed.
        for _ in 0..5 {
            observed_events.extend(server.update(Duration::from_millis(16)).expect("update"));
            server.flush();
        }

        assert!(
            client_disconnected,
            "forged bit-63 UDP client should be disconnected"
        );
        assert!(
            observed_events.is_empty(),
            "expected no Connected/Disconnected events for bit-63 UDP client, got: {observed_events:?}"
        );
        assert!(server.clients().is_empty());
    }
}
