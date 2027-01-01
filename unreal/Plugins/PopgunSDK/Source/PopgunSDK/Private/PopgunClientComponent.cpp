#include "PopgunClientComponent.h"

#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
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
		ResetMapState();
		OnConnected.Broadcast();
	}
	else if (bWasConnected && !bNowConnected)
	{
		bWasConnected = false;
		ResetMapState();
		OnDisconnected.Broadcast();
	}

	if (bNowConnected)
	{
		PollMapFile();
	}
}

void UPopgunClientComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ResetMapState();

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
	ResetMapState();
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

bool UPopgunClientComponent::SendMobaMoveTo(FVector TargetWorldCm)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_send_moba_command == nullptr)
	{
		return false;
	}
	const PopgunVec3f SimM = popgun_ue_to_server_pos_m(TargetWorldCm.X, TargetWorldCm.Y, TargetWorldCm.Z);
	const int32 Xdm = FMath::RoundToInt(SimM.x * 10.0f);
	const int32 Zdm = FMath::RoundToInt(SimM.z * 10.0f);
	return Api.client_send_moba_command(Client, POPGUN_MOBA_CMD_MOVE_TO, Xdm, Zdm, 0) != 0;
}

bool UPopgunClientComponent::SendMobaCastAbility(int32 AbilitySlot, FVector TargetWorldCm)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_send_moba_command == nullptr)
	{
		return false;
	}
	const PopgunVec3f SimM = popgun_ue_to_server_pos_m(TargetWorldCm.X, TargetWorldCm.Y, TargetWorldCm.Z);
	const int32 Xdm = FMath::RoundToInt(SimM.x * 10.0f);
	const int32 Zdm = FMath::RoundToInt(SimM.z * 10.0f);
	return Api.client_send_moba_command(Client, POPGUN_MOBA_CMD_CAST_ABILITY, AbilitySlot, Xdm, Zdm) != 0;
}

bool UPopgunClientComponent::SendMobaBuyItem(int32 ItemId)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_send_moba_command == nullptr)
	{
		return false;
	}
	return Api.client_send_moba_command(Client, POPGUN_MOBA_CMD_BUY_ITEM, ItemId, 0, 0) != 0;
}

bool UPopgunClientComponent::GetMobaHud(FPopgunMobaHud& OutHud) const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_get_moba_hud == nullptr)
	{
		return false;
	}
	PopgunMobaHud Raw = {};
	if (Api.client_get_moba_hud(Client, &Raw, static_cast<uint32>(sizeof(PopgunMobaHud))) == 0)
	{
		return false;
	}

	OutHud.Gold = static_cast<int32>(Raw.gold);
	OutHud.Xp = static_cast<int32>(Raw.xp);
	OutHud.Level = static_cast<int32>(Raw.level);
	OutHud.MaxHp = Raw.max_hp;
	OutHud.MaxMana = Raw.max_mana;
	OutHud.AttackDamage = static_cast<int32>(Raw.attack_damage);
	OutHud.MoveSpeed = static_cast<float>(Raw.move_speed_dm) * 0.1f;
	OutHud.CooldownQ = Raw.cooldown_remaining[0];
	OutHud.CooldownW = Raw.cooldown_remaining[1];
	OutHud.CooldownE = Raw.cooldown_remaining[2];
	OutHud.CooldownR = Raw.cooldown_remaining[3];
	OutHud.Items.SetNum(6);
	for (int32 i = 0; i < 6; ++i)
	{
		OutHud.Items[i] = static_cast<int32>(Raw.items[i]);
	}
	OutHud.StatusFlags = static_cast<int32>(Raw.status_flags);
	OutHud.RespawnTimerSecs = Raw.respawn_timer_secs;
	OutHud.LocalTeam = static_cast<int32>(Raw.local_team);
	OutHud.Team1Kills = static_cast<int32>(Raw.team1_kills);
	OutHud.Team2Kills = static_cast<int32>(Raw.team2_kills);
	OutHud.Team1CoreHpPct = static_cast<int32>(Raw.team1_core_hp_pct);
	OutHud.Team2CoreHpPct = static_cast<int32>(Raw.team2_core_hp_pct);
	OutHud.WaveNumber = static_cast<int32>(Raw.wave_number);
	OutHud.WaveTimerSecs = Raw.wave_timer_secs;
	OutHud.WinnerTeam = static_cast<int32>(Raw.winner_team);
	OutHud.RematchTimerSecs = Raw.rematch_timer_secs;
	OutHud.MatchEpoch = static_cast<int32>(Raw.match_epoch);
	return true;
}

