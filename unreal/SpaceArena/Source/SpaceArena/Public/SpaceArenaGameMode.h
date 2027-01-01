#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "PopgunTypes.h"
#include "SpaceArenaGameMode.generated.h"

class AActor;
class UMaterialInstanceDynamic;
class UPointLightComponent;
class UPopgunClientComponent;
class USceneComponent;
class UStaticMeshComponent;
struct FCarrierBattleState;

UCLASS()
class SPACEARENA_API ASpaceArenaGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ASpaceArenaGameMode();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	// Syncs the camera-anchored celestial backdrop (sky dome, stars, Milky Way, sun, gas giant, moon)
	void SyncBackdropToCamera(const FVector& CameraWorldLoc);

	// Authoritative server obstacles kept in memory (never rendered as debug spheres)
	const TArray<FPopgunObstacle>& GetServerObstacles() const { return ServerObstacles; }

	// Pooled, deterministic carrier hull/shield impact effect (no-op outside the carriers layout)
	void SpawnCarrierSurfaceImpact(const FVector& PosCm, const FVector& NormalUe, bool bShieldHit, float Scale = 1.0f, uint32 Seed = 0);
	// Pooled subsystem damage plume: one fire-jet puff when bFire, else one smoke-column puff
	void SpawnCarrierDamagePlume(const FVector& PosCm, const FVector& NormalUe, bool bFire, uint32 Seed);
	bool RaycastObstacle(const FVector& StartCm, const FVector& EndCm, FVector& OutHitCm) const;
	// Exact carrier hull ray (carriers layout + FFI export only); OutHullTeam is 1 Aurora / 2 Bastion
	bool RaycastCarrierHull(const FVector& StartCm, const FVector& EndCm, FVector& OutHitCm, FVector& OutNormalUe, int32& OutHullTeam) const;

	// Interactive arena triggers matching godot/addons/popgun/demo/space_arena.gd
	bool CheckGateBoost(const FVector& ShipUePos, FVector& OutImpulseUe);
	bool CheckBeaconHeal(const FVector& ShipUePos);

	TArray<FVector> GetGateLocationsCm() const;
	TArray<FVector> GetBeaconLocationsCm() const;

	// Stationary-carriers map ("carriers" Welcome map name): Aurora (friendly) then Bastion (enemy) radar blips
	bool IsCarriersLayout() const { return bCarriersLayout; }
	// True while showing the purely visual offline menu backdrop loaded from maps/carriers.toml
	bool IsMenuBackdropLayout() const { return bMenuBackdropLayout; }
	TArray<FVector> GetCarrierBlipLocationsCm() const;

	// Builds the carriers arena layout once the client map is ready, or restores the menu backdrop when not ready
	void SyncMapReady(const UPopgunClientComponent* Client);
	// Loads maps/carriers.toml via the SDK into a temporary client to spawn the offline menu backdrop
	void BuildMenuBackdropLayout();
	void ClearCarriersLayout();
	// Marks a fresh connection so the next carriers spawn faces world +X again
	void NotifyServerSessionStarted();
	// True once per spawn/session on the carriers layout: the pawn must face world +X
	bool ConsumeCarrierSpawnFacingReset();

private:
	struct FRotatingProp
	{
		TWeakObjectPtr<USceneComponent> Component;
		FVector Axis = FVector::UpVector;
		float DegreesPerSecond = 10.0f;
	};

	struct FGateState
	{
		FVector CenterUeCm = FVector::ZeroVector;
		FVector ForwardUe = FVector::ForwardVector;
		float CooldownRemaining = 0.0f;
		TWeakObjectPtr<UMaterialInstanceDynamic> PortalMaterial;
		TWeakObjectPtr<UPointLightComponent> PointLight;
	};

	struct FBeaconState
	{
		FVector CenterUeCm = FVector::ZeroVector;
		float CooldownRemaining = 0.0f;
		TWeakObjectPtr<UMaterialInstanceDynamic> CoreMaterial;
		TWeakObjectPtr<UMaterialInstanceDynamic> RingMaterial;
		TWeakObjectPtr<UPointLightComponent> PointLight;
	};

	void SpawnLightingAndPostProcess();
	void SpawnCelestialBackdrop();
	void SpawnAsteroidsFromObstacles();
	void UpdateArenaAnimations(float DeltaSeconds);

	void BuildCarriersLayout(const UPopgunClientComponent* Client);
	void RebuildServerObstacles(const UPopgunClientComponent* Client);
	void SpawnCarrierShips();
	void CreateCarrierEffectPools();
	void UpdateCarrierSalvos(float DeltaSeconds);

	UPROPERTY()
	TArray<FPopgunObstacle> ServerObstacles;

	TWeakObjectPtr<AActor> BackdropActor;
	TArray<FRotatingProp> RotatingProps;
	TArray<FGateState> Gates;
	TArray<FBeaconState> Beacons;
	TArray<TWeakObjectPtr<AActor>> AsteroidActors;
	TSharedPtr<FCarrierBattleState> CarrierBattle;
	bool bCarriersLayout = false;
	bool bMenuBackdropLayout = false;
	bool bCarrierFacingPending = false;
	float ElapsedTime = 0.0f;
};
