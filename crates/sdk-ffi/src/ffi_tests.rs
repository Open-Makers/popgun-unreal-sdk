use std::ffi::CString;
use std::ptr;

use crate::*;

#[test]
fn ffi_struct_layouts_are_fixed_and_aligned() {
    assert_eq!(size_of::<PopgunEntity>(), 48);
    assert_eq!(align_of::<PopgunEntity>(), 8);
    assert_eq!(size_of::<PopgunNetStats>(), 64);
    assert_eq!(align_of::<PopgunNetStats>(), 8);
    assert_eq!(size_of::<PopgunObstacle>(), 20);
    assert_eq!(align_of::<PopgunObstacle>(), 4);
    assert_eq!(popgun_abi_version(), POPGUN_ABI_VERSION);
    assert_eq!(popgun_entity_size(), 48);
    assert_eq!(popgun_net_stats_size(), 64);
    assert_eq!(popgun_obstacle_size(), 20);
}

#[test]
fn null_handles_and_invalid_utf8_are_safe() {
    unsafe {
        popgun_client_destroy(ptr::null_mut());
        popgun_client_disconnect(ptr::null_mut());
        popgun_client_poll(ptr::null_mut(), 0.016);
        popgun_client_set_missile_input(ptr::null_mut(), 1);
        assert_eq!(popgun_client_is_connected(ptr::null()), 0);
        assert_eq!(popgun_client_get_player_id(ptr::null()), 0);

        let client = popgun_client_create();
        assert!(!client.is_null());

        popgun_client_poll(client, f64::NAN);
        popgun_client_poll(client, -1.0);
        popgun_client_poll(client, f64::INFINITY);

        let bad_utf8: [u8; 3] = [0xFF, 0xFE, 0x00];
        assert_eq!(
            popgun_client_set_rules_name(client, bad_utf8.as_ptr().cast()),
            0
        );
        assert_eq!(popgun_client_connect(client, bad_utf8.as_ptr().cast()), 0);

        let mut buf = [0u8; 128];
        let written = popgun_client_get_status_text(client, buf.as_mut_ptr(), buf.len() as u32);
        assert!(written > 0);
        let status = std::str::from_utf8(&buf[..written as usize]).expect("utf8");
        assert_eq!(status, "disconnected");

        let bad_port = CString::new("127.0.0.1:99999").expect("cstring");
        assert_eq!(popgun_client_connect(client, bad_port.as_ptr()), 0);
        let err_len = popgun_client_get_status_text(client, buf.as_mut_ptr(), buf.len() as u32);
        let err_status = std::str::from_utf8(&buf[..err_len as usize]).expect("utf8");
        assert!(
            err_status.starts_with("error:"),
            "expected error status, got: {err_status}"
        );

        let ipv6_addr = CString::new("[::1]:7777").expect("cstring");
        assert_eq!(popgun_client_connect(client, ipv6_addr.as_ptr()), 0);

        let mut stats = PopgunNetStats::default();
        assert_eq!(popgun_client_get_net_stats(client, &raw mut stats), 1);
        assert_eq!(stats.connected, 0);

        popgun_client_destroy(client);
    }
}

#[test]
fn missile_latch_survives_until_outbound_send_tick() {
    let mut c = PopgunClient::new();
    c.set_missile_input(true);
    c.set_missile_input(false);
    c.poll(0.004);
    c.poll(0.004);
    assert_ne!(c.drain_outbound_buttons() & genre::BTN_FIRE_MISSILE, 0);
    assert_eq!(c.drain_outbound_buttons() & genre::BTN_FIRE_MISSILE, 0);

    c.set_missile_input(true);
    c.disconnect();
    assert_eq!(c.drain_outbound_buttons() & genre::BTN_FIRE_MISSILE, 0);
}

#[cfg(feature = "genre-space")]
const CARRIERS_TOML: &str = include_str!("../../../maps/carriers.toml");

#[cfg(feature = "genre-space")]
fn test_space_map() -> rules_space::SpaceMap {
    let map = rules_space::SpaceMap::from_toml(CARRIERS_TOML).expect("parse carriers.toml");
    map.validate().expect("validate carriers.toml");
    map
}

#[cfg(feature = "genre-space")]
unsafe fn client_with_carriers_map() -> *mut PopgunClient {
    let client = popgun_client_create();
    assert!(!client.is_null());
    let rules = CString::new("space").expect("cstring");
    assert_eq!(
        unsafe { popgun_client_set_rules_name(client, rules.as_ptr()) },
        1
    );
    assert_eq!(
        unsafe {
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32)
        },
        0
    );
    client
}

