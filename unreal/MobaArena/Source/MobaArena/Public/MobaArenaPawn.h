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

	int32 GetArmedAbilitySlot() const;
	bool IsShopOpen() const { return bShopOpen; }
	void ToggleShop();
	void CloseShop() { bShopOpen = false; }
	bool IsCameraLocked() const { return bCameraLocked; }
	void SetCameraLocked(bool bLocked) { bCameraLocked = bLocked; }
	void ToggleCameraLocked();
	bool IsSpaceCentering() const { return bSpaceHeld; }
	bool IsAttackMoveArmed() const { return bAttackMoveArmed; }
	FVector GetFocusPointCm() const { return FocusPointCm; }
	float GetArmLengthCm() const { return ArmLengthCm; }
	FRotator GetCameraRot() const { return CurrentCameraRot; }
	void SetFocusPointCm(const FVector& NewFocusCm);
	void RecenterOnLocalHero();
	bool GetMoveOrderGoalCm(FVector& OutGoalCm, bool& bOutAttackMove) const;

private:
	void UpdateCursorLockState(bool bAppFocused, const class AMobaArenaGameMode* GM);
	void CancelTransientInputState();
	void UpdateCameraTransform();
	bool TryGetCursorGroundCm(FVector& OutWorldCm) const;
	void HandleKeyboardAndMouseInput(float DeltaSeconds, bool bAppFocused);
	void UpdateCameraZoomAndFollow(float DeltaSeconds, const class AMobaArenaGameMode* GM);
	void HandleCameraPan(float DeltaSeconds, const class AMobaArenaGameMode* GM);
	bool CanUseAbility(const class AMobaArenaGameMode* GM, int32 SlotIndex) const;
	void CastAbilityAtCursor(int32 SlotIndex);
	void IssueMoveOrder(const FVector& TargetWorldCm);
	void ExecuteAttackMoveAtCursor(const FVector& CursorWorldCm);
	void UpdateTargetingReticle();

	UPROPERTY()
	TObjectPtr<USceneComponent> Root;

	UPROPERTY()
	TObjectPtr<UCameraComponent> IsoCamera;

	UPROPERTY()
	TObjectPtr<AMobaTargetingActor> TargetingReticle;

	// Camera Yaw = +90 deg, dynamic Pitch = -47..-60 deg -> +UE.Y (+SimX) is UP, -UE.X (+SimZ) is RIGHT (matches minimap)
	FRotator CurrentCameraRot = FRotator(-50.0f, 90.0f, 0.0f);
	FVector FocusPointCm = FVector::ZeroVector;
	float ArmLengthCm = 3000.0f;
	float TargetArmLengthCm = 3000.0f;

	int32 ArmedAbilitySlot = INDEX_NONE;
	int32 HeldCastSlot = INDEX_NONE;
	bool bHeldCastCancelled = false;
	bool bAttackMoveArmed = false;
	bool bShopOpen = false;
	bool bCameraLocked = false;
	bool bSpaceHeld = false;
	bool bDraggingMiddleMouse = false;
	bool bDraggingMinimapLmb = false;
	FVector DragAnchorWorldCm = FVector::ZeroVector;

	bool bHasActiveMoveGoal = false;
	bool bActiveMoveIsAttack = false;
	FVector ActiveMoveGoalCm = FVector::ZeroVector;

	bool bInitialHeroCenterDone = false;
	int32 LastMatchEpoch = -1;

	bool bHasInitializedCursorLock = false;
	bool bLastCursorLocked = false;
	bool bLastMenuOpen = false;
	bool bLastShopOpen = false;
	int32 LastViewportW = 0;
	int32 LastViewportH = 0;

	bool bWasEscapeDown = false;
	bool bWasBDown = false;
	bool bWasYDown = false;
	bool bWasSDown = false;
	bool bWasADown = false;
	bool bWasLmbDown = false;
	bool bWasRmbDown = false;
	bool bWasScrollUpDown = false;
	bool bWasScrollDownDown = false;
	bool bWasAbilityDown[4] = { false, false, false, false };
	bool bWasShopKeyDown[4] = { false, false, false, false };
};
