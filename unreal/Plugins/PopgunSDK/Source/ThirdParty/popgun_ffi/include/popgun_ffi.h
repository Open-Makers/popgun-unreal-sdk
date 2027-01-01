#ifndef POPGUN_FFI_H
#define POPGUN_FFI_H

#include <stddef.h>
#include <stdint.h>

#define POPGUN_ABI_VERSION 3u
#define POPGUN_SPACE_NO_MAP 2u
#define POPGUN_MOBA_HUD_SIZE 80u

#define POPGUN_MOBA_CMD_MOVE_TO 1u
#define POPGUN_MOBA_CMD_CAST_ABILITY 2u
#define POPGUN_MOBA_CMD_BUY_ITEM 3u

#define POPGUN_MOBA_STATUS_STUNNED (1u << 0)
#define POPGUN_MOBA_STATUS_SLOWED (1u << 1)
#define POPGUN_MOBA_STATUS_CASTING (1u << 2)
#define POPGUN_MOBA_STATUS_TOWER_AGGRO (1u << 3)
#define POPGUN_MOBA_STATUS_DEAD (1u << 4)

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PopgunClient PopgunClient;

typedef struct PopgunEntity {
    uint64_t id;
    float x;
    float y;
    float z;
    float yaw;
    float pitch;
    float hp;
    float shield;
    uint32_t owner;
    uint8_t team;
    uint8_t alive;
    uint8_t is_own;
    uint8_t is_bot;
    uint8_t shot_seq;
    uint8_t weapon;
    uint8_t character;
    uint8_t aux;
} PopgunEntity;

typedef struct PopgunNetStats {
    double rtt_ms;
    double packet_loss;
    double rx_kbps;
    double tx_kbps;
    double snapshot_hz;
    double input_hz;
    uint32_t snapshot_tick;
    uint16_t server_tick_hz;
    uint8_t connected;
    uint8_t connecting;
    uint8_t pad[8];
} PopgunNetStats;

typedef struct PopgunObstacle {
    float x;
    float y;
    float z;
    float radius;
    uint32_t kind;
} PopgunObstacle;

typedef struct PopgunMobaHud {
    uint32_t gold;
    uint32_t xp;
    uint32_t team1_kills;
    uint32_t team2_kills;
    uint32_t wave_number;
    float max_hp;
    float max_mana;
    float wave_timer_secs;
    float respawn_timer_secs;
    float rematch_timer_secs;
    float cooldown_remaining[4];
    uint16_t items[6];
    uint16_t match_epoch;
    uint16_t attack_damage;
    uint16_t move_speed_dm;
    uint8_t local_team;
    uint8_t winner_team;
    uint8_t level;
    uint8_t status_flags;
    uint8_t team1_core_hp_pct;
    uint8_t team2_core_hp_pct;
} PopgunMobaHud;

#ifdef __cplusplus
static_assert(sizeof(PopgunEntity) == 48, "PopgunEntity size mismatch");
static_assert(alignof(PopgunEntity) == 8, "PopgunEntity align mismatch");
static_assert(offsetof(PopgunEntity, x) == 8, "PopgunEntity.x offset mismatch");
static_assert(offsetof(PopgunEntity, owner) == 36, "PopgunEntity.owner offset mismatch");
static_assert(offsetof(PopgunEntity, team) == 40, "PopgunEntity.team offset mismatch");
static_assert(offsetof(PopgunEntity, aux) == 47, "PopgunEntity.aux offset mismatch");

static_assert(sizeof(PopgunNetStats) == 64, "PopgunNetStats size mismatch");
static_assert(alignof(PopgunNetStats) == 8, "PopgunNetStats align mismatch");
static_assert(offsetof(PopgunNetStats, snapshot_tick) == 48, "PopgunNetStats.snapshot_tick offset mismatch");
static_assert(offsetof(PopgunNetStats, server_tick_hz) == 52, "PopgunNetStats.server_tick_hz offset mismatch");
static_assert(offsetof(PopgunNetStats, connected) == 54, "PopgunNetStats.connected offset mismatch");
static_assert(offsetof(PopgunNetStats, pad) == 56, "PopgunNetStats.pad offset mismatch");

