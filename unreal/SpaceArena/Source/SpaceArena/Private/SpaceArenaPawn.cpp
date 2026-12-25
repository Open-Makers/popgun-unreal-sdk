#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/SpringArmComponent.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "InputCoreTypes.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaCli.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaMenu.h"
#include "SpaceArenaVisuals.h"
#include "UnrealClient.h"

namespace
{
	const TCHAR* ConfigSection = TEXT("SpaceArena");

	// Combat & flight tuning matching Godot demo.gd / missile_system.gd
	constexpr float LaserSpeedCm = 72000.0f;       // 720 m/s
	constexpr float LaserLifetimeSec = 0.85f;
	constexpr float LaserFireIntervalSec = 0.14f;
	constexpr float LaserHeatPerShot = 0.11f;
	constexpr float LaserCoolPerSec = 0.38f;
	constexpr float LaserOverheatReset = 0.35f;
	constexpr float LaserConvergenceCm = 50000.0f; // 500 m
	constexpr float LaserHitRadiusCm = 420.0f;

	constexpr float MissileSpeedCm = 42000.0f;     // 420 m/s
	constexpr float MissileLifetimeSec = 5.0f;
	constexpr float MissileLockTimeSec = 1.15f;
	constexpr float MissileLockRangeCm = 50000.0f; // 500 m
	constexpr float MissileLockCos = 0.9510565f;   // cos(18 deg)
	constexpr float MissileCooldownSec = 0.90f;
	constexpr float MissileRegenSec = 8.0f;
	constexpr float MissileDetonateCm = 450.0f;

	constexpr float BotFireRangeCm = 42000.0f;     // 420 m
	constexpr float BotFireConeCos = 0.9271838f;   // cos(22 deg)
	constexpr float OutOfBoundsRadiusCm = 300000.0f; // 3000 m

	void AttachThrusterPlumes(
		AActor* Owner,
		USceneComponent* Parent,
		const TArray<FVector>& ExhaustOffsets,
		const FLinearColor& PlumeColor,
		TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutMats
	)
	{
		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		if (!Owner || !Parent || !Assets || !Assets->ConeMesh)
		{
			return;
		}

		for (const FVector& Offset : ExhaustOffsets)
		{
			UStaticMeshComponent* Plume = NewObject<UStaticMeshComponent>(Owner);
			Plume->SetMobility(EComponentMobility::Movable);
			Plume->SetStaticMesh(Assets->ConeMesh);
			Plume->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Plume->SetCastShadow(false);
			Plume->SetupAttachment(Parent);
			// Cone points along +Z; rotate +90 Pitch so tip points backward along -X exhaust direction
			Plume->SetRelativeLocation(Offset + FVector(-22.0f, 0.0f, 0.0f));
			Plume->SetRelativeRotation(FRotator(-90.0f, 0.0f, 0.0f));
			Plume->SetRelativeScale3D(FVector(0.26f, 0.26f, 0.55f));

			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(Owner, PlumeColor, 1.8f);
			if (Mat)
			{
				Plume->SetMaterial(0, Mat);
				OutMats.Add(Mat);
			}
			Plume->RegisterComponent();
			OutPlumes.Add(Plume);
		}
	}

	float PointToSegmentDistanceCm(const FVector& Point, const FVector& SegStart, const FVector& SegEnd, FVector& OutClosest)
	{
		const FVector AB = SegEnd - SegStart;
		const float LenSq = AB.SizeSquared();
		if (LenSq <= KINDA_SMALL_NUMBER)
		{
			OutClosest = SegStart;
			return FVector::Dist(Point, SegStart);
		}
		const float T = FMath::Clamp(FVector::DotProduct(Point - SegStart, AB) / LenSq, 0.0f, 1.0f);
		OutClosest = SegStart + AB * T;
		return FVector::Dist(Point, OutClosest);
	}
}

ASpaceArenaPawn::ASpaceArenaPawn()
{
	PrimaryActorTick.bCanEverTick = true;
	AutoPossessPlayer = EAutoReceiveInput::Player0;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;

	HullRoot = CreateDefaultSubobject<USceneComponent>(TEXT("HullRoot"));
	HullRoot->SetupAttachment(Root);

	CameraBoom = CreateDefaultSubobject<USpringArmComponent>(TEXT("CameraBoom"));
	CameraBoom->SetupAttachment(Root);
	CameraBoom->TargetArmLength = 580.0f;
	CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 165.0f);
	CameraBoom->bUsePawnControlRotation = false;
	CameraBoom->bDoCollisionTest = false;
	CameraBoom->bEnableCameraLag = true;
	CameraBoom->CameraLagSpeed = 14.0f;

	Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Camera->SetupAttachment(CameraBoom, USpringArmComponent::SocketName);
	Camera->bUsePawnControlRotation = false;
	Camera->FieldOfView = 100.0f;

	PopgunClient = CreateDefaultSubobject<UPopgunClientComponent>(TEXT("PopgunClient"));
}

void ASpaceArenaPawn::LoadUserPreferences()
{
	if (!GConfig)
	{
		return;
	}

	GConfig->GetString(ConfigSection, TEXT("ServerAddress"), ConfiguredServerAddress, GGameUserSettingsIni);
	GConfig->GetString(ConfigSection, TEXT("PilotName"), PilotName, GGameUserSettingsIni);
	GConfig->GetInt(ConfigSection, TEXT("ShipClass"), ShipClassIndex, GGameUserSettingsIni);
	GConfig->GetBool(ConfigSection, TEXT("BotsEnabled"), bBotsEnabled, GGameUserSettingsIni);
	GConfig->GetInt(ConfigSection, TEXT("BotCount"), DesiredBotCount, GGameUserSettingsIni);
	GConfig->GetInt(ConfigSection, TEXT("BotDifficulty"), BotDifficultyIndex, GGameUserSettingsIni);

	ShipClassIndex = FMath::Clamp(ShipClassIndex, 0, 3);
	DesiredBotCount = FMath::Clamp(DesiredBotCount, 0, 24);
	if (bBotsEnabled && DesiredBotCount == 0)
	{
		DesiredBotCount = 4;
	}
	BotDifficultyIndex = FMath::Clamp(BotDifficultyIndex, 0, 2);
}

void ASpaceArenaPawn::SaveUserPreferences() const
{
	if (!GConfig)
	{
		return;
	}

	GConfig->SetString(ConfigSection, TEXT("ServerAddress"), *ConfiguredServerAddress, GGameUserSettingsIni);
	GConfig->SetString(ConfigSection, TEXT("PilotName"), *PilotName, GGameUserSettingsIni);
	GConfig->SetInt(ConfigSection, TEXT("ShipClass"), ShipClassIndex, GGameUserSettingsIni);
	GConfig->SetBool(ConfigSection, TEXT("BotsEnabled"), bBotsEnabled, GGameUserSettingsIni);
	GConfig->SetInt(ConfigSection, TEXT("BotCount"), DesiredBotCount, GGameUserSettingsIni);
	GConfig->SetInt(ConfigSection, TEXT("BotDifficulty"), BotDifficultyIndex, GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);
}

void ASpaceArenaPawn::BeginPlay()
{
	Super::BeginPlay();

	LoadUserPreferences();

	const FSpaceArenaLaunchConfig Config = ParseSpaceArenaCommandLine(FCommandLine::Get());
	if (Config.bHasServerAddressArg)
	{
		ConfiguredServerAddress = Config.ServerAddress;
	}
	if (Config.bHasPlayerNameArg)
	{
		PilotName = Config.PlayerName;
	}
	if (Config.bHasBotsArg)
	{
		bBotsEnabled = Config.InitialBots > 0;
		DesiredBotCount = Config.InitialBots;
	}
	if (Config.bStartInCockpit)
	{
		bCockpitView = true;
	}
	if (!Config.ScreenshotPath.IsEmpty())
	{
		PendingScreenshotPath = Config.ScreenshotPath;
		PendingScreenshotTimer = Config.ScreenshotDelaySec;
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("popgun-cockpit")))
	{
		bCockpitView = true;
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("popgun-telemetry")))
	{
		bShowTelemetry = true;
	}

	if (UWorld* World = GetWorld())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(World))
		{
			Audio->EnsureWorldAudio(World);
		}
	}

	RebuildOwnShipVisual();
	MountMenuWidget();

	if (PopgunClient)
	{
		PopgunClient->ServerAddress = ConfiguredServerAddress;
		PopgunClient->SetRules(TEXT("space"));
		if (!PilotName.IsEmpty())
		{
			PopgunClient->SetPlayerDisplayName(PilotName);
		}
	}

	ApplyCameraMode(0.016f);

	if (Config.bAutoConnect)
	{
		ConnectToServer(ConfiguredServerAddress);
		SetMenuVisible(false);
	}
	else
	{
		SetMenuVisible(true);
	}
}

void ASpaceArenaPawn::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (PopgunClient)
	{
		PopgunClient->Disconnect();
	}
	UnmountMenuWidget();

	for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		if (Entry.Value.Actor.IsValid())
		{
			Entry.Value.Actor->Destroy();
		}
	}
	RemoteShips.Empty();

	for (FLaserBoltState& Bolt : ActiveBolts)
	{
		if (Bolt.Actor.IsValid())
		{
			Bolt.Actor->Destroy();
		}
	}
	ActiveBolts.Empty();

	for (FHomingMissileState& Missile : ActiveMissiles)
	{
		if (Missile.Actor.IsValid())
		{
			Missile.Actor->Destroy();
		}
	}
	ActiveMissiles.Empty();

	for (FSparkParticleState& Spark : ActiveSparks)
	{
		if (Spark.Actor.IsValid())
		{
			Spark.Actor->Destroy();
		}
	}
	ActiveSparks.Empty();

	for (FShockwaveState& Wave : ActiveShockwaves)
	{
		if (Wave.Actor.IsValid())
		{
			Wave.Actor->Destroy();
		}
	}
	ActiveShockwaves.Empty();

	Super::EndPlay(EndPlayReason);
}

