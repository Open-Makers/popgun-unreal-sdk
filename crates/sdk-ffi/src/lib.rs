#![allow(clippy::missing_safety_doc)]

pub mod abi;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
mod bot_ai;
#[cfg(all(test, feature = "genre-space", not(target_arch = "wasm32")))]
mod bot_ai_tests;
#[cfg(all(feature = "genre-moba", not(target_arch = "wasm32")))]
mod bot_moba;
#[cfg(all(feature = "genre-space", not(target_arch = "wasm32")))]
mod bot_steering;
mod client;
#[cfg(all(test, not(target_arch = "wasm32")))]
mod ffi_tests;
pub mod genre;
mod session;

use std::ffi::{CStr, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;

pub use abi::*;
use genre::FpsControlInput;

fn read_utf8<'a>(ptr: *const c_char) -> Option<&'a str> {
    if ptr.is_null() {
        return None;
    }
    unsafe { CStr::from_ptr(ptr) }.to_str().ok()
}

fn write_utf8_buf(text: &str, buf: *mut u8, cap: u32) -> u32 {
    if buf.is_null() || cap == 0 {
        return 0;
    }
    let max_bytes = (cap as usize).saturating_sub(1);
    let bytes = text.as_bytes();
    let mut len = bytes.len().min(max_bytes);
    while len > 0 && !text.is_char_boundary(len) {
        len -= 1;
    }
    unsafe {
        ptr::copy_nonoverlapping(bytes.as_ptr(), buf, len);
        *buf.add(len) = 0;
    }
    len as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn popgun_abi_version() -> u32 {
    POPGUN_ABI_VERSION
}

#[unsafe(no_mangle)]
pub extern "C" fn popgun_entity_size() -> u32 {
    size_of::<PopgunEntity>() as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn popgun_net_stats_size() -> u32 {
    size_of::<PopgunNetStats>() as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn popgun_obstacle_size() -> u32 {
    size_of::<PopgunObstacle>() as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn popgun_client_create() -> *mut PopgunClient {
    catch_unwind(|| Box::into_raw(Box::new(PopgunClient::new()))).unwrap_or(ptr::null_mut())
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_destroy(client: *mut PopgunClient) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        drop(unsafe { Box::from_raw(client) });
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_rules_name(
    client: *mut PopgunClient,
    rules_name: *const c_char,
) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(name) = read_utf8(rules_name) else {
            return 0;
        };
        unsafe { &mut *client }.set_rules_name(name);
        1
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_player_name(
    client: *mut PopgunClient,
    player_name: *const c_char,
) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(name) = read_utf8(player_name) else {
            return 0;
        };
        unsafe { &mut *client }.set_player_name(name);
        1
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_connect(
    client: *mut PopgunClient,
    addr: *const c_char,
) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(addr_str) = read_utf8(addr) else {
            return 0;
        };
        let c = unsafe { &mut *client };
        match c.connect(addr_str) {
            Ok(()) => 1,
            Err(_) => 0,
        }
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_disconnect(client: *mut PopgunClient) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.disconnect();
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_poll(client: *mut PopgunClient, dt: f64) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.poll(dt);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_move_override_3d(
    client: *mut PopgunClient,
    x: f32,
    y: f32,
    z: f32,
) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_move_override_3d(x, y, z);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_clear_move_override(client: *mut PopgunClient) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.clear_move_override();
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_aim_override(client: *mut PopgunClient, x: f32, y: f32) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_aim_override(x, y);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_clear_aim_override(client: *mut PopgunClient) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.clear_aim_override();
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_fire_input(client: *mut PopgunClient, pressed: u8) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_fire_input(pressed != 0);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_boost_input(client: *mut PopgunClient, pressed: u8) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_boost_input(pressed != 0);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_drift_input(client: *mut PopgunClient, pressed: u8) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_drift_input(pressed != 0);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_missile_input(client: *mut PopgunClient, pressed: u8) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_missile_input(pressed != 0);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_space_shield_cmd(client: *mut PopgunClient, cmd: u8) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_space_shield_cmd(cmd);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_space_roll(client: *mut PopgunClient, roll_rad: f32) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_space_roll(roll_rad);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_space_missile_target(
    client: *mut PopgunClient,
    owner_id: u32,
) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_space_missile_target(owner_id);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_space_nose(
    client: *mut PopgunClient,
    oct_x: f32,
    oct_y: f32,
) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_space_nose(oct_x, oct_y);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_fps_input(
    client: *mut PopgunClient,
    move_forward: i8,
    move_right: i8,
    yaw_mrad: i16,
    pitch_mrad: i16,
    buttons: u8,
    weapon: u8,
    character: u8,
) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.set_fps_input(FpsControlInput {
            move_forward,
            move_right,
            yaw_mrad,
            pitch_mrad,
            buttons,
            client_tick: None,
            weapon,
            character,
        });
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_clear_fps_input(client: *mut PopgunClient) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.clear_fps_input();
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_configure_bots(
    client: *mut PopgunClient,
    count: u32,
    difficulty: u8,
) {
    if client.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        unsafe { &mut *client }.configure_bots(count, difficulty);
    }));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_bot_count(client: *const PopgunClient) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { &*client }.bot_count())).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_is_connected(client: *const PopgunClient) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        u8::from(unsafe { &*client }.is_connected())
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_is_connecting(client: *const PopgunClient) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        u8::from(unsafe { &*client }.is_connecting())
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_player_id(client: *const PopgunClient) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { &*client }.player_id())).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_snapshot_tick(client: *const PopgunClient) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { &*client }.snapshot_tick())).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_status_text(
    client: *const PopgunClient,
    buf: *mut u8,
    cap: u32,
) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let text = unsafe { &*client }.status_text();
        write_utf8_buf(text, buf, cap)
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_map_name(
    client: *const PopgunClient,
    buf: *mut u8,
    cap: u32,
) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let text = unsafe { &*client }.map_name();
        write_utf8_buf(text, buf, cap)
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_map_hash(client: *const PopgunClient) -> u64 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { &*client }.map_hash())).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_map_epoch(client: *const PopgunClient) -> u16 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { &*client }.map_epoch())).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_entities(
    client: *const PopgunClient,
    out_buf: *mut PopgunEntity,
    max_count: u32,
) -> u32 {
    if client.is_null() || out_buf.is_null() || max_count == 0 {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let c = unsafe { &*client };
        let own_id = c.player_id();
        let src = c.entities();
        let count = src.len().min(max_count as usize);
        // The client does not expose its codec; only the carriers map (always `space`) needs the check.
        #[cfg(feature = "genre-space")]
        let space_codec = rules_space::carriers::is_carriers_map(c.map_name(), c.map_hash())
            .then(|| genre::lookup_genre("space").ok())
            .flatten();
        #[cfg(feature = "genre-space")]
        let controllable =
            |e: &genre::DecodedEntity| space_codec.is_none_or(|k| k.is_controllable_own(e));
        #[cfg(not(feature = "genre-space"))]
        let controllable = |_: &genre::DecodedEntity| true;
        for (i, e) in src.iter().take(count).enumerate() {
            let entry = PopgunEntity {
                id: e.id,
                x: e.x,
                y: e.y,
                z: e.z,
                yaw: e.yaw,
                pitch: e.pitch,
                hp: e.hp,
                shield: e.shield,
                owner: e.owner,
                team: e.team,
                alive: u8::from(e.alive),
                is_own: u8::from(own_id != 0 && e.owner == own_id && controllable(e)),
                is_bot: u8::from(c.is_local_bot_owner(e.owner)),
                shot_seq: e.shot_seq,
                weapon: e.weapon,
                character: e.character,
                aux: e.aux,
            };
            unsafe {
                out_buf.add(i).write(entry);
            }
        }
        count as u32
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_net_stats(
    client: *const PopgunClient,
    out_stats: *mut PopgunNetStats,
) -> u8 {
    if client.is_null() || out_stats.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let s = unsafe { &*client }.net_stats();
        let stats = PopgunNetStats {
            rtt_ms: s.rtt_ms,
            packet_loss: s.packet_loss,
            rx_kbps: s.rx_kbps,
            tx_kbps: s.tx_kbps,
            snapshot_hz: s.snapshot_hz,
            input_hz: s.input_hz,
            snapshot_tick: s.snapshot_tick,
            server_tick_hz: s.server_tick_hz,
            connected: u8::from(s.connected),
            connecting: u8::from(s.connecting),
            _pad: [0; 8],
        };
        unsafe {
            out_stats.write(stats);
        }
        1
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_send_moba_command(
    client: *mut PopgunClient,
    cmd_kind: u8,
    arg0: i32,
    arg1: i32,
    arg2: i32,
) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        u8::from(unsafe { &mut *client }.send_moba_command(cmd_kind, arg0, arg1, arg2))
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_moba_hud(
    client: *const PopgunClient,
    out_hud: *mut PopgunMobaHud,
    out_size: u32,
) -> u8 {
    if client.is_null() || out_hud.is_null() || out_size as usize != size_of::<PopgunMobaHud>() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(hud) = unsafe { &*client }.moba_hud() else {
            return 0;
        };
        unsafe {
            out_hud.write(*hud);
        }
        1
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_obstacles(
    out_buf: *mut PopgunObstacle,
    max_count: u32,
) -> u32 {
    #[cfg(feature = "genre-space")]
    {
        catch_unwind(AssertUnwindSafe(|| {
            let obstacles = rules_space::default_arena_obstacles();
            if out_buf.is_null() || max_count == 0 {
                return obstacles.len() as u32;
            }
            let count = obstacles.len().min(max_count as usize);
            for (i, o) in obstacles.iter().take(count).enumerate() {
                let item = PopgunObstacle {
                    x: o.center[0],
                    y: o.center[1],
                    z: o.center[2],
                    radius: o.radius,
                    kind: u32::from(!o.is_station),
                };
                unsafe {
                    out_buf.add(i).write(item);
                }
            }
            count as u32
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (out_buf, max_count);
        0
    }
}

/// Returns 1 if a ship of `team` at `(x, y, z)` (server metres) can request carrier docking
/// (inside own hangar footprint, or within the exterior bay mouth cone with clear hull and
/// asteroid line of approach); returns 0 otherwise, on non-finite input, panic, or without
/// `genre-space`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_can_request_dock(team: u8, x: f32, y: f32, z: f32) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if ![x, y, z].iter().all(|c| c.is_finite()) {
            return 0;
        }
        catch_unwind(AssertUnwindSafe(|| {
            u8::from(rules_space::can_request_dock(team, [x, y, z].into()))
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (team, x, y, z);
        0
    }
}

/// Resolves one ship step `from -> to` (server metres) against the carrier hulls with the same
/// routine as the authoritative server step. Stateless: touches no client or world state.
///
/// Returns 1 on contact and writes the pushed-out position and the unit hull normal (server
/// axes); returns 0 on a free step, null/non-finite input, panic, or without `genre-space`.
///
/// # Safety
/// `out_pos_xyz` and `out_normal_xyz` must each be null or valid for writing 3 `f32`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_carrier_contact(
    from_x: f32,
    from_y: f32,
    from_z: f32,
    to_x: f32,
    to_y: f32,
    to_z: f32,
    out_pos_xyz: *mut f32,
    out_normal_xyz: *mut f32,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        let coords = [from_x, from_y, from_z, to_x, to_y, to_z];
        if out_pos_xyz.is_null()
            || out_normal_xyz.is_null()
            || !coords.iter().all(|c| c.is_finite())
        {
            return 0;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let from: [f32; 3] = [from_x, from_y, from_z];
            let to: [f32; 3] = [to_x, to_y, to_z];
            let Some(hit) = rules_space::resolve_carrier_contact(
                from.into(),
                to.into(),
                rules_space::DEFAULT_SHIP_RADIUS,
            ) else {
                return 0;
            };
            unsafe {
                out_pos_xyz
                    .cast::<[f32; 3]>()
                    .write_unaligned(hit.position.into());
                out_normal_xyz
                    .cast::<[f32; 3]>()
                    .write_unaligned(hit.normal.into());
            }
            1
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (
            from_x,
            from_y,
            from_z,
            to_x,
            to_y,
            to_z,
            out_pos_xyz,
            out_normal_xyz,
        );
        0
    }
}

/// Stateless ray `from -> to` (server metres) against the carrier hulls.
///
/// Returns 1 on a hit and writes the hit point and unit hull normal (3 `f32` each, server axes)
/// and the hit hull's team (`1` Aurora, `2` Bastion); returns 0 on a miss, any null pointer,
/// non-finite input, panic, or without `genre-space`.
///
/// # Safety
/// Each pointer must be null or valid for reading (`from_xyz`, `to_xyz`: 3 `f32`) or writing
/// (`out_hit_xyz`, `out_normal_xyz`: 3 `f32`; `out_team`: 1 `u8`).
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_carrier_raycast(
    from_xyz: *const f32,
    to_xyz: *const f32,
    out_hit_xyz: *mut f32,
    out_normal_xyz: *mut f32,
    out_team: *mut u8,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if from_xyz.is_null()
            || to_xyz.is_null()
            || out_hit_xyz.is_null()
            || out_normal_xyz.is_null()
            || out_team.is_null()
        {
            return 0;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let (from, to) = unsafe {
                (
                    from_xyz.cast::<[f32; 3]>().read_unaligned(),
                    to_xyz.cast::<[f32; 3]>().read_unaligned(),
                )
            };
            if !from.iter().chain(&to).all(|c| c.is_finite()) {
                return 0;
            }
            let Some(contact) = rules_space::carriers::raycast_hulls(from, to) else {
                return 0;
            };
            let hit: [f32; 3] = std::array::from_fn(|i| from[i] + (to[i] - from[i]) * contact.t);
            let team = match contact.hull {
                rules_space::carriers::Hull::Aurora => rules_space::TEAM_AURORA,
                rules_space::carriers::Hull::Bastion => rules_space::TEAM_BASTION,
            };
            unsafe {
                out_hit_xyz.cast::<[f32; 3]>().write_unaligned(hit);
                out_normal_xyz
                    .cast::<[f32; 3]>()
                    .write_unaligned(contact.normal.into());
                out_team.write(team);
            }
            1
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (from_xyz, to_xyz, out_hit_xyz, out_normal_xyz, out_team);
        0
    }
}

/// Returns 1 when `(x, y, z)` (server axes, metres) is within 10 m of an outer carrier subsystem
/// anchor on either hull and writes its unit mount normal (3 `f32`, server axes) to
/// `out_normal_xyz`; returns 0 on a miss, null pointer, non-finite input, panic, or without
/// `genre-space`.
///
/// # Safety
/// `out_normal_xyz` must be null or valid for writing 3 `f32`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_subsystem_mount_normal(
    x: f32,
    y: f32,
    z: f32,
    out_normal_xyz: *mut f32,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if out_normal_xyz.is_null() {
            return 0;
        }
        catch_unwind(AssertUnwindSafe(|| {
            if !x.is_finite() || !y.is_finite() || !z.is_finite() {
                return 0;
            }
            let Some(normal) = rules_space::carriers::outer_mount_normal([x, y, z].into()) else {
                return 0;
            };
            unsafe {
                out_normal_xyz
                    .cast::<[f32; 3]>()
                    .write_unaligned(normal.to_array());
            }
            1
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (x, y, z, out_normal_xyz);
        0
    }
}

#[cfg_attr(not(target_arch = "wasm32"), allow(dead_code))]
unsafe fn ffi_connect_pump(client: *mut PopgunClient) -> u8 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        match unsafe { &mut *client }.connect_pump() {
            Ok(()) => 1,
            Err(_) => 0,
        }
    }))
    .unwrap_or(0)
}

#[cfg_attr(not(target_arch = "wasm32"), allow(dead_code))]
unsafe fn ffi_push_packet(client: *mut PopgunClient, channel: u8, data: *const u8, len: u32) -> u8 {
    if client.is_null() || data.is_null() || len == 0 {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let slice = unsafe { std::slice::from_raw_parts(data, len as usize) };
        match unsafe { &mut *client }.push_packet(channel, slice) {
            Ok(()) => 1,
            Err(_) => 0,
        }
    }))
    .unwrap_or(0)
}

#[cfg_attr(not(target_arch = "wasm32"), allow(dead_code))]
unsafe fn ffi_pop_packet(
    client: *mut PopgunClient,
    out_channel: *mut u8,
    out_buf: *mut u8,
    cap: u32,
) -> i32 {
    if client.is_null() || out_channel.is_null() || (cap > 0 && out_buf.is_null()) {
        return i32::MIN;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let c = unsafe { &mut *client };
        let ch = unsafe { &mut *out_channel };
        let buf = if cap == 0 {
            &mut []
        } else {
            unsafe { std::slice::from_raw_parts_mut(out_buf, cap as usize) }
        };
        c.pop_packet(ch, buf)
    }))
    .unwrap_or(i32::MIN)
}

