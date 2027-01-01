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

fn write_utf8_buf_exact(text: &str, buf: *mut u8, cap: u32) -> u32 {
    if buf.is_null() || (cap as usize) <= text.len() {
        return 0;
    }
    write_utf8_buf(text, buf, cap)
}

fn format_sha256_hex(digest: &[u8; 32]) -> [u8; 64] {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let mut out = [0u8; 64];
    for (i, &b) in digest.iter().enumerate() {
        out[i * 2] = HEX[(b >> 4) as usize];
        out[i * 2 + 1] = HEX[(b & 0x0f) as usize];
    }
    out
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
pub unsafe extern "C" fn popgun_client_get_map_file_url(
    client: *const PopgunClient,
    buf: *mut u8,
    cap: u32,
) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(mf) = unsafe { &*client }.map_file() else {
            return 0;
        };
        write_utf8_buf_exact(&mf.url, buf, cap)
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_map_file_sha256(
    client: *const PopgunClient,
    buf: *mut u8,
    cap: u32,
) -> u32 {
    if client.is_null() || buf.is_null() || cap < 65 {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(mf) = unsafe { &*client }.map_file() else {
            return 0;
        };
        let hex = format_sha256_hex(&mf.sha256);
        unsafe {
            ptr::copy_nonoverlapping(hex.as_ptr(), buf, 64);
            *buf.add(64) = 0;
        }
        64
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_map_file_size(client: *const PopgunClient) -> u32 {
    if client.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        unsafe { &*client }.map_file().map_or(0, |mf| mf.size)
    }))
    .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_verify_map_file(
    client: *const PopgunClient,
    ptr: *const u8,
    len: u32,
) -> u8 {
    if client.is_null() || (ptr.is_null() && len > 0) {
        return 4;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some(mf) = unsafe { &*client }.map_file() else {
            return 1;
        };
        let bytes = if len == 0 {
            &[]
        } else {
            unsafe { std::slice::from_raw_parts(ptr, len as usize) }
        };
        match mf.verify(bytes) {
            Ok(()) => 0,
            Err(protocol::MapFileError::SizeMismatch) => 2,
            Err(protocol::MapFileError::HashMismatch) => 3,
            Err(_) => 4,
        }
    }))
    .unwrap_or(4)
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
        #[cfg(feature = "genre-space")]
        let space_codec = (c.rules_name() == "space")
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

/// Reads a numeric or boolean value from the server's `Control::GameConfig` TOML by dotted path
/// (e.g. `"assault.torpedo.max_ammo"`).
///
/// Integers are converted to `f64`, booleans to `1.0`/`0.0`, floats returned as-is.
/// Return codes:
/// - `0`: ok (`*out` written)
/// - `1`: no game config received yet
/// - `2`: key missing (or an intermediate segment is not a table)
/// - `3`: wrong value type (string, array, table, or datetime)
/// - `4`: bad argument (null `client`/`key`/`out`, or `key` is not valid UTF-8)
///
/// On any non-zero return code `*out` is left untouched.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `key` must be null or a
/// NUL-terminated string; `out` must be null or valid for writing one `f64`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_config_f64(
    client: *const PopgunClient,
    key: *const c_char,
    out: *mut f64,
) -> u8 {
    if client.is_null() || key.is_null() || out.is_null() {
        return 4;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Ok(key_str) = unsafe { CStr::from_ptr(key) }.to_str() else {
            return 4;
        };
        let Some(cfg) = unsafe { &*client }.game_config() else {
            return 1;
        };
        match session::lookup_config_f64(cfg, key_str) {
            Ok(v) => {
                unsafe {
                    out.write(v);
                }
                0
            }
            Err(code) => code,
        }
    }))
    .unwrap_or(4)
}

