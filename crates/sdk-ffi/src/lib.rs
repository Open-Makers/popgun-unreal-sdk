#![allow(clippy::missing_safety_doc)]

pub mod abi;
#[cfg(feature = "genre-space")]
mod bot_ai;
#[cfg(all(test, feature = "genre-space"))]
mod bot_ai_tests;
#[cfg(feature = "genre-space")]
mod bot_steering;
mod client;
#[cfg(test)]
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
                is_own: u8::from(own_id != 0 && e.owner == own_id),
                is_bot: u8::from(c.is_local_bot_owner(e.owner)),
                shot_seq: e.shot_seq,
                weapon: e.weapon,
                character: e.character,
                _pad: 0,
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