#[cfg_attr(not(target_arch = "wasm32"), allow(dead_code))]
unsafe fn ffi_alloc(size: u32, align: u32) -> *mut u8 {
    if size == 0 {
        return ptr::null_mut();
    }
    let Ok(layout) = std::alloc::Layout::from_size_align(size as usize, align as usize) else {
        return ptr::null_mut();
    };
    unsafe { std::alloc::alloc(layout) }
}

#[cfg_attr(not(target_arch = "wasm32"), allow(dead_code))]
unsafe fn ffi_free(ptr: *mut u8, size: u32, align: u32) {
    if ptr.is_null() || size == 0 {
        return;
    }
    let Ok(layout) = std::alloc::Layout::from_size_align(size as usize, align as usize) else {
        return;
    };
    unsafe { std::alloc::dealloc(ptr, layout) };
}

#[cfg(target_arch = "wasm32")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_connect_pump(client: *mut PopgunClient) -> u8 {
    unsafe { ffi_connect_pump(client) }
}

#[cfg(target_arch = "wasm32")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_push_packet(
    client: *mut PopgunClient,
    channel: u8,
    data: *const u8,
    len: u32,
) -> u8 {
    unsafe { ffi_push_packet(client, channel, data, len) }
}

#[cfg(target_arch = "wasm32")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_pop_packet(
    client: *mut PopgunClient,
    out_channel: *mut u8,
    out_buf: *mut u8,
    cap: u32,
) -> i32 {
    unsafe { ffi_pop_packet(client, out_channel, out_buf, cap) }
}

