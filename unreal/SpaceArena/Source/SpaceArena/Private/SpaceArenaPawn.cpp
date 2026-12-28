#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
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
#include "HAL/PlatformApplicationMisc.h"
#if PLATFORM_MAC
#include "GameFramework/PlayerInput.h"
#include "Mac/SpaceArenaMacMouse.h"
#endif
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
	const TCHAR* ConfigSection = TEXT("SpaceArena");

	constexpr float OutOfBoundsRadiusCm = 300000.0f; // 3000 m

	constexpr float FullDeflectionUeDeltaUnits = 14.0f;
	constexpr double VirtualStickDeadzone = 0.05;
	constexpr float SteeringRateTauSec = 0.028f;

	FVector2D ApplyVirtualStickDeadzone(const FVector2D& RawStick)
	{
		const double Mag = RawStick.Size();
		if (Mag <= VirtualStickDeadzone)
		{
			return FVector2D::ZeroVector;
		}
		const double Remapped = FMath::Min((Mag - VirtualStickDeadzone) / (1.0 - VirtualStickDeadzone), 1.0);
		return (RawStick / Mag) * Remapped;
	}

	FVector2D StepSteering(
		FVector2D& Stick,
		float& YawRateDeg,
		float& PitchRateDeg,
		const FVector2D& StickDelta,
		float SafeDt,
		float MaxTurnDeg
	)
	{
		Stick += StickDelta;
		const double StickMag = Stick.Size();
		if (StickMag > 1.0)
		{
			Stick /= StickMag;
		}

		const FVector2D EffectiveStick = ApplyVirtualStickDeadzone(Stick);
		const float RateAlpha = 1.0f - FMath::Exp(-SafeDt / SteeringRateTauSec);
		YawRateDeg = FMath::Lerp(YawRateDeg, static_cast<float>(EffectiveStick.X * MaxTurnDeg), RateAlpha);
		PitchRateDeg = FMath::Lerp(PitchRateDeg, static_cast<float>(EffectiveStick.Y * MaxTurnDeg), RateAlpha);

		if (EffectiveStick.IsNearlyZero() && YawRateDeg * YawRateDeg + PitchRateDeg * PitchRateDeg < 0.0225f)
		{
			YawRateDeg = 0.0f;
			PitchRateDeg = 0.0f;
		}

		return FVector2D(YawRateDeg * SafeDt, PitchRateDeg * SafeDt);
	}

	void AttachThrusterPlumes(
		AActor* Owner,
		USceneComponent* Parent,
		const TArray<FVector>& ExhaustOffsets,
		const FLinearColor& PlumeColor,
		TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutMats,
		TArray<FVector>& OutBaseOffsets
	)
	{
		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		if (!Owner || !Parent || !Assets || !Assets->ConeMesh)
		{
			return;
		}

		OutBaseOffsets.Reset();
		constexpr float BaseRadius = 0.13f;
		constexpr float BaseLength = 0.62f;

		for (const FVector& Offset : ExhaustOffsets)
		{
			UStaticMeshComponent* Plume = NewObject<UStaticMeshComponent>(Owner);
			Plume->SetMobility(EComponentMobility::Movable);
			Plume->SetStaticMesh(Assets->ConeMesh);
			Plume->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Plume->SetCastShadow(false);
			Plume->SetupAttachment(Parent);
			// BasicShapes/Cone is 100cm tall centered at origin [-50, +50]; shift aft by -Length * 45cm so it sits behind nozzle
			Plume->SetRelativeLocation(Offset + FVector(-BaseLength * 45.0f, 0.0f, 0.0f));
			Plume->SetRelativeRotation(FRotator(-90.0f, 0.0f, 0.0f));
			Plume->SetRelativeScale3D(FVector(BaseRadius, BaseRadius, BaseLength));

			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(Owner, PlumeColor, 1.6f);
			if (Mat)
			{
				Plume->SetMaterial(0, Mat);
				OutMats.Add(Mat);
			}
			Plume->RegisterComponent();
			OutPlumes.Add(Plume);
			OutBaseOffsets.Add(Offset);
		}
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
	CameraBoom->TargetArmLength = 560.0f;
	CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 152.0f);
	CameraBoom->bUsePawnControlRotation = false;
	CameraBoom->bDoCollisionTest = false;
	CameraBoom->bEnableCameraLag = false;
	CameraBoom->bEnableCameraRotationLag = false;

	Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Camera->SetupAttachment(CameraBoom, USpringArmComponent::SocketName);
	Camera->bUsePawnControlRotation = false;
	Camera->FieldOfView = 100.0f;

	PopgunClient = CreateDefaultSubobject<UPopgunClientComponent>(TEXT("PopgunClient"));
}

ASpaceArenaPawn::ASpaceArenaPawn(FVTableHelper& Helper)
	: Super(Helper)
{
}

ASpaceArenaPawn::~ASpaceArenaPawn() = default;

uint64 ASpaceArenaPawn::GetMacMouseEventCount() const
{
#if PLATFORM_MAC
	return MacMouse ? MacMouse->GetConsumedEventCount() : 0;
#else
	return 0;
#endif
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
	GConfig->GetFloat(ConfigSection, TEXT("MouseSensitivity"), MouseSensitivity, GGameUserSettingsIni);
	GConfig->GetBool(ConfigSection, TEXT("bInvertMouseY"), bInvertMouseY, GGameUserSettingsIni);
	GConfig->GetBool(ConfigSection, TEXT("bInvertMouseX"), bInvertMouseX, GGameUserSettingsIni);

	if (!FMath::IsFinite(MouseSensitivity))
	{
		MouseSensitivity = 1.0f;
	}
	MouseSensitivity = FMath::Clamp(MouseSensitivity, MinMouseSensitivity, MaxMouseSensitivity);
	ShipClassIndex = FMath::Clamp(ShipClassIndex, 0, 3);
	DesiredBotCount = FMath::Clamp(DesiredBotCount, 0, 24);
	if (bBotsEnabled && DesiredBotCount == 0)
	{
		DesiredBotCount = 4;
	}
	BotDifficultyIndex = FMath::Clamp(BotDifficultyIndex, 0, 2);
	BotDifficultyCached = BotDifficultyIndex;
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
	GConfig->SetFloat(ConfigSection, TEXT("MouseSensitivity"), MouseSensitivity, GGameUserSettingsIni);
	GConfig->SetBool(ConfigSection, TEXT("bInvertMouseY"), bInvertMouseY, GGameUserSettingsIni);
	GConfig->SetBool(ConfigSection, TEXT("bInvertMouseX"), bInvertMouseX, GGameUserSettingsIni);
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

	PlayerVisualRollDeg = 0.0f;
	SmoothedRollRateDeg = 0.0f;
	ChaseCamQuat = ShipQuat;
	ResetSteeringAndCameraState(true);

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

void ASpaceArenaPawn::PawnClientRestart()
{
	Super::PawnClientRestart();
	ApplyMouseCapture(!bMenuVisible);
}

void ASpaceArenaPawn::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
#if PLATFORM_MAC
	if (MacMouse)
	{
		MacMouse->SetCaptured(false);
		MacMouse.Reset();
	}
#endif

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

void ASpaceArenaPawn::SetMouseSensitivity(float InSensitivity, bool bSave)
{
	if (!FMath::IsFinite(InSensitivity))
	{
		InSensitivity = 1.0f;
	}
	MouseSensitivity = FMath::Clamp(InSensitivity, MinMouseSensitivity, MaxMouseSensitivity);
	if (GConfig)
	{
		GConfig->SetFloat(ConfigSection, TEXT("MouseSensitivity"), MouseSensitivity, GGameUserSettingsIni);
		if (bSave)
		{
			GConfig->Flush(false, GGameUserSettingsIni);
		}
	}
}

void ASpaceArenaPawn::SetInvertMouseY(bool bInvert, bool bSave)
{
	bInvertMouseY = bInvert;
	if (GConfig)
	{
		GConfig->SetBool(ConfigSection, TEXT("bInvertMouseY"), bInvertMouseY, GGameUserSettingsIni);
		if (bSave)
		{
			GConfig->Flush(false, GGameUserSettingsIni);
		}
	}
}

void ASpaceArenaPawn::SetInvertMouseX(bool bInvert, bool bSave)
{
	bInvertMouseX = bInvert;
	if (GConfig)
	{
		GConfig->SetBool(ConfigSection, TEXT("bInvertMouseX"), bInvertMouseX, GGameUserSettingsIni);
		if (bSave)
		{
			GConfig->Flush(false, GGameUserSettingsIni);
		}
	}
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
	BotDifficultyCached = BotDifficultyIndex;
	ApplyBotSettings();
	SaveUserPreferences();
}

void ASpaceArenaPawn::ApplyBotSettings()
{
	BotDifficultyCached = FMath::Clamp(BotDifficultyIndex, 0, 2);
	if (!PopgunClient || !PopgunClient->IsConnected())
	{
		return;
	}

	const int32 EffectiveCount = bBotsEnabled ? DesiredBotCount : 0;
	const EPopgunBotDifficulty Diff = (BotDifficultyCached == 0)
		? EPopgunBotDifficulty::Easy
		: ((BotDifficultyCached == 2) ? EPopgunBotDifficulty::Hard : EPopgunBotDifficulty::Medium);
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
	LastLocalReconciledSnapTick = 0;
	PredictionHistoryHead = 0;
	PredictionHistoryCount = 0;
	SimPositionCm = FVector::ZeroVector;
	VisualCorrectionOffsetCm = FVector::ZeroVector;
	LocalVelocityCm = FVector::ZeroVector;
	SmoothedRollRateDeg = 0.0f;
	PlayerVisualRollDeg = 0.0f;
	LastLocalHp = -1.0f;
	LastLocalShield = -1.0f;
	ClientPlayerShield = 100.0f;
	ClientPlayerHp = 100.0f;
	PendingLocalDamage = 0.0f;
	PlayerShieldRegenTimer = 0.0f;
	PlayerHitIframeTimer = 0.0f;
	PlayerSpawnInvulnTimer = 1.8f;
	bLocalDead = false;
	RespawnTimer = 0.0f;
	CruiseThrottle = 0.0f;
	EffectiveThrottle = 0.0f;
	ResetSteeringAndCameraState(true);
	ResetMissileLock(-1);
}

void ASpaceArenaPawn::GatherRadarContacts(TArray<FSpaceArenaRadarContact>& OutContacts) const
{
	OutContacts.Reset(RemoteShips.Num());
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		if (!State.bClientAlive || !State.Actor.IsValid())
		{
			continue;
		}
		const FVector Pos = State.Actor->GetActorLocation();
		if (Pos.ContainsNaN())
		{
			continue;
		}
		OutContacts.Add({ Pos, State.bIsFriendly, Entry.Key == LockedTargetId });
	}
}

