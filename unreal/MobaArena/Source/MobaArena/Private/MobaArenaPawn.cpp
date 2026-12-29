#include "MobaArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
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
		{ 1400.0f, 350.0f, 45.0f,  FLinearColor(0.24f, 0.85f, 1.0f) },  // Q: Arcane Bolt
		{ 1000.0f, 500.0f, 80.0f,  FLinearColor(0.95f, 0.78f, 0.22f) }, // W: Shockwave
		{ 900.0f,  150.0f, 60.0f,  FLinearColor(0.68f, 0.36f, 1.0f) },  // E: Phase Step
		{ 1600.0f, 650.0f, 120.0f, FLinearColor(1.0f,  0.34f, 0.18f) }, // R: Astral Meteor
	};

	constexpr float MinArmLengthCm = 1500.0f;
	constexpr float MaxArmLengthCm = 4200.0f;
	constexpr float MapClampCm = 5400.0f;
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

	// Start looking near Center Bridge until local Hero replicates
	FocusPointCm = AMobaArenaMapActor::SimToUeCm(-12.0f, 0.0f, -12.0f);
}

void AMobaArenaPawn::BeginPlay()
{
	Super::BeginPlay();

	EnsureCursorVisible();
	UpdateCameraTransform();

	if (UWorld* World = GetWorld())
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		TargetingReticle = World->SpawnActor<AMobaTargetingActor>(AMobaTargetingActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	}
}

void AMobaArenaPawn::EnsureCursorVisible()
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC)
	{
		return;
	}

	PC->bShowMouseCursor = true;
	PC->bEnableClickEvents = true;
	PC->bEnableMouseOverEvents = true;

	FInputModeGameAndUI Mode;
	Mode.SetHideCursorDuringCapture(false);
	Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
	PC->SetInputMode(Mode);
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
	if (AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr)
	{
		FVector HeroPos;
		if (GM->GetLocalHeroPositionCm(HeroPos))
		{
			SetFocusPointCm(FVector(HeroPos.X, HeroPos.Y, 0.0f));
		}
	}
}

void AMobaArenaPawn::UpdateCameraTransform()
{
	const FVector CameraLoc = FocusPointCm - CameraRot.Vector() * ArmLengthCm;
	SetActorLocationAndRotation(CameraLoc, CameraRot);
	if (IsoCamera)
	{
		IsoCamera->SetWorldLocationAndRotation(CameraLoc, CameraRot);
	}
}

bool AMobaArenaPawn::TryGetCursorGroundCm(FVector& OutWorldCm) const
{
	const APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC)
	{
		return false;
	}

	FVector RayOrigin = FVector::ZeroVector;
	FVector RayDir = FVector::ForwardVector;
	if (!PC->DeprojectMousePositionToWorld(RayOrigin, RayDir))
	{
		return false;
	}

	if (FMath::Abs(RayDir.Z) < 1e-4f)
	{
		return false;
	}

	const FPlane GroundPlane(FVector::ZeroVector, FVector::UpVector);
	const FVector Hit = FMath::LinePlaneIntersection(RayOrigin, RayOrigin + RayDir * 50000.0f, GroundPlane);
	if (!Hit.ContainsNaN())
	{
		OutWorldCm = FVector(FMath::Clamp(Hit.X, -5500.0f, 5500.0f), FMath::Clamp(Hit.Y, -5500.0f, 5500.0f), 0.0f);
		return true;
	}
	return false;
}

void AMobaArenaPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	if (!GM)
	{
		return;
	}

	if (!bInitialHeroCenterDone)
	{
		FVector HeroPos;
		if (GM->GetLocalHeroPositionCm(HeroPos))
		{
			bInitialHeroCenterDone = true;
			SetFocusPointCm(FVector(HeroPos.X, HeroPos.Y, 0.0f));
		}
	}

	// Keep cursor visible even if Slate focus changed
	if (APlayerController* PC = Cast<APlayerController>(GetController()))
	{
		if (!PC->bShowMouseCursor)
		{
			EnsureCursorVisible();
		}
	}

	HandleKeyboardAndMouseInput(DeltaSeconds);
	if (!GM->IsMenuOpen())
	{
		HandleCameraPan(DeltaSeconds);
	}
	UpdateCameraTransform();
	UpdateTargetingReticle();
}