void UPopgunClientComponent::SetSpaceShieldCommand(uint8 Cmd)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_set_space_shield_cmd == nullptr)
	{
		return;
	}
	Api.client_set_space_shield_cmd(Client, Cmd);
}

void UPopgunClientComponent::SetSpaceRoll(float RollRad)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_set_space_roll == nullptr)
	{
		return;
	}
	Api.client_set_space_roll(Client, RollRad);
}

void UPopgunClientComponent::SetSpaceMissileTarget(int32 OwnerId)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_set_space_missile_target == nullptr)
	{
		return;
	}
	const uint32 SafeOwnerId = OwnerId > 0 ? static_cast<uint32>(OwnerId) : 0u;
	Api.client_set_space_missile_target(Client, SafeOwnerId);
}

void UPopgunClientComponent::SetSpaceNose(FVector2D Oct)
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_set_space_nose == nullptr)
	{
		return;
	}
	Api.client_set_space_nose(Client, static_cast<float>(Oct.X), static_cast<float>(Oct.Y));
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

uint8 UPopgunClientComponent::GetConfigF64(const ANSICHAR* DottedKey, double& OutValue) const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || DottedKey == nullptr || !Api.IsLoaded() || Api.client_get_config_f64 == nullptr)
	{
		return 4u;
	}
	return Api.client_get_config_f64(Client, DottedKey, &OutValue);
}

uint8 UPopgunClientComponent::GetSpaceAmmo(uint8& OutMissiles, uint8& OutTorpedoes) const
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded() || Api.client_get_space_ammo == nullptr)
	{
		return 4u;
	}
	return Api.client_get_space_ammo(Client, &OutMissiles, &OutTorpedoes);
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

bool UPopgunClientComponent::IsMapReady() const
{
	return MapLoadState == EMapLoadState::Ready;
}

FString UPopgunClientComponent::GetMapStatusText() const
{
	return MapStatusText;
}

void UPopgunClientComponent::ResetMapState()
{
	++MapRequestGeneration;
	if (PendingMapRequest.IsValid())
	{
		PendingMapRequest->OnHeaderReceived().Unbind();
		PendingMapRequest->OnRequestProgress64().Unbind();
		PendingMapRequest->OnProcessRequestComplete().Unbind();
		PendingMapRequest->CancelRequest();
		PendingMapRequest.Reset();
	}
	MapLoadState = EMapLoadState::Idle;
	MapStatusText.Reset();
	ActiveMapUrl.Reset();
	ActiveMapSha256.Reset();
	ActiveMapSize = 0;
	LastMapHash = 0;
	LastMapEpoch = 0;
}