FVector ASpaceArenaPawn::SafeUnitDir(const FVector& V, const FVector& Fallback)
{
	if (V.ContainsNaN())
	{
		return Fallback.GetSafeNormal();
	}
	const FVector Norm = V.GetSafeNormal();
	return Norm.IsNearlyZero() ? Fallback.GetSafeNormal() : Norm;
}

bool ASpaceArenaPawn::TryGetDisplayedRemoteShip(int64 EntityId, FDisplayedRemoteShip& OutShip) const
{
	const FRemoteShipState* State = RemoteShips.Find(EntityId);
	if (!State)
	{
		return false;
	}

	OutShip.EntityId = EntityId;
	OutShip.PositionCm = State->Actor.IsValid() ? State->Actor->GetActorLocation() : State->CurrSnapPosCm;
	OutShip.VelocityCm = State->SnapVelocityCm;
	OutShip.Shield = State->ClientShield;
	OutShip.Hp = State->ClientHp;
	OutShip.bAlive = State->bClientAlive;
	OutShip.bIsBot = State->bIsBot;
	OutShip.bIsFriendly = State->bIsFriendly;
	OutShip.ShipId = State->ShipId;
	return true;
}

float ASpaceArenaPawn::GetDisplayedPlayerShield() const
{
	return bLocalDead ? 0.0f : FMath::Clamp(ClientPlayerShield, 0.0f, 100.0f);
}

float ASpaceArenaPawn::GetDisplayedPlayerHp() const
{
	return bLocalDead ? 0.0f : FMath::Clamp(ClientPlayerHp, 0.0f, 100.0f);
}

float ASpaceArenaPawn::GetTargetSpeedMps() const
{
	if (LockedTargetId < 0)
	{
		return -1.0f;
	}
	const FRemoteShipState* TargetState = RemoteShips.Find(LockedTargetId);
	if (!TargetState || TargetState->bIsFriendly || !TargetState->bClientAlive || TargetState->SnapVelocityCm.ContainsNaN())
	{
		return -1.0f;
	}
	return TargetState->SnapVelocityCm.Size() * 0.01f;
}

bool ASpaceArenaPawn::TryGetRemoteShipVelocity(int64 EntityId, FVector& OutVelCm) const
{
	if (const FRemoteShipState* State = RemoteShips.Find(EntityId))
	{
		OutVelCm = State->SnapVelocityCm;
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
	const uint32 DisplaySlot = static_cast<uint32>(EntityId);
	if (const FRemoteShipState* State = RemoteShips.Find(EntityId))
	{
		if (State->bIsFriendly)
		{
			return State->bIsBot
				? FString::Printf(TEXT("Wingman #%u"), DisplaySlot)
				: FString::Printf(TEXT("Ally #%u"), DisplaySlot);
		}
		return State->bIsBot
			? FString::Printf(TEXT("Syndicate #%u"), DisplaySlot)
			: FString::Printf(TEXT("Raider #%u"), DisplaySlot);
	}
	return FString::Printf(TEXT("Contact #%u"), DisplaySlot);
}

void ASpaceArenaPawn::RecordPredictionSample(double TimeSec, const FVector& PosCm)
{
	if (PosCm.ContainsNaN())
	{
		return;
	}
	PredictionHistory[PredictionHistoryHead] = { TimeSec, PosCm };
	PredictionHistoryHead = (PredictionHistoryHead + 1) % PredictionHistoryCapacity;
	if (PredictionHistoryCount < PredictionHistoryCapacity)
	{
		++PredictionHistoryCount;
	}
}

FVector ASpaceArenaPawn::SamplePredictionHistory(double TargetTimeSec) const
{
	if (PredictionHistoryCount <= 0)
	{
		return SimPositionCm;
	}

	const int32 OldestIdx = (PredictionHistoryHead - PredictionHistoryCount + PredictionHistoryCapacity) % PredictionHistoryCapacity;
	const int32 NewestIdx = (PredictionHistoryHead - 1 + PredictionHistoryCapacity) % PredictionHistoryCapacity;

	if (TargetTimeSec <= PredictionHistory[OldestIdx].TimeSec)
	{
		return PredictionHistory[OldestIdx].PosCm;
	}
	if (TargetTimeSec >= PredictionHistory[NewestIdx].TimeSec)
	{
		return PredictionHistory[NewestIdx].PosCm;
	}

	int32 PrevIdx = OldestIdx;
	for (int32 i = 1; i < PredictionHistoryCount; ++i)
	{
		const int32 CurrIdx = (OldestIdx + i) % PredictionHistoryCapacity;
		if (PredictionHistory[CurrIdx].TimeSec >= TargetTimeSec)
		{
			const double Span = PredictionHistory[CurrIdx].TimeSec - PredictionHistory[PrevIdx].TimeSec;
			if (Span <= 1e-6)
			{
				return PredictionHistory[CurrIdx].PosCm;
			}
			const float Alpha = static_cast<float>(FMath::Clamp((TargetTimeSec - PredictionHistory[PrevIdx].TimeSec) / Span, 0.0, 1.0));
			return FMath::Lerp(PredictionHistory[PrevIdx].PosCm, PredictionHistory[CurrIdx].PosCm, Alpha);
		}
		PrevIdx = CurrIdx;
	}

	return PredictionHistory[NewestIdx].PosCm;
}

void ASpaceArenaPawn::ClearAndSeedPredictionHistory(double TimeSec, const FVector& PosCm)
{
	PredictionHistoryHead = 0;
	PredictionHistoryCount = 0;
	RecordPredictionSample(TimeSec, PosCm);
}

void ASpaceArenaPawn::ShiftPredictionHistory(const FVector& DeltaCm)
{
	if (DeltaCm.ContainsNaN())
	{
		return;
	}
	const int32 OldestIdx = (PredictionHistoryHead - PredictionHistoryCount + PredictionHistoryCapacity) % PredictionHistoryCapacity;
	for (int32 i = 0; i < PredictionHistoryCount; ++i)
	{
		const int32 Idx = (OldestIdx + i) % PredictionHistoryCapacity;
		PredictionHistory[Idx].PosCm += DeltaCm;
	}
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
	LocalThrusterBaseOffsets.Empty();

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!Assets || !HullRoot)
	{
		return;
	}

	const uint8 ShipId = static_cast<uint8>(FMath::Clamp(ShipClassIndex, 0, 3));
	const FSpaceShipArchetype Archetype = USpaceArenaVisualAssets::GetShipArchetype(ShipId);
	UStaticMesh* ShipMesh = USpaceArenaVisualAssets::LoadShipStaticMesh(ShipId, false, true, 0);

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
	AttachThrusterPlumes(
		this, HullRoot, Archetype.ExhaustOffsetsUeCm, LocalPlumeColor,
		LocalThrusterPlumes, LocalThrusterMats, LocalThrusterBaseOffsets
	);
}

