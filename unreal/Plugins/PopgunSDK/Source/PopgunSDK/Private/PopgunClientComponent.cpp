#include "PopgunClientComponent.h"

#include "PopgunNativeApi.h"

THIRD_PARTY_INCLUDES_START
#include "popgun_coords_math.h"
THIRD_PARTY_INCLUDES_END

namespace
{
	FString ReadUtf8Buffer(const uint8* Buffer, uint32 Length)
	{
		if (Buffer == nullptr || Length == 0)
		{
			return FString();
		}
		return FString(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Buffer), static_cast<int32>(Length)));
	}
}

UPopgunClientComponent::UPopgunClientComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.TickGroup = TG_PrePhysics;
}

void UPopgunClientComponent::BeginPlay()
{
	Super::BeginPlay();

	FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (!Api.IsLoaded())
	{
		return;
	}

	Client = Api.CreateClient();
	if (Client == nullptr)
	{
		return;
	}

	if (!RulesName.IsEmpty())
	{
		SetRules(RulesName);
	}
	if (!PlayerName.IsEmpty())
	{
		SetPlayerDisplayName(PlayerName);
	}
	if (bAutoConnect && !ServerAddress.IsEmpty())
	{
		Connect(ServerAddress);
	}
}

void UPopgunClientComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction
)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}

	Api.client_poll(Client, static_cast<double>(DeltaTime));
	RefreshSnapshotCache();

	const bool bNowConnected = CachedNetStats.bConnected;
	if (!bWasConnected && bNowConnected)
	{
		bWasConnected = true;
		OnConnected.Broadcast();
	}
	else if (bWasConnected && !bNowConnected)
	{
		bWasConnected = false;
		OnDisconnected.Broadcast();
	}
}

void UPopgunClientComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (Client != nullptr)
	{
		FPopgunNativeApi& Api = FPopgunNativeApi::Get();
		if (Api.IsLoaded() && Api.client_disconnect != nullptr)
		{
			Api.client_disconnect(Client);
		}
		Api.DestroyClient(Client);
		Client = nullptr;
	}

	bWasConnected = false;
	CachedEntities.Reset();
	CachedNetStats = FPopgunNetStats{};

	Super::EndPlay(EndPlayReason);
}

bool UPopgunClientComponent::Connect(const FString& Address)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Address.IsEmpty())
	{
		return false;
	}
	FTCHARToUTF8 Utf8Addr(*Address);
	return Api.client_connect(Client, Utf8Addr.Get()) != 0;
}

bool UPopgunClientComponent::ConnectConfigured()
{
	return Connect(ServerAddress);
}

void UPopgunClientComponent::Disconnect()
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_disconnect(Client);
}

bool UPopgunClientComponent::SetRules(const FString& InRulesName)
{
	RulesName = InRulesName;
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return false;
	}
	FTCHARToUTF8 Utf8Rules(*InRulesName);
	return Api.client_set_rules_name(Client, Utf8Rules.Get()) != 0;
}

bool UPopgunClientComponent::SetPlayerDisplayName(const FString& InPlayerName)
{
	PlayerName = InPlayerName;
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return false;
	}
	FTCHARToUTF8 Utf8Name(*InPlayerName);
	return Api.client_set_player_name(Client, Utf8Name.Get()) != 0;
}

void UPopgunClientComponent::SetSpaceMoveWorld(FVector WorldMoveDirection)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	const PopgunVec3f Thrust = popgun_ue_to_space_thrust(
		WorldMoveDirection.X,
		WorldMoveDirection.Y,
		WorldMoveDirection.Z
	);
	Api.client_set_move_override_3d(Client, Thrust.x, Thrust.y, Thrust.z);
}

void UPopgunClientComponent::SetRawMoveOverride3D(float MoveX, float MoveY, float MoveZ)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_set_move_override_3d(Client, MoveX, MoveY, MoveZ);
}

void UPopgunClientComponent::ClearMoveInput()
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_clear_move_override(Client);
}