void ASpaceArenaPawn::MountMenuWidget()
{
	UWorld* World = GetWorld();
	UGameViewportClient* Viewport = World ? World->GetGameViewport() : nullptr;
	if (!Viewport || MenuWidget.IsValid())
	{
		return;
	}

	MenuWidget = SNew(SSpaceArenaMenu).OwnerPawn(this);
	Viewport->AddViewportWidgetContent(MenuWidget.ToSharedRef(), 100);
}

void ASpaceArenaPawn::UnmountMenuWidget()
{
	if (!MenuWidget.IsValid())
	{
		return;
	}

	if (UWorld* World = GetWorld())
	{
		if (UGameViewportClient* Viewport = World->GetGameViewport())
		{
			Viewport->RemoveViewportWidgetContent(MenuWidget.ToSharedRef());
		}
	}
	MenuWidget.Reset();
}

void ASpaceArenaPawn::SetMenuVisible(bool bVisible)
{
	bMenuVisible = bVisible;
	if (MenuWidget.IsValid())
	{
		MenuWidget->SetVisibility(bMenuVisible ? EVisibility::Visible : EVisibility::Collapsed);
		if (bMenuVisible)
		{
			StaticCastSharedPtr<SSpaceArenaMenu>(MenuWidget)->SyncFromPawn();
			if (UWorld* World = GetWorld())
			{
				if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(World))
				{
					Audio->EnsureWorldAudio(World);
				}
			}
		}
	}

	if (bMenuVisible && PopgunClient)
	{
		PopgunClient->ClearMoveInput();
		PopgunClient->SetFireInput(false);
		PopgunClient->SetMissileInput(false);
		PopgunClient->SetBoostInput(false);
		PopgunClient->SetDriftInput(false);
	}

	ApplyMouseCapture(!bMenuVisible);
}

void ASpaceArenaPawn::SetTelemetryVisible(bool bVisible)
{
	bShowTelemetry = bVisible;
}

void ASpaceArenaPawn::SetPilotName(const FString& InName)
{
	PilotName = InName;
	if (PopgunClient)
	{
		PopgunClient->SetPlayerDisplayName(PilotName);
	}
	SaveUserPreferences();
}

void ASpaceArenaPawn::SetShipClass(int32 InClassIndex)
{
	ShipClassIndex = FMath::Clamp(InClassIndex, 0, 3);
	RebuildOwnShipVisual();
	ApplyCameraMode(0.016f);
	SaveUserPreferences();
}

void ASpaceArenaPawn::SetBotsEnabled(bool bEnabled)
{
	bBotsEnabled = bEnabled;
	ApplyBotSettings();
	SaveUserPreferences();
}

void ASpaceArenaPawn::SetDesiredBotCount(int32 Count)
{
	DesiredBotCount = FMath::Clamp(Count, 0, 24);
	ApplyBotSettings();
	SaveUserPreferences();
}

void ASpaceArenaPawn::SetBotDifficulty(int32 DifficultyIndex)
{
	BotDifficultyIndex = FMath::Clamp(DifficultyIndex, 0, 2);
	ApplyBotSettings();
	SaveUserPreferences();
}

void ASpaceArenaPawn::ApplyBotSettings()
{
	if (!PopgunClient || !PopgunClient->IsConnected())
	{
		return;
	}

	const int32 EffectiveCount = bBotsEnabled ? DesiredBotCount : 0;
	const EPopgunBotDifficulty Diff = (BotDifficultyIndex == 0)
		? EPopgunBotDifficulty::Easy
		: ((BotDifficultyIndex == 2) ? EPopgunBotDifficulty::Hard : EPopgunBotDifficulty::Medium);
	PopgunClient->ConfigureBots(EffectiveCount, Diff);
}

void ASpaceArenaPawn::ConnectToServer(const FString& Address)
{
	const FString Trimmed = Address.TrimStartAndEnd();
	if (!Trimmed.IsEmpty())
	{
		ConfiguredServerAddress = Trimmed;
	}
	SaveUserPreferences();

	if (PopgunClient)
	{
		PopgunClient->ServerAddress = ConfiguredServerAddress;
		if (!PilotName.IsEmpty())
		{
			PopgunClient->SetPlayerDisplayName(PilotName);
		}
		PopgunClient->Connect(ConfiguredServerAddress);
	}
}

void ASpaceArenaPawn::DisconnectFromServer()
{
	if (PopgunClient)
	{
		PopgunClient->Disconnect();
	}
	bHasLocalPosition = false;
	bWasConnected = false;
	LastLocalHp = -1.0f;
	LastLocalShield = -1.0f;
	CruiseThrottle = 0.0f;
	EffectiveThrottle = 0.0f;
	VirtualJoy = FVector2D::ZeroVector;
	LockedTargetId = 0;
	MissileLockProgress = 0.0f;
	bLockAcquiredPlayed = false;
}

bool ASpaceArenaPawn::TryGetRemoteShipVelocity(int64 EntityId, FVector& OutVelCm) const
{
	if (const FRemoteShipState* State = RemoteShips.Find(EntityId))
	{
		OutVelCm = State->SmoothedVelocity;
		return true;
	}
	return false;
}

bool ASpaceArenaPawn::IsRemoteShipFriendly(int64 EntityId) const
{
	if (const FRemoteShipState* State = RemoteShips.Find(EntityId))
	{
		return State->bIsFriendly;
	}
	return false;
}

FString ASpaceArenaPawn::GetRemoteShipDisplayName(int64 EntityId) const
{
	if (const FRemoteShipState* State = RemoteShips.Find(EntityId))
	{
		if (State->bIsBot)
		{
			if (State->bIsFriendly)
			{
				return FString::Printf(TEXT("VANGUARD ALLY #%lld"), EntityId);
			}
			static const TCHAR* SyndicateNames[4] = {
				TEXT("SYNDICATE WASP"),
				TEXT("SYNDICATE RAIDER"),
				TEXT("SYNDICATE SHREDDER"),
				TEXT("SYNDICATE JUGGERNAUT"),
			};
			return SyndicateNames[FMath::Abs(EntityId) % 4];
		}
		return FString::Printf(TEXT("PILOT #%lld"), EntityId);
	}
	return FString::Printf(TEXT("CONTACT #%lld"), EntityId);
}

void ASpaceArenaPawn::RebuildOwnShipVisual()
{
	for (UStaticMeshComponent* Comp : HullMeshes)
	{
		if (Comp)
		{
			Comp->DestroyComponent();
		}
	}
	HullMeshes.Empty();

	for (TWeakObjectPtr<UStaticMeshComponent>& Plume : LocalThrusterPlumes)
	{
		if (Plume.IsValid())
		{
			Plume->DestroyComponent();
		}
	}
	LocalThrusterPlumes.Empty();
	LocalThrusterMats.Empty();

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!Assets || !HullRoot)
	{
		return;
	}

	const uint8 ShipId = static_cast<uint8>(FMath::Clamp(ShipClassIndex, 0, 3));
	const FSpaceShipArchetype Archetype = USpaceArenaVisualAssets::GetShipArchetype(ShipId);
	UStaticMesh* ShipMesh = USpaceArenaVisualAssets::LoadShipStaticMesh(ShipId, false, false, 0);

	const bool bLoadedGlb = (ShipMesh != nullptr && ShipMesh != Assets->ConeMesh);
	if (bLoadedGlb)
	{
		UStaticMeshComponent* MeshComp = NewObject<UStaticMeshComponent>(this);
		MeshComp->SetMobility(EComponentMobility::Movable);
		MeshComp->bDisallowNanite = true;
		MeshComp->SetStaticMesh(ShipMesh);
		MeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		MeshComp->SetupAttachment(HullRoot);
		MeshComp->SetRelativeLocation(FVector::ZeroVector);
		MeshComp->SetRelativeRotation(FRotator::ZeroRotator);
		MeshComp->SetRelativeScale3D(FVector(1.0f, 1.0f, 1.0f));
		MeshComp->RegisterComponent();
		HullMeshes.Add(MeshComp);
	}
	else if (Assets->ConeMesh && Assets->CubeMesh && Assets->CylinderMesh)
	{
		auto AddPart = [this](UStaticMesh* Mesh, const FLinearColor& Color, const FVector& Scale, const FRotator& Rot, const FVector& Loc)
		{
			if (UStaticMeshComponent* Part = USpaceArenaVisualAssets::CreateColoredMeshComponent(this, HullRoot, Mesh, Color, Scale, Rot, Loc))
			{
				HullMeshes.Add(Part);
			}
		};

		const FLinearColor CanopyColor(0.08f, 0.14f, 0.24f);
		const FLinearColor EngineColor(0.20f, 0.94f, 1.0f);
		AddPart(Assets->ConeMesh, Archetype.PrimaryColor, FVector(0.95f, 0.85f, 1.9f), FRotator(-90.0f, 0.0f, 0.0f), FVector(10.0f, 0.0f, 0.0f));
		AddPart(Assets->CubeMesh, Archetype.AccentColor, FVector(0.85f, 2.45f, 0.14f), FRotator::ZeroRotator, FVector(-24.0f, 0.0f, -6.0f));
		if (Assets->SphereMesh)
		{
			AddPart(Assets->SphereMesh, CanopyColor, FVector(0.82f, 0.42f, 0.30f), FRotator::ZeroRotator, FVector(18.0f, 0.0f, 24.0f));
		}
		AddPart(Assets->CylinderMesh, EngineColor, FVector(0.28f, 0.28f, 0.45f), FRotator(-90.0f, 0.0f, 0.0f), FVector(-90.0f, -24.0f, 0.0f));
		AddPart(Assets->CylinderMesh, EngineColor, FVector(0.28f, 0.28f, 0.45f), FRotator(-90.0f, 0.0f, 0.0f), FVector(-90.0f, 24.0f, 0.0f));
	}

	const FLinearColor LocalPlumeColor(0.20f, 0.86f, 1.0f);
	AttachThrusterPlumes(this, HullRoot, Archetype.ExhaustOffsetsUeCm, LocalPlumeColor, LocalThrusterPlumes, LocalThrusterMats);
}

