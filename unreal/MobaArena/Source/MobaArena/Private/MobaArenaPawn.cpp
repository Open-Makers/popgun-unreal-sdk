#include "MobaArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformApplicationMisc.h"
#include "InputCoreTypes.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "MobaArenaGameMode.h"
#include "MobaArenaHud.h"
#include "MobaArenaMapActor.h"
#include "MobaArenaVisuals.h"
#include "PopgunClientComponent.h"

namespace
{
	struct FAbilityClientSpec
	{
		float RangeCm;
		float AoeRadiusCm;
		float ManaCost;
		FLinearColor Color;
	};

	const FAbilityClientSpec AbilitySpecs[4] = {
		{ 1400.f, 350.f, 45.f,  FLinearColor(0.24f, 0.85f, 1.f) },
		{ 1000.f, 500.f, 80.f,  FLinearColor(0.95f, 0.78f, 0.22f) },
		{ 900.f,  150.f, 60.f,  FLinearColor(0.68f, 0.36f, 1.f) },
		{ 1600.f, 650.f, 120.f, FLinearColor(1.f,   0.34f, 0.18f) },
	};

	constexpr float MinArmLengthCm = 1300.0f;
	constexpr float MaxArmLengthCm = 19500.0f;
	constexpr float MapClampCm = 5400.0f;
	constexpr float AttackMoveRangeCm = 750.0f;
	constexpr float AttackMoveSnapRadiusCm = 280.0f;
	constexpr float AutoAttackStandRangeCm = 580.0f;
	constexpr float AutoAttackStopDistCm = 560.0f;
	constexpr int32 MobaStatusStunned = 1 << 0;
	constexpr int32 MobaStatusCasting = 1 << 2;
	constexpr int32 MobaStatusDead = 1 << 4;

	AMobaArenaGameMode* GetMobaGameMode(const AActor* Actor)
	{
		return (Actor && Actor->GetWorld()) ? Cast<AMobaArenaGameMode>(Actor->GetWorld()->GetAuthGameMode()) : nullptr;
	}

	bool WasJustPressed(const APlayerController* PC, const FKey& Key, bool& bWasDown)
	{
		const bool bDown = PC->IsInputKeyDown(Key);
		const bool bEdge = bDown && !bWasDown;
		bWasDown = bDown;
		return bEdge;
	}
}

AMobaArenaPawn::AMobaArenaPawn()
{
	PrimaryActorTick.bCanEverTick = true;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	IsoCamera = CreateDefaultSubobject<UCameraComponent>(TEXT("IsoCamera"));
	IsoCamera->SetupAttachment(Root);
	IsoCamera->FieldOfView = 50.0f;
	IsoCamera->bUsePawnControlRotation = false;

	FocusPointCm = AMobaArenaMapActor::SimToUeCm(-4.0f, 0.0f, -4.0f);
}

void AMobaArenaPawn::BeginPlay()
{
	Super::BeginPlay();

	float CliZoomCm = 0.0f;
	if (FParse::Value(FCommandLine::Get(), TEXT("popgun-zoom="), CliZoomCm) && CliZoomCm > 100.0f)
	{
		ArmLengthCm = TargetArmLengthCm = FMath::Clamp(CliZoomCm, MinArmLengthCm, MaxArmLengthCm);
	}

	UpdateCursorLockState(FPlatformApplicationMisc::IsThisApplicationForeground(), GetMobaGameMode(this));
	UpdateCameraZoomAndFollow(0.0f, GetMobaGameMode(this));
	UpdateCameraTransform();

	if (UWorld* World = GetWorld())
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		TargetingReticle = World->SpawnActor<AMobaTargetingActor>(
			AMobaTargetingActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	}
}

int32 AMobaArenaPawn::GetArmedAbilitySlot() const { return (HeldCastSlot != INDEX_NONE) ? HeldCastSlot : ArmedAbilitySlot; }
void AMobaArenaPawn::ToggleShop() { bShopOpen = !bShopOpen; }
void AMobaArenaPawn::ToggleCameraLocked() { bCameraLocked = !bCameraLocked; }