void UPopgunClientComponent::SetAimInput(FVector2D Aim)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_set_aim_override(Client, static_cast<float>(Aim.X), static_cast<float>(Aim.Y));
}

void UPopgunClientComponent::ClearAimInput()
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_clear_aim_override(Client);
}

void UPopgunClientComponent::SetFireInput(bool bPressed)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_set_fire_input(Client, bPressed ? 1u : 0u);
}

void UPopgunClientComponent::SetBoostInput(bool bPressed)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_set_boost_input(Client, bPressed ? 1u : 0u);
}

void UPopgunClientComponent::SetDriftInput(bool bPressed)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_set_drift_input(Client, bPressed ? 1u : 0u);
}

void UPopgunClientComponent::SetMissileInput(bool bPressed)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_set_missile_input(Client, bPressed ? 1u : 0u);
}

void UPopgunClientComponent::SetFpsInput(
	float MoveForward,
	float MoveRight,
	FRotator ViewRotation,
	bool bFire,
	bool bJump,
	bool bSprint,
	int32 Weapon,
	int32 Character
)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}

	const int8 ForwardByte = static_cast<int8>(
		FMath::Clamp(FMath::RoundToInt(FMath::Clamp(MoveForward, -1.0f, 1.0f) * 127.0f), -127, 127)
	);
	const int8 RightByte = static_cast<int8>(
		FMath::Clamp(FMath::RoundToInt(FMath::Clamp(MoveRight, -1.0f, 1.0f) * 127.0f), -127, 127)
	);
	const PopgunFpsAngles Angles = popgun_ue_angles_to_fps_mrad(ViewRotation.Yaw, ViewRotation.Pitch);

	uint8 Buttons = 0;
	if (bFire)
	{
		Buttons |= static_cast<uint8>(1u << 0);
	}
	if (bJump)
	{
		Buttons |= static_cast<uint8>(1u << 1);
	}
	if (bSprint)
	{
		Buttons |= static_cast<uint8>(1u << 2);
	}

	const uint8 WeaponByte = static_cast<uint8>(FMath::Clamp(Weapon, 0, 255));
	const uint8 CharacterByte = static_cast<uint8>(FMath::Clamp(Character, 0, 255));

	Api.client_set_fps_input(
		Client,
		ForwardByte,
		RightByte,
		Angles.yaw_mrad,
		Angles.pitch_mrad,
		Buttons,
		WeaponByte,
		CharacterByte
	);
}

void UPopgunClientComponent::ClearFpsInput()
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	Api.client_clear_fps_input(Client);
}

void UPopgunClientComponent::ConfigureBots(int32 Count, EPopgunBotDifficulty Difficulty)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return;
	}
	const uint32 SafeCount = Count > 0 ? static_cast<uint32>(Count) : 0u;
	Api.client_configure_bots(Client, SafeCount, static_cast<uint8>(Difficulty));
}

int32 UPopgunClientComponent::GetBotCount() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return 0;
	}
	return static_cast<int32>(Api.client_get_bot_count(Client));
}

bool UPopgunClientComponent::IsConnected() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return false;
	}
	return Api.client_is_connected(Client) != 0;
}

bool UPopgunClientComponent::IsConnecting() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return false;
	}
	return Api.client_is_connecting(Client) != 0;
}

int64 UPopgunClientComponent::GetLocalPlayerId() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return 0;
	}
	return static_cast<int64>(Api.client_get_player_id(Client));
}

int64 UPopgunClientComponent::GetSnapshotTick() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return 0;
	}
	return static_cast<int64>(Api.client_get_snapshot_tick(Client));
}

FString UPopgunClientComponent::GetStatusText() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return TEXT("uninitialized");
	}
	uint8 Buffer[512] = {};
	const uint32 Written = Api.client_get_status_text(Client, Buffer, static_cast<uint32>(sizeof(Buffer)));
	return ReadUtf8Buffer(Buffer, Written);
}