void ASpaceArenaPawn::UpdateLocalThrusterPlumes()
{
	const float Drive = FMath::Clamp(FMath::Max(EffectiveThrottle, 0.0f) + (bBoosting ? 0.55f : 0.0f), 0.08f, 1.55f);
	const float LengthScale = 0.28f + Drive * 0.92f;
	const float RadiusScale = 0.18f + Drive * 0.10f;
	const float GlowIntensity = 1.0f + Drive * 2.2f + (OverdriveTimer > 0.0f ? 1.2f : 0.0f);

	for (const TWeakObjectPtr<UStaticMeshComponent>& WeakPlume : LocalThrusterPlumes)
	{
		if (UStaticMeshComponent* Plume = WeakPlume.Get())
		{
			Plume->SetRelativeScale3D(FVector(RadiusScale, RadiusScale, LengthScale));
		}
	}
	for (const TWeakObjectPtr<UMaterialInstanceDynamic>& WeakMat : LocalThrusterMats)
	{
		if (UMaterialInstanceDynamic* Mat = WeakMat.Get())
		{
			Mat->SetScalarParameterValue(TEXT("Intensity"), GlowIntensity);
		}
	}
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
		VirtualJoy = FVector2D::ZeroVector;
		MouseCaptureWarmupTicks = 3;
		if (UWorld* World = GetWorld())
		{
			if (UGameViewportClient* ViewportClient = World->GetGameViewport())
			{
				if (FViewport* Viewport = ViewportClient->Viewport)
				{
					const FIntPoint Size = Viewport->GetSizeXY();
					if (Size.X > 0 && Size.Y > 0)
					{
						Viewport->SetMouse(Size.X / 2, Size.Y / 2);
					}
				}
			}
		}
		PC->SetInputMode(FInputModeGameOnly());
		PC->bShowMouseCursor = false;
		float FlushX = 0.0f;
		float FlushY = 0.0f;
		PC->GetInputMouseDelta(FlushX, FlushY);
	}
	else
	{
		FInputModeGameAndUI InputMode;
		if (MenuWidget.IsValid())
		{
			InputMode.SetWidgetToFocus(MenuWidget);
		}
		InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		InputMode.SetHideCursorDuringCapture(false);
		PC->SetInputMode(InputMode);
		PC->bShowMouseCursor = true;
	}
}

void ASpaceArenaPawn::ApplyCameraMode(float DeltaSeconds)
{
	if (!CameraBoom || !HullRoot || !Camera)
	{
		return;
	}

	const FQuat BankQuat(FVector::ForwardVector, FMath::DegreesToRadians(VisualBankDeg));
	const FQuat ShipVisualQuat = (ShipQuat * BankQuat).GetNormalized();

	const FVector ShakeOffset(
		FMath::FRandRange(-CameraShake, CameraShake) * 14.0f,
		FMath::FRandRange(-CameraShake, CameraShake) * 26.0f,
		FMath::FRandRange(-CameraShake, CameraShake) * 16.0f
	);

	if (bCockpitView)
	{
		HullRoot->SetVisibility(false, true);
		CameraBoom->bEnableCameraLag = false;
		CameraBoom->TargetArmLength = 0.0f;
		// Pilot eye: LocalPos + Fwd * 40 + Up * 42 + subtle G-force sway
		const FVector SwayOffset(0.0f, -CockpitSwayPx.X * 0.25f, -CockpitSwayPx.Y * 0.20f);
		CameraBoom->SocketOffset = FVector(40.0f, 0.0f, 42.0f) + SwayOffset + ShakeOffset * 0.35f;
		CameraBoom->SetRelativeRotation(ShipVisualQuat);

		const float TargetFov = 96.0f + FMath::Clamp(EffectiveThrottle, 0.0f, 1.0f) * 4.0f + (bBoosting ? 8.0f : 0.0f);
		Camera->SetFieldOfView(FMath::FInterpTo(Camera->FieldOfView, TargetFov, DeltaSeconds, 7.0f));
	}
	else
	{
		HullRoot->SetVisibility(!bLocalDead, true);
		HullRoot->SetRelativeRotation(ShipVisualQuat);
		CameraBoom->bEnableCameraLag = true;
		CameraBoom->CameraLagSpeed = 14.0f;
		const float Pullback = FMath::Clamp(EffectiveThrottle, -0.35f, 1.0f) * 95.0f + (bBoosting ? 75.0f : 0.0f);
		CameraBoom->TargetArmLength = 580.0f + Pullback;
		CameraBoom->SocketOffset = FVector(0.0f, VisualBankDeg * 1.6f, 165.0f) + ShakeOffset;

		const FQuat PartialBankQuat(FVector::ForwardVector, FMath::DegreesToRadians(VisualBankDeg * 0.35f));
		const FQuat DesiredCamQuat = (ShipQuat * PartialBankQuat).GetNormalized();
		const FQuat CurrentCamQuat = CameraBoom->GetRelativeRotation().Quaternion();
		CameraBoom->SetRelativeRotation(FQuat::Slerp(CurrentCamQuat, DesiredCamQuat, FMath::Clamp(DeltaSeconds * 16.0f, 0.0f, 1.0f)));

		const float TargetFov = 100.0f + FMath::Clamp(EffectiveThrottle, 0.0f, 1.0f) * 3.0f + (bBoosting ? 10.0f : 0.0f);
		Camera->SetFieldOfView(FMath::FInterpTo(Camera->FieldOfView, TargetFov, DeltaSeconds, 6.5f));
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

	bBotsEnabled = NextCount > 0;
	DesiredBotCount = NextCount;
	ApplyBotSettings();
	SaveUserPreferences();
}

void ASpaceArenaPawn::CycleTarget(bool bNearestUnderReticle)
{
	if (!PopgunClient)
	{
		return;
	}

	const FVector LocalPos = GetActorLocation();
	const FVector Fwd = ShipQuat.GetForwardVector();
	TArray<int64> HostileIds;
	int64 BestReticleId = 0;
	float BestScore = -FLT_MAX;

	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		if (!State.bWasAlive || State.bIsFriendly || !State.Actor.IsValid())
		{
			continue;
		}
		HostileIds.Add(Entry.Key);
		const FVector ToTarget = State.Actor->GetActorLocation() - LocalPos;
		const float Dist = ToTarget.Size();
		if (Dist > 100.0f)
		{
			const float Dot = FVector::DotProduct(Fwd, ToTarget / Dist);
			const float Score = Dot * 1000.0f - Dist * 0.002f;
			if (Score > BestScore)
			{
				BestScore = Score;
				BestReticleId = Entry.Key;
			}
		}
	}

	if (HostileIds.Num() == 0)
	{
		LockedTargetId = 0;
		return;
	}

	HostileIds.Sort();

	if (bNearestUnderReticle && BestReticleId != 0)
	{
		if (LockedTargetId != BestReticleId)
		{
			LockedTargetId = BestReticleId;
			MissileLockProgress = 0.0f;
			bLockAcquiredPlayed = false;
		}
		return;
	}

	const int32 CurrentIdx = HostileIds.IndexOfByKey(LockedTargetId);
	const int32 NextIdx = (CurrentIdx == INDEX_NONE) ? 0 : ((CurrentIdx + 1) % HostileIds.Num());
	if (LockedTargetId != HostileIds[NextIdx])
	{
		LockedTargetId = HostileIds[NextIdx];
		MissileLockProgress = 0.0f;
		bLockAcquiredPlayed = false;
	}
}

void ASpaceArenaPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	UWorld* World = GetWorld();
	ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	// Decay combat & VFX timers
	LaserFireCooldown = FMath::Max(0.0f, LaserFireCooldown - DeltaSeconds);
	WeaponFlashAlpha = FMath::Max(0.0f, WeaponFlashAlpha - DeltaSeconds * 8.0f);
	HitmarkerAlpha = FMath::Max(0.0f, HitmarkerAlpha - DeltaSeconds * 5.0f);
	DamageFlashAlpha = FMath::Max(0.0f, DamageFlashAlpha - DeltaSeconds * 2.2f);
	ShieldFlashAlpha = FMath::Max(0.0f, ShieldFlashAlpha - DeltaSeconds * 2.6f);
	BeaconHealFlashAlpha = FMath::Max(0.0f, BeaconHealFlashAlpha - DeltaSeconds * 1.8f);
	OverdriveTimer = FMath::Max(0.0f, OverdriveTimer - DeltaSeconds);
	CameraShake = FMath::Max(0.0f, CameraShake - DeltaSeconds * 2.4f);
	MissileCooldown = FMath::Max(0.0f, MissileCooldown - DeltaSeconds);
	MissileWarningTimer = FMath::Max(0.0f, MissileWarningTimer - DeltaSeconds);
	if (bLocalDead)
	{
		RespawnTimer = FMath::Max(0.0f, RespawnTimer - DeltaSeconds);
	}

	// Weapon heat cooling
	WeaponHeat = FMath::Max(0.0f, WeaponHeat - LaserCoolPerSec * DeltaSeconds);
	if (bWeaponOverheated && WeaponHeat <= LaserOverheatReset)
	{
		bWeaponOverheated = false;
	}

	UpdateLaserBolts(DeltaSeconds);
	UpdateHomingMissiles(DeltaSeconds);
	UpdateTransientVfx(DeltaSeconds);

	if (PendingScreenshotTimer >= 0.0f && !PendingScreenshotPath.IsEmpty())
	{
		PendingScreenshotTimer -= DeltaSeconds;
		if (PendingScreenshotTimer <= 0.0f)
		{
			FScreenshotRequest::RequestScreenshot(PendingScreenshotPath, /*bInShowUI=*/true, /*bAddFilenameSuffix=*/false);
			PendingScreenshotPath.Empty();
			PendingScreenshotTimer = -1.0f;
			PendingScreenshotExitTimer = 0.6f;
		}
	}
	else if (PendingScreenshotExitTimer >= 0.0f)
	{
		PendingScreenshotExitTimer -= DeltaSeconds;
		if (PendingScreenshotExitTimer <= 0.0f)
		{
			PendingScreenshotExitTimer = -1.0f;
			DisconnectFromServer();
			FGenericPlatformMisc::RequestExit(false);
		}
	}

	// Detect connect transition -> apply saved bot settings and close menu into flight
	const bool bIsConnected = PopgunClient && PopgunClient->IsConnected();
	if (bIsConnected && !bWasConnected)
	{
		bWasConnected = true;
		ApplyBotSettings();
		if (bMenuVisible)
		{
			SetMenuVisible(false);
		}
	}
	else if (!bIsConnected && bWasConnected)
	{
		bWasConnected = false;
		bHasLocalPosition = false;
		SetMenuVisible(true);
	}

	APlayerController* PC = Cast<APlayerController>(GetController());

	if (bMenuVisible)
	{
		MenuOrbitAngleDeg = FMath::Fmod(MenuOrbitAngleDeg + DeltaSeconds * 11.0f, 360.0f);
		if (CameraBoom)
		{
			CameraBoom->bEnableCameraLag = false;
			CameraBoom->TargetArmLength = 720.0f;
			CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 160.0f);
			CameraBoom->SetRelativeRotation(FRotator(-14.0f, MenuOrbitAngleDeg, 0.0f));
		}
		if (HullRoot)
		{
			HullRoot->SetVisibility(true, true);
			HullRoot->SetRelativeRotation(ShipQuat);
		}
		if (Audio && World)
		{
			Audio->UpdateEngineState(World, DeltaSeconds, 0.0f, 0.0f, false, false);
		}

		ReconcileEntities(DeltaSeconds);
		if (GameMode && Camera)
		{
			GameMode->SyncBackdropToCamera(Camera->GetComponentLocation());
		}
		return;
	}

	bMissileQueuedThisTick = false;

	if (PC)
	{
		if (PC->WasInputKeyJustPressed(EKeys::Escape))
		{
			SetMenuVisible(true);
			ReconcileEntities(DeltaSeconds);
			if (GameMode && Camera)
			{
				GameMode->SyncBackdropToCamera(Camera->GetComponentLocation());
			}
			return;
		}

		if (PC->WasInputKeyJustPressed(EKeys::B))
		{
			CycleBotCount();
		}

		if (PC->WasInputKeyJustPressed(EKeys::V))
		{
			bCockpitView = !bCockpitView;
		}

		if (PC->WasInputKeyJustPressed(EKeys::F3))
		{
			bShowTelemetry = !bShowTelemetry;
		}

		if (PC->WasInputKeyJustPressed(EKeys::T) || PC->WasInputKeyJustPressed(EKeys::Tab))
		{
			CycleTarget(false);
		}

		if (PC->WasInputKeyJustPressed(EKeys::Y))
		{
			CycleTarget(true);
		}

		if (PC->WasInputKeyJustPressed(EKeys::C))
		{
			VirtualJoy = FVector2D::ZeroVector;
		}

		if (PC->WasInputKeyJustPressed(EKeys::X))
		{
			CruiseThrottle = 0.0f;
		}

		if (PC->WasInputKeyJustPressed(EKeys::MouseScrollUp))
		{
			CruiseThrottle = FMath::Clamp(CruiseThrottle + 0.10f, 0.0f, 1.0f);
		}
		if (PC->WasInputKeyJustPressed(EKeys::MouseScrollDown))
		{
			CruiseThrottle = FMath::Clamp(CruiseThrottle - 0.10f, 0.0f, 1.0f);
		}

		// Virtual Joystick mouse steering
		float MouseX = 0.0f;
		float MouseY = 0.0f;
		if (bMouseCaptured && !bLocalDead)
		{
			PC->GetInputMouseDelta(MouseX, MouseY);
			if (MouseCaptureWarmupTicks > 0)
			{
				--MouseCaptureWarmupTicks;
				MouseX = 0.0f;
				MouseY = 0.0f;
			}
			else
			{
				MouseX = FMath::Clamp(MouseX, -45.0f, 45.0f);
				MouseY = FMath::Clamp(MouseY, -45.0f, 45.0f);
			}
			const float VJoySensitivity = 0.036f;
			VirtualJoy.X += MouseX * VJoySensitivity;
			VirtualJoy.Y += MouseY * VJoySensitivity;

			const float Len = VirtualJoy.Size();
			if (Len > 1.0f)
			{
				VirtualJoy /= Len;
			}

			// Gentle auto-centering when mouse is stationary
			if (FMath::Abs(MouseX) < 0.01f && FMath::Abs(MouseY) < 0.01f && Len > 0.001f)
			{
				const float DecayRate = (Len < 0.25f) ? 1.20f : 0.35f;
				const float NewLen = FMath::Max(0.0f, Len - DecayRate * DeltaSeconds);
				VirtualJoy *= (NewLen / Len);
			}
		}

		// Apply deadzone and 6-DoF quaternion rotation
		FVector2D EffectiveJoy = FVector2D::ZeroVector;
		const float JoyLen = VirtualJoy.Size();
		if (JoyLen > 0.06f)
		{
			const float Rescaled = (JoyLen - 0.06f) / 0.94f;
			EffectiveJoy = (VirtualJoy / JoyLen) * Rescaled;
		}

		const float PitchRateDeg = 85.0f * EffectiveJoy.Y;
		const float YawRateDeg = 78.0f * EffectiveJoy.X;

		float ManualRollInput = 0.0f;
		if (PC->IsInputKeyDown(EKeys::Q))
		{
			ManualRollInput -= 1.0f;
		}
		if (PC->IsInputKeyDown(EKeys::E))
		{
			ManualRollInput += 1.0f;
		}

		const float RollRateDeg = ManualRollInput * 120.0f;
		const FQuat LocalYaw(FVector::UpVector, FMath::DegreesToRadians(YawRateDeg * DeltaSeconds));
		const FQuat LocalPitch(FVector::RightVector, FMath::DegreesToRadians(-PitchRateDeg * DeltaSeconds));
		const FQuat LocalRoll(FVector::ForwardVector, FMath::DegreesToRadians(RollRateDeg * DeltaSeconds));
		ShipQuat = (ShipQuat * LocalYaw * LocalPitch * LocalRoll).GetNormalized();

		// Smooth bank-into-turn when not manually rolling
		const float TargetBankDeg = (FMath::Abs(ManualRollInput) > 0.01f) ? 0.0f : (EffectiveJoy.X * 36.0f);
		VisualBankDeg = FMath::FInterpTo(VisualBankDeg, TargetBankDeg, DeltaSeconds, 6.5f);

		// Subtle cockpit inertia sway (±14 px at 1080p)
		const FVector2D TargetSway(-EffectiveJoy.X * 14.0f, EffectiveJoy.Y * 10.0f);
		CockpitSwayPx = FMath::Vector2DInterpTo(CockpitSwayPx, TargetSway, DeltaSeconds, 8.0f);

		// Cruise throttle & strafe
		const bool bHoldingW = PC->IsInputKeyDown(EKeys::W);
		const bool bHoldingS = PC->IsInputKeyDown(EKeys::S);
		if (bHoldingW)
		{
			CruiseThrottle = FMath::Clamp(CruiseThrottle + 0.60f * DeltaSeconds, 0.0f, 1.0f);
		}
		else if (bHoldingS)
		{
			CruiseThrottle = FMath::Clamp(CruiseThrottle - 0.85f * DeltaSeconds, 0.0f, 1.0f);
		}

		float ForwardCmd = CruiseThrottle;
		if (bHoldingW)
		{
			ForwardCmd = FMath::Max(CruiseThrottle, 1.0f);
		}
		else if (bHoldingS && CruiseThrottle <= 0.01f)
		{
			ForwardCmd = -0.60f;
		}

		float RightCmd = 0.0f;
		if (PC->IsInputKeyDown(EKeys::D))
		{
			RightCmd += 1.0f;
		}
		if (PC->IsInputKeyDown(EKeys::A))
		{
			RightCmd -= 1.0f;
		}

		float UpCmd = 0.0f;
		if (PC->IsInputKeyDown(EKeys::SpaceBar))
		{
			UpCmd += 1.0f;
		}
		if (PC->IsInputKeyDown(EKeys::LeftControl))
		{
			UpCmd -= 1.0f;
		}

		bBoosting = !bLocalDead && PC->IsInputKeyDown(EKeys::LeftShift);
		EffectiveThrottle = FMath::FInterpTo(EffectiveThrottle, ForwardCmd, DeltaSeconds, 7.0f);

		if (PopgunClient && !bLocalDead)
		{
			const FVector LocalMove(ForwardCmd, RightCmd, UpCmd);
			if (!LocalMove.IsNearlyZero(0.01f))
			{
				const FVector WorldDir = ShipQuat.RotateVector(LocalMove.GetClampedToMaxSize(1.0f));
				PopgunClient->SetSpaceMoveWorld(WorldDir);
			}
			else
			{
				PopgunClient->ClearMoveInput();
			}

			const bool bFire = (bMouseCaptured && PC->IsInputKeyDown(EKeys::LeftMouseButton)) || PC->IsInputKeyDown(EKeys::F);
			const bool bMissilePressed =
				(bMouseCaptured && PC->WasInputKeyJustPressed(EKeys::RightMouseButton)) ||
				PC->WasInputKeyJustPressed(EKeys::G);
			const bool bDrift = PC->IsInputKeyDown(EKeys::LeftAlt);

			if (bMissilePressed)
			{
				TryFireHomingMissile();
			}

			PopgunClient->SetFireInput(bFire && !bWeaponOverheated);
			PopgunClient->SetMissileInput(bMissileQueuedThisTick);
			PopgunClient->SetBoostInput(bBoosting || OverdriveTimer > 0.0f);
			PopgunClient->SetDriftInput(bDrift);

			if (bFire && !bWeaponOverheated && LaserFireCooldown <= 0.0f)
			{
				FirePlayerLaserVolley();
			}
		}
	}

	// Interactive arena gates & repair beacons
	if (GameMode && !bLocalDead && bHasLocalPosition)
	{
		FVector GateImpulse = FVector::ZeroVector;
		if (GameMode->CheckGateBoost(GetActorLocation(), GateImpulse))
		{
			OverdriveTimer = 4.0f;
			CameraShake = FMath::Max(CameraShake, 0.35f);
			if (Audio)
			{
				Audio->PlayGateBoost(World);
			}
		}
		if (GameMode->CheckBeaconHeal(GetActorLocation()))
		{
			BeaconHealFlashAlpha = 1.0f;
			if (Audio)
			{
				Audio->PlayBeaconHeal(World);
			}
		}
	}

	ReconcileEntities(DeltaSeconds);
	UpdateLocalThrusterPlumes();
	UpdateMissileLockAndRack(DeltaSeconds);
	StepBotVisualFire(DeltaSeconds);
	ApplyCameraMode(DeltaSeconds);

	// Out-of-bounds check
	bOutOfBounds = bHasLocalPosition && (GetActorLocation().Size() > OutOfBoundsRadiusCm);

	// Continuous engine audio
	if (Audio && World)
	{
		const float SpeedRatio = FMath::Clamp(LocalVelocityCm.Size() / 16000.0f, 0.0f, 1.0f);
		Audio->UpdateEngineState(World, DeltaSeconds, FMath::Abs(EffectiveThrottle), SpeedRatio, bBoosting || OverdriveTimer > 0.0f, !bLocalDead && bIsConnected);
	}

	// Sync celestial backdrop to camera
	if (GameMode && Camera)
	{
		GameMode->SyncBackdropToCamera(Camera->GetComponentLocation());
	}
}

