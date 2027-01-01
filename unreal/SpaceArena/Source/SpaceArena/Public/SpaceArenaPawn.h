#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "SpaceArenaCarrierAssault.h"
#include "SpaceArenaPawn.generated.h"

class AActor;
struct FPopgunEntity;
class SWidget;
class UCameraComponent;
class UMaterialInstanceDynamic;
class UPopgunClientComponent;
class USceneComponent;
class USpringArmComponent;
class UStaticMeshComponent;
#if PLATFORM_MAC
class FSpaceArenaMacMouse;
#endif

struct FDisplayedRemoteShip
{
	int64 EntityId = 0;
	FVector PositionCm = FVector::ZeroVector;
	FVector VelocityCm = FVector::ZeroVector;
	float Shield = 100.0f;
	float Hp = 100.0f;
	bool bAlive = true;
	bool bIsBot = false;
	bool bIsFriendly = false;
	uint8 ShipId = 0;
	int32 EntityKind = 0;
	int32 Team = 0;
	float MaxHp = 100.0f;
	float MaxShield = 100.0f;
};

// Carrier Assault battle state mirrored from replicated entities (index 1 = Aurora, 2 = Bastion).
struct FCarrierAssaultHud
{
	float RemainingSecs = 0.0f;
	bool bShieldGenAlive[3] = { true, true, true };
	bool bShieldGenSeen[3] = {};
	int32 ShieldGenAlive[3] = { 2, 2, 2 };
	int32 TurretAlive[3] = {};
	int32 TurretTotal[3] = {};
	int32 EngineAlive[3] = { 4, 4, 4 };
	int32 OuterAlive[3] = { 18, 18, 18 };
	bool bCoreUnlocked[3] = { false, false, false };
	float CoreHp[3] = {};
	bool bCoreSeen[3] = {};
	bool bCoreAlive[3] = {};
	bool bRoundOver = false;
	int32 WinnerTeam = 0;
	float NextSortieSecs = 0.0f;
};

struct FSpaceArenaRadarContact
{
	FVector WorldLocation = FVector::ZeroVector;
	bool bIsFriendly = false;
	bool bIsLocked = false;
};

namespace SpaceArenaDock
{
	constexpr uint8 DockPhaseNone = 0;
	constexpr uint8 DockPhaseApproach = 1;
	constexpr uint8 DockPhaseLanded = 2;
	constexpr uint8 DockToggleShieldCmd = 6;
	constexpr float GearExtendDurationSec = 0.6f;
	constexpr float GearRetractDurationSec = 0.4f;

	inline uint8 DecodeDockPhase(uint8 Aux)
	{
		const uint8 Phase = Aux & 0x3u;
		return (Phase <= DockPhaseLanded) ? Phase : DockPhaseNone;
	}

	inline float StepLandingGearAlpha(float CurrentAlpha, uint8 DockPhase, float DeltaSeconds)
	{
		const float Clamped = FMath::Clamp(CurrentAlpha, 0.0f, 1.0f);
		if (DeltaSeconds <= 0.0f)
		{
			return Clamped;
		}
		const bool bShouldExtend = (DockPhase == DockPhaseApproach || DockPhase == DockPhaseLanded);
		if (bShouldExtend)
		{
			return FMath::Clamp(Clamped + DeltaSeconds / GearExtendDurationSec, 0.0f, 1.0f);
		}
		return FMath::Clamp(Clamped - DeltaSeconds / GearRetractDurationSec, 0.0f, 1.0f);
	}

	// Visual-only hull drop so short gear meets the pad while landed.
	inline float StepSettleCm(float CurrentCm, float MaxDropCm, uint8 GearPhase, float DeltaSeconds)
	{
		const float Target = (GearPhase == DockPhaseLanded) ? MaxDropCm : 0.0f;
		return FMath::FInterpTo(CurrentCm, Target, DeltaSeconds, 2.4f);
	}
}

enum class ESecondary : uint8
{
	Missile,
	Torpedo,
};