#[cfg(feature = "genre-space")]
#[test]
fn space_obstacles_export_matches_rules_space() {
    let map = test_space_map();
    let expected = map.obstacles();
    unsafe {
        let client = client_with_carriers_map();
        let total = popgun_space_obstacles(client, ptr::null_mut(), 0);
        assert_eq!(total as usize, expected.len());
        assert!(total > 0);

        let mut buf = vec![PopgunObstacle::default(); expected.len()];
        let written = popgun_space_obstacles(client, buf.as_mut_ptr(), buf.len() as u32);
        assert_eq!(written as usize, expected.len());
        assert!((buf[0].x - expected[0].center[0]).abs() < f32::EPSILON);
        assert!((buf[0].radius - expected[0].radius).abs() < f32::EPSILON);
        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn loopback_handshake_and_snapshot_decode() {
    use net::{NetServer, ServerNetEvent};
    use protocol::{Control, EntityState, FullSnapshot, Welcome};
    use sim::FieldWriter;

    let mut server = NetServer::bind(
        "127.0.0.1:0".parse().expect("addr"),
        vec![],
        net::DEV_PROTOCOL_ID,
        net::DEV_PRIVATE_KEY,
    )
    .expect("bind");
    let addr = server.local_addr().expect("local_addr");

    let client = popgun_client_create();
    let addr_c = CString::new(addr.to_string()).expect("cstring");
    let rules_c = CString::new("space").expect("cstring");
    let name_c = CString::new("PopgunAce").expect("cstring");

    unsafe {
        assert_eq!(popgun_client_set_rules_name(client, rules_c.as_ptr()), 1);
        assert_eq!(popgun_client_set_player_name(client, name_c.as_ptr()), 1);
        assert_eq!(popgun_client_connect(client, addr_c.as_ptr()), 1);
    }

    let mut welcomed = false;
    let mut connected_cid = None;
    for _ in 0..200 {
        unsafe { popgun_client_poll(client, 0.016) };
        for ev in server
            .update(std::time::Duration::from_millis(16))
            .expect("update")
        {
            if let ServerNetEvent::Connected(cid) = ev {
                connected_cid = Some(cid);
            }
        }
        if let Some(cid) = connected_cid {
            while let Some(bytes) = server.receive(cid, net::Channel::ReliableOrdered) {
                if let Ok(Control::Hello(_)) = protocol::decode::<Control>(&bytes) {
                    server.send(
                        cid,
                        net::Channel::ReliableOrdered,
                        protocol::encode(&Control::Welcome(Welcome {
                            player_id: 7,
                            server_tick: 100,
                            tick_hz: 30,
                            map_name: "orbital-arena".to_owned(),
                            map_hash: 0xABCD,
                            map_epoch: 1,
                        })),
                    );
                    let mut fw = FieldWriter::default();
                    fw.write_f32(12.5);
                    fw.write_f32(3.0);
                    fw.write_f32(-45.0);
                    fw.write_u32(7);
                    fw.write_f32(88.0);
                    fw.write_f32(42.0);
                    fw.write_u8(1);
                    fw.write_u8(2);
                    fw.write_u8(1);
                    fw.write_f32(1.25);
                    for _ in 0..4 {
                        fw.write_u8(255);
                    }
                    fw.write_u8(rules_space::DOCK_LANDED);
                    let snap = FullSnapshot {
                        tick: 101,
                        map_epoch: 1,
                        entities: vec![EntityState {
                            id: 99,
                            data: fw.as_bytes().to_vec(),
                        }],
                    };
                    server.send(cid, net::Channel::Unreliable, protocol::encode(&snap));
                    welcomed = true;
                }
            }
        }
        server.flush();
        if welcomed && unsafe { popgun_client_get_snapshot_tick(client) } == 101 {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(5));
    }

    let mut status_buf = [0u8; 128];
    let status_len = unsafe {
        popgun_client_get_status_text(client, status_buf.as_mut_ptr(), status_buf.len() as u32)
    };
    let status_str = std::str::from_utf8(&status_buf[..status_len as usize]).unwrap_or("");

    unsafe {
        assert_eq!(
            popgun_client_is_connected(client),
            1,
            "status={status_str} connected_cid={connected_cid:?} welcomed={welcomed}"
        );
        assert_eq!(popgun_client_get_player_id(client), 7);
        assert_eq!(popgun_client_get_snapshot_tick(client), 101);
        assert_eq!(popgun_client_get_map_hash(client), 0xABCD);
        assert_eq!(popgun_client_get_map_epoch(client), 1);

        let mut entities = [PopgunEntity::default(); 4];
        let n = popgun_client_get_entities(client, entities.as_mut_ptr(), 4);
        assert_eq!(n, 1);
        assert_eq!(entities[0].id, 99);
        assert_eq!(entities[0].owner, 7);
        assert_eq!(entities[0].is_own, 1);
        assert_eq!((entities[0].team, entities[0].character), (2, 1));
        assert_eq!(entities[0].aux, rules_space::DOCK_LANDED);
        assert!((entities[0].yaw - 1.25).abs() < 1e-6);
        let space = crate::genre::lookup_genre("space").unwrap();
        let mut carrier_turret = crate::genre::DecodedEntity {
            id: 1,
            x: 0.0,
            y: 0.0,
            z: 0.0,
            yaw: 0.0,
            pitch: 0.0,
            owner: 7,
            team: 2,
            hp: 1.0,
            shield: 0.0,
            alive: true,
            shot_seq: 0,
            weapon: 0,
            character: 3,
            aux: 0,
        };
        assert!(!space.is_controllable_own(&carrier_turret));
        carrier_turret.character = 1;
        assert!(space.is_controllable_own(&carrier_turret));
        assert_eq!(entities[0].alive, 1);
        assert!((entities[0].x - 12.5).abs() < 1e-4);
        assert!((entities[0].y - 3.0).abs() < 1e-4);
        assert!((entities[0].z - (-45.0)).abs() < 1e-4);
        assert!((entities[0].hp - 88.0).abs() < 1e-4);
        assert!((entities[0].shield - 42.0).abs() < 1e-4);

        popgun_client_destroy(client);
    }
}

#[test]
fn moba_hud_layout_and_null_guards() {
    assert_eq!(size_of::<PopgunMobaHud>(), POPGUN_MOBA_HUD_SIZE);
    assert_eq!(align_of::<PopgunMobaHud>(), 4);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, gold), 0);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, max_hp), 20);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, cooldown_remaining), 40);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, items), 56);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, match_epoch), 68);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, attack_damage), 70);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, move_speed_dm), 72);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, local_team), 74);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, winner_team), 75);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, level), 76);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, status_flags), 77);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, team1_core_hp_pct), 78);
    assert_eq!(core::mem::offset_of!(PopgunMobaHud, team2_core_hp_pct), 79);

    unsafe {
        let mut hud = PopgunMobaHud::default();
        assert_eq!(
            popgun_client_send_moba_command(ptr::null_mut(), POPGUN_MOBA_CMD_MOVE_TO, 0, 0, 0),
            0
        );
        assert_eq!(
            popgun_client_get_moba_hud(ptr::null(), &mut hud, POPGUN_MOBA_HUD_SIZE as u32),
            0
        );

        let client = popgun_client_create();
        assert!(!client.is_null());
        assert_eq!(
            popgun_client_send_moba_command(client, POPGUN_MOBA_CMD_MOVE_TO, 10, 20, 0),
            0
        );
        assert_eq!(
            popgun_client_get_moba_hud(client, ptr::null_mut(), POPGUN_MOBA_HUD_SIZE as u32),
            0
        );
        assert_eq!(
            popgun_client_get_moba_hud(client, &mut hud, (POPGUN_MOBA_HUD_SIZE - 1) as u32),
            0
        );
        assert_eq!(
            popgun_client_get_moba_hud(client, &mut hud, POPGUN_MOBA_HUD_SIZE as u32),
            0
        );
        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-moba")]
const THREE_LANE_TOML: &str = include_str!("../../../maps/three-lane.toml");

#[cfg(feature = "genre-moba")]
fn test_moba_map() -> rules_moba::MobaMap {
    rules_moba::MobaMap::from_toml(THREE_LANE_TOML).expect("parse three-lane.toml")
}

#[cfg(feature = "genre-moba")]
fn test_moba_config() -> rules_moba::MobaConfig {
    rules_moba::MobaConfig::test_fixture()
}

#[cfg(feature = "genre-moba")]
#[test]
fn moba_pump_sim_roundtrip_buy_cast_and_hud() {
    let mut sim =
        sim::Sim::<rules_moba::MobaRules>::new(&sim::MapData::default(), test_moba_config(), 1, 30);
    let p1 = sim::PlayerId(1);
    sim.join(p1, &sim::JoinData::default());

    unsafe {
        let client = popgun_client_create();
        assert!(!client.is_null());
        popgun_client_set_rules_name(client, c"moba".as_ptr());
        assert_eq!(ffi_connect_pump(client), 1);

        // Drain Hello and inject Welcome.
        popgun_client_poll(client, 0.016);
        let mut ch = 0u8;
        let mut tx = [0u8; 4096];
        let _ = ffi_pop_packet(client, &raw mut ch, tx.as_mut_ptr(), tx.len() as u32);

        let welcome = protocol::encode(&protocol::Control::Welcome(protocol::Welcome {
            player_id: p1.0,
            tick_hz: 30,
            server_tick: 0,
            map_name: "rift".to_owned(),
            map_hash: 0,
            map_epoch: 0,
        }));
        assert_eq!(
            ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
            1
        );
        popgun_client_poll(client, 0.016);
        assert_eq!(popgun_client_is_connected(client), 1);

        // Queue BuyItem(1 = Iron Blade, cost 350) and CastAbility(0 = Arcane Bolt, near Team 1 spawn).
        assert_eq!(
            popgun_client_send_moba_command(client, POPGUN_MOBA_CMD_BUY_ITEM, 1, 0, 0),
            1
        );
        assert_eq!(
            popgun_client_send_moba_command(client, POPGUN_MOBA_CMD_CAST_ABILITY, 0, -450, -450),
            1
        );

        let dt = 1.0 / 30.0;
        for _ in 0..15 {
            popgun_client_poll(client, dt);
            let mut latest_input: Option<rules_moba::MobaInput> = None;
            loop {
                let n = ffi_pop_packet(client, &raw mut ch, tx.as_mut_ptr(), tx.len() as u32);
                if n <= 0 {
                    break;
                }
                if ch == 1
                    && let Ok(frame) = protocol::decode::<protocol::Input<rules_moba::MobaInput>>(
                        &tx[..n as usize],
                    )
                    && let Some(last) = frame.inputs.last()
                {
                    latest_input = Some(*last);
                }
            }
            let mut inputs = std::collections::BTreeMap::new();
            if let Some(inp) = latest_input {
                inputs.insert(p1, inp);
            }
            let _ = sim.tick(inputs);
            for payload in sim.drain_client_payloads(p1) {
                let msg = protocol::encode(&protocol::Control::RulesData(payload));
                assert_eq!(
                    ffi_push_packet(client, 0, msg.as_ptr(), msg.len() as u32),
                    1
                );
            }
        }
        popgun_client_poll(client, dt);

        let mut hud = PopgunMobaHud::default();
        assert_eq!(
            popgun_client_get_moba_hud(client, &raw mut hud, POPGUN_MOBA_HUD_SIZE as u32),
            1
        );
        assert_eq!(hud.items[0], 1);
        assert!(
            hud.gold < 500,
            "expected gold to drop after buying item 1, got {}",
            hud.gold
        );
        assert!(
            hud.cooldown_remaining[0] > 0.0,
            "expected slot 0 cooldown > 0 after casting Q, got {}",
            hud.cooldown_remaining[0]
        );
        assert_eq!(hud.team1_core_hp_pct, 100);

        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn carrier_raycast_hits_both_hulls_and_rejects_bad_input() {
    use rules_space::carriers::Hull;

    let map = test_space_map();
    let client = unsafe { client_with_carriers_map() };

    // Aim at each hull's own centre-line boxes from far outside along several axes.
    let probe = |from: [f32; 3], to: [f32; 3]| {
        let (mut hit, mut normal, mut team) = ([0.0_f32; 3], [0.0_f32; 3], 0u8);
        let r = unsafe {
            popgun_space_carrier_raycast(
                client,
                from.as_ptr(),
                to.as_ptr(),
                hit.as_mut_ptr(),
                normal.as_mut_ptr(),
                &mut team,
            )
        };
        (r, hit, normal, team)
    };
    let mut seen = [false; 2];
    for axis in 0..3 {
        for dir in [-1.0_f32, 1.0] {
            for centre in [[0.0; 3], map.carrier_spawn(1, 0), map.carrier_spawn(2, 0)] {
                let mut from = centre;
                let mut to = centre;
                from[axis] += 4000.0 * dir;
                to[axis] -= 4000.0 * dir;
                let (r, hit, normal, team) = probe(from, to);
                let expected = map.raycast_hulls(from, to);
                assert_eq!(r, u8::from(expected.is_some()));
                if let Some(c) = expected {
                    let len = normal.iter().map(|n| n * n).sum::<f32>().sqrt();
                    assert!((len - 1.0).abs() < 1e-3);
                    assert_eq!(normal, c.normal.to_array());
                    assert_eq!(hit.map(|h| h.is_finite()), [true; 3]);
                    match c.hull {
                        Hull::Aurora => {
                            assert_eq!(team, rules_space::TEAM_AURORA);
                            seen[0] = true;
                        }
                        Hull::Bastion => {
                            assert_eq!(team, rules_space::TEAM_BASTION);
                            seen[1] = true;
                        }
                    }
                }
            }
        }
    }
    assert_eq!(seen, [true, true], "both hulls must be hit by some probe");

    assert_eq!(probe([1e6, 1e6, 1e6], [1e6, 1e6, 2e6]).0, 0, "empty space");
    assert_eq!(probe([f32::NAN, 0.0, 0.0], [0.0; 3]).0, 0);
    assert_eq!(probe([0.0; 3], [f32::INFINITY, 0.0, 0.0]).0, 0);

    let (from, to) = ([0.0_f32; 3], [1.0_f32; 3]);
    let (mut hit, mut normal, mut team) = ([0.0_f32; 3], [0.0_f32; 3], 0u8);
    let (hp, np, tp) = (hit.as_mut_ptr(), normal.as_mut_ptr(), &raw mut team);
    unsafe {
        assert_eq!(
            popgun_space_carrier_raycast(ptr::null(), from.as_ptr(), to.as_ptr(), hp, np, tp),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_raycast(client, ptr::null(), to.as_ptr(), hp, np, tp),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(client, from.as_ptr(), ptr::null(), hp, np, tp),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(
                client,
                from.as_ptr(),
                to.as_ptr(),
                ptr::null_mut(),
                np,
                tp
            ),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(
                client,
                from.as_ptr(),
                to.as_ptr(),
                hp,
                ptr::null_mut(),
                tp
            ),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(
                client,
                from.as_ptr(),
                to.as_ptr(),
                hp,
                np,
                ptr::null_mut()
            ),
            0
        );
        popgun_client_destroy(client);
    }
}

#[test]
fn carrier_aim_bridge_is_nonzero_only_on_carriers_and_clears() {
    use crate::client::carrier_aim_oct;

    assert_eq!(carrier_aim_oct(Some((0.0, 0.0)), true), (1, 0));
    assert_eq!(
        carrier_aim_oct(Some((1.0, -1.0)), true),
        (i16::MAX, -i16::MAX)
    );
    assert_eq!(carrier_aim_oct(Some((9.0, 0.5)), true).0, i16::MAX);
    assert_eq!(carrier_aim_oct(Some((f32::NAN, 0.2)), true), (0, 0));
    assert_eq!(
        carrier_aim_oct(Some((0.3, 0.2)), false),
        (0, 0),
        "non-space genre"
    );
    assert_eq!(carrier_aim_oct(None, true), (0, 0), "cleared override");
}

#[cfg(feature = "genre-space")]
#[test]
fn space_can_request_dock_checks_footprint_mouth_behind_and_non_finite() {
    let map = test_space_map();
    let in_bay = map.human_spawn(0);
    let launch_dir = map.launch_direction(rules_space::TEAM_AURORA);
    let near_mouth = [
        in_bay.x + launch_dir[0] * 300.0,
        in_bay.y + launch_dir[1] * 300.0,
        in_bay.z + launch_dir[2] * 300.0,
    ];
    let behind = [
        in_bay.x - launch_dir[0] * 500.0,
        in_bay.y - launch_dir[1] * 500.0,
        in_bay.z - launch_dir[2] * 500.0,
    ];

    unsafe {
        let client = client_with_carriers_map();
        assert_eq!(
            popgun_space_can_request_dock(
                client,
                rules_space::TEAM_AURORA,
                in_bay.x,
                in_bay.y,
                in_bay.z
            ),
            1
        );
        assert_eq!(
            popgun_space_can_request_dock(
                client,
                rules_space::TEAM_AURORA,
                near_mouth[0],
                near_mouth[1],
                near_mouth[2]
            ),
            1
        );
        assert_eq!(
            popgun_space_can_request_dock(
                client,
                rules_space::TEAM_AURORA,
                behind[0],
                behind[1],
                behind[2]
            ),
            0
        );
        assert_eq!(
            popgun_space_can_request_dock(
                client,
                rules_space::TEAM_AURORA,
                f32::NAN,
                in_bay.y,
                in_bay.z
            ),
            0
        );
        assert_eq!(
            popgun_space_can_request_dock(
                client,
                rules_space::TEAM_AURORA,
                in_bay.x,
                f32::INFINITY,
                in_bay.z
            ),
            0
        );
        assert_eq!(
            popgun_space_can_request_dock(
                ptr::null(),
                rules_space::TEAM_AURORA,
                in_bay.x,
                in_bay.y,
                in_bay.z
            ),
            POPGUN_SPACE_NO_MAP
        );
        popgun_client_destroy(client);
    }
}

#[test]
fn space_missile_target_and_nose_exports_are_null_safe() {
    unsafe {
        popgun_client_set_space_missile_target(ptr::null_mut(), 7);
        popgun_client_set_space_nose(ptr::null_mut(), 0.25, -0.5);
        let client = popgun_client_create();
        assert!(!client.is_null());
        popgun_client_set_space_missile_target(client, 42);
        popgun_client_set_space_nose(client, 0.5, -0.25);
        popgun_client_set_space_nose(client, f32::NAN, 0.0);
        popgun_client_disconnect(client);
        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn space_subsystem_mount_normal_round_trips_both_hulls_and_rejects_miss_or_null() {
    let map = test_space_map();
    unsafe {
        let client = client_with_carriers_map();
        for hull in [
            rules_space::carriers::Hull::Aurora,
            rules_space::carriers::Hull::Bastion,
        ] {
            let anchors = map.subsystem_anchors(hull);
            let (pos, expected) = anchors[rules_space::carriers::ANCHOR_FLANK_TURRETS.start];
            let mut out = [0.0_f32; 3];
            assert_eq!(
                popgun_space_subsystem_mount_normal(client, pos.x, pos.y, pos.z, out.as_mut_ptr()),
                1,
                "{hull:?} flank anchor must match"
            );
            let dot = out[0] * expected.x + out[1] * expected.y + out[2] * expected.z;
            assert!(
                dot > 0.999,
                "{hull:?} normal mismatch: got {out:?}, expected {expected:?}"
            );
            assert_eq!(
                popgun_space_subsystem_mount_normal(client, pos.x, pos.y, pos.z, ptr::null_mut()),
                0
            );
        }
        let mut out = [0.0_f32; 3];
        assert_eq!(
            popgun_space_subsystem_mount_normal(client, 0.0, 0.0, 0.0, out.as_mut_ptr()),
            0
        );
        assert_eq!(
            popgun_space_subsystem_mount_normal(client, f32::NAN, 0.0, 0.0, out.as_mut_ptr()),
            0
        );
        assert_eq!(
            popgun_space_subsystem_mount_normal(ptr::null(), 0.0, 0.0, 0.0, out.as_mut_ptr()),
            POPGUN_SPACE_NO_MAP
        );
        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn set_map_bytes_handles_offline_parse_error_hash_mismatch_and_non_space() {
    use protocol::{Control, Welcome};

    let map = test_space_map();
    unsafe {
        assert_eq!(
            popgun_client_set_map_bytes(ptr::null_mut(), ptr::null(), 0),
            4
        );
        let client = popgun_client_create();
        assert_eq!(popgun_client_set_map_bytes(client, ptr::null(), 1), 4);

        // Non-space genre has no map codec -> 1.
        let fps = CString::new("fps").expect("cstring");
        assert_eq!(popgun_client_set_rules_name(client, fps.as_ptr()), 1);
        assert_eq!(
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32),
            1
        );

        // Switch to space: invalid TOML -> 1; valid TOML offline -> 0.
        let space = CString::new("space").expect("cstring");
        assert_eq!(popgun_client_set_rules_name(client, space.as_ptr()), 1);
        let bad = b"not valid toml = [";
        assert_eq!(
            popgun_client_set_map_bytes(client, bad.as_ptr(), bad.len() as u32),
            1
        );
        assert_eq!(
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32),
            0
        );

        // Connect via pump and receive Welcome with a DIFFERENT hash: clears stored map,
        // and rejects set_map_bytes with 2 (hash mismatch).
        assert_eq!(ffi_connect_pump(client), 1);
        popgun_client_poll(client, 0.016);
        let wrong_welcome = protocol::encode(&Control::Welcome(Welcome {
            player_id: 1,
            server_tick: 1,
            tick_hz: 30,
            map_name: "carriers".to_owned(),
            map_hash: map.content_hash() ^ 0xFF,
            map_epoch: 1,
        }));
        assert_eq!(
            ffi_push_packet(
                client,
                0,
                wrong_welcome.as_ptr(),
                wrong_welcome.len() as u32
            ),
            1
        );
        popgun_client_poll(client, 0.016);
        assert_eq!(popgun_space_obstacles(client, ptr::null_mut(), 0), u32::MAX);
        assert_eq!(
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32),
            2
        );
        assert_eq!(popgun_space_obstacles(client, ptr::null_mut(), 0), u32::MAX);

        // MapChange to the real hash lets set_map_bytes succeed (0).
        let map_change = protocol::encode(&Control::MapChange {
            map_name: "carriers".to_owned(),
            map_hash: map.content_hash(),
            map_epoch: 2,
            start_tick: 10,
        });
        assert_eq!(
            ffi_push_packet(client, 0, map_change.as_ptr(), map_change.len() as u32),
            1
        );
        popgun_client_poll(client, 0.016);
        assert_eq!(
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32),
            0
        );
        assert_eq!(
            popgun_space_obstacles(client, ptr::null_mut(), 0) as usize,
            map.obstacles().len()
        );

        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn space_geometry_returns_no_map_without_loaded_map() {
    unsafe {
        let client = popgun_client_create();
        let (from, to) = ([0.0_f32; 3], [10.0_f32, 0.0, 0.0]);
        let (mut p, mut n, mut yaw, mut team) = ([0.0_f32; 3], [0.0_f32; 3], 0.0_f32, 0u8);

        assert_eq!(popgun_space_obstacles(client, ptr::null_mut(), 0), u32::MAX);
        assert_eq!(
            popgun_space_can_request_dock(client, 1, 0.0, 0.0, 0.0),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_contact(
                client,
                0.0,
                0.0,
                0.0,
                1.0,
                0.0,
                0.0,
                p.as_mut_ptr(),
                n.as_mut_ptr()
            ),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_raycast(
                client,
                from.as_ptr(),
                to.as_ptr(),
                p.as_mut_ptr(),
                n.as_mut_ptr(),
                &mut team
            ),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_subsystem_mount_normal(client, 0.0, 0.0, 0.0, n.as_mut_ptr()),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_pose(client, 1, p.as_mut_ptr(), &mut yaw),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_is_in_resupply_zone(client, 1, 0.0, 0.0, 0.0),
            POPGUN_SPACE_NO_MAP
        );

        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn space_geometry_null_client_returns_no_map() {
    unsafe {
        let (from, to) = ([0.0_f32; 3], [10.0_f32, 0.0, 0.0]);
        let (mut p, mut n, mut yaw, mut team, mut radius) =
            ([0.0_f32; 3], [0.0_f32; 3], 0.0_f32, 0u8, 0.0_f32);

        assert_eq!(
            popgun_space_can_request_dock(ptr::null(), 1, 0.0, 0.0, 0.0),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_contact(
                ptr::null(),
                0.0,
                0.0,
                0.0,
                1.0,
                0.0,
                0.0,
                p.as_mut_ptr(),
                n.as_mut_ptr()
            ),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_raycast(
                ptr::null(),
                from.as_ptr(),
                to.as_ptr(),
                p.as_mut_ptr(),
                n.as_mut_ptr(),
                &mut team
            ),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_subsystem_mount_normal(ptr::null(), 0.0, 0.0, 0.0, n.as_mut_ptr()),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_carrier_pose(ptr::null(), 1, p.as_mut_ptr(), &mut yaw),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_is_in_resupply_zone(ptr::null(), 1, 0.0, 0.0, 0.0),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_space_arena_radius(ptr::null(), &mut radius),
            POPGUN_SPACE_NO_MAP
        );
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn space_carrier_pose_and_resupply_zone() {
    use protocol::{Control, Welcome};

    let map = test_space_map();
    unsafe {
        let client = client_with_carriers_map();
        let (mut origin, mut yaw) = ([0.0_f32; 3], 0.0_f32);

        for (team, hull) in [
            (
                rules_space::TEAM_AURORA,
                rules_space::carriers::Hull::Aurora,
            ),
            (
                rules_space::TEAM_BASTION,
                rules_space::carriers::Hull::Bastion,
            ),
        ] {
            assert_eq!(
                popgun_space_carrier_pose(client, team, origin.as_mut_ptr(), &mut yaw),
                1
            );
            let exp_origin: [f32; 3] = map.carrier_origin(hull).into();
            assert_eq!(origin, exp_origin);
            assert!((yaw - map.carrier_yaw_rad(hull)).abs() < 1e-6);
        }
        assert_eq!(
            popgun_space_carrier_pose(client, 99, origin.as_mut_ptr(), &mut yaw),
            0
        );
        assert_eq!(
            popgun_space_carrier_pose(client, 1, ptr::null_mut(), &mut yaw),
            0
        );

        // Resupply zone needs [game] config with assault.resupply_range -> 2 until received.
        let rearm = map.aurora_rearm_point(0);
        assert_eq!(
            popgun_space_is_in_resupply_zone(
                client,
                rules_space::TEAM_AURORA,
                rearm[0],
                rearm[1],
                rearm[2]
            ),
            POPGUN_SPACE_NO_MAP
        );

        // Deliver Welcome (matching hash) + GameConfig with assault.resupply_range.
        assert_eq!(ffi_connect_pump(client), 1);
        popgun_client_poll(client, 0.016);
        let welcome = protocol::encode(&Control::Welcome(Welcome {
            player_id: 1,
            server_tick: 1,
            tick_hz: 30,
            map_name: "carriers".to_owned(),
            map_hash: map.content_hash(),
            map_epoch: 1,
        }));
        let cfg = protocol::encode(&Control::GameConfig(
            "[assault]\nresupply_range = 300.0\n".to_owned(),
        ));
        assert_eq!(
            ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
            1
        );
        assert_eq!(
            ffi_push_packet(client, 0, cfg.as_ptr(), cfg.len() as u32),
            1
        );
        popgun_client_poll(client, 0.016);

        assert_eq!(
            popgun_space_is_in_resupply_zone(
                client,
                rules_space::TEAM_AURORA,
                rearm[0],
                rearm[1],
                rearm[2]
            ),
            1
        );
        assert_eq!(
            popgun_space_is_in_resupply_zone(client, rules_space::TEAM_AURORA, 0.0, 0.0, 0.0),
            0
        );
        assert_eq!(
            popgun_space_is_in_resupply_zone(client, 99, rearm[0], rearm[1], rearm[2]),
            0
        );

        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn local_bots_idle_without_matching_map() {
    use net::{NetServer, ServerNetEvent};
    use protocol::{Control, EntityState, FullSnapshot, Welcome};
    use sim::FieldWriter;

    let map = test_space_map();
    let mut server = NetServer::bind(
        "127.0.0.1:0".parse().expect("addr"),
        vec![],
        net::DEV_PROTOCOL_ID,
        net::DEV_PRIVATE_KEY,
    )
    .expect("bind");
    let addr = server.local_addr().expect("local_addr");

    let client = popgun_client_create();
    let addr_c = CString::new(addr.to_string()).expect("cstring");
    let rules_c = CString::new("space").expect("cstring");
    unsafe {
        assert_eq!(popgun_client_set_rules_name(client, rules_c.as_ptr()), 1);
        assert_eq!(popgun_client_connect(client, addr_c.as_ptr()), 1);
    }

    let make_bot_entity = |owner: u32| {
        let spawn = map.carrier_spawn(rules_space::TEAM_AURORA, 0);
        let mut fw = FieldWriter::default();
        fw.write_f32(spawn[0]);
        fw.write_f32(spawn[1]);
        fw.write_f32(spawn[2]);
        fw.write_u32(owner);
        fw.write_f32(100.0);
        fw.write_f32(50.0);
        fw.write_u8(1);
        fw.write_u8(rules_space::TEAM_AURORA);
        fw.write_u8(0);
        fw.write_f32(0.0);
        for _ in 0..4 {
            fw.write_u8(255);
        }
        fw.write_u8(0);
        EntityState {
            id: 1,
            data: fw.as_bytes().to_vec(),
        }
    };

    // 1. Connect and welcome the primary client first.
    let mut human_cid = None;
    let mut human_welcomed = false;
    for tick in 1..=60u32 {
        unsafe { popgun_client_poll(client, 0.05) };
        for ev in server
            .update(std::time::Duration::from_millis(16))
            .expect("update")
        {
            if let ServerNetEvent::Connected(cid) = ev {
                human_cid = Some(cid);
            }
        }
        if let Some(cid) = human_cid {
            while let Some(bytes) = server.receive(cid, net::Channel::ReliableOrdered) {
                if let Ok(Control::Hello(_)) = protocol::decode::<Control>(&bytes) {
                    server.send(
                        cid,
                        net::Channel::ReliableOrdered,
                        protocol::encode(&Control::Welcome(Welcome {
                            player_id: 1,
                            server_tick: tick,
                            tick_hz: 30,
                            map_name: "carriers".to_owned(),
                            map_hash: map.content_hash(),
                            map_epoch: 1,
                        })),
                    );
                    human_welcomed = true;
                }
            }
        }
        server.flush();
        if human_welcomed {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(2));
    }
    assert!(human_welcomed, "primary client must receive Welcome");

    // 2. Now spawn 1 local bot; the new connection is unambiguously the bot.
    unsafe { popgun_client_configure_bots(client, 1, 1) };
    let mut bot_cid = None;
    let mut bot_welcomed = false;
    let mut inputs_without_map = 0usize;
    for tick in 1..=80u32 {
        unsafe { popgun_client_poll(client, 0.05) };
        for ev in server
            .update(std::time::Duration::from_millis(16))
            .expect("update")
        {
            if let ServerNetEvent::Connected(cid) = ev
                && Some(cid) != human_cid
            {
                bot_cid = Some(cid);
            }
        }
        if let Some(cid) = bot_cid {
            while let Some(bytes) = server.receive(cid, net::Channel::ReliableOrdered) {
                if let Ok(Control::Hello(_)) = protocol::decode::<Control>(&bytes) {
                    server.send(
                        cid,
                        net::Channel::ReliableOrdered,
                        protocol::encode(&Control::Welcome(Welcome {
                            player_id: 21,
                            server_tick: tick,
                            tick_hz: 30,
                            map_name: "carriers".to_owned(),
                            map_hash: map.content_hash(),
                            map_epoch: 1,
                        })),
                    );
                    bot_welcomed = true;
                }
            }
            if bot_welcomed {
                if let Some(hcid) = human_cid {
                    server.send(
                        hcid,
                        net::Channel::Unreliable,
                        protocol::encode(&FullSnapshot {
                            tick,
                            map_epoch: 1,
                            entities: vec![make_bot_entity(21)],
                        }),
                    );
                }
                while server.receive(cid, net::Channel::Unreliable).is_some() {
                    inputs_without_map += 1;
                }
            }
        }
        server.flush();
        std::thread::sleep(std::time::Duration::from_millis(2));
    }
    assert!(bot_welcomed, "bot must connect and receive Welcome");
    assert_eq!(inputs_without_map, 0, "bot must idle without map loaded");

    // 3. Load matching map on the client -> bot starts producing inputs.
    unsafe {
        assert_eq!(
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32),
            0
        );
    }
    let cid = bot_cid.expect("bot cid");
    let hcid = human_cid.expect("human cid");
    let mut inputs_with_map = 0usize;
    for tick in 81..=140u32 {
        unsafe { popgun_client_poll(client, 0.05) };
        let _ = server.update(std::time::Duration::from_millis(16));
        server.send(
            hcid,
            net::Channel::Unreliable,
            protocol::encode(&FullSnapshot {
                tick,
                map_epoch: 1,
                entities: vec![make_bot_entity(21)],
            }),
        );
        server.flush();
        while server.receive(cid, net::Channel::Unreliable).is_some() {
            inputs_with_map += 1;
        }
        if inputs_with_map > 0 {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(2));
    }
    assert!(
        inputs_with_map > 0,
        "bot must step once matching map is set"
    );

    unsafe {
        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-space")]
#[test]
fn space_arena_radius_reads_loaded_map() {
    let client = popgun_client_create();
    let mut radius = -1.0f32;
    unsafe {
        assert_eq!(
            popgun_space_arena_radius(std::ptr::null(), &mut radius),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(popgun_space_arena_radius(client, std::ptr::null_mut()), 0);
        assert_eq!(
            popgun_space_arena_radius(client, &mut radius),
            POPGUN_SPACE_NO_MAP
        );
        assert_eq!(
            popgun_client_set_map_bytes(client, CARRIERS_TOML.as_ptr(), CARRIERS_TOML.len() as u32),
            0
        );
        assert_eq!(popgun_space_arena_radius(client, &mut radius), 1);
        assert!(radius > 0.0 && radius.is_finite());
        let map = rules_space::map::SpaceMap::from_toml(CARRIERS_TOML).expect("valid map");
        assert_eq!(radius.to_bits(), map.arena_radius().to_bits());
        popgun_client_destroy(client);
    }
}

#[cfg(feature = "genre-moba")]
#[test]
fn moba_set_map_bytes_and_bot_gating() {
    use net::{NetServer, ServerNetEvent};
    use protocol::{Control, Welcome};

    let map = test_moba_map();
    let moba = CString::new("moba").expect("cstring");

    // 1. set_map_bytes handles invalid TOML, offline valid, wrong hash, and MapChange match.
    unsafe {
        let client = popgun_client_create();
        assert_eq!(popgun_client_set_rules_name(client, moba.as_ptr()), 1);

        let bad = b"not valid toml = [";
        assert_eq!(
            popgun_client_set_map_bytes(client, bad.as_ptr(), bad.len() as u32),
            1
        );
        assert_eq!(
            popgun_client_set_map_bytes(
                client,
                THREE_LANE_TOML.as_ptr(),
                THREE_LANE_TOML.len() as u32
            ),
            0
        );

        assert_eq!(ffi_connect_pump(client), 1);
        popgun_client_poll(client, 0.016);
        let wrong_welcome = protocol::encode(&Control::Welcome(Welcome {
            player_id: 1,
            server_tick: 1,
            tick_hz: 30,
            map_name: "three-lane".to_owned(),
            map_hash: map.content_hash() ^ 0xFF,
            map_epoch: 1,
        }));
        assert_eq!(
            ffi_push_packet(
                client,
                0,
                wrong_welcome.as_ptr(),
                wrong_welcome.len() as u32
            ),
            1
        );
        popgun_client_poll(client, 0.016);
        assert_eq!(
            popgun_client_set_map_bytes(
                client,
                THREE_LANE_TOML.as_ptr(),
                THREE_LANE_TOML.len() as u32
            ),
            2
        );

        let map_change = protocol::encode(&Control::MapChange {
            map_name: "three-lane".to_owned(),
            map_hash: map.content_hash(),
            map_epoch: 2,
            start_tick: 10,
        });
        assert_eq!(
            ffi_push_packet(client, 0, map_change.as_ptr(), map_change.len() as u32),
            1
        );
        popgun_client_poll(client, 0.016);
        assert_eq!(
            popgun_client_set_map_bytes(
                client,
                THREE_LANE_TOML.as_ptr(),
                THREE_LANE_TOML.len() as u32
            ),
            0
        );
        popgun_client_destroy(client);
    }

    // 2. Local MOBA bots idle without a matching map and step once it is set.
    let mut server = NetServer::bind(
        "127.0.0.1:0".parse().expect("addr"),
        vec![],
        net::DEV_PROTOCOL_ID,
        net::DEV_PRIVATE_KEY,
    )
    .expect("bind");
    let addr = server.local_addr().expect("local_addr");
    let addr_c = CString::new(addr.to_string()).expect("cstring");

    let client = popgun_client_create();
    unsafe {
        assert_eq!(popgun_client_set_rules_name(client, moba.as_ptr()), 1);
        assert_eq!(popgun_client_connect(client, addr_c.as_ptr()), 1);
    }

    let mut human_cid = None;
    let mut human_welcomed = false;
    for tick in 1..=60u32 {
        unsafe { popgun_client_poll(client, 0.05) };
        for ev in server
            .update(std::time::Duration::from_millis(16))
            .expect("update")
        {
            if let ServerNetEvent::Connected(cid) = ev {
                human_cid = Some(cid);
            }
        }
        if let Some(cid) = human_cid {
            while let Some(bytes) = server.receive(cid, net::Channel::ReliableOrdered) {
                if let Ok(Control::Hello(_)) = protocol::decode::<Control>(&bytes) {
                    server.send(
                        cid,
                        net::Channel::ReliableOrdered,
                        protocol::encode(&Control::Welcome(Welcome {
                            player_id: 1,
                            server_tick: tick,
                            tick_hz: 30,
                            map_name: "three-lane".to_owned(),
                            map_hash: map.content_hash(),
                            map_epoch: 1,
                        })),
                    );
                    human_welcomed = true;
                }
            }
        }
        server.flush();
        if human_welcomed {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(2));
    }
    assert!(human_welcomed, "primary MOBA client must receive Welcome");

    unsafe { popgun_client_configure_bots(client, 1, 1) };
    let mut bot_cid = None;
    let mut bot_welcomed = false;
    let mut inputs_without_map = 0usize;
    for tick in 1..=80u32 {
        unsafe { popgun_client_poll(client, 0.05) };
        for ev in server
            .update(std::time::Duration::from_millis(16))
            .expect("update")
        {
            if let ServerNetEvent::Connected(cid) = ev
                && Some(cid) != human_cid
            {
                bot_cid = Some(cid);
            }
        }
        if let Some(cid) = bot_cid {
            while let Some(bytes) = server.receive(cid, net::Channel::ReliableOrdered) {
                if let Ok(Control::Hello(_)) = protocol::decode::<Control>(&bytes) {
                    server.send(
                        cid,
                        net::Channel::ReliableOrdered,
                        protocol::encode(&Control::Welcome(Welcome {
                            player_id: 21,
                            server_tick: tick,
                            tick_hz: 30,
                            map_name: "three-lane".to_owned(),
                            map_hash: map.content_hash(),
                            map_epoch: 1,
                        })),
                    );
                    bot_welcomed = true;
                }
            }
            if bot_welcomed {
                while server.receive(cid, net::Channel::Unreliable).is_some() {
                    inputs_without_map += 1;
                }
            }
        }
        server.flush();
        std::thread::sleep(std::time::Duration::from_millis(2));
    }
    assert!(bot_welcomed, "MOBA bot must connect and receive Welcome");
    assert_eq!(
        inputs_without_map, 0,
        "MOBA bot must idle without map loaded"
    );

    unsafe {
        assert_eq!(
            popgun_client_set_map_bytes(
                client,
                THREE_LANE_TOML.as_ptr(),
                THREE_LANE_TOML.len() as u32
            ),
            0
        );
    }
    let cid = bot_cid.expect("bot cid");
    let mut inputs_with_map = 0usize;
    for _ in 81..=140u32 {
        unsafe { popgun_client_poll(client, 0.05) };
        let _ = server.update(std::time::Duration::from_millis(16));
        server.flush();
        while server.receive(cid, net::Channel::Unreliable).is_some() {
            inputs_with_map += 1;
        }
        if inputs_with_map > 0 {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(2));
    }
    assert!(
        inputs_with_map > 0,
        "MOBA bot must step once matching map is set"
    );

    unsafe {
        popgun_client_destroy(client);
    }
}