void AMobaArenaPawn::HandleKeyboardAndMouseInput(float DeltaSeconds)
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	if (!PC || !GM)
	{
		return;
	}

	// Escape: cancel targeting -> close shop -> toggle menu
	const bool bEscDown = PC->IsInputKeyDown(EKeys::Escape);
	if (bEscDown && !bWasEscapeDown)
	{
		if (ArmedAbilitySlot != INDEX_NONE)
		{
			ArmedAbilitySlot = INDEX_NONE;
		}
		else if (bShopOpen)
		{
			bShopOpen = false;
		}
		else
		{
			GM->ToggleMenu();
		}
	}
	bWasEscapeDown = bEscDown;

	if (GM->IsMenuOpen())
	{
		ArmedAbilitySlot = INDEX_NONE;
		return;
	}

	// Mouse wheel zoom
	const float WheelDelta = PC->GetInputAnalogKeyState(EKeys::MouseWheelAxis);
	if (FMath::Abs(WheelDelta) > 0.01f)
	{
		ArmLengthCm = FMath::Clamp(ArmLengthCm - WheelDelta * 220.0f, MinArmLengthCm, MaxArmLengthCm);
	}

	// Space: recenter camera on local Hero
	const bool bSpaceDown = PC->IsInputKeyDown(EKeys::SpaceBar);
	if (bSpaceDown && !bWasSpaceDown)
	{
		RecenterOnLocalHero();
	}
	bWasSpaceDown = bSpaceDown;

	// B: toggle Relic Shop
	const bool bBDown = PC->IsInputKeyDown(EKeys::B);
	if (bBDown && !bWasBDown)
	{
		bShopOpen = !bShopOpen;
	}
	bWasBDown = bBDown;

	// 1-4: buy shop item when shop is open
	const FKey ShopKeys[4] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four };
	for (int32 i = 0; i < 4; ++i)
	{
		const bool bDown = PC->IsInputKeyDown(ShopKeys[i]);
		if (bDown && !bWasShopKeyDown[i] && bShopOpen)
		{
			if (UPopgunClientComponent* Client = GM->GetPopgunClient())
			{
				Client->SendMobaBuyItem(i + 1);
			}
		}
		bWasShopKeyDown[i] = bDown;
	}

	// Q/W/E/R: arm reticle or quick-cast on second press / Shift+key
	const FKey AbilityKeys[4] = { EKeys::Q, EKeys::W, EKeys::E, EKeys::R };
	const bool bShiftDown = PC->IsInputKeyDown(EKeys::LeftShift) || PC->IsInputKeyDown(EKeys::RightShift);
	for (int32 i = 0; i < 4; ++i)
	{
		const bool bDown = PC->IsInputKeyDown(AbilityKeys[i]);
		if (bDown && !bWasAbilityDown[i])
		{
			if (bShiftDown)
			{
				CastAbilityAtCursor(i);
			}
			else
			{
				ArmOrCastAbility(i);
			}
		}
		bWasAbilityDown[i] = bDown;
	}

	float MouseX = 0.0f;
	float MouseY = 0.0f;
	const bool bHasMouse = PC->GetMousePosition(MouseX, MouseY);
	AMobaArenaHud* MobaHud = Cast<AMobaArenaHud>(PC->GetHUD());

	// LMB: minimap camera pan, shop click, or confirm armed ability cast
	const bool bLmbDown = PC->IsInputKeyDown(EKeys::LeftMouseButton);
	if (bLmbDown && !bWasLmbDown && bHasMouse)
	{
		FVector MinimapWorldCm;
		int32 ClickedItemId = 0;
		if (MobaHud && MobaHud->TryMinimapScreenToWorldCm(FVector2D(MouseX, MouseY), MinimapWorldCm))
		{
			SetFocusPointCm(MinimapWorldCm);
		}
		else if (bShopOpen && MobaHud && MobaHud->TryShopScreenToItemId(FVector2D(MouseX, MouseY), ClickedItemId))
		{
			if (UPopgunClientComponent* Client = GM->GetPopgunClient())
			{
				Client->SendMobaBuyItem(ClickedItemId);
			}
		}
		else if (ArmedAbilitySlot != INDEX_NONE)
		{
			CastAbilityAtCursor(ArmedAbilitySlot);
		}
	}
	else if (bLmbDown && bHasMouse)
	{
		// Smooth drag-pan on minimap while holding LMB
		FVector MinimapWorldCm;
		if (MobaHud && MobaHud->TryMinimapScreenToWorldCm(FVector2D(MouseX, MouseY), MinimapWorldCm))
		{
			SetFocusPointCm(MinimapWorldCm);
		}
	}
	bWasLmbDown = bLmbDown;

	// RMB: move order (on minimap or 3D ground) & cancel armed ability
	const bool bRmbDown = PC->IsInputKeyDown(EKeys::RightMouseButton);
	if (bRmbDown && !bWasRmbDown && bHasMouse)
	{
		ArmedAbilitySlot = INDEX_NONE;
		FVector TargetWorldCm;
		if (MobaHud && MobaHud->TryMinimapScreenToWorldCm(FVector2D(MouseX, MouseY), TargetWorldCm))
		{
			IssueMoveOrder(TargetWorldCm);
		}
		else if (TryGetCursorGroundCm(TargetWorldCm))
		{
			IssueMoveOrder(TargetWorldCm);
		}
	}
	bWasRmbDown = bRmbDown;
}

