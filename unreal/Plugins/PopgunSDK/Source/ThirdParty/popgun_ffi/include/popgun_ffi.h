#ifndef POPGUN_FFI_H
#define POPGUN_FFI_H

#include <stddef.h>
#include <stdint.h>

#define POPGUN_ABI_VERSION 2u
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
typedef uint32_t (*popgun_client_get_entities_fn)(const PopgunClient *client, PopgunEntity *out_buf, uint32_t max_count);
typedef uint8_t (*popgun_client_get_net_stats_fn)(const PopgunClient *client, PopgunNetStats *out_stats);
typedef uint32_t (*popgun_space_obstacles_fn)(PopgunObstacle *out_buf, uint32_t max_count);
typedef uint8_t (*popgun_space_can_request_dock_fn)(
    uint8_t team,
    float x,
    float y,
    float z
);
typedef uint8_t (*popgun_space_carrier_contact_fn)(
    float from_x, float from_y, float from_z, float to_x, float to_y, float to_z,
    float *out_pos_xyz, float *out_normal_xyz);
typedef uint8_t (*popgun_space_carrier_raycast_fn)(
    const float *from_xyz,
    const float *to_xyz,
    float *out_hit_xyz,
    float *out_normal_xyz,
    uint8_t *out_team);
typedef uint8_t (*popgun_space_subsystem_mount_normal_fn)(
    float x,
    float y,
    float z,
    float *out_normal_xyz);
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
uint32_t popgun_client_get_entities(const PopgunClient *client, PopgunEntity *out_buf, uint32_t max_count);
uint8_t popgun_client_get_net_stats(const PopgunClient *client, PopgunNetStats *out_stats);
uint32_t popgun_space_obstacles(PopgunObstacle *out_buf, uint32_t max_count);
/* Stateless carrier-hull contact for step from->to (server metres). Returns 1 on contact and fills
 * out_pos_xyz (pushed-out position) and out_normal_xyz (unit normal), 3 floats each; else 0.
 * Native targets only (absent on wasm32). */
uint8_t popgun_space_can_request_dock(
    uint8_t team,
    float x,
    float y,
    float z
);
uint8_t popgun_space_carrier_contact(
    float from_x, float from_y, float from_z, float to_x, float to_y, float to_z,
    float *out_pos_xyz, float *out_normal_xyz);
/* Stateless ray from_xyz -> to_xyz (server metres, 3 floats each) against the carrier hulls.
 * Returns 1 on a hit and fills out_hit_xyz, out_normal_xyz (unit, 3 floats each) and out_team
 * (1 Aurora, 2 Bastion); returns 0 on a miss, any null pointer or non-finite input.
 * Native targets only (absent on wasm32). */
uint8_t popgun_space_carrier_raycast(
    const float *from_xyz,
    const float *to_xyz,
    float *out_hit_xyz,
    float *out_normal_xyz,
    uint8_t *out_team);
/* Resolves the mount normal (server axes, unit, 3 floats) of the nearest static carrier outer
 * subsystem anchor within 10 m of (x, y, z) in server axes. Returns 1 on hit, 0 on miss or
 * invalid input. Native targets only (absent on wasm32). */
uint8_t popgun_space_subsystem_mount_normal(
    float x,
    float y,
    float z,
    float *out_normal_xyz);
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
