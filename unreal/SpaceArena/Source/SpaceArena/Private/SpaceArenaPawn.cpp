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
#include "PopgunNativeApi.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaCli.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaMenu.h"
#include "SpaceArenaVisuals.h"
#include "UnrealClient.h"
#include "popgun_coords_math.h"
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
	constexpr float CarriersOutOfBoundsRadiusCm = 600000.0f; // 6000 m (carriers/v4)

	constexpr float FullDeflectionUeDeltaUnits = 14.0f;
	constexpr double VirtualStickDeadzone = 0.05;
	constexpr float SteeringRateTauSec = 0.028f;
	constexpr float StickRecenterTauSec = 0.14f; // FreeSpace 2-style auto-centering
	constexpr double VirtualStickCurveExponent = 1.6;

	FVector2D ApplyVirtualStickDeadzone(const FVector2D& RawStick)
	{
		const double Mag = RawStick.Size();
		if (Mag <= VirtualStickDeadzone)
		{
			return FVector2D::ZeroVector;
		}
		const double Linear = FMath::Min((Mag - VirtualStickDeadzone) / (1.0 - VirtualStickDeadzone), 1.0);
		const double Remapped = FMath::Pow(Linear, VirtualStickCurveExponent);
		return (RawStick / Mag) * Remapped;
	}

	FVector2D StepSteering(
		FVector2D& Stick,
		float& YawRateDeg,
		float& PitchRateDeg,
		const FVector2D& StickDelta,
		float SafeDt,
		float MaxTurnDeg,
		float KeyboardYawCmd = 0.0f
	)
	{
		const double RecenterDecay = FMath::Exp(-SafeDt / StickRecenterTauSec);
		for (int32 Axis = 0; Axis < 2; ++Axis)
		{
			if (StickDelta[Axis] == 0.0)
			{
				Stick[Axis] = FMath::Abs(Stick[Axis]) * RecenterDecay < 1e-4 ? 0.0 : Stick[Axis] * RecenterDecay;
			}
			else
			{
				Stick[Axis] += StickDelta[Axis];
			}
		}
		const double StickMag = Stick.Size();
		if (StickMag > 1.0)
		{
			Stick /= StickMag;
		}

		const FVector2D EffectiveStick = ApplyVirtualStickDeadzone(Stick);
		const float RateAlpha = 1.0f - FMath::Exp(-SafeDt / SteeringRateTauSec);
		const float CombinedYawNorm = FMath::Clamp(static_cast<float>(EffectiveStick.X) + KeyboardYawCmd * 0.85f, -1.0f, 1.0f);
		YawRateDeg = FMath::Lerp(YawRateDeg, CombinedYawNorm * MaxTurnDeg, RateAlpha);
		PitchRateDeg = FMath::Lerp(PitchRateDeg, static_cast<float>(EffectiveStick.Y * MaxTurnDeg), RateAlpha);

		if (EffectiveStick.IsNearlyZero() && FMath::IsNearlyZero(KeyboardYawCmd) && YawRateDeg * YawRateDeg + PitchRateDeg * PitchRateDeg < 0.0225f)
		{
			YawRateDeg = 0.0f;
			PitchRateDeg = 0.0f;
		}

		return FVector2D(YawRateDeg * SafeDt, PitchRateDeg * SafeDt);
	}

	constexpr float ShipCruiseMaxSpeedCm = 25000.0f; // 250 m/s (matches rules-space max_speed)
	constexpr float ShipBoostSpeedMultiplier = 1.6f; // 400 m/s (40000 cm/s) when boosting/overdrive
	constexpr float ShipBoostMaxSpeedCm = ShipCruiseMaxSpeedCm * ShipBoostSpeedMultiplier;

	// carriers/v3: forward-dominant 130 / 205 m/s
	constexpr float CarriersCruiseMaxSpeedCm = 13000.0f;
	constexpr float CarriersBoostSpeedMultiplier = 205.0f / 130.0f;
	constexpr float CarriersLateralThrustScale = 0.35f;
	constexpr float CarriersReverseThrustScale = 0.55f;

	float CruiseMaxSpeedCm(bool bCarriers) { return bCarriers ? CarriersCruiseMaxSpeedCm : ShipCruiseMaxSpeedCm; }
	float BoostSpeedMultiplier(bool bCarriers) { return bCarriers ? CarriersBoostSpeedMultiplier : ShipBoostSpeedMultiplier; }

	// Shaped before both StepPredictedPosition and SetSpaceMoveWorld so prediction stays identical to the server.
	FVector ShapeCarriersThrust(const FVector& LocalMove, bool bDrift)
	{
		if (bDrift)
		{
			return LocalMove;
		}
		return FVector(
			LocalMove.X < 0.0 ? LocalMove.X * CarriersReverseThrustScale : LocalMove.X,
			LocalMove.Y * CarriersLateralThrustScale,
			LocalMove.Z * CarriersLateralThrustScale);
	}

	// Viper recessed elliptical plasma aperture geometry on UE PlaneMesh (100x100 cm, normal +Z).
	// Pitch +90 maps local +Z -> -X (aft toward chase camera), local +X -> +Z (height), local +Y -> +Y (width).
	// Nozzle opening in UE cm: ~32x19 cm inner throat, ~39x25 cm outer petals; radial shader fades to 0 by r=0.96.
	constexpr float ViperPlasmaRecessCm = 2.5f;
	const FVector ViperPlasmaApertureScale(0.27f, 0.42f, 1.0f);

	void EstimateRemoteViperDrive(float SpeedCm, float& OutPower, bool& OutAfterburner, bool bCarriers = false)
	{
		const float CruiseCm = CruiseMaxSpeedCm(bCarriers);
		const float SafeSpeedCm = FMath::Max(0.0f, SpeedCm);
		if (SafeSpeedCm <= CruiseCm)
		{
			OutPower = FMath::Clamp(SafeSpeedCm / CruiseCm, 0.0f, 1.0f);
			OutAfterburner = false;
			return;
		}

		const float BoostSpanCm = FMath::Max(CruiseCm * (BoostSpeedMultiplier(bCarriers) - 1.0f), 1.0f);
		const float BoostAlpha = FMath::Clamp((SafeSpeedCm - CruiseCm) / BoostSpanCm, 0.0f, 1.0f);
		OutPower = 1.0f + BoostAlpha * 0.55f;
		OutAfterburner = SafeSpeedCm >= CruiseCm * 1.08f; // clears cruise jitter, triggers well before full boost
	}

	float EvalViperPlasmaIntensity(float Power, bool bAfterburner)
	{
		const float ClampedPower = FMath::Clamp(Power, 0.0f, 1.55f);
		return 0.55f + ClampedPower * 1.10f + (bAfterburner ? 0.50f : 0.0f);
	}

	bool HasViperPlasmaAperture(
		const TArray<TWeakObjectPtr<UStaticMeshComponent>>& Plumes,
		const UStaticMesh* PlaneMesh
	)
	{
		if (!PlaneMesh || Plumes.IsEmpty())
		{
			return false;
		}
		for (const TWeakObjectPtr<UStaticMeshComponent>& WeakPlume : Plumes)
		{
			if (const UStaticMeshComponent* Plume = WeakPlume.Get())
			{
				return Plume->GetStaticMesh() == PlaneMesh;
			}
		}
		return false;
	}

	void UpdateViperPlasmaGlow(
		const TArray<TWeakObjectPtr<UStaticMeshComponent>>& Plumes,
		const TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& Mats,
		float Power,
		bool bAfterburner
	)
	{
		const float Intensity = EvalViperPlasmaIntensity(Power, bAfterburner);
		for (int32 i = 0; i < Plumes.Num(); ++i)
		{
			UMaterialInstanceDynamic* Mat = Mats.IsValidIndex(i) ? Mats[i].Get() : nullptr;
			if (!Mat)
			{
				if (UStaticMeshComponent* Plume = Plumes[i].Get())
				{
					Mat = Cast<UMaterialInstanceDynamic>(Plume->GetMaterial(0));
				}
			}
			if (Mat)
			{
				Mat->SetScalarParameterValue(TEXT("Intensity"), Intensity);
			}
		}
	}

	void AttachThrusterPlumes(
		AActor* Owner,
		USceneComponent* Parent,
		const TArray<FVector>& ExhaustOffsets,
		const FLinearColor& PlumeColor,
		TArray<TWeakObjectPtr<UStaticMeshComponent>>& OutPlumes,
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& OutMats,
		TArray<FVector>& OutBaseOffsets,
		bool bViperPlasmaGlow = false
	)
	{
		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		if (!Owner || !Parent || !Assets)
		{
			return;
		}

		OutPlumes.Reset();
		OutMats.Reset();
		OutBaseOffsets.Reset();
		if (bViperPlasmaGlow)
		{
			if (!Assets->PlaneMesh)
			{
				return;
			}

			const FLinearColor PlasmaCoreColor(0.88f, 0.98f, 1.0f);
			const FLinearColor PlasmaHaloColor(0.08f, 0.36f, 1.0f);
			const float InitIntensity = EvalViperPlasmaIntensity(0.0f, false);

			for (const FVector& Offset : ExhaustOffsets)
			{
				UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(
					Owner, PlasmaCoreColor, PlasmaHaloColor, InitIntensity
				);
				if (!Mat)
				{
					// Skip attaching plane when material is missing so no solid fallback square renders
					continue;
				}

				UStaticMeshComponent* Aperture = NewObject<UStaticMeshComponent>(Owner);
				Aperture->SetMobility(EComponentMobility::Movable);
				Aperture->SetStaticMesh(Assets->PlaneMesh);
				Aperture->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				Aperture->SetCastShadow(false);
				Aperture->SetupAttachment(Parent);
				Aperture->SetRelativeLocation(Offset + FVector(ViperPlasmaRecessCm, 0.0f, 0.0f));
				Aperture->SetRelativeRotation(FRotator(90.0f, 0.0f, 0.0f));
				Aperture->SetRelativeScale3D(ViperPlasmaApertureScale);
				Aperture->SetMaterial(0, Mat);
				Aperture->RegisterComponent();

				OutPlumes.Add(Aperture);
				OutMats.Add(Mat);
				OutBaseOffsets.Add(Offset);
			}
			return;
		}

		if (!Assets->ConeMesh)
		{
			return;
		}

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
	float InitBaseArm = 700.0f;
	float InitBoostArm = 805.0f;
	float InitBaseZ = 195.0f;
	GetChaseCameraParamsForClass(ShipClassIndex, InitBaseArm, InitBoostArm, InitBaseZ);
	CameraBoom->TargetArmLength = InitBaseArm;
	CameraBoom->SocketOffset = FVector(0.0f, 0.0f, InitBaseZ);
	CameraBoom->bUsePawnControlRotation = false;
	CameraBoom->bDoCollisionTest = false;
	CameraBoom->bEnableCameraLag = false;
	CameraBoom->bEnableCameraRotationLag = false;

	Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Camera->SetupAttachment(CameraBoom, USpringArmComponent::SocketName);
	Camera->bUsePawnControlRotation = false;
	Camera->FieldOfView = 100.0f;

	CockpitMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("CockpitMesh"));
	CockpitMesh->SetupAttachment(Camera);
	CockpitMesh->SetRelativeLocation(FVector::ZeroVector);
	CockpitMesh->SetRelativeRotation(FRotator::ZeroRotator);
	CockpitMesh->SetRelativeScale3D(FVector::OneVector);
	CockpitMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	CockpitMesh->SetCastShadow(false);
	CockpitMesh->bDisallowNanite = true;
	CockpitMesh->SetVisibility(false, true);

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