bool AMobaArenaPawn::GetMoveOrderGoalCm(FVector& OutGoalCm, bool& bOutAttackMove) const
{
	if (!bHasActiveMoveGoal) { return false; }
	OutGoalCm = ActiveMoveGoalCm;
	bOutAttackMove = bActiveMoveIsAttack;
	return true;
}

void AMobaArenaPawn::UpdateCursorLockState(bool bAppFocused, const AMobaArenaGameMode* GM)
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC) { return; }

	const bool bMenuOpen = GM && GM->IsMenuOpen();
	const bool bConnected = GM && GM->IsConnectedToMatch();
	const bool bShouldLock = bAppFocused && bConnected && !bMenuOpen && !bShopOpen;

	int32 ViewW = 0, ViewH = 0;
	PC->GetViewportSize(ViewW, ViewH);
	if (bHasInitializedCursorLock
		&& bShouldLock == bLastCursorLocked
		&& bMenuOpen == bLastMenuOpen
		&& bShopOpen == bLastShopOpen
		&& ViewW == LastViewportW
		&& ViewH == LastViewportH
		&& PC->bShowMouseCursor)
	{
		return;
	}

	const bool bMenuJustOpened = bMenuOpen && (!bHasInitializedCursorLock || !bLastMenuOpen);

	PC->bShowMouseCursor = PC->bEnableClickEvents = PC->bEnableMouseOverEvents = true;
	UGameViewportClient* ViewportClient = (GEngine && GEngine->GameViewport) ? GEngine->GameViewport : nullptr;

	if (bShouldLock)
	{
		FInputModeGameAndUI Mode;
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::LockAlways);
		Mode.SetHideCursorDuringCapture(false);
		PC->SetInputMode(Mode);
		if (ViewportClient)
		{
			ViewportClient->SetMouseLockMode(EMouseLockMode::LockAlways);
		}
	}
	else
	{
		if (ViewportClient)
		{
			ViewportClient->SetMouseLockMode(EMouseLockMode::DoNotLock);
			ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
		}

		if (bMenuOpen)
		{
			if (bMenuJustOpened)
			{
				FInputModeUIOnly Mode;
				Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
				if (GM && GM->GetMenuWidget().IsValid())
				{
					Mode.SetWidgetToFocus(GM->GetMenuWidget());
				}
				PC->SetInputMode(Mode);
			}
		}
		else
		{
			FInputModeGameAndUI Mode;
			Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
			Mode.SetHideCursorDuringCapture(false);
			PC->SetInputMode(Mode);
		}
	}

	bHasInitializedCursorLock = true;
	bLastCursorLocked = bShouldLock;
	bLastMenuOpen = bMenuOpen;
	bLastShopOpen = bShopOpen;
	LastViewportW = ViewW;
	LastViewportH = ViewH;
}

void AMobaArenaPawn::CancelTransientInputState()
{
	HeldCastSlot = ArmedAbilitySlot = INDEX_NONE;
	bHeldCastCancelled = bAttackMoveArmed = bDraggingMiddleMouse = bDraggingMinimapLmb = bSpaceHeld = false;
}

void AMobaArenaPawn::SetFocusPointCm(const FVector& NewFocusCm)
{
	FocusPointCm.X = FMath::Clamp(NewFocusCm.X, -MapClampCm, MapClampCm);
	FocusPointCm.Y = FMath::Clamp(NewFocusCm.Y, -MapClampCm, MapClampCm);
	FocusPointCm.Z = 0.0f;
	UpdateCameraTransform();
}

void AMobaArenaPawn::RecenterOnLocalHero()
{
	FVector HeroPos;
	if (AMobaArenaGameMode* GM = GetMobaGameMode(this); GM && GM->GetLocalHeroPositionCm(HeroPos))
	{
		SetFocusPointCm(FVector(HeroPos.X, HeroPos.Y, 0.0f));
	}
}

void AMobaArenaPawn::UpdateCameraTransform()
{
	const FVector CameraLoc = FocusPointCm - CurrentCameraRot.Vector() * ArmLengthCm;
	SetActorLocationAndRotation(CameraLoc, CurrentCameraRot);
	if (IsoCamera) { IsoCamera->SetWorldLocationAndRotation(CameraLoc, CurrentCameraRot); }
}