void ASpaceArenaPawn::UpdateLocalThrusterPlumes()
{
	const float Drive = bMenuVisible
		? 0.22f
		: FMath::Clamp(FMath::Max(EffectiveThrottle, 0.0f) + (bBoosting ? 0.50f : 0.0f), 0.10f, 1.35f);
	const float RadiusScale = FMath::Clamp(0.12f + Drive * 0.03f, 0.12f, 0.16f);
	const float LengthScale = FMath::Clamp(0.55f + Drive * 0.30f, 0.55f, 0.95f);
	const float GlowIntensity = bMenuVisible
		? 1.1f
		: ((bBoosting || OverdriveTimer > 0.0f) ? 3.2f : (1.6f + Drive * 0.45f));

	for (int32 i = 0; i < LocalThrusterPlumes.Num(); ++i)
	{
		if (UStaticMeshComponent* Plume = LocalThrusterPlumes[i].Get())
		{
			Plume->SetRelativeScale3D(FVector(RadiusScale, RadiusScale, LengthScale));
			if (LocalThrusterBaseOffsets.IsValidIndex(i))
			{
				Plume->SetRelativeLocation(LocalThrusterBaseOffsets[i] + FVector(-LengthScale * 45.0f, 0.0f, 0.0f));
			}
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

#if PLATFORM_MAC
	if (bMouseCaptured && PC && PC->IsLocalController() && !IsRunningCommandlet() && !MacMouse)
	{
		MacMouse = MakeUnique<FSpaceArenaMacMouse>();
	}
	if (MacMouse)
	{
		MacMouse->SetCaptured(bMouseCaptured && PC != nullptr && PC->IsLocalController());
	}
#endif

	if (!PC)
	{
		return;
	}

	UGameViewportClient* ViewportClient = (GEngine && GEngine->GameViewport)
		? GEngine->GameViewport.Get()
		: (GetWorld() ? GetWorld()->GetGameViewport() : nullptr);

	if (bMouseCaptured)
	{
		ResetSteeringAndCameraState(true);
		MouseCaptureWarmupTicks = 3;

		PC->bShowMouseCursor = false;
		PC->bEnableClickEvents = false;
		PC->bEnableMouseOverEvents = false;

		FInputModeGameOnly InputMode;
		InputMode.SetConsumeCaptureMouseDown(false);
		PC->SetInputMode(InputMode);

		if (ViewportClient)
		{
			ViewportClient->SetIgnoreInput(false);
			ViewportClient->SetMouseLockMode(EMouseLockMode::LockAlways);
			ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::CapturePermanently_IncludingInitialMouseDown);
		}
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetAllUserFocusToGameViewport();
		}

		float FlushX = 0.0f;
		float FlushY = 0.0f;
		PC->GetInputMouseDelta(FlushX, FlushY);
	}
	else
	{
		ResetSteeringAndCameraState(false);
		if (ViewportClient)
		{
			ViewportClient->SetMouseLockMode(EMouseLockMode::DoNotLock);
		}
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

FVector2D ASpaceArenaPawn::GetVirtualSteerStick() const
{
	return ApplyVirtualStickDeadzone(VirtualSteerStick);
}

void ASpaceArenaPawn::ResetSteeringAndCameraState(bool bSnapChaseCam)
{
	VirtualSteerStick = FVector2D::ZeroVector;
	SmoothedYawRateDeg = 0.0f;
	SmoothedPitchRateDeg = 0.0f;
	bAimMagnetLatched = false;
	AimMagnetTargetId = 0;

	if (bSnapChaseCam)
	{
		ChaseCamQuat = ShipQuat;
		VisualBankDeg = 0.0f;
		if (CameraBoom && !bCockpitView && !bMenuVisible)
		{
			CameraBoom->TargetArmLength = 540.0f;
			CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 212.0f);
			CameraBoom->SetRelativeRotation(ChaseCamQuat);
		}
	}
}

void ASpaceArenaPawn::ApplyCameraMode(float DeltaSeconds)
{
	if (!CameraBoom || !HullRoot || !Camera)
	{
		return;
	}

	const float SafeDt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	CameraBoom->bEnableCameraLag = false;
	CameraBoom->bEnableCameraRotationLag = false;

	const float TotalRollDeg = bCockpitView ? 0.0f : (FMath::Clamp(VisualBankDeg, -72.0f, 72.0f) + PlayerVisualRollDeg);
	const FQuat BankQuat = FRotator(0.0f, 0.0f, TotalRollDeg).Quaternion();
	const FQuat ShipVisualQuat = (ShipQuat * BankQuat).GetNormalized();

	const FVector ShakeOffset(
		FMath::FRandRange(-CameraShake, CameraShake) * 10.0f,
		FMath::FRandRange(-CameraShake, CameraShake) * 20.0f,
		FMath::FRandRange(-CameraShake, CameraShake) * 12.0f
	);

	if (bCockpitView)
	{
		HullRoot->SetVisibility(false, true);
		HullRoot->SetRelativeRotation(ShipQuat);
		CameraBoom->TargetArmLength = 0.0f;
		const FVector SwayOffset(0.0f, -CockpitSwayPx.X * 0.25f, -CockpitSwayPx.Y * 0.20f);
		CameraBoom->SocketOffset = FVector(40.0f, 0.0f, 42.0f) + SwayOffset;
		if (!ShipQuat.ContainsNaN())
		{
			CameraBoom->SetRelativeRotation(ShipQuat);
		}
		Camera->SetRelativeLocation(ShakeOffset * 0.35f);
		Camera->SetRelativeRotation(FRotator::ZeroRotator);

		const float Throttle01 = FMath::Clamp(EffectiveThrottle, 0.0f, 1.0f);
		const float TargetFov = 86.0f + Throttle01 * 3.0f + (bBoosting ? 6.0f : 0.0f);
		Camera->SetFieldOfView(FMath::FInterpTo(Camera->FieldOfView, TargetFov, FMath::Max(SafeDt, 0.016f), 7.0f));
	}
	else
	{
		HullRoot->SetVisibility(!bLocalDead, true);
		if (!ShipVisualQuat.ContainsNaN())
		{
			HullRoot->SetRelativeRotation(ShipVisualQuat);
		}

		const float NormYaw = FMath::Clamp(SmoothedYawRateDeg / BaseMaxTurnDeg, -1.0f, 1.0f);
		const float NormPitch = FMath::Clamp(SmoothedPitchRateDeg / BaseMaxTurnDeg, -1.0f, 1.0f);
		const float TargetArm = bBoosting ? 635.0f : 540.0f;
		// Shift camera into the turn so the hull swings off-center with its nose leading across the frame
		const FVector TargetOffset(0.0f, NormYaw * 125.0f, 212.0f + NormPitch * 28.0f);

		if (DeltaSeconds <= 0.0f)
		{
			ChaseCamQuat = ShipQuat;
			CameraBoom->TargetArmLength = TargetArm;
			CameraBoom->SocketOffset = TargetOffset;
		}
		else
		{
			const float CamRotAlpha = 1.0f - FMath::Exp(-SafeDt * 9.5f);
			ChaseCamQuat = FQuat::Slerp(ChaseCamQuat, ShipQuat, CamRotAlpha).GetNormalized();
			const float MaxCamLagRad = FMath::DegreesToRadians(16.0f);
			const float LagRad = ChaseCamQuat.AngularDistance(ShipQuat);
			if (LagRad > MaxCamLagRad && LagRad > 1e-4f)
			{
				ChaseCamQuat = FQuat::Slerp(ChaseCamQuat, ShipQuat, (LagRad - MaxCamLagRad) / LagRad).GetNormalized();
			}
			CameraBoom->TargetArmLength = FMath::FInterpTo(CameraBoom->TargetArmLength, TargetArm, SafeDt, 7.5f);
			CameraBoom->SocketOffset = FMath::VInterpTo(CameraBoom->SocketOffset, TargetOffset, SafeDt, 6.5f);
		}

		if (!ChaseCamQuat.ContainsNaN())
		{
			CameraBoom->SetRelativeRotation(ChaseCamQuat);
		}
		Camera->SetRelativeLocation(ShakeOffset);
		Camera->SetRelativeRotation(FRotator(-3.2f, 0.0f, 0.0f));
		Camera->SetFieldOfView(FMath::FInterpTo(Camera->FieldOfView, bBoosting ? 84.0f : 76.0f, FMath::Max(SafeDt, 0.016f), 6.0f));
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

void ASpaceArenaPawn::CycleTarget(bool bNearestUnderReticle, bool bPlayAudio)
{
	if (!PopgunClient)
	{
		return;
	}

	constexpr float TargetSensorRangeCm = 750000.0f;
	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const FVector LocalPos = GetActorLocation();
	const FVector Fwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector GimbalFwd = GetGimbalAimDirWorld();
	TArray<int64> HostileIds;
	int64 BestReticleId = -1;
	float BestScore = -FLT_MAX;

	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		if (!State.bClientAlive || State.bIsFriendly || !State.Actor.IsValid())
		{
			continue;
		}
		const FVector EnemyPos = State.Actor->GetActorLocation();
		if (LocalPos.ContainsNaN() || EnemyPos.ContainsNaN())
		{
			continue;
		}
		const FVector ToTarget = EnemyPos - LocalPos;
		const float DistCm = ToTarget.Size();
		if (DistCm > TargetSensorRangeCm)
		{
			continue;
		}
		HostileIds.Add(Entry.Key);
		if (DistCm > 10.0f)
		{
			const FVector DirToTarget = ToTarget / DistCm;
			const float Dot = FMath::Max(FVector::DotProduct(Fwd, DirToTarget), FVector::DotProduct(GimbalFwd, DirToTarget));
			const float Score = Dot - (DistCm / 150000.0f) * 0.40f;
			if (Score > BestScore)
			{
				BestScore = Score;
				BestReticleId = Entry.Key;
			}
		}
	}

	if (HostileIds.Num() == 0)
	{
		ResetMissileLock(-1);
		if (bPlayAudio && Audio)
		{
			Audio->PlayLockDenied(World);
		}
		return;
	}

	HostileIds.Sort();

	int64 NextTargetId = -1;
	if (bNearestUnderReticle || LockedTargetId < 0)
	{
		NextTargetId = (BestReticleId >= 0) ? BestReticleId : HostileIds[0];
	}
	else
	{
		const int32 CurrentIdx = HostileIds.IndexOfByKey(LockedTargetId);
		const int32 NextIdx = (CurrentIdx == INDEX_NONE) ? 0 : ((CurrentIdx + 1) % HostileIds.Num());
		NextTargetId = HostileIds[NextIdx];
	}

	if (LockedTargetId != NextTargetId)
	{
		ResetMissileLock(NextTargetId);
	}
	if (bPlayAudio && Audio)
	{
		Audio->PlayLockBeep(World, 0.35f);
	}
}

void ASpaceArenaPawn::ToggleMatchTargetSpeed()
{
	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	if (bMatchTargetSpeed)
	{
		bMatchTargetSpeed = false;
		if (Audio)
		{
			Audio->PlayLockBeep(World, 0.20f);
		}
		return;
	}

	if (LockedTargetId < 0)
	{
		CycleTarget(true, false);
	}

	const FRemoteShipState* TargetState = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
	if (TargetState && !TargetState->bIsFriendly && TargetState->bClientAlive)
	{
		bMatchTargetSpeed = true;
		if (Audio)
		{
			Audio->PlayLockBeep(World, 0.75f);
		}
	}
	else
	{
		bMatchTargetSpeed = false;
		if (Audio)
		{
			Audio->PlayLockDenied(World);
		}
	}
}

void ASpaceArenaPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	const float SafeDt = FMath::Clamp(DeltaSeconds, 0.0001f, 0.1f);
	UWorld* World = GetWorld();
	ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	// Decay combat & VFX timers
	LaserFireCooldown = FMath::Max(0.0f, LaserFireCooldown - SafeDt);
	WeaponFlashAlpha = FMath::Max(0.0f, WeaponFlashAlpha - SafeDt * 8.0f);
	HitmarkerAlpha = FMath::Max(0.0f, HitmarkerAlpha - SafeDt * 5.0f);
	DamageFlashAlpha = FMath::Max(0.0f, DamageFlashAlpha - SafeDt * 2.2f);
	ShieldFlashAlpha = FMath::Max(0.0f, ShieldFlashAlpha - SafeDt * 2.6f);
	BeaconHealFlashAlpha = FMath::Max(0.0f, BeaconHealFlashAlpha - SafeDt * 1.8f);
	OverdriveTimer = FMath::Max(0.0f, OverdriveTimer - SafeDt);
	CameraShake = FMath::Max(0.0f, CameraShake - SafeDt * 2.4f);
	MissileCooldown = FMath::Max(0.0f, MissileCooldown - SafeDt);
	MissileWarningTimer = FMath::Max(0.0f, MissileWarningTimer - SafeDt);
	PlayerHitIframeTimer = FMath::Max(0.0f, PlayerHitIframeTimer - SafeDt);
	PlayerSpawnInvulnTimer = FMath::Max(0.0f, PlayerSpawnInvulnTimer - SafeDt);
	PendingLocalDamage = FMath::Max(0.0f, PendingLocalDamage - SafeDt * 8.0f);

	if (bLocalDead)
	{
		RespawnTimer = FMath::Max(0.0f, RespawnTimer - SafeDt);
	}
	else
	{
		if (PlayerShieldRegenTimer > 0.0f)
		{
			PlayerShieldRegenTimer = FMath::Max(0.0f, PlayerShieldRegenTimer - SafeDt);
		}
		else if (ClientPlayerShield < 100.0f)
		{
			ClientPlayerShield = FMath::Min(100.0f, ClientPlayerShield + 20.0f * SafeDt);
		}
	}

	UpdateLaserBolts(SafeDt);
	UpdateHomingMissiles(SafeDt);
	UpdateTransientVfx(SafeDt);

	if (PendingScreenshotTimer >= 0.0f && !PendingScreenshotPath.IsEmpty())
	{
		PendingScreenshotTimer -= SafeDt;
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
		PendingScreenshotExitTimer -= SafeDt;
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

#if PLATFORM_MAC
	float MacRawPointsX = 0.0f;
	float MacRawPointsY = 0.0f;
	if (MacMouse)
	{
		MacMouse->ConsumeDelta(MacRawPointsX, MacRawPointsY);
	}
#endif

	const bool bAppForeground = FPlatformApplicationMisc::IsThisApplicationForeground();
	if (bAppForeground != bWasAppForeground)
	{
		bWasAppForeground = bAppForeground;
		ResetSteeringAndCameraState(false);
		if (bAppForeground && bMouseCaptured)
		{
			MouseCaptureWarmupTicks = FMath::Max(MouseCaptureWarmupTicks, 2);
		}
	}

	if (bMenuVisible)
	{
		MenuOrbitAngleDeg = FMath::Fmod(MenuOrbitAngleDeg + SafeDt * 20.0f, 360.0f);
		if (CameraBoom && Camera)
		{
			CameraBoom->bEnableCameraLag = false;
			CameraBoom->bEnableCameraRotationLag = false;
			CameraBoom->TargetArmLength = 700.0f;
			CameraBoom->SetWorldRotation(FRotator(-14.0f, MenuOrbitAngleDeg, 0.0f));

			FVector2D ViewportSize(1280.0f, 720.0f);
			float DpiScale = 1.0f;
			if (GEngine && GEngine->GameViewport)
			{
				GEngine->GameViewport->GetViewportSize(ViewportSize);
				DpiScale = FMath::Max(GEngine->GameViewport->GetDPIScale(), 0.5f);
			}
			// Center ship in the right area uncovered by the 464px left-docked hangar menu
			const float MenuFrac = FMath::Clamp((464.0f * DpiScale) / FMath::Max(ViewportSize.X, 1.0f), 0.22f, 0.52f);
			const float HalfFovRad = FMath::DegreesToRadians(Camera->FieldOfView * 0.5f);
			CameraBoom->SocketOffset = FVector(0.0f, -MenuFrac * 700.0f * FMath::Tan(HalfFovRad), 40.0f);
			Camera->SetRelativeLocation(FVector::ZeroVector);
		}
		if (HullRoot)
		{
			HullRoot->SetVisibility(true, true);
			HullRoot->SetRelativeRotation(ShipQuat);
		}
		UpdateLocalThrusterPlumes();
		if (Audio && World)
		{
			Audio->UpdateEngineState(World, SafeDt, 0.0f, 0.0f, false, false);
		}

		ReconcileEntities(SafeDt);
		if (GameMode && Camera)
		{
			GameMode->SyncBackdropToCamera(Camera->GetComponentLocation());
		}
		return;
	}

	bMissileQueuedThisTick = false;
	bool bShouldFireLasers = false;

	float ForwardCmd = 0.0f;
	float RightCmd = 0.0f;
	float UpCmd = 0.0f;

	if (PC)
	{
		if (PC->WasInputKeyJustPressed(EKeys::Escape))
		{
			SetMenuVisible(true);
			ReconcileEntities(SafeDt);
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
			ResetSteeringAndCameraState(false);
			if (bCockpitView)
			{
				if (FMath::Abs(PlayerVisualRollDeg) > 0.01f)
				{
					ShipQuat = (ShipQuat * FRotator(0.0f, 0.0f, PlayerVisualRollDeg).Quaternion()).GetNormalized();
					PlayerVisualRollDeg = 0.0f;
				}
				VisualBankDeg = 0.0f;
			}
			else
			{
				ChaseCamQuat = ShipQuat;
			}
			ApplyCameraMode(0.0f);
		}

		if (PC->WasInputKeyJustPressed(EKeys::I))
		{
			SetInvertMouseY(!bInvertMouseY, true);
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

		if (PC->WasInputKeyJustPressed(EKeys::M))
		{
			ToggleMatchTargetSpeed();
		}

		if (PC->IsInputKeyDown(EKeys::X))
		{
			bMatchTargetSpeed = false;
			CruiseThrottle = 0.0f;
		}

		if (PC->WasInputKeyJustPressed(EKeys::MouseScrollUp))
		{
			bMatchTargetSpeed = false;
			CruiseThrottle = FMath::Clamp(CruiseThrottle + 0.10f, 0.0f, 1.0f);
		}
		if (PC->WasInputKeyJustPressed(EKeys::MouseScrollDown))
		{
			bMatchTargetSpeed = false;
			CruiseThrottle = FMath::Clamp(CruiseThrottle - 0.10f, 0.0f, 1.0f);
		}

		// Persistent normalized unit-disk virtual mouse stick steering
		const bool bHoldingW = PC->IsInputKeyDown(EKeys::W);
		const bool bHoldingS = PC->IsInputKeyDown(EKeys::S);
		bBoosting = !bLocalDead && !bHoldingS && PC->IsInputKeyDown(EKeys::LeftShift);
		const bool bBrakeTurn = PC->IsInputKeyDown(EKeys::X);
		const float MaxTurnDeg = BaseMaxTurnDeg * (bBoosting ? 0.72f : (bBrakeTurn ? 1.28f : 1.0f));
		const bool bAllowSteerInput = bMouseCaptured && bAppForeground && !bLocalDead;

		float RawYawDelta = 0.0f;
		float RawPitchDelta = 0.0f;
		if (bAllowSteerInput)
		{
			if (MouseCaptureWarmupTicks > 0)
			{
				float WarmX = 0.0f;
				float WarmY = 0.0f;
				PC->GetInputMouseDelta(WarmX, WarmY);
				--MouseCaptureWarmupTicks;
			}
			else
			{
#if PLATFORM_MAC
				float UESensX = 0.07f;
				float UESensY = 0.07f;
				if (PC->PlayerInput)
				{
					const float SX = PC->PlayerInput->GetMouseSensitivityX();
					const float SY = PC->PlayerInput->GetMouseSensitivityY();
					if (SX > KINDA_SMALL_NUMBER) { UESensX = SX; }
					if (SY > KINDA_SMALL_NUMBER) { UESensY = SY; }
				}
				RawYawDelta = MacRawPointsX * UESensX;
				RawPitchDelta = MacRawPointsY * UESensY;
#else
				PC->GetInputMouseDelta(RawYawDelta, RawPitchDelta);
#endif
				if (!FMath::IsFinite(RawYawDelta))
				{
					RawYawDelta = 0.0f;
				}
				if (!FMath::IsFinite(RawPitchDelta))
				{
					RawPitchDelta = 0.0f;
				}
				RawYawDelta = FMath::Clamp(RawYawDelta, -200.0f, 200.0f);
				RawPitchDelta = FMath::Clamp(RawPitchDelta, -200.0f, 200.0f);

				if (FMath::Abs(RawYawDelta) > KINDA_SMALL_NUMBER || FMath::Abs(RawPitchDelta) > KINDA_SMALL_NUMBER)
				{
					LastConsumedMouseDelta = FVector2D(RawYawDelta, RawPitchDelta);
				}
			}
		}

		// A / D = Roll Left / Right
		float RollCmd = 0.0f;
		if (PC->IsInputKeyDown(EKeys::A))
		{
			RollCmd -= 1.0f;
		}
		if (PC->IsInputKeyDown(EKeys::D))
		{
			RollCmd += 1.0f;
		}

		// Q / E = Lateral Strafe Left / Right
		if (PC->IsInputKeyDown(EKeys::Q))
		{
			RightCmd -= 1.0f;
		}
		if (PC->IsInputKeyDown(EKeys::E))
		{
			RightCmd += 1.0f;
		}

		// Space / LeftControl = Strafe Up / Down
		if (PC->IsInputKeyDown(EKeys::SpaceBar))
		{
			UpCmd += 1.0f;
		}
		if (PC->IsInputKeyDown(EKeys::LeftControl))
		{
			UpCmd -= 1.0f;
		}

		FVector2D StickDelta = FVector2D::ZeroVector;
		if (bAllowSteerInput)
		{
			const float Scale = MouseSensitivity / FullDeflectionUeDeltaUnits;
			StickDelta = FVector2D(
				RawYawDelta * Scale * (bInvertMouseX ? -1.0f : 1.0f),
				RawPitchDelta * Scale * (bInvertMouseY ? -1.0f : 1.0f)
			);
		}
		else
		{
			VirtualSteerStick = FVector2D::ZeroVector;
		}

		const FVector2D SteerStepDeg = StepSteering(
			VirtualSteerStick,
			SmoothedYawRateDeg,
			SmoothedPitchRateDeg,
			StickDelta,
			SafeDt,
			MaxTurnDeg
		);

		const FQuat LocalYaw(FVector::UpVector, FMath::DegreesToRadians(SteerStepDeg.X));
		const FQuat LocalPitch(FVector::RightVector, FMath::DegreesToRadians(-SteerStepDeg.Y));

		if (!bCockpitView)
		{
			FQuat NextShipQuat = (ShipQuat * LocalYaw * LocalPitch).GetNormalized();

			// Gimbal-lock-free horizon auto-leveling prevents SO(3) holonomy tilt without blocking 360 deg vertical loops
			const FVector NextFwd = NextShipQuat.GetForwardVector();
			const FVector NextUp = NextShipQuat.GetUpVector();
			const FVector HorizUpRaw = FVector::UpVector - NextFwd * NextFwd.Z;
			const float HorizSq = HorizUpRaw.SizeSquared();
			const bool bActivelyLoopingInverted = (NextUp.Z < 0.05f) && (FMath::Abs(SmoothedPitchRateDeg) > 18.0f);
			if (HorizSq > 0.04f && !bActivelyLoopingInverted)
			{
				const FVector DesiredUp = HorizUpRaw / FMath::Sqrt(HorizSq);
				const float PitchFade = FMath::Clamp((0.86f - FMath::Abs(NextFwd.Z)) / 0.36f, 0.0f, 1.0f);
				const float LevelRate = (NextUp.Z < 0.0f) ? 1.8f : 3.2f;
				const float LevelAlpha = (1.0f - FMath::Exp(-SafeDt * LevelRate)) * PitchFade;
				const float RollErrRad = FMath::Atan2(
					FVector::DotProduct(FVector::CrossProduct(NextUp, DesiredUp), NextFwd),
					FVector::DotProduct(NextUp, DesiredUp));
				NextShipQuat = (FQuat(NextFwd, RollErrRad * LevelAlpha) * NextShipQuat).GetNormalized();
			}

			if (!NextShipQuat.ContainsNaN())
			{
				ShipQuat = NextShipQuat;
			}

			if (!bLocalDead && FMath::Abs(RollCmd) > 0.01f)
			{
				PlayerVisualRollDeg += RollCmd * 175.0f * SafeDt;
				if (PlayerVisualRollDeg > 3600.0f || PlayerVisualRollDeg < -3600.0f)
				{
					PlayerVisualRollDeg = FMath::Fmod(PlayerVisualRollDeg, 360.0f);
				}
			}
			else
			{
				const float NearestLevel = FMath::RoundToFloat(PlayerVisualRollDeg / 360.0f) * 360.0f;
				PlayerVisualRollDeg = FMath::FInterpTo(PlayerVisualRollDeg, NearestLevel, SafeDt, 3.2f);
				if (FMath::Abs(PlayerVisualRollDeg - NearestLevel) < 0.15f)
				{
					PlayerVisualRollDeg = 0.0f;
				}
			}
		}
		else
		{
			const float RollStepDeg = bLocalDead ? 0.0f : (RollCmd * 150.0f * SafeDt);
			const FQuat LocalRoll = FRotator(0.0f, 0.0f, RollStepDeg).Quaternion();
			const FQuat NextShipQuat = (ShipQuat * LocalYaw * LocalPitch * LocalRoll).GetNormalized();
			if (!NextShipQuat.ContainsNaN())
			{
				ShipQuat = NextShipQuat;
			}
			PlayerVisualRollDeg = FMath::FInterpTo(PlayerVisualRollDeg, 0.0f, SafeDt, 10.0f);
		}

		const float TargetBankDeg = bCockpitView
			? FMath::Clamp(-(SmoothedYawRateDeg / BaseMaxTurnDeg) * 4.0f, -4.0f, 4.0f)
			: FMath::Clamp((SmoothedYawRateDeg / BaseMaxTurnDeg) * 70.0f, -70.0f, 70.0f);
		VisualBankDeg = FMath::FInterpTo(VisualBankDeg, TargetBankDeg, SafeDt, 6.2f);

		// Subtle cockpit inertia sway (±14 px at 1080p) driven by normalized turn rates
		const FVector2D NormRates(
			FMath::Clamp(SmoothedYawRateDeg / MaxTurnDeg, -1.0f, 1.0f),
			FMath::Clamp(SmoothedPitchRateDeg / MaxTurnDeg, -1.0f, 1.0f)
		);
		const FVector2D TargetSway(-NormRates.X * 14.0f, NormRates.Y * 10.0f);
		CockpitSwayPx = FMath::Vector2DInterpTo(CockpitSwayPx, TargetSway, SafeDt, 8.0f);

		// W / S = Cruise throttle & FreeSpace 2-style target speed matching
		const float FwdSpdCm = LocalVelocityCm.ContainsNaN()
			? 0.0f
			: FVector::DotProduct(LocalVelocityCm, ShipQuat.GetForwardVector());

		if (bMatchTargetSpeed)
		{
			const FRemoteShipState* TargetState = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
			if (!TargetState || TargetState->bIsFriendly || !TargetState->bClientAlive)
			{
				bMatchTargetSpeed = false;
			}
			else
			{
				const float EffectiveMaxSpeedCm = (bBoosting || OverdriveTimer > 0.0f) ? 40000.0f : 25000.0f;
				if (TargetState->bHasSnap && !TargetState->SnapVelocityCm.ContainsNaN() && !bHoldingW && !bHoldingS)
				{
					const float DesiredThrottle = FMath::Clamp(TargetState->SnapVelocityCm.Size() / EffectiveMaxSpeedCm, 0.0f, 1.0f);
					CruiseThrottle = FMath::FInterpTo(CruiseThrottle, DesiredThrottle, SafeDt, 6.5f);
				}

				if (bHoldingW)
				{
					ForwardCmd = 1.0f;
				}
				else if (bHoldingS)
				{
					ForwardCmd = (FwdSpdCm > 1500.0f) ? -0.60f : 0.0f;
				}
				else
				{
					ForwardCmd = CruiseThrottle;
				}
			}
		}

		if (!bMatchTargetSpeed)
		{
			if (bHoldingW)
			{
				CruiseThrottle = FMath::Clamp(CruiseThrottle + 0.60f * SafeDt, 0.0f, 1.0f);
			}
			else if (bHoldingS)
			{
				CruiseThrottle = FMath::Clamp(CruiseThrottle - 0.85f * SafeDt, 0.0f, 1.0f);
			}

			ForwardCmd = CruiseThrottle;
			if (bHoldingW)
			{
				ForwardCmd = FMath::Max(CruiseThrottle, 1.0f);
			}
			else if (bHoldingS && CruiseThrottle <= 0.01f)
			{
				ForwardCmd = -0.60f;
			}
		}

		EffectiveThrottle = FMath::FInterpTo(EffectiveThrottle, ForwardCmd, SafeDt, 7.0f);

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

			PopgunClient->SetFireInput(bFire);
			PopgunClient->SetMissileInput(bMissileQueuedThisTick);
			PopgunClient->SetBoostInput(bBoosting || OverdriveTimer > 0.0f);
			PopgunClient->SetDriftInput(bDrift);

			if (bFire && LaserFireCooldown <= 0.0f)
			{
				bShouldFireLasers = true;
			}
		}
	}

	// Exact rules-space server physics match for local velocity & RTT-aware position prediction
	if (bHasLocalPosition && !bLocalDead)
	{
		const FVector LocalMove(ForwardCmd, RightCmd, UpCmd);
		const bool bHasAnyThrust = !LocalMove.IsNearlyZero(0.01f);
		const float MaxSpeedCm = 25000.0f * ((bBoosting || OverdriveTimer > 0.0f) ? 1.6f : 1.0f);
		const FVector DesiredWorldVelCm = bHasAnyThrust
			? (ShipQuat.RotateVector(LocalMove.GetClampedToMaxSize(1.0f)) * MaxSpeedCm)
			: FVector::ZeroVector;
		const float Response = bHasAnyThrust ? 6.0f : 4.0f;

		LocalVelocityCm += (DesiredWorldVelCm - LocalVelocityCm) * FMath::Min(1.0f, Response * SafeDt);
		LocalVelocityCm = LocalVelocityCm.GetClampedToMaxSize(MaxSpeedCm);

		SimPositionCm += LocalVelocityCm * SafeDt;
		VisualCorrectionOffsetCm *= FMath::Exp(-SafeDt * 12.0f);

		if (World)
		{
			RecordPredictionSample(World->GetTimeSeconds(), SimPositionCm);
		}

		const FVector RenderPosCm = SimPositionCm + VisualCorrectionOffsetCm;
		if (!RenderPosCm.ContainsNaN())
		{
			SetActorLocation(RenderPosCm);
		}
	}
	else if (bLocalDead)
	{
		LocalVelocityCm = FVector::ZeroVector;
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
			ClientPlayerShield = 100.0f;
			ClientPlayerHp = FMath::Min(100.0f, ClientPlayerHp + 35.0f);
			if (Audio)
			{
				Audio->PlayBeaconHeal(World);
			}
		}
	}

	ReconcileEntities(SafeDt);
	UpdateLocalThrusterPlumes();
	UpdateMissileLockAndRack(SafeDt);
	StepBotVisualFire(SafeDt);
	ApplyCameraMode(SafeDt);

	if (bShouldFireLasers && !bLocalDead)
	{
		FirePlayerLaserVolley();
	}

	// Out-of-bounds check
	bOutOfBounds = bHasLocalPosition && (GetActorLocation().Size() > OutOfBoundsRadiusCm);

	// Continuous engine audio
	if (Audio && World)
	{
		const float SpeedRatio = FMath::Clamp(LocalVelocityCm.Size() / 16000.0f, 0.0f, 1.0f);
		Audio->UpdateEngineState(World, SafeDt, FMath::Abs(EffectiveThrottle), SpeedRatio, bBoosting || OverdriveTimer > 0.0f, !bLocalDead && bIsConnected);
	}

	// Sync celestial backdrop to camera
	if (GameMode && Camera)
	{
		GameMode->SyncBackdropToCamera(Camera->GetComponentLocation());
	}
}

AActor* ASpaceArenaPawn::SpawnRemoteShipActor(
	int64 EntityId,
	bool bIsBot,
	bool bIsFriendly,
	const FVector& SpawnLocation,
	TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutPlumeMats,
	TArray<FVector>& OutExhaustBaseOffsets
)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || SpawnLocation.ContainsNaN())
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

	const bool bEnemyStyle = !bIsFriendly;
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
		const FLinearColor HullColor = bEnemyStyle
			? FLinearColor(0.95f, 0.28f, 0.16f)
			: FLinearColor(0.20f, 0.85f, 0.55f);
		const FLinearColor WingColor = bEnemyStyle
			? FLinearColor(0.32f, 0.14f, 0.14f)
			: FLinearColor(0.14f, 0.34f, 0.28f);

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

	// Determine exhaust offsets & plume color (cyan/emerald for allies, fiery orange-red for hostile enemies)
	FString ModelKey = TEXT("vanguard_viper");
	if (bEnemyStyle)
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

	AttachThrusterPlumes(ShipActor, ShipRoot, Exhausts, PlumeColor, OutPlumes, OutPlumeMats, OutExhaustBaseOffsets);
	return ShipActor;
}