/// Reads the latest server-authoritative space ammo counts (`missiles`, `torpedoes`) received via
/// `Control::RulesData` for the owning player.
///
/// Return codes:
/// - `0`: ok (`*out_missiles` and `*out_torpedoes` written)
/// - `1`: no ammo update received yet
/// - `4`: bad argument (null `client`, `out_missiles`, or `out_torpedoes`)
///
/// On any non-zero return code the output pointers are left untouched.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `out_missiles` and `out_torpedoes`
/// must each be null or valid for writing one `u8`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_get_space_ammo(
    client: *const PopgunClient,
    out_missiles: *mut u8,
    out_torpedoes: *mut u8,
) -> u8 {
    if client.is_null() || out_missiles.is_null() || out_torpedoes.is_null() {
        return 4;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let Some((missiles, torpedoes)) = unsafe { &*client }.space_ammo() else {
            return 1;
        };
        unsafe {
            out_missiles.write(missiles);
            out_torpedoes.write(torpedoes);
        }
        0
    }))
    .unwrap_or(4)
}

/// Parses, validates, and stores the active map file bytes on `client` using the codec for the
/// client's configured genre (`rules_name`).
///
/// Bots-only clients must also call this with the downloaded map bytes so local bots can step.
///
/// Return codes:
/// - `0`: ok (map stored on `client`)
/// - `1`: parse/validate error, or the client's genre has no map codec
/// - `2`: content hash mismatch against the welcomed session's `map_hash` (map not stored)
/// - `4`: bad argument (null `client`, or null `ptr` with `len > 0`) or panic
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `ptr` must be valid for reading `len`
/// bytes when `len > 0`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_client_set_map_bytes(
    client: *mut PopgunClient,
    ptr: *const u8,
    len: u32,
) -> u8 {
    if client.is_null() || (len > 0 && ptr.is_null()) {
        return 4;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let bytes = if len == 0 {
            &[]
        } else {
            unsafe { std::slice::from_raw_parts(ptr, len as usize) }
        };
        unsafe { &mut *client }.set_map_bytes(bytes)
    }))
    .unwrap_or(4)
}

/// Copies up to `max_count` map obstacles from `client`'s loaded Space map into `out_buf`.
///
/// Pass `out_buf = NULL` or `max_count = 0` to query the total obstacle count.
/// Returns `u32::MAX` (`0xFFFFFFFF`) when `client` is null, no Space map is loaded on `client`,
/// on panic, or without `genre-space`.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `out_buf` must be null or valid for
/// writing `max_count` `PopgunObstacle` entries.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_obstacles(
    client: *const PopgunClient,
    out_buf: *mut PopgunObstacle,
    max_count: u32,
) -> u32 {
    #[cfg(feature = "genre-space")]
    {
        if client.is_null() {
            return u32::MAX;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let Some(map) = unsafe { &*client }.space_map() else {
                return u32::MAX;
            };
            let obstacles = map.obstacles();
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
        .unwrap_or(u32::MAX)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (client, out_buf, max_count);
        u32::MAX
    }
}

/// Returns 1 if a ship of `team` at `(x, y, z)` (server metres) can request carrier docking on
/// `client`'s loaded Space map (inside own hangar footprint, or within the exterior bay mouth cone
/// with clear hull and asteroid line of approach); returns 0 otherwise, on non-finite input, or
/// panic; returns `POPGUN_SPACE_NO_MAP` (2) when `client` is null, no Space map is loaded on
/// `client`, or without `genre-space`. Callers must test `== 1` for success.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_can_request_dock(
    client: *const PopgunClient,
    team: u8,
    x: f32,
    y: f32,
    z: f32,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if ![x, y, z].iter().all(|c| c.is_finite()) {
            return 0;
        }
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let Some(map) = unsafe { &*client }.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            u8::from(map.can_request_dock(team, [x, y, z].into()))
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (client, team, x, y, z);
        POPGUN_SPACE_NO_MAP
    }
}