void ASpaceArenaPawn::FirePlayerLaserVolley()
{
	const float Interval = (OverdriveTimer > 0.0f) ? (LaserFireIntervalSec * 0.55f) : LaserFireIntervalSec;
	LaserFireCooldown = Interval;
	WeaponFlashAlpha = 1.0f;
	WeaponHeat = FMath::Clamp(WeaponHeat + LaserHeatPerShot, 0.0f, 1.0f);
	if (WeaponHeat >= 1.0f)
	{
		bWeaponOverheated = true;
	}

	const FQuat BankQuat(FVector::ForwardVector, FMath::DegreesToRadians(VisualBankDeg));
	const FQuat HullQuat = (ShipQuat * BankQuat).GetNormalized();
	const FVector Fwd = ShipQuat.GetForwardVector();
	const FVector Right = ShipQuat.GetRightVector();
	const FVector Up = ShipQuat.GetUpVector();
	const FVector MuzzleRight = HullQuat.GetRightVector();
	const FVector MuzzleUp = HullQuat.GetUpVector();

	// Slight Freelancer-style gimbal assist toward VJoy cursor
	const FVector AimDir = (Fwd + Right * (VirtualJoy.X * 0.14f) + Up * (VirtualJoy.Y * 0.11f)).GetSafeNormal();
	const FVector LocalPos = GetActorLocation();
	const FVector ConvergencePoint = LocalPos + AimDir * LaserConvergenceCm;

	const FLinearColor BoltColor = (OverdriveTimer > 0.0f)
		? FLinearColor(1.0f, 0.88f, 0.25f)
		: FLinearColor(0.20f, 0.96f, 0.78f);

	const float ForwardSpeed = FMath::Max(0.0f, FVector::DotProduct(LocalVelocityCm, AimDir));
	const float WingOffsetCm = 150.0f;
	const float Sides[2] = { -WingOffsetCm, WingOffsetCm };

	for (const float Side : Sides)
	{
		const FVector MuzzlePos = LocalPos + MuzzleRight * Side + Fwd * 95.0f - MuzzleUp * 12.0f;
		const FVector BoltDir = (ConvergencePoint - MuzzlePos).GetSafeNormal();
		SpawnLaserBolt(MuzzlePos, BoltDir * (LaserSpeedCm + ForwardSpeed), LocalEntityId, BoltColor, true);
	}

	if (UWorld* World = GetWorld())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(World))
		{
			Audio->PlayPlayerLaser(World, static_cast<uint8>(ShipClassIndex));
		}
	}
	CameraShake = FMath::Min(0.20f, CameraShake + 0.03f);
}

void ASpaceArenaPawn::SpawnLaserBolt(
	const FVector& OriginCm,
	const FVector& VelocityCm,
	int64 OwnerEntityId,
	const FLinearColor& Color,
	bool bFromPlayer
)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->CylinderMesh)
	{
		return;
	}

	const FVector Dir = VelocityCm.GetSafeNormal();
	const FQuat DirQuat = FRotationMatrix::MakeFromX(Dir.IsNearlyZero() ? FVector::ForwardVector : Dir).ToQuat();
	const FQuat MeshQuat = DirQuat * FQuat(FRotator(-90.0f, 0.0f, 0.0f));

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* BoltActor = World->SpawnActor<AActor>(AActor::StaticClass(), OriginCm, MeshQuat.Rotator(), Params);
	if (!BoltActor)
	{
		return;
	}

	UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(BoltActor);
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetStaticMesh(Assets->CylinderMesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCastShadow(false);
	// Cylinder default size is 100cm dia x 100cm height; scale to ~9cm radius x 360cm length
	const float RadiusScale = bFromPlayer ? 0.16f : 0.22f;
	Comp->SetRelativeScale3D(FVector(RadiusScale, RadiusScale, 3.60f));
	if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(BoltActor, Color, bFromPlayer ? 3.2f : 3.6f))
	{
		Comp->SetMaterial(0, Mat);
	}
	BoltActor->SetRootComponent(Comp);
	Comp->RegisterComponent();
	BoltActor->SetActorLocationAndRotation(OriginCm, MeshQuat);

	FLaserBoltState Bolt;
	Bolt.Actor = BoltActor;
	Bolt.PositionCm = OriginCm;
	Bolt.VelocityCm = VelocityCm;
	Bolt.Color = Color;
	Bolt.OwnerEntityId = OwnerEntityId;
	Bolt.bFromPlayer = bFromPlayer;
	Bolt.RemainingTime = LaserLifetimeSec;
	ActiveBolts.Add(Bolt);
}

void ASpaceArenaPawn::UpdateLaserBolts(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	const FVector LocalPos = GetActorLocation();

	for (int32 Index = ActiveBolts.Num() - 1; Index >= 0; --Index)
	{
		FLaserBoltState& Bolt = ActiveBolts[Index];
		Bolt.RemainingTime -= DeltaSeconds;
		const FVector PrevPos = Bolt.PositionCm;
		FVector NextPos = PrevPos + Bolt.VelocityCm * DeltaSeconds;

		bool bHit = false;
		FVector ObstacleHit = FVector::ZeroVector;
		if (GameMode && GameMode->RaycastObstacle(PrevPos, NextPos, ObstacleHit))
		{
			NextPos = ObstacleHit;
			bHit = true;
			SpawnHitSparks(ObstacleHit, Bolt.Color, 6);
		}

		if (!bHit)
		{
			// Check hit against remote ships
			for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
			{
				if (Entry.Key == Bolt.OwnerEntityId || !Entry.Value.bWasAlive || !Entry.Value.Actor.IsValid())
				{
					continue;
				}
				const FVector TargetPos = Entry.Value.Actor->GetActorLocation();
				FVector Closest = FVector::ZeroVector;
				if (PointToSegmentDistanceCm(TargetPos, PrevPos, NextPos, Closest) <= LaserHitRadiusCm)
				{
					bHit = true;
					SpawnHitSparks(Closest, Bolt.Color, 9);
					if (Bolt.bFromPlayer)
					{
						HitmarkerAlpha = 1.0f;
						Entry.Value.bHitByPlayer = true;
					}
					break;
				}
			}

			// Check hit against local player ship (bot bolts)
			if (!bHit && !Bolt.bFromPlayer && !bLocalDead && bHasLocalPosition && Bolt.OwnerEntityId != LocalEntityId)
			{
				FVector Closest = FVector::ZeroVector;
				if (PointToSegmentDistanceCm(LocalPos, PrevPos, NextPos, Closest) <= 320.0f)
				{
					bHit = true;
					SpawnHitSparks(Closest, Bolt.Color, 8);
				}
			}
		}

		Bolt.PositionCm = NextPos;
		if (Bolt.Actor.IsValid())
		{
			Bolt.Actor->SetActorLocation(NextPos);
		}

		if (bHit || Bolt.RemainingTime <= 0.0f)
		{
			if (Bolt.Actor.IsValid())
			{
				Bolt.Actor->Destroy();
			}
			ActiveBolts.RemoveAtSwap(Index);
		}
	}
}

void ASpaceArenaPawn::StepBotVisualFire(float DeltaSeconds)
{
	if (!bHasLocalPosition || bLocalDead)
	{
		return;
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const FVector LocalPos = GetActorLocation();

	for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		FRemoteShipState& Bot = Entry.Value;
		if (!Bot.bWasAlive || !Bot.Actor.IsValid())
		{
			continue;
		}

		Bot.NextBotFireTime -= DeltaSeconds;
		if (Bot.NextBotFireTime > 0.0f)
		{
			continue;
		}

		const FVector BotPos = Bot.Actor->GetActorLocation();
		const FVector BotFwd = Bot.SmoothedQuat.GetForwardVector();

		// Find an opposing target within 420m inside a 22-degree forward cone
		FVector TargetPos = FVector::ZeroVector;
		bool bFoundTarget = false;

		if (!Bot.bIsFriendly)
		{
			const FVector ToLocal = LocalPos - BotPos;
			const float Dist = ToLocal.Size();
			if (Dist > 800.0f && Dist <= BotFireRangeCm)
			{
				if (FVector::DotProduct(BotFwd, ToLocal / Dist) >= BotFireConeCos)
				{
					TargetPos = LocalPos + LocalVelocityCm * (Dist / LaserSpeedCm);
					bFoundTarget = true;
				}
			}
		}

		if (!bFoundTarget)
		{
			for (const TPair<int64, FRemoteShipState>& Other : RemoteShips)
			{
				if (Other.Key == Entry.Key || !Other.Value.bWasAlive || !Other.Value.Actor.IsValid())
				{
					continue;
				}
				if (Other.Value.bIsFriendly == Bot.bIsFriendly)
				{
					continue;
				}
				const FVector OtherPos = Other.Value.Actor->GetActorLocation();
				const FVector ToOther = OtherPos - BotPos;
				const float Dist = ToOther.Size();
				if (Dist > 800.0f && Dist <= BotFireRangeCm && FVector::DotProduct(BotFwd, ToOther / Dist) >= BotFireConeCos)
				{
					TargetPos = OtherPos + Other.Value.SmoothedVelocity * (Dist / LaserSpeedCm);
					bFoundTarget = true;
					break;
				}
			}
		}

		if (!bFoundTarget)
		{
			Bot.NextBotFireTime = 0.18f;
			continue;
		}

		Bot.NextBotFireTime = FMath::FRandRange(0.26f, 0.42f);

		FVector AimDir = (TargetPos - BotPos).GetSafeNormal();
		AimDir = (AimDir + FVector(
			FMath::FRandRange(-0.035f, 0.035f),
			FMath::FRandRange(-0.035f, 0.035f),
			FMath::FRandRange(-0.035f, 0.035f)
		)).GetSafeNormal();

		const FVector BotRight = Bot.SmoothedQuat.GetRightVector();
		const FLinearColor BoltColor = Bot.bIsFriendly
			? FLinearColor(0.20f, 1.0f, 0.55f)
			: FLinearColor(1.0f, 0.22f, 0.36f);

		const float Sides[2] = { -110.0f, 110.0f };
		for (const float Side : Sides)
		{
			SpawnLaserBolt(BotPos + AimDir * 160.0f + BotRight * Side, AimDir * (LaserSpeedCm * 0.85f), Entry.Key, BoltColor, false);
		}

		if (Audio)
		{
			Audio->PlayRemoteLaser3D(World, BotPos);
		}
	}
}

