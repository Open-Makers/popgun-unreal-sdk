#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "SpaceArenaVisuals.generated.h"

class AActor;
class UMaterialInterface;
class USceneComponent;
class UStaticMesh;
class UStaticMeshComponent;

UCLASS()
class SPACEARENA_API USpaceArenaVisualAssets : public UObject
{
	GENERATED_BODY()

public:
	USpaceArenaVisualAssets();

	UPROPERTY()
	TObjectPtr<UStaticMesh> ConeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> SphereMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CubeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CylinderMesh;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> BasicMaterial;

	static void ApplyColorMaterial(UStaticMeshComponent* MeshComponent, const FLinearColor& Color);

	static UStaticMeshComponent* CreateColoredMeshComponent(
		AActor* Owner,
		USceneComponent* Parent,
		UStaticMesh* Mesh,
		const FLinearColor& Color,
		const FVector& RelativeScale,
		const FRotator& RelativeRotation = FRotator::ZeroRotator,
		const FVector& RelativeLocation = FVector::ZeroVector
	);
};
