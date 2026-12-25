#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "SpaceArenaPawn.generated.h"

class AActor;
class SWidget;
class UCameraComponent;
class UMaterialInstanceDynamic;
class UPopgunClientComponent;
class USceneComponent;
class USpringArmComponent;
class UStaticMeshComponent;

UCLASS()
class SPACEARENA_API ASpaceArenaPawn : public APawn
{
	GENERATED_BODY()

public:
	ASpaceArenaPawn();

	UPopgunClientComponent* GetPopgunClient() const { return PopgunClient; }
	const FString& GetServerAddress() const { return ConfiguredServerAddress; }
	const FString& GetPilotName() const { return PilotName; }
	bool IsTelemetryVisible() const { return bShowTelemetry; }
	bool IsMouseCaptured() const { return bMouseCaptured; }
	bool IsCockpitCamera() const { return bCockpitView; }
	bool IsCockpitView() const { return bCockpitView; }
	bool IsMenuVisible() const { return bMenuVisible; }
	bool AreBotsEnabled() const { return bBotsEnabled; }
	int32 GetDesiredBotCount() const { return DesiredBotCount; }
	int32 GetBotDifficulty() const { return BotDifficultyIndex; }
	int32 GetShipClass() const { return ShipClassIndex; }

	// Flight & VJoy state for HUD
	FVector2D GetVirtualJoy() const { return VirtualJoy; }
	float GetCruiseThrottle() const { return CruiseThrottle; }
	float GetEffectiveThrottle() const { return EffectiveThrottle; }
	float GetThrottleRatio() const { return EffectiveThrottle; }
	bool IsBoosting() const { return bBoosting; }
	const FQuat& GetShipQuat() const { return ShipQuat; }
	float GetVisualRollDeg() const { return VisualBankDeg; }
	FVector GetLocalVelocityCm() const { return LocalVelocityCm; }
	FVector2D GetCockpitSwayPx() const { return CockpitSwayPx; }
	bool IsOutOfBounds() const { return bOutOfBounds; }

	// Combat, weapons, damage & missile state for HUD
	float GetWeaponHeat() const { return WeaponHeat; }
	bool IsWeaponOverheated() const { return bWeaponOverheated; }
	float GetWeaponFlashAlpha() const { return WeaponFlashAlpha; }
	float GetHitmarkerAlpha() const { return HitmarkerAlpha; }
	float GetDamageFlashAlpha() const { return DamageFlashAlpha; }
	float GetShieldFlashAlpha() const { return ShieldFlashAlpha; }
	float GetBeaconHealFlashAlpha() const { return BeaconHealFlashAlpha; }
	float GetOverdriveTimer() const { return OverdriveTimer; }
	float GetRespawnTimer() const { return RespawnTimer; }
	bool IsLocalDead() const { return bLocalDead; }
	int32 GetKills() const { return Kills; }
	int32 GetDeaths() const { return Deaths; }

	int32 GetMissileAmmo() const { return MissileAmmo; }
	int32 GetMaxMissiles() const { return MaxMissiles; }
	float GetMissileRegenProgress() const { return MissileRegenProgress; }
	float GetMissileLockProgress() const { return MissileLockProgress; }
	bool IsMissileLocked() const { return MissileLockProgress >= 1.0f && LockedTargetId != 0; }
	int64 GetLockedTargetId() const { return LockedTargetId; }
	float GetMissileWarningTimer() const { return MissileWarningTimer; }
	const FString& GetMissileWarningText() const { return MissileWarningText; }

	bool TryGetRemoteShipVelocity(int64 EntityId, FVector& OutVelCm) const;
	bool IsRemoteShipFriendly(int64 EntityId) const;
	FString GetRemoteShipDisplayName(int64 EntityId) const;

	void SetMenuVisible(bool bVisible);
	void SetTelemetryVisible(bool bVisible);
	void SetPilotName(const FString& InName);
	void SetShipClass(int32 InClassIndex);
	void SetBotsEnabled(bool bEnabled);
	void SetDesiredBotCount(int32 Count);
	void SetBotDifficulty(int32 DifficultyIndex);
	void ConnectToServer(const FString& Address);
	void DisconnectFromServer();

protected:
	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	struct FRemoteShipState
	{
		TWeakObjectPtr<AActor> Actor;
		TArray<TWeakObjectPtr<UStaticMeshComponent>> ThrusterPlumes;
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> ThrusterMats;
		FVector LastTargetPos = FVector::ZeroVector;
		FVector SmoothedVelocity = FVector::ZeroVector;
		FQuat SmoothedQuat = FQuat::Identity;
		float NextBotFireTime = 0.0f;
		float LastHp = -1.0f;
		bool bWasAlive = true;
		bool bIsBot = false;
		bool bIsFriendly = false;
		bool bHitByPlayer = false;
		uint8 ShipId = 0;
	};

	struct FLaserBoltState
	{
		TWeakObjectPtr<AActor> Actor;
		FVector PositionCm = FVector::ZeroVector;
		FVector VelocityCm = FVector::ZeroVector;
		FLinearColor Color = FLinearColor(0.20f, 0.95f, 1.0f);
		int64 OwnerEntityId = 0;
		bool bFromPlayer = false;
		float RemainingTime = 0.0f;
	};

	struct FHomingMissileState
	{
		TWeakObjectPtr<AActor> Actor;
		FVector PositionCm = FVector::ZeroVector;
		FVector VelocityCm = FVector::ZeroVector;
		int64 TargetEntityId = 0;
		float RemainingTime = 0.0f;
		float TrailAccum = 0.0f;
	};