UCLASS()
class SPACEARENA_API ASpaceArenaPawn : public APawn
{
	GENERATED_BODY()

public:
	ASpaceArenaPawn();
	ASpaceArenaPawn(FVTableHelper& Helper);
	virtual ~ASpaceArenaPawn() override;

	UPopgunClientComponent* GetPopgunClient() const { return PopgunClient; }
	const FString& GetServerAddress() const { return ConfiguredServerAddress; }
	const FString& GetPilotName() const { return PilotName; }
	bool IsTelemetryVisible() const { return bShowTelemetry; }
	bool IsControlsOverlayVisible() const { return bShowControlsOverlay; }
	bool IsMouseCaptured() const { return bMouseCaptured; }
	uint64 GetMacMouseEventCount() const;
	FVector2D GetLastConsumedMouseDelta() const { return LastConsumedMouseDelta; }
	bool IsCockpitCamera() const { return bCockpitView; }
	bool IsCockpitView() const { return bCockpitView; }
	bool IsViperClass() const { return (ShipClassIndex % 4) == 0; }
	bool HasLoadedCockpitMesh() const;
	bool IsUsing3DCockpit() const;
	bool IsLandingCinematicActive() const { return LandingCinematicSec >= 0.0f; }
	float GetLandingCinematicSec() const { return LandingCinematicSec; }
	FTransform GetCameraWorldTransform() const;
	float GetCameraFovDeg() const;
	static bool Evaluate3DCockpitVisible(bool bInCockpitView, bool bInMenuVisible, bool bInLocalDead, int32 InShipClassIndex, bool bHasLoadedMesh);
	static void GetChaseCameraParamsForClass(int32 InShipClassIndex, float& OutBaseArm, float& OutBoostArm, float& OutBaseZ);
	bool IsMenuVisible() const { return bMenuVisible; }
	bool AreBotsEnabled() const { return bBotsEnabled; }
	int32 GetDesiredBotCount() const { return DesiredBotCount; }
	int32 GetBotDifficulty() const { return BotDifficultyIndex; }
	int32 GetShipClass() const { return ShipClassIndex; }

	// Flight & aim state for HUD
	static constexpr float BaseMaxTurnDeg = 100.0f;
	static constexpr float GimbalConeDeg = 24.0f;
	static constexpr float MinMouseSensitivity = 0.20f;
	static constexpr float MaxMouseSensitivity = 3.00f;
	static float GetLocalRespawnDelaySec() { return SpaceArenaServerRules::Get().RespawnSecs; }
	static float GetMaxHull() { return SpaceArenaServerRules::Get().MaxHull; }
	static float GetMaxShield() { return SpaceArenaServerRules::Get().MaxShield; }
	static FVector SafeUnitDir(const FVector& V, const FVector& Fallback = FVector::ForwardVector);

	float GetMouseSensitivity() const { return MouseSensitivity; }
	void SetMouseSensitivity(float InSensitivity, bool bSave = true);
	bool IsMouseYInverted() const { return bInvertMouseY; }
	void SetInvertMouseY(bool bInvert, bool bSave = true);
	bool IsMouseXInverted() const { return bInvertMouseX; }
	void SetInvertMouseX(bool bInvert, bool bSave = true);

