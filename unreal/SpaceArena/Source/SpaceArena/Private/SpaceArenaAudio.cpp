#include "SpaceArenaAudio.h"
#include "Components/AudioComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/PackageName.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundWave.h"

namespace
{
	constexpr const TCHAR* AudioConfigSection = TEXT("SpaceArena.Audio");
	constexpr float SilentLoopFloor = 0.0001f;
	constexpr float ActiveEngineFloor = 0.002f;
	constexpr float MinUePitch = 0.4f;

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
		SpatialAttenuation->Attenuation.AttenuationShapeExtents = FVector(2500.0f, 2500.0f, 2500.0f);
		SpatialAttenuation->Attenuation.FalloffDistance = 42000.0f;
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
	EngineHumComponent = SpawnLoopComponent(Host, LoadSfxWave(TEXT("SW_spaceEngineLow_000")), SilentLoopFloor, 0.85f);
	EngineDriveComponent = SpawnLoopComponent(Host, LoadSfxWave(TEXT("SW_spaceEngineSmall_000")), SilentLoopFloor, 0.72f);
	EngineBoostComponent = SpawnLoopComponent(Host, LoadSfxWave(TEXT("SW_thrusterFire_000")), SilentLoopFloor, 0.90f);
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
		const float Gain = Master * (0.09f + SmoothSpeed * 0.11f + SmoothThrust * 0.06f);
		const float Pitch = 0.80f + SmoothSpeed * 0.28f + SmoothBoost * 0.14f;
		Hum->SetVolumeMultiplier(FMath::Max(Floor, Gain));
		Hum->SetPitchMultiplier(FMath::Max(MinUePitch, Pitch));
	}

	if (UAudioComponent* Drive = EngineDriveComponent.Get())
	{
		const float Gain = Master * (0.02f + SmoothThrust * 0.18f + SmoothSpeed * 0.08f);
		const float Pitch = 0.72f + SmoothThrust * 0.42f + SmoothSpeed * 0.22f + SmoothBoost * 0.20f;
		Drive->SetVolumeMultiplier(FMath::Max(Floor, Gain));
		Drive->SetPitchMultiplier(FMath::Max(MinUePitch, Pitch));
	}

	if (UAudioComponent* Boost = EngineBoostComponent.Get())
	{
		const float Gain = Master * (SmoothBoost * 0.34f);
		const float Pitch = 0.88f + SmoothBoost * 0.30f + SmoothSpeed * 0.12f;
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
		MissingSoundPackages.Add(Key);
		return nullptr;
	}

	if (USoundWave* Loaded = LoadObject<USoundWave>(nullptr, *ObjectPath))
	{
		SoundCache.Add(Key, Loaded);
		return Loaded;
	}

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
	float Pitch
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
		SpatialAttenuation
	);
}

void USpaceArenaAudioSubsystem::PlayPlayerLaser(UWorld* World, uint8 ShipId)
{
	static const TCHAR* Variants[3] = {
		TEXT("SW_laserLarge_000"),
		TEXT("SW_laserLarge_001"),
		TEXT("SW_laserLarge_002"),
	};
	const int32 Idx = FMath::RandRange(0, 2);
	const float ShipPitchBias = (ShipId % 4 == 3) ? 0.88f : ((ShipId % 4 == 1) ? 1.12f : 1.0f);
	const float Pitch = ShipPitchBias * FMath::FRandRange(0.95f, 1.06f);
	Play2DSfx(World, LoadSfxWave(Variants[Idx]), 0.42f, Pitch);
}

void USpaceArenaAudioSubsystem::PlayRemoteLaser3D(UWorld* World, const FVector& Location, bool bHeavy)
{
	static const TCHAR* SmallVariants[3] = {
		TEXT("SW_laserSmall_000"),
		TEXT("SW_laserSmall_001"),
		TEXT("SW_laserSmall_002"),
	};
	static const TCHAR* LargeVariants[3] = {
		TEXT("SW_laserLarge_000"),
		TEXT("SW_laserLarge_001"),
		TEXT("SW_laserLarge_002"),
	};
	const int32 Idx = FMath::RandRange(0, 2);
	const TCHAR* Name = bHeavy ? LargeVariants[Idx] : SmallVariants[Idx];
	Play3DSfx(World, LoadSfxWave(Name), Location, bHeavy ? 0.55f : 0.42f, FMath::FRandRange(0.92f, 1.08f));
}

void USpaceArenaAudioSubsystem::PlayLockBeep(UWorld* World, float Progress)
{
	const float Pitch = 0.88f + FMath::Clamp(Progress, 0.0f, 1.0f) * 0.42f;
	Play2DSfx(World, LoadSfxWave(TEXT("SW_sfx_lock_beep")), 0.36f, Pitch);
}

void USpaceArenaAudioSubsystem::PlayLockAcquired(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(TEXT("SW_sfx_lock_acquired")), 0.50f, 1.0f);
}

void USpaceArenaAudioSubsystem::PlayLockDenied(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(TEXT("SW_sfx_lock_denied")), 0.44f, 1.0f);
}

void USpaceArenaAudioSubsystem::PlayMissileLaunch(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(TEXT("SW_sfx_missile_launch")), 0.62f, FMath::FRandRange(0.96f, 1.05f));
}