bool AMobaArenaPawn::TryGetCursorGroundCm(FVector& OutWorldCm) const
{
	const APlayerController* PC = Cast<APlayerController>(GetController());
	FVector RayOrigin, RayDir;
	if (!PC || !PC->DeprojectMousePositionToWorld(RayOrigin, RayDir) || FMath::Abs(RayDir.Z) < 1e-4f) { return false; }
	const FVector Hit = FMath::LinePlaneIntersection(
		RayOrigin, RayOrigin + RayDir * 150000.0f, FPlane(FVector::ZeroVector, FVector::UpVector));
	if (Hit.ContainsNaN()) { return false; }
	OutWorldCm = FVector(FMath::Clamp(Hit.X, -5500.0f, 5500.0f), FMath::Clamp(Hit.Y, -5500.0f, 5500.0f), 0.0f);
	return true;
}

void AMobaArenaPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	AMobaArenaGameMode* GM = GetMobaGameMode(this);
	if (!GM) { return; }

	FPopgunMobaHud HudData;
	if (GM->GetMobaHudData(HudData) && HudData.MatchEpoch != LastMatchEpoch)
	{
		LastMatchEpoch = HudData.MatchEpoch;
		bInitialHeroCenterDone = bHasActiveMoveGoal = false;
	}
	if (!bInitialHeroCenterDone)
	{
		if (FVector HeroPos; GM->GetLocalHeroPositionCm(HeroPos))
		{
			bInitialHeroCenterDone = true;
			SetFocusPointCm(FVector(HeroPos.X, HeroPos.Y, 0.0f));
		}
	}

	const bool bAppFocused = FPlatformApplicationMisc::IsThisApplicationForeground();
	HandleKeyboardAndMouseInput(DeltaSeconds, bAppFocused);
	UpdateCursorLockState(bAppFocused, GM);
	UpdateCameraZoomAndFollow(DeltaSeconds, GM);
	if (bAppFocused && GM->IsConnectedToMatch() && !GM->IsMenuOpen()) { HandleCameraPan(DeltaSeconds, GM); }
	UpdateCameraTransform();
	UpdateTargetingReticle();
}