	void GetViewAimRay(FVector& OutOrigin, FVector& OutDir) const;
	FVector GetAimDirWorld() const;
	FVector GetGimbalAimDirWorld() const;
	FVector GetMuzzleOriginWorld() const;
	FVector ComputeTargetLeadPosition(const FVector& TargetPosCm, const FVector& TargetVelCm) const;
	FVector GetAimConvergenceWorld(float* OutAimRangeCm = nullptr, bool* bOutSnappedToLead = nullptr, int64* OutSnappedTargetId = nullptr) const;
	void GatherRadarContacts(TArray<FSpaceArenaRadarContact>& OutContacts) const;
	float GetCruiseThrottle() const { return CruiseThrottle; }
	float GetEffectiveThrottle() const { return EffectiveThrottle; }
	float GetThrottleRatio() const { return EffectiveThrottle; }
	bool IsBoosting() const { return bBoosting; }
	bool IsMatchingTargetSpeed() const { return bMatchTargetSpeed; }
	float GetTargetSpeedMps() const;
	void ToggleMatchTargetSpeed();
	void ToggleAutoMatchSpeed();
	bool IsAutoMatchSpeed() const { return bAutoMatchSpeed; }
	const FQuat& GetShipQuat() const { return ShipQuat; }
	FVector GetLocalVelocityCm() const { return LocalVelocityCm; }
	FVector2D GetCockpitSwayPx() const { return CockpitSwayPx; }
	FVector2D GetVirtualSteerStick() const;
	// World point 1 km out along the mouse-aim direction the ship is turning toward
	FVector GetMouseAimPointWorld() const;
	bool IsOutOfBounds() const { return bOutOfBounds; }

	// Combat, weapons, damage & missile state for HUD
	float GetWeaponFlashAlpha() const { return WeaponFlashAlpha; }
	float GetHitmarkerAlpha() const { return HitmarkerAlpha; }
	float GetDamageFlashAlpha() const { return DamageFlashAlpha; }
	float GetShieldFlashAlpha() const { return ShieldFlashAlpha; }
	float GetDamageIndicatorAlpha() const { return DamageIndicatorAlpha; }
	float GetFlakWarningAlpha() const { return FlakWarningAlpha; }
	bool TryGetLastDamageSourcePos(FVector& OutPosCm) const;
	float GetBeaconHealFlashAlpha() const { return BeaconHealFlashAlpha; }
	float GetOverdriveTimer() const { return OverdriveTimer; }
	float GetRespawnTimer() const { return RespawnTimer; }
	bool IsLocalDead() const { return bLocalDead; }
	int32 GetKills() const { return Kills; }
	int32 GetDeaths() const { return Deaths; }

	int32 GetMissileAmmo() const { return MissileAmmo; }
	int32 GetMaxMissiles() const { return SpaceArenaServerRules::Get().MaxMissiles; }
	float GetMissileRegenProgress() const { return 0.0f; }
	float GetMissileLockProgress() const { return MissileLockProgress; }
	float GetMissileLockRemainingSeconds() const { return IsMissileLocked() ? MissileLockRemainingSec : 0.0f; }
	bool IsMissileLocked() const { return LockedTargetId >= 0 && MissileLockProgress >= 1.0f && MissileLockRemainingSec > 0.0f; }
	int64 GetLockedTargetId() const { return LockedTargetId; }
	ESecondary GetSelectedSecondary() const { return SelectedSecondary; }