static_assert(sizeof(PopgunObstacle) == 20, "PopgunObstacle size mismatch");
static_assert(alignof(PopgunObstacle) == 4, "PopgunObstacle align mismatch");
static_assert(offsetof(PopgunObstacle, radius) == 12, "PopgunObstacle.radius offset mismatch");
static_assert(offsetof(PopgunObstacle, kind) == 16, "PopgunObstacle.kind offset mismatch");

static_assert(sizeof(PopgunMobaHud) == 80, "PopgunMobaHud size mismatch");
static_assert(alignof(PopgunMobaHud) == 4, "PopgunMobaHud align mismatch");
static_assert(offsetof(PopgunMobaHud, max_hp) == 20, "PopgunMobaHud.max_hp offset mismatch");
static_assert(offsetof(PopgunMobaHud, cooldown_remaining) == 40, "PopgunMobaHud.cooldown_remaining offset mismatch");
static_assert(offsetof(PopgunMobaHud, items) == 56, "PopgunMobaHud.items offset mismatch");
static_assert(offsetof(PopgunMobaHud, match_epoch) == 68, "PopgunMobaHud.match_epoch offset mismatch");
static_assert(offsetof(PopgunMobaHud, local_team) == 74, "PopgunMobaHud.local_team offset mismatch");
static_assert(offsetof(PopgunMobaHud, team2_core_hp_pct) == 79, "PopgunMobaHud.team2_core_hp_pct offset mismatch");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(PopgunEntity) == 48, "PopgunEntity size mismatch");
_Static_assert(_Alignof(PopgunEntity) == 8, "PopgunEntity align mismatch");
_Static_assert(offsetof(PopgunEntity, x) == 8, "PopgunEntity.x offset mismatch");
_Static_assert(offsetof(PopgunEntity, owner) == 36, "PopgunEntity.owner offset mismatch");
_Static_assert(offsetof(PopgunEntity, team) == 40, "PopgunEntity.team offset mismatch");
_Static_assert(offsetof(PopgunEntity, aux) == 47, "PopgunEntity.aux offset mismatch");

_Static_assert(sizeof(PopgunNetStats) == 64, "PopgunNetStats size mismatch");
_Static_assert(_Alignof(PopgunNetStats) == 8, "PopgunNetStats align mismatch");
_Static_assert(offsetof(PopgunNetStats, snapshot_tick) == 48, "PopgunNetStats.snapshot_tick offset mismatch");
_Static_assert(offsetof(PopgunNetStats, server_tick_hz) == 52, "PopgunNetStats.server_tick_hz offset mismatch");
_Static_assert(offsetof(PopgunNetStats, connected) == 54, "PopgunNetStats.connected offset mismatch");
_Static_assert(offsetof(PopgunNetStats, pad) == 56, "PopgunNetStats.pad offset mismatch");

_Static_assert(sizeof(PopgunObstacle) == 20, "PopgunObstacle size mismatch");
_Static_assert(_Alignof(PopgunObstacle) == 4, "PopgunObstacle align mismatch");
_Static_assert(offsetof(PopgunObstacle, radius) == 12, "PopgunObstacle.radius offset mismatch");
_Static_assert(offsetof(PopgunObstacle, kind) == 16, "PopgunObstacle.kind offset mismatch");

_Static_assert(sizeof(PopgunMobaHud) == 80, "PopgunMobaHud size mismatch");
_Static_assert(_Alignof(PopgunMobaHud) == 4, "PopgunMobaHud align mismatch");
_Static_assert(offsetof(PopgunMobaHud, max_hp) == 20, "PopgunMobaHud.max_hp offset mismatch");
_Static_assert(offsetof(PopgunMobaHud, cooldown_remaining) == 40, "PopgunMobaHud.cooldown_remaining offset mismatch");
_Static_assert(offsetof(PopgunMobaHud, items) == 56, "PopgunMobaHud.items offset mismatch");
_Static_assert(offsetof(PopgunMobaHud, match_epoch) == 68, "PopgunMobaHud.match_epoch offset mismatch");
_Static_assert(offsetof(PopgunMobaHud, local_team) == 74, "PopgunMobaHud.local_team offset mismatch");
_Static_assert(offsetof(PopgunMobaHud, team2_core_hp_pct) == 79, "PopgunMobaHud.team2_core_hp_pct offset mismatch");
#endif