void USpaceArenaAudioSubsystem::PlayEnemyShipHit(UWorld* World, bool bShieldHit, bool bBomber)
{
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (Now - LastEnemyHitSfxTime < 0.065)
	{
		return;
	}
	LastEnemyHitSfxTime = Now;

	if (bShieldHit)
	{
		const float Pitch = (bBomber ? 1.24f : 1.44f) * FMath::FRandRange(0.96f, 1.05f);
		Play2DSfx(World, LoadSfxWave(TEXT("SW_sfx_lock_beep")), 0.24f, Pitch);
		Play2DSfx(World, LoadSfxWave(TEXT("SW_laserSmall_000")), 0.18f, 1.42f * FMath::FRandRange(0.95f, 1.06f));
	}
	else
	{
		const TCHAR* Name = FMath::RandBool() ? TEXT("SW_impactMetal_000") : TEXT("SW_impactMetal_002");
		const float Pitch = (bBomber ? 0.94f : 1.18f) * FMath::FRandRange(0.95f, 1.06f);
		Play2DSfx(World, LoadSfxWave(Name), 0.42f, Pitch);
	}
}

void USpaceArenaAudioSubsystem::PlayCapitalShipHit(UWorld* World, bool bSubsystemHit, bool bDeflected)
{
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (Now - LastCapitalHitSfxTime < 0.075)
	{
		return;
	}
	LastCapitalHitSfxTime = Now;

	if (bSubsystemHit && !bDeflected)
	{
		Play2DSfx(World, LoadSfxWave(TEXT("SW_impactMetal_000")), 0.50f, FMath::FRandRange(0.68f, 0.76f));
		Play2DSfx(World, LoadSfxWave(TEXT("SW_lowFrequency_explosion_000")), 0.34f, FMath::FRandRange(0.84f, 0.95f));
	}
	else
	{
		// Heavy armor ricochet / shielded bounce — low metallic clank, never hollow forceField pipe
		Play2DSfx(World, LoadSfxWave(TEXT("SW_impactMetal_002")), 0.36f, FMath::FRandRange(0.56f, 0.64f));
	}
}

void USpaceArenaAudioSubsystem::PlayPlayerHit(UWorld* World, bool bShieldHit, bool bFlak)
{
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (Now - LastPlayerHitSfxTime < 0.075)
	{
		return;
	}
	LastPlayerHitSfxTime = Now;

	if (bFlak)
	{
		Play2DSfx(World, LoadSfxWave(TEXT("SW_explosionCrunch_000")), 0.58f, FMath::FRandRange(1.08f, 1.24f));
		Play2DSfx(World, LoadSfxWave(TEXT("SW_lowFrequency_explosion_000")), 0.46f, FMath::FRandRange(0.90f, 1.02f));
	}
	else if (bShieldHit)
	{
		Play2DSfx(World, LoadSfxWave(TEXT("SW_laserSmall_002")), 0.40f, FMath::FRandRange(0.66f, 0.76f));
		Play2DSfx(World, LoadSfxWave(TEXT("SW_impactMetal_002")), 0.24f, FMath::FRandRange(1.24f, 1.36f));
	}
	else
	{
		Play2DSfx(World, LoadSfxWave(TEXT("SW_explosionCrunch_002")), 0.54f, FMath::FRandRange(0.90f, 1.02f));
		Play2DSfx(World, LoadSfxWave(TEXT("SW_impactMetal_000")), 0.44f, FMath::FRandRange(0.76f, 0.86f));
	}
}

void USpaceArenaAudioSubsystem::PlayCollision(UWorld* World, float ImpactSpeedMps)
{
	const float Scale = FMath::Clamp(ImpactSpeedMps / 45.0f, 0.25f, 1.15f);
	const TCHAR* Name = FMath::RandBool() ? TEXT("SW_impactMetal_000") : TEXT("SW_impactMetal_002");
	Play2DSfx(World, LoadSfxWave(Name), 0.54f * Scale, FMath::FRandRange(0.78f, 0.92f));
}

void USpaceArenaAudioSubsystem::PlayExplosion3D(UWorld* World, const FVector& Location, bool bLocalDeath)
{
	if (bLocalDeath)
	{
		Play2DSfx(World, LoadSfxWave(TEXT("SW_lowFrequency_explosion_000")), 0.85f, 0.92f);
		Play2DSfx(World, LoadSfxWave(TEXT("SW_explosionCrunch_000")), 0.65f, 0.96f);
		return;
	}

	const TCHAR* Crunch = FMath::RandBool() ? TEXT("SW_explosionCrunch_000") : TEXT("SW_explosionCrunch_002");
	Play3DSfx(World, LoadSfxWave(Crunch), Location, 0.90f, FMath::FRandRange(0.88f, 1.08f));
	Play3DSfx(World, LoadSfxWave(TEXT("SW_lowFrequency_explosion_000")), Location, 0.78f, FMath::FRandRange(0.90f, 1.05f));
}

void USpaceArenaAudioSubsystem::PlayGateBoost(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(TEXT("SW_forceField_000")), 0.62f, 1.38f);
	Play2DSfx(World, LoadSfxWave(TEXT("SW_sfx_lock_acquired")), 0.35f, 1.25f);
}

void USpaceArenaAudioSubsystem::PlayBeaconHeal(UWorld* World)
{
	Play2DSfx(World, LoadSfxWave(TEXT("SW_forceField_000")), 0.48f, 1.15f);
}