namespace
{
	bool IsCarriersMode(const UWorld* World)
	{
		const ASpaceArenaGameMode* Mode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
		return Mode && Mode->IsCarriersLayout();
	}

	// Server carrier-hull contact for the step FromCm -> ToCm; Out* are UE cm / unit normal.
	bool SweepCarrierHull(const FVector& FromCm, const FVector& ToCm, FVector& OutPosCm, FVector& OutNormal)
	{
		const popgun_space_carrier_contact_fn Contact = FPopgunNativeApi::Get().space_carrier_contact;
		if (Contact == nullptr)
		{
			return false;
		}
		const PopgunVec3f From = popgun_ue_to_server_pos_m(FromCm.X, FromCm.Y, FromCm.Z);
		const PopgunVec3f To = popgun_ue_to_server_pos_m(ToCm.X, ToCm.Y, ToCm.Z);
		float Pos[3] = {};
		float Normal[3] = {};
		if (Contact(From.x, From.y, From.z, To.x, To.y, To.z, Pos, Normal) == 0)
		{
			return false;
		}
		const PopgunVec3d PosUe = popgun_server_to_ue_pos_cm(Pos[0], Pos[1], Pos[2]);
		const PopgunVec3d NormalUe = popgun_server_to_ue_dir(Normal[0], Normal[1], Normal[2]);
		OutPosCm = FVector(PosUe.x, PosUe.y, PosUe.z);
		OutNormal = FVector(NormalUe.x, NormalUe.y, NormalUe.z);
		return true;
	}

	// Drops only the velocity component pointing into the surface; tangential and departing motion stay.
	void RemoveInwardVelocity(FVector& VelocityCm, const FVector& Normal)
	{
		VelocityCm -= Normal * FMath::Min(0.0, FVector::DotProduct(VelocityCm, Normal));
	}

	void StepPredictedPosition(bool bCarriers, FVector& SimPositionCm, FVector& VelocityCm, const FVector& StepCm)
	{
		FVector HitPosCm, HitNormal;
		if (bCarriers && !StepCm.IsNearlyZero() && SweepCarrierHull(SimPositionCm, SimPositionCm + StepCm, HitPosCm, HitNormal))
		{
			SimPositionCm = HitPosCm;
			RemoveInwardVelocity(VelocityCm, HitNormal);
			return;
		}
		SimPositionCm += StepCm;
	}

	// Only the correction step Sim -> Sim + Error is tested; the Auth -> Sim chord may legally bend around the hull.
	// If that step hits, the authoritative side decides: sweep Auth -> target and clip there, or accept a free target.
	// Returns the delta actually applied to SimPositionCm.
	FVector ResolveSoftCorrection(
		bool bCarriers, const FVector& AuthoritativeCm, const FVector& SimPositionCm, FVector& VelocityCm, const FVector& ErrorCm)
	{
		if (!bCarriers || ErrorCm.IsNearlyZero())
		{
			return ErrorCm;
		}
		const FVector CorrectedCm = SimPositionCm + ErrorCm;
		FVector HitPosCm, HitNormal;
		if (!SweepCarrierHull(SimPositionCm, CorrectedCm, HitPosCm, HitNormal))
		{
			return ErrorCm;
		}
		if (!(CorrectedCm - AuthoritativeCm).IsNearlyZero() &&
			SweepCarrierHull(AuthoritativeCm, CorrectedCm, HitPosCm, HitNormal))
		{
			RemoveInwardVelocity(VelocityCm, HitNormal);
			return HitPosCm - SimPositionCm;
		}
		return ErrorCm;
	}

	void ClampVisualOffsetToHull(bool bCarriers, const FVector& SimPositionCm, FVector& VisualOffsetCm)
	{
		FVector HitPosCm, HitNormal;
		if (bCarriers && !VisualOffsetCm.IsNearlyZero() &&
			SweepCarrierHull(SimPositionCm, SimPositionCm + VisualOffsetCm, HitPosCm, HitNormal))
		{
			VisualOffsetCm = HitPosCm - SimPositionCm;
		}
	}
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