typedef uint32_t (*popgun_abi_version_fn)(void);
typedef uint32_t (*popgun_entity_size_fn)(void);
typedef uint32_t (*popgun_net_stats_size_fn)(void);
typedef uint32_t (*popgun_obstacle_size_fn)(void);
typedef PopgunClient *(*popgun_client_create_fn)(void);
typedef void (*popgun_client_destroy_fn)(PopgunClient *client);
typedef uint8_t (*popgun_client_set_rules_name_fn)(PopgunClient *client, const char *rules_name);
typedef uint8_t (*popgun_client_set_player_name_fn)(PopgunClient *client, const char *player_name);
typedef uint8_t (*popgun_client_connect_fn)(PopgunClient *client, const char *addr);
typedef void (*popgun_client_disconnect_fn)(PopgunClient *client);
typedef void (*popgun_client_poll_fn)(PopgunClient *client, double dt);
typedef void (*popgun_client_set_move_override_3d_fn)(PopgunClient *client, float x, float y, float z);
typedef void (*popgun_client_clear_move_override_fn)(PopgunClient *client);
typedef void (*popgun_client_set_aim_override_fn)(PopgunClient *client, float x, float y);
typedef void (*popgun_client_clear_aim_override_fn)(PopgunClient *client);
typedef void (*popgun_client_set_fire_input_fn)(PopgunClient *client, uint8_t pressed);
typedef void (*popgun_client_set_boost_input_fn)(PopgunClient *client, uint8_t pressed);
typedef void (*popgun_client_set_drift_input_fn)(PopgunClient *client, uint8_t pressed);
typedef void (*popgun_client_set_missile_input_fn)(PopgunClient *client, uint8_t pressed);
typedef void (*popgun_client_set_space_shield_cmd_fn)(PopgunClient *client, uint8_t cmd);
typedef void (*popgun_client_set_space_roll_fn)(PopgunClient *client, float roll_rad);
typedef void (*popgun_client_set_space_missile_target_fn)(PopgunClient *client, uint32_t owner_id);
typedef void (*popgun_client_set_space_nose_fn)(PopgunClient *client, float oct_x, float oct_y);
typedef void (*popgun_client_set_fps_input_fn)(
    PopgunClient *client,
    int8_t move_forward,
    int8_t move_right,
    int16_t yaw_mrad,
    int16_t pitch_mrad,
    uint8_t buttons,
    uint8_t weapon,
    uint8_t character
);
typedef void (*popgun_client_clear_fps_input_fn)(PopgunClient *client);
typedef void (*popgun_client_configure_bots_fn)(PopgunClient *client, uint32_t count, uint8_t difficulty);
typedef uint32_t (*popgun_client_get_bot_count_fn)(const PopgunClient *client);
typedef uint8_t (*popgun_client_is_connected_fn)(const PopgunClient *client);
typedef uint8_t (*popgun_client_is_connecting_fn)(const PopgunClient *client);
typedef uint32_t (*popgun_client_get_player_id_fn)(const PopgunClient *client);
typedef uint32_t (*popgun_client_get_snapshot_tick_fn)(const PopgunClient *client);
typedef uint32_t (*popgun_client_get_status_text_fn)(const PopgunClient *client, uint8_t *buf, uint32_t cap);
typedef uint32_t (*popgun_client_get_map_name_fn)(const PopgunClient *client, uint8_t *buf, uint32_t cap);
typedef uint64_t (*popgun_client_get_map_hash_fn)(const PopgunClient *client);
typedef uint16_t (*popgun_client_get_map_epoch_fn)(const PopgunClient *client);
typedef uint32_t (*popgun_client_get_map_file_url_fn)(const PopgunClient *client, uint8_t *buf, uint32_t cap);
typedef uint32_t (*popgun_client_get_map_file_sha256_fn)(const PopgunClient *client, uint8_t *buf, uint32_t cap);
typedef uint32_t (*popgun_client_get_map_file_size_fn)(const PopgunClient *client);
typedef uint8_t (*popgun_client_verify_map_file_fn)(const PopgunClient *client, const uint8_t *ptr, uint32_t len);
typedef uint8_t (*popgun_client_set_map_bytes_fn)(PopgunClient *client, const uint8_t *ptr, uint32_t len);
typedef uint8_t (*popgun_client_get_config_f64_fn)(const PopgunClient *client, const char *key, double *out);
typedef uint8_t (*popgun_client_get_space_ammo_fn)(
    const PopgunClient *client,
    uint8_t *out_missiles,
    uint8_t *out_torpedoes
);
typedef uint32_t (*popgun_client_get_entities_fn)(const PopgunClient *client, PopgunEntity *out_buf, uint32_t max_count);
typedef uint8_t (*popgun_client_get_net_stats_fn)(const PopgunClient *client, PopgunNetStats *out_stats);
typedef uint32_t (*popgun_space_obstacles_fn)(const PopgunClient *client, PopgunObstacle *out_buf, uint32_t max_count);
typedef uint8_t (*popgun_space_can_request_dock_fn)(
    const PopgunClient *client,
    uint8_t team,
    float x,
    float y,
    float z
);
typedef uint8_t (*popgun_space_carrier_contact_fn)(
    const PopgunClient *client,
    float from_x, float from_y, float from_z, float to_x, float to_y, float to_z,
    float *out_pos_xyz, float *out_normal_xyz);
