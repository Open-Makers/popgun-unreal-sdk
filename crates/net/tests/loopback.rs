use net::{Channel, NetClient, NetServer, ServerNetEvent};
use std::time::{Duration, Instant};

const PROTOCOL_ID: u64 = 7;
const KEY: net::PrivateKey = [42; net::NETCODE_KEY_BYTES];
const STEP: Duration = Duration::from_millis(5);
const DEADLINE: Duration = Duration::from_secs(10);

/// Pumps server and clients until `done` holds; fails instead of hanging.
fn pump_until(
    server: &mut NetServer,
    clients: &mut [NetClient],
    events: &mut Vec<ServerNetEvent>,
    mut done: impl FnMut(&mut NetServer, &mut [NetClient]) -> bool,
) {
    let start = Instant::now();
    while start.elapsed() < DEADLINE {
        events.extend(server.update(STEP).unwrap());
        for client in clients.iter_mut() {
            client.update(STEP).unwrap();
        }
        if done(server, clients) {
            return;
        }
        server.flush();
        for client in clients.iter_mut() {
            client.flush().unwrap();
        }
        std::thread::sleep(STEP);
    }
    panic!("timed out");
}

#[test]
fn three_clients_exchange_both_channels_and_disconnect() {
    let mut server =
        NetServer::bind("127.0.0.1:0".parse().unwrap(), vec![], PROTOCOL_ID, KEY).unwrap();
    let addr = server.local_addr().unwrap();
    let mut clients: Vec<NetClient> = (1..=3)
        .map(|id| NetClient::connect_dev(addr, PROTOCOL_ID, id, &KEY).unwrap())
        .collect();
    let mut events = Vec::new();

    pump_until(&mut server, &mut clients, &mut events, |_, c| {
        c.iter().all(NetClient::is_connected)
    });
    pump_until(&mut server, &mut clients, &mut events, |s, _| {
        s.clients().len() == 3
    });
    let connected = events
        .iter()
        .filter(|e| matches!(e, ServerNetEvent::Connected(_)))
        .count();
    assert_eq!(connected, 3);

    for client in clients.iter_mut() {
        client.send(Channel::ReliableOrdered, b"hello".to_vec());
        client.send(Channel::Unreliable, b"input".to_vec());
    }
    server.broadcast(Channel::ReliableOrdered, b"welcome");
    server.broadcast(Channel::Unreliable, b"snapshot");

    let mut server_got = [0u8; 3];
    let mut client_got = [0u8; 3];
    pump_until(&mut server, &mut clients, &mut events, |s, c| {
        for (i, id) in (1u64..=3).enumerate() {
            while let Some(m) = s.receive(id, Channel::ReliableOrdered) {
                assert_eq!(m, b"hello");
                server_got[i] |= 1;
            }
            while let Some(m) = s.receive(id, Channel::Unreliable) {
                assert_eq!(m, b"input");
                server_got[i] |= 2;
            }
            while let Some(m) = c[i].receive(Channel::ReliableOrdered) {
                assert_eq!(m, b"welcome");
                client_got[i] |= 1;
            }
            while let Some(m) = c[i].receive(Channel::Unreliable) {
                assert_eq!(m, b"snapshot");
                client_got[i] |= 2;
            }
        }
        server_got == [3; 3] && client_got == [3; 3]
    });

    let stats = server.link_stats(1).unwrap();
    assert_eq!(stats.bytes_received, ("hello".len() + "input".len()) as u64);
    assert_eq!(
        stats.bytes_sent,
        ("welcome".len() + "snapshot".len()) as u64
    );
    assert!((0.0..=1.0).contains(&stats.packet_loss));
    assert_eq!(clients[0].link_stats().bytes_received, stats.bytes_sent);

    for client in clients.iter_mut() {
        client.disconnect();
    }
    pump_until(&mut server, &mut clients, &mut events, |s, _| {
        s.clients().is_empty()
    });
    let disconnected = events
        .iter()
        .filter(|e| matches!(e, ServerNetEvent::Disconnected(..)))
        .count();
    assert_eq!(disconnected, 3);
}

#[test]
fn client_connects_via_public_address_when_bound_to_unspecified() {
    let public: std::net::SocketAddr = "127.0.0.1:47777".parse().unwrap();
    let mut server = NetServer::bind(
        "0.0.0.0:47777".parse().unwrap(),
        vec![public],
        PROTOCOL_ID,
        KEY,
    )
    .unwrap();
    assert_eq!(server.local_addr().unwrap(), public);
    let mut clients = vec![NetClient::connect_dev(public, PROTOCOL_ID, 1, &KEY).unwrap()];
    let mut events = Vec::new();
    pump_until(&mut server, &mut clients, &mut events, |_, c| {
        c.iter().all(NetClient::is_connected)
    });
}

#[test]
fn client_ignores_icmp_unreachable_from_closed_port() {
    let closed_socket = std::net::UdpSocket::bind("127.0.0.1:0").unwrap();
    let closed_addr = closed_socket.local_addr().unwrap();
    drop(closed_socket);

    let mut client = NetClient::connect_dev(closed_addr, PROTOCOL_ID, 1, &KEY).unwrap();
    for _ in 0..20 {
        client.update(Duration::from_millis(100)).unwrap();
        client.flush().unwrap();
        std::thread::sleep(STEP);
    }
    assert!(!client.is_connected());
}

#[test]
fn link_stats_reports_nonzero_rtt_after_ticks() {
    let mut server =
        NetServer::bind("127.0.0.1:0".parse().unwrap(), vec![], PROTOCOL_ID, KEY).unwrap();
    let addr = server.local_addr().unwrap();
    let mut clients = vec![NetClient::connect_dev(addr, PROTOCOL_ID, 1, &KEY).unwrap()];
    let mut events = Vec::new();

    pump_until(&mut server, &mut clients, &mut events, |s, c| {
        c.iter().all(NetClient::is_connected) && s.clients().len() == 1
    });

    let step = Duration::from_millis(10);
    for _ in 0..30 {
        clients[0].send(Channel::Unreliable, b"ping".to_vec());
        server.broadcast(Channel::Unreliable, b"pong");
        server.update(step).unwrap();
        clients[0].update(step).unwrap();
        server.flush();
        clients[0].flush().unwrap();
        std::thread::sleep(Duration::from_millis(2));
    }

    assert!(
        clients[0].link_stats().rtt > Duration::ZERO,
        "client RTT should be nonzero after ticking renet"
    );
    assert!(
        server.link_stats(1).unwrap().rtt > Duration::ZERO,
        "server RTT should be nonzero after ticking renet"
    );
}