void UPopgunClientComponent::PollMapFile()
{
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (Client == nullptr || !Api.IsLoaded()
		|| Api.client_get_map_file_url == nullptr
		|| Api.client_get_map_file_sha256 == nullptr
		|| Api.client_get_map_file_size == nullptr)
	{
		return;
	}

	const int64 CurrentHash = GetMapHash();
	const int32 CurrentEpoch = GetMapEpoch();
	if ((LastMapHash != 0 && CurrentHash != LastMapHash)
		|| (LastMapEpoch != 0 && CurrentEpoch != LastMapEpoch))
	{
		ResetMapState();
	}
	LastMapHash = CurrentHash;
	LastMapEpoch = CurrentEpoch;

	uint8 UrlBuf[1024] = {};
	const uint32 UrlLen = Api.client_get_map_file_url(Client, UrlBuf, static_cast<uint32>(sizeof(UrlBuf)));
	if (UrlLen == 0)
	{
		return;
	}
	const FString Url = ReadUtf8Buffer(UrlBuf, UrlLen);

	uint8 ShaBuf[128] = {};
	const uint32 ShaLen = Api.client_get_map_file_sha256(Client, ShaBuf, static_cast<uint32>(sizeof(ShaBuf)));
	const FString Sha256 = ReadUtf8Buffer(ShaBuf, ShaLen);
	const uint32 AnnouncedSize = Api.client_get_map_file_size(Client);

	if (Url == ActiveMapUrl && Sha256 == ActiveMapSha256 && AnnouncedSize == ActiveMapSize
		&& MapLoadState != EMapLoadState::Idle)
	{
		return;
	}

	StartMapDownload(Url, Sha256, AnnouncedSize);
}