typedef uint8_t (*popgun_space_carrier_raycast_fn)(
    const PopgunClient *client,
    const float *from_xyz,
    const float *to_xyz,
    float *out_hit_xyz,
    float *out_normal_xyz,
    uint8_t *out_team);
typedef uint8_t (*popgun_space_subsystem_mount_normal_fn)(
    const PopgunClient *client,
    float x,
    float y,
    float z,
    float *out_normal_xyz);
typedef uint8_t (*popgun_space_carrier_pose_fn)(
    const PopgunClient *client,
    uint8_t team,
    float *out_origin_xyz,
    float *out_yaw_rad);
typedef uint8_t (*popgun_space_is_in_resupply_zone_fn)(
    const PopgunClient *client,
    uint8_t team,
    float x,
    float y,
    float z);
typedef uint8_t (*popgun_space_arena_radius_fn)(
    const PopgunClient *client,
    float *out_m);
typedef uint8_t (*popgun_client_send_moba_command_fn)(
    PopgunClient *client,
    uint8_t cmd_kind,
    int32_t arg0,
    int32_t arg1,
    int32_t arg2
);
typedef uint8_t (*popgun_client_get_moba_hud_fn)(
    const PopgunClient *client,
    PopgunMobaHud *out_hud,
    uint32_t out_size
);

uint32_t popgun_abi_version(void);
uint32_t popgun_entity_size(void);
uint32_t popgun_net_stats_size(void);
uint32_t popgun_obstacle_size(void);
PopgunClient *popgun_client_create(void);
void popgun_client_destroy(PopgunClient *client);
uint8_t popgun_client_set_rules_name(PopgunClient *client, const char *rules_name);
uint8_t popgun_client_set_player_name(PopgunClient *client, const char *player_name);
uint8_t popgun_client_connect(PopgunClient *client, const char *addr);
void popgun_client_disconnect(PopgunClient *client);
void popgun_client_poll(PopgunClient *client, double dt);
void popgun_client_set_move_override_3d(PopgunClient *client, float x, float y, float z);
void popgun_client_clear_move_override(PopgunClient *client);
void popgun_client_set_aim_override(PopgunClient *client, float x, float y);
void popgun_client_clear_aim_override(PopgunClient *client);
void popgun_client_set_fire_input(PopgunClient *client, uint8_t pressed);
void popgun_client_set_boost_input(PopgunClient *client, uint8_t pressed);
void popgun_client_set_drift_input(PopgunClient *client, uint8_t pressed);
void popgun_client_set_missile_input(PopgunClient *client, uint8_t pressed);
void popgun_client_set_space_shield_cmd(PopgunClient *client, uint8_t cmd);
void popgun_client_set_space_roll(PopgunClient *client, float roll_rad);
void popgun_client_set_space_missile_target(PopgunClient *client, uint32_t owner_id);
void popgun_client_set_space_nose(PopgunClient *client, float oct_x, float oct_y);
void popgun_client_set_fps_input(
    PopgunClient *client,
    int8_t move_forward,
    int8_t move_right,
    int16_t yaw_mrad,
    int16_t pitch_mrad,
    uint8_t buttons,
    uint8_t weapon,
    uint8_t character
);
void popgun_client_clear_fps_input(PopgunClient *client);
void popgun_client_configure_bots(PopgunClient *client, uint32_t count, uint8_t difficulty);
uint32_t popgun_client_get_bot_count(const PopgunClient *client);
uint8_t popgun_client_is_connected(const PopgunClient *client);
uint8_t popgun_client_is_connecting(const PopgunClient *client);
uint32_t popgun_client_get_player_id(const PopgunClient *client);
uint32_t popgun_client_get_snapshot_tick(const PopgunClient *client);
uint32_t popgun_client_get_status_text(const PopgunClient *client, uint8_t *buf, uint32_t cap);
uint32_t popgun_client_get_map_name(const PopgunClient *client, uint8_t *buf, uint32_t cap);
uint64_t popgun_client_get_map_hash(const PopgunClient *client);
uint16_t popgun_client_get_map_epoch(const PopgunClient *client);
/* Writes NUL-terminated UTF-8 map download URL into buf; returns bytes written (excluding NUL),
 * or 0 if no map file is announced or cap is too small (never truncates). */
