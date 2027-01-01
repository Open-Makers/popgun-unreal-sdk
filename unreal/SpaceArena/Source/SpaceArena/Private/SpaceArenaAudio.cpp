#include "SpaceArenaAudio.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/AudioComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/PackageName.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundConcurrency.h"
#include "Sound/SoundWave.h"

namespace
{
	constexpr const TCHAR* AudioConfigSection = TEXT("SpaceArena.Audio");
	constexpr float SilentLoopFloor = 0.0001f;
	constexpr float ActiveEngineFloor = 0.002f;
	constexpr float MinUePitch = 0.4f;
	constexpr float FighterInnerRadiusCm = 6000.0f;
	constexpr float FighterFalloffCm = 90000.0f;
	constexpr float LongRangeInnerRadiusCm = 25000.0f;
	constexpr float LongRangeFalloffCm = 400000.0f;
	constexpr float LongRangeCullDistCm = LongRangeInnerRadiusCm + LongRangeFalloffCm;

	const TCHAR* MusicTrackTitles[USpaceArenaAudioSubsystem::NumMusicTracks] = {
		TEXT("01 - Rebelion"),
		TEXT("02 - Darkness"),
		TEXT("03 - Space Disorder"),
		TEXT("04 - Cosmic Voyager"),
		TEXT("05 - Pulsar"),
	};

	const TCHAR* MusicAssetNames[USpaceArenaAudioSubsystem::NumMusicTracks] = {
		TEXT("SW_music_01"),
		TEXT("SW_music_02"),
		TEXT("SW_music_03"),
		TEXT("SW_music_04"),
		TEXT("SW_music_05"),
	};

	namespace SfxNames
	{
		constexpr const TCHAR* PlayerLaser[3] = {
			TEXT("SW_player_laser_v1"),
			TEXT("SW_player_laser_v2"),
			TEXT("SW_player_laser_v3"),
		};
		constexpr const TCHAR* RemoteLaserLight = TEXT("SW_remote_laser_light");
		constexpr const TCHAR* RemoteLaserHeavy = TEXT("SW_remote_laser_heavy");
		constexpr const TCHAR* LockBeep = TEXT("SW_lock_beep");
		constexpr const TCHAR* LockAcquired = TEXT("SW_lock_acquired");
		constexpr const TCHAR* LockDenied = TEXT("SW_lock_denied");
		constexpr const TCHAR* MissileLaunch = TEXT("SW_missile_launch");
		constexpr const TCHAR* TorpedoLaunch = TEXT("SW_torpedo_launch");
		constexpr const TCHAR* CapitalMainGunFire = TEXT("SW_capital_main_gun_fire");
		constexpr const TCHAR* FlakTurretFire = TEXT("SW_flak_turret_fire");
		constexpr const TCHAR* EnemyShieldHit = TEXT("SW_enemy_shield_hit");
		constexpr const TCHAR* EnemyHullHit = TEXT("SW_enemy_hull_hit");
		constexpr const TCHAR* CapitalShieldDeflect = TEXT("SW_capital_shield_deflect");
		constexpr const TCHAR* CapitalHullHit = TEXT("SW_capital_hull_hit");
		constexpr const TCHAR* PlayerShieldHit = TEXT("SW_player_shield_hit");
		constexpr const TCHAR* PlayerHullHit = TEXT("SW_player_hull_hit");
		constexpr const TCHAR* PlayerFlakHit = TEXT("SW_player_flak_hit");
		constexpr const TCHAR* Collision = TEXT("SW_collision");
		constexpr const TCHAR* ExplosionFighterNear = TEXT("SW_explosion_fighter_near");
		constexpr const TCHAR* ExplosionDistant = TEXT("SW_explosion_distant");
		constexpr const TCHAR* GateBoost = TEXT("SW_gate_boost");
		constexpr const TCHAR* BeaconHeal = TEXT("SW_beacon_heal");
		constexpr const TCHAR* EngineHumLoop = TEXT("SW_engine_hum_loop");
		constexpr const TCHAR* EngineDriveLoop = TEXT("SW_engine_drive_loop");
		constexpr const TCHAR* BoostLoop = TEXT("SW_boost_loop");
	}

