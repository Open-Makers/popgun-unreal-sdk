#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/SpringArmComponent.h"
#include "InputCoreTypes.h"
#include "Misc/CommandLine.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaCli.h"
#include "SpaceArenaVisuals.h"

ASpaceArenaPawn::ASpaceArenaPawn()
{
	PrimaryActorTick.bCanEverTick = true;
	AutoPossessPlayer = EAutoReceiveInput::Player0;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;

	ShipHull = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("ShipHull"));
	ShipHull->SetupAttachment(Root);
	ShipHull->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	ShipHull->SetRelativeRotation(FRotator(-90.0f, 0.0f, 0.0f));
	ShipHull->SetRelativeScale3D(FVector(1.0f, 1.0f, 1.8f));

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (Assets && Assets->ConeMesh)
	{
		ShipHull->SetStaticMesh(Assets->ConeMesh);
	}

	CameraBoom = CreateDefaultSubobject<USpringArmComponent>(TEXT("CameraBoom"));
	CameraBoom->SetupAttachment(Root);
	CameraBoom->TargetArmLength = 520.0f;
	CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 140.0f);
	CameraBoom->bUsePawnControlRotation = false;
	CameraBoom->bDoCollisionTest = false;
	CameraBoom->bEnableCameraLag = true;
	CameraBoom->CameraLagSpeed = 12.0f;

	Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Camera->SetupAttachment(CameraBoom, USpringArmComponent::SocketName);
	Camera->bUsePawnControlRotation = false;

	PopgunClient = CreateDefaultSubobject<UPopgunClientComponent>(TEXT("PopgunClient"));
}

void ASpaceArenaPawn::BeginPlay()
{
	Super::BeginPlay();

	USpaceArenaVisualAssets::ApplyColorMaterial(ShipHull, FLinearColor(0.10f, 0.85f, 1.0f));

	const FSpaceArenaLaunchConfig Config = ParseSpaceArenaCommandLine(FCommandLine::Get());
	ConfiguredServerAddress = Config.ServerAddress;

	if (PopgunClient)
	{
		PopgunClient->ServerAddress = Config.ServerAddress;
		PopgunClient->SetRules(TEXT("space"));
		if (!Config.PlayerName.IsEmpty())
		{
			PopgunClient->SetPlayerDisplayName(Config.PlayerName);
		}
		if (Config.InitialBots > 0)
		{
			PopgunClient->ConfigureBots(Config.InitialBots, EPopgunBotDifficulty::Medium);
		}
		PopgunClient->Connect(Config.ServerAddress);
	}

	ApplyCameraMode();
	ApplyMouseCapture(true);
}

void ASpaceArenaPawn::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		if (Entry.Value.Actor.IsValid())
		{
			Entry.Value.Actor->Destroy();
		}
	}
	RemoteShips.Empty();

	for (FLaserBeamState& Beam : ActiveBeams)
	{
		if (Beam.Actor.IsValid())
		{
			Beam.Actor->Destroy();
		}
	}
	ActiveBeams.Empty();

	Super::EndPlay(EndPlayReason);
}

void ASpaceArenaPawn::ApplyMouseCapture(bool bCapture)
{
	bMouseCaptured = bCapture;
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC)
	{
		return;
	}

	if (bMouseCaptured)
	{
		PC->SetInputMode(FInputModeGameOnly());
		PC->bShowMouseCursor = false;
	}
	else
	{
		FInputModeGameAndUI InputMode;
		InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		InputMode.SetHideCursorDuringCapture(false);
		PC->SetInputMode(InputMode);
		PC->bShowMouseCursor = true;
	}
}

void ASpaceArenaPawn::ApplyCameraMode()
{
	if (!CameraBoom || !ShipHull)
	{
		return;
	}

	if (bCockpitCamera)
	{
		CameraBoom->TargetArmLength = 0.0f;
		CameraBoom->SocketOffset = FVector(65.0f, 0.0f, 20.0f);
		ShipHull->SetVisibility(false);
	}
	else
	{
		CameraBoom->TargetArmLength = 520.0f;
		CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 140.0f);
		ShipHull->SetVisibility(true);
	}
}

void ASpaceArenaPawn::CycleBotCount()
{
	if (!PopgunClient)
	{
		return;
	}

	const int32 Current = PopgunClient->GetBotCount();
	int32 NextCount = 0;
	if (Current < 2)
	{
		NextCount = 2;
	}
	else if (Current < 4)
	{
		NextCount = 4;
	}
	else if (Current < 8)
	{
		NextCount = 8;
	}
	else
	{
		NextCount = 0;
	}

	PopgunClient->ConfigureBots(NextCount, EPopgunBotDifficulty::Medium);
}

void ASpaceArenaPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	LaserVisualCooldown = FMath::Max(0.0f, LaserVisualCooldown - DeltaSeconds);
	UpdateLaserBeams(DeltaSeconds);

	APlayerController* PC = Cast<APlayerController>(GetController());
	if (PC)
	{
		if (PC->WasInputKeyJustPressed(EKeys::Tab) || PC->WasInputKeyJustPressed(EKeys::M))
		{
			ApplyMouseCapture(!bMouseCaptured);
		}

		if (PC->WasInputKeyJustPressed(EKeys::Enter) && PopgunClient)
		{
			PopgunClient->Connect(ConfiguredServerAddress);
		}

		if (PC->WasInputKeyJustPressed(EKeys::B))
		{
			CycleBotCount();
		}

		if (PC->WasInputKeyJustPressed(EKeys::V))
		{
			bCockpitCamera = !bCockpitCamera;
			ApplyCameraMode();
		}

		if (PC->WasInputKeyJustPressed(EKeys::F3))
		{
			bShowTelemetry = !bShowTelemetry;
		}

		if (bMouseCaptured)
		{
			float MouseX = 0.0f;
			float MouseY = 0.0f;
			PC->GetInputMouseDelta(MouseX, MouseY);

			const float MouseSensitivity = 1.8f;
			const float RollSpeedDeg = 110.0f;
			float RollInput = 0.0f;
			if (PC->IsInputKeyDown(EKeys::Q))
			{
				RollInput -= 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::E))
			{
				RollInput += 1.0f;
			}

			const FQuat LocalYaw(FVector::UpVector, FMath::DegreesToRadians(MouseX * MouseSensitivity));
			const FQuat LocalPitch(FVector::RightVector, FMath::DegreesToRadians(-MouseY * MouseSensitivity));
			const FQuat LocalRoll(FVector::ForwardVector, FMath::DegreesToRadians(RollInput * RollSpeedDeg * DeltaSeconds));
			ShipQuat = (ShipQuat * LocalYaw * LocalPitch * LocalRoll).GetNormalized();
		}

		if (ShipHull)
		{
			ShipHull->SetRelativeRotation(ShipQuat * FQuat(FRotator(-90.0f, 0.0f, 0.0f)));
		}
		if (CameraBoom)
		{
			CameraBoom->SetRelativeRotation(ShipQuat);
		}

		if (PopgunClient)
		{
			FVector LocalMove = FVector::ZeroVector;
			if (PC->IsInputKeyDown(EKeys::W))
			{
				LocalMove.X += 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::S))
			{
				LocalMove.X -= 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::D))
			{
				LocalMove.Y += 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::A))
			{
				LocalMove.Y -= 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::SpaceBar))
			{
				LocalMove.Z += 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::LeftControl))
			{
				LocalMove.Z -= 1.0f;
			}

			if (!LocalMove.IsNearlyZero())
			{
				const FVector WorldDir = ShipQuat.RotateVector(LocalMove.GetSafeNormal());
				PopgunClient->SetSpaceMoveWorld(WorldDir);
			}
			else
			{
				PopgunClient->ClearMoveInput();
			}

			const bool bFire = (bMouseCaptured && PC->IsInputKeyDown(EKeys::LeftMouseButton)) || PC->IsInputKeyDown(EKeys::F);
			const bool bMissile = (bMouseCaptured && PC->IsInputKeyDown(EKeys::RightMouseButton)) || PC->IsInputKeyDown(EKeys::G);
			const bool bBoost = PC->IsInputKeyDown(EKeys::LeftShift);
			const bool bDrift = PC->IsInputKeyDown(EKeys::LeftAlt);

			PopgunClient->SetFireInput(bFire);
			PopgunClient->SetMissileInput(bMissile);
			PopgunClient->SetBoostInput(bBoost);
			PopgunClient->SetDriftInput(bDrift);

			if (bFire && LaserVisualCooldown <= 0.0f)
			{
				SpawnLaserVolley();
				LaserVisualCooldown = 0.14f;
			}
		}
	}

	ReconcileEntities(DeltaSeconds);
}

void ASpaceArenaPawn::SpawnLaserVolley()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->CylinderMesh)
	{
		return;
	}

	const FVector Forward = ShipQuat.GetForwardVector();
	const FVector Right = ShipQuat.GetRightVector();
	const FQuat BeamRotation = ShipQuat * FQuat(FRotator(-90.0f, 0.0f, 0.0f));
	const float BeamLengthCm = 2400.0f;
	const float LateralOffsets[2] = { -55.0f, 55.0f };

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	for (const float Offset : LateralOffsets)
	{
		const FVector SpawnPos = GetActorLocation() + Right * Offset + Forward * (BeamLengthCm * 0.5f + 120.0f);
		AActor* BeamActor = World->SpawnActor<AActor>(AActor::StaticClass(), SpawnPos, BeamRotation.Rotator(), Params);
		if (!BeamActor)
		{
			continue;
		}

		USpaceArenaVisualAssets::CreateColoredMeshComponent(
			BeamActor,
			nullptr,
			Assets->CylinderMesh,
			FLinearColor(0.15f, 0.95f, 1.0f),
			FVector(0.08f, 0.08f, BeamLengthCm / 100.0f)
		);
		BeamActor->SetActorLocationAndRotation(SpawnPos, BeamRotation);

		FLaserBeamState State;
		State.Actor = BeamActor;
		State.RemainingTime = 0.09f;
		ActiveBeams.Add(State);
	}
}

