#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "SpaceArenaAudio.generated.h"

class AActor;
class UAudioComponent;
class USoundAttenuation;
class USoundConcurrency;
class USoundWave;
class UWorld;

UCLASS()
class SPACEARENA_API USpaceArenaAudioSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	static constexpr int32 NumMusicTracks = 5;

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	static USpaceArenaAudioSubsystem* Get(const UObject* WorldContextObject);

	// Track & volume controls (persisted to GGameUserSettingsIni [SpaceArena.Audio])
	int32 GetTrackCount() const { return NumMusicTracks; }
	FString GetTrackTitle(int32 TrackIndex) const;
	int32 GetCurrentTrackIndex() const { return MusicTrackIndex; }
	bool IsMusicMuted() const { return bMusicMuted; }
	float GetMusicVolume() const { return MusicVolume; }
	float GetSfxVolume() const { return SfxVolume; }

	void NextTrack();
	void PrevTrack();
	void SetTrackIndex(int32 TrackIndex);
	void SetMusicMuted(bool bMuted);
	void ToggleMusicMuted();
	void SetMusicVolume(float Volume);
	void SetSfxVolume(float Volume);

	// Ensures persistent looping components exist in the active UWorld (safe across map/menu transitions)
	void EnsureWorldAudio(UWorld* World);

	// Continuous 3-layer engine audio (hum + drive + afterburner)
	void UpdateEngineState(
		UWorld* World,
		float DeltaSeconds,
		float ThrustRatio,
		float SpeedRatio,
		bool bBoostActive,
		bool bInFlight
	);

	// One-shot 2D / 3D combat & arena SFX
	void PlayPlayerLaser(UWorld* World, uint8 ShipId = 0);
	void PlayRemoteLaser3D(UWorld* World, const FVector& Location, bool bHeavy = false);
	void PlayLockBeep(UWorld* World, float Progress = 0.5f);
	void PlayLockAcquired(UWorld* World);
	void PlayLockDenied(UWorld* World);
	void PlayMissileLaunch(UWorld* World);
	void PlayTorpedoLaunch(UWorld* World);
	void PlayCapitalMainGunFire3D(UWorld* World, const FVector& Location);
	void PlayFlakTurretFire3D(UWorld* World, const FVector& Location);
	void PlayEnemyShipHit(UWorld* World, bool bShieldHit, bool bBomber = false, const FVector* Location = nullptr);
	void PlayCapitalShipHit(UWorld* World, bool bShieldDeflect, const FVector* Location = nullptr, bool bArmorDeflect = false);
	void PlayPlayerHit(UWorld* World, bool bShieldHit, bool bFlak = false);
	void PlayCollision(UWorld* World, float ImpactSpeedMps);
	void PlayExplosion3D(UWorld* World, const FVector& Location, bool bLocalDeath = false);
	void PlayCapitalDestroyed(UWorld* World);
	void PlayGateBoost(UWorld* World);
	void PlayBeaconHeal(UWorld* World);

private:
	void LoadSettings();
	void SaveSettings() const;
	void CleanupWorldAudio();
	void ApplyMusicVolume();
	void SwitchMusicTrack(int32 NewIndex);
	USoundWave* LoadSoundLazy(const FString& PackagePath, const FString& ObjectPath);
	USoundWave* LoadMusicWave(int32 TrackIndex);
	USoundWave* LoadSfxWave(const TCHAR* AssetBaseName);
	UAudioComponent* SpawnLoopComponent(AActor* HostActor, USoundWave* Wave, float InitialVolume, float InitialPitch);
	bool PassRateLimit(UWorld* World, double& LastTime, double MinIntervalSec) const;
	void Play2DSfx(UWorld* World, USoundWave* Wave, float BaseGain, float Pitch);
	void Play3DSfx(
		UWorld* World,
		USoundWave* Wave,
		const FVector& Location,
		float BaseGain,
		float Pitch,
		USoundAttenuation* Attenuation = nullptr,
		USoundConcurrency* Concurrency = nullptr
	);

	bool bMusicMuted = false;
	int32 MusicTrackIndex = 0;
	float MusicVolume = 0.55f;
	float SfxVolume = 0.85f;

	float SmoothThrust = 0.0f;
	float SmoothSpeed = 0.0f;
	float SmoothBoost = 0.0f;
	float EngineActiveGain = 0.0f;
	int32 PlayerLaserIndex = 0;
	double LastEnemyHitSfxTime = -1.0;
	double LastCapitalHitSfxTime = -1.0;
	double LastPlayerHitSfxTime = -1.0;
	double LastCollisionSfxTime = -1.0;
	double LastMainGunSfxTime = -1.0;
	double LastFlakFireSfxTime = -1.0;

	TWeakObjectPtr<UWorld> ActiveWorld;
	TWeakObjectPtr<AActor> AudioHostActor;
	TWeakObjectPtr<UAudioComponent> MusicComponent;
	TWeakObjectPtr<UAudioComponent> EngineHumComponent;
	TWeakObjectPtr<UAudioComponent> EngineDriveComponent;
	TWeakObjectPtr<UAudioComponent> EngineBoostComponent;

	UPROPERTY()
	TMap<FName, TObjectPtr<USoundWave>> SoundCache;

	TSet<FName> MissingSoundPackages;

	UPROPERTY()
	TObjectPtr<USoundAttenuation> SpatialAttenuation;

	UPROPERTY()
	TObjectPtr<USoundAttenuation> LongRangeAttenuation;

	UPROPERTY()
	TObjectPtr<USoundConcurrency> SharedLongRangeConcurrency;
};