void AMobaArenaPawn::HandleCameraPan(float DeltaSeconds)
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC)
	{
		return;
	}

	// Screen-aligned pan directions for Camera Yaw = +90 deg:
	// Screen UP = +UE.Y (+SimX), Screen RIGHT = -UE.X (+SimZ)
	const FVector ScreenUp(0.0f, 1.0f, 0.0f);
	const FVector ScreenRight(-1.0f, 0.0f, 0.0f);

	FVector MoveDir = FVector::ZeroVector;
	if (PC->IsInputKeyDown(EKeys::Up))    { MoveDir += ScreenUp; }
	if (PC->IsInputKeyDown(EKeys::Down))  { MoveDir -= ScreenUp; }
	if (PC->IsInputKeyDown(EKeys::Right)) { MoveDir += ScreenRight; }
	if (PC->IsInputKeyDown(EKeys::Left))  { MoveDir -= ScreenRight; }

	// Subtle edge panning when cursor is near viewport border
	int32 ViewW = 0;
	int32 ViewH = 0;
	float MouseX = 0.0f;
	float MouseY = 0.0f;
	PC->GetViewportSize(ViewW, ViewH);
	if (ViewW > 100 && ViewH > 100 && PC->GetMousePosition(MouseX, MouseY))
	{
		constexpr float EdgePx = 14.0f;
		if (MouseX <= EdgePx)           { MoveDir -= ScreenRight; }
		else if (MouseX >= ViewW - EdgePx) { MoveDir += ScreenRight; }
		if (MouseY <= EdgePx)           { MoveDir += ScreenUp; }
		else if (MouseY >= ViewH - EdgePx) { MoveDir -= ScreenUp; }
	}

	if (!MoveDir.IsNearlyZero())
	{
		MoveDir.Normalize();
		constexpr float PanSpeedCmPerSec = 2600.0f;
		SetFocusPointCm(FocusPointCm + MoveDir * PanSpeedCmPerSec * DeltaSeconds);
	}
}