	// Carrier Assault HUD state
	bool IsCarriersAssault() const;
	bool HasMapLoadTimedOut() const { return MapWaitElapsedSec >= 5.0f; }
	int32 GetLocalTeam() const { return LocalTeam; }
	const FCarrierAssaultHud& GetAssaultHud() const { return Assault; }
	bool AreCarrierShieldsUp(uint8 Team) const;
	bool IsCarrierCoreUnlocked(uint8 Team) const;
	bool IsSubsystemImmune(int32 EntityKind, uint8 Team) const;
	bool IsSelectedTargetMissileLockEligible() const;
	void GatherAssaultMarkers(TArray<FDisplayedRemoteShip>& OutMarkers) const;
	void GatherCarrierSubsystems(int32 Team, TArray<FDisplayedRemoteShip>& OutSubsystems) const;
	int32 GetTorpedoAmmo() const { return TorpedoAmmo; }
	int32 GetMaxTorpedoes() const { return SpaceArenaAssault::MaxTorpedoes(); }
	float GetTorpedoReloadRemainingSec() const { return TorpedoCooldown; }
	float GetTorpedoCooldownProgress() const
	{
		const float CooldownSec = SpaceArenaAssault::TorpedoCooldownSec();
		return (TorpedoCooldown > 0.0f && CooldownSec > 0.0f)
			? 1.0f - FMath::Clamp(TorpedoCooldown / CooldownSec, 0.0f, 1.0f)
			: 1.0f;
	}
	bool IsNearResupply() const;
	uint8 GetDockPhase() const { return OwnDockPhase; }
	bool IsDocked() const { return OwnDockPhase != SpaceArenaDock::DockPhaseNone; }
	bool IsLanded() const { return OwnDockPhase == SpaceArenaDock::DockPhaseLanded; }
	bool IsInOwnHangar() const;
	bool CanRequestDock() const;
	bool IsExteriorDockApproach() const { return bOwnExteriorDockApproach; }
	float GetResupplyFlashAlpha() const { return ResupplyFlashAlpha; }
	float GetShieldsDownBannerTimer() const { return ShieldsDownBannerTimer; }
	const FString& GetShieldsDownBannerText() const { return ShieldsDownBannerText; }
	SpaceArenaAssault::EHitFeedback GetHitFeedbackKind() const { return HitFeedbackKind; }
	const FString& GetHitFeedbackLabel() const { return HitFeedbackLabel; }
	float GetHitFeedbackAlpha() const { return HitFeedbackAlpha; }
	float GetMissileWarningTimer() const { return MissileWarningTimer; }
	const FString& GetMissileWarningText() const { return MissileWarningText; }

	bool TryGetDisplayedRemoteShip(int64 EntityId, FDisplayedRemoteShip& OutShip) const;
	float GetDisplayedPlayerShield() const;
	float GetDisplayedPlayerHp() const;
	bool GetOwnShieldQuads(float OutFrac[4]) const;
	float GetEffectiveLaserSpeedCm() const;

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
	virtual void PawnClientRestart() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	struct FPredictionSample
	{
		double TimeSec = 0.0;
		FVector PosCm = FVector::ZeroVector;
	};

	struct FRemoteShipState
	{
		TWeakObjectPtr<AActor> Actor;
		TArray<TWeakObjectPtr<UStaticMeshComponent>> ThrusterPlumes;
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> ThrusterMats;
		TArray<FVector> ExhaustBaseOffsets;
		FVector CurrSnapPosCm = FVector::ZeroVector;
		FVector SnapVelocityCm = FVector::ZeroVector;
		FQuat SmoothedQuat = FQuat::Identity;
		float TimeSinceSnap = 0.0f;
		float VisualBankDeg = 0.0f;
		uint32 LastUpdatedTick = 0;
		bool bHasSnap = false;
		float NextBotFireTime = 0.0f;
		float ClientShield = 100.0f;
		float ClientHp = 100.0f;
		float PendingClientDmg = 0.0f;
		float ShieldRegenTimer = 0.0f;
		float DeadTimer = 0.0f;
		float LastSrvShield = 100.0f;
		float LastSrvHp = 100.0f;
		bool bClientAlive = true;
		bool bIsBot = false;
		bool bIsFriendly = false;
		bool bHitByPlayer = false;
		bool bKillCountedThisLife = false;
		uint8 ShipId = 0;
		int64 OwnerId = 0;
		int32 EntityKind = 0;
		int32 Team = 0;
		float MaxHp = 100.0f;
		float MaxShield = 100.0f;
		float NextDamageSparkTime = 0.0f;
		float NextDamageSmokeTime = 0.0f;
		uint8 DockPhase = SpaceArenaDock::DockPhaseNone;
		float GearAlpha = 0.0f;
		float GearSettleMaxCm = 0.0f;
		float GearSettleCm = 0.0f;
		FVector AppliedSettleOffsetCm = FVector::ZeroVector;
		TWeakObjectPtr<USceneComponent> LandingGearRoot;
		SpaceArenaAssault::FObjectiveVisual Objective;
	};