	bool IsWithinCameraRange(UWorld* World, const FVector& Location, float MaxDistanceCm)
	{
		if (!World)
		{
			return false;
		}
		const APlayerController* PC = World->GetFirstPlayerController();
		if (!PC || !PC->PlayerCameraManager)
		{
			return true;
		}
		const double MaxDistSq = FMath::Square(static_cast<double>(MaxDistanceCm));
		return FVector::DistSquared(PC->PlayerCameraManager->GetCameraLocation(), Location) <= MaxDistSq;
	}
}

void USpaceArenaAudioSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	LoadSettings();

	SpatialAttenuation = NewObject<USoundAttenuation>(this);
	if (SpatialAttenuation)
	{
		SpatialAttenuation->Attenuation.bAttenuate = true;
		SpatialAttenuation->Attenuation.bSpatialize = true;
		SpatialAttenuation->Attenuation.DistanceAlgorithm = EAttenuationDistanceModel::Inverse;
		SpatialAttenuation->Attenuation.AttenuationShape = EAttenuationShape::Sphere;
		SpatialAttenuation->Attenuation.AttenuationShapeExtents = FVector(FighterInnerRadiusCm);
		SpatialAttenuation->Attenuation.FalloffDistance = FighterFalloffCm;
	}

	LongRangeAttenuation = NewObject<USoundAttenuation>(this);
	if (LongRangeAttenuation)
	{
		LongRangeAttenuation->Attenuation.bAttenuate = true;
		LongRangeAttenuation->Attenuation.bSpatialize = true;
		LongRangeAttenuation->Attenuation.DistanceAlgorithm = EAttenuationDistanceModel::Inverse;
		LongRangeAttenuation->Attenuation.AttenuationShape = EAttenuationShape::Sphere;
		LongRangeAttenuation->Attenuation.AttenuationShapeExtents = FVector(LongRangeInnerRadiusCm);
		LongRangeAttenuation->Attenuation.FalloffDistance = LongRangeFalloffCm;
	}

	SharedLongRangeConcurrency = NewObject<USoundConcurrency>(this);
	if (SharedLongRangeConcurrency)
	{
		SharedLongRangeConcurrency->Concurrency.MaxCount = 5;
		SharedLongRangeConcurrency->Concurrency.bLimitToOwner = false;
		SharedLongRangeConcurrency->Concurrency.ResolutionRule = EMaxConcurrentResolutionRule::StopFarthestThenOldest;
	}
}

void USpaceArenaAudioSubsystem::Deinitialize()
{
	CleanupWorldAudio();
	SoundCache.Empty();
	MissingSoundPackages.Empty();
	Super::Deinitialize();
}

USpaceArenaAudioSubsystem* USpaceArenaAudioSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject)
	{
		return nullptr;
	}
	UWorld* World = WorldContextObject->GetWorld();
	if (!World)
	{
		return nullptr;
	}
	UGameInstance* GI = World->GetGameInstance();
	return GI ? GI->GetSubsystem<USpaceArenaAudioSubsystem>() : nullptr;
}

FString USpaceArenaAudioSubsystem::GetTrackTitle(int32 TrackIndex) const
{
	const int32 Wrapped = ((TrackIndex % NumMusicTracks) + NumMusicTracks) % NumMusicTracks;
	return FString(MusicTrackTitles[Wrapped]);
}

void USpaceArenaAudioSubsystem::LoadSettings()
{
	if (!GConfig)
	{
		return;
	}

	bool bSavedMuted = false;
	if (GConfig->GetBool(AudioConfigSection, TEXT("bMusicMuted"), bSavedMuted, GGameUserSettingsIni))
	{
		bMusicMuted = bSavedMuted;
	}

	int32 SavedTrack = 0;
	if (GConfig->GetInt(AudioConfigSection, TEXT("MusicTrackIndex"), SavedTrack, GGameUserSettingsIni))
	{
		MusicTrackIndex = ((SavedTrack % NumMusicTracks) + NumMusicTracks) % NumMusicTracks;
	}

	float SavedMusicVol = 0.55f;
	if (GConfig->GetFloat(AudioConfigSection, TEXT("MusicVolume"), SavedMusicVol, GGameUserSettingsIni))
	{
		MusicVolume = FMath::Clamp(SavedMusicVol, 0.0f, 1.0f);
	}

	float SavedSfxVol = 0.85f;
	if (GConfig->GetFloat(AudioConfigSection, TEXT("SfxVolume"), SavedSfxVol, GGameUserSettingsIni))
	{
		SfxVolume = FMath::Clamp(SavedSfxVol, 0.0f, 1.0f);
	}
}

