#include "SpaceArenaGameMode.h"
#include "Components/LightComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/World.h"
#include "PopgunBlueprintLibrary.h"
#include "PopgunTypes.h"
#include "SpaceArenaHud.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

ASpaceArenaGameMode::ASpaceArenaGameMode()
{
	DefaultPawnClass = ASpaceArenaPawn::StaticClass();
	HUDClass = ASpaceArenaHud::StaticClass();
}

void ASpaceArenaGameMode::BeginPlay()
{
	Super::BeginPlay();
	SpawnArenaLights();
	SpawnSpaceObstacles();
}

void ASpaceArenaGameMode::SpawnArenaLights()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	ADirectionalLight* KeyLight = World->SpawnActor<ADirectionalLight>(
		ADirectionalLight::StaticClass(),
		FVector::ZeroVector,
		FRotator(-40.0f, 35.0f, 0.0f),
		Params
	);
	if (KeyLight && KeyLight->GetLightComponent())
	{
		KeyLight->GetLightComponent()->SetMobility(EComponentMobility::Movable);
		KeyLight->GetLightComponent()->SetIntensity(4.0f);
		KeyLight->GetLightComponent()->SetLightColor(FLinearColor(1.0f, 0.96f, 0.90f));
	}

	ADirectionalLight* FillLight = World->SpawnActor<ADirectionalLight>(
		ADirectionalLight::StaticClass(),
		FVector::ZeroVector,
		FRotator(35.0f, -145.0f, 0.0f),
		Params
	);
	if (FillLight && FillLight->GetLightComponent())
	{
		FillLight->GetLightComponent()->SetMobility(EComponentMobility::Movable);
		FillLight->GetLightComponent()->SetIntensity(1.8f);
		FillLight->GetLightComponent()->SetLightColor(FLinearColor(0.68f, 0.80f, 1.0f));
	}
}

void ASpaceArenaGameMode::SpawnSpaceObstacles()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets)
	{
		return;
	}

	const TArray<FPopgunObstacle> Obstacles = UPopgunBlueprintLibrary::GetSpaceObstacles();
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	for (const FPopgunObstacle& Obstacle : Obstacles)
	{
		AActor* ObstacleActor = World->SpawnActor<AActor>(
			AActor::StaticClass(),
			Obstacle.PositionCm,
			FRotator::ZeroRotator,
			Params
		);
		if (!ObstacleActor)
		{
			continue;
		}

		USceneComponent* RootComp = NewObject<USceneComponent>(ObstacleActor);
		RootComp->SetMobility(EComponentMobility::Movable);
		ObstacleActor->SetRootComponent(RootComp);
		RootComp->RegisterComponent();
		ObstacleActor->SetActorLocation(Obstacle.PositionCm);

		const float UniformScale = FMath::Max(Obstacle.RadiusCm / 50.0f, 0.25f);
		if (Obstacle.Kind == 0)
		{
			USpaceArenaVisualAssets::CreateColoredMeshComponent(
				ObstacleActor,
				RootComp,
				Assets->CubeMesh,
				FLinearColor(0.24f, 0.38f, 0.56f),
				FVector(UniformScale * 0.85f)
			);
			USpaceArenaVisualAssets::CreateColoredMeshComponent(
				ObstacleActor,
				RootComp,
				Assets->CylinderMesh,
				FLinearColor(0.88f, 0.62f, 0.18f),
				FVector(UniformScale * 1.15f, UniformScale * 1.15f, UniformScale * 0.28f)
			);
		}
		else
		{
			USpaceArenaVisualAssets::CreateColoredMeshComponent(
				ObstacleActor,
				RootComp,
				Assets->SphereMesh,
				FLinearColor(0.45f, 0.44f, 0.42f),
				FVector(UniformScale)
			);
		}
	}
}