FString UPopgunClientComponent::GetMapName() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return FString();
	}
	uint8 Buffer[256] = {};
	const uint32 Written = Api.client_get_map_name(Client, Buffer, static_cast<uint32>(sizeof(Buffer)));
	return ReadUtf8Buffer(Buffer, Written);
}

int64 UPopgunClientComponent::GetMapHash() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return 0;
	}
	return static_cast<int64>(Api.client_get_map_hash(Client));
}

int32 UPopgunClientComponent::GetMapEpoch() const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		return 0;
	}
	return static_cast<int32>(Api.client_get_map_epoch(Client));
}

TArray<FPopgunEntity> UPopgunClientComponent::GetEntities() const
{
	return CachedEntities;
}

bool UPopgunClientComponent::TryGetLocalEntity(FPopgunEntity& OutEntity) const
{
	for (const FPopgunEntity& Entity : CachedEntities)
	{
		if (Entity.bIsOwn)
		{
			OutEntity = Entity;
			return true;
		}
	}
	return false;
}

FPopgunNetStats UPopgunClientComponent::GetNetStats() const
{
	return CachedNetStats;
}

void UPopgunClientComponent::RefreshSnapshotCache()
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded())
	{
		CachedEntities.Reset();
		CachedNetStats = FPopgunNetStats{};
		return;
	}

	PopgunNetStats RawStats = {};
	if (Api.client_get_net_stats(Client, &RawStats) != 0)
	{
		CachedNetStats.RttMs = RawStats.rtt_ms;
		CachedNetStats.PacketLoss = RawStats.packet_loss;
		CachedNetStats.RxKbps = RawStats.rx_kbps;
		CachedNetStats.TxKbps = RawStats.tx_kbps;
		CachedNetStats.SnapshotHz = RawStats.snapshot_hz;
		CachedNetStats.InputHz = RawStats.input_hz;
		CachedNetStats.SnapshotTick = static_cast<int64>(RawStats.snapshot_tick);
		CachedNetStats.ServerTickHz = static_cast<int32>(RawStats.server_tick_hz);
		CachedNetStats.bConnected = RawStats.connected != 0;
		CachedNetStats.bConnecting = RawStats.connecting != 0;
	}

	const int32 Capacity = FMath::Clamp(MaxEntities, 1, 65535);
	TArray<PopgunEntity> RawEntities;
	RawEntities.SetNumZeroed(Capacity);

	const uint32 Count = Api.client_get_entities(Client, RawEntities.GetData(), static_cast<uint32>(Capacity));
	CachedEntities.Reset(static_cast<int32>(Count));

	for (uint32 Index = 0; Index < Count; ++Index)
	{
		const PopgunEntity& Raw = RawEntities[static_cast<int32>(Index)];
		const PopgunVec3d PosCm = popgun_server_to_ue_pos_cm(Raw.x, Raw.y, Raw.z);
		const PopgunEulerDeg Angles = popgun_server_angles_to_ue_deg(Raw.yaw, Raw.pitch);

		FPopgunEntity Item;
		Item.Id = static_cast<int64>(Raw.id);
		Item.PositionCm = FVector(PosCm.x, PosCm.y, PosCm.z);
		Item.RawServerPositionM = FVector(Raw.x, Raw.y, Raw.z);
		Item.Rotation = FRotator(Angles.pitch_deg, Angles.yaw_deg, Angles.roll_deg);
		Item.Hp = Raw.hp;
		Item.Shield = Raw.shield;
		Item.Owner = static_cast<int64>(Raw.owner);
		Item.Team = static_cast<int32>(Raw.team);
		Item.bAlive = Raw.alive != 0;
		Item.bIsOwn = Raw.is_own != 0;
		Item.bIsBot = Raw.is_bot != 0;
		Item.ShotSeq = static_cast<int32>(Raw.shot_seq);
		Item.Weapon = static_cast<int32>(Raw.weapon);
		Item.Character = static_cast<int32>(Raw.character);
		CachedEntities.Add(Item);
	}
}