void USpaceArenaAudioSubsystem::SaveSettings() const
{
	if (!GConfig)
	{
		return;
	}

	GConfig->SetBool(AudioConfigSection, TEXT("bMusicMuted"), bMusicMuted, GGameUserSettingsIni);
	GConfig->SetInt(AudioConfigSection, TEXT("MusicTrackIndex"), MusicTrackIndex, GGameUserSettingsIni);
	GConfig->SetFloat(AudioConfigSection, TEXT("MusicVolume"), MusicVolume, GGameUserSettingsIni);
	GConfig->SetFloat(AudioConfigSection, TEXT("SfxVolume"), SfxVolume, GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);
}

void USpaceArenaAudioSubsystem::CleanupWorldAudio()
{
	auto StopComp = [](TWeakObjectPtr<UAudioComponent>& Comp)
	{
		if (Comp.IsValid())
		{
			Comp->Stop();
		}
		Comp.Reset();
	};

	StopComp(MusicComponent);
	StopComp(EngineHumComponent);
	StopComp(EngineDriveComponent);
	StopComp(EngineBoostComponent);

	if (AudioHostActor.IsValid())
	{
		AudioHostActor->Destroy();
	}
	AudioHostActor.Reset();
	ActiveWorld.Reset();

	LastEnemyHitSfxTime = -1.0;
	LastCapitalHitSfxTime = -1.0;
	LastPlayerHitSfxTime = -1.0;
	LastCollisionSfxTime = -1.0;
	LastMainGunSfxTime = -1.0;
	LastFlakFireSfxTime = -1.0;
}

void USpaceArenaAudioSubsystem::EnsureWorldAudio(UWorld* World)
{
	if (!World || World->bIsTearingDown)
	{
		return;
	}

	if (ActiveWorld.Get() == World && AudioHostActor.IsValid())
	{
		return;
	}

	CleanupWorldAudio();

	FActorSpawnParameters Params;
	Params.Name = MakeUniqueObjectName(World, AActor::StaticClass(), TEXT("SpaceArenaAudioHost"));
	Params.ObjectFlags = RF_Transient;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	AActor* Host = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!Host)
	{
		return;
	}

	ActiveWorld = World;
	AudioHostActor = Host;

	const float TargetMusicGain = (bMusicMuted || MusicVolume <= 0.001f)
		? SilentLoopFloor
		: FMath::Max(SilentLoopFloor, MusicVolume * 0.45f);

	MusicComponent = SpawnLoopComponent(Host, LoadMusicWave(MusicTrackIndex), TargetMusicGain, 1.0f);
	EngineHumComponent = SpawnLoopComponent(Host, LoadSfxWave(SfxNames::EngineHumLoop), SilentLoopFloor, 1.0f);
	EngineDriveComponent = SpawnLoopComponent(Host, LoadSfxWave(SfxNames::EngineDriveLoop), SilentLoopFloor, 0.95f);
	EngineBoostComponent = SpawnLoopComponent(Host, LoadSfxWave(SfxNames::BoostLoop), SilentLoopFloor, 1.0f);
}

UAudioComponent* USpaceArenaAudioSubsystem::SpawnLoopComponent(
	AActor* HostActor,
	USoundWave* Wave,
	float InitialVolume,
	float InitialPitch
)
{
	if (!HostActor || !Wave)
	{
		return nullptr;
	}

	UAudioComponent* Comp = NewObject<UAudioComponent>(HostActor);
	if (!Comp)
	{
		return nullptr;
	}

	Comp->bAutoDestroy = false;
	Comp->bIsUISound = true;
	Comp->bAllowSpatialization = false;
	// Keep persistent music and engine loops from being voice-stolen during heavy combat.
	Comp->bOverridePriority = true;
	Comp->Priority = 10.0f;
	Comp->SetSound(Wave);
	Comp->SetVolumeMultiplier(FMath::Max(SilentLoopFloor, InitialVolume));
	Comp->SetPitchMultiplier(FMath::Max(MinUePitch, InitialPitch));
	Comp->RegisterComponent();
	Comp->Play();
	return Comp;
}