void AMobaArenaPawn::HandleKeyboardAndMouseInput(float DeltaSeconds, bool bAppFocused)
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	AMobaArenaGameMode* GM = GetMobaGameMode(this);
	if (!PC || !GM) { return; }

	const bool bEscapeJustPressed = bAppFocused && WasJustPressed(PC, EKeys::Escape, bWasEscapeDown);
	if (!bAppFocused)
	{
		bWasEscapeDown = false;
	}
	const bool bEscapeAlreadyHandledThisFrame = (GM->GetLastEscapeHandledFrame() == GFrameCounter);

	if (!bAppFocused || GM->IsMenuOpen() || !GM->IsConnectedToMatch())
	{
		CancelTransientInputState();
		bSpaceHeld = false;
		bWasBDown = bWasYDown = bWasSDown = bWasADown = bWasLmbDown = bWasRmbDown = bWasScrollUpDown = bWasScrollDownDown = false;
		for (int32 i = 0; i < 4; ++i) { bWasAbilityDown[i] = bWasShopKeyDown[i] = false; }
		if (bEscapeJustPressed && !bEscapeAlreadyHandledThisFrame)
		{
			GM->HandleMenuEscape();
		}
		return;
	}

	// Escape priority: cancel targeting -> close shop -> toggle menu
	if (bEscapeJustPressed && !bEscapeAlreadyHandledThisFrame)
	{
		if (HeldCastSlot != INDEX_NONE || ArmedAbilitySlot != INDEX_NONE || bAttackMoveArmed)
		{
			if (HeldCastSlot != INDEX_NONE) { bHeldCastCancelled = true; }
			HeldCastSlot = ArmedAbilitySlot = INDEX_NONE; bAttackMoveArmed = false;
		}
		else if (bShopOpen) { bShopOpen = false; }
		else { GM->HandleMenuEscape(); }
	}
	if (GM->IsMenuOpen()) { CancelTransientInputState(); return; }

	float Wheel = PC->GetInputAnalogKeyState(EKeys::MouseWheelAxis);
	const bool bUp = WasJustPressed(PC, EKeys::MouseScrollUp, bWasScrollUpDown);
	const bool bDn = WasJustPressed(PC, EKeys::MouseScrollDown, bWasScrollDownDown);
	if (FMath::IsNearlyZero(Wheel)) { Wheel = bUp ? 1.f : (bDn ? -1.f : 0.f); }
	if (!bShopOpen && FMath::Abs(Wheel) > 0.01f)
	{
		const float ZoomStepCm = FMath::Max(240.0f, TargetArmLengthCm * 0.13f);
		TargetArmLengthCm = FMath::Clamp(TargetArmLengthCm - Wheel * ZoomStepCm, MinArmLengthCm, MaxArmLengthCm);
	}
	if (!bShopOpen)
	{
		const float KeyZoomDir =
			((PC->IsInputKeyDown(EKeys::Hyphen) || PC->IsInputKeyDown(EKeys::Subtract) || PC->IsInputKeyDown(EKeys::PageDown)) ? 1.0f : 0.0f)
			- ((PC->IsInputKeyDown(EKeys::Equals) || PC->IsInputKeyDown(EKeys::Add) || PC->IsInputKeyDown(EKeys::PageUp)) ? 1.0f : 0.0f);
		if (FMath::Abs(KeyZoomDir) > 0.01f)
		{
			TargetArmLengthCm = FMath::Clamp(TargetArmLengthCm + KeyZoomDir * FMath::Max(1800.0f, TargetArmLengthCm * 1.35f) * DeltaSeconds, MinArmLengthCm, MaxArmLengthCm);
		}
	}

	bSpaceHeld = PC->IsInputKeyDown(EKeys::SpaceBar);
	if (bSpaceHeld) { bDraggingMinimapLmb = bDraggingMiddleMouse = false; }
	if (WasJustPressed(PC, EKeys::Y, bWasYDown)) { ToggleCameraLocked(); }
	if (WasJustPressed(PC, EKeys::B, bWasBDown)) { ToggleShop(); }

	// S: Stop Position
	if (WasJustPressed(PC, EKeys::S, bWasSDown))
	{
		if (HeldCastSlot != INDEX_NONE) { bHeldCastCancelled = true; HeldCastSlot = INDEX_NONE; }
		ArmedAbilitySlot = INDEX_NONE; bAttackMoveArmed = bHasActiveMoveGoal = false;
		if (FVector HeroPos; GM->GetLocalHeroPositionCm(HeroPos))
		{
			if (UPopgunClientComponent* C = GM->GetPopgunClient()) { C->SendMobaMoveTo(HeroPos); }
		}
	}

	// A: arm Attack-Move
	if (WasJustPressed(PC, EKeys::A, bWasADown))
	{
		if (HeldCastSlot != INDEX_NONE) { bHeldCastCancelled = true; HeldCastSlot = INDEX_NONE; }
		bAttackMoveArmed = true; ArmedAbilitySlot = INDEX_NONE;
	}

	// 1-4: buy shop item while shop is open
	const FKey ShopKeys[4] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four };
	for (int32 i = 0; i < 4; ++i)
	{
		if (WasJustPressed(PC, ShopKeys[i], bWasShopKeyDown[i]) && bShopOpen)
		{
			if (UPopgunClientComponent* C = GM->GetPopgunClient()) { C->SendMobaBuyItem(i + 1); }
		}
	}

	// Q/W/E/R: Quick-Cast with Range Indicator (press to aim, release to cast, RMB cancels)
	const FKey AbilityKeys[4] = { EKeys::Q, EKeys::W, EKeys::E, EKeys::R };
	for (int32 i = 0; i < 4; ++i)
	{
		const bool bDown = PC->IsInputKeyDown(AbilityKeys[i]);
		if (bDown && !bWasAbilityDown[i] && CanUseAbility(GM, i))
		{
			HeldCastSlot = i; bHeldCastCancelled = bAttackMoveArmed = false; ArmedAbilitySlot = INDEX_NONE;
		}
		else if (!bDown && bWasAbilityDown[i] && HeldCastSlot == i)
		{
			if (!bHeldCastCancelled) { CastAbilityAtCursor(i); }
			HeldCastSlot = INDEX_NONE; bHeldCastCancelled = false;
		}
		bWasAbilityDown[i] = bDown;
	}

	float MouseX = 0.0f, MouseY = 0.0f;
	const bool bHasMouse = PC->GetMousePosition(MouseX, MouseY);
	const FVector2D MousePos(MouseX, MouseY);
	AMobaArenaHud* Hud = Cast<AMobaArenaHud>(PC->GetHUD());

	// Grip Camera (MMB or LeftAlt + LMB Mac trackpad fallback) before LMB handlers
	const bool bGripDown = PC->IsInputKeyDown(EKeys::MiddleMouseButton)
		|| (PC->IsInputKeyDown(EKeys::LeftAlt) && PC->IsInputKeyDown(EKeys::LeftMouseButton));
	if (bGripDown && !bSpaceHeld && !bCameraLocked && !bShopOpen && !bDraggingMinimapLmb && bHasMouse)
	{
		if (!bDraggingMiddleMouse) { bDraggingMiddleMouse = TryGetCursorGroundCm(DragAnchorWorldCm); }
		else if (FVector Cur; TryGetCursorGroundCm(Cur))
		{
			const FVector D = DragAnchorWorldCm - Cur;
			SetFocusPointCm(FocusPointCm + FVector(D.X, D.Y, 0.0f));
		}
	}
	else { bDraggingMiddleMouse = false; }

	// LMB: HUD pills, shop, skill cards, minimap peek, attack-move, or normal-cast confirm
	const bool bLmbDown = PC->IsInputKeyDown(EKeys::LeftMouseButton);
	if (bLmbDown && !bWasLmbDown && !bGripDown && bHasMouse)
	{
		FVector MapWorld;
		int32 ItemId = 0, HitSlot = INDEX_NONE;
		if (Hud && Hud->IsMenuPillHit(MousePos))            { GM->ToggleMenu(); }
		else if (Hud && Hud->IsCameraLockPillHit(MousePos)) { ToggleCameraLocked(); }
		else if (Hud && Hud->IsShopToggleHit(MousePos))     { ToggleShop(); }
		else if (bShopOpen && Hud && Hud->IsShopCloseHit(MousePos)) { CloseShop(); }
		else if (bShopOpen && Hud && Hud->TryShopScreenToItemId(MousePos, ItemId))
		{
			if (UPopgunClientComponent* C = GM->GetPopgunClient()) { C->SendMobaBuyItem(ItemId); }
		}
		else if (Hud && Hud->TryHitAbilitySlot(MousePos, HitSlot))
		{
			if (ArmedAbilitySlot == HitSlot) { ArmedAbilitySlot = INDEX_NONE; }
			else if (CanUseAbility(GM, HitSlot)) { ArmedAbilitySlot = HitSlot; bAttackMoveArmed = false; }
		}
		else if (Hud && Hud->TryMinimapScreenToWorldCm(MousePos, MapWorld))
		{
			if (!bSpaceHeld) { bDraggingMinimapLmb = true; SetFocusPointCm(MapWorld); }
		}
		else if (!(Hud && Hud->IsPointOverInteractiveHud(MousePos)))
		{
			if (bAttackMoveArmed)
			{
				if (FVector Cur; TryGetCursorGroundCm(Cur)) { ExecuteAttackMoveAtCursor(Cur); }
				bAttackMoveArmed = false;
			}
			else if (ArmedAbilitySlot != INDEX_NONE) { CastAbilityAtCursor(ArmedAbilitySlot); }
		}
	}
	else if (bLmbDown && bDraggingMinimapLmb && !bSpaceHeld && bHasMouse)
	{
		if (FVector MapWorld; Hud && Hud->TryMinimapScreenToWorldCm(MousePos, MapWorld)) { SetFocusPointCm(MapWorld); }
	}
	else if (!bLmbDown) { bDraggingMinimapLmb = false; }
	bWasLmbDown = bLmbDown;

	// RMB: cancel held/armed indicator, or issue move order on minimap / world
	if (WasJustPressed(PC, EKeys::RightMouseButton, bWasRmbDown) && bHasMouse)
	{
		if (HeldCastSlot != INDEX_NONE) { bHeldCastCancelled = true; HeldCastSlot = INDEX_NONE; }
		else if (ArmedAbilitySlot != INDEX_NONE || bAttackMoveArmed) { ArmedAbilitySlot = INDEX_NONE; bAttackMoveArmed = false; }
		else if (FVector MinimapTarget; Hud && Hud->TryMinimapScreenToWorldCm(MousePos, MinimapTarget)) { IssueMoveOrder(MinimapTarget); }
		else if (FVector GroundTarget; !(Hud && Hud->IsPointOverInteractiveHud(MousePos)) && TryGetCursorGroundCm(GroundTarget)) { IssueMoveOrder(GroundTarget); }
	}
}