	struct FLaserBoltState
	{
		TWeakObjectPtr<AActor> Actor;
		FVector PositionCm = FVector::ZeroVector;
		FVector VelocityCm = FVector::ZeroVector;
		FLinearColor Color = FLinearColor(0.20f, 0.95f, 1.0f);
		int64 OwnerEntityId = 0;
		float Damage = 18.0f;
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

	struct FCarrierDeathSequence
	{
		FVector CoreCm = FVector::ZeroVector;
		TArray<FVector> BlastPointsCm;
		float ElapsedSec = 0.0f;
		float NextBlastSec = 0.0f;
		bool bFinalBlastDone = false;
	};

	void LoadUserPreferences();
	void SaveUserPreferences() const;
	void MountMenuWidget();
	void UnmountMenuWidget();
	void ApplyMouseCapture(bool bCapture);
	void ResetSteeringAndCameraState(bool bSnapChaseCam = true);
	void ApplyCameraMode(float DeltaSeconds);
	void UpdateCockpitMeshVisibility();
	void ApplyBotSettings();
	void RebuildOwnShipVisual();
	void UpdateLocalThrusterPlumes();
	void CycleTarget(
		bool bNearestUnderReticle,
		bool bPlayAudio = true,
		SpaceArenaAssault::ETargetFilter Filter = SpaceArenaAssault::ETargetFilter::All,
		bool bReverse = false,
		bool bByDistance = false
	);
	void RecordPredictionSample(double TimeSec, const FVector& PosCm);
	FVector SamplePredictionHistory(double TargetTimeSec) const;
	void ClearAndSeedPredictionHistory(double TimeSec, const FVector& PosCm);
	void ShiftPredictionHistory(const FVector& DeltaCm);
	void EnsureCombatMaterials();
	void FirePlayerLaserVolley();
	void SpawnLaserBolt(
		const FVector& OriginCm,
		const FVector& VelocityCm,
		int64 OwnerEntityId,
		const FLinearColor& Color,
		bool bFromPlayer,
		float Damage = 18.0f
	);
	void UpdateLaserBolts(float DeltaSeconds);
	void StepBotVisualFire(float DeltaSeconds);
	void DamageRemoteShip(
		int64 EntityId,
		FRemoteShipState& State,
		float Damage,
		const FVector& HitPosCm,
		bool bByPlayer,
		bool bIsServerReconcile = false
	);
	void DamageLocalPlayer(float Damage, const FVector& HitPosCm, bool bIsServerReconcile = false, bool bFlak = false);
	void TriggerLocalDeath(const FVector& ExplosionPosCm);
	void ResetMissileLock(int64 NewTargetId = -1);
	void ClearMissileLockProgress();
	bool IsMissileGameplayActive() const;
	bool HasContinuousMissileLockTick() const;
	bool IsTargetInCameraViewport(const FVector& TargetPosCm) const;
	void UpdateMissileLockAndRack(float DeltaSeconds);
	void TryFireHomingMissile();
	void HandleMouseWheelInput(bool bScrollUp);
	int32 ResolveWireMissileTargetOwnerId(bool bCarriersLayout, bool bMissileAimLatched) const;
	void UpdateHomingMissiles(float DeltaSeconds);
	void SpawnHitSparks(const FVector& LocationCm, const FLinearColor& Color, int32 Count = 8);
	void EmitSubsystemDamagePlume(FRemoteShipState& State, const FPopgunEntity& Entity, const AActor& SubsystemActor, double NowSec);
	void SpawnExplosionVfx(const FVector& LocationCm, const FLinearColor& CoreColor, float Size = 1.0f);
	void StartCarrierDeathSequence(int32 Team, const FVector& CoreCm);
	void StepCarrierDeathSequence(float DeltaSeconds);
	void UpdateTransientVfx(float DeltaSeconds);
	void ReconcileEntities(float DeltaSeconds);
	void UpdateAssaultState(const TArray<FPopgunEntity>& Entities, float DeltaSeconds);
	void RegisterHitFeedback(SpaceArenaAssault::EHitFeedback Kind, const TCHAR* Label);
	void ShowMissileDenied(const TCHAR* Text);
	void CyclePriorityThreat();
	bool IsHostileTargetSelectable(const FRemoteShipState& State) const;
	void ApplyLaunchFacing();
	void UpdateCarrierLaserHits(
		const FLaserBoltState& Bolt,
		const FVector& PrevPos,
		FVector& InOutNextPos,
		bool& bOutHit
	);
	AActor* SpawnRemoteShipActor(
		int64 EntityId,
		bool bIsBot,
		bool bIsFriendly,
		const FVector& SpawnLocation,
		TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutPlumeMats,
		TArray<FVector>& OutExhaustBaseOffsets,
		TWeakObjectPtr<USceneComponent>& OutLandingGearRoot,
		float& OutSettleDropCm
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
	TObjectPtr<UStaticMeshComponent> CockpitMesh;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPopgunClientComponent> PopgunClient;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> HullMeshes;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> PlayerBoltMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> OverdriveBoltMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> EnemyBoltMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> PlayerBoltGlowMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> OverdriveBoltGlowMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> EnemyBoltGlowMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> MissileBodyMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> ShieldSparkMat;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> HullSparkMat;

	TArray<TWeakObjectPtr<UStaticMeshComponent>> LocalThrusterPlumes;
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> LocalThrusterMats;
	TArray<FVector> LocalThrusterBaseOffsets;

	TSharedPtr<SWidget> MenuWidget;
	TMap<int64, FRemoteShipState> RemoteShips;
	TArray<FLaserBoltState> ActiveBolts;
	TArray<FHomingMissileState> ActiveMissiles;
	TArray<FSparkParticleState> ActiveSparks;
	TArray<FShockwaveState> ActiveShockwaves;
	TOptional<FCarrierDeathSequence> CarrierDeath;

	struct FPlasmaBoltPoolSlot
	{
		TWeakObjectPtr<UStaticMeshComponent> CoreComponent;
		TWeakObjectPtr<UMaterialInstanceDynamic> CoreMaterial;
		TWeakObjectPtr<UStaticMeshComponent> HaloComponent;
		TWeakObjectPtr<UMaterialInstanceDynamic> HaloMaterial;
		int64 EntityId = -1;
		FVector SnapPosCm = FVector::ZeroVector;
		FVector VelocityCm = FVector::ZeroVector;
		FVector LastRenderPosCm = FVector::ZeroVector;
		uint32 LastSnapTick = 0;
		float TimeSinceSnap = 0.0f;
		int32 Team = 0;
		bool bSeenThisFrame = false;
	};
	struct FPlasmaImpactPoolSlot
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		int64 AttachEntityId = -1;
		FVector WorldPosCm = FVector::ZeroVector;
		FVector LocalOffsetCm = FVector::ZeroVector;
		float Age = 0.0f;
		float Lifetime = 0.0f;
		float StartScale = 1.0f;
		float EndScale = 1.0f;
		float BaseIntensity = 4.0f;
		bool bShieldShimmer = false;
		bool bAttachLocalPlayer = false;
		bool bActive = false;
	};
	TWeakObjectPtr<AActor> PlasmaBoltPoolActor;
	TArray<FPlasmaBoltPoolSlot> PlasmaBoltPool;
	TMap<int64, int32> ActivePlasmaBoltSlots;
	TArray<FPlasmaImpactPoolSlot> PlasmaImpactPool;
	bool bHasReconciledPlasmaSnapshot = false;
	bool bWasInHullContact = false;
	void UpdatePlasmaBoltVisual(
		UWorld* World,
		const FPopgunEntity& Entity,
		uint32 CurrentSnapTick,
		float SafeDt,
		float ServerTickHz,
		const FVector& CameraLocCm,
		bool& bInOutHasFlakCandidate,
		FVector& InOutBestFlakPosCm,
		double& InOutBestFlakDistSq
	);
	void FinalizePlasmaBoltPool(UWorld* World);
	void SpawnPlasmaImpactFx(UWorld* World, const FVector& HitPosCm, bool bShieldHit, int64 FollowEntityId, bool bFollowLocalPlayer, const FVector& ShipCenterCm);
	void UpdatePlasmaImpactPool(float SafeDt);