void USpaceArenaAudioSubsystem::ApplyMusicVolume()
{
	if (UAudioComponent* Comp = MusicComponent.Get())
	{
		const float TargetGain = (bMusicMuted || MusicVolume <= 0.001f)
			? SilentLoopFloor
			: FMath::Max(SilentLoopFloor, MusicVolume * 0.45f);
		Comp->SetVolumeMultiplier(TargetGain);
		if (!Comp->IsPlaying() && Comp->GetSound())
		{
			Comp->Play();
		}
	}
}

void USpaceArenaAudioSubsystem::SwitchMusicTrack(int32 NewIndex)
{
	MusicTrackIndex = ((NewIndex % NumMusicTracks) + NumMusicTracks) % NumMusicTracks;
	SaveSettings();

	if (UAudioComponent* Comp = MusicComponent.Get())
	{
		if (USoundWave* Wave = LoadMusicWave(MusicTrackIndex))
		{
			Comp->Stop();
			Comp->SetSound(Wave);
			ApplyMusicVolume();
			Comp->Play();
		}
	}
}

void USpaceArenaAudioSubsystem::NextTrack()
{
	SwitchMusicTrack(MusicTrackIndex + 1);
}

void USpaceArenaAudioSubsystem::PrevTrack()
{
	SwitchMusicTrack(MusicTrackIndex - 1);
}

void USpaceArenaAudioSubsystem::SetTrackIndex(int32 TrackIndex)
{
	SwitchMusicTrack(TrackIndex);
}

void USpaceArenaAudioSubsystem::SetMusicMuted(bool bMuted)
{
	bMusicMuted = bMuted;
	SaveSettings();
	ApplyMusicVolume();
}

void USpaceArenaAudioSubsystem::ToggleMusicMuted()
{
	SetMusicMuted(!bMusicMuted);
}

void USpaceArenaAudioSubsystem::SetMusicVolume(float Volume)
{
	MusicVolume = FMath::Clamp(Volume, 0.0f, 1.0f);
	SaveSettings();
	ApplyMusicVolume();
}

void USpaceArenaAudioSubsystem::SetSfxVolume(float Volume)
{
	SfxVolume = FMath::Clamp(Volume, 0.0f, 1.0f);
	SaveSettings();
}

void USpaceArenaAudioSubsystem::UpdateEngineState(
	UWorld* World,
	float DeltaSeconds,
	float ThrustRatio,
	float SpeedRatio,
	bool bBoostActive,
	bool bInFlight
)
{
	EnsureWorldAudio(World);

	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	const float TargetThrust = bInFlight ? FMath::Clamp(ThrustRatio, 0.0f, 1.0f) : 0.0f;
	const float TargetSpeed = bInFlight ? FMath::Clamp(SpeedRatio, 0.0f, 1.0f) : 0.0f;
	const float TargetBoost = (bInFlight && bBoostActive) ? 1.0f : 0.0f;

	SmoothThrust = FMath::FInterpTo(SmoothThrust, TargetThrust, Dt, 7.5f);
	SmoothSpeed = FMath::FInterpTo(SmoothSpeed, TargetSpeed, Dt, 6.0f);
	SmoothBoost = FMath::FInterpTo(SmoothBoost, TargetBoost, Dt, bBoostActive ? 10.0f : 5.5f);
	EngineActiveGain = FMath::FInterpTo(EngineActiveGain, bInFlight ? 1.0f : 0.0f, Dt, bInFlight ? 6.0f : 8.0f);

	const float Floor = bInFlight ? ActiveEngineFloor : SilentLoopFloor;
	const float Master = SfxVolume * EngineActiveGain;

	if (UAudioComponent* Hum = EngineHumComponent.Get())
	{
		const float Gain = Master * (0.14f + SmoothSpeed * 0.14f + SmoothThrust * 0.08f);
		const float Pitch = 0.94f + SmoothSpeed * 0.14f + SmoothBoost * 0.08f;
		Hum->SetVolumeMultiplier(FMath::Max(Floor, Gain));
		Hum->SetPitchMultiplier(FMath::Max(MinUePitch, Pitch));
	}

	if (UAudioComponent* Drive = EngineDriveComponent.Get())
	{
		const float Gain = Master * (0.04f + SmoothThrust * 0.24f + SmoothSpeed * 0.10f);
		const float Pitch = 0.92f + SmoothThrust * 0.20f + SmoothSpeed * 0.10f + SmoothBoost * 0.08f;
		Drive->SetVolumeMultiplier(FMath::Max(Floor, Gain));
		Drive->SetPitchMultiplier(FMath::Max(MinUePitch, Pitch));
	}

	if (UAudioComponent* Boost = EngineBoostComponent.Get())
	{
		const float Gain = Master * (SmoothBoost * 0.42f);
		const float Pitch = 0.96f + SmoothBoost * 0.16f + SmoothSpeed * 0.08f;
		Boost->SetVolumeMultiplier(FMath::Max(Floor, Gain));
		Boost->SetPitchMultiplier(FMath::Max(MinUePitch, Pitch));
	}
}

