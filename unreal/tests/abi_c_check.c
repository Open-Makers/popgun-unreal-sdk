#include "popgun_ffi.h"

int main(void) {
    popgun_client_set_map_bytes_fn fn_set_map = NULL;
    popgun_space_carrier_raycast_fn fn_raycast = NULL;
    popgun_space_carrier_pose_fn fn_pose = NULL;
    popgun_space_is_in_resupply_zone_fn fn_resupply = NULL;
    popgun_space_arena_radius_fn fn_arena_radius = NULL;
    popgun_client_send_moba_command_fn fn_cmd = NULL;
    popgun_client_get_moba_hud_fn fn_hud = NULL;
    popgun_client_get_config_f64_fn fn_cfg = NULL;
    popgun_client_get_space_ammo_fn fn_ammo = NULL;
    (void)fn_set_map;
    (void)fn_raycast;
    (void)fn_pose;
    (void)fn_resupply;
    (void)fn_arena_radius;
    (void)fn_cmd;
    (void)fn_hud;
    (void)fn_cfg;
    (void)fn_ammo;
    (void)sizeof(popgun_client_set_map_bytes(NULL, NULL, 0u));
    (void)sizeof(popgun_space_obstacles(NULL, NULL, 0u));
    (void)sizeof(popgun_space_can_request_dock(NULL, 0u, 0.0f, 0.0f, 0.0f));
    (void)sizeof(popgun_space_carrier_contact(NULL, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, NULL, NULL));
    (void)sizeof(popgun_space_carrier_raycast(NULL, NULL, NULL, NULL, NULL, NULL));
    (void)sizeof(popgun_space_subsystem_mount_normal(NULL, 0.0f, 0.0f, 0.0f, NULL));
    (void)sizeof(popgun_space_carrier_pose(NULL, 0u, NULL, NULL));
    (void)sizeof(popgun_space_is_in_resupply_zone(NULL, 0u, 0.0f, 0.0f, 0.0f));
    (void)sizeof(popgun_space_arena_radius(NULL, NULL));
    (void)sizeof(popgun_client_send_moba_command(NULL, POPGUN_MOBA_CMD_MOVE_TO, 0, 0, 0));
    (void)sizeof(popgun_client_get_moba_hud(NULL, NULL, POPGUN_MOBA_HUD_SIZE));
    (void)sizeof(popgun_client_get_config_f64(NULL, NULL, NULL));
    (void)sizeof(popgun_client_get_space_ammo(NULL, NULL, NULL));

    if (POPGUN_ABI_VERSION != 3u) return 1;
    if (POPGUN_SPACE_NO_MAP != 2u) return 10;
    if (POPGUN_MOBA_HUD_SIZE != 80u) return 2;
    if (sizeof(PopgunMobaHud) != 80u) return 3;
    if (offsetof(PopgunMobaHud, max_hp) != 20u) return 4;
    if (offsetof(PopgunMobaHud, cooldown_remaining) != 40u) return 5;
    if (offsetof(PopgunMobaHud, items) != 56u) return 6;
    if (offsetof(PopgunMobaHud, match_epoch) != 68u) return 7;
    if (offsetof(PopgunMobaHud, local_team) != 74u) return 8;
    if (offsetof(PopgunMobaHud, team2_core_hp_pct) != 79u) return 9;
    return 0;
}
