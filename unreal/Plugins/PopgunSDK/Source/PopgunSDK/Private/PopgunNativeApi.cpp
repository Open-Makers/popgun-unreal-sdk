#include "PopgunNativeApi.h"

#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"

DEFINE_LOG_CATEGORY_STATIC(LogPopgunSDK, Log, All);

namespace
{
	const TCHAR* GetPlatformSubdir()
	{
#if PLATFORM_WINDOWS
		return TEXT("Win64");
#elif PLATFORM_MAC
		return TEXT("Mac");
#elif PLATFORM_LINUX
		return TEXT("Linux");
#else
		return TEXT("");
#endif
	}

	const TCHAR* GetLibraryFileName()
	{
#if PLATFORM_WINDOWS
		return TEXT("popgun_ffi.dll");
#elif PLATFORM_MAC
		return TEXT("libpopgun_ffi.dylib");
#elif PLATFORM_LINUX
		return TEXT("libpopgun_ffi.so");
#else
		return TEXT("");
#endif
	}

	template <typename FnType>
	bool ResolveSymbol(void* Handle, const TCHAR* SymbolName, FnType& OutFn)
	{
		void* Raw = FPlatformProcess::GetDllExport(Handle, SymbolName);
		if (Raw == nullptr)
		{
			UE_LOG(LogPopgunSDK, Error, TEXT("Missing popgun_ffi export: %s"), SymbolName);
			return false;
		}
		OutFn = reinterpret_cast<FnType>(Raw);
		return true;
	}
}

FPopgunNativeApi& FPopgunNativeApi::Get()
{
	static FPopgunNativeApi Instance;
	return Instance;
}