USoundWave* USpaceArenaAudioSubsystem::LoadSoundLazy(const FString& PackagePath, const FString& ObjectPath)
{
	const FName Key(*ObjectPath);
	if (const TObjectPtr<USoundWave>* Found = SoundCache.Find(Key))
	{
		if (IsValid(*Found))
		{
			return Found->Get();
		}
	}

	if (MissingSoundPackages.Contains(Key))
	{
		return nullptr;
	}

	if (!FPackageName::DoesPackageExist(PackagePath))
	{
		UE_LOG(LogTemp, Warning, TEXT("SpaceArenaAudio: missing sound package '%s'"), *PackagePath);
		MissingSoundPackages.Add(Key);
		return nullptr;
	}

	if (USoundWave* Loaded = LoadObject<USoundWave>(nullptr, *ObjectPath))
	{
		SoundCache.Add(Key, Loaded);
		return Loaded;
	}

	UE_LOG(LogTemp, Warning, TEXT("SpaceArenaAudio: failed to load sound asset '%s'"), *ObjectPath);
	MissingSoundPackages.Add(Key);
	return nullptr;
}

USoundWave* USpaceArenaAudioSubsystem::LoadMusicWave(int32 TrackIndex)
{
	const int32 Wrapped = ((TrackIndex % NumMusicTracks) + NumMusicTracks) % NumMusicTracks;
	const FString PackagePath = FString::Printf(TEXT("/Game/Audio/Music/%s"), MusicAssetNames[Wrapped]);
	const FString ObjectPath = FString::Printf(TEXT("%s.%s"), *PackagePath, MusicAssetNames[Wrapped]);
	return LoadSoundLazy(PackagePath, ObjectPath);
}

USoundWave* USpaceArenaAudioSubsystem::LoadSfxWave(const TCHAR* AssetBaseName)
{
	const FString PackagePath = FString::Printf(TEXT("/Game/Audio/SFX/%s"), AssetBaseName);
	const FString ObjectPath = FString::Printf(TEXT("%s.%s"), *PackagePath, AssetBaseName);
	return LoadSoundLazy(PackagePath, ObjectPath);
}

bool USpaceArenaAudioSubsystem::PassRateLimit(UWorld* World, double& LastTime, double MinIntervalSec) const
{
	if (!World)
	{
		return false;
	}
	const double Now = World->GetTimeSeconds();
	if (Now < LastTime)
	{
		LastTime = -1.0;
	}
	if (LastTime >= 0.0 && (Now - LastTime) < MinIntervalSec)
	{
		return false;
	}
	LastTime = Now;
	return true;
}

void USpaceArenaAudioSubsystem::Play2DSfx(UWorld* World, USoundWave* Wave, float BaseGain, float Pitch)
{
	if (!World || !Wave || SfxVolume <= 0.001f)
	{
		return;
	}
	UGameplayStatics::PlaySound2D(
		World,
		Wave,
		FMath::Clamp(BaseGain * SfxVolume, 0.001f, 2.0f),
		FMath::Max(MinUePitch, Pitch)
	);
}