void ASpaceArenaPawn::UpdateMissileLockAndRack(float DeltaSeconds)
{
	// Regenerate missile rack (8s per round up to 4)
	if (MissileAmmo < MaxMissiles)
	{
		MissileRegenTimer += DeltaSeconds;
		MissileRegenProgress = FMath::Clamp(MissileRegenTimer / MissileRegenSec, 0.0f, 1.0f);
		if (MissileRegenTimer >= MissileRegenSec)
		{
			MissileRegenTimer = 0.0f;
			MissileRegenProgress = 0.0f;
			MissileAmmo = FMath::Min(MaxMissiles, MissileAmmo + 1);
		}
	}
	else
	{
		MissileRegenTimer = 0.0f;
		MissileRegenProgress = 0.0f;
	}

	// Ensure locked target is still alive & hostile; otherwise auto-select nearest hostile
	const FRemoteShipState* TargetState = RemoteShips.Find(LockedTargetId);
	if (!TargetState || !TargetState->bWasAlive || TargetState->bIsFriendly || !TargetState->Actor.IsValid())
	{
		LockedTargetId = 0;
		MissileLockProgress = 0.0f;
		bLockAcquiredPlayed = false;

		const FVector LocalPos = GetActorLocation();
		float BestDistSq = FLT_MAX;
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (!Entry.Value.bWasAlive || Entry.Value.bIsFriendly || !Entry.Value.Actor.IsValid())
			{
				continue;
			}
			const float DistSq = FVector::DistSquared(LocalPos, Entry.Value.Actor->GetActorLocation());
			if (DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				LockedTargetId = Entry.Key;
			}
		}
		TargetState = RemoteShips.Find(LockedTargetId);
	}

	UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	bool bCanAcquire = false;
	if (!bLocalDead && bHasLocalPosition && TargetState && TargetState->bWasAlive && TargetState->Actor.IsValid())
	{
		const FVector LocalPos = GetActorLocation();
		const FVector TargetPos = TargetState->Actor->GetActorLocation();
		const FVector ToTarget = TargetPos - LocalPos;
		const float Dist = ToTarget.Size();
		if (Dist > 400.0f && Dist <= MissileLockRangeCm)
		{
			const float Dot = FVector::DotProduct(ShipQuat.GetForwardVector(), ToTarget / Dist);
			if (Dot >= MissileLockCos)
			{
				FVector DummyHit = FVector::ZeroVector;
				const bool bBlocked = GameMode && GameMode->RaycastObstacle(LocalPos, TargetPos, DummyHit);
				bCanAcquire = !bBlocked;
			}
		}
	}

	if (bCanAcquire)
	{
		const float PrevProgress = MissileLockProgress;
		MissileLockProgress = FMath::Clamp(MissileLockProgress + DeltaSeconds / MissileLockTimeSec, 0.0f, 1.0f);

		if (MissileLockProgress < 1.0f)
		{
			LockBeepTimer -= DeltaSeconds;
			if (LockBeepTimer <= 0.0f)
			{
				LockBeepTimer = 0.28f;
				if (Audio)
				{
					Audio->PlayLockBeep(World, MissileLockProgress);
				}
			}
		}
		else if (!bLockAcquiredPlayed && PrevProgress < 1.0f)
		{
			bLockAcquiredPlayed = true;
			if (Audio)
			{
				Audio->PlayLockAcquired(World);
			}
		}
	}
	else
	{
		MissileLockProgress = FMath::Max(0.0f, MissileLockProgress - 1.6f * DeltaSeconds);
		if (MissileLockProgress < 0.99f)
		{
			bLockAcquiredPlayed = false;
		}
		LockBeepTimer = 0.0f;
	}
}

void ASpaceArenaPawn::TryFireHomingMissile()
{
	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	if (MissileAmmo <= 0)
	{
		MissileWarningText = TEXT("MISSILES REARMING");
		MissileWarningTimer = 1.2f;
		if (Audio)
		{
			Audio->PlayLockDenied(World);
		}
		return;
	}

	if (MissileCooldown > 0.0f || MissileLockProgress < 1.0f || LockedTargetId == 0)
	{
		MissileWarningText = (MissileCooldown > 0.0f) ? TEXT("CYCLING TUBE") : TEXT("NO MISSILE LOCK");
		MissileWarningTimer = 1.2f;
		if (Audio)
		{
			Audio->PlayLockDenied(World);
		}
		return;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->ConeMesh)
	{
		return;
	}

	MissileAmmo = FMath::Max(0, MissileAmmo - 1);
	MissileCooldown = MissileCooldownSec;
	bMissileQueuedThisTick = true;

	const FVector Fwd = ShipQuat.GetForwardVector();
	const FVector Up = ShipQuat.GetUpVector();
	const FVector SpawnPos = GetActorLocation() + Fwd * 160.0f - Up * 35.0f;
	const FVector InitVel = Fwd * MissileSpeedCm;
	const FQuat DirQuat = FRotationMatrix::MakeFromX(Fwd).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f));

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* MissileActor = World->SpawnActor<AActor>(AActor::StaticClass(), SpawnPos, DirQuat.Rotator(), Params);
	if (MissileActor)
	{
		UStaticMeshComponent* Body = NewObject<UStaticMeshComponent>(MissileActor);
		Body->SetMobility(EComponentMobility::Movable);
		Body->SetStaticMesh(Assets->ConeMesh);
		Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Body->SetCastShadow(false);
		Body->SetRelativeScale3D(FVector(0.32f, 0.32f, 1.35f));
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(MissileActor, FLinearColor(1.0f, 0.62f, 0.16f), 3.4f))
		{
			Body->SetMaterial(0, Mat);
		}
		MissileActor->SetRootComponent(Body);
		Body->RegisterComponent();
		MissileActor->SetActorLocationAndRotation(SpawnPos, DirQuat);

		FHomingMissileState State;
		State.Actor = MissileActor;
		State.PositionCm = SpawnPos;
		State.VelocityCm = InitVel;
		State.TargetEntityId = LockedTargetId;
		State.RemainingTime = MissileLifetimeSec;
		ActiveMissiles.Add(State);
	}

	if (Audio)
	{
		Audio->PlayMissileLaunch(World);
	}
	CameraShake = FMath::Min(0.45f, CameraShake + 0.16f);
}

void ASpaceArenaPawn::UpdateHomingMissiles(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	for (int32 Index = ActiveMissiles.Num() - 1; Index >= 0; --Index)
	{
		FHomingMissileState& Missile = ActiveMissiles[Index];
		Missile.RemainingTime -= DeltaSeconds;

		// Proportional navigation steering toward target
		if (FRemoteShipState* Target = RemoteShips.Find(Missile.TargetEntityId))
		{
			if (Target->bWasAlive && Target->Actor.IsValid())
			{
				const FVector TargetPos = Target->Actor->GetActorLocation();
				const FVector RelPos = TargetPos - Missile.PositionCm;
				const float Dist = RelPos.Size();
				const float TimeToGo = Dist / MissileSpeedCm;
				const FVector InterceptPos = TargetPos + Target->SmoothedVelocity * FMath::Clamp(TimeToGo, 0.0f, 1.2f);
				const FVector DesiredDir = (InterceptPos - Missile.PositionCm).GetSafeNormal();
				const FVector CurrentDir = Missile.VelocityCm.GetSafeNormal();
				const FVector SteeredDir = FMath::VInterpNormalRotationTo(CurrentDir, DesiredDir, DeltaSeconds, 210.0f);
				Missile.VelocityCm = SteeredDir * MissileSpeedCm;
			}
		}

		const FVector PrevPos = Missile.PositionCm;
		FVector NextPos = PrevPos + Missile.VelocityCm * DeltaSeconds;
		bool bDetonate = false;

		FVector ObstacleHit = FVector::ZeroVector;
		if (GameMode && GameMode->RaycastObstacle(PrevPos, NextPos, ObstacleHit))
		{
			NextPos = ObstacleHit;
			bDetonate = true;
		}

		if (!bDetonate)
		{
			for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
			{
				if (!Entry.Value.bWasAlive || !Entry.Value.Actor.IsValid())
				{
					continue;
				}
				const FVector TargetPos = Entry.Value.Actor->GetActorLocation();
				FVector Closest = FVector::ZeroVector;
				if (PointToSegmentDistanceCm(TargetPos, PrevPos, NextPos, Closest) <= MissileDetonateCm)
				{
					NextPos = Closest;
					bDetonate = true;
					HitmarkerAlpha = 1.0f;
					Entry.Value.bHitByPlayer = true;
					break;
				}
			}
		}

		Missile.PositionCm = NextPos;
		if (Missile.Actor.IsValid())
		{
			const FQuat DirQuat = FRotationMatrix::MakeFromX(Missile.VelocityCm.GetSafeNormal()).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f));
			Missile.Actor->SetActorLocationAndRotation(NextPos, DirQuat);
		}

		// Spawn glowing plume/smoke trail puffs
		Missile.TrailAccum += DeltaSeconds;
		if (Missile.TrailAccum >= 0.032f && !bDetonate)
		{
			Missile.TrailAccum = 0.0f;
			SpawnTrailPuff(PrevPos, FLinearColor(1.0f, 0.68f, 0.25f), 0.36f, 0.32f);
		}

		if (bDetonate || Missile.RemainingTime <= 0.0f)
		{
			SpawnExplosionVfx(NextPos, FLinearColor(1.0f, 0.55f, 0.16f));
			if (Audio)
			{
				Audio->PlayExplosion3D(World, NextPos, false);
			}
			if (Missile.Actor.IsValid())
			{
				Missile.Actor->Destroy();
			}
			ActiveMissiles.RemoveAtSwap(Index);
		}
	}
}