/// Resolves one ship step `from -> to` (server metres) against the carrier hulls of `client`'s
/// loaded Space map with the same routine as the authoritative server step.
///
/// Returns 1 on contact and writes the pushed-out position and the unit hull normal (server
/// axes); returns 0 on a free step, null output pointers, non-finite input, or panic; returns
/// `POPGUN_SPACE_NO_MAP` (2) when `client` is null, no Space map is loaded on `client`, or without
/// `genre-space`. Callers must test `== 1` for contact.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `out_pos_xyz` and `out_normal_xyz`
/// must each be null or valid for writing 3 `f32`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_carrier_contact(
    client: *const PopgunClient,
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
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let Some(map) = unsafe { &*client }.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            let from: [f32; 3] = [from_x, from_y, from_z];
            let to: [f32; 3] = [to_x, to_y, to_z];
            let Some(hit) = map.resolve_carrier_contact(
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
            client,
            from_x,
            from_y,
            from_z,
            to_x,
            to_y,
            to_z,
            out_pos_xyz,
            out_normal_xyz,
        );
        POPGUN_SPACE_NO_MAP
    }
}

/// Raycast `from -> to` (server metres) against the carrier hulls of `client`'s loaded Space map.
///
/// Returns 1 on a hit and writes the hit point and unit hull normal (3 `f32` each, server axes)
/// and the hit hull's team (`1` Aurora, `2` Bastion); returns 0 on a miss, null input/output
/// pointers, non-finite input, or panic; returns `POPGUN_SPACE_NO_MAP` (2) when `client` is null,
/// no Space map is loaded on `client`, or without `genre-space`. Callers must test `== 1` for a hit.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; each other pointer must be null or
/// valid for reading (`from_xyz`, `to_xyz`: 3 `f32`) or writing (`out_hit_xyz`, `out_normal_xyz`:
/// 3 `f32`; `out_team`: 1 `u8`).
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_carrier_raycast(
    client: *const PopgunClient,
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
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let Some(map) = unsafe { &*client }.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            let (from, to) = unsafe {
                (
                    from_xyz.cast::<[f32; 3]>().read_unaligned(),
                    to_xyz.cast::<[f32; 3]>().read_unaligned(),
                )
            };
            if !from.iter().chain(&to).all(|c| c.is_finite()) {
                return 0;
            }
            let Some(contact) = map.raycast_hulls(from, to) else {
                return 0;
            };
            let hit: [f32; 3] = std::array::from_fn(|i| from[i] + (to[i] - from[i]) * contact.t);
            let team = map.team_of_hull(contact.hull);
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
        let _ = (
            client,
            from_xyz,
            to_xyz,
            out_hit_xyz,
            out_normal_xyz,
            out_team,
        );
        POPGUN_SPACE_NO_MAP
    }
}

/// Returns 1 when `(x, y, z)` (server axes, metres) is within 10 m of an outer carrier subsystem
/// anchor on either hull of `client`'s loaded Space map and writes its unit mount normal (3 `f32`,
/// server axes) to `out_normal_xyz`; returns 0 on a miss, null `out_normal_xyz`, non-finite input,
/// or panic; returns `POPGUN_SPACE_NO_MAP` (2) when `client` is null, no Space map is loaded on
/// `client`, or without `genre-space`. Callers must test `== 1` for a hit.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `out_normal_xyz` must be null or valid
/// for writing 3 `f32`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_subsystem_mount_normal(
    client: *const PopgunClient,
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
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            if !x.is_finite() || !y.is_finite() || !z.is_finite() {
                return 0;
            }
            let Some(map) = unsafe { &*client }.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            let Some(normal) = map.outer_mount_normal([x, y, z].into()) else {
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
        let _ = (client, x, y, z, out_normal_xyz);
        POPGUN_SPACE_NO_MAP
    }
}