void USpaceArenaAudioSubsystem::Play3DSfx(
	UWorld* World,
	USoundWave* Wave,
	const FVector& Location,
	float BaseGain,
	float Pitch,
	USoundAttenuation* Attenuation,
	USoundConcurrency* Concurrency
)
{
	if (!World || !Wave || SfxVolume <= 0.001f)
	{
		return;
	}
	UGameplayStatics::PlaySoundAtLocation(
		World,
		Wave,
		Location,
		FMath::Clamp(BaseGain * SfxVolume, 0.001f, 2.0f),
		FMath::Max(MinUePitch, Pitch),
		0.0f,
		Attenuation ? Attenuation : SpatialAttenuation.Get(),
		Concurrency
	);
}

void USpaceArenaAudioSubsystem::PlayPlayerLaser(UWorld* World, uint8 ShipId)
{
	const TCHAR* Name = SfxNames::PlayerLaser[PlayerLaserIndex];
	PlayerLaserIndex = (PlayerLaserIndex + 1) % 3;
	const float ShipPitchBias = (ShipId % 4 == 3) ? 0.88f : ((ShipId % 4 == 1) ? 1.12f : 1.0f);
	const float Pitch = ShipPitchBias * FMath::FRandRange(0.95f, 1.05f);
	Play2DSfx(World, LoadSfxWave(Name), 0.42f, Pitch);
}

void USpaceArenaAudioSubsystem::PlayRemoteLaser3D(UWorld* World, const FVector& Location, bool bHeavy)
{
	const TCHAR* Name = bHeavy ? SfxNames::RemoteLaserHeavy : SfxNames::RemoteLaserLight;
	Play3DSfx(World, LoadSfxWave(Name), Location, bHeavy ? 0.56f : 0.62f, FMath::FRandRange(0.93f, 1.07f));
}

void USpaceArenaAudioSubsystem::PlayLockBeep(UWorld* World, float Progress)
{
	const float Pitch = 0.90f + FMath::Clamp(Progress, 0.0f, 1.0f) * 0.36f;
	Play2DSfx(World, LoadSfxWave(SfxNames::LockBeep), 0.46f, Pitch);
}

void USpaceArenaAudioSubsystem::PlayLockAcquired(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::LockAcquired), 0.56f, 1.0f);
}

void USpaceArenaAudioSubsystem::PlayLockDenied(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::LockDenied), 0.50f, 1.0f);
}

void USpaceArenaAudioSubsystem::PlayMissileLaunch(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::MissileLaunch), 0.62f, FMath::FRandRange(0.96f, 1.04f));
}

void USpaceArenaAudioSubsystem::PlayTorpedoLaunch(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::TorpedoLaunch), 0.72f, FMath::FRandRange(0.96f, 1.04f));
}

void USpaceArenaAudioSubsystem::PlayCapitalMainGunFire3D(UWorld* World, const FVector& Location)
{
	if (!IsWithinCameraRange(World, Location, LongRangeCullDistCm))
	{
		return;
	}
	if (!PassRateLimit(World, LastMainGunSfxTime, 0.12))
	{
		return;
	}
	Play3DSfx(
		World,
		LoadSfxWave(SfxNames::CapitalMainGunFire),
		Location,
		0.85f,
		FMath::FRandRange(0.94f, 1.06f),
		LongRangeAttenuation.Get(),
		SharedLongRangeConcurrency.Get()
	);
}

void USpaceArenaAudioSubsystem::PlayFlakTurretFire3D(UWorld* World, const FVector& Location)
{
	if (!IsWithinCameraRange(World, Location, LongRangeCullDistCm))
	{
		return;
	}
	if (!PassRateLimit(World, LastFlakFireSfxTime, 0.06))
	{
		return;
	}
	Play3DSfx(
		World,
		LoadSfxWave(SfxNames::FlakTurretFire),
		Location,
		0.68f,
		FMath::FRandRange(0.92f, 1.08f),
		LongRangeAttenuation.Get(),
		SharedLongRangeConcurrency.Get()
	);
}