void ASpaceArenaPawn::SpawnHitSparks(const FVector& LocationCm, const FLinearColor& Color, int32 Count)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->SphereMesh)
	{
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	for (int32 i = 0; i < Count; ++i)
	{
		AActor* SparkActor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationCm, FRotator::ZeroRotator, Params);
		if (!SparkActor)
		{
			continue;
		}
		UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(SparkActor);
		Comp->SetMobility(EComponentMobility::Movable);
		Comp->SetStaticMesh(Assets->SphereMesh);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetCastShadow(false);
		const float InitScale = FMath::FRandRange(0.18f, 0.32f);
		Comp->SetRelativeScale3D(FVector(InitScale));
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(SparkActor, Color, 2.8f))
		{
			Comp->SetMaterial(0, Mat);
		}
		SparkActor->SetRootComponent(Comp);
		Comp->RegisterComponent();
		SparkActor->SetActorLocation(LocationCm);

		FSparkParticleState Spark;
		Spark.Actor = SparkActor;
		Spark.PositionCm = LocationCm;
		Spark.VelocityCm = FMath::VRand() * FMath::FRandRange(900.0f, 2400.0f);
		Spark.InitialScale = InitScale;
		Spark.Lifetime = FMath::FRandRange(0.22f, 0.38f);
		ActiveSparks.Add(Spark);
	}
}

void ASpaceArenaPawn::SpawnTrailPuff(const FVector& LocationCm, const FLinearColor& Color, float Scale, float Lifetime)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->SphereMesh)
	{
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* PuffActor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationCm, FRotator::ZeroRotator, Params);
	if (!PuffActor)
	{
		return;
	}

	UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(PuffActor);
	Comp->SetMobility(EComponentMobility::Movable);
	Comp->SetStaticMesh(Assets->SphereMesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCastShadow(false);
	Comp->SetRelativeScale3D(FVector(Scale));
	if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(PuffActor, Color, 1.9f))
	{
		Comp->SetMaterial(0, Mat);
	}
	PuffActor->SetRootComponent(Comp);
	Comp->RegisterComponent();
	PuffActor->SetActorLocation(LocationCm);

	FSparkParticleState Puff;
	Puff.Actor = PuffActor;
	Puff.PositionCm = LocationCm;
	Puff.VelocityCm = FMath::VRand() * 140.0f;
	Puff.InitialScale = Scale;
	Puff.Lifetime = Lifetime;
	ActiveSparks.Add(Puff);
}

void ASpaceArenaPawn::SpawnExplosionVfx(const FVector& LocationCm, const FLinearColor& CoreColor)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets)
	{
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	// 1) Bright fireball core sphere
	if (Assets->SphereMesh)
	{
		AActor* CoreActor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationCm, FRotator::ZeroRotator, Params);
		if (CoreActor)
		{
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(CoreActor);
			Comp->SetMobility(EComponentMobility::Movable);
			Comp->SetStaticMesh(Assets->SphereMesh);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			Comp->SetRelativeScale3D(FVector(3.8f));
			if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(CoreActor, FLinearColor(1.0f, 0.86f, 0.45f), 4.0f))
			{
				Comp->SetMaterial(0, Mat);
			}
			CoreActor->SetRootComponent(Comp);
			Comp->RegisterComponent();
			CoreActor->SetActorLocation(LocationCm);

			FSparkParticleState Core;
			Core.Actor = CoreActor;
			Core.PositionCm = LocationCm;
			Core.VelocityCm = FVector::ZeroVector;
			Core.InitialScale = 4.2f;
			Core.Lifetime = 0.50f;
			ActiveSparks.Add(Core);
		}
	}

	// 2) Expanding hollow shockwave ring
	if (Assets->PlaneMesh)
	{
		const FRotator RingRot = Camera ? (Camera->GetComponentLocation() - LocationCm).Rotation() + FRotator(90.0f, 0.0f, 0.0f) : FRotator::ZeroRotator;
		AActor* RingActor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationCm, RingRot, Params);
		if (RingActor)
		{
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(RingActor);
			Comp->SetMobility(EComponentMobility::Movable);
			Comp->SetStaticMesh(Assets->PlaneMesh);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			Comp->SetRelativeScale3D(FVector(2.0f));
			UMaterialInstanceDynamic* RingMat = USpaceArenaVisualAssets::CreateHollowRingMaterial(
				RingActor, CoreColor, 3.6f, 0.92f, 0.34f, 0.49f, 0.0f, 0.0f, 0.04f
			);
			if (RingMat)
			{
				Comp->SetMaterial(0, RingMat);
			}
			RingActor->SetRootComponent(Comp);
			Comp->RegisterComponent();
			RingActor->SetActorLocationAndRotation(LocationCm, RingRot);

			FShockwaveState Wave;
			Wave.Actor = RingActor;
			Wave.Material = RingMat;
			Wave.Lifetime = 0.70f;
			Wave.MaxScale = 26.0f;
			ActiveShockwaves.Add(Wave);
		}
	}

	// 3) 12 radial glowing ember streaks over 0.85s
	if (Assets->SphereMesh)
	{
		for (int32 i = 0; i < 12; ++i)
		{
			AActor* EmberActor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationCm, FRotator::ZeroRotator, Params);
			if (!EmberActor)
			{
				continue;
			}
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(EmberActor);
			Comp->SetMobility(EComponentMobility::Movable);
			Comp->SetStaticMesh(Assets->SphereMesh);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			const float InitScale = FMath::FRandRange(0.45f, 0.85f);
			Comp->SetRelativeScale3D(FVector(InitScale));
			if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(EmberActor, CoreColor, 3.2f))
			{
				Comp->SetMaterial(0, Mat);
			}
			EmberActor->SetRootComponent(Comp);
			Comp->RegisterComponent();
			EmberActor->SetActorLocation(LocationCm);

			FSparkParticleState Ember;
			Ember.Actor = EmberActor;
			Ember.PositionCm = LocationCm;
			Ember.VelocityCm = FMath::VRand() * FMath::FRandRange(1200.0f, 3400.0f);
			Ember.InitialScale = InitScale;
			Ember.Lifetime = FMath::FRandRange(0.55f, 0.85f);
			ActiveSparks.Add(Ember);
		}
	}
}

void ASpaceArenaPawn::UpdateTransientVfx(float DeltaSeconds)
{
	for (int32 Index = ActiveSparks.Num() - 1; Index >= 0; --Index)
	{
		FSparkParticleState& Spark = ActiveSparks[Index];
		Spark.Age += DeltaSeconds;
		if (Spark.Age >= Spark.Lifetime || !Spark.Actor.IsValid())
		{
			if (Spark.Actor.IsValid())
			{
				Spark.Actor->Destroy();
			}
			ActiveSparks.RemoveAtSwap(Index);
			continue;
		}

		const float Alpha = 1.0f - (Spark.Age / Spark.Lifetime);
		Spark.PositionCm += Spark.VelocityCm * DeltaSeconds;
		Spark.VelocityCm *= FMath::Max(0.0f, 1.0f - DeltaSeconds * 1.4f);
		if (AActor* Actor = Spark.Actor.Get())
		{
			Actor->SetActorLocation(Spark.PositionCm);
			Actor->SetActorScale3D(FVector(FMath::Max(0.04f, Spark.InitialScale * Alpha)));
		}
	}

	for (int32 Index = ActiveShockwaves.Num() - 1; Index >= 0; --Index)
	{
		FShockwaveState& Wave = ActiveShockwaves[Index];
		Wave.Age += DeltaSeconds;
		if (Wave.Age >= Wave.Lifetime || !Wave.Actor.IsValid())
		{
			if (Wave.Actor.IsValid())
			{
				Wave.Actor->Destroy();
			}
			ActiveShockwaves.RemoveAtSwap(Index);
			continue;
		}

		const float T = Wave.Age / Wave.Lifetime;
		const float Scale = FMath::Lerp(2.0f, Wave.MaxScale, 1.0f - FMath::Square(1.0f - T));
		if (AActor* Actor = Wave.Actor.Get())
		{
			Actor->SetActorScale3D(FVector(Scale));
		}
		if (UMaterialInstanceDynamic* Mat = Wave.Material.Get())
		{
			Mat->SetScalarParameterValue(TEXT("Opacity"), FMath::Clamp(1.0f - T, 0.0f, 1.0f) * 0.9f);
		}
	}
}