void AMobaArenaPawn::UpdateCameraZoomAndFollow(float DeltaSeconds, const AMobaArenaGameMode* GM)
{
	if (DeltaSeconds > 0.0f)
	{
		ArmLengthCm = FMath::FInterpTo(ArmLengthCm, TargetArmLengthCm, DeltaSeconds, 12.0f);
	}
	else
	{
		ArmLengthCm = TargetArmLengthCm;
	}
	const float ZoomAlpha = FMath::Clamp((ArmLengthCm - MinArmLengthCm) / (MaxArmLengthCm - MinArmLengthCm), 0.0f, 1.0f);
	CurrentCameraRot = FRotator(FMath::Lerp(-47.0f, -60.0f, ZoomAlpha), 90.0f, 0.0f);
	if (!GM || GM->IsMenuOpen()) { return; }

	FVector HeroPos;
	if ((bSpaceHeld || (bCameraLocked && !bDraggingMinimapLmb)) && GM->GetLocalHeroPositionCm(HeroPos))
	{
		SetFocusPointCm(FMath::VInterpTo(FocusPointCm, FVector(HeroPos.X, HeroPos.Y, 0.0f), DeltaSeconds, bSpaceHeld ? 16.0f : 14.0f));
	}
}

void AMobaArenaPawn::HandleCameraPan(float DeltaSeconds, const AMobaArenaGameMode* GM)
{
	if (bSpaceHeld || bCameraLocked || bShopOpen || bDraggingMiddleMouse || bDraggingMinimapLmb) { return; }
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC) { return; }

	// Yaw = +90 deg: Screen UP = +UE.Y (+SimX), Screen RIGHT = -UE.X (+SimZ)
	float PanR = (PC->IsInputKeyDown(EKeys::Right) ? 1.f : 0.f) - (PC->IsInputKeyDown(EKeys::Left) ? 1.f : 0.f);
	float PanU = (PC->IsInputKeyDown(EKeys::Up) ? 1.f : 0.f) - (PC->IsInputKeyDown(EKeys::Down) ? 1.f : 0.f);
	int32 W = 0, H = 0; float MX = 0.f, MY = 0.f;
	PC->GetViewportSize(W, H);
	const AMobaArenaHud* Hud = Cast<AMobaArenaHud>(PC->GetHUD());
	if (W > 100 && H > 100 && PC->GetMousePosition(MX, MY) && (!Hud || !Hud->IsPointOverInteractiveHud(FVector2D(MX, MY))))
	{
		const float M = FMath::Max(24.f, static_cast<float>(W) * 0.022f);
		if (MX < M)          { PanR -= FMath::Clamp(1.f - MX / M, 0.f, 1.f); }
		else if (MX > W - M) { PanR += FMath::Clamp(1.f - (W - MX) / M, 0.f, 1.f); }
		if (MY < M)          { PanU += FMath::Clamp(1.f - MY / M, 0.f, 1.f); }
		else if (MY > H - M) { PanU -= FMath::Clamp(1.f - (H - MY) / M, 0.f, 1.f); }
	}
	FVector Dir(-PanR, PanU, 0.f);
	if (const float Mag = Dir.Size2D(); Mag > KINDA_SMALL_NUMBER)
	{
		if (Mag > 1.f) { Dir /= Mag; }
		SetFocusPointCm(FocusPointCm + Dir * (3300.f * (ArmLengthCm / 2600.f)) * DeltaSeconds);
	}
}

