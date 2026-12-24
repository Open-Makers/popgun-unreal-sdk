#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "SpaceArenaPawn.generated.h"

class AActor;
class UCameraComponent;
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
	bool IsTelemetryVisible() const { return bShowTelemetry; }
	bool IsMouseCaptured() const { return bMouseCaptured; }
	bool IsCockpitCamera() const { return bCockpitCamera; }

protected:
	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	struct FRemoteShipState
	{
		TWeakObjectPtr<AActor> Actor;
		FVector LastTargetPos = FVector::ZeroVector;
		FVector SmoothedVelocity = FVector::ZeroVector;
	};

	struct FLaserBeamState
	{
		TWeakObjectPtr<AActor> Actor;
		float RemainingTime = 0.0f;
	};

	void ApplyMouseCapture(bool bCapture);
	void ApplyCameraMode();
	void CycleBotCount();
	void SpawnLaserVolley();
	void UpdateLaserBeams(float DeltaSeconds);
	void ReconcileEntities(float DeltaSeconds);
	AActor* SpawnRemoteShipActor(bool bIsBot, const FVector& SpawnLocation);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USceneComponent> Root;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UStaticMeshComponent> ShipHull;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USpringArmComponent> CameraBoom;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UCameraComponent> Camera;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPopgunClientComponent> PopgunClient;

	TMap<int64, FRemoteShipState> RemoteShips;
	TArray<FLaserBeamState> ActiveBeams;
	FQuat ShipQuat = FQuat::Identity;
	FString ConfiguredServerAddress = TEXT("127.0.0.1:7777");
	float LaserVisualCooldown = 0.0f;
	bool bMouseCaptured = true;
	bool bCockpitCamera = false;
	bool bShowTelemetry = false;
	bool bHasLocalPosition = false;
};