AActor* ASpaceArenaPawn::SpawnRemoteShipActor(
	int64 EntityId,
	bool bIsBot,
	bool bIsFriendly,
	const FVector& SpawnLocation,
	TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutPlumeMats
)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets)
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

	const uint8 RemoteShipId = static_cast<uint8>(FMath::Abs(EntityId) % 4);
	UStaticMesh* ShipMesh = USpaceArenaVisualAssets::LoadShipStaticMesh(RemoteShipId, bIsBot, bIsFriendly, EntityId);
	const bool bLoadedGlb = (ShipMesh != nullptr && ShipMesh != Assets->ConeMesh);

	if (bLoadedGlb)
	{
		UStaticMeshComponent* MeshComp = NewObject<UStaticMeshComponent>(ShipActor);
		MeshComp->SetMobility(EComponentMobility::Movable);
		MeshComp->bDisallowNanite = true;
		MeshComp->SetStaticMesh(ShipMesh);
		MeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		MeshComp->SetupAttachment(ShipRoot);
		MeshComp->SetRelativeLocation(FVector::ZeroVector);
		MeshComp->SetRelativeRotation(FRotator::ZeroRotator);
		MeshComp->SetRelativeScale3D(FVector(1.0f, 1.0f, 1.0f));
		MeshComp->RegisterComponent();
	}
	else if (Assets->ConeMesh)
	{
		const FLinearColor HullColor = bIsFriendly
			? FLinearColor(0.20f, 0.85f, 0.55f)
			: (bIsBot ? FLinearColor(0.95f, 0.28f, 0.16f) : FLinearColor(0.22f, 0.56f, 1.0f));
		const FLinearColor WingColor = bIsFriendly
			? FLinearColor(0.14f, 0.34f, 0.28f)
			: (bIsBot ? FLinearColor(0.32f, 0.14f, 0.14f) : FLinearColor(0.16f, 0.24f, 0.42f));

		USpaceArenaVisualAssets::CreateColoredMeshComponent(
			ShipActor, ShipRoot, Assets->ConeMesh, HullColor,
			FVector(0.95f, 0.85f, 1.9f), FRotator(-90.0f, 0.0f, 0.0f), FVector(10.0f, 0.0f, 0.0f)
		);
		if (Assets->CubeMesh)
		{
			USpaceArenaVisualAssets::CreateColoredMeshComponent(
				ShipActor, ShipRoot, Assets->CubeMesh, WingColor,
				FVector(0.85f, 2.40f, 0.14f), FRotator::ZeroRotator, FVector(-24.0f, 0.0f, -6.0f)
			);
		}
	}

	// Determine exhaust offsets & plume color (cyan/emerald for allies, fiery orange-red for Syndicate enemies)
	FString ModelKey = TEXT("vanguard_viper");
	if (bIsBot && !bIsFriendly)
	{
		static const TCHAR* SyndicateKeys[4] = {
			TEXT("syndicate_wasp"),
			TEXT("syndicate_raider"),
			TEXT("syndicate_shredder"),
			TEXT("syndicate_juggernaut"),
		};
		ModelKey = SyndicateKeys[FMath::Abs(EntityId) % 4];
	}
	const TArray<FVector> Exhausts = USpaceArenaVisualAssets::GetExhaustOffsetsUeCm(ModelKey);
	const FLinearColor PlumeColor = bIsFriendly
		? FLinearColor(0.20f, 1.0f, 0.55f)
		: FLinearColor(1.0f, 0.34f, 0.12f);

	AttachThrusterPlumes(ShipActor, ShipRoot, Exhausts, PlumeColor, OutPlumes, OutPlumeMats);
	return ShipActor;
}

void ASpaceArenaPawn::ReconcileEntities(float DeltaSeconds)
{
	if (!PopgunClient)
	{
		return;
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const TArray<FPopgunEntity> Entities = PopgunClient->GetEntities();
	TSet<int64> SeenRemoteIds;

	// First pass: locate local player team/id
	for (const FPopgunEntity& Entity : Entities)
	{
		if (Entity.bIsOwn)
		{
			LocalEntityId = Entity.Id;
			LocalTeam = Entity.Team;
			break;
		}
	}

	for (const FPopgunEntity& Entity : Entities)
	{
		if (Entity.bIsOwn)
		{
			// Death / Respawn transitions
			if (!Entity.bAlive && !bLocalDead)
			{
				bLocalDead = true;
				Deaths += 1;
				RespawnTimer = 3.0f;
				DamageFlashAlpha = 1.0f;
				CameraShake = 1.0f;
				SpawnExplosionVfx(GetActorLocation(), FLinearColor(0.20f, 0.88f, 1.0f));
				if (Audio)
				{
					Audio->PlayExplosion3D(World, GetActorLocation(), true);
				}
			}
			else if (Entity.bAlive && bLocalDead)
			{
				bLocalDead = false;
				RespawnTimer = 0.0f;
				WeaponHeat = 0.0f;
				bWeaponOverheated = false;
				MissileAmmo = MaxMissiles;
			}
			else if (Entity.bAlive)
			{
				if (LastLocalHp >= 0.0f && Entity.Hp < LastLocalHp - 0.5f)
				{
					DamageFlashAlpha = 1.0f;
					CameraShake = FMath::Max(CameraShake, 0.55f);
					if (Audio)
					{
						Audio->PlayHullHit(World);
					}
				}
				else if (LastLocalShield >= 0.0f && Entity.Shield < LastLocalShield - 0.5f)
				{
					ShieldFlashAlpha = 1.0f;
					if (Audio)
					{
						Audio->PlayShieldHit(World);
					}
				}
			}

			LastLocalHp = Entity.Hp;
			LastLocalShield = Entity.Shield;

			if (!Entity.bAlive)
			{
				continue;
			}

			if (!bHasLocalPosition)
			{
				SetActorLocation(Entity.PositionCm);
				LastLocalPosCm = Entity.PositionCm;
				LocalVelocityCm = FVector::ZeroVector;
				bHasLocalPosition = true;
			}
			else
			{
				const float SafeDt = FMath::Max(DeltaSeconds, 0.001f);
				const FVector NewPos = FMath::VInterpTo(GetActorLocation(), Entity.PositionCm, DeltaSeconds, 18.0f);
				const FVector InstVel = (NewPos - LastLocalPosCm) / SafeDt;
				LocalVelocityCm = FMath::VInterpTo(LocalVelocityCm, InstVel, DeltaSeconds, 8.0f);
				LastLocalPosCm = NewPos;
				SetActorLocation(NewPos);
			}
			continue;
		}

		SeenRemoteIds.Add(Entity.Id);
		const bool bFriendly = (!Entity.bIsBot) || (LocalTeam > 0 && Entity.Team == LocalTeam);
		FRemoteShipState& State = RemoteShips.FindOrAdd(Entity.Id);
		State.bIsBot = Entity.bIsBot;
		State.bIsFriendly = bFriendly;

		if (!State.Actor.IsValid())
		{
			State.Actor = SpawnRemoteShipActor(
				Entity.Id, Entity.bIsBot, bFriendly, Entity.PositionCm,
				State.ThrusterPlumes, State.ThrusterMats
			);
			State.LastTargetPos = Entity.PositionCm;
			State.SmoothedVelocity = FVector::ZeroVector;
			State.SmoothedQuat = Entity.Rotation.Quaternion();
			State.bWasAlive = Entity.bAlive;
			State.LastHp = Entity.Hp;
			State.NextBotFireTime = FMath::FRandRange(0.25f, 0.65f);
		}

		// Death transition -> explosion VFX + kill credit
		if (State.bWasAlive && !Entity.bAlive)
		{
			const FVector DeathPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
			SpawnExplosionVfx(DeathPos, bFriendly ? FLinearColor(0.20f, 1.0f, 0.65f) : FLinearColor(1.0f, 0.45f, 0.14f));
			if (Audio)
			{
				Audio->PlayExplosion3D(World, DeathPos, false);
			}
			if (State.bHitByPlayer)
			{
				Kills += 1;
				State.bHitByPlayer = false;
			}
			CameraShake = FMath::Min(0.65f, CameraShake + 0.25f);
		}
		else if (!State.bWasAlive && Entity.bAlive)
		{
			State.bHitByPlayer = false;
			State.LastTargetPos = Entity.PositionCm;
			State.SmoothedVelocity = FVector::ZeroVector;
		}
		State.bWasAlive = Entity.bAlive;
		State.LastHp = Entity.Hp;

		if (AActor* RemoteActor = State.Actor.Get())
		{
			RemoteActor->SetActorHiddenInGame(!Entity.bAlive);
			if (!Entity.bAlive)
			{
				continue;
			}

			const float SafeDt = FMath::Max(DeltaSeconds, 0.001f);
			const bool bTeleported = FVector::DistSquared(Entity.PositionCm, State.LastTargetPos) > FMath::Square(12000.0f);
			const FVector NewPos = bTeleported
				? Entity.PositionCm
				: FMath::VInterpTo(RemoteActor->GetActorLocation(), Entity.PositionCm, DeltaSeconds, 16.0f);
			const FVector InstVel = bTeleported ? FVector::ZeroVector : ((Entity.PositionCm - State.LastTargetPos) / SafeDt);
			State.SmoothedVelocity = bTeleported
				? FVector::ZeroVector
				: FMath::VInterpTo(State.SmoothedVelocity, InstVel, DeltaSeconds, 8.0f);
			State.LastTargetPos = Entity.PositionCm;
			RemoteActor->SetActorLocation(NewPos);

			// Orient along velocity with natural bank, or fall back to server rotation
			FQuat TargetQuat = State.SmoothedQuat;
			const float SpeedCm = State.SmoothedVelocity.Size();
			if (SpeedCm > 150.0f)
			{
				const FVector VelDir = State.SmoothedVelocity / SpeedCm;
				TargetQuat = FRotationMatrix::MakeFromX(VelDir).ToQuat();
			}
			else if (!Entity.Rotation.IsNearlyZero())
			{
				TargetQuat = USpaceArenaVisualAssets::ServerEulerDegToUeRotator(
					Entity.Rotation.Pitch, Entity.Rotation.Yaw, Entity.Rotation.Roll
				).Quaternion();
			}

			State.SmoothedQuat = FQuat::Slerp(State.SmoothedQuat, TargetQuat, FMath::Clamp(DeltaSeconds * 9.0f, 0.0f, 1.0f));
			RemoteActor->SetActorRotation(State.SmoothedQuat);

			// Scale remote thruster plumes dynamically from speed
			const float PlumeDrive = FMath::Clamp(SpeedCm / 12000.0f, 0.15f, 1.35f);
			const float PlumeLen = 0.25f + PlumeDrive * 0.80f;
			const float PlumeRad = 0.18f + PlumeDrive * 0.08f;
			for (const TWeakObjectPtr<UStaticMeshComponent>& WeakPlume : State.ThrusterPlumes)
			{
				if (UStaticMeshComponent* Plume = WeakPlume.Get())
				{
					Plume->SetRelativeScale3D(FVector(PlumeRad, PlumeRad, PlumeLen));
				}
			}
			for (const TWeakObjectPtr<UMaterialInstanceDynamic>& WeakMat : State.ThrusterMats)
			{
				if (UMaterialInstanceDynamic* Mat = WeakMat.Get())
				{
					Mat->SetScalarParameterValue(TEXT("Intensity"), 1.0f + PlumeDrive * 1.9f);
				}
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