bool AMobaArenaPawn::CanUseAbility(const AMobaArenaGameMode* GM, int32 SlotIndex) const
{
	if (!GM || SlotIndex < 0 || SlotIndex >= 4) { return false; }
	FPopgunMobaHud Hud;
	if (GM->GetMobaHudData(Hud))
	{
		const float Cds[4] = { Hud.CooldownQ, Hud.CooldownW, Hud.CooldownE, Hud.CooldownR };
		if (Hud.WinnerTeam != 0 || Hud.RespawnTimerSecs > 0.01f
			|| (Hud.StatusFlags & MobaStatusDead) != 0 || Cds[SlotIndex] > 0.01f) { return false; }
	}
	if (UPopgunClientComponent* C = GM->GetPopgunClient())
	{
		FPopgunEntity E;
		if (C->TryGetLocalEntity(E) && (!E.bAlive || E.Shield + 0.5f < AbilitySpecs[SlotIndex].ManaCost)) { return false; }
	}
	return true;
}

void AMobaArenaPawn::CastAbilityAtCursor(int32 SlotIndex)
{
	FVector TargetCm, HeroPos = FocusPointCm;
	AMobaArenaGameMode* GM = GetMobaGameMode(this);
	if (SlotIndex < 0 || SlotIndex >= 4 || !GM || !TryGetCursorGroundCm(TargetCm) || !GM->GetLocalHeroPositionCm(HeroPos))
	{
		ArmedAbilitySlot = INDEX_NONE; return;
	}
	const FAbilityClientSpec& Spec = AbilitySpecs[SlotIndex];
	const FVector ClampedCm = AMobaTargetingActor::ClampTargetToRange(HeroPos, TargetCm, Spec.RangeCm);
	if (UPopgunClientComponent* C = GM->GetPopgunClient())
	{
		C->SendMobaCastAbility(SlotIndex, ClampedCm);
		FPopgunMobaHud Hud; FPopgunEntity Ent;
		const int32 Block = MobaStatusDead | MobaStatusStunned | MobaStatusCasting;
		const bool bHudOk = !GM->GetMobaHudData(Hud) || ((Hud.StatusFlags & Block) == 0 && CanUseAbility(GM, SlotIndex));
		const bool bEntOk = !C->TryGetLocalEntity(Ent) || (Ent.bAlive && (Ent.Weapon & Block) == 0 && Ent.Shield + 0.5f >= Spec.ManaCost);
		if (bHudOk && bEntOk) { GM->SpawnAbilityCastVfx(SlotIndex, ClampedCm); }
	}
	ArmedAbilitySlot = INDEX_NONE;
}