void ASpaceArenaPawn::ReconcileEntities(float DeltaSeconds)
{
	if (!PopgunClient)
	{
		return;
	}

	const float SafeDt = FMath::Clamp(DeltaSeconds, 0.0001f, 0.1f);
	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const TArray<FPopgunEntity> Entities = PopgunClient->GetEntities();
	const uint32 CurrentSnapTick = static_cast<uint32>(PopgunClient->GetSnapshotTick());
	const FPopgunNetStats NetStats = PopgunClient->GetNetStats();
	const float ServerTickHz = (NetStats.ServerTickHz > 0) ? static_cast<float>(NetStats.ServerTickHz) : 30.0f;
	const double NowSec = World ? World->GetTimeSeconds() : 0.0;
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
			// Server death always overrides immediately
			if (!Entity.bAlive && !bLocalDead)
			{
				TriggerLocalDeath(GetActorLocation());
			}
			else if (bLocalDead && RespawnTimer <= 0.0f && Entity.bAlive)
			{
				bLocalDead = false;
				RespawnTimer = 0.0f;
				ClientPlayerShield = 100.0f;
				ClientPlayerHp = 100.0f;
				PendingLocalDamage = 0.0f;
				PlayerShieldRegenTimer = 0.0f;
				PlayerHitIframeTimer = 0.0f;
				PlayerSpawnInvulnTimer = 1.8f;
				bMatchTargetSpeed = false;
				MissileAmmo = MaxMissiles;
				PlayerVisualRollDeg = 0.0f;
				SmoothedRollRateDeg = 0.0f;
				ResetSteeringAndCameraState(true);
				if (HullRoot)
				{
					HullRoot->SetVisibility(!bCockpitView, true);
				}
			}
			else if (!bLocalDead && Entity.bAlive)
			{
				const float ServerDrop = (LastLocalShield >= 0.0f && LastLocalHp >= 0.0f)
					? ((LastLocalShield + LastLocalHp) - (Entity.Shield + Entity.Hp))
					: 0.0f;
				const float Absorbed = FMath::Min(PendingLocalDamage, FMath::Max(0.0f, ServerDrop));
				PendingLocalDamage = FMath::Max(0.0f, PendingLocalDamage - Absorbed);
				const float Unexplained = FMath::Max(0.0f, ServerDrop - Absorbed);
				if (Unexplained > 0.25f)
				{
					DamageLocalPlayer(Unexplained, GetActorLocation(), true);
				}

				if (PendingLocalDamage <= 0.5f)
				{
					ClientPlayerShield = FMath::FInterpTo(ClientPlayerShield, Entity.Shield, SafeDt, 6.0f);
					ClientPlayerHp = FMath::FInterpTo(ClientPlayerHp, Entity.Hp, SafeDt, 6.0f);
				}
			}

			LastLocalHp = Entity.Hp;
			LastLocalShield = Entity.Shield;

			if (!Entity.bAlive || bLocalDead || Entity.PositionCm.ContainsNaN())
			{
				continue;
			}

			// RTT-aware local reconciliation: only run on newly received snapshots
			if (!bHasLocalPosition || CurrentSnapTick != LastLocalReconciledSnapTick)
			{
				LastLocalReconciledSnapTick = CurrentSnapTick;
				const float LagSec = FMath::Clamp(static_cast<float>(NetStats.RttMs) * 0.001f + 0.016f, 0.0f, 0.50f);
				const FVector HistoricalPosCm = SamplePredictionHistory(NowSec - static_cast<double>(LagSec));
				const FVector ErrorCm = Entity.PositionCm - HistoricalPosCm;
				const float SnapThresholdCm = FMath::Max(4500.0f, LocalVelocityCm.Size() * 0.30f);

				if (!bHasLocalPosition || ErrorCm.ContainsNaN() || ErrorCm.Size() > SnapThresholdCm)
				{
					SimPositionCm = Entity.PositionCm;
					VisualCorrectionOffsetCm = FVector::ZeroVector;
					ClearAndSeedPredictionHistory(NowSec, SimPositionCm);
					bHasLocalPosition = true;
				}
				else
				{
					SimPositionCm += ErrorCm;
					ShiftPredictionHistory(ErrorCm);
					VisualCorrectionOffsetCm -= ErrorCm;
				}

				const FVector RenderPosCm = SimPositionCm + VisualCorrectionOffsetCm;
				if (!RenderPosCm.ContainsNaN())
				{
					SetActorLocation(RenderPosCm);
				}
			}
			continue;
		}

		SeenRemoteIds.Add(Entity.Id);
		const bool bFriendly = (LocalTeam > 0 && Entity.Team == LocalTeam);
		FRemoteShipState& State = RemoteShips.FindOrAdd(Entity.Id);
		if (State.Actor.IsValid() && State.bIsFriendly != bFriendly)
		{
			State.Actor->Destroy();
			State.Actor.Reset();
			State.ThrusterPlumes.Reset();
			State.ThrusterMats.Reset();
			State.ExhaustBaseOffsets.Reset();
		}
		State.bIsBot = Entity.bIsBot;
		State.bIsFriendly = bFriendly;
		State.ShipId = static_cast<uint8>(FMath::Abs(Entity.Id) % 4);
		if (bFriendly && LockedTargetId == Entity.Id)
		{
			ResetMissileLock(-1);
		}

		if (!State.Actor.IsValid())
		{
			const FVector SafeSpawnPos = Entity.PositionCm.ContainsNaN() ? FVector::ZeroVector : Entity.PositionCm;
			State.Actor = SpawnRemoteShipActor(
				Entity.Id, Entity.bIsBot, bFriendly, SafeSpawnPos,
				State.ThrusterPlumes, State.ThrusterMats, State.ExhaustBaseOffsets
			);
			State.CurrSnapPosCm = SafeSpawnPos;
			State.SnapVelocityCm = FVector::ZeroVector;
			State.TimeSinceSnap = 0.0f;
			State.VisualBankDeg = 0.0f;
			State.LastUpdatedTick = CurrentSnapTick;
			State.bHasSnap = true;
			State.SmoothedQuat = FQuat::Identity;
			State.ClientShield = (Entity.Shield > 0.0f) ? Entity.Shield : 100.0f;
			State.ClientHp = (Entity.Hp > 0.0f) ? Entity.Hp : 100.0f;
			State.PendingClientDmg = 0.0f;
			State.ShieldRegenTimer = 0.0f;
			State.DeadTimer = 0.0f;
			State.LastSrvShield = Entity.Shield;
			State.LastSrvHp = Entity.Hp;
			State.bClientAlive = Entity.bAlive;
			State.bKillCountedThisLife = false;
			State.NextBotFireTime = FMath::FRandRange(0.25f, 0.65f);
		}

		if (!State.bIsFriendly)
		{
			// Always let server death win immediately for all hostile remote ships (local & server-side bots)
			if (!Entity.bAlive && State.bClientAlive)
			{
				const FVector DeathPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
				State.ClientHp = 0.0f;
				State.ClientShield = 0.0f;
				State.bClientAlive = false;
				State.DeadTimer = 3.5f;
				State.PendingClientDmg = 0.0f;
				if (State.Actor.IsValid())
				{
					State.Actor->SetActorHiddenInGame(true);
				}
				if (State.bHitByPlayer && !State.bKillCountedThisLife)
				{
					++Kills;
					State.bKillCountedThisLife = true;
					State.bHitByPlayer = false;
				}
				if (LockedTargetId == Entity.Id)
				{
					ResetMissileLock(-1);
				}
				if (!DeathPos.ContainsNaN())
				{
					SpawnExplosionVfx(DeathPos, FLinearColor(1.0f, 0.45f, 0.14f));
					if (Audio)
					{
						Audio->PlayExplosion3D(World, DeathPos, false);
					}
				}
				CameraShake = FMath::Min(0.65f, CameraShake + 0.25f);
			}
			else if (!State.bClientAlive)
			{
				State.DeadTimer = FMath::Max(0.0f, State.DeadTimer - SafeDt);
				if (State.Actor.IsValid())
				{
					State.Actor->SetActorHiddenInGame(true);
				}
				if (State.DeadTimer <= 0.0f && Entity.bAlive)
				{
					State.bClientAlive = true;
					State.ClientShield = 100.0f;
					State.ClientHp = (Entity.Hp > 0.0f) ? Entity.Hp : 100.0f;
					State.LastSrvShield = Entity.Shield;
					State.LastSrvHp = Entity.Hp;
					State.PendingClientDmg = 0.0f;
					State.ShieldRegenTimer = 0.0f;
					State.bHitByPlayer = false;
					State.bKillCountedThisLife = false;
					State.bHasSnap = false;
					State.SnapVelocityCm = FVector::ZeroVector;
					if (State.Actor.IsValid())
					{
						State.Actor->SetActorHiddenInGame(false);
						if (!Entity.PositionCm.ContainsNaN())
						{
							State.Actor->SetActorLocation(Entity.PositionCm);
						}
					}
				}
			}
			else
			{
				State.PendingClientDmg = FMath::Max(0.0f, State.PendingClientDmg - SafeDt * 8.0f);
				if (State.ShieldRegenTimer > 0.0f)
				{
					State.ShieldRegenTimer = FMath::Max(0.0f, State.ShieldRegenTimer - SafeDt);
				}
				else if (State.ClientShield < 100.0f)
				{
					State.ClientShield = FMath::Min(100.0f, State.ClientShield + 28.0f * SafeDt);
				}

				const float SrvShieldDrop = FMath::Max(0.0f, State.LastSrvShield - Entity.Shield);
				const float SrvHpDrop = FMath::Max(0.0f, State.LastSrvHp - Entity.Hp);
				const float TotalSrvDrop = SrvShieldDrop + SrvHpDrop;
				if (TotalSrvDrop > 0.5f)
				{
					const float Consumed = FMath::Min(State.PendingClientDmg, TotalSrvDrop);
					State.PendingClientDmg = FMath::Max(0.0f, State.PendingClientDmg - Consumed);
					const float ExtraDmg = TotalSrvDrop - Consumed;
					if (ExtraDmg > 0.5f)
					{
						const FVector HitPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
						DamageRemoteShip(Entity.Id, State, ExtraDmg, HitPos, false, true);
					}
				}
			}
		}
		else
		{
			// Friendly ships mirror server state
			if (State.bClientAlive && !Entity.bAlive)
			{
				const FVector DeathPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
				if (!DeathPos.ContainsNaN())
				{
					SpawnExplosionVfx(DeathPos, FLinearColor(0.20f, 1.0f, 0.65f));
					if (Audio)
					{
						Audio->PlayExplosion3D(World, DeathPos, false);
					}
				}
				if (LockedTargetId == Entity.Id)
				{
					ResetMissileLock(-1);
				}
				CameraShake = FMath::Min(0.65f, CameraShake + 0.25f);
			}
			else if (!State.bClientAlive && Entity.bAlive)
			{
				State.bHitByPlayer = false;
				State.bKillCountedThisLife = false;
				State.bHasSnap = false;
				State.SnapVelocityCm = FVector::ZeroVector;
			}
			State.bClientAlive = Entity.bAlive;
			State.ClientShield = Entity.Shield;
			State.ClientHp = Entity.Hp;
		}

		State.LastSrvShield = Entity.Shield;
		State.LastSrvHp = Entity.Hp;

		if (AActor* RemoteActor = State.Actor.Get())
		{
			RemoteActor->SetActorHiddenInGame(!State.bClientAlive);
			if (!State.bClientAlive || Entity.PositionCm.ContainsNaN())
			{
				continue;
			}

			// Snapshot-tick velocity estimation & bounded extrapolation
			if (!State.bHasSnap)
			{
				State.CurrSnapPosCm = Entity.PositionCm;
				State.SnapVelocityCm = FVector::ZeroVector;
				State.TimeSinceSnap = 0.0f;
				State.LastUpdatedTick = CurrentSnapTick;
				State.bHasSnap = true;
				RemoteActor->SetActorLocation(Entity.PositionCm);
			}
			else if (CurrentSnapTick != State.LastUpdatedTick)
			{
				const uint32 TickDelta = (CurrentSnapTick > State.LastUpdatedTick)
					? FMath::Clamp(CurrentSnapTick - State.LastUpdatedTick, 1u, 30u)
					: 1u;
				const float DtSnap = static_cast<float>(TickDelta) / ServerTickHz;
				const FVector DeltaPos = Entity.PositionCm - State.CurrSnapPosCm;

				if (DeltaPos.ContainsNaN() || DeltaPos.Size() > 50000.0f)
				{
					State.CurrSnapPosCm = Entity.PositionCm;
					State.SnapVelocityCm = FVector::ZeroVector;
					RemoteActor->SetActorLocation(Entity.PositionCm);
				}
				else
				{
					const FVector RawVel = (DeltaPos / FMath::Max(DtSnap, 0.001f)).GetClampedToMaxSize(42000.0f);
					State.SnapVelocityCm = FMath::VInterpTo(State.SnapVelocityCm, RawVel, DtSnap, 14.0f);
					State.CurrSnapPosCm = Entity.PositionCm;
				}
				State.TimeSinceSnap = 0.0f;
				State.LastUpdatedTick = CurrentSnapTick;
			}

			State.TimeSinceSnap += SafeDt;
			const FVector Extrapolated = State.CurrSnapPosCm + State.SnapVelocityCm * FMath::Min(State.TimeSinceSnap, 0.068f);
			const FVector NewRenderPos = FMath::VInterpTo(RemoteActor->GetActorLocation(), Extrapolated, SafeDt, 22.0f);
			if (!NewRenderPos.ContainsNaN())
			{
				RemoteActor->SetActorLocation(NewRenderPos);
			}

			// Gimbal-free quaternion orientation + FS2 turn-bank
			if (State.SnapVelocityCm.SizeSquared() > 62500.0f)
			{
				const FVector PrevFwd = State.SmoothedQuat.GetAxisX().GetSafeNormal();
				const FVector VelDir = State.SnapVelocityCm.GetSafeNormal();
				if (!PrevFwd.IsNearlyZero() && !VelDir.IsNearlyZero())
				{
					const float Dot = FMath::Clamp(FVector::DotProduct(PrevFwd, VelDir), -1.0f, 1.0f);
					const float AngleRad = FMath::Acos(Dot);
					const float StepRad = FMath::Min(AngleRad, 4.2f * SafeDt);

					FVector Axis = FVector::CrossProduct(PrevFwd, VelDir);
					if (Axis.SizeSquared() < 1e-6f)
					{
						Axis = State.SmoothedQuat.GetAxisZ();
					}
					else
					{
						Axis.Normalize();
					}

					if (StepRad > 1e-5f && !Axis.IsNearlyZero())
					{
						const FQuat StepQuat = (FQuat(Axis, StepRad) * State.SmoothedQuat).GetNormalized();
						if (!StepQuat.ContainsNaN())
						{
							State.SmoothedQuat = StepQuat;
						}
					}

					const FVector Fwd = State.SmoothedQuat.GetAxisX();
					if (FMath::Abs(Fwd.Z) < 0.88f && !Fwd.IsNearlyZero())
					{
						const FQuat LevelQuat = FRotationMatrix::MakeFromXZ(Fwd, FVector::UpVector).ToQuat();
						if (!LevelQuat.ContainsNaN())
						{
							State.SmoothedQuat = FQuat::Slerp(
								State.SmoothedQuat, LevelQuat, 1.0f - FMath::Exp(-SafeDt * 3.0f)
							).GetNormalized();
						}
					}

					const float SignedTurnRate = FVector::DotProduct(
						FVector::CrossProduct(PrevFwd, VelDir) / SafeDt,
						State.SmoothedQuat.GetAxisZ()
					);
					const float TargetBank = FMath::Clamp(SignedTurnRate * 20.0f, -45.0f, 45.0f);
					State.VisualBankDeg = FMath::FInterpTo(State.VisualBankDeg, TargetBank, SafeDt, 7.0f);
				}
			}
			else
			{
				// Decay bank smoothly and hold SmoothedQuat steady (never snap to zero)
				State.VisualBankDeg = FMath::FInterpTo(State.VisualBankDeg, 0.0f, SafeDt, 7.0f);
			}

			const FQuat FinalActorQuat = (State.SmoothedQuat * FRotator(0.0f, 0.0f, State.VisualBankDeg).Quaternion()).GetNormalized();
			if (!FinalActorQuat.ContainsNaN())
			{
				RemoteActor->SetActorRotation(FinalActorQuat);
			}

			// Sleek remote thruster plumes scaled by speed
			const float SpeedCm = State.SnapVelocityCm.Size();
			const float PlumeDrive = FMath::Clamp(SpeedCm / 18000.0f, 0.12f, 1.35f);
			const float PlumeRad = FMath::Clamp(0.12f + PlumeDrive * 0.03f, 0.12f, 0.16f);
			const float PlumeLen = FMath::Clamp(0.55f + PlumeDrive * 0.30f, 0.55f, 0.95f);
			for (int32 i = 0; i < State.ThrusterPlumes.Num(); ++i)
			{
				if (UStaticMeshComponent* Plume = State.ThrusterPlumes[i].Get())
				{
					Plume->SetRelativeScale3D(FVector(PlumeRad, PlumeRad, PlumeLen));
					if (State.ExhaustBaseOffsets.IsValidIndex(i))
					{
						Plume->SetRelativeLocation(State.ExhaustBaseOffsets[i] + FVector(-PlumeLen * 45.0f, 0.0f, 0.0f));
					}
				}
			}
			for (const TWeakObjectPtr<UMaterialInstanceDynamic>& WeakMat : State.ThrusterMats)
			{
				if (UMaterialInstanceDynamic* Mat = WeakMat.Get())
				{
					Mat->SetScalarParameterValue(TEXT("Intensity"), 1.4f + PlumeDrive * 1.4f);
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
		if (LockedTargetId == StaleId)
		{
			ResetMissileLock(-1);
		}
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

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaVirtualStickSteeringTest,
	"SpaceArena.Flight.VirtualStickSteering",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaVirtualStickSteeringTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	constexpr float MaxTurn = ASpaceArenaPawn::BaseMaxTurnDeg;
	constexpr float Dt60 = 1.0f / 60.0f;

	float Rates[2] = {};
	double Yaws[2] = {};
	const float Dts[2] = { Dt60, 1.0f / 120.0f };
	for (int32 r = 0; r < 2; ++r)
	{
		FVector2D Stick = FVector2D::ZeroVector;
		float YawRate = 0.0f, PitchRate = 0.0f;
		StepSteering(Stick, YawRate, PitchRate, FVector2D(0.5, 0.0), Dts[r], MaxTurn);
		const int32 Total = FMath::RoundToInt(3.0f / Dts[r]), MeasureStart = FMath::RoundToInt(1.0f / Dts[r]);
		for (int32 i = 0; i < Total; ++i)
		{
			const FVector2D Step = StepSteering(Stick, YawRate, PitchRate, FVector2D::ZeroVector, Dts[r], MaxTurn);
			if (i >= MeasureStart) { Yaws[r] += Step.X; }
		}
		Rates[r] = YawRate;
	}
	TestTrue(TEXT("Nudge then idle holds turn rate"), Rates[0] > 40.0f && Rates[0] < MaxTurn);
	TestTrue(TEXT("Sustained turn is dt-independent"),
		FMath::IsNearlyEqual(Rates[0], Rates[1], 0.5f) && FMath::IsNearlyEqual(Yaws[0], Yaws[1], 1.0));

	FVector2D Stick = FVector2D::ZeroVector;
	float YawRate = 0.0f, PitchRate = 0.0f;
	auto StepN = [&](double Dx, int32 Count)
	{
		for (int32 i = 0; i < Count; ++i) { StepSteering(Stick, YawRate, PitchRate, FVector2D(Dx, 0.0), Dt60, MaxTurn); }
	};

	StepN(10.0, 1);
	TestTrue(TEXT("Stick clamps to unit disk"), FMath::IsNearlyEqual(Stick.Size(), 1.0, 0.01));
	StepN(-0.25, 1);
	TestTrue(TEXT("Inward move reduces stick immediately"), Stick.X > 0.70 && Stick.X < 0.80);
	StepN(-0.75, 1);
	StepN(0.0, 18);
	TestTrue(TEXT("Recenter stops turning promptly"), FMath::IsNearlyZero(YawRate, 0.25f));

	StepN(10.0, 1);
	StepN(-1.5, 1);
	StepN(0.0, 15);
	TestTrue(TEXT("Reverse crosses zero and turns negatively"), Stick.X < -0.45 && YawRate < -40.0f);

	Stick = FVector2D::ZeroVector;
	YawRate = PitchRate = 0.0f;
	StepN(0.005, 8);
	TestTrue(TEXT("Fine moves accumulate inside deadzone with zero rate"), FMath::IsNearlyZero(YawRate, 1e-3f) && Stick.X > 0.03);
	StepN(0.005, 16);
	TestTrue(TEXT("Fine moves cross deadzone and turn"), YawRate > 1.0f);
	return true;
}

#endif
