#include "popgun_coords_math.h"
#include "popgun_ffi.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
using LibHandle = HMODULE;
static LibHandle open_lib(const char *path) { return LoadLibraryA(path); }
static void *load_sym(LibHandle h, const char *name) { return reinterpret_cast<void *>(GetProcAddress(h, name)); }
static void close_lib(LibHandle h) { if (h) FreeLibrary(h); }
#else
#include <dlfcn.h>
using LibHandle = void *;
static LibHandle open_lib(const char *path) { return dlopen(path, RTLD_NOW); }
static void *load_sym(LibHandle h, const char *name) { return dlsym(h, name); }
static void close_lib(LibHandle h) { if (h) dlclose(h); }
#endif

static void require_cond(bool cond, const char *msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

template <typename Fn>
static Fn bind_fn(LibHandle lib, const char *name) {
    void *sym = load_sym(lib, name);
    if (!sym) {
        std::fprintf(stderr, "FAIL: missing symbol %s\n", name);
        std::exit(1);
    }
    return reinterpret_cast<Fn>(sym);
}

static bool approx(double a, double b, double eps = 1e-4) {
    return std::fabs(a - b) <= eps;
}

static void test_coords_math() {
    const PopgunVec3d ue_pos = popgun_server_to_ue_pos_cm(10.0f, 20.0f, -30.0f);
    require_cond(approx(ue_pos.x, 3000.0) && approx(ue_pos.y, 1000.0) && approx(ue_pos.z, 2000.0), "server_to_ue_pos_cm");

    const PopgunVec3f srv_pos = popgun_ue_to_server_pos_m(ue_pos.x, ue_pos.y, ue_pos.z);
    require_cond(approx(srv_pos.x, 10.0) && approx(srv_pos.y, 20.0) && approx(srv_pos.z, -30.0), "ue_to_server_pos_m roundtrip");

    const PopgunVec3d ue_dir = popgun_server_to_ue_dir(1.0f, 2.0f, -3.0f);
    require_cond(approx(ue_dir.x, 3.0) && approx(ue_dir.y, 1.0) && approx(ue_dir.z, 2.0), "server_to_ue_dir");

    const PopgunVec3f srv_dir = popgun_ue_to_server_dir(ue_dir.x, ue_dir.y, ue_dir.z);
    require_cond(approx(srv_dir.x, 1.0) && approx(srv_dir.y, 2.0) && approx(srv_dir.z, -3.0), "ue_to_server_dir roundtrip");

    const PopgunVec3f thrust_fwd = popgun_ue_to_space_thrust(1.0, 0.0, 0.0);
    require_cond(approx(thrust_fwd.x, 0.0) && approx(thrust_fwd.y, 0.0) && approx(thrust_fwd.z, 1.0), "B1 space thrust forward");

    const PopgunVec3f thrust_right = popgun_ue_to_space_thrust(0.0, 1.0, 0.0);
    require_cond(approx(thrust_right.x, 1.0) && approx(thrust_right.y, 0.0) && approx(thrust_right.z, 0.0), "B1 space thrust right");

    const PopgunVec3f thrust_up = popgun_ue_to_space_thrust(0.0, 0.0, 1.0);
    require_cond(approx(thrust_up.x, 0.0) && approx(thrust_up.y, 1.0) && approx(thrust_up.z, 0.0), "B1 space thrust up");

    require_cond(approx(popgun_server_radius_to_ue_cm(2.5f), 250.0), "radius_to_ue_cm");

    const PopgunEulerDeg euler = popgun_server_angles_to_ue_deg(static_cast<float>(POPGUN_PI * 0.5), static_cast<float>(POPGUN_PI / 6.0));
    require_cond(approx(euler.yaw_deg, 90.0, 1e-3) && approx(euler.pitch_deg, 30.0, 1e-3) && approx(euler.roll_deg, 0.0, 1e-6), "B3 server_angles_to_ue_deg");

    const PopgunFpsAngles fps_pos = popgun_ue_angles_to_fps_mrad(90.0, 30.0);
    require_cond(fps_pos.yaw_mrad == 1571 && fps_pos.pitch_mrad == 524, "B3 fps_mrad +90/+30");

    const PopgunFpsAngles fps_wrap = popgun_ue_angles_to_fps_mrad(270.0, 120.0);
    require_cond(fps_wrap.yaw_mrad == -1571, "B3 fps_mrad 270 wraps to -90");
    const int16_t expected_clamped_pitch = static_cast<int16_t>(std::lround(89.9 * (POPGUN_PI / 180.0) * 1000.0));
    require_cond(fps_wrap.pitch_mrad == expected_clamped_pitch, "B3 fps_mrad pitch clamps to 89.9");
}

int main(int argc, char **argv) {
    require_cond(argc == 2, "usage: abi_test <path-to-libpopgun_ffi>");

    test_coords_math();

    LibHandle lib = open_lib(argv[1]);
    require_cond(lib != nullptr, "open_lib");

    auto fn_abi_version = bind_fn<popgun_abi_version_fn>(lib, "popgun_abi_version");
    auto fn_entity_size = bind_fn<popgun_entity_size_fn>(lib, "popgun_entity_size");
    auto fn_net_stats_size = bind_fn<popgun_net_stats_size_fn>(lib, "popgun_net_stats_size");
    auto fn_obstacle_size = bind_fn<popgun_obstacle_size_fn>(lib, "popgun_obstacle_size");
    auto fn_create = bind_fn<popgun_client_create_fn>(lib, "popgun_client_create");
    auto fn_destroy = bind_fn<popgun_client_destroy_fn>(lib, "popgun_client_destroy");
    auto fn_set_rules = bind_fn<popgun_client_set_rules_name_fn>(lib, "popgun_client_set_rules_name");
    auto fn_set_player = bind_fn<popgun_client_set_player_name_fn>(lib, "popgun_client_set_player_name");
    auto fn_connect = bind_fn<popgun_client_connect_fn>(lib, "popgun_client_connect");
    auto fn_disconnect = bind_fn<popgun_client_disconnect_fn>(lib, "popgun_client_disconnect");
    auto fn_poll = bind_fn<popgun_client_poll_fn>(lib, "popgun_client_poll");
    auto fn_set_move_3d = bind_fn<popgun_client_set_move_override_3d_fn>(lib, "popgun_client_set_move_override_3d");
    auto fn_clear_move = bind_fn<popgun_client_clear_move_override_fn>(lib, "popgun_client_clear_move_override");
    auto fn_set_aim = bind_fn<popgun_client_set_aim_override_fn>(lib, "popgun_client_set_aim_override");
    auto fn_clear_aim = bind_fn<popgun_client_clear_aim_override_fn>(lib, "popgun_client_clear_aim_override");
    auto fn_set_fire = bind_fn<popgun_client_set_fire_input_fn>(lib, "popgun_client_set_fire_input");
    auto fn_set_boost = bind_fn<popgun_client_set_boost_input_fn>(lib, "popgun_client_set_boost_input");
    auto fn_set_drift = bind_fn<popgun_client_set_drift_input_fn>(lib, "popgun_client_set_drift_input");
    auto fn_set_missile = bind_fn<popgun_client_set_missile_input_fn>(lib, "popgun_client_set_missile_input");
    auto fn_set_fps = bind_fn<popgun_client_set_fps_input_fn>(lib, "popgun_client_set_fps_input");
    auto fn_clear_fps = bind_fn<popgun_client_clear_fps_input_fn>(lib, "popgun_client_clear_fps_input");
    auto fn_config_bots = bind_fn<popgun_client_configure_bots_fn>(lib, "popgun_client_configure_bots");
    auto fn_get_bot_count = bind_fn<popgun_client_get_bot_count_fn>(lib, "popgun_client_get_bot_count");
    auto fn_is_connected = bind_fn<popgun_client_is_connected_fn>(lib, "popgun_client_is_connected");
    auto fn_is_connecting = bind_fn<popgun_client_is_connecting_fn>(lib, "popgun_client_is_connecting");
    auto fn_get_player_id = bind_fn<popgun_client_get_player_id_fn>(lib, "popgun_client_get_player_id");
    auto fn_get_snapshot_tick = bind_fn<popgun_client_get_snapshot_tick_fn>(lib, "popgun_client_get_snapshot_tick");
    auto fn_get_status_text = bind_fn<popgun_client_get_status_text_fn>(lib, "popgun_client_get_status_text");
    auto fn_get_map_name = bind_fn<popgun_client_get_map_name_fn>(lib, "popgun_client_get_map_name");
    auto fn_get_map_hash = bind_fn<popgun_client_get_map_hash_fn>(lib, "popgun_client_get_map_hash");
    auto fn_get_map_epoch = bind_fn<popgun_client_get_map_epoch_fn>(lib, "popgun_client_get_map_epoch");
    auto fn_get_entities = bind_fn<popgun_client_get_entities_fn>(lib, "popgun_client_get_entities");
    auto fn_get_net_stats = bind_fn<popgun_client_get_net_stats_fn>(lib, "popgun_client_get_net_stats");
    auto fn_space_obstacles = bind_fn<popgun_space_obstacles_fn>(lib, "popgun_space_obstacles");
    auto fn_send_moba_cmd = bind_fn<popgun_client_send_moba_command_fn>(lib, "popgun_client_send_moba_command");
    auto fn_get_moba_hud = bind_fn<popgun_client_get_moba_hud_fn>(lib, "popgun_client_get_moba_hud");

    auto fn_carrier_contact = bind_fn<popgun_space_carrier_contact_fn>(lib, "popgun_space_carrier_contact");
    auto fn_carrier_raycast = bind_fn<popgun_space_carrier_raycast_fn>(lib, "popgun_space_carrier_raycast");

    (void)fn_connect;
    (void)fn_clear_move;
    (void)fn_set_aim;
    (void)fn_clear_aim;
    (void)fn_set_boost;
    (void)fn_set_drift;
    (void)fn_set_missile;
    (void)fn_clear_fps;
    (void)fn_is_connecting;
    (void)fn_get_snapshot_tick;
    (void)fn_get_map_name;
    (void)fn_get_map_hash;
    (void)fn_get_map_epoch;
    (void)fn_get_entities;

    require_cond(fn_abi_version() == 2u, "popgun_abi_version == 2");
    require_cond(fn_entity_size() == 48u, "popgun_entity_size == 48");
    require_cond(fn_net_stats_size() == 64u, "popgun_net_stats_size == 64");
    require_cond(fn_obstacle_size() == 20u, "popgun_obstacle_size == 20");
    require_cond(sizeof(PopgunMobaHud) == POPGUN_MOBA_HUD_SIZE, "sizeof(PopgunMobaHud) == 80");

    require_cond(fn_is_connected(nullptr) == 0u, "is_connected(nullptr) == 0");
    require_cond(fn_get_player_id(nullptr) == 0u, "get_player_id(nullptr) == 0");

    PopgunMobaHud hud = {};
    require_cond(fn_send_moba_cmd(nullptr, POPGUN_MOBA_CMD_MOVE_TO, 0, 0, 0) == 0u, "send_moba_cmd(nullptr) == 0");
    require_cond(fn_get_moba_hud(nullptr, &hud, sizeof(PopgunMobaHud)) == 0u, "get_moba_hud(nullptr) == 0");

    const uint32_t obstacle_count = fn_space_obstacles(nullptr, 0);
    require_cond(obstacle_count > 0u, "space_obstacles count > 0");
    std::vector<PopgunObstacle> obstacles(obstacle_count);
    const uint32_t filled = fn_space_obstacles(obstacles.data(), obstacle_count);
    require_cond(filled == obstacle_count, "space_obstacles filled == count");
    require_cond(obstacles[0].radius > 0.0f, "space_obstacles[0].radius > 0");

    // Start inside Aurora Bay 01 (local [-465, -220, -19]) and cross the v6 rear wall (local y = -170), server metres.
    // Aurora origin in UE metres: [-3555, -200, -1620] -> server = (ueY, ueZ, -ueX): Bay 01 center [-420, -1639, 4020].
    float pos[3] = {-7.0f, -7.0f, -7.0f};
    float normal[3] = {-7.0f, -7.0f, -7.0f};
    require_cond(fn_carrier_contact(-420.0f, -1639.0f, 4020.0f, -320.0f, -1639.0f, 4020.0f, pos, normal) == 1u,
                 "carrier_contact hits hangar rear wall");
    require_cond(approx(normal[0], -1.0) && approx(normal[1], 0.0) && approx(normal[2], 0.0), "rear wall normal -X");
    require_cond(std::fabs(pos[0] + 374.25f) < 1e-3f, "rear wall position at x=-374.25");
    float out_pos[3] = {};
    float out_normal[3] = {};
    require_cond(fn_carrier_contact(pos[0], pos[1], pos[2], pos[0], pos[1], pos[2], out_pos, out_normal) == 0u,
                 "pushed-out position is free");
    require_cond(fn_carrier_contact(0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f, out_pos, out_normal) == 0u,
                 "open space is a miss");
    // Open lateral hangar exit (-Y local = -X server, past local y = -350) is not blocked.
    require_cond(fn_carrier_contact(-420.0f, -1639.0f, 4020.0f, -800.0f, -1639.0f, 4020.0f, out_pos, out_normal) == 0u,
                 "lateral hangar exit is open");
    // Zero-length step already embedded in the 80 m bay divider (local [-630, -220, -19]) is ejected.
    require_cond(fn_carrier_contact(-420.0f, -1639.0f, 4185.0f, -420.0f, -1639.0f, 4185.0f, pos, normal) == 1u,
                 "embedded zero-length step resolves");
    require_cond(fn_carrier_contact(pos[0], pos[1], pos[2], pos[0], pos[1], pos[2], out_pos, out_normal) == 0u,
                 "ejected embedded position is free");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    require_cond(fn_carrier_contact(-420.0f, -1639.0f, 4020.0f, -320.0f, -1639.0f, 4020.0f, nullptr, normal) == 0u,
                 "null out_pos");
    require_cond(fn_carrier_contact(-420.0f, -1639.0f, 4020.0f, -320.0f, -1639.0f, 4020.0f, pos, nullptr) == 0u,
                 "null out_normal");
    require_cond(fn_carrier_contact(nan, -1639.0f, 4020.0f, -320.0f, -1639.0f, 4020.0f, pos, normal) == 0u, "nan from");
    require_cond(fn_carrier_contact(-420.0f, -1639.0f, 4020.0f, -320.0f, inf, 4020.0f, pos, normal) == 0u, "inf to");

    const float ray_from[3] = {-420.0f, -1639.0f, 4020.0f};
    const float ray_to[3] = {-320.0f, -1639.0f, 4020.0f};
    float ray_hit[3] = {};
    float ray_normal[3] = {};
    uint8_t ray_team = 0u;
    require_cond(fn_carrier_raycast(ray_from, ray_to, ray_hit, ray_normal, &ray_team) == 1u,
                 "carrier_raycast hits hangar rear wall");
    require_cond(approx(ray_normal[0], -1.0) && approx(ray_normal[1], 0.0) && approx(ray_normal[2], 0.0),
                 "carrier_raycast rear wall normal -X");
    require_cond(ray_team == 1u || ray_team == 2u, "carrier_raycast hit team valid");
    const float open_from[3] = {0.0f, 0.0f, 0.0f};
    const float open_to[3] = {10.0f, 0.0f, 0.0f};
    require_cond(fn_carrier_raycast(open_from, open_to, ray_hit, ray_normal, &ray_team) == 0u,
                 "carrier_raycast open space miss");
    require_cond(fn_carrier_raycast(nullptr, ray_to, ray_hit, ray_normal, &ray_team) == 0u, "raycast null from");
    require_cond(fn_carrier_raycast(ray_from, nullptr, ray_hit, ray_normal, &ray_team) == 0u, "raycast null to");
    require_cond(fn_carrier_raycast(ray_from, ray_to, nullptr, ray_normal, &ray_team) == 0u, "raycast null hit");
    require_cond(fn_carrier_raycast(ray_from, ray_to, ray_hit, nullptr, &ray_team) == 0u, "raycast null normal");
    require_cond(fn_carrier_raycast(ray_from, ray_to, ray_hit, ray_normal, nullptr) == 0u, "raycast null team");
    const float nan_from[3] = {nan, -1639.0f, 4020.0f};
    const float inf_to[3] = {-320.0f, inf, 4020.0f};
    require_cond(fn_carrier_raycast(nan_from, ray_to, ray_hit, ray_normal, &ray_team) == 0u, "raycast nan from");
    require_cond(fn_carrier_raycast(ray_from, inf_to, ray_hit, ray_normal, &ray_team) == 0u, "raycast inf to");

    PopgunClient *client = fn_create();
    require_cond(client != nullptr, "client_create");

    require_cond(fn_set_rules(client, "space") == 1u, "set_rules_name");
    require_cond(fn_set_player(client, "Pilot") == 1u, "set_player_name");
    fn_config_bots(client, 2u, 1u);
    require_cond(fn_get_bot_count(client) == 0u, "get_bot_count == 0 before connect");

    fn_set_move_3d(client, 0.0f, 0.0f, 1.0f);
    fn_set_fire(client, 1u);
    fn_set_fps(client, 127, 0, 1571, 524, 1u, 0u, 0u);
    fn_poll(client, 0.016);

    uint8_t status_buf[128] = {};
    const uint32_t status_len = fn_get_status_text(client, status_buf, sizeof(status_buf));
    require_cond(status_len > 0u, "get_status_text len > 0");
    require_cond(std::strcmp(reinterpret_cast<const char *>(status_buf), "disconnected") == 0, "status == disconnected");

    PopgunNetStats stats = {};
    require_cond(fn_get_net_stats(client, &stats) == 1u, "get_net_stats");
    require_cond(stats.connected == 0u, "stats.connected == 0");

    require_cond(fn_send_moba_cmd(client, POPGUN_MOBA_CMD_MOVE_TO, 10, 20, 0) == 0u, "send_moba_cmd disconnected == 0");
    require_cond(fn_get_moba_hud(client, nullptr, sizeof(PopgunMobaHud)) == 0u, "get_moba_hud(nullptr out) == 0");
    require_cond(fn_get_moba_hud(client, &hud, sizeof(PopgunMobaHud) - 1u) == 0u, "get_moba_hud(bad size) == 0");
    require_cond(fn_get_moba_hud(client, &hud, sizeof(PopgunMobaHud)) == 0u, "get_moba_hud disconnected == 0");

    require_cond(fn_connect(client, "127.0.0.1:49999") == 1u, "connect");
    fn_config_bots(client, 2u, 1u);
    require_cond(fn_get_bot_count(client) == 2u, "get_bot_count == 2 after connect + configure_bots");

    fn_disconnect(client);
    require_cond(fn_get_bot_count(client) == 0u, "get_bot_count == 0 after disconnect");
    fn_destroy(client);
    close_lib(lib);

    std::printf("PASS: abi_test (%u obstacles, 38 symbols, coords math)\n", obstacle_count);
    return 0;
}