/// Writes the carrier hull origin (`out_origin_xyz`, 3 `f32` in server metres/axes) and yaw angle
/// (`out_yaw_rad`, radians in the horizontal plane where `0` faces server `-Z` / UE `+X` and
/// positive rotates toward server `+X` / UE `+Y` around server `+Y`, matching UE `FRotator(0, deg, 0)`)
/// for `team` (`1` Aurora, `2` Bastion) from `client`'s loaded Space map.
///
/// Returns 1 on success; returns 0 on bad team, null output pointer, or panic; returns
/// `POPGUN_SPACE_NO_MAP` (2) when `client` is null, no Space map is loaded on `client`, or without
/// `genre-space`. Callers must test `== 1` for success.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `out_origin_xyz` must be null or valid
/// for writing 3 `f32`; `out_yaw_rad` must be null or valid for writing 1 `f32`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_carrier_pose(
    client: *const PopgunClient,
    team: u8,
    out_origin_xyz: *mut f32,
    out_yaw_rad: *mut f32,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if out_origin_xyz.is_null() || out_yaw_rad.is_null() {
            return 0;
        }
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let Some(map) = unsafe { &*client }.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            let hull = match team {
                rules_space::TEAM_AURORA => rules_space::carriers::Hull::Aurora,
                rules_space::TEAM_BASTION => rules_space::carriers::Hull::Bastion,
                _ => return 0,
            };
            let origin: [f32; 3] = map.carrier_origin(hull).into();
            let yaw = map.carrier_yaw_rad(hull);
            unsafe {
                out_origin_xyz.cast::<[f32; 3]>().write_unaligned(origin);
                out_yaw_rad.write_unaligned(yaw);
            }
            1
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (client, team, out_origin_xyz, out_yaw_rad);
        POPGUN_SPACE_NO_MAP
    }
}

/// Returns 1 if `(x, y, z)` (server metres) is within `assault.resupply_range` (from `client`'s
/// received `[game]` config) of `team`'s carrier rearm point on `client`'s loaded Space map;
/// returns 0 if outside, on bad team, non-finite input, or panic; returns `POPGUN_SPACE_NO_MAP`
/// (2) when `client` is null, no Space map is loaded on `client`, when `[game]` config (or its
/// `assault.resupply_range` key) has not been received, or without `genre-space`. Callers must
/// test `== 1` for inside.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_is_in_resupply_zone(
    client: *const PopgunClient,
    team: u8,
    x: f32,
    y: f32,
    z: f32,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if ![x, y, z].iter().all(|c| c.is_finite()) {
            return 0;
        }
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let c = unsafe { &*client };
            let Some(map) = c.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            let Some(range) = c
                .game_config()
                .and_then(|cfg| session::lookup_config_f64(cfg, "assault.resupply_range").ok())
                .map(|v| v as f32)
                .filter(|v| v.is_finite() && *v >= 0.0)
            else {
                return POPGUN_SPACE_NO_MAP;
            };
            if team != rules_space::TEAM_AURORA && team != rules_space::TEAM_BASTION {
                return 0;
            }
            u8::from(map.is_in_team_resupply_zone(team, [x, y, z].into(), range))
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (client, team, x, y, z);
        POPGUN_SPACE_NO_MAP
    }
}