	static constexpr int32 PredictionHistoryCapacity = 64;
	static constexpr int32 MaxActiveBolts = 64;
	static constexpr int32 MaxActiveSparks = 48;
	static constexpr int32 MaxActiveShockwaves = 8;

	// Flight kinematics & RTT-aware prediction
	FQuat ShipQuat = FQuat::Identity;
	FQuat ChaseCamQuat = FQuat::Identity;
	FVector2D VirtualSteerStick = FVector2D::ZeroVector;
	mutable bool bAimMagnetLatched = false;
	mutable int64 AimMagnetTargetId = 0;
	FVector2D CockpitSwayPx = FVector2D::ZeroVector;
	FVector SimPositionCm = FVector::ZeroVector;
	FVector VisualCorrectionOffsetCm = FVector::ZeroVector;
	FVector LocalVelocityCm = FVector::ZeroVector;
	FPredictionSample PredictionHistory[PredictionHistoryCapacity];
	int32 PredictionHistoryHead = 0;
	int32 PredictionHistoryCount = 0;
	uint32 LastLocalReconciledSnapTick = 0;
	float SmoothedPitchRateDeg = 0.0f;
	float SmoothedYawRateDeg = 0.0f;
	float SmoothedRollRateDeg = 0.0f;
	float CruiseThrottle = 0.0f;
	float EffectiveThrottle = 0.0f;
	float VisualBankDeg = 0.0f;
	float PlayerVisualRollDeg = 0.0f;
	float CameraShake = 0.0f;
	float MenuOrbitAngleDeg = 0.0f;
	bool bBoosting = false;
	bool bMatchTargetSpeed = false;
	bool bAutoMatchSpeed = false;
	int64 AutoMatchTargetId = -1;
	bool bOutOfBounds = false;

