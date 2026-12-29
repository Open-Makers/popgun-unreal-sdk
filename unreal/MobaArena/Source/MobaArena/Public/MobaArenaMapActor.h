#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "MobaArenaMapActor.generated.h"

class UDirectionalLightComponent;
class UExponentialHeightFogComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UPointLightComponent;
class UPostProcessComponent;
class USceneComponent;
class USkyLightComponent;
class UStaticMesh;
class UStaticMeshComponent;
class UTexture2D;

struct FMobaVisionCircle
{
	float SimX = 0.0f;
	float SimZ = 0.0f;
	float RadiusM = 18.0f;
};

UCLASS()
class MOBAARENA_API AMobaArenaMapActor : public AActor
{
	GENERATED_BODY()

public:
	AMobaArenaMapActor();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	static FVector SimToUeCm(float SimX, float SimY, float SimZ);
	void UpdateGroundFogOfWar(const TArray<FMobaVisionCircle>& VisionCircles, bool bMatchActive);

private:
	struct FFloatingCrystal
	{
		TWeakObjectPtr<USceneComponent> Comp;
		float BaseZ = 340.0f;
		float Amplitude = 22.0f;
	};

	UMaterialInstanceDynamic* GetOrCreateOpaqueMid(const FLinearColor& Color);
	UStaticMeshComponent* AddProp(
		UStaticMesh* Mesh,
		const FLinearColor& Color,
		const FVector& PosCm,
		const FRotator& Rot,
		const FVector& Scale,
		bool bCastShadow = false
	);
	UStaticMeshComponent* AddDecalPlane(
		UMaterialInstanceDynamic* Mid,
		const FVector& PosCm,
		const FRotator& Rot,
		const FVector& Scale,
		int32 SortPriority
	);
	void AddAccentLight(const FVector& PosCm, const FLinearColor& Color, float Intensity, float RadiusCm);
	void SpawnFloatingCrystal(const FVector& PosCm, const FLinearColor& CrystalColor, const FLinearColor& HaloTint, float Scale);

	void BuildLighting();
	void BuildTerrainAndCliffs();
	void BuildRiverAndBridge();
	void BuildLanes();
	void BuildBases();
	void BuildJungleAndObelisks();
	void BuildFogOfWarPlane();

	UPROPERTY()
	TObjectPtr<USceneComponent> MapRoot;

	UPROPERTY()
	TObjectPtr<UDirectionalLightComponent> SunLight;

	UPROPERTY()
	TObjectPtr<USkyLightComponent> SkyLight;

	UPROPERTY()
	TObjectPtr<UExponentialHeightFogComponent> HeightFog;

	UPROPERTY()
	TObjectPtr<UPostProcessComponent> PostProcess;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CubeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CylinderMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> SphereMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> ConeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> PlaneMesh;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> BasicMaterial;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> TranslucentMaterial;

	UPROPERTY()
	TArray<TObjectPtr<UMaterialInstanceDynamic>> CachedOpaqueMids;

	UPROPERTY()
	TArray<TObjectPtr<UMaterialInstanceDynamic>> TranslucentMids;

	UPROPERTY()
	TArray<TObjectPtr<UTexture2D>> ProceduralTextures;

	UPROPERTY()
	TArray<TObjectPtr<UPointLightComponent>> AccentLights;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> FogPlaneComp;

	UPROPERTY()
	TObjectPtr<UTexture2D> FogTexture;

	UPROPERTY()
	TObjectPtr<UMaterialInstanceDynamic> FogMid;

	TMap<uint32, int32> OpaqueMidCacheIndex;
	TArray<FFloatingCrystal> FloatingCrystals;
	float ElapsedTime = 0.0f;
	float LastFogUploadTime = -10.0f;
	bool bHasUploadedFog = false;
	bool bLastFogMatchActive = false;
};
