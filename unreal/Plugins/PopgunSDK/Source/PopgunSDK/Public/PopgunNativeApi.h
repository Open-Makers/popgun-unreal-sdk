#pragma once

#include "CoreMinimal.h"

#include <atomic>

THIRD_PARTY_INCLUDES_START
#include "popgun_ffi.h"
THIRD_PARTY_INCLUDES_END

struct POPGUNSDK_API FPopgunNativeApi
{
	static FPopgunNativeApi& Get();

	bool Load(const FString& PluginBaseDir);
	void Unload();
	bool IsLoaded() const;

	PopgunClient* CreateClient();
	void DestroyClient(PopgunClient* Client);
	int32 GetActiveClientCount() const;

	popgun_abi_version_fn abi_version = nullptr;
	popgun_entity_size_fn entity_size = nullptr;
	popgun_net_stats_size_fn net_stats_size = nullptr;
	popgun_obstacle_size_fn obstacle_size = nullptr;
	popgun_client_create_fn client_create = nullptr;
	popgun_client_destroy_fn client_destroy = nullptr;
	popgun_client_set_rules_name_fn client_set_rules_name = nullptr;
	popgun_client_set_player_name_fn client_set_player_name = nullptr;
	popgun_client_connect_fn client_connect = nullptr;
	popgun_client_disconnect_fn client_disconnect = nullptr;
	popgun_client_poll_fn client_poll = nullptr;
	popgun_client_set_move_override_3d_fn client_set_move_override_3d = nullptr;
	popgun_client_clear_move_override_fn client_clear_move_override = nullptr;
	popgun_client_set_aim_override_fn client_set_aim_override = nullptr;
	popgun_client_clear_aim_override_fn client_clear_aim_override = nullptr;
	popgun_client_set_fire_input_fn client_set_fire_input = nullptr;
	popgun_client_set_boost_input_fn client_set_boost_input = nullptr;
	popgun_client_set_drift_input_fn client_set_drift_input = nullptr;
	popgun_client_set_missile_input_fn client_set_missile_input = nullptr;
	popgun_client_set_fps_input_fn client_set_fps_input = nullptr;
	popgun_client_clear_fps_input_fn client_clear_fps_input = nullptr;
	popgun_client_configure_bots_fn client_configure_bots = nullptr;
	popgun_client_get_bot_count_fn client_get_bot_count = nullptr;
	popgun_client_is_connected_fn client_is_connected = nullptr;
	popgun_client_is_connecting_fn client_is_connecting = nullptr;
	popgun_client_get_player_id_fn client_get_player_id = nullptr;
	popgun_client_get_snapshot_tick_fn client_get_snapshot_tick = nullptr;
	popgun_client_get_status_text_fn client_get_status_text = nullptr;
	popgun_client_get_map_name_fn client_get_map_name = nullptr;
	popgun_client_get_map_hash_fn client_get_map_hash = nullptr;
	popgun_client_get_map_epoch_fn client_get_map_epoch = nullptr;
	popgun_client_get_map_file_url_fn client_get_map_file_url = nullptr;
	popgun_client_get_map_file_sha256_fn client_get_map_file_sha256 = nullptr;
	popgun_client_get_map_file_size_fn client_get_map_file_size = nullptr;
	popgun_client_verify_map_file_fn client_verify_map_file = nullptr;
	popgun_client_set_map_bytes_fn client_set_map_bytes = nullptr;
	popgun_client_get_entities_fn client_get_entities = nullptr;
	popgun_client_get_net_stats_fn client_get_net_stats = nullptr;
	popgun_space_obstacles_fn space_obstacles = nullptr;
	// Optional: absent in older native libraries.
	popgun_space_carrier_contact_fn space_carrier_contact = nullptr;
	popgun_space_can_request_dock_fn space_can_request_dock = nullptr;
	popgun_space_carrier_raycast_fn space_carrier_raycast = nullptr;
	popgun_space_subsystem_mount_normal_fn space_subsystem_mount_normal = nullptr;
	popgun_space_carrier_pose_fn space_carrier_pose = nullptr;
	popgun_space_is_in_resupply_zone_fn space_is_in_resupply_zone = nullptr;
	popgun_space_arena_radius_fn space_arena_radius = nullptr;
	popgun_client_send_moba_command_fn client_send_moba_command = nullptr;
	popgun_client_get_moba_hud_fn client_get_moba_hud = nullptr;
	popgun_client_set_space_shield_cmd_fn client_set_space_shield_cmd = nullptr;
	popgun_client_set_space_roll_fn client_set_space_roll = nullptr;
	popgun_client_set_space_missile_target_fn client_set_space_missile_target = nullptr;
	popgun_client_set_space_nose_fn client_set_space_nose = nullptr;
	popgun_client_get_config_f64_fn client_get_config_f64 = nullptr;
	popgun_client_get_space_ammo_fn client_get_space_ammo = nullptr;

private:
	FPopgunNativeApi() = default;
	FPopgunNativeApi(const FPopgunNativeApi&) = delete;
	FPopgunNativeApi& operator=(const FPopgunNativeApi&) = delete;

	void ResetPointers();

	void* DllHandle = nullptr;
	bool bLoaded = false;
	std::atomic<int32> ActiveClientCount{0};
};