	struct FSparkParticleState
	{
		TWeakObjectPtr<AActor> Actor;
		FVector PositionCm = FVector::ZeroVector;
		FVector VelocityCm = FVector::ZeroVector;
		float InitialScale = 0.25f;
		float Age = 0.0f;
		float Lifetime = 0.35f;
	};

	struct FShockwaveState
	{
		TWeakObjectPtr<AActor> Actor;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		float Age = 0.0f;
		float Lifetime = 0.65f;
		float MaxScale = 18.0f;
	};

	void LoadUserPreferences();
	void SaveUserPreferences() const;
	void MountMenuWidget();
	void UnmountMenuWidget();
	void ApplyMouseCapture(bool bCapture);
	void ApplyCameraMode(float DeltaSeconds);
	void ApplyBotSettings();
	void RebuildOwnShipVisual();
	void UpdateLocalThrusterPlumes();
	void CycleBotCount();
	void CycleTarget(bool bNearestUnderReticle);
	void FirePlayerLaserVolley();
	void SpawnLaserBolt(
		const FVector& OriginCm,
		const FVector& VelocityCm,
		int64 OwnerEntityId,
		const FLinearColor& Color,
		bool bFromPlayer
	);
	void UpdateLaserBolts(float DeltaSeconds);
	void StepBotVisualFire(float DeltaSeconds);
	void UpdateMissileLockAndRack(float DeltaSeconds);
	void TryFireHomingMissile();
	void UpdateHomingMissiles(float DeltaSeconds);
	void SpawnHitSparks(const FVector& LocationCm, const FLinearColor& Color, int32 Count = 8);
	void SpawnExplosionVfx(const FVector& LocationCm, const FLinearColor& CoreColor);
	void SpawnTrailPuff(const FVector& LocationCm, const FLinearColor& Color, float Scale, float Lifetime);
	void UpdateTransientVfx(float DeltaSeconds);
	void ReconcileEntities(float DeltaSeconds);
	AActor* SpawnRemoteShipActor(
		int64 EntityId,
		bool bIsBot,
		bool bIsFriendly,
		const FVector& SpawnLocation,
		TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutPlumeMats
	);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USceneComponent> HullRoot;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USpringArmComponent> CameraBoom;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UCameraComponent> Camera;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPopgunClientComponent> PopgunClient;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> HullMeshes;

	TArray<TWeakObjectPtr<UStaticMeshComponent>> LocalThrusterPlumes;
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> LocalThrusterMats;

	TSharedPtr<SWidget> MenuWidget;
	TMap<int64, FRemoteShipState> RemoteShips;
	TArray<FLaserBoltState> ActiveBolts;
	TArray<FHomingMissileState> ActiveMissiles;
	TArray<FSparkParticleState> ActiveSparks;
	TArray<FShockwaveState> ActiveShockwaves;

	// Flight kinematics
	FQuat ShipQuat = FQuat::Identity;
	FVector2D VirtualJoy = FVector2D::ZeroVector;
	FVector2D CockpitSwayPx = FVector2D::ZeroVector;
	FVector LastLocalPosCm = FVector::ZeroVector;
	FVector LocalVelocityCm = FVector::ZeroVector;
	float CruiseThrottle = 0.0f;
	float EffectiveThrottle = 0.0f;
	float VisualBankDeg = 0.0f;
	float CameraShake = 0.0f;
	float MenuOrbitAngleDeg = 0.0f;
	bool bBoosting = false;
	bool bOutOfBounds = false;

	// Weapons & combat
	float LaserFireCooldown = 0.0f;
	float WeaponHeat = 0.0f;
	bool bWeaponOverheated = false;
	float WeaponFlashAlpha = 0.0f;
	float HitmarkerAlpha = 0.0f;
	float DamageFlashAlpha = 0.0f;
	float ShieldFlashAlpha = 0.0f;
	float BeaconHealFlashAlpha = 0.0f;
	float OverdriveTimer = 0.0f;
	float RespawnTimer = 0.0f;
	float LastLocalHp = -1.0f;
	float LastLocalShield = -1.0f;
	int64 LocalEntityId = 0;
	int32 LocalTeam = 0;
	int32 Kills = 0;
	int32 Deaths = 0;
	bool bLocalDead = false;
	bool bMissileQueuedThisTick = false;

	// Homing missile rack & aspect lock
	static constexpr int32 MaxMissiles = 4;
	int32 MissileAmmo = MaxMissiles;
	float MissileRegenTimer = 0.0f;
	float MissileRegenProgress = 0.0f;
	float MissileCooldown = 0.0f;
	int64 LockedTargetId = 0;
	float MissileLockProgress = 0.0f;
	float LockBeepTimer = 0.0f;
	bool bLockAcquiredPlayed = false;
	float MissileWarningTimer = 0.0f;
	FString MissileWarningText;

	// Preferences & UI state
	FString ConfiguredServerAddress = TEXT("127.0.0.1:7777");
	FString PilotName;
	FString PendingScreenshotPath;
	float PendingScreenshotTimer = -1.0f;
	float PendingScreenshotExitTimer = -1.0f;
	int32 ShipClassIndex = 0;
	int32 DesiredBotCount = 4;
	int32 BotDifficultyIndex = 1;
	int32 MouseCaptureWarmupTicks = 0;
	bool bBotsEnabled = true;
	bool bMouseCaptured = false;
	bool bCockpitView = false;
	bool bShowTelemetry = false;
	bool bMenuVisible = true;
	bool bHasLocalPosition = false;
	bool bWasConnected = false;
};
