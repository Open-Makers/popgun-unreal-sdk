#include "popgun_ffi.h"

int main(void) {
    popgun_space_carrier_raycast_fn fn_raycast = NULL;
    popgun_client_send_moba_command_fn fn_cmd = NULL;
    popgun_client_get_moba_hud_fn fn_hud = NULL;
    (void)fn_raycast;
    (void)fn_cmd;
    (void)fn_hud;
    (void)sizeof(popgun_space_carrier_raycast(NULL, NULL, NULL, NULL, NULL));
    (void)sizeof(popgun_client_send_moba_command(NULL, POPGUN_MOBA_CMD_MOVE_TO, 0, 0, 0));
    (void)sizeof(popgun_client_get_moba_hud(NULL, NULL, POPGUN_MOBA_HUD_SIZE));

    if (POPGUN_ABI_VERSION != 2u) return 1;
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