uint32_t popgun_client_get_map_file_url(const PopgunClient *client, uint8_t *buf, uint32_t cap);
/* Writes 64 lowercase hex chars + NUL of the map file SHA-256 into buf; returns 64,
 * or 0 if no map file is announced or cap < 65 (never truncates). */
uint32_t popgun_client_get_map_file_sha256(const PopgunClient *client, uint8_t *buf, uint32_t cap);
/* Returns expected map file size in bytes, or 0 if no map file is announced. */
uint32_t popgun_client_get_map_file_size(const PopgunClient *client);
/* Verifies downloaded map bytes against the announced MapFile.
 * Returns: 0 = ok, 1 = no map file, 2 = size mismatch, 3 = hash mismatch,
 * 4 = bad argument (null client, or null ptr with len > 0). */
uint8_t popgun_client_verify_map_file(const PopgunClient *client, const uint8_t *ptr, uint32_t len);
/* Parses, validates, and stores downloaded map bytes on the client using the codec for the
 * client's configured genre (rules_name). When a welcomed session exists, the parsed map's
 * content hash must match session.map_hash; offline (before Welcome) any valid map is accepted.
 * Bots-only clients must also call popgun_client_set_map_bytes so local bots have map geometry
 * and can step. Cleared automatically on Welcome/MapChange when the hash differs.
 * Returns: 0 = ok, 1 = parse/validate error or genre has no map codec, 2 = hash mismatch,
 * 4 = bad argument (null client, or null ptr with len > 0). */
uint8_t popgun_client_set_map_bytes(PopgunClient *client, const uint8_t *ptr, uint32_t len);
/* Reads a numeric or boolean value from the server's Control::GameConfig TOML by dotted path
 * (e.g. "assault.torpedo.max_ammo"). Integers convert to double; bools convert to 1.0/0.0.
 * Returns: 0 = ok (writes *out), 1 = no config received, 2 = key missing or non-table
 * intermediate, 3 = wrong type (string/array/table/datetime), 4 = bad argument (null pointer
 * or non-UTF-8 key). On any non-zero return, *out is untouched. */
uint8_t popgun_client_get_config_f64(const PopgunClient *client, const char *key, double *out);
/* Reads the local player's server-authoritative space ordnance counts from Control::RulesData.
 * Returns: 0 = ok (writes *out_missiles and *out_torpedoes), 1 = nothing received yet,
 * 4 = bad argument (null pointer). On any non-zero return, outputs are untouched. */
uint8_t popgun_client_get_space_ammo(
    const PopgunClient *client,
    uint8_t *out_missiles,
    uint8_t *out_torpedoes
);
uint32_t popgun_client_get_entities(const PopgunClient *client, PopgunEntity *out_buf, uint32_t max_count);
uint8_t popgun_client_get_net_stats(const PopgunClient *client, PopgunNetStats *out_stats);
/* Copies up to max_count obstacles from the client's loaded Space map into out_buf and returns
 * the total obstacle count. Returns UINT32_MAX (0xFFFFFFFF) if client is null or no Space map is
 * loaded on the client. */
uint32_t popgun_space_obstacles(const PopgunClient *client, PopgunObstacle *out_buf, uint32_t max_count);
/* Checks whether a ship of `team` at (x, y, z) (server metres) can request docking on the
 * client's loaded Space map. Returns: 1 = yes, 0 = no or invalid args, POPGUN_SPACE_NO_MAP (2) =
 * no map loaded (or null client). Callers must test `== 1` for success.
 * Native targets only (absent on wasm32). */