	// Weapons & combat
	float LaserFireCooldown = 0.0f;
	float WeaponFlashAlpha = 0.0f;
	float HitmarkerAlpha = 0.0f;
	float DamageFlashAlpha = 0.0f;
	float ShieldFlashAlpha = 0.0f;
	float BeaconHealFlashAlpha = 0.0f;
	float OverdriveTimer = 0.0f;
	float RespawnTimer = 0.0f;
	float LastLocalHp = -1.0f;
	float LastLocalShield = -1.0f;
	float ClientPlayerShield = 100.0f;
	float ClientPlayerHp = 100.0f;
	float PlayerShieldRegenTimer = 0.0f;
	float PlayerHitIframeTimer = 0.0f;
	float PlayerSpawnInvulnTimer = 1.8f;
	float PendingLocalDamage = 0.0f;
	int32 BotDifficultyCached = 1;
	int64 LocalEntityId = 0;
	int32 LocalTeam = 0;
	FCarrierAssaultHud Assault;
	uint8 OwnDockPhase = SpaceArenaDock::DockPhaseNone;
	bool bOwnExteriorDockApproach = false;
	bool bHasServerDockPose = false;
	FVector ServerDockPosCm = FVector::ZeroVector;
	FQuat ServerDockQuat = FQuat::Identity;
	FVector LastOwnServerPosCm = FVector::ZeroVector;
	bool bHasLastOwnServerPos = false;
	double LastOwnServerSnapTimeSec = 0.0;
	FVector EstimatedOwnServerVelCm = FVector::ZeroVector;
	float OwnGearAlpha = 0.0f;
	float OwnGearSettleMaxCm = 0.0f;
	float OwnGearSettleCm = 0.0f;
	TWeakObjectPtr<USceneComponent> OwnLandingGearRoot;
	// Orbiting autoland camera: seconds since approach start, -1 when inactive.
	float LandingCinematicSec = -1.0f;
	float LandingCinematicLandedSec = 0.0f;
	void StepLandingCinematic(float DeltaSeconds);
	void ApplyLandingCinematicCamera(float SafeDt);
	bool bPendingLaunchFacing = false;
	FVector LatchedTorpedoAimWorld = FVector::ZeroVector;
	float LatchedTorpedoAimTimerSec = 0.0f;
	int32 LatchedMissileTargetOwnerId = 0;
	float ShieldsDownBannerTimer = 0.0f;
	FString ShieldsDownBannerText;
	float ResupplyFlashAlpha = 0.0f;
	float DeflectSoundCooldown = 0.0f;
	SpaceArenaAssault::EHitFeedback HitFeedbackKind = SpaceArenaAssault::EHitFeedback::None;
	FString HitFeedbackLabel;
	float HitFeedbackAlpha = 0.0f;
	int64 LastDamageSourceEntityId = -1;
	FVector LastDamageSourcePosCm = FVector::ZeroVector;
	float DamageIndicatorAlpha = 0.0f;
	float FlakWarningAlpha = 0.0f;
	int32 Kills = 0;
	int32 Deaths = 0;
	bool bLocalDead = false;
	bool bMissileQueuedThisTick = false;

