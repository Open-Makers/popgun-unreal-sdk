#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "MobaArenaMapActor.generated.h"

class UDirectionalLightComponent;
class UExponentialHeightFogComponent;
class UMaterialInterface;
class USceneComponent;
class USkyLightComponent;
class UStaticMesh;
class UStaticMeshComponent;

UCLASS()
class MOBAARENA_API AMobaArenaMapActor : public AActor
{
	GENERATED_BODY()

public:
	AMobaArenaMapActor();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	static FVector SimToUeCm(float SimX, float SimY, float SimZ);

private:
	UStaticMeshComponent* AddProp(
		UStaticMesh* Mesh,
		const FLinearColor& Color,
		const FVector& PosCm,
		const FRotator& Rot,
		const FVector& Scale
	);

	void BuildLighting();
	void BuildTerrainAndCliffs();
	void BuildRiverAndBridge();
	void BuildLanes();
	void BuildBases();
	void BuildJungleAndObelisks();

	UPROPERTY()
	TObjectPtr<USceneComponent> MapRoot;

	UPROPERTY()
	TObjectPtr<UDirectionalLightComponent> SunLight;

	UPROPERTY()
	TObjectPtr<USkyLightComponent> SkyLight;

	UPROPERTY()
	TObjectPtr<UExponentialHeightFogComponent> HeightFog;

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

	TArray<TWeakObjectPtr<USceneComponent>> FloatingCrystals;
	float ElapsedTime = 0.0f;
};