#[cfg(target_arch = "wasm32")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_alloc(size: u32, align: u32) -> *mut u8 {
    unsafe { ffi_alloc(size, align) }
}

#[cfg(target_arch = "wasm32")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_free(ptr: *mut u8, size: u32, align: u32) {
    unsafe { ffi_free(ptr, size, align) }
}

#[cfg(all(test, feature = "genre-space"))]
mod pump_tests {
    use std::ffi::CString;
    use std::ptr;

    use protocol::{Control, EntityState, FullSnapshot, Input, Welcome};
    use sim::FieldWriter;

    use crate::*;

    fn make_space_entity(id: u64, x: f32, owner: u32) -> EntityState {
        let mut fw = FieldWriter::default();
        fw.write_f32(x);
        fw.write_f32(0.0);
        fw.write_f32(0.0);
        fw.write_u32(owner);
        fw.write_f32(100.0);
        fw.write_f32(50.0);
        fw.write_u8(1);
        fw.write_u8(1);
        fw.write_u8(0);
        fw.write_f32(0.0);
        for _ in 0..4 {
            fw.write_u8(255);
        }
        fw.write_u8(0);
        EntityState {
            id,
            data: fw.as_bytes().to_vec(),
        }
    }

    fn pop_all_packets(client: *mut PopgunClient) -> Vec<(u8, Vec<u8>)> {
        let mut out = Vec::new();
        let mut buf = vec![0u8; 4096];
        loop {
            let mut ch = 0xFFu8;
            let n =
                unsafe { ffi_pop_packet(client, &raw mut ch, buf.as_mut_ptr(), buf.len() as u32) };
            if n <= 0 {
                break;
            }
            out.push((ch, buf[..n as usize].to_vec()));
        }
        out
    }

