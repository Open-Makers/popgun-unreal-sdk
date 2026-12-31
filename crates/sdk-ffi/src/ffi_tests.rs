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
#[test]
fn space_obstacles_export_matches_rules_space() {
    let expected = rules_space::default_arena_obstacles();
    let total = unsafe { popgun_space_obstacles(ptr::null_mut(), 0) };
    assert_eq!(total as usize, expected.len());
    assert!(total > 0);

    let mut buf = vec![PopgunObstacle::default(); expected.len()];
    let written = unsafe { popgun_space_obstacles(buf.as_mut_ptr(), buf.len() as u32) };
    assert_eq!(written as usize, expected.len());
    assert!((buf[0].x - expected[0].center[0]).abs() < f32::EPSILON);
    assert!((buf[0].radius - expected[0].radius).abs() < f32::EPSILON);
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
#[test]
fn moba_pump_sim_roundtrip_buy_cast_and_hud() {
    let mut sim = sim::Sim::<rules_moba::MobaRules>::new(
        &sim::MapData::default(),
        rules_moba::MobaConfig::default(),
        1,
        30,
    );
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
    use rules_space::carriers::{Hull, raycast_hulls};

    // Aim at each hull's own centre-line boxes from far outside along several axes.
    let probe = |from: [f32; 3], to: [f32; 3]| {
        let (mut hit, mut normal, mut team) = ([0.0_f32; 3], [0.0_f32; 3], 0u8);
        let r = unsafe {
            popgun_space_carrier_raycast(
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
            for centre in [
                [0.0; 3],
                rules_space::carriers::carrier_spawn(1, 0),
                rules_space::carriers::carrier_spawn(2, 0),
            ] {
                let mut from = centre;
                let mut to = centre;
                from[axis] += 4000.0 * dir;
                to[axis] -= 4000.0 * dir;
                let (r, hit, normal, team) = probe(from, to);
                let expected = raycast_hulls(from, to);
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
            popgun_space_carrier_raycast(ptr::null(), to.as_ptr(), hp, np, tp),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(from.as_ptr(), ptr::null(), hp, np, tp),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(from.as_ptr(), to.as_ptr(), ptr::null_mut(), np, tp),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(from.as_ptr(), to.as_ptr(), hp, ptr::null_mut(), tp),
            0
        );
        assert_eq!(
            popgun_space_carrier_raycast(from.as_ptr(), to.as_ptr(), hp, np, ptr::null_mut()),
            0
        );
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
        "legacy maps"
    );
    assert_eq!(carrier_aim_oct(None, true), (0, 0), "cleared override");
}

#[cfg(feature = "genre-space")]
#[test]
fn space_can_request_dock_checks_footprint_mouth_behind_and_non_finite() {
    let in_bay = rules_space::carriers::aurora_to_server([-465.0, -220.0, -19.0]);
    let launch_dir: [f32; 3] = rules_space::carriers::launch_direction(rules_space::TEAM_AURORA);
    let mouth = rules_space::carriers::aurora_to_server([-465.0, -350.0, -10.0]);
    let near_mouth = [
        mouth.x + launch_dir[0] * 250.0,
        mouth.y + launch_dir[1] * 250.0,
        mouth.z + launch_dir[2] * 250.0,
    ];
    let behind = rules_space::carriers::aurora_to_server([-465.0, 220.0, 0.0]);

    unsafe {
        assert_eq!(
            popgun_space_can_request_dock(rules_space::TEAM_AURORA, in_bay.x, in_bay.y, in_bay.z),
            1
        );
        assert_eq!(
            popgun_space_can_request_dock(
                rules_space::TEAM_AURORA,
                near_mouth[0],
                near_mouth[1],
                near_mouth[2]
            ),
            1
        );
        assert_eq!(
            popgun_space_can_request_dock(rules_space::TEAM_AURORA, behind.x, behind.y, behind.z),
            0
        );
        assert_eq!(
            popgun_space_can_request_dock(rules_space::TEAM_AURORA, f32::NAN, in_bay.y, in_bay.z),
            0
        );
        assert_eq!(
            popgun_space_can_request_dock(
                rules_space::TEAM_AURORA,
                in_bay.x,
                f32::INFINITY,
                in_bay.z
            ),
            0
        );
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
    unsafe {
        for hull in [
            rules_space::carriers::Hull::Aurora,
            rules_space::carriers::Hull::Bastion,
        ] {
            let anchors = rules_space::carriers::subsystem_anchors(hull);
            let (pos, expected) = anchors[rules_space::carriers::ANCHOR_FLANK_TURRETS.start];
            let mut out = [0.0_f32; 3];
            assert_eq!(
                popgun_space_subsystem_mount_normal(pos.x, pos.y, pos.z, out.as_mut_ptr()),
                1,
                "{hull:?} flank anchor must match"
            );
            let dot = out[0] * expected.x + out[1] * expected.y + out[2] * expected.z;
            assert!(
                dot > 0.999,
                "{hull:?} normal mismatch: got {out:?}, expected {expected:?}"
            );
            assert_eq!(
                popgun_space_subsystem_mount_normal(pos.x, pos.y, pos.z, ptr::null_mut()),
                0
            );
        }
        let mut out = [0.0_f32; 3];
        assert_eq!(
            popgun_space_subsystem_mount_normal(0.0, 0.0, 0.0, out.as_mut_ptr()),
            0
        );
        assert_eq!(
            popgun_space_subsystem_mount_normal(f32::NAN, 0.0, 0.0, out.as_mut_ptr()),
            0
        );
    }
}