void UPopgunClientComponent::StartMapDownload(const FString& Url, const FString& Sha256, uint32 AnnouncedSize)
{
	constexpr uint32 MaxMapDownloadBytes = 32u * 1024u * 1024u;

	if (PendingMapRequest.IsValid())
	{
		PendingMapRequest->OnHeaderReceived().Unbind();
		PendingMapRequest->OnRequestProgress64().Unbind();
		PendingMapRequest->OnProcessRequestComplete().Unbind();
		PendingMapRequest->CancelRequest();
		PendingMapRequest.Reset();
	}

	ActiveMapUrl = Url;
	ActiveMapSha256 = Sha256;
	ActiveMapSize = AnnouncedSize;

	if (AnnouncedSize == 0 || AnnouncedSize > MaxMapDownloadBytes)
	{
		MapLoadState = EMapLoadState::Failed;
		MapStatusText = TEXT("map download failed: invalid announced size");
		return;
	}

	FHttpModule& Http = FHttpModule::Get();
	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = Http.CreateRequest();
	Request->SetURL(Url);
	Request->SetVerb(TEXT("GET"));

	const uint64 MaxAllowedBytes = FMath::Min<uint64>(AnnouncedSize, MaxMapDownloadBytes);
	const uint64 Gen = ++MapRequestGeneration;
	TWeakObjectPtr<UPopgunClientComponent> WeakThis(this);
	auto AbortOversized = [](UPopgunClientComponent* Self, FHttpRequestPtr Req)
	{
		++Self->MapRequestGeneration;
		Self->MapLoadState = EMapLoadState::Failed;
		Self->MapStatusText = TEXT("map download exceeded announced size");
		if (Req.IsValid())
		{
			Req->OnHeaderReceived().Unbind();
			Req->OnRequestProgress64().Unbind();
			Req->OnProcessRequestComplete().Unbind();
			Req->CancelRequest();
		}
		Self->PendingMapRequest.Reset();
	};

	Request->OnHeaderReceived().BindLambda(
		[WeakThis, Gen, MaxAllowedBytes, AbortOversized](FHttpRequestPtr Req, const FString& HeaderName, const FString& HeaderValue)
		{
			UPopgunClientComponent* Self = WeakThis.Get();
			if (Self == nullptr || Self->MapRequestGeneration != Gen || Self->Client == nullptr)
			{
				return;
			}
			if (!HeaderName.Equals(TEXT("Content-Length"), ESearchCase::IgnoreCase))
			{
				return;
			}
			const FString Trimmed = HeaderValue.TrimStartAndEnd();
			if (Trimmed.IsEmpty() || !Trimmed.IsNumeric())
			{
				return;
			}
			const uint64 ContentLength = FCString::Strtoui64(*Trimmed, nullptr, 10);
			if (ContentLength > MaxAllowedBytes)
			{
				AbortOversized(Self, Req);
			}
		});

	Request->OnRequestProgress64().BindLambda(
		[WeakThis, Gen, MaxAllowedBytes, AbortOversized](FHttpRequestPtr Req, uint64 /*BytesSent*/, uint64 BytesReceived)
		{
			UPopgunClientComponent* Self = WeakThis.Get();
			if (Self == nullptr || Self->MapRequestGeneration != Gen || Self->Client == nullptr)
			{
				return;
			}
			if (BytesReceived > MaxAllowedBytes)
			{
				AbortOversized(Self, Req);
			}
		});

	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis, Gen, MaxAllowedBytes](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
		{
			UPopgunClientComponent* Self = WeakThis.Get();
			if (Self == nullptr || Self->MapRequestGeneration != Gen || Self->Client == nullptr)
			{
				return;
			}
			Self->PendingMapRequest.Reset();

			if (!bSucceeded || !Response.IsValid())
			{
				Self->MapLoadState = EMapLoadState::Failed;
				Self->MapStatusText = TEXT("map download failed: network error");
				return;
			}

			const int32 StatusCode = Response->GetResponseCode();
			if (StatusCode < 200 || StatusCode >= 300)
			{
				Self->MapLoadState = EMapLoadState::Failed;
				Self->MapStatusText = FString::Printf(TEXT("map download failed: HTTP %d"), StatusCode);
				return;
			}

			const TArray<uint8>& Payload = Response->GetContent();
			if (Payload.Num() <= 0)
			{
				Self->MapLoadState = EMapLoadState::Failed;
				Self->MapStatusText = TEXT("map verify failed: size mismatch");
				return;
			}
			if (static_cast<uint64>(Payload.Num()) > MaxAllowedBytes)
			{
				Self->MapLoadState = EMapLoadState::Failed;
				Self->MapStatusText = TEXT("map download exceeded announced size");
				return;
			}

			const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
			if (!Api.IsLoaded() || Api.client_verify_map_file == nullptr || Api.client_set_map_bytes == nullptr)
			{
				Self->MapLoadState = EMapLoadState::Failed;
				Self->MapStatusText = TEXT("map load failed: native API unavailable");
				return;
			}

			const uint8 VerifyRc = Api.client_verify_map_file(
				Self->Client,
				Payload.GetData(),
				static_cast<uint32>(Payload.Num()));
			if (VerifyRc != 0)
			{
				Self->MapLoadState = EMapLoadState::Failed;
				switch (VerifyRc)
				{
				case 1: Self->MapStatusText = TEXT("map verify failed: no map file announced"); break;
				case 2: Self->MapStatusText = TEXT("map verify failed: size mismatch"); break;
				case 3: Self->MapStatusText = TEXT("map verify failed: sha256 mismatch"); break;
				default: Self->MapStatusText = TEXT("map verify failed: invalid argument"); break;
				}
				return;
			}

			const uint8 SetRc = Api.client_set_map_bytes(
				Self->Client,
				Payload.GetData(),
				static_cast<uint32>(Payload.Num()));
			if (SetRc != 0)
			{
				Self->MapLoadState = EMapLoadState::Failed;
				switch (SetRc)
				{
				case 1: Self->MapStatusText = TEXT("map rejected: parse error"); break;
				case 2: Self->MapStatusText = TEXT("map rejected: hash mismatch"); break;
				default: Self->MapStatusText = TEXT("map rejected: invalid argument"); break;
				}
				return;
			}

			Self->MapLoadState = EMapLoadState::Ready;
			Self->MapStatusText = TEXT("ready");
		});

	MapLoadState = EMapLoadState::Downloading;
	MapStatusText = TEXT("downloading map");
	PendingMapRequest = Request;
	if (!Request->ProcessRequest())
	{
		PendingMapRequest.Reset();
		MapLoadState = EMapLoadState::Failed;
		MapStatusText = TEXT("map download failed: request start failed");
	}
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
		Item.Aux = Raw.aux;
		CachedEntities.Add(Item);
	}
}