/// Writes the arena radius in server metres from `client`'s loaded Space map into `out_m`.
/// Returns 1 on success, 0 on null `out_m` or panic, or `POPGUN_SPACE_NO_MAP` (2) when `client`
/// is null, no Space map is loaded on `client`, or without `genre-space`. Callers must test `== 1`
/// for success.
///
/// # Safety
/// `client` must be null or a valid `PopgunClient` pointer; `out_m` must be null or valid for
/// writing 1 `f32`.
#[cfg(not(target_arch = "wasm32"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn popgun_space_arena_radius(
    client: *const PopgunClient,
    out_m: *mut f32,
) -> u8 {
    #[cfg(feature = "genre-space")]
    {
        if out_m.is_null() {
            return 0;
        }
        if client.is_null() {
            return POPGUN_SPACE_NO_MAP;
        }
        catch_unwind(AssertUnwindSafe(|| {
            let Some(map) = unsafe { &*client }.space_map() else {
                return POPGUN_SPACE_NO_MAP;
            };
            unsafe {
                out_m.write_unaligned(map.arena_radius());
            }
            1
        }))
        .unwrap_or(0)
    }
    #[cfg(not(feature = "genre-space"))]
    {
        let _ = (client, out_m);
        POPGUN_SPACE_NO_MAP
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

    #[test]
    fn pump_map_file_getters_verify_and_clear_on_welcome_or_map_change() {
        unsafe {
            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);
            let _ = pop_all_packets(client);

            // No map file yet.
            let mut url_buf = [0u8; 128];
            let mut sha_buf = [0u8; 65];
            assert_eq!(
                popgun_client_get_map_file_url(client, url_buf.as_mut_ptr(), url_buf.len() as u32),
                0
            );
            assert_eq!(
                popgun_client_get_map_file_sha256(
                    client,
                    sha_buf.as_mut_ptr(),
                    sha_buf.len() as u32
                ),
                0
            );
            assert_eq!(popgun_client_get_map_file_size(client), 0);
            assert_eq!(popgun_client_verify_map_file(client, ptr::null(), 0), 1);
            assert_eq!(
                popgun_client_verify_map_file(ptr::null(), ptr::null(), 0),
                4
            );
            assert_eq!(popgun_client_verify_map_file(client, ptr::null(), 4), 4);

            // Receive Welcome + valid MapFile.
            let payload = b"pgmap-test-bytes-1234";
            let url = "https://cdn.example.com/maps/blacktide.pgmap";
            let mf = protocol::MapFile::new(url.to_owned(), payload).expect("valid map file");
            let expected_hex: String = mf.sha256.iter().map(|b| format!("{b:02x}")).collect();

            let welcome = protocol::encode(&Control::Welcome(Welcome {
                player_id: 1,
                server_tick: 1,
                tick_hz: 30,
                map_name: "blacktide".to_owned(),
                map_hash: 42,
                map_epoch: 1,
            }));
            let map_file_pkt = protocol::encode(&Control::MapFile(mf));
            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            assert_eq!(
                ffi_push_packet(client, 0, map_file_pkt.as_ptr(), map_file_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);

            // Too-small buffers return 0 without truncating.
            assert_eq!(
                popgun_client_get_map_file_url(client, url_buf.as_mut_ptr(), url.len() as u32),
                0
            );
            assert_eq!(
                popgun_client_get_map_file_sha256(client, sha_buf.as_mut_ptr(), 64),
                0
            );

            // Exact-fit buffers succeed and are NUL-terminated.
            let url_len = popgun_client_get_map_file_url(
                client,
                url_buf.as_mut_ptr(),
                (url.len() + 1) as u32,
            );
            assert_eq!(url_len as usize, url.len());
            assert_eq!(url_buf[url.len()], 0);
            assert_eq!(&url_buf[..url.len()], url.as_bytes());

            let sha_len = popgun_client_get_map_file_sha256(client, sha_buf.as_mut_ptr(), 65);
            assert_eq!(sha_len, 64);
            assert_eq!(sha_buf[64], 0);
            assert_eq!(&sha_buf[..64], expected_hex.as_bytes());
            assert_eq!(
                popgun_client_get_map_file_size(client),
                payload.len() as u32
            );

            // Verify return codes: 0 ok, 2 size mismatch (incl. null+len 0), 3 hash mismatch, 4 bad arg.
            assert_eq!(
                popgun_client_verify_map_file(client, payload.as_ptr(), payload.len() as u32),
                0
            );
            assert_eq!(popgun_client_verify_map_file(client, ptr::null(), 0), 2);
            assert_eq!(
                popgun_client_verify_map_file(client, payload.as_ptr(), (payload.len() - 1) as u32),
                2
            );
            let mut wrong = payload.to_vec();
            wrong[0] ^= 0xFF;
            assert_eq!(
                popgun_client_verify_map_file(client, wrong.as_ptr(), wrong.len() as u32),
                3
            );
            assert_eq!(popgun_client_verify_map_file(client, ptr::null(), 1), 4);

            // Invalid MapFile (non-loopback http://) is ignored / clears stored map file.
            let bad_mf = protocol::encode(&Control::MapFile(protocol::MapFile {
                url: "http://example.com/x".to_owned(),
                sha256: [0x11; 32],
                size: 16,
            }));
            assert_eq!(
                ffi_push_packet(client, 0, bad_mf.as_ptr(), bad_mf.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(popgun_client_get_map_file_size(client), 0);
            assert_eq!(
                popgun_client_verify_map_file(client, payload.as_ptr(), payload.len() as u32),
                1
            );

            // Re-populate then verify MapChange clears it.
            assert_eq!(
                ffi_push_packet(client, 0, map_file_pkt.as_ptr(), map_file_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_map_file_size(client),
                payload.len() as u32
            );

            let map_change = protocol::encode(&Control::MapChange {
                map_name: "orbital".to_owned(),
                map_hash: 0,
                map_epoch: 2,
                start_tick: 10,
            });
            assert_eq!(
                ffi_push_packet(client, 0, map_change.as_ptr(), map_change.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(popgun_client_get_map_file_size(client), 0);

            // Re-populate then verify Welcome clears it.
            assert_eq!(
                ffi_push_packet(client, 0, map_file_pkt.as_ptr(), map_file_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_map_file_size(client),
                payload.len() as u32
            );

            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(popgun_client_get_map_file_size(client), 0);

            popgun_client_destroy(client);
        }
    }

    #[test]
    fn pump_game_config_getter_codes_and_lifecycle() {
        unsafe {
            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);
            let _ = pop_all_packets(client);

            let key_speed = CString::new("max_speed").expect("cstr");
            let key_int = CString::new("assault.torpedo.max_ammo").expect("cstr");
            let key_bool_t = CString::new("enabled").expect("cstr");
            let key_bool_f = CString::new("disabled").expect("cstr");
            let key_missing = CString::new("assault.torpedo.nope").expect("cstr");
            let key_non_table = CString::new("max_speed.sub").expect("cstr");
            let key_str = CString::new("label").expect("cstr");
            let key_arr = CString::new("items").expect("cstr");
            let key_tbl = CString::new("assault").expect("cstr");
            let bad_utf8: [u8; 3] = [0xFF, 0xFE, 0x00];

            // Bad arguments (4) leave *out untouched.
            let mut out = 42.5_f64;
            assert_eq!(
                popgun_client_get_config_f64(ptr::null(), key_speed.as_ptr(), &raw mut out),
                4
            );
            assert_eq!(
                popgun_client_get_config_f64(client, ptr::null(), &raw mut out),
                4
            );
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), ptr::null_mut()),
                4
            );
            assert_eq!(
                popgun_client_get_config_f64(client, bad_utf8.as_ptr().cast(), &raw mut out),
                4
            );
            assert_eq!(out, 42.5);

            // No config yet (1) leaves *out untouched.
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                1
            );
            assert_eq!(out, 42.5);

            // Receive Welcome + valid GameConfig.
            let welcome = protocol::encode(&Control::Welcome(Welcome {
                player_id: 1,
                server_tick: 1,
                tick_hz: 30,
                map_name: "carriers".to_owned(),
                map_hash: 0,
                map_epoch: 1,
            }));
            let toml_text = r#"
max_speed = 130.5
enabled = true
disabled = false
label = "space"
items = [1, 2]

[assault.torpedo]
max_ammo = 3
"#;
            let cfg_pkt = protocol::encode(&Control::GameConfig(toml_text.to_owned()));
            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            assert_eq!(
                ffi_push_packet(client, 0, cfg_pkt.as_ptr(), cfg_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);

            // Float, int -> f64, bool -> 1.0/0.0.
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                0
            );
            assert_eq!(out, 130.5);
            assert_eq!(
                popgun_client_get_config_f64(client, key_int.as_ptr(), &raw mut out),
                0
            );
            assert_eq!(out, 3.0);
            assert_eq!(
                popgun_client_get_config_f64(client, key_bool_t.as_ptr(), &raw mut out),
                0
            );
            assert_eq!(out, 1.0);
            assert_eq!(
                popgun_client_get_config_f64(client, key_bool_f.as_ptr(), &raw mut out),
                0
            );
            assert_eq!(out, 0.0);

            // Missing key / non-table intermediate (2) and wrong types (3) leave *out untouched.
            out = -99.25;
            assert_eq!(
                popgun_client_get_config_f64(client, key_missing.as_ptr(), &raw mut out),
                2
            );
            assert_eq!(
                popgun_client_get_config_f64(client, key_non_table.as_ptr(), &raw mut out),
                2
            );
            assert_eq!(
                popgun_client_get_config_f64(client, key_str.as_ptr(), &raw mut out),
                3
            );
            assert_eq!(
                popgun_client_get_config_f64(client, key_arr.as_ptr(), &raw mut out),
                3
            );
            assert_eq!(
                popgun_client_get_config_f64(client, key_tbl.as_ptr(), &raw mut out),
                3
            );
            assert_eq!(out, -99.25);

            // MapChange does NOT clear GameConfig.
            let map_change = protocol::encode(&Control::MapChange {
                map_name: "orbital".to_owned(),
                map_hash: 0,
                map_epoch: 2,
                start_tick: 10,
            });
            assert_eq!(
                ffi_push_packet(client, 0, map_change.as_ptr(), map_change.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_config_f64(client, key_int.as_ptr(), &raw mut out),
                0
            );
            assert_eq!(out, 3.0);

            // Invalid TOML clears config.
            let bad_toml = protocol::encode(&Control::GameConfig("not = [valid".to_owned()));
            assert_eq!(
                ffi_push_packet(client, 0, bad_toml.as_ptr(), bad_toml.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                1
            );

            // Re-populate, then oversize (> MAX_GAME_CONFIG_BYTES) clears config.
            assert_eq!(
                ffi_push_packet(client, 0, cfg_pkt.as_ptr(), cfg_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                0
            );
            let mut big = String::from("a = 1\n# ");
            big.push_str(&"x".repeat(protocol::MAX_GAME_CONFIG_BYTES));
            assert!(big.len() > protocol::MAX_GAME_CONFIG_BYTES);
            let big_pkt = protocol::encode(&Control::GameConfig(big));
            assert_eq!(
                ffi_push_packet(client, 0, big_pkt.as_ptr(), big_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                1
            );

            // Re-populate, then Welcome clears config.
            assert_eq!(
                ffi_push_packet(client, 0, cfg_pkt.as_ptr(), cfg_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                0
            );
            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_config_f64(client, key_speed.as_ptr(), &raw mut out),
                1
            );

            popgun_client_destroy(client);
        }
    }

    #[cfg(feature = "genre-space")]
    #[test]
    fn pump_space_ammo_getter_updates_and_clears_on_welcome() {
        unsafe {
            let client = popgun_client_create();
            assert_eq!(ffi_connect_pump(client), 1);
            popgun_client_poll(client, 0.016);
            let _ = pop_all_packets(client);

            let mut missiles = 99u8;
            let mut torpedoes = 88u8;
            assert_eq!(
                popgun_client_get_space_ammo(ptr::null(), &raw mut missiles, &raw mut torpedoes),
                4
            );
            assert_eq!(
                popgun_client_get_space_ammo(client, ptr::null_mut(), &raw mut torpedoes),
                4
            );
            assert_eq!(
                popgun_client_get_space_ammo(client, &raw mut missiles, ptr::null_mut()),
                4
            );
            assert_eq!(
                popgun_client_get_space_ammo(client, &raw mut missiles, &raw mut torpedoes),
                1
            );
            assert_eq!((missiles, torpedoes), (99, 88));

            let payload = rules_space::encode_ammo_payload(6, 2);
            let ammo_pkt = protocol::encode(&Control::RulesData(payload));
            assert_eq!(
                ffi_push_packet(client, 0, ammo_pkt.as_ptr(), ammo_pkt.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_space_ammo(client, &raw mut missiles, &raw mut torpedoes),
                0
            );
            assert_eq!((missiles, torpedoes), (6, 2));

            let welcome = protocol::encode(&Control::Welcome(Welcome {
                player_id: 1,
                server_tick: 1,
                tick_hz: 30,
                map_name: "carriers".to_owned(),
                map_hash: 0,
                map_epoch: 1,
            }));
            assert_eq!(
                ffi_push_packet(client, 0, welcome.as_ptr(), welcome.len() as u32),
                1
            );
            popgun_client_poll(client, 0.016);
            assert_eq!(
                popgun_client_get_space_ammo(client, &raw mut missiles, &raw mut torpedoes),
                1
            );

            popgun_client_destroy(client);
        }
    }
}
