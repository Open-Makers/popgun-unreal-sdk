#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "MobaArenaPawn.generated.h"

class AMobaTargetingActor;
class UCameraComponent;
class USceneComponent;

UCLASS()
class MOBAARENA_API AMobaArenaPawn : public APawn
{
	GENERATED_BODY()

public:
	AMobaArenaPawn();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	int32 GetArmedAbilitySlot() const { return ArmedAbilitySlot; }
	bool IsShopOpen() const { return bShopOpen; }
	FVector GetFocusPointCm() const { return FocusPointCm; }
	float GetArmLengthCm() const { return ArmLengthCm; }
	void SetFocusPointCm(const FVector& NewFocusCm);
	void RecenterOnLocalHero();

private:
	void EnsureCursorVisible();
	void UpdateCameraTransform();
	bool TryGetCursorGroundCm(FVector& OutWorldCm) const;
	void HandleKeyboardAndMouseInput(float DeltaSeconds);
	void HandleCameraPan(float DeltaSeconds);
	void ArmOrCastAbility(int32 SlotIndex);
	void CastAbilityAtCursor(int32 SlotIndex);
	void IssueMoveOrder(const FVector& TargetWorldCm);
	void UpdateTargetingReticle();

	UPROPERTY()
	TObjectPtr<USceneComponent> Root;

	UPROPERTY()
	TObjectPtr<UCameraComponent> IsoCamera;

	UPROPERTY()
	TObjectPtr<AMobaTargetingActor> TargetingReticle;

	// Camera Yaw = +90 deg, Pitch = -55 deg -> +UE.Y (+SimX) is UP, -UE.X (+SimZ) is RIGHT
	const FRotator CameraRot = FRotator(-55.0f, 90.0f, 0.0f);
	FVector FocusPointCm = FVector::ZeroVector;
	float ArmLengthCm = 2600.0f;

	int32 ArmedAbilitySlot = INDEX_NONE;
	bool bShopOpen = false;
	bool bInitialHeroCenterDone = false;
	bool bWasEscapeDown = false;
	bool bWasBDown = false;
	bool bWasSpaceDown = false;
	bool bWasLmbDown = false;
	bool bWasRmbDown = false;
	bool bWasAbilityDown[4] = { false, false, false, false };
	bool bWasShopKeyDown[4] = { false, false, false, false };
};