void AMobaArenaPawn::IssueMoveOrder(const FVector& TargetWorldCm)
{
	AMobaArenaGameMode* GM = GetMobaGameMode(this);
	if (UPopgunClientComponent* C = GM ? GM->GetPopgunClient() : nullptr)
	{
		C->SendMobaMoveTo(TargetWorldCm);
		ActiveMoveGoalCm = FVector(TargetWorldCm.X, TargetWorldCm.Y, 0.0f);
		bActiveMoveIsAttack = false; bHasActiveMoveGoal = true;
		GM->SpawnMoveClickVfx(TargetWorldCm);
	}
}

void AMobaArenaPawn::ExecuteAttackMoveAtCursor(const FVector& CursorWorldCm)
{
	AMobaArenaGameMode* GM = GetMobaGameMode(this);
	UPopgunClientComponent* C = GM ? GM->GetPopgunClient() : nullptr;
	FVector HeroPos = FocusPointCm;
	if (!GM || !C || !GM->GetLocalHeroPositionCm(HeroPos)) { return; }

	FPopgunMobaHud Hud; FPopgunEntity LocalEnt;
	int32 LocalTeam = GM->GetMobaHudData(Hud) ? Hud.LocalTeam : 0;
	if (LocalTeam == 0 && C->TryGetLocalEntity(LocalEnt)) { LocalTeam = LocalEnt.Team; }

	bool bFound = false;
	float BestD2 = AttackMoveSnapRadiusCm * AttackMoveSnapRadiusCm;
	FVector EnemyPos = FVector::ZeroVector;
	for (const FPopgunEntity& E : GM->GetLatestEntities())
	{
		if (!E.bAlive || E.Hp <= 0.f || E.Team <= 0 || E.Team == LocalTeam || !GM->IsEntityVisibleInFog(E.Id)) { continue; }
		if (const float D2 = FVector::DistSquared2D(E.PositionCm, CursorWorldCm); D2 < BestD2)
		{
			BestD2 = D2; EnemyPos = E.PositionCm; bFound = true;
		}
	}

	FVector MovePos(CursorWorldCm.X, CursorWorldCm.Y, 0.f);
	if (bFound)
	{
		if (FVector::Dist2D(HeroPos, EnemyPos) <= AutoAttackStandRangeCm) { MovePos = FVector(HeroPos.X, HeroPos.Y, 0.f); }
		else
		{
			const FVector Dir = (EnemyPos - HeroPos).GetSafeNormal2D();
			MovePos = FVector(EnemyPos.X - Dir.X * AutoAttackStopDistCm, EnemyPos.Y - Dir.Y * AutoAttackStopDistCm, 0.f);
		}
	}
	C->SendMobaMoveTo(MovePos);
	ActiveMoveGoalCm = MovePos;
	bActiveMoveIsAttack = bHasActiveMoveGoal = true;
	GM->SpawnAttackMoveVfx(CursorWorldCm);
}

