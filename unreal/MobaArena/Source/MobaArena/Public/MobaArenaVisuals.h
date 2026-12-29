#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "PopgunTypes.h"
#include "MobaArenaVisuals.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class USceneComponent;
class UStaticMesh;
class UStaticMeshComponent;

UCLASS()
class MOBAARENA_API AMobaUnitActor : public AActor
{
	GENERATED_BODY()

public:
	AMobaUnitActor();

	virtual void Tick(float DeltaSeconds) override;

	void Configure(int32 InUnitKind, int32 InTeam, bool bInIsLocal);
	void ApplySnapshot(const FPopgunEntity& Entity, const FVector& TargetLocationCm, bool bSnapImmediate);
	void TriggerActionPulse(const FLinearColor& PulseColor);
	void SetFogDimmed(bool bInDimmed);

	int32 GetUnitKind() const { return UnitKind; }
	int32 GetTeam() const { return Team; }
	bool IsLocalHero() const { return bIsLocal; }
	uint32 GetLastShotSeq() const { return LastShotSeq; }
	int32 GetStatusFlags() const { return StatusFlags; }
	int32 GetCurrentHp() const { return CurrentHp; }
	int32 GetCurrentMana() const { return CurrentMana; }
	int32 GetUnitLevel() const { return UnitLevel; }
	FVector GetCrystalWorldLocation() const;

private:
	struct FColoredPart
	{
		TWeakObjectPtr<UMaterialInstanceDynamic> Mid;
		FLinearColor BaseColor = FLinearColor::White;
	};

	UStaticMeshComponent* AddPart(
		USceneComponent* Parent,
		UStaticMesh* Mesh,
		const FLinearColor& Color,
		const FVector& RelLoc,
		const FRotator& RelRot,
		const FVector& RelScale
	);

	void BuildHeroVisuals();
	void BuildMinionVisuals();
	void BuildTowerVisuals();
	void BuildCoreVisuals();
	void RefreshMaterialTint();

	UPROPERTY()
	TObjectPtr<USceneComponent> Root;

	UPROPERTY()
	TObjectPtr<USceneComponent> VisualRoot;

	UPROPERTY()
	TObjectPtr<USceneComponent> FloatingOrb;

	UPROPERTY()
	TObjectPtr<USceneComponent> OrbitRingA;

	UPROPERTY()
	TObjectPtr<USceneComponent> OrbitRingB;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CubeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CylinderMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> SphereMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> ConeMesh;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> BasicMaterial;

	TArray<FColoredPart> ColoredParts;
	TWeakObjectPtr<UMaterialInstanceDynamic> AccentMid;
	FLinearColor AccentBaseColor = FLinearColor::White;

	int32 UnitKind = 0;
	int32 Team = 1;
	int32 UnitLevel = 1;
	int32 CurrentHp = 0;
	int32 CurrentMana = 0;
	int32 StatusFlags = 0;
	uint32 LastShotSeq = 0;
	bool bIsLocal = false;
	bool bConfigured = false;
	bool bFogDimmed = false;

	FVector TargetLocation = FVector::ZeroVector;
	FRotator TargetRotation = FRotator::ZeroRotator;
	float PulseTimeRemaining = 0.0f;
	FLinearColor ActivePulseColor = FLinearColor::White;
	float AnimTime = 0.0f;
};

UCLASS()
class MOBAARENA_API AMobaVfxActor : public AActor
{
	GENERATED_BODY()

public:
	AMobaVfxActor();

	virtual void Tick(float DeltaSeconds) override;

	void InitClickRing(const FVector& WorldPosCm, const FLinearColor& Color);
	void InitSpellBurst(const FVector& WorldPosCm, float RadiusCm, const FLinearColor& Color, float DurationSec);
	void InitBeam(const FVector& StartCm, const FVector& EndCm, const FLinearColor& Color, float ThicknessCm, float DurationSec);

private:
	enum class EVfxMode : uint8
	{
		ClickRing,
		SpellBurst,
		Beam,
	};

	UPROPERTY()
	TObjectPtr<USceneComponent> Root;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> PrimaryMesh;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> SecondaryMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CylinderMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> SphereMesh;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> BasicMaterial;

	EVfxMode Mode = EVfxMode::ClickRing;
	float Elapsed = 0.0f;
	float Lifetime = 0.45f;
	float BaseRadiusCm = 120.0f;
};

UCLASS()
class MOBAARENA_API AMobaTargetingActor : public AActor
{
	GENERATED_BODY()

public:
	AMobaTargetingActor();

	static FVector ClampTargetToRange(const FVector& CasterPosCm, const FVector& CursorPosCm, float RangeCm);

	void UpdateReticle(
		bool bVisible,
		const FVector& CasterPosCm,
		const FVector& CursorPosCm,
		float RangeCm,
		float AoeRadiusCm,
		const FLinearColor& AccentColor
	);

private:
	UPROPERTY()
	TObjectPtr<USceneComponent> Root;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> RangeRingMesh;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> AoeRingMesh;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> AoeCenterDot;

	UPROPERTY()
	TObjectPtr<UMaterialInstanceDynamic> RangeMid;

	UPROPERTY()
	TObjectPtr<UMaterialInstanceDynamic> AoeMid;
};