void USpaceArenaAudioSubsystem::PlayEnemyShipHit(UWorld* World, bool bShieldHit, bool bBomber, const FVector* Location)
{
	if (!PassRateLimit(World, LastEnemyHitSfxTime, 0.065))
	{
		return;
	}

	const TCHAR* Name = bShieldHit ? SfxNames::EnemyShieldHit : SfxNames::EnemyHullHit;
	const float BaseGain = bShieldHit ? 0.50f : 0.46f;
	const float Pitch = (bBomber ? 0.90f : 1.04f) * FMath::FRandRange(0.95f, 1.05f);
	USoundWave* Wave = LoadSfxWave(Name);
	if (Location && !Location->ContainsNaN())
	{
		Play3DSfx(World, Wave, *Location, BaseGain, Pitch, SpatialAttenuation.Get());
	}
	else
	{
		Play2DSfx(World, Wave, BaseGain, Pitch);
	}
}

void USpaceArenaAudioSubsystem::PlayCapitalShipHit(UWorld* World, bool bShieldDeflect, const FVector* Location, bool bArmorDeflect)
{
	if (!PassRateLimit(World, LastCapitalHitSfxTime, 0.075))
	{
		return;
	}

	const TCHAR* Name = bShieldDeflect ? SfxNames::CapitalShieldDeflect : SfxNames::CapitalHullHit;
	const float BaseGain = bShieldDeflect ? 0.56f : (bArmorDeflect ? 0.44f : 0.62f);
	const float Pitch = bShieldDeflect
		? FMath::FRandRange(0.95f, 1.05f)
		: (bArmorDeflect ? FMath::FRandRange(0.84f, 0.92f) : FMath::FRandRange(0.94f, 1.04f));
	USoundWave* Wave = LoadSfxWave(Name);
	if (Location && !Location->ContainsNaN())
	{
		Play3DSfx(World, Wave, *Location, BaseGain, Pitch, LongRangeAttenuation.Get());
	}
	else
	{
		Play2DSfx(World, Wave, BaseGain, Pitch);
	}
}

void USpaceArenaAudioSubsystem::PlayPlayerHit(UWorld* World, bool bShieldHit, bool bFlak)
{
	if (!PassRateLimit(World, LastPlayerHitSfxTime, 0.075))
	{
		return;
	}

	if (bFlak)
	{
		Play2DSfx(World, LoadSfxWave(SfxNames::PlayerFlakHit), 0.68f, FMath::FRandRange(0.95f, 1.06f));
	}
	else if (bShieldHit)
	{
		Play2DSfx(World, LoadSfxWave(SfxNames::PlayerShieldHit), 0.54f, FMath::FRandRange(0.95f, 1.05f));
	}
	else
	{
		Play2DSfx(World, LoadSfxWave(SfxNames::PlayerHullHit), 0.62f, FMath::FRandRange(0.94f, 1.05f));
	}
}

void USpaceArenaAudioSubsystem::PlayCollision(UWorld* World, float ImpactSpeedMps)
{
	if (!PassRateLimit(World, LastCollisionSfxTime, 0.35))
	{
		return;
	}
	const float Scale = FMath::Clamp((ImpactSpeedMps - 6.0f) / 40.0f, 0.35f, 1.15f);
	Play2DSfx(World, LoadSfxWave(SfxNames::Collision), 0.60f * Scale, FMath::FRandRange(0.90f, 1.08f));
}

void USpaceArenaAudioSubsystem::PlayExplosion3D(UWorld* World, const FVector& Location, bool bLocalDeath)
{
	if (bLocalDeath)
	{
		Play2DSfx(World, LoadSfxWave(SfxNames::ExplosionFighterNear), 0.85f, 0.96f);
		return;
	}

	if (!IsWithinCameraRange(World, Location, LongRangeCullDistCm))
	{
		return;
	}
	Play3DSfx(
		World,
		LoadSfxWave(SfxNames::ExplosionDistant),
		Location,
		0.82f,
		FMath::FRandRange(0.90f, 1.08f),
		LongRangeAttenuation.Get(),
		SharedLongRangeConcurrency.Get()
	);
}

void USpaceArenaAudioSubsystem::PlayCapitalDestroyed(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::ExplosionDistant), 0.95f, 0.75f);
	Play2DSfx(World, LoadSfxWave(SfxNames::ExplosionFighterNear), 0.80f, 0.80f);
}

void USpaceArenaAudioSubsystem::PlayGateBoost(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::GateBoost), 0.68f, 1.0f);
}

void USpaceArenaAudioSubsystem::PlayBeaconHeal(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(SfxNames::BeaconHeal), 0.62f, 1.0f);
}