void AMobaArenaPawn::UpdateTargetingReticle()
{
	if (!TargetingReticle) { return; }
	const FVector Z = FVector::ZeroVector;
	AMobaArenaGameMode* GM = GetMobaGameMode(this);
	if (!GM || GM->IsMenuOpen())
	{
		TargetingReticle->UpdateReticle(false, Z, Z, 100.f, 100.f, FLinearColor::White);
		TargetingReticle->UpdateMoveIndicator(false, Z, Z, false);
		TargetingReticle->UpdateHeroSpotlight(false, Z);
		return;
	}
	FVector HeroPos = FocusPointCm;
	const bool bHasHero = GM->GetLocalHeroPositionCm(HeroPos);
	FPopgunMobaHud Hud;
	const bool bDead = GM->GetMobaHudData(Hud) && (Hud.RespawnTimerSecs > 0.01f || (Hud.StatusFlags & MobaStatusDead) != 0);
	if (!bHasHero || bDead || (bHasActiveMoveGoal && FVector::Dist2D(HeroPos, ActiveMoveGoalCm) < 95.f)) { bHasActiveMoveGoal = false; }

	TargetingReticle->UpdateMoveIndicator(bHasActiveMoveGoal && bHasHero, HeroPos, ActiveMoveGoalCm, bActiveMoveIsAttack);
	TargetingReticle->UpdateHeroSpotlight(bSpaceHeld && bHasHero && !bDead, HeroPos);

	const int32 Slot = GetArmedAbilitySlot();
	if ((bAttackMoveArmed || (Slot >= 0 && Slot < 4)) && bHasHero && !bDead)
	{
		FVector Cur = HeroPos; TryGetCursorGroundCm(Cur);
		if (bAttackMoveArmed) { TargetingReticle->UpdateReticle(true, HeroPos, Cur, AttackMoveRangeCm, 95.f, FLinearColor(1.f, 0.25f, 0.18f)); }
		else { TargetingReticle->UpdateReticle(true, HeroPos, Cur, AbilitySpecs[Slot].RangeCm, AbilitySpecs[Slot].AoeRadiusCm, AbilitySpecs[Slot].Color); }
	}
	else { TargetingReticle->UpdateReticle(false, Z, Z, 100.f, 100.f, FLinearColor::White); }
}