bool FPopgunNativeApi::Load(const FString& PluginBaseDir)
{
	if (bLoaded)
	{
		return true;
	}

	const FString PlatformDir(GetPlatformSubdir());
	const FString LibFileName(GetLibraryFileName());
	if (PlatformDir.IsEmpty() || LibFileName.IsEmpty())
	{
		UE_LOG(LogPopgunSDK, Error, TEXT("Unsupported platform for popgun_ffi native library."));
		return false;
	}

	TArray<FString> Candidates;
	Candidates.Add(FPaths::Combine(FPaths::GetPath(FPlatformProcess::ExecutablePath()), LibFileName));
	Candidates.Add(FPaths::Combine(FPlatformProcess::BaseDir(), LibFileName));
	if (!PluginBaseDir.IsEmpty())
	{
		Candidates.Add(FPaths::Combine(PluginBaseDir, TEXT("Binaries"), PlatformDir, LibFileName));
		Candidates.Add(FPaths::Combine(PluginBaseDir, TEXT("Source/ThirdParty/popgun_ffi/lib"), PlatformDir, LibFileName));
	}

	FString LoadedPath;
	for (const FString& RawCandidate : Candidates)
	{
		FString Candidate = FPaths::ConvertRelativePathToFull(RawCandidate);
		if (!FPaths::FileExists(Candidate))
		{
			continue;
		}
		void* Handle = FPlatformProcess::GetDllHandle(*Candidate);
		if (Handle != nullptr)
		{
			DllHandle = Handle;
			LoadedPath = Candidate;
			break;
		}
		UE_LOG(LogPopgunSDK, Warning, TEXT("Failed to load popgun_ffi candidate: %s"), *Candidate);
	}

	if (DllHandle == nullptr)
	{
		UE_LOG(LogPopgunSDK, Error, TEXT("Could not locate or load %s."), *LibFileName);
		return false;
	}

	const bool bResolved =
		ResolveSymbol(DllHandle, TEXT("popgun_abi_version"), abi_version) &&
		ResolveSymbol(DllHandle, TEXT("popgun_entity_size"), entity_size) &&
		ResolveSymbol(DllHandle, TEXT("popgun_net_stats_size"), net_stats_size) &&
		ResolveSymbol(DllHandle, TEXT("popgun_obstacle_size"), obstacle_size) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_create"), client_create) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_destroy"), client_destroy) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_rules_name"), client_set_rules_name) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_player_name"), client_set_player_name) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_connect"), client_connect) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_disconnect"), client_disconnect) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_poll"), client_poll) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_move_override_3d"), client_set_move_override_3d) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_clear_move_override"), client_clear_move_override) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_aim_override"), client_set_aim_override) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_clear_aim_override"), client_clear_aim_override) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_fire_input"), client_set_fire_input) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_boost_input"), client_set_boost_input) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_drift_input"), client_set_drift_input) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_missile_input"), client_set_missile_input) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_fps_input"), client_set_fps_input) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_clear_fps_input"), client_clear_fps_input) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_configure_bots"), client_configure_bots) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_bot_count"), client_get_bot_count) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_is_connected"), client_is_connected) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_is_connecting"), client_is_connecting) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_player_id"), client_get_player_id) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_snapshot_tick"), client_get_snapshot_tick) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_status_text"), client_get_status_text) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_map_name"), client_get_map_name) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_map_hash"), client_get_map_hash) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_map_epoch"), client_get_map_epoch) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_map_file_url"), client_get_map_file_url) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_map_file_sha256"), client_get_map_file_sha256) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_map_file_size"), client_get_map_file_size) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_verify_map_file"), client_verify_map_file) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_set_map_bytes"), client_set_map_bytes) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_entities"), client_get_entities) &&
		ResolveSymbol(DllHandle, TEXT("popgun_client_get_net_stats"), client_get_net_stats) &&
		ResolveSymbol(DllHandle, TEXT("popgun_space_obstacles"), space_obstacles);

	if (!bResolved)
	{
		FPlatformProcess::FreeDllHandle(DllHandle);
		DllHandle = nullptr;
		ResetPointers();
		return false;
	}

	// Optional additive v2 symbols (MOBA commands & HUD).
	if (void* Raw = FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_send_moba_command")))
	{
		client_send_moba_command = reinterpret_cast<popgun_client_send_moba_command_fn>(Raw);
	}
	if (void* Raw = FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_get_moba_hud")))
	{
		client_get_moba_hud = reinterpret_cast<popgun_client_get_moba_hud_fn>(Raw);
	}

	const uint32 NativeAbi = abi_version();
	const uint32 NativeEntitySize = entity_size();
	const uint32 NativeNetStatsSize = net_stats_size();
	const uint32 NativeObstacleSize = obstacle_size();

	if (NativeAbi != POPGUN_ABI_VERSION ||
		NativeEntitySize != sizeof(PopgunEntity) ||
		NativeNetStatsSize != sizeof(PopgunNetStats) ||
		NativeObstacleSize != sizeof(PopgunObstacle))
	{
		UE_LOG(
			LogPopgunSDK,
			Error,
			TEXT("popgun_ffi ABI mismatch: abi=%u (expected %u), entity=%u (expected %u), stats=%u (expected %u), obstacle=%u (expected %u)"),
			NativeAbi,
			static_cast<uint32>(POPGUN_ABI_VERSION),
			NativeEntitySize,
			static_cast<uint32>(sizeof(PopgunEntity)),
			NativeNetStatsSize,
			static_cast<uint32>(sizeof(PopgunNetStats)),
			NativeObstacleSize,
			static_cast<uint32>(sizeof(PopgunObstacle))
		);
		FPlatformProcess::FreeDllHandle(DllHandle);
		DllHandle = nullptr;
		ResetPointers();
		return false;
	}

	space_carrier_contact = reinterpret_cast<popgun_space_carrier_contact_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_carrier_contact")));
	if (space_carrier_contact == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_carrier_contact export; carrier hull prediction disabled."));
	}
	space_can_request_dock = reinterpret_cast<popgun_space_can_request_dock_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_can_request_dock")));
	if (space_can_request_dock == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_can_request_dock export; exterior dock prompt disabled."));
	}

	space_carrier_raycast = reinterpret_cast<popgun_space_carrier_raycast_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_carrier_raycast")));
	if (space_carrier_raycast == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_carrier_raycast export; carrier hull raycasts disabled."));
	}

	space_subsystem_mount_normal = reinterpret_cast<popgun_space_subsystem_mount_normal_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_subsystem_mount_normal")));
	if (space_subsystem_mount_normal == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_subsystem_mount_normal export; falling back to heuristic subsystem normals."));
	}

	space_carrier_pose = reinterpret_cast<popgun_space_carrier_pose_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_carrier_pose")));
	if (space_carrier_pose == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_carrier_pose export."));
	}

	space_is_in_resupply_zone = reinterpret_cast<popgun_space_is_in_resupply_zone_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_is_in_resupply_zone")));
	if (space_is_in_resupply_zone == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_is_in_resupply_zone export."));
	}

	space_arena_radius = reinterpret_cast<popgun_space_arena_radius_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_space_arena_radius")));
	if (space_arena_radius == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_space_arena_radius export."));
	}

	client_set_space_shield_cmd = reinterpret_cast<popgun_client_set_space_shield_cmd_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_set_space_shield_cmd")));
	if (client_set_space_shield_cmd == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_client_set_space_shield_cmd export; shield commands disabled."));
	}

	client_set_space_roll = reinterpret_cast<popgun_client_set_space_roll_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_set_space_roll")));
	if (client_set_space_roll == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_client_set_space_roll export; roll replication disabled."));
	}
	client_set_space_missile_target = reinterpret_cast<popgun_client_set_space_missile_target_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_set_space_missile_target")));
	if (client_set_space_missile_target == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_client_set_space_missile_target export; explicit missile target disabled."));
	}
	client_set_space_nose = reinterpret_cast<popgun_client_set_space_nose_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_set_space_nose")));
	if (client_set_space_nose == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_client_set_space_nose export; nose aim replication disabled."));
	}
	client_get_config_f64 = reinterpret_cast<popgun_client_get_config_f64_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_get_config_f64")));
	if (client_get_config_f64 == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_client_get_config_f64 export; server game config lookup disabled."));
	}
	client_get_space_ammo = reinterpret_cast<popgun_client_get_space_ammo_fn>(
		FPlatformProcess::GetDllExport(DllHandle, TEXT("popgun_client_get_space_ammo")));
	if (client_get_space_ammo == nullptr)
	{
		UE_LOG(LogPopgunSDK, Warning, TEXT("popgun_ffi has no popgun_client_get_space_ammo export; server ammo lookup disabled."));
	}

	bLoaded = true;
	UE_LOG(LogPopgunSDK, Log, TEXT("Loaded popgun_ffi (ABI v%u) from %s"), NativeAbi, *LoadedPath);
	return true;
}

void FPopgunNativeApi::Unload()
{
	if (DllHandle == nullptr)
	{
		bLoaded = false;
		ResetPointers();
		return;
	}

	const int32 Remaining = ActiveClientCount.load(std::memory_order_acquire);
	if (Remaining > 0)
	{
		UE_LOG(
			LogPopgunSDK,
			Warning,
			TEXT("Skipping popgun_ffi unload because %d client handle(s) are still active."),
			Remaining
		);
		return;
	}

	FPlatformProcess::FreeDllHandle(DllHandle);
	DllHandle = nullptr;
	bLoaded = false;
	ResetPointers();
	UE_LOG(LogPopgunSDK, Log, TEXT("Unloaded popgun_ffi native library."));
}

bool FPopgunNativeApi::IsLoaded() const
{
	return bLoaded;
}

PopgunClient* FPopgunNativeApi::CreateClient()
{
	if (!bLoaded || client_create == nullptr)
	{
		return nullptr;
	}
	PopgunClient* Handle = client_create();
	if (Handle != nullptr)
	{
		ActiveClientCount.fetch_add(1, std::memory_order_acq_rel);
	}
	return Handle;
}

void FPopgunNativeApi::DestroyClient(PopgunClient* Client)
{
	if (Client == nullptr)
	{
		return;
	}
	if (client_destroy != nullptr)
	{
		client_destroy(Client);
	}
	ActiveClientCount.fetch_sub(1, std::memory_order_acq_rel);
}

int32 FPopgunNativeApi::GetActiveClientCount() const
{
	return ActiveClientCount.load(std::memory_order_acquire);
}

void FPopgunNativeApi::ResetPointers()
{
	abi_version = nullptr;
	entity_size = nullptr;
	net_stats_size = nullptr;
	obstacle_size = nullptr;
	client_create = nullptr;
	client_destroy = nullptr;
	client_set_rules_name = nullptr;
	client_set_player_name = nullptr;
	client_connect = nullptr;
	client_disconnect = nullptr;
	client_poll = nullptr;
	client_set_move_override_3d = nullptr;
	client_clear_move_override = nullptr;
	client_set_aim_override = nullptr;
	client_clear_aim_override = nullptr;
	client_set_fire_input = nullptr;
	client_set_boost_input = nullptr;
	client_set_drift_input = nullptr;
	client_set_missile_input = nullptr;
	client_set_fps_input = nullptr;
	client_clear_fps_input = nullptr;
	client_configure_bots = nullptr;
	client_get_bot_count = nullptr;
	client_is_connected = nullptr;
	client_is_connecting = nullptr;
	client_get_player_id = nullptr;
	client_get_snapshot_tick = nullptr;
	client_get_status_text = nullptr;
	client_get_map_name = nullptr;
	client_get_map_hash = nullptr;
	client_get_map_epoch = nullptr;
	client_get_map_file_url = nullptr;
	client_get_map_file_sha256 = nullptr;
	client_get_map_file_size = nullptr;
	client_verify_map_file = nullptr;
	client_set_map_bytes = nullptr;
	client_get_entities = nullptr;
	client_get_net_stats = nullptr;
	space_obstacles = nullptr;
	space_carrier_contact = nullptr;
	space_can_request_dock = nullptr;
	space_carrier_raycast = nullptr;
	space_subsystem_mount_normal = nullptr;
	space_carrier_pose = nullptr;
	space_is_in_resupply_zone = nullptr;
	space_arena_radius = nullptr;
	client_send_moba_command = nullptr;
	client_get_moba_hud = nullptr;
	client_set_space_shield_cmd = nullptr;
	client_set_space_roll = nullptr;
	client_set_space_missile_target = nullptr;
	client_set_space_nose = nullptr;
	client_get_config_f64 = nullptr;
	client_get_space_ammo = nullptr;
}