	if (bMenuVisible)
	{
		if (HullRoot)
		{
			HullRoot->SetVisibility(true, true);
		}
		UpdateCockpitMeshVisibility();
	}
	else
	{
		ApplyCameraMode(0.0f);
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
	UpdateCockpitMeshVisibility();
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
	OutShip.EntityKind = State->EntityKind;
	OutShip.Team = State->Team;
	OutShip.MaxHp = State->MaxHp;
	OutShip.MaxShield = State->MaxShield;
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

bool ASpaceArenaPawn::TryGetLastDamageSourcePos(FVector& OutPosCm) const
{
	if (DamageIndicatorAlpha <= 0.01f)
	{
		return false;
	}
	if (LastDamageSourceEntityId >= 0)
	{
		if (const FRemoteShipState* State = RemoteShips.Find(LastDamageSourceEntityId))
		{
			if (State->Actor.IsValid())
			{
				OutPosCm = State->Actor->GetActorLocation();
				return true;
			}
		}
	}
	if (!LastDamageSourcePosCm.IsNearlyZero())
	{
		OutPosCm = LastDamageSourcePosCm;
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
	const bool bUseLocalViperPlasmaGlow = bLoadedGlb && IsViperClass();
	AttachThrusterPlumes(
		this, HullRoot, Archetype.ExhaustOffsetsUeCm, LocalPlumeColor,
		LocalThrusterPlumes, LocalThrusterMats, LocalThrusterBaseOffsets, bUseLocalViperPlasmaGlow
	);

	if (CockpitMesh)
	{
		UStaticMesh* LoadedCockpit = IsViperClass()
			? USpaceArenaVisualAssets::LoadViperCockpitStaticMesh()
			: nullptr;
		CockpitMesh->SetStaticMesh(LoadedCockpit);
	}
	UpdateCockpitMeshVisibility();
}

void ASpaceArenaPawn::UpdateLocalThrusterPlumes()
{
	if (LocalThrusterPlumes.IsEmpty())
	{
		return;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (HasViperPlasmaAperture(LocalThrusterPlumes, Assets ? Assets->PlaneMesh.Get() : nullptr))
	{
		const bool bAfterburner = !bMenuVisible && (bBoosting || OverdriveTimer > 0.0f);
		const float Throttle01 = FMath::Clamp(EffectiveThrottle, 0.0f, 1.0f);
		const float Power = bMenuVisible
			? 0.12f
			: FMath::Clamp(Throttle01 + (bAfterburner ? 0.55f : 0.0f), 0.0f, 1.55f);
		UpdateViperPlasmaGlow(LocalThrusterPlumes, LocalThrusterMats, Power, bAfterburner);
		return;
	}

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

bool ASpaceArenaPawn::HasLoadedCockpitMesh() const
{
	return CockpitMesh != nullptr && CockpitMesh->GetStaticMesh() != nullptr;
}

bool ASpaceArenaPawn::Evaluate3DCockpitVisible(
	bool bInCockpitView,
	bool bInMenuVisible,
	bool bInLocalDead,
	int32 InShipClassIndex,
	bool bHasLoadedMesh
)
{
	return bInCockpitView && !bInMenuVisible && !bInLocalDead && ((InShipClassIndex % 4) == 0) && bHasLoadedMesh;
}

bool ASpaceArenaPawn::IsUsing3DCockpit() const
{
	return Evaluate3DCockpitVisible(bCockpitView, bMenuVisible, bLocalDead, ShipClassIndex, HasLoadedCockpitMesh());
}

FTransform ASpaceArenaPawn::GetCameraWorldTransform() const
{
	return Camera ? Camera->GetComponentTransform() : GetActorTransform();
}

float ASpaceArenaPawn::GetCameraFovDeg() const
{
	return Camera ? Camera->FieldOfView : 90.0f;
}

void ASpaceArenaPawn::GetChaseCameraParamsForClass(
	int32 InShipClassIndex,
	float& OutBaseArm,
	float& OutBoostArm,
	float& OutBaseZ
)
{
	if ((InShipClassIndex % 4) == 0)
	{
		// Pull Vanguard Viper chase camera back so both rear nozzle rims clear the bottom bar and show more arena
		OutBaseArm = 700.0f;
		OutBoostArm = 805.0f;
		OutBaseZ = 195.0f;
	}
	else
	{
		OutBaseArm = 540.0f;
		OutBoostArm = 635.0f;
		OutBaseZ = 212.0f;
	}
}

void ASpaceArenaPawn::UpdateCockpitMeshVisibility()
{
	if (!CockpitMesh)
	{
		return;
	}
	const bool bShow = IsUsing3DCockpit();
	CockpitMesh->SetVisibility(bShow, true);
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
			float BaseArm = 540.0f;
			float BoostArm = 635.0f;
			float BaseZ = 212.0f;
			GetChaseCameraParamsForClass(ShipClassIndex, BaseArm, BoostArm, BaseZ);
			CameraBoom->TargetArmLength = BaseArm;
			CameraBoom->SocketOffset = FVector(0.0f, 0.0f, BaseZ);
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

	if (bMenuVisible)
	{
		HullRoot->SetVisibility(true, true);
		UpdateCockpitMeshVisibility();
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
		UpdateCockpitMeshVisibility();
	}
	else
	{
		HullRoot->SetVisibility(!bLocalDead, true);
		UpdateCockpitMeshVisibility();
		if (!ShipVisualQuat.ContainsNaN())
		{
			HullRoot->SetRelativeRotation(ShipVisualQuat);
		}

		float BaseArm = 540.0f;
		float BoostArm = 635.0f;
		float BaseZ = 212.0f;
		GetChaseCameraParamsForClass(ShipClassIndex, BaseArm, BoostArm, BaseZ);

		const float NormYaw = FMath::Clamp(SmoothedYawRateDeg / BaseMaxTurnDeg, -1.0f, 1.0f);
		const float NormPitch = FMath::Clamp(SmoothedPitchRateDeg / BaseMaxTurnDeg, -1.0f, 1.0f);
		const float TargetArm = bBoosting ? BoostArm : BaseArm;
		// Shift camera into the turn so the hull swings off-center with its nose leading across the frame
		const FVector TargetOffset(0.0f, NormYaw * 125.0f, BaseZ + NormPitch * 28.0f);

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

void ASpaceArenaPawn::CycleTarget(bool bNearestUnderReticle, bool bPlayAudio, SpaceArenaAssault::ETargetFilter Filter)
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
		if (!IsHostileTargetSelectable(State) || !SpaceArenaAssault::MatchesTargetFilter(State.EntityKind, Filter))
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
		if (Filter == SpaceArenaAssault::ETargetFilter::All)
		{
			ResetMissileLock(-1);
		}
		if (bPlayAudio && Audio)
		{
			Audio->PlayLockDenied(World);
		}
		return;
	}

	HostileIds.Sort();

	int64 NextTargetId = -1;
	const int32 CurrentIdx = HostileIds.IndexOfByKey(LockedTargetId);
	if (bNearestUnderReticle || LockedTargetId < 0 || CurrentIdx == INDEX_NONE)
	{
		NextTargetId = (BestReticleId >= 0) ? BestReticleId : HostileIds[0];
	}
	else
	{
		const int32 NextIdx = (CurrentIdx + 1) % HostileIds.Num();
		NextTargetId = HostileIds[NextIdx];
	}

	if (LockedTargetId != NextTargetId)
	{
		ResetMissileLock(NextTargetId);
	}
	bManualTargetPinned = !bNearestUnderReticle && NextTargetId >= 0;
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
	if (TargetState && !TargetState->bIsFriendly && TargetState->bClientAlive && !SpaceArenaAssault::IsSubsystem(TargetState->EntityKind))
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
	DamageIndicatorAlpha = FMath::Max(0.0f, DamageIndicatorAlpha - SafeDt * 1.4f);
	FlakWarningAlpha = FMath::Max(0.0f, FlakWarningAlpha - SafeDt * 0.85f);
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
	else if (!IsCarriersAssault())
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
	if (GameMode && bIsConnected)
	{
		GameMode->SyncServerMap(PopgunClient->GetMapName(), PopgunClient->GetMapHash());
	}
	if (bIsConnected && !bWasConnected)
	{
		bWasConnected = true;
		if (GameMode)
		{
			GameMode->NotifyServerSessionStarted();
		}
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
	if (GameMode && GameMode->ConsumeCarrierSpawnFacingReset())
	{
		// Carriers spawn faces world +X (Aurora) or toward Aurora (Bastion)
		ApplyLaunchFacing();
		LocalVelocityCm = FVector::ZeroVector;
		ResetSteeringAndCameraState(true);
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
		UpdateCockpitMeshVisibility();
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
			CycleTarget(
				false,
				true,
				IsCarriersAssault() ? SpaceArenaAssault::ETargetFilter::ShipsOnly : SpaceArenaAssault::ETargetFilter::All
			);
		}

		if (PC->WasInputKeyJustPressed(EKeys::R) && IsCarriersAssault())
		{
			CycleTarget(false, true, SpaceArenaAssault::ETargetFilter::SubsystemsOnly);
		}

		if (PC->WasInputKeyJustPressed(EKeys::Y))
		{
			bManualTargetPinned = false;
			CycleTarget(true, true, SpaceArenaAssault::ETargetFilter::All);
		}

		if (PC->WasInputKeyJustPressed(EKeys::H))
		{
			CyclePriorityThreat();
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

		// A / D = Banked Airplane Turn Left / Right (feeds yaw + automatic bank)
		float TurnCmd = 0.0f;
		if (!bLocalDead)
		{
			if (PC->IsInputKeyDown(EKeys::A))
			{
				TurnCmd -= 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::D))
			{
				TurnCmd += 1.0f;
			}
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
			MaxTurnDeg,
			TurnCmd
		);

		const FQuat LocalYaw(FVector::UpVector, FMath::DegreesToRadians(SteerStepDeg.X));
		const FQuat LocalPitch(FVector::RightVector, FMath::DegreesToRadians(-SteerStepDeg.Y));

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
				const float LevelRate = bCockpitView
					? ((NextUp.Z < 0.0f) ? 1.0f : 1.2f)
					: ((NextUp.Z < 0.0f) ? 1.8f : 3.2f);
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
			PlayerVisualRollDeg = FMath::FInterpTo(PlayerVisualRollDeg, 0.0f, SafeDt, 8.0f);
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
				const float EffectiveMaxSpeedCm = CruiseMaxSpeedCm(GameMode && GameMode->IsCarriersLayout()) * ((bBoosting || OverdriveTimer > 0.0f) ? BoostSpeedMultiplier(GameMode && GameMode->IsCarriersLayout()) : 1.0f);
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

		if (GameMode && GameMode->IsCarriersLayout())
		{
			const FVector Shaped = ShapeCarriersThrust(FVector(ForwardCmd, RightCmd, UpCmd), PC->IsInputKeyDown(EKeys::LeftAlt));
			ForwardCmd = Shaped.X;
			RightCmd = Shaped.Y;
			UpCmd = Shaped.Z;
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

			if (GameMode && GameMode->IsCarriersLayout())
			{
				// Carriers aim is a full 3D direction; TryFireHomingMissile latches the ordnance target across the 20 Hz send window.
				const FVector Origin = GetActorLocation();
				if (!bMissileQueuedThisTick)
				{
					LatchedTorpedoAimTimerSec = FMath::Max(0.0f, LatchedTorpedoAimTimerSec - DeltaSeconds);
				}
				const FVector AimPoint = LatchedTorpedoAimTimerSec > 0.0f ? LatchedTorpedoAimWorld : GetAimConvergenceWorld();
				PopgunClient->SetAimInput(SpaceArenaAssault::EncodeAimOctahedral(SafeUnitDir(AimPoint - Origin, GetGimbalAimDirWorld())));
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
		const bool bCarriers = GameMode && GameMode->IsCarriersLayout();
		const float MaxSpeedCm = CruiseMaxSpeedCm(bCarriers) * ((bBoosting || OverdriveTimer > 0.0f) ? BoostSpeedMultiplier(bCarriers) : 1.0f);
		const FVector DesiredWorldVelCm = bHasAnyThrust
			? (ShipQuat.RotateVector(LocalMove.GetClampedToMaxSize(1.0f)) * MaxSpeedCm)
			: FVector::ZeroVector;
		const float Response = bHasAnyThrust ? 6.0f : 4.0f;

		LocalVelocityCm += (DesiredWorldVelCm - LocalVelocityCm) * FMath::Min(1.0f, Response * SafeDt);
		LocalVelocityCm = LocalVelocityCm.GetClampedToMaxSize(MaxSpeedCm);

		StepPredictedPosition(bCarriers, SimPositionCm, LocalVelocityCm, LocalVelocityCm * SafeDt);
		VisualCorrectionOffsetCm *= FMath::Exp(-SafeDt * 12.0f);
		ClampVisualOffsetToHull(bCarriers, SimPositionCm, VisualCorrectionOffsetCm);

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
	const float ActiveOutOfBoundsRadiusCm = IsCarriersMode(World) ? CarriersOutOfBoundsRadiusCm : OutOfBoundsRadiusCm;
	bOutOfBounds = bHasLocalPosition && (GetActorLocation().Size() > ActiveOutOfBoundsRadiusCm);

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
	FString ModelKey;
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
	else if (bIsBot)
	{
		ModelKey = TEXT("vanguard_ally");
	}
	else
	{
		ModelKey = USpaceArenaVisualAssets::GetShipArchetype(RemoteShipId).ModelKey;
	}
	const TArray<FVector> Exhausts = USpaceArenaVisualAssets::GetExhaustOffsetsUeCm(ModelKey);
	const FLinearColor PlumeColor = bIsFriendly
		? FLinearColor(0.20f, 1.0f, 0.55f)
		: FLinearColor(1.0f, 0.34f, 0.12f);

	const bool bIsRemoteViper = bLoadedGlb && (ModelKey == TEXT("vanguard_viper"));
	AttachThrusterPlumes(
		ShipActor, ShipRoot, Exhausts, PlumeColor, OutPlumes, OutPlumeMats, OutExhaustBaseOffsets, bIsRemoteViper
	);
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
	const bool bCarriers = IsCarriersMode(World);

	// First pass: locate local player team/id
	for (const FPopgunEntity& Entity : Entities)
	{
		if (Entity.bIsOwn && Entity.Character <= SpaceArenaAssault::Bomber)
		{
			LocalEntityId = Entity.Id;
			LocalTeam = Entity.Team;
			break;
		}
	}

	if (bCarriers)
	{
		if (bPendingLaunchFacing)
		{
			ApplyLaunchFacing();
		}
		UpdateAssaultState(Entities, SafeDt);
	}

	for (const FPopgunEntity& Entity : Entities)
	{
		if (Entity.bIsOwn && Entity.Character <= SpaceArenaAssault::Bomber)
		{
			// Server death always overrides immediately
			if (!Entity.bAlive && !bLocalDead)
			{
				TriggerLocalDeath(GetActorLocation());
			}
			else if (bLocalDead && RespawnTimer <= 0.0f && Entity.bAlive)
			{
				if (bCarriers)
				{
					ApplyLaunchFacing();
					MissileCooldown = 0.0f;
					TorpedoAmmo = SpaceArenaAssault::MaxTorpedoes;
					TorpedoCooldown = 0.0f;
					// Respawn must not inherit pre-death motion or history; the next reconcile re-seeds it.
					bHasLocalPosition = false;
					LocalVelocityCm = FVector::ZeroVector;
					VisualCorrectionOffsetCm = FVector::ZeroVector;
					PredictionHistoryHead = 0;
					PredictionHistoryCount = 0;
				}
				bLocalDead = false;
				RespawnTimer = 0.0f;
				ClientPlayerShield = 100.0f;
				ClientPlayerHp = 100.0f;
				PendingLocalDamage = 0.0f;
				PlayerShieldRegenTimer = 0.0f;
				PlayerHitIframeTimer = 0.0f;
				PlayerSpawnInvulnTimer = 1.8f;
				bMatchTargetSpeed = false;
				MissileAmmo = GetMaxMissiles();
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
					const FVector LocalPosCm = GetActorLocation();
					bool bFlak = false;
					if (IsCarriersAssault())
					{
						int32 ThreatTurrets = 0;
						int64 NearestTurretId = -1;
						FVector NearestTurretPos = FVector::ZeroVector;
						double BestDistSq = DBL_MAX;
						for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
						{
							const FRemoteShipState& S = Entry.Value;
							if (!S.bClientAlive || S.bIsFriendly || S.EntityKind != SpaceArenaAssault::Turret || !S.Actor.IsValid())
							{
								continue;
							}
							const FVector TurretPos = S.Actor->GetActorLocation();
							if (!SpaceArenaAssault::IsInFlakEnvelopeCm(TurretPos, LocalPosCm))
							{
								continue;
							}
							++ThreatTurrets;
							const double DistSq = FVector::DistSquared(TurretPos, LocalPosCm);
							if (DistSq < BestDistSq)
							{
								BestDistSq = DistSq;
								NearestTurretId = Entry.Key;
								NearestTurretPos = TurretPos;
							}
						}
						if (SpaceArenaAssault::IsLikelyFlakDamage(Unexplained, ThreatTurrets))
						{
							bFlak = true;
							LastDamageSourceEntityId = NearestTurretId;
							LastDamageSourcePosCm = NearestTurretPos;
							DamageIndicatorAlpha = 1.0f;
							FlakWarningAlpha = 1.0f;
						}
					}
					if (!bFlak)
					{
						// Attribute non-flak server-reconciled damage to nearest live enemy ship so directional arc still fires
						double BestDistSq = 120000.0 * 120000.0;
						for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
						{
							const FRemoteShipState& S = Entry.Value;
							if (!S.bClientAlive || S.bIsFriendly || SpaceArenaAssault::IsSubsystem(S.EntityKind) || !S.Actor.IsValid())
							{
								continue;
							}
							const FVector EnemyPos = S.Actor->GetActorLocation();
							const double DistSq = FVector::DistSquared(EnemyPos, LocalPosCm);
							if (DistSq < BestDistSq)
							{
								BestDistSq = DistSq;
								LastDamageSourceEntityId = Entry.Key;
								LastDamageSourcePosCm = EnemyPos;
								DamageIndicatorAlpha = 1.0f;
							}
						}
					}
					DamageLocalPlayer(Unexplained, LocalPosCm, true, bFlak);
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
					const FVector AppliedCm = ResolveSoftCorrection(bCarriers, Entity.PositionCm, SimPositionCm, LocalVelocityCm, ErrorCm);
					SimPositionCm += AppliedCm;
					ShiftPredictionHistory(AppliedCm);
					VisualCorrectionOffsetCm -= AppliedCm;
				}

				ClampVisualOffsetToHull(bCarriers, SimPositionCm, VisualCorrectionOffsetCm);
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
		if (State.Actor.IsValid() && (State.bIsFriendly != bFriendly || State.EntityKind != Entity.Character))
		{
			State.Actor->Destroy();
			State.Actor.Reset();
			State.ThrusterPlumes.Reset();
			State.ThrusterMats.Reset();
			State.ExhaustBaseOffsets.Reset();
			State.Objective = SpaceArenaAssault::FObjectiveVisual();
		}
		State.bIsBot = Entity.bIsBot;
		State.bIsFriendly = bFriendly;
		State.EntityKind = Entity.Character;
		State.Team = Entity.Team;
		State.MaxHp = SpaceArenaAssault::MaxHp(Entity.Character);
		State.MaxShield = (Entity.Character <= SpaceArenaAssault::Bomber) ? 100.0f : 0.0f;
		State.ShipId = static_cast<uint8>(FMath::Abs(Entity.Id) % 4);
		if (bFriendly && LockedTargetId == Entity.Id)
		{
			ResetMissileLock(-1);
		}

		if (!State.Actor.IsValid())
		{
			const FVector SafeSpawnPos = Entity.PositionCm.ContainsNaN() ? FVector::ZeroVector : Entity.PositionCm;
			if (bCarriers && Entity.Character > SpaceArenaAssault::Bomber)
			{
				State.Actor = SpaceArenaAssault::SpawnObjectiveActor(World, Entity.Character, bFriendly, SafeSpawnPos, State.Objective);
			}
			else
			{
				State.Actor = SpawnRemoteShipActor(
					Entity.Id, Entity.bIsBot, bFriendly, SafeSpawnPos,
					State.ThrusterPlumes, State.ThrusterMats, State.ExhaustBaseOffsets
				);
				if (State.Actor.IsValid() && bCarriers && Entity.Character == SpaceArenaAssault::Bomber)
				{
					State.Actor->SetActorScale3D(FVector(1.45f));
				}
			}
			State.CurrSnapPosCm = SafeSpawnPos;
			State.SnapVelocityCm = FVector::ZeroVector;
			State.TimeSinceSnap = 0.0f;
			State.VisualBankDeg = 0.0f;
			State.LastUpdatedTick = CurrentSnapTick;
			State.bHasSnap = true;
			State.SmoothedQuat = FQuat::Identity;
			const bool bShieldedKind = Entity.Character <= SpaceArenaAssault::Bomber;
			State.ClientShield = !bShieldedKind ? 0.0f : ((Entity.Shield > 0.0f) ? Entity.Shield : 100.0f);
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

		if (!State.bIsFriendly && !bCarriers)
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
			// Friendly ships (and every ship on carriers) mirror server state.
			// Server-confirmed hitmarkers and kill credit on Carriers: attribute enemy HP/shield drops to the local player.
			if (bCarriers && !State.bIsFriendly && State.bHasSnap)
			{
				const float SrvShieldDrop = FMath::Max(0.0f, State.LastSrvShield - Entity.Shield);
				const float SrvHpDrop = FMath::Max(0.0f, State.LastSrvHp - Entity.Hp);
				if (SrvShieldDrop > 0.25f || SrvHpDrop > 0.25f)
				{
					const bool bRecentLaser = (NowSec - LastPlayerLaserFireWorldTimeSec) <= 0.40;
					const bool bRecentOrdnance = (NowSec - LastPlayerOrdnanceFireWorldTimeSec) <= 12.0;
					const bool bRecentBoltHitThis = (LastPlayerBoltHitTargetId == Entity.Id)
						&& ((NowSec - LastPlayerBoltHitWorldTimeSec) <= 0.45);
					const bool bOrdnanceTargetThis = bRecentOrdnance && (LastPlayerOrdnanceTargetId == Entity.Id);
					bool bNearAimRay = false;
					if (bRecentLaser && bHasLocalPosition)
					{
						const FVector LocalPos = GetActorLocation();
						const FVector TargetPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
						if (!LocalPos.ContainsNaN() && !TargetPos.ContainsNaN())
						{
							const FVector ToTarget = TargetPos - LocalPos;
							const float DistCm = ToTarget.Size();
							if (DistCm <= 82000.0f && DistCm > 1.0f)
							{
								const FVector AimDir = GetGimbalAimDirWorld();
								const FVector DirToTarget = ToTarget / DistCm;
								const float CosAngle = FVector::DotProduct(AimDir, DirToTarget);
								const float RadiusMargin = SpaceArenaAssault::HitRadiusCm(Entity.Character) + 800.0f;
								const float PerpDist = FVector::CrossProduct(ToTarget, AimDir).Size();
								bNearAimRay = (CosAngle > 0.96f) || (CosAngle > 0.0f && PerpDist <= RadiusMargin);
							}
						}
					}
					const bool bLockedAndRecentFire = (LockedTargetId == Entity.Id) && (bRecentLaser || bRecentOrdnance);
					if (bRecentBoltHitThis || bOrdnanceTargetThis || bNearAimRay || bLockedAndRecentFire)
					{
						const bool bShieldHit = (Entity.Character <= SpaceArenaAssault::Bomber)
							&& ((SrvShieldDrop > 0.25f && SrvHpDrop <= 0.25f) || Entity.Shield > 0.5f);
						const SpaceArenaAssault::EHitFeedback Feedback = SpaceArenaAssault::ClassifyHit(Entity.Character, bShieldHit);
						const TCHAR* Label = TEXT("HULL HIT");
						switch (Entity.Character)
						{
						case SpaceArenaAssault::ShieldGen: Label = TEXT("SHIELD GEN HIT"); break;
						case SpaceArenaAssault::Turret:    Label = TEXT("TURRET HIT"); break;
						case SpaceArenaAssault::Core:      Label = TEXT("CORE HIT"); break;
						case SpaceArenaAssault::Torpedo:   Label = TEXT("TORPEDO HIT"); break;
						default:                           Label = bShieldHit ? TEXT("SHIELD HIT") : TEXT("HULL HIT"); break;
						}
						RegisterHitFeedback(Feedback, Label);
						if (Entity.Character <= SpaceArenaAssault::Bomber)
						{
							State.bHitByPlayer = true;
						}
						if (Audio)
						{
							if (SpaceArenaAssault::IsSubsystem(Entity.Character))
							{
								Audio->PlayCapitalShipHit(World, true, false);
							}
							else
							{
								Audio->PlayEnemyShipHit(World, bShieldHit, Entity.Character == SpaceArenaAssault::Bomber);
							}
						}
					}
				}
			}

			if (State.bClientAlive && !Entity.bAlive)
			{
				const FVector DeathPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
				if (!DeathPos.ContainsNaN())
				{
					SpawnExplosionVfx(DeathPos, State.bIsFriendly ? FLinearColor(0.20f, 1.0f, 0.65f) : FLinearColor(1.0f, 0.45f, 0.14f));
					if (Audio)
					{
						Audio->PlayExplosion3D(World, DeathPos, false);
					}
				}
				if (!State.bIsFriendly && State.bHitByPlayer && !State.bKillCountedThisLife && Entity.Character <= SpaceArenaAssault::Bomber)
				{
					++Kills;
					State.bKillCountedThisLife = true;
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
			State.ClientShield = Entity.Character <= SpaceArenaAssault::Bomber ? Entity.Shield : 0.0f;
			State.ClientHp = Entity.Hp;
		}

		State.LastSrvShield = Entity.Shield;
		State.LastSrvHp = Entity.Hp;

		if (AActor* RemoteActor = State.Actor.Get())
		{
			const bool bWreckStaysVisible = bCarriers && SpaceArenaAssault::IsSubsystem(Entity.Character);
			RemoteActor->SetActorHiddenInGame(!State.bClientAlive && !bWreckStaysVisible);
			if (bWreckStaysVisible)
			{
				SpaceArenaAssault::UpdateObjectiveVisual(
					State.Objective, Entity.Character, State.MaxHp > 0.0f ? State.ClientHp / State.MaxHp : 1.0f,
					State.bClientAlive, static_cast<float>(NowSec)
				);
				if (State.bClientAlive && State.ClientHp < State.MaxHp * 0.66f && NowSec >= State.NextDamageSparkTime)
				{
					State.NextDamageSparkTime = static_cast<float>(NowSec) + 0.45f;
					SpawnHitSparks(RemoteActor->GetActorLocation() + FVector(0.0f, 0.0f, SpaceArenaAssault::HitRadiusCm(Entity.Character) * 0.6f), FLinearColor(1.0f, 0.6f, 0.2f), 3);
				}
				continue;
			}
			if (!State.bClientAlive || Entity.PositionCm.ContainsNaN())
			{
				continue;
			}

			if (bCarriers && State.ClientHp < State.MaxHp * 0.6f && NowSec >= State.NextDamageSparkTime
				&& Entity.Character <= SpaceArenaAssault::Bomber)
			{
				const bool bBurning = State.ClientHp < State.MaxHp * 0.25f;
				State.NextDamageSparkTime = static_cast<float>(NowSec) + (bBurning ? 0.18f : 0.5f);
				SpawnHitSparks(
					RemoteActor->GetActorLocation(),
					bBurning ? FLinearColor(1.0f, 0.28f, 0.05f) : FLinearColor(1.0f, 0.8f, 0.3f),
					bBurning ? 3 : 1
				);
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
					if (!bCarriers && FMath::Abs(Fwd.Z) < 0.88f && !Fwd.IsNearlyZero())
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

			// Remote thruster visuals: Viper uses recessed plasma aperture glow; non-Viper keeps legacy cones
			if (!State.ThrusterPlumes.IsEmpty())
			{
				const float SpeedCm = State.SnapVelocityCm.Size();
				const USpaceArenaVisualAssets* VisualAssets = GetDefault<USpaceArenaVisualAssets>();
				if (HasViperPlasmaAperture(State.ThrusterPlumes, VisualAssets ? VisualAssets->PlaneMesh.Get() : nullptr))
				{
					float RemotePower = 0.0f;
					bool bRemoteAfterburner = false;
					EstimateRemoteViperDrive(SpeedCm, RemotePower, bRemoteAfterburner, IsCarriersMode(World));
					UpdateViperPlasmaGlow(State.ThrusterPlumes, State.ThrusterMats, RemotePower, bRemoteAfterburner);
				}
				else
				{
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
	auto Run = [&](FVector2D& Stick, float& YawRate, float& PitchRate, const FVector2D& Delta, int32 Count)
	{
		for (int32 i = 0; i < Count; ++i) { StepSteering(Stick, YawRate, PitchRate, Delta, Dt60, MaxTurn); }
	};

	FVector2D Stick = FVector2D::ZeroVector;
	float YawRate = 0.0f, PitchRate = 0.0f;
	Run(Stick, YawRate, PitchRate, FVector2D(10.0, -10.0), 1);
	TestTrue(TEXT("Stick clamps to unit disk"), FMath::IsNearlyEqual(Stick.Size(), 1.0, 0.01));
	Run(Stick, YawRate, PitchRate, FVector2D(10.0, -10.0), 30);
	TestTrue(TEXT("Full deflection gives full turn rate"), FMath::IsNearlyEqual(YawRate, MaxTurn * 0.7071f, 2.0f));

	float PrevMag = Stick.Size();
	bool bMonotonic = true;
	for (int32 i = 0; i < 60; ++i)
	{
		Run(Stick, YawRate, PitchRate, FVector2D::ZeroVector, 1);
		bMonotonic &= Stick.Size() <= PrevMag;
		PrevMag = Stick.Size();
	}
	TestTrue(TEXT("Deflection decays smoothly toward zero after 1 s idle"), bMonotonic && Stick.Size() < 0.01 && FMath::IsNearlyZero(YawRate, 0.25f));
	Run(Stick, YawRate, PitchRate, FVector2D::ZeroVector, 60);
	TestTrue(TEXT("Residual deflection snaps to zero"), Stick.IsZero());

	Stick = FVector2D::ZeroVector;
	YawRate = PitchRate = 0.0f;
	Run(Stick, YawRate, PitchRate, FVector2D(0.04, 0.0), 1);
	Run(Stick, YawRate, PitchRate, FVector2D::ZeroVector, 20);
	TestTrue(TEXT("Sub-detent deflection gives zero turn rate"), YawRate == 0.0f);

	Stick = FVector2D(0.5, 0.5);
	Run(Stick, YawRate, PitchRate, FVector2D(0.1, 0.0), 1);
	TestTrue(TEXT("Idle axis decays while active axis holds"), Stick.Y < 0.5 && Stick.X > 0.55);

	const FVector Local(1.0, 1.0, 1.0);
	const FVector Shaped = ShapeCarriersThrust(Local, false);
	TestTrue(TEXT("Carriers non-drift attenuates strafe, keeps forward"), Shaped.Equals(FVector(1.0, 0.35, 0.35), 1e-4));
	TestTrue(TEXT("Carriers reverse is attenuated"), FMath::IsNearlyEqual(ShapeCarriersThrust(FVector(-1.0, 0.0, 0.0), false).X, -0.55, 1e-4));
	TestTrue(TEXT("Carriers drift keeps full strafe"), ShapeCarriersThrust(Local, true).Equals(Local));
	TestTrue(TEXT("Carriers cruise 130 m/s, boost 205 m/s"),
		FMath::IsNearlyEqual(CruiseMaxSpeedCm(true), 13000.0f) &&
		FMath::IsNearlyEqual(CruiseMaxSpeedCm(true) * BoostSpeedMultiplier(true), 20500.0f, 0.1f) &&
		FMath::IsNearlyEqual(CruiseMaxSpeedCm(false), 25000.0f));

	// Keyboard A/D banked airplane turn: D (+1) turns right cleanly, combined mouse+D stays clamped
	Stick = FVector2D::ZeroVector;
	YawRate = 0.0f;
	PitchRate = 0.0f;
	for (int32 Step = 0; Step < 20; ++Step)
	{
		StepSteering(Stick, YawRate, PitchRate, FVector2D::ZeroVector, 1.0f / 60.0f, 118.0f, 1.0f);
	}
	TestTrue(TEXT("Holding D turns right with positive yaw rate"), YawRate > 40.0f);
	const float DOnlyYaw = YawRate;
	Stick = FVector2D(1.0, 0.0);
	for (int32 Step = 0; Step < 30; ++Step)
	{
		StepSteering(Stick, YawRate, PitchRate, FVector2D(0.5, 0.0), 1.0f / 60.0f, 118.0f, 1.0f);
	}
	TestTrue(TEXT("Combined mouse + D yaw is clamped to max turn rate"), YawRate <= 118.5f && YawRate >= DOnlyYaw);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaViperCockpitAndChaseRegressionTest,
	"SpaceArena.Visuals.ViperCockpitAndChaseRegression",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaViperCockpitAndChaseRegressionTest::RunTest(const FString& Parameters)
{
	// 1. Viper exhaust offsets are exact UE cm; Ally and non-Viper keep their own offsets
	const TArray<FVector> ViperExhausts = USpaceArenaVisualAssets::GetExhaustOffsetsUeCm(TEXT("vanguard_viper"));
	TestEqual(TEXT("Viper has 2 exhaust nozzles"), ViperExhausts.Num(), 2);
	if (ViperExhausts.Num() == 2)
	{
		TestTrue(TEXT("Viper left exhaust matches exact UE cm"),
			ViperExhausts[0].Equals(FVector(-130.92f, -46.04f, 1.44f), 0.01f));
		TestTrue(TEXT("Viper right exhaust matches exact UE cm"),
			ViperExhausts[1].Equals(FVector(-130.92f, 46.04f, 1.44f), 0.01f));
	}

	const TArray<FVector> AllyExhausts = USpaceArenaVisualAssets::GetExhaustOffsetsUeCm(TEXT("vanguard_ally"));
	TestEqual(TEXT("Ally has 2 exhaust nozzles"), AllyExhausts.Num(), 2);
	if (AllyExhausts.Num() == 2)
	{
		TestFalse(TEXT("Ally exhausts do not inherit Viper offsets"),
			AllyExhausts[0].Equals(FVector(-130.92f, -46.04f, 1.44f), 1.0f));
	}

	const TArray<FVector> NovaExhausts = USpaceArenaVisualAssets::GetExhaustOffsetsUeCm(TEXT("vanguard_nova"));
	TestEqual(TEXT("Nova has 2 exhaust nozzles"), NovaExhausts.Num(), 2);
	if (NovaExhausts.Num() == 2)
	{
		TestFalse(TEXT("Nova exhausts do not inherit Viper offsets"),
			NovaExhausts[0].Equals(FVector(-130.92f, -46.04f, 1.44f), 1.0f));
	}

	// 2. Chase camera pulls Viper back while preserving other classes
	float ViperBaseArm = 0.0f, ViperBoostArm = 0.0f, ViperBaseZ = 0.0f;
	ASpaceArenaPawn::GetChaseCameraParamsForClass(0, ViperBaseArm, ViperBoostArm, ViperBaseZ);
	TestTrue(TEXT("Viper chase arm pulled back > 650cm"), ViperBaseArm >= 680.0f && ViperBoostArm > ViperBaseArm);

	float NovaBaseArm = 0.0f, NovaBoostArm = 0.0f, NovaBaseZ = 0.0f;
	ASpaceArenaPawn::GetChaseCameraParamsForClass(1, NovaBaseArm, NovaBoostArm, NovaBaseZ);
	TestTrue(TEXT("Non-Viper chase defaults preserved"),
		FMath::IsNearlyEqual(NovaBaseArm, 540.0f, 0.1f)
		&& FMath::IsNearlyEqual(NovaBoostArm, 635.0f, 0.1f)
		&& FMath::IsNearlyEqual(NovaBaseZ, 212.0f, 0.1f));

	// 3. 3D cockpit visibility gating across menu, death, class, view mode, and missing mesh
	TestTrue(TEXT("Viper live cockpit with loaded mesh shows 3D cockpit"),
		ASpaceArenaPawn::Evaluate3DCockpitVisible(true, false, false, 0, true));
	TestFalse(TEXT("Chase view hides 3D cockpit"),
		ASpaceArenaPawn::Evaluate3DCockpitVisible(false, false, false, 0, true));
	TestFalse(TEXT("Menu visible hides 3D cockpit"),
		ASpaceArenaPawn::Evaluate3DCockpitVisible(true, true, false, 0, true));
	TestFalse(TEXT("Local death hides 3D cockpit"),
		ASpaceArenaPawn::Evaluate3DCockpitVisible(true, false, true, 0, true));
	TestFalse(TEXT("Non-Viper class hides 3D cockpit"),
		ASpaceArenaPawn::Evaluate3DCockpitVisible(true, false, false, 1, true));
	TestFalse(TEXT("Assetless fallback (no loaded mesh) hides 3D cockpit"),
		ASpaceArenaPawn::Evaluate3DCockpitVisible(true, false, false, 0, false));

	// 4. Cockpit mesh loader never falls back to ConeMesh
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UStaticMesh* CockpitMeshAsset = USpaceArenaVisualAssets::LoadViperCockpitStaticMesh();
	if (Assets && Assets->ConeMesh)
	{
		TestTrue(TEXT("Cockpit loader returns nullptr or real mesh, never ConeMesh"),
			CockpitMeshAsset != Assets->ConeMesh.Get());
	}

	// 5. Viper recessed plasma aperture glow: brightness-only power response, aft-facing recessed elliptical PlaneMesh
	const float IdleIntensity = EvalViperPlasmaIntensity(0.0f, false);
	const float CruiseIntensity = EvalViperPlasmaIntensity(1.0f, false);
	const float BoostIntensity = EvalViperPlasmaIntensity(1.55f, true);

	TestTrue(TEXT("Viper idle plasma glow is restrained but visible"), IdleIntensity >= 0.40f && IdleIntensity <= 0.70f);
	TestTrue(TEXT("Viper cruise plasma glow is visibly stronger than idle"), CruiseIntensity > IdleIntensity * 2.2f);
	TestTrue(TEXT("Viper boost plasma glow exceeds full cruise"), BoostIntensity > CruiseIntensity * 1.4f);
	TestTrue(TEXT("Viper aperture plane is recessed forward inside nozzle"), ViperPlasmaRecessCm > 0.0f);
	TestTrue(TEXT("Viper aperture plane matches horizontally elliptical nozzle width > height"),
		ViperPlasmaApertureScale.Y > ViperPlasmaApertureScale.X && ViperPlasmaApertureScale.X > 0.15f);

	// Pitch +90 maps PlaneMesh local +Z (normal) to -X (aft toward chase camera), +X -> +Z (height), +Y -> +Y (width)
	const FQuat ApertureQuat = FRotator(90.0f, 0.0f, 0.0f).Quaternion();
	const FVector ApertureNormal = ApertureQuat.RotateVector(FVector(0.0f, 0.0f, 1.0f));
	TestTrue(TEXT("Viper aperture plane normal faces aft (-X)"), ApertureNormal.Equals(FVector(-1.0f, 0.0f, 0.0f), 0.001f));

	// 6. Remote Viper speed-to-drive estimate matches 250 m/s cruise and 400 m/s boost caps
	float RemotePower = -1.0f;
	bool bRemoteBoost = true;
	EstimateRemoteViperDrive(0.0f, RemotePower, bRemoteBoost);
	TestTrue(TEXT("Remote Viper 0 m/s is idle and not boosted"), FMath::IsNearlyEqual(RemotePower, 0.0f, 0.001f) && !bRemoteBoost);

	EstimateRemoteViperDrive(15000.0f, RemotePower, bRemoteBoost);
	TestTrue(TEXT("Remote Viper 150 m/s is mid-cruise and not boosted"), FMath::IsNearlyEqual(RemotePower, 0.6f, 0.001f) && !bRemoteBoost);

	EstimateRemoteViperDrive(ShipCruiseMaxSpeedCm, RemotePower, bRemoteBoost);
	TestTrue(TEXT("Remote Viper 250 m/s max cruise is 1.0 power and not boosted"), FMath::IsNearlyEqual(RemotePower, 1.0f, 0.001f) && !bRemoteBoost);

	EstimateRemoteViperDrive(ShipCruiseMaxSpeedCm + 1000.0f, RemotePower, bRemoteBoost);
	TestFalse(TEXT("Remote Viper 260 m/s minor overshoot does not falsely trigger boost"), bRemoteBoost);

	EstimateRemoteViperDrive(ShipBoostMaxSpeedCm, RemotePower, bRemoteBoost);
	TestTrue(TEXT("Remote Viper 400 m/s boost reaches full 1.55 power and afterburner"), FMath::IsNearlyEqual(RemotePower, 1.55f, 0.001f) && bRemoteBoost);

	// 7. Spawned PlaneMesh identity gate prevents falling through to legacy cone stretching & keeps geometry fixed
	if (Assets && Assets->PlaneMesh && Assets->ConeMesh)
	{
		UStaticMeshComponent* FallbackCone = NewObject<UStaticMeshComponent>(GetTransientPackage());
		FallbackCone->SetStaticMesh(Assets->ConeMesh);
		TArray<TWeakObjectPtr<UStaticMeshComponent>> ConePlumes = { FallbackCone };
		TestFalse(TEXT("Legacy/fallback ConeMesh does not trigger Viper plasma aperture path"),
			HasViperPlasmaAperture(ConePlumes, Assets->PlaneMesh.Get()));

		UStaticMeshComponent* AperturePlane = NewObject<UStaticMeshComponent>(GetTransientPackage());
		AperturePlane->SetStaticMesh(Assets->PlaneMesh);
		const FVector InitLoc(-128.42f, -46.04f, 1.44f);
		AperturePlane->SetRelativeLocation(InitLoc);
		AperturePlane->SetRelativeScale3D(ViperPlasmaApertureScale);
		TArray<TWeakObjectPtr<UStaticMeshComponent>> PlanePlumes = { AperturePlane };
		TestTrue(TEXT("Spawned PlaneMesh passes Viper plasma aperture identity gate"),
			HasViperPlasmaAperture(PlanePlumes, Assets->PlaneMesh.Get()));

		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> NullMats = { nullptr };
		UpdateViperPlasmaGlow(PlanePlumes, NullMats, 1.55f, true);
		TestTrue(TEXT("Viper plasma update is brightness-only and never stretches plane scale"),
			AperturePlane->GetRelativeScale3D().Equals(ViperPlasmaApertureScale, 0.0001f));
		TestTrue(TEXT("Viper plasma update never shifts recessed plane location"),
			AperturePlane->GetRelativeLocation().Equals(InitLoc, 0.0001f));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierHullPredictionTest,
	"SpaceArena.Carriers.HullPrediction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierHullPredictionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (!TestTrue(TEXT("popgun_ffi is loaded with popgun_space_carrier_contact"), Api.IsLoaded() && Api.space_carrier_contact != nullptr))
	{
		return false;
	}

	// v4 Aurora hangar: carrier origin UE (-1985, -80, -915) m, interior y -158..-42, inboard wall y -42..-36, open exit at +X.
	auto Hangar = [](double X, double Y, double Z) { return FVector(-1985.0 + X, -80.0 + Y, -915.0 + Z) * 100.0; };
	const FVector Inside = Hangar(0.0, -100.0, 100.0);
	constexpr float Dt = 1.0f / 60.0f;

	FVector Sim = Inside;
	FVector Vel(25000.0, 0.0, 0.0);
	StepPredictedPosition(true, Sim, Vel, Hangar(200.0, -100.0, 100.0) - Inside);
	TestTrue(TEXT("Open +X exit is not blocked"), Sim.Equals(Hangar(200.0, -100.0, 100.0), 0.01) && Vel.X == 25000.0);

	Sim = Inside;
	Vel = FVector(25000.0, 25000.0, 0.0);
	StepPredictedPosition(true, Sim, Vel, Hangar(0.0, -20.0, 100.0) - Inside);
	TestTrue(TEXT("Step across the whole inboard wall stays on the hangar side"), Sim.Y < Hangar(0.0, -42.0, 0.0).Y);
	TestTrue(TEXT("Inward velocity is removed, tangential kept"), FMath::IsNearlyZero(Vel.Y, 0.01) && Vel.X == 25000.0);

	Sim = Inside;
	Vel = FVector(25000.0, -25000.0, 0.0);
	StepPredictedPosition(true, Sim, Vel, Vel * Dt);
	TestTrue(TEXT("Departing velocity is untouched"), Vel.Equals(FVector(25000.0, -25000.0, 0.0), 0.01));

	FVector HitPos, HitNormal;
	TestTrue(TEXT("Zero step inside the ejection radius reports contact"),
		SweepCarrierHull(Hangar(0.0, -40.0, 100.0), Hangar(0.0, -40.0, 100.0), HitPos, HitNormal));

	// A correction that points through the wall must stop on the server's side.
	Vel = FVector(0.0, 25000.0, 0.0);
	const FVector ThroughWall = Hangar(0.0, -20.0, 100.0) - Inside;
	const FVector Applied = ResolveSoftCorrection(true, Inside, Inside, Vel, ThroughWall);
	TestTrue(TEXT("Soft correction keeps the server's side of the wall"), (Inside + Applied).Y < Hangar(0.0, -42.0, 0.0).Y);

	// Legal path around the exit: the Auth -> Sim chord clips the hull, but the correction step itself is free.
	const FVector AroundAuth = Hangar(170.0, -150.0, 100.0);
	const FVector AroundSim = Hangar(200.0, -175.0, 100.0);
	FVector AroundVel(1000.0, 2000.0, 0.0);
	const FVector ZeroApplied = ResolveSoftCorrection(true, AroundAuth, AroundSim, AroundVel, FVector::ZeroVector);
	TestTrue(TEXT("Zero correction is untouched and keeps velocity"),
		ZeroApplied.IsZero() && AroundVel.Equals(FVector(1000.0, 2000.0, 0.0), 0.01));
	const FVector SmallError(100.0, 0.0, 0.0);
	const FVector SmallApplied = ResolveSoftCorrection(true, AroundAuth, AroundSim, AroundVel, SmallError);
	TestTrue(TEXT("1m +X correction past the exit is applied in full without velocity change"),
		SmallApplied.Equals(SmallError, 0.01) && AroundVel.Equals(FVector(1000.0, 2000.0, 0.0), 0.01));

	// Sim sits on the wrong side of the wall; a correction back to the server's free side must not be vetoed.
	const FVector WrongSideSim = Hangar(0.0, -20.0, 100.0);
	FVector WrongSideVel(0.0, 25000.0, 0.0);
	const FVector BackToServer = Inside - WrongSideSim;
	const FVector BackApplied = ResolveSoftCorrection(true, Inside, WrongSideSim, WrongSideVel, BackToServer);
	TestTrue(TEXT("Correction across the wall to the server's free side is allowed"),
		BackApplied.Equals(BackToServer, 0.01));

	FVector Offset = ThroughWall;
	ClampVisualOffsetToHull(true, Inside, Offset);
	TestTrue(TEXT("Visual smoothing cannot tunnel through the wall"), (Inside + Offset).Y < Hangar(0.0, -42.0, 0.0).Y);

	Sim = Inside;
	Vel = FVector(0.0, 25000.0, 0.0);
	const FVector LegacyStep = Hangar(0.0, -20.0, 100.0) - Inside;
	StepPredictedPosition(false, Sim, Vel, LegacyStep);
	Offset = LegacyStep;
	ClampVisualOffsetToHull(false, Inside, Offset);
	TestTrue(TEXT("Legacy layout ignores the hull"),
		Sim.Equals(Inside + LegacyStep, 0.01) && Vel.Y == 25000.0 && Offset.Equals(LegacyStep, 0.01)
		&& ResolveSoftCorrection(false, Inside, Inside, Vel, LegacyStep).Equals(LegacyStep, 0.01));
	return true;
}

#endif