void AMobaArenaPawn::ArmOrCastAbility(int32 SlotIndex)
{
	if (SlotIndex < 0 || SlotIndex >= 4)
	{
		return;
	}
	if (ArmedAbilitySlot == SlotIndex)
	{
		CastAbilityAtCursor(SlotIndex);
	}
	else
	{
		ArmedAbilitySlot = SlotIndex;
	}
}

void AMobaArenaPawn::CastAbilityAtCursor(int32 SlotIndex)
{
	if (SlotIndex < 0 || SlotIndex >= 4)
	{
		return;
	}

	FVector TargetWorldCm;
	if (!TryGetCursorGroundCm(TargetWorldCm))
	{
		return;
	}

	if (AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr)
	{
		FVector HeroPos = FocusPointCm;
		if (!GM->GetLocalHeroPositionCm(HeroPos))
		{
			ArmedAbilitySlot = INDEX_NONE;
			return;
		}

		const FAbilityClientSpec& Spec = AbilitySpecs[SlotIndex];
		const FVector ClampedTargetCm = AMobaTargetingActor::ClampTargetToRange(
			HeroPos,
			TargetWorldCm,
			Spec.RangeCm
		);

		if (UPopgunClientComponent* Client = GM->GetPopgunClient())
		{
			Client->SendMobaCastAbility(SlotIndex, ClampedTargetCm);

			FPopgunMobaHud Hud;
			const bool bHasHud = GM->GetMobaHudData(Hud);
			const float Cooldowns[4] = { Hud.CooldownQ, Hud.CooldownW, Hud.CooldownE, Hud.CooldownR };

			FPopgunEntity LocalEnt;
			const bool bHasLocalEnt = Client->TryGetLocalEntity(LocalEnt);

			constexpr int32 MobaStatusStunned = 1 << 0;
			constexpr int32 MobaStatusCasting = 1 << 2;
			constexpr int32 MobaStatusDead = 1 << 4;

			const bool bHudAllowsCast = !bHasHud
				|| (Hud.WinnerTeam == 0
					&& (Hud.StatusFlags & (MobaStatusDead | MobaStatusStunned | MobaStatusCasting)) == 0
					&& Cooldowns[SlotIndex] <= 0.05f);
			const bool bEntAllowsCast = !bHasLocalEnt
				|| (LocalEnt.bAlive
					&& (LocalEnt.Weapon & (MobaStatusDead | MobaStatusStunned | MobaStatusCasting)) == 0
					&& LocalEnt.Shield + 0.5f >= Spec.ManaCost);

			if (bHudAllowsCast && bEntAllowsCast)
			{
				GM->SpawnAbilityCastVfx(SlotIndex, ClampedTargetCm);
			}
		}
	}
	ArmedAbilitySlot = INDEX_NONE;
}

void AMobaArenaPawn::IssueMoveOrder(const FVector& TargetWorldCm)
{
	if (AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr)
	{
		if (UPopgunClientComponent* Client = GM->GetPopgunClient())
		{
			Client->SendMobaMoveTo(TargetWorldCm);
			GM->SpawnMoveClickVfx(TargetWorldCm);
		}
	}
}

void AMobaArenaPawn::UpdateTargetingReticle()
{
	if (!TargetingReticle)
	{
		return;
	}

	AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	if (!GM || GM->IsMenuOpen() || ArmedAbilitySlot < 0 || ArmedAbilitySlot >= 4)
	{
		TargetingReticle->UpdateReticle(false, FVector::ZeroVector, FVector::ZeroVector, 100.0f, 100.0f, FLinearColor::White);
		return;
	}

	FVector HeroPos = FocusPointCm;
	GM->GetLocalHeroPositionCm(HeroPos);
	FVector CursorPos = HeroPos;
	TryGetCursorGroundCm(CursorPos);

	const FAbilityClientSpec& Spec = AbilitySpecs[ArmedAbilitySlot];
	TargetingReticle->UpdateReticle(true, HeroPos, CursorPos, Spec.RangeCm, Spec.AoeRadiusCm, Spec.Color);
}