	// Server-authoritative missile/torpedo ammo & local aspect lock
	ESecondary SelectedSecondary = ESecondary::Missile;
	int32 MissileAmmo = 0;
	float MissileCooldown = 0.0f;
	int32 TorpedoAmmo = 0;
	float TorpedoCooldown = 0.0f;
	bool bHasReceivedServerAmmo = false;
	int64 LockedTargetId = -1;
	bool bManualTargetPinned = false;
	double LastPlayerLaserFireWorldTimeSec = -10.0;
	double LastPlayerOrdnanceFireWorldTimeSec = -10.0;
	int64 LastPlayerOrdnanceTargetId = -1;
	int64 LastPlayerBoltHitTargetId = -1;
	double LastPlayerBoltHitWorldTimeSec = -10.0;
	float MissileLockProgress = 0.0f;
	float MissileLockRemainingSec = 0.0f;
	uint64 LastMissileLockUpdateFrame = MAX_uint64;
	double LastMissileLockWorldTimeSec = -1.0;
	float LockBeepTimer = 0.0f;
	float MissileWarningTimer = 0.0f;
	FString MissileWarningText;

#if WITH_DEV_AUTOMATION_TESTS
	int8 TestCarriersAssaultOverride = -1;
	friend struct FSpaceArenaMissileLockTestAccess;
#endif

	// Preferences & UI state
	FString ConfiguredServerAddress = TEXT("127.0.0.1:7777");
	FString PilotName;
	FString PendingScreenshotPath;
	float PendingScreenshotTimer = -1.0f;
	float PendingScreenshotExitTimer = -1.0f;
	float MouseSensitivity = 1.0f;
	int32 ShipClassIndex = 0;
	int32 DesiredBotCount = 4;
	int32 BotDifficultyIndex = 1;
	int32 MouseCaptureWarmupTicks = 0;
	bool bInvertMouseY = false;
	bool bInvertMouseX = false;
	bool bBotsEnabled = true;
	bool bMouseCaptured = false;
	bool bWasAppForeground = true;
	bool bCockpitView = false;
	bool bShowTelemetry = false;
	bool bShowControlsOverlay = false;
	bool bMenuVisible = true;
	bool bHasLocalPosition = false;
	bool bWasConnected = false;
	int64 LastWelcomedPlayerId = 0;
	float MapWaitElapsedSec = 0.0f;

	FVector2D LastConsumedMouseDelta = FVector2D::ZeroVector;
#if PLATFORM_MAC
	TUniquePtr<FSpaceArenaMacMouse> MacMouse;
#endif
};