    #[test]
    fn pump_lifecycle_handshake_snapshots_and_inputs() {
        unsafe {
            let client = popgun_client_create();
            let rules = CString::new("space").expect("cstring");
            let name = CString::new("PilotWeb").expect("cstring");
            assert_eq!(popgun_client_set_rules_name(client, rules.as_ptr()), 1);
            assert_eq!(popgun_client_set_player_name(client, name.as_ptr()), 1);
            assert_eq!(ffi_connect_pump(client), 1);

            popgun_client_poll(client, 0.016);
            let pkts = pop_all_packets(client);
            assert_eq!(pkts.len(), 2);
            assert_eq!(pkts[0].0, 0);
            assert_eq!(
                protocol::decode::<Control>(&pkts[0].1).expect("set name"),
                Control::SetPlayerName {
                    name: "PilotWeb".to_owned(),
                }
            );
            assert_eq!(pkts[1].0, 0);
            assert!(matches!(
                protocol::decode::<Control>(&pkts[1].1).expect("hello"),
                Control::Hello(h) if h.rules_name == "space"
            ));

            let welcome = protocol::encode(&Control::Welcome(Welcome {
                player_id: 11,
                server_tick: 5,
                tick_hz: 30,
                map_name: "orbital".to_owned(),
                map_hash: 0x1234,
                map_epoch: 2,
            }));
            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(popgun_client_is_connected(client), 1);
            assert_eq!(popgun_client_get_player_id(client), 11);

            // Push out-of-order snapshots: tick 10 first, then stale tick 9.
            let snap10 = protocol::encode(&FullSnapshot {
                tick: 10,
                map_epoch: 2,
                entities: vec![make_space_entity(1, 100.0, 11)],
            });
            let snap9 = protocol::encode(&FullSnapshot {
                tick: 9,
                map_epoch: 2,
                entities: vec![make_space_entity(1, 90.0, 11)],
            });
            assert_eq!(
                ffi_push_packet(client, 1, snap10.as_ptr(), snap10.len() as u32),
                1
            );
            assert_eq!(
                ffi_push_packet(client, 1, snap9.as_ptr(), snap9.len() as u32),
                1
            );

            popgun_client_set_move_override_3d(client, 1.0, 0.0, 0.5);
            popgun_client_set_fire_input(client, 1);
            popgun_client_poll(client, 0.05);

            assert_eq!(popgun_client_get_snapshot_tick(client), 10);
            let mut ents = [PopgunEntity::default(); 4];
            assert_eq!(popgun_client_get_entities(client, ents.as_mut_ptr(), 4), 1);
            assert!((ents[0].x - 100.0).abs() < 1e-4);

            let out = pop_all_packets(client);
            assert!(
                out.iter().any(|(ch, bytes)| {
                    *ch == 1 && protocol::decode::<Input<rules_space::SpaceInput>>(bytes).is_ok()
                }),
                "expected encoded Input packet on channel 1, got: {out:?}"
            );

            popgun_client_destroy(client);
        }
    }