uint8_t popgun_space_can_request_dock(
    const PopgunClient *client,
    uint8_t team,
    float x,
    float y,
    float z
);
/* Carrier-hull contact for step from->to (server metres) against the client's loaded Space map.
 * Returns: 1 = contact (fills out_pos_xyz and out_normal_xyz, 3 floats each), 0 = no contact or
 * invalid args, POPGUN_SPACE_NO_MAP (2) = no map loaded (or null client). Callers must test
 * `== 1` for success. Native targets only (absent on wasm32). */
uint8_t popgun_space_carrier_contact(
    const PopgunClient *client,
    float from_x, float from_y, float from_z, float to_x, float to_y, float to_z,
    float *out_pos_xyz, float *out_normal_xyz);
/* Ray from_xyz -> to_xyz (server metres, 3 floats each) against the carrier hulls of the client's
 * loaded Space map. Returns: 1 = hit (fills out_hit_xyz, out_normal_xyz, out_team: 1 Aurora,
 * 2 Bastion), 0 = miss or invalid args, POPGUN_SPACE_NO_MAP (2) = no map loaded (or null client).
 * Callers must test `== 1` for success. Native targets only (absent on wasm32). */
uint8_t popgun_space_carrier_raycast(
    const PopgunClient *client,
    const float *from_xyz,
    const float *to_xyz,
    float *out_hit_xyz,
    float *out_normal_xyz,
    uint8_t *out_team);
/* Resolves the mount normal (server axes, unit, 3 floats) of the nearest static carrier outer
 * subsystem anchor within 10 m of (x, y, z) in server axes on the client's loaded Space map.
 * Returns: 1 = hit, 0 = miss or invalid args, POPGUN_SPACE_NO_MAP (2) = no map loaded (or null
 * client). Callers must test `== 1` for success. Native targets only (absent on wasm32). */
uint8_t popgun_space_subsystem_mount_normal(
    const PopgunClient *client,
    float x,
    float y,
    float z,
    float *out_normal_xyz);
/* Writes the carrier origin (server metres/axes, 3 floats) into out_origin_xyz and carrier yaw
 * in radians into out_yaw_rad for `team` (1 Aurora, 2 Bastion) from the client's loaded Space
 * map. Yaw is atan2(sin, cos) in the map's UE Z-up horizontal plane where local (lx, ly) rotates
 * to (lx*cos - ly*sin, lx*sin + ly*cos).
 * Returns: 1 = ok, 0 = bad team or null output pointer, POPGUN_SPACE_NO_MAP (2) = no map loaded
 * (or null client). Callers must test `== 1` for success. Native targets only (absent on wasm32). */
uint8_t popgun_space_carrier_pose(
    const PopgunClient *client,
    uint8_t team,
    float *out_origin_xyz,
    float *out_yaw_rad);
/* Checks whether (x, y, z) (server metres) is inside `team`'s resupply zone on the client's
 * loaded Space map using the `assault.resupply_range` key from the client's received game config.
 * Returns: 1 = inside, 0 = outside or invalid args, POPGUN_SPACE_NO_MAP (2) = map or game config
 * not received (or null client). Callers must test `== 1` for success.
 * Native targets only (absent on wasm32). */
uint8_t popgun_space_is_in_resupply_zone(
    const PopgunClient *client,
    uint8_t team,
    float x,
    float y,
    float z);
/* Writes the arena radius in server metres from the client's loaded Space map into `out_m`.
 * Returns: 1 = ok, 0 = null output pointer, POPGUN_SPACE_NO_MAP (2) = no map loaded (or null
 * client). Callers must test `== 1` for success. Native targets only (absent on wasm32). */
uint8_t popgun_space_arena_radius(
    const PopgunClient *client,
    float *out_m);
uint8_t popgun_client_send_moba_command(
    PopgunClient *client,
    uint8_t cmd_kind,
    int32_t arg0,
    int32_t arg1,
    int32_t arg2
);
uint8_t popgun_client_get_moba_hud(
    const PopgunClient *client,
    PopgunMobaHud *out_hud,
    uint32_t out_size
);

#ifdef __cplusplus
}
#endif

#endif