void ASpaceArenaPawn::UpdateLaserBeams(float DeltaSeconds)
{
	for (int32 Index = ActiveBeams.Num() - 1; Index >= 0; --Index)
	{
		ActiveBeams[Index].RemainingTime -= DeltaSeconds;
		if (ActiveBeams[Index].RemainingTime <= 0.0f)
		{
			if (ActiveBeams[Index].Actor.IsValid())
			{
				ActiveBeams[Index].Actor->Destroy();
			}
			ActiveBeams.RemoveAtSwap(Index);
		}
	}
}

AActor* ASpaceArenaPawn::SpawnRemoteShipActor(bool bIsBot, const FVector& SpawnLocation)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->ConeMesh)
	{
		return nullptr;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	AActor* ShipActor = World->SpawnActor<AActor>(AActor::StaticClass(), SpawnLocation, FRotator::ZeroRotator, Params);
	if (!ShipActor)
	{
		return nullptr;
	}

	USceneComponent* ShipRoot = NewObject<USceneComponent>(ShipActor);
	ShipRoot->SetMobility(EComponentMobility::Movable);
	ShipActor->SetRootComponent(ShipRoot);
	ShipRoot->RegisterComponent();
	ShipActor->SetActorLocation(SpawnLocation);

	const FLinearColor HullColor = bIsBot ? FLinearColor(0.95f, 0.25f, 0.15f) : FLinearColor(0.20f, 0.45f, 1.0f);
	USpaceArenaVisualAssets::CreateColoredMeshComponent(
		ShipActor,
		ShipRoot,
		Assets->ConeMesh,
		HullColor,
		FVector(1.0f, 1.0f, 1.8f),
		FRotator(-90.0f, 0.0f, 0.0f)
	);

	return ShipActor;
}

void ASpaceArenaPawn::ReconcileEntities(float DeltaSeconds)
{
	if (!PopgunClient)
	{
		return;
	}

	const TArray<FPopgunEntity> Entities = PopgunClient->GetEntities();
	TSet<int64> SeenRemoteIds;

	for (const FPopgunEntity& Entity : Entities)
	{
		if (!Entity.bAlive)
		{
			continue;
		}

		if (Entity.bIsOwn)
		{
			if (!bHasLocalPosition)
			{
				SetActorLocation(Entity.PositionCm);
				bHasLocalPosition = true;
			}
			else
			{
				SetActorLocation(FMath::VInterpTo(GetActorLocation(), Entity.PositionCm, DeltaSeconds, 18.0f));
			}
			continue;
		}

		SeenRemoteIds.Add(Entity.Id);
		FRemoteShipState& State = RemoteShips.FindOrAdd(Entity.Id);
		if (!State.Actor.IsValid())
		{
			State.Actor = SpawnRemoteShipActor(Entity.bIsBot, Entity.PositionCm);
			State.LastTargetPos = Entity.PositionCm;
			State.SmoothedVelocity = FVector::ZeroVector;
		}

		if (AActor* RemoteActor = State.Actor.Get())
		{
			const float SafeDt = FMath::Max(DeltaSeconds, 0.001f);
			const FVector InstantVelocity = (Entity.PositionCm - State.LastTargetPos) / SafeDt;
			State.SmoothedVelocity = FMath::VInterpTo(State.SmoothedVelocity, InstantVelocity, DeltaSeconds, 8.0f);
			State.LastTargetPos = Entity.PositionCm;

			const FVector NewPos = FMath::VInterpTo(RemoteActor->GetActorLocation(), Entity.PositionCm, DeltaSeconds, 16.0f);
			RemoteActor->SetActorLocation(NewPos);

			if (State.SmoothedVelocity.Size() > 10.0f)
			{
				const FRotator Facing = FRotationMatrix::MakeFromX(State.SmoothedVelocity.GetSafeNormal()).Rotator();
				RemoteActor->SetActorRotation(FMath::RInterpTo(RemoteActor->GetActorRotation(), Facing, DeltaSeconds, 12.0f));
			}
		}
	}

	TArray<int64> StaleIds;
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		if (!SeenRemoteIds.Contains(Entry.Key))
		{
			StaleIds.Add(Entry.Key);
		}
	}

	for (const int64 StaleId : StaleIds)
	{
		if (FRemoteShipState* State = RemoteShips.Find(StaleId))
		{
			if (State->Actor.IsValid())
			{
				State->Actor->Destroy();
			}
		}
		RemoteShips.Remove(StaleId);
	}
}