    #[test]
    fn pump_ping_pong_updates_rtt_ms() {
        unsafe {
            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);
            let _ = pop_all_packets(client);

            let welcome = protocol::encode(&Control::Welcome(Welcome {
                player_id: 3,
                server_tick: 1,
                tick_hz: 30,
                map_name: "orbital".to_owned(),
                map_hash: 0,
                map_epoch: 0,
            }));
            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);

            // Advance past 1.0s ping interval.
            popgun_client_poll(client, 1.0);
            let pkts = pop_all_packets(client);
            let ping_time = pkts
                .iter()
                .find_map(|(ch, bytes)| {
                    if *ch == 0 {
                        match protocol::decode::<Control>(bytes) {
                            Ok(Control::Ping { client_time }) => Some(client_time),
                            _ => None,
                        }
                    } else {
                        None
                    }
                })
                .expect("expected Control::Ping after 1s");

            // Simulate 42ms round-trip before Pong arrives.
            let pong = protocol::encode(&Control::Pong {
                client_time: ping_time,
                server_tick: 20,
            });
            assert_eq!(
                ffi_push_packet(client, 0, pong.as_ptr(), pong.len() as u32),
                1
            );
            popgun_client_poll(client, 0.042);

            let mut stats = PopgunNetStats::default();
            assert_eq!(popgun_client_get_net_stats(client, &raw mut stats), 1);
            assert!(
                (stats.rtt_ms - 42.0).abs() <= 2.0,
                "expected rtt_ms ~42ms, got {}",
                stats.rtt_ms
            );

            popgun_client_destroy(client);
        }
    }

    #[test]
    fn pump_small_buffer_probe_is_non_destructive() {
        unsafe {
            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);

            let mut ch = 99u8;
            let probe = ffi_pop_packet(client, &raw mut ch, ptr::null_mut(), 0);
            assert!(probe < 0, "expected negative needed length, got {probe}");
            let expected_len = (-probe) as usize;

            let mut tiny = [0u8; 1];
            let probe2 = ffi_pop_packet(client, &raw mut ch, tiny.as_mut_ptr(), 1);
            assert_eq!(probe2, probe);

            let mut buf = vec![0u8; expected_len];
            let popped = ffi_pop_packet(client, &raw mut ch, buf.as_mut_ptr(), buf.len() as u32);
            assert_eq!(popped, expected_len as i32);
            assert_eq!(ch, 0);
            assert!(matches!(
                protocol::decode::<Control>(&buf).expect("hello"),
                Control::Hello(_)
            ));

            popgun_client_destroy(client);
        }
    }

    #[test]
    fn pump_disconnect_preserves_orphan_leave_until_drained_or_reconnected() {
        unsafe {
            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);
            let _ = pop_all_packets(client);

            popgun_client_disconnect(client);

            let mut ch = 99u8;
            let mut buf = [0u8; 64];
            let n = ffi_pop_packet(client, &raw mut ch, buf.as_mut_ptr(), buf.len() as u32);
            assert!(n > 0);
            assert_eq!(ch, 0);
            assert_eq!(
                protocol::decode::<Control>(&buf[..n as usize]).expect("leave"),
                Control::Leave
            );
            // Queue is now empty.
            assert_eq!(
                ffi_pop_packet(client, &raw mut ch, buf.as_mut_ptr(), buf.len() as u32),
                0
            );

            // Reconnect, disconnect without draining Leave, then connect_pump again:
            // the stale orphan Leave must be cleared.
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);
            let _ = pop_all_packets(client);
            popgun_client_disconnect(client);
            assert_eq!(ffi_connect_pump(client), 1);
            assert_eq!(
                ffi_pop_packet(client, &raw mut ch, buf.as_mut_ptr(), buf.len() as u32),
                0
            );

            // Overflow disconnect while an undrained Hello sits in tx_reliable must NOT
            // misreport that stale Hello as an orphan Leave.
            popgun_client_poll(client, 0.016); // queues Hello
            let oversized = vec![0xAAu8; (1024 * 1024) + 1];
            assert_eq!(
                ffi_push_packet(client, 0, oversized.as_ptr(), oversized.len() as u32),
                0
            );
            popgun_client_poll(client, 0.016); // sees disconnected pump -> drops session
            assert_eq!(
                ffi_pop_packet(client, &raw mut ch, buf.as_mut_ptr(), buf.len() as u32),
                0
            );

            popgun_client_destroy(client);
        }
    }

    #[test]
    fn pump_malformed_inputs_and_invalid_ffi_args_never_panic() {
        unsafe {
            assert!(ffi_alloc(0, 8).is_null());
            assert!(ffi_alloc(16, 3).is_null());
            ffi_free(ptr::null_mut(), 16, 8);
            ffi_free(ptr::null_mut(), 0, 8);

            let mem = ffi_alloc(32, 8);
            assert!(!mem.is_null());
            ffi_free(mem, 32, 8);

            assert_eq!(ffi_connect_pump(ptr::null_mut()), 0);
            assert_eq!(ffi_push_packet(ptr::null_mut(), 0, ptr::null(), 0), 0);
            let mut ch = 0u8;
            assert_eq!(
                ffi_pop_packet(ptr::null_mut(), &raw mut ch, ptr::null_mut(), 0),
                i32::MIN
            );

            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            assert_eq!(ffi_push_packet(client, 0, ptr::null(), 0), 0);
            assert_eq!(ffi_push_packet(client, 0, ptr::null(), 4), 0);
            assert_eq!(
                ffi_pop_packet(client, ptr::null_mut(), ptr::null_mut(), 0),
                i32::MIN
            );
            assert_eq!(
                ffi_pop_packet(client, &raw mut ch, ptr::null_mut(), 16),
                i32::MIN
            );

            let garbage = [0xFFu8, 0x00, 0xAB, 0xCD, 0xEF];
            assert_eq!(
                ffi_push_packet(client, 99, garbage.as_ptr(), garbage.len() as u32),
                0
            );
            assert_eq!(
                ffi_push_packet(client, 0, garbage.as_ptr(), garbage.len() as u32),
                1
            );
            assert_eq!(
                ffi_push_packet(client, 1, garbage.as_ptr(), garbage.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);

            popgun_client_destroy(client);
        }
    }
}
