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

namespace SpaceArenaCarriers
{
	bool IsInEitherCarrierHangarCm(const FVector& WorldPosCm);
}

namespace
{
	const TCHAR* ConfigSection = TEXT("SpaceArena");

	constexpr float OutOfBoundsRadiusCm = 300000.0f; // 3000 m (legacy arena)

	// Mouse-aim: the mouse moves an aim point inside a cone around the nose; the ship turns to put its nose on it.
	// The stick is that aim offset normalized to the cone, so it drains to zero as the ship catches up (no centring needed).
	constexpr float FullDeflectionUeDeltaUnits = 20.0f;
	constexpr float AimConeDeg = 30.0f;
	constexpr float AimChaseGainPerSec = 4.5f;
	constexpr float SteeringRateTauSec = 0.08f;
	// Aim point parked at the cone edge keeps the ship turning at max rate, so long turns need no mouse travel.
	constexpr double EdgeHoldStick = 0.95;

	constexpr float ShipRollRateDeg = 108.0f;

	// Proportional closure speed matching toward a 60 m standoff distance.
	constexpr float MatchSpeedStandoffCm = 6000.0f;
	constexpr float MatchSpeedClosureGainPerSec = 1.0f;

	float ComputeShipRollRad(const FQuat& Quat)
	{
		const FVector Fwd = Quat.GetForwardVector();
		const FVector RefUp = (FMath::Abs(Fwd.Z) > 0.99) ? FVector::RightVector : FVector::UpVector;
		const FVector RightBase = FVector::CrossProduct(RefUp, Fwd).GetSafeNormal();
		const FVector UpBase = FVector::CrossProduct(Fwd, RightBase).GetSafeNormal();
		const FVector Right = Quat.GetRightVector();
		return FMath::Atan2(
			static_cast<float>(-FVector::DotProduct(Right, UpBase)),
			static_cast<float>(FVector::DotProduct(Right, RightBase))
		);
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

		const FVector2D OffsetDeg = Stick * AimConeDeg;
		FVector2D DesiredRate = OffsetDeg * AimChaseGainPerSec;
		const double DesiredMag = DesiredRate.Size();
		if (DesiredMag > MaxTurnDeg)
		{
			DesiredRate *= MaxTurnDeg / DesiredMag;
		}
		const float RateAlpha = 1.0f - FMath::Exp(-SafeDt / SteeringRateTauSec);
		YawRateDeg = FMath::Lerp(YawRateDeg, static_cast<float>(DesiredRate.X), RateAlpha);
		PitchRateDeg = FMath::Lerp(PitchRateDeg, static_cast<float>(DesiredRate.Y), RateAlpha);

		// Never turn past the aim point: a step that would overshoot (or runs against it) consumes only the remaining offset
		auto ClampToOffset = [](float Step, double Remaining)
		{
			return (Step * Remaining <= 0.0) ? 0.0f : static_cast<float>(FMath::Sign(Remaining) * FMath::Min(FMath::Abs(static_cast<double>(Step)), FMath::Abs(Remaining)));
		};
		const FVector2D Step(ClampToOffset(YawRateDeg * SafeDt, OffsetDeg.X), ClampToOffset(PitchRateDeg * SafeDt, OffsetDeg.Y));
		if (FMath::IsNearlyZero(Step.X)) { YawRateDeg = 0.0f; }
		if (FMath::IsNearlyZero(Step.Y)) { PitchRateDeg = 0.0f; }
		if (Stick.Size() >= EdgeHoldStick)
		{
			return Step;
		}
		Stick -= Step / AimConeDeg;
		if (Stick.IsNearlyZero(1e-4))
		{
			Stick = FVector2D::ZeroVector;
		}
		return Step;
	}

	constexpr float ShipCruiseMaxSpeedCm = 25000.0f; // 250 m/s (matches rules-space max_speed)
	constexpr float ShipBoostSpeedMultiplier = 1.6f; // 400 m/s (40000 cm/s) when boosting/overdrive
	constexpr float ShipBoostMaxSpeedCm = ShipCruiseMaxSpeedCm * ShipBoostSpeedMultiplier;

	constexpr float CarriersLateralThrustScale = 0.35f;
	constexpr float CarriersReverseThrustScale = 0.55f;

	float CruiseMaxSpeedCm(bool bCarriers) { return bCarriers ? SpaceArenaServerRules::Get().MaxSpeedCm : ShipCruiseMaxSpeedCm; }
	float BoostSpeedMultiplier(bool bCarriers) { return bCarriers ? SpaceArenaServerRules::Get().BoostMultiplier : ShipBoostSpeedMultiplier; }

	// Carriers-only turn agility multiplier from speed fraction f = currentSpeed / normalMaxSpeed:
	// 1.15 in [0.5, 0.7], smoothly down to 1.0 at f <= 0.3 and 0.92 at f >= 1.0.
	float ComputeCarriersTurnSweetSpotFactor(float SpeedFraction)
	{
		if (!FMath::IsFinite(SpeedFraction) || SpeedFraction <= 0.3f)
		{
			return 1.0f;
		}
		if (SpeedFraction < 0.5f)
		{
			return FMath::Lerp(1.0f, 1.15f, (SpeedFraction - 0.3f) / 0.2f);
		}
		if (SpeedFraction <= 0.7f)
		{
			return 1.15f;
		}
		if (SpeedFraction < 1.0f)
		{
			return FMath::Lerp(1.15f, 0.92f, (SpeedFraction - 0.7f) / 0.3f);
		}
		return 0.92f;
	}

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
		const PopgunClient* NativeClient = SpaceArenaAssault::GetActiveNativeClient();
		if (Contact == nullptr || NativeClient == nullptr)
		{
			return false;
		}
		const PopgunVec3f From = popgun_ue_to_server_pos_m(FromCm.X, FromCm.Y, FromCm.Z);
		const PopgunVec3f To = popgun_ue_to_server_pos_m(ToCm.X, ToCm.Y, ToCm.Z);
		float Pos[3] = {};
		float Normal[3] = {};
		if (Contact(NativeClient, From.x, From.y, From.z, To.x, To.y, To.z, Pos, Normal) != 1u)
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

	// Returns inward normal impact speed in m/s (0 when no hull contact occurred).
	float StepPredictedPosition(bool bCarriers, FVector& SimPositionCm, FVector& VelocityCm, const FVector& StepCm)
	{
		FVector HitPosCm, HitNormal;
		if (bCarriers && !StepCm.IsNearlyZero() && SweepCarrierHull(SimPositionCm, SimPositionCm + StepCm, HitPosCm, HitNormal))
		{
			const float InwardSpeedMps = static_cast<float>(FMath::Max(0.0, -FVector::DotProduct(VelocityCm, HitNormal))) * 0.01f;
			SimPositionCm = HitPosCm;
			RemoveInwardVelocity(VelocityCm, HitNormal);
			return InwardSpeedMps;
		}
		SimPositionCm += StepCm;
		return 0.0f;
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

	SpaceArenaAssault::SetActiveNativeClient(nullptr);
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
	if (PlasmaBoltPoolActor.IsValid())
	{
		PlasmaBoltPoolActor->Destroy();
		PlasmaBoltPoolActor.Reset();
	}
	PlasmaBoltPool.Reset();
	ActivePlasmaBoltSlots.Reset();
	PlasmaImpactPool.Reset();
	bHasReconciledPlasmaSnapshot = false;
	bWasInHullContact = false;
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
	if (bMenuVisible)
	{
		bShowControlsOverlay = false;
	}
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
	LastWelcomedPlayerId = 0;
	MissileAmmo = 0;
	TorpedoAmmo = 0;
	bHasReceivedServerAmmo = false;
	SpaceArenaServerRules::Reset();
	OwnDockPhase = SpaceArenaDock::DockPhaseNone;
	bOwnExteriorDockApproach = false;
	bHasServerDockPose = false;
	bHasLastOwnServerPos = false;
	EstimatedOwnServerVelCm = FVector::ZeroVector;
	OwnGearAlpha = 0.0f;
	OwnGearSettleCm = 0.0f;
	LandingCinematicSec = -1.0f;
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
		if (!State.bClientAlive || !State.Actor.IsValid() || SpaceArenaAssault::IsProjectile(State.EntityKind))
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
	const float MaxS = SpaceArenaServerRules::Get().MaxShield;
	return bLocalDead ? 0.0f : FMath::Clamp(ClientPlayerShield, 0.0f, MaxS > 0.0f ? MaxS : 100.0f);
}

float ASpaceArenaPawn::GetDisplayedPlayerHp() const
{
	const float MaxH = SpaceArenaServerRules::Get().MaxHull;
	return bLocalDead ? 0.0f : FMath::Clamp(ClientPlayerHp, 0.0f, MaxH > 0.0f ? MaxH : 100.0f);
}

bool ASpaceArenaPawn::GetOwnShieldQuads(float OutFrac[4]) const
{
	if (!PopgunClient || bLocalDead)
	{
		return false;
	}
	FPopgunEntity LocalEntity;
	if (!PopgunClient->TryGetLocalEntity(LocalEntity))
	{
		return false;
	}
	const uint32 ShotByte = static_cast<uint32>(LocalEntity.ShotSeq) & 0xFFu;
	const uint32 WeaponByte = static_cast<uint32>(LocalEntity.Weapon) & 0xFFu;
	if (ShotByte == 0u && WeaponByte == 0u && LocalEntity.Shield > 1.0f)
	{
		return false;
	}
	constexpr float InvMax = 1.0f / 15.0f;
	OutFrac[0] = static_cast<float>((ShotByte >> 4) & 0x0Fu) * InvMax;
	OutFrac[1] = static_cast<float>(ShotByte & 0x0Fu) * InvMax;
	OutFrac[2] = static_cast<float>((WeaponByte >> 4) & 0x0Fu) * InvMax;
	OutFrac[3] = static_cast<float>(WeaponByte & 0x0Fu) * InvMax;
	return true;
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
		switch (State->EntityKind)
		{
		case SpaceArenaAssault::ShieldGen: return TEXT("Shield Gen");
		case SpaceArenaAssault::Turret:    return TEXT("Turret");
		case SpaceArenaAssault::Engine:    return TEXT("Engine");
		case SpaceArenaAssault::Core:      return TEXT("Carrier Core");
		case SpaceArenaAssault::Torpedo:   return TEXT("Torpedo");
		default: break;
		}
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

namespace
{
	// Server holds a landed ship's centre this far above the pad (ship radius 4 m + 0.25 m clearance).
	constexpr float LandedPadDepthCm = 425.0f;

	FBox GetHullLocalBounds(const UStaticMesh* HullMesh)
	{
		if (HullMesh)
		{
			const FBox Box = HullMesh->GetBoundingBox();
			if (Box.IsValid && !Box.GetExtent().IsNearlyZero())
			{
				return Box;
			}
		}
		return FBox(FVector(-130.0f, -120.0f, -30.0f), FVector(120.0f, 120.0f, 40.0f));
	}

	// Tricycle gear sized from the hull bounds: short raked oleo legs under the belly. The hull
	// visually settles by OutSettleDropCm when landed so the skids meet the pad, instead of
	// standing on 4 m stilts to reach the server's collision-radius hover height.
	USceneComponent* BuildLandingGearComponents(
		AActor* OwnerActor,
		USceneComponent* ParentComp,
		const USpaceArenaVisualAssets* VisualAssets,
		const FBox& HullBounds,
		float& OutSettleDropCm
	)
	{
		OutSettleDropCm = 0.0f;
		if (!OwnerActor || !ParentComp || !VisualAssets || !VisualAssets->CylinderMesh || !VisualAssets->CubeMesh)
		{
			return nullptr;
		}

		USceneComponent* GearRoot = NewObject<USceneComponent>(OwnerActor);
		if (!GearRoot)
		{
			return nullptr;
		}
		const FVector Ext = HullBounds.GetExtent();
		const float Size = FMath::Clamp(Ext.X / 200.0f, 0.8f, 2.0f);
		const float BellyZ = HullBounds.Min.Z + 4.0f * Size;
		const float LegLen = 95.0f * Size;
		OutSettleDropCm = FMath::Max(0.0f, LandedPadDepthCm + BellyZ - LegLen);

		GearRoot->SetMobility(EComponentMobility::Movable);
		GearRoot->SetupAttachment(ParentComp);
		GearRoot->SetRelativeLocation(FVector(0.0f, 0.0f, BellyZ));
		GearRoot->SetRelativeRotation(FRotator::ZeroRotator);
		GearRoot->SetRelativeScale3D(FVector(1.0f, 1.0f, 0.01f));
		GearRoot->RegisterComponent();

		const FLinearColor Gunmetal(0.07f, 0.08f, 0.10f);
		const FLinearColor Chrome(0.62f, 0.66f, 0.72f);
		const FLinearColor Accent(0.95f, 0.42f, 0.06f);
		const FLinearColor PadColor(0.14f, 0.15f, 0.17f);
		const FLinearColor BayColor(0.03f, 0.03f, 0.04f);

		auto Part = [&](UStaticMesh* Mesh, const FLinearColor& Color, const FVector& Scale, const FRotator& Rot, const FVector& Loc)
		{
			USpaceArenaVisualAssets::CreateColoredMeshComponent(OwnerActor, GearRoot, Mesh, Color, Scale, Rot, Loc);
		};
		UStaticMesh* Cyl = VisualAssets->CylinderMesh;
		UStaticMesh* Cube = VisualAssets->CubeMesh;
		UStaticMesh* Ball = VisualAssets->SphereMesh ? VisualAssets->SphereMesh.Get() : Cube;

		// RakeSign tilts the leg forward (+1, nose) or aft (-1, mains) so the stance reads as sprung.
		auto AddLeg = [&](const FVector& Mount, float RakeSign, float Girth)
		{
			const float Rake = 14.0f * RakeSign;
			const FRotator LegRot(-Rake, 0.0f, 0.0f);
			const FVector Down = LegRot.RotateVector(FVector(0.0f, 0.0f, -1.0f));
			const FVector Knee = Mount + Down * (LegLen * 0.52f);
			const FVector Foot = Mount + Down * (LegLen - 6.0f * Size);
			const float G = Girth * Size;

			// Open bay: dark recess plus two doors hinged outboard.
			Part(Cube, BayColor, FVector(0.34f * G, 0.24f * G, 0.03f), FRotator::ZeroRotator, Mount + FVector(0.0f, 0.0f, 1.0f));
			for (const float Side : { -1.0f, 1.0f })
			{
				Part(Cube, Gunmetal, FVector(0.34f * G, 0.02f, 0.16f * G), FRotator(0.0f, 0.0f, 0.0f),
					Mount + FVector(0.0f, Side * 13.0f * G, -8.0f * G));
			}
			Part(Ball, Gunmetal, FVector(0.13f * G), FRotator::ZeroRotator, Mount);
			// Upper strut + chrome oleo piston + orange torque-link collar.
			Part(Cyl, Gunmetal, FVector(0.12f * G, 0.12f * G, LegLen * 0.0054f), LegRot, (Mount + Knee) * 0.5f);
			Part(Cyl, Chrome, FVector(0.075f * G, 0.075f * G, LegLen * 0.0046f), LegRot, (Knee + Foot) * 0.5f);
			Part(Cyl, Accent, FVector(0.15f * G, 0.15f * G, 0.05f * G), LegRot, Knee);
			// Diagonal drag brace from the bay edge to the knee.
			const FVector BraceTop = Mount + FVector(-RakeSign * 26.0f * G, 0.0f, -2.0f);
			const FVector BraceVec = Knee - BraceTop;
			const FRotator BraceRot = FRotationMatrix::MakeFromZ(BraceVec.GetSafeNormal()).Rotator();
			Part(Cyl, Gunmetal, FVector(0.04f * G, 0.04f * G, BraceVec.Size() * 0.01f), BraceRot, (BraceTop + Knee) * 0.5f);
			// Ankle and wide skid pad.
			Part(Ball, Chrome, FVector(0.09f * G), FRotator::ZeroRotator, Foot);
			Part(Cube, PadColor, FVector(0.46f * G, 0.30f * G, 0.06f * Size), FRotator::ZeroRotator, Foot + FVector(0.0f, 0.0f, -3.0f * Size));
			Part(Cube, Accent, FVector(0.40f * G, 0.04f, 0.02f * Size), FRotator::ZeroRotator, Foot + FVector(0.0f, 0.0f, 0.5f * Size));
		};

		const float NoseX = HullBounds.Min.X + (HullBounds.Max.X - HullBounds.Min.X) * 0.74f;
		const float MainX = HullBounds.Min.X + (HullBounds.Max.X - HullBounds.Min.X) * 0.30f;
		const float MainY = FMath::Max(60.0f * Size, Ext.Y * 0.40f);
		AddLeg(FVector(NoseX, 0.0f, 0.0f), 1.0f, 0.9f);
		AddLeg(FVector(MainX, -MainY, 0.0f), -1.0f, 1.15f);
		AddLeg(FVector(MainX, MainY, 0.0f), -1.0f, 1.15f);

		GearRoot->SetVisibility(false, true);
		return GearRoot;
	}

	bool IsLandedOnPad(bool bCarriers, uint8 Aux)
	{
		return bCarriers && SpaceArenaDock::DecodeDockPhase(Aux) == SpaceArenaDock::DockPhaseLanded && (Aux & 0x04u) == 0;
	}

	void ApplyLandingGearVisual(USceneComponent* GearRoot, float Alpha, bool bParentVisible)
	{
		if (!GearRoot)
		{
			return;
		}
		const float ClampedAlpha = FMath::Clamp(Alpha, 0.0f, 1.0f);
		const bool bShowGear = bParentVisible && (ClampedAlpha > 0.01f);
		GearRoot->SetRelativeScale3D(FVector(1.0f, 1.0f, FMath::Max(0.01f, ClampedAlpha)));
		GearRoot->SetVisibility(bShowGear, true);
	}
}

bool ASpaceArenaPawn::IsInOwnHangar() const
{
	if (!IsCarriersAssault() || bLocalDead || !bHasLocalPosition)
	{
		return false;
	}
	const FVector PosCm = GetActorLocation();
	return SpaceArenaCarriers::IsInEitherCarrierHangarCm(PosCm)
		&& SpaceArenaAssault::IsInResupplyZone(LocalTeam, PosCm);
}

bool ASpaceArenaPawn::CanRequestDock() const
{
	if (!IsCarriersAssault() || bLocalDead || !bHasLocalPosition)
	{
		return false;
	}
	if (OwnDockPhase != SpaceArenaDock::DockPhaseNone)
	{
		return true;
	}
	const auto CanDockFn = FPopgunNativeApi::Get().space_can_request_dock;
	const struct PopgunClient* NativeClient = PopgunClient ? PopgunClient->GetNativeClient() : SpaceArenaAssault::GetActiveNativeClient();
	if (CanDockFn != nullptr && NativeClient != nullptr)
	{
		const FVector PosCm = GetActorLocation();
		const PopgunVec3f ServerPos = popgun_ue_to_server_pos_m(PosCm.X, PosCm.Y, PosCm.Z);
		return CanDockFn(NativeClient, static_cast<uint8>(LocalTeam), ServerPos.x, ServerPos.y, ServerPos.z) == 1u;
	}
	return IsInOwnHangar();
}

void ASpaceArenaPawn::RebuildOwnShipVisual()
{
	if (USceneComponent* OldGearRoot = OwnLandingGearRoot.Get())
	{
		TArray<USceneComponent*> GearChildren;
		OldGearRoot->GetChildrenComponents(true, GearChildren);
		for (USceneComponent* Child : GearChildren)
		{
			if (Child)
			{
				Child->DestroyComponent();
			}
		}
		OldGearRoot->DestroyComponent();
	}
	OwnLandingGearRoot.Reset();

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
	OwnLandingGearRoot = BuildLandingGearComponents(
		this, HullRoot, Assets, GetHullLocalBounds(bLoadedGlb ? ShipMesh : nullptr), OwnGearSettleMaxCm
	);
	ApplyLandingGearVisual(OwnLandingGearRoot.Get(), OwnGearAlpha, bMenuVisible || (!bCockpitView && !bLocalDead));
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
	return VirtualSteerStick;
}

FVector ASpaceArenaPawn::GetMouseAimPointWorld() const
{
	const FVector LocalDir = FRotator(VirtualSteerStick.Y * AimConeDeg, VirtualSteerStick.X * AimConeDeg, 0.0).Vector();
	return GetActorLocation() + ShipQuat.RotateVector(LocalDir) * 100000.0;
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
	return Evaluate3DCockpitVisible(bCockpitView && !IsLandingCinematicActive(), bMenuVisible, bLocalDead, ShipClassIndex, HasLoadedCockpitMesh());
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

void ASpaceArenaPawn::StepLandingCinematic(float DeltaSeconds)
{
	if (!IsLandingCinematicActive())
	{
		return;
	}
	constexpr float HoldAfterTouchdownSec = 1.8f;
	constexpr float MaxDurationSec = 15.0f;
	LandingCinematicSec += DeltaSeconds;
	if (OwnDockPhase == SpaceArenaDock::DockPhaseLanded)
	{
		LandingCinematicLandedSec += DeltaSeconds;
	}
	const bool bAborted = OwnDockPhase == SpaceArenaDock::DockPhaseNone;
	if (bAborted || bLocalDead || bMenuVisible || !IsCarriersAssault()
		|| LandingCinematicLandedSec > HoldAfterTouchdownSec || LandingCinematicSec > MaxDurationSec)
	{
		// Deliberate cut back to the normal view rather than a 140-degree swing.
		LandingCinematicSec = -1.0f;
		ChaseCamQuat = ShipQuat;
		if (CameraBoom && Camera)
		{
			float BaseArm = 540.0f;
			float BoostArm = 635.0f;
			float BaseZ = 212.0f;
			GetChaseCameraParamsForClass(ShipClassIndex, BaseArm, BoostArm, BaseZ);
			CameraBoom->TargetOffset = FVector::ZeroVector;
			CameraBoom->TargetArmLength = BaseArm;
			CameraBoom->SocketOffset = FVector(0.0f, 0.0f, BaseZ);
			Camera->SetFieldOfView(76.0f);
		}
	}
}

// Pulls the camera out above the ship while autoland sets it down on the pad.
void ASpaceArenaPawn::ApplyLandingCinematicCamera(float SafeDt)
{
	HullRoot->SetVisibility(true, true);
	HullRoot->SetRelativeLocation(FVector(0.0f, 0.0f, -OwnGearSettleCm));
	if (!ShipQuat.ContainsNaN())
	{
		HullRoot->SetRelativeRotation(ShipQuat);
	}
	ApplyLandingGearVisual(OwnLandingGearRoot.Get(), OwnGearAlpha, true);
	UpdateCockpitMeshVisibility();

	// Low rear three-quarter view on a long lens: a high, close, wide-angle camera reads as a miniature, so the
	// camera sinks to just above deck level and looks slightly up at the ship as it settles.
	const float Ease = FMath::SmoothStep(0.0f, 8.0f, LandingCinematicSec);
	const float ShipYaw = ShipQuat.Rotator().Yaw;
	const FQuat TargetQuat = FRotator(FMath::Lerp(-10.0f, 3.0f, Ease), ShipYaw + FMath::Lerp(32.0f, 42.0f, Ease), 0.0f).Quaternion();
	ChaseCamQuat = FQuat::Slerp(ChaseCamQuat, TargetQuat, 1.0f - FMath::Exp(-SafeDt * 1.6f)).GetNormalized();
	if (!ChaseCamQuat.ContainsNaN())
	{
		CameraBoom->SetRelativeRotation(ChaseCamQuat);
	}
	CameraBoom->TargetArmLength = FMath::FInterpTo(CameraBoom->TargetArmLength, 1800.0f, SafeDt, 1.0f);
	CameraBoom->SocketOffset = FMath::VInterpTo(CameraBoom->SocketOffset, FVector::ZeroVector, SafeDt, 2.0f);
	CameraBoom->TargetOffset = FMath::VInterpTo(CameraBoom->TargetOffset, FVector::ZeroVector, SafeDt, 2.0f);
	Camera->SetRelativeLocation(FVector::ZeroVector);
	Camera->SetRelativeRotation(FRotator::ZeroRotator);
	Camera->SetFieldOfView(FMath::FInterpTo(Camera->FieldOfView, 46.0f, SafeDt, 1.0f));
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
		HullRoot->SetRelativeLocation(FVector(0.0f, 0.0f, -OwnGearSettleCm));
		ApplyLandingGearVisual(OwnLandingGearRoot.Get(), OwnGearAlpha, true);
		UpdateCockpitMeshVisibility();
		return;
	}

	const float SafeDt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	CameraBoom->bEnableCameraLag = false;
	CameraBoom->bEnableCameraRotationLag = false;

	if (IsLandingCinematicActive())
	{
		ApplyLandingCinematicCamera(SafeDt);
		return;
	}
	CameraBoom->TargetOffset = FVector::ZeroVector;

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
		HullRoot->SetRelativeLocation(FVector::ZeroVector);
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
		ApplyLandingGearVisual(OwnLandingGearRoot.Get(), OwnGearAlpha, false);
		UpdateCockpitMeshVisibility();
	}
	else
	{
		HullRoot->SetVisibility(!bLocalDead, true);
		HullRoot->SetRelativeLocation(FVector(0.0f, 0.0f, -OwnGearSettleCm));
		ApplyLandingGearVisual(OwnLandingGearRoot.Get(), OwnGearAlpha, !bLocalDead);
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
		const FVector TargetOffset(0.0f, NormYaw * 50.0f, BaseZ + NormPitch * 28.0f);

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

void ASpaceArenaPawn::CycleTarget(bool bNearestUnderReticle, bool bPlayAudio, SpaceArenaAssault::ETargetFilter Filter, bool bReverse, bool bByDistance)
{
	if (!PopgunClient)
	{
		return;
	}

	constexpr float TargetSensorRangeCm = 1200000.0f;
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
		if (SpaceArenaAssault::IsSubsystem(State.EntityKind) && State.ClientHp <= 0.0f)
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

	if (bByDistance)
	{
		HostileIds.Sort([this, &LocalPos](int64 A, int64 B)
		{
			return FVector::DistSquared(RemoteShips[A].Actor->GetActorLocation(), LocalPos)
				< FVector::DistSquared(RemoteShips[B].Actor->GetActorLocation(), LocalPos);
		});
	}
	else
	{
		HostileIds.Sort();
	}

	int64 NextTargetId = -1;
	const int32 CurrentIdx = HostileIds.IndexOfByKey(LockedTargetId);
	if (bByDistance && CurrentIdx == INDEX_NONE)
	{
		NextTargetId = HostileIds[bReverse ? HostileIds.Num() - 1 : 0];
	}
	else if (bNearestUnderReticle || LockedTargetId < 0 || CurrentIdx == INDEX_NONE)
	{
		NextTargetId = (BestReticleId >= 0) ? BestReticleId : HostileIds[0];
	}
	else
	{
		const int32 NextIdx = (CurrentIdx + (bReverse ? HostileIds.Num() - 1 : 1)) % HostileIds.Num();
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

void ASpaceArenaPawn::ToggleAutoMatchSpeed()
{
	bAutoMatchSpeed = !bAutoMatchSpeed;
	AutoMatchTargetId = -1;
	if (!bAutoMatchSpeed)
	{
		bMatchTargetSpeed = false;
	}
	UWorld* World = GetWorld();
	if (USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr)
	{
		Audio->PlayLockBeep(World, bAutoMatchSpeed ? 0.75f : 0.20f);
	}
}

void ASpaceArenaPawn::HandleMouseWheelInput(bool bScrollUp)
{
	if (IsCarriersAssault())
	{
		SelectedSecondary = (SelectedSecondary == ESecondary::Missile)
			? ESecondary::Torpedo
			: ESecondary::Missile;
		bManualTargetPinned = false;
		ClearMissileLockProgress();
		return;
	}
	bMatchTargetSpeed = false;
	CruiseThrottle = FMath::Clamp(CruiseThrottle + (bScrollUp ? 0.10f : -0.10f), 0.0f, 1.0f);
}

int32 ASpaceArenaPawn::ResolveWireMissileTargetOwnerId(bool bCarriersLayout, bool bMissileAimLatched) const
{
	if (bCarriersLayout && bMissileAimLatched)
	{
		// Send the latched target id AS-IS across the send window so wheel toggle or target death cannot turn a missile shot into a torpedo request.
		return LatchedMissileTargetOwnerId;
	}
	if (bCarriersLayout && SelectedSecondary == ESecondary::Torpedo)
	{
		return 0;
	}
	if (IsMissileLocked())
	{
		if (const FRemoteShipState* LockedShip = RemoteShips.Find(LockedTargetId))
		{
			const bool bLockableCraft = (LockedShip->EntityKind == SpaceArenaAssault::Fighter
				|| LockedShip->EntityKind == SpaceArenaAssault::Bomber
				|| LockedShip->EntityKind == SpaceArenaAssault::Torpedo);
			if (bLockableCraft && LockedShip->bClientAlive && !LockedShip->bIsFriendly && LockedShip->OwnerId > 0)
			{
				return static_cast<int32>(LockedShip->OwnerId);
			}
		}
	}
	return 0;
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
		else if (ClientPlayerShield < SpaceArenaServerRules::Get().MaxShield)
		{
			ClientPlayerShield = FMath::Min(SpaceArenaServerRules::Get().MaxShield, ClientPlayerShield + 20.0f * SafeDt);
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
	SpaceArenaAssault::SetActiveNativeClient(PopgunClient ? PopgunClient->GetNativeClient() : nullptr);
	const int64 CurrentPlayerId = bIsConnected ? PopgunClient->GetLocalPlayerId() : 0;
	if (GameMode)
	{
		GameMode->SyncMapReady(bIsConnected ? PopgunClient : nullptr);
	}
	if (bIsConnected && (!bWasConnected || (CurrentPlayerId != 0 && CurrentPlayerId != LastWelcomedPlayerId)))
	{
		bWasConnected = true;
		LastWelcomedPlayerId = CurrentPlayerId;
		MapWaitElapsedSec = 0.0f;
		SpaceArenaServerRules::Reset();
		MissileAmmo = 0;
		TorpedoAmmo = 0;
		bHasReceivedServerAmmo = false;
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
		LastWelcomedPlayerId = 0;
		MapWaitElapsedSec = 0.0f;
		SpaceArenaServerRules::Reset();
		MissileAmmo = 0;
		TorpedoAmmo = 0;
		bHasReceivedServerAmmo = false;
		bHasLocalPosition = false;
		OwnDockPhase = SpaceArenaDock::DockPhaseNone;
		bOwnExteriorDockApproach = false;
		bHasServerDockPose = false;
		bHasLastOwnServerPos = false;
		EstimatedOwnServerVelCm = FVector::ZeroVector;
		OwnGearAlpha = 0.0f;
		OwnGearSettleCm = 0.0f;
		LandingCinematicSec = -1.0f;
		SetMenuVisible(true);
	}
	if (bIsConnected && PopgunClient && !PopgunClient->IsMapReady())
	{
		MapWaitElapsedSec += SafeDt;
	}
	else
	{
		MapWaitElapsedSec = 0.0f;
	}
	SpaceArenaServerRules::PollFromClient(PopgunClient, SafeDt, bIsConnected);
	if (bIsConnected && PopgunClient)
	{
		uint8 SrvMissiles = 0;
		uint8 SrvTorpedoes = 0;
		if (PopgunClient->GetSpaceAmmo(SrvMissiles, SrvTorpedoes) == 0u)
		{
			const int32 PrevMissiles = MissileAmmo;
			const int32 PrevTorpedoes = TorpedoAmmo;
			MissileAmmo = static_cast<int32>(SrvMissiles);
			TorpedoAmmo = static_cast<int32>(SrvTorpedoes);
			if (bHasReceivedServerAmmo && IsCarriersAssault() && IsNearResupply()
				&& (MissileAmmo > PrevMissiles || TorpedoAmmo > PrevTorpedoes))
			{
				ResupplyFlashAlpha = 1.0f;
				if (Audio && World)
				{
					Audio->PlayBeaconHeal(World);
				}
			}
			bHasReceivedServerAmmo = true;
		}
	}
	if (GameMode && GameMode->ConsumeCarrierSpawnFacingReset())
	{
		// Carriers spawn faces world -Y (Aurora) or toward Aurora (Bastion)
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
			CameraBoom->SocketOffset = FVector(0.0f, 0.0f, 40.0f);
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
		if (PC->WasInputKeyJustPressed(EKeys::F1))
		{
			bShowControlsOverlay = !bShowControlsOverlay;
		}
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

		// FreeSpace 2 targeting: T/Shift+T next/prev, H/Shift+H nearest hostile by distance, B priority threat
		const bool bShiftDown = PC->IsInputKeyDown(EKeys::LeftShift) || PC->IsInputKeyDown(EKeys::RightShift);
		const SpaceArenaAssault::ETargetFilter CraftFilter =
			IsCarriersAssault() ? SpaceArenaAssault::ETargetFilter::ShipsOnly : SpaceArenaAssault::ETargetFilter::All;
		if (PC->WasInputKeyJustPressed(EKeys::T) || PC->WasInputKeyJustPressed(EKeys::Tab))
		{
			CycleTarget(false, true, CraftFilter, bShiftDown);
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
			CycleTarget(false, true, CraftFilter, bShiftDown, true);
		}

		if (PC->WasInputKeyJustPressed(EKeys::B))
		{
			CyclePriorityThreat();
		}

		if (PC->WasInputKeyJustPressed(EKeys::M))
		{
			if (PC->IsInputKeyDown(EKeys::LeftAlt) || PC->IsInputKeyDown(EKeys::RightAlt))
			{
				ToggleAutoMatchSpeed();
			}
			else
			{
				ToggleMatchTargetSpeed();
			}
		}

		const bool bOwnDocked = (OwnDockPhase != SpaceArenaDock::DockPhaseNone);
		const bool bOwnLanded = (OwnDockPhase == SpaceArenaDock::DockPhaseLanded);
		const bool bSessionReady = bIsConnected && PopgunClient && PopgunClient->IsMapReady() && SpaceArenaServerRules::Get().bReady;

		// FS2-style quadrant shield management + hangar dock/launch toggle (Carriers Assault)
		if (bSessionReady && IsCarriersAssault() && PopgunClient && !bLocalDead)
		{
			if (PC->WasInputKeyJustPressed(EKeys::L))
			{
				if (CanRequestDock())
				{
					PopgunClient->SetSpaceShieldCommand(SpaceArenaDock::DockToggleShieldCmd);
				}
			}
			else if (!bOwnDocked)
			{
				if (PC->WasInputKeyJustPressed(EKeys::Up))
				{
					PopgunClient->SetSpaceShieldCommand(2);
				}
				else if (PC->WasInputKeyJustPressed(EKeys::Down))
				{
					PopgunClient->SetSpaceShieldCommand(3);
				}
				else if (PC->WasInputKeyJustPressed(EKeys::Left))
				{
					PopgunClient->SetSpaceShieldCommand(4);
				}
				else if (PC->WasInputKeyJustPressed(EKeys::Right))
				{
					PopgunClient->SetSpaceShieldCommand(5);
				}
				else if (PC->WasInputKeyJustPressed(EKeys::BackSpace))
				{
					PopgunClient->SetSpaceShieldCommand(1);
				}
			}
		}

		if (PC->IsInputKeyDown(EKeys::X))
		{
			bMatchTargetSpeed = false;
			CruiseThrottle = 0.0f;
		}

		if (PC->WasInputKeyJustPressed(EKeys::MouseScrollUp) && (!bOwnDocked || bOwnLanded))
		{
			HandleMouseWheelInput(true);
		}
		if (PC->WasInputKeyJustPressed(EKeys::MouseScrollDown) && (!bOwnDocked || bOwnLanded))
		{
			HandleMouseWheelInput(false);
		}

		// Persistent normalized unit-disk virtual mouse stick steering
		const bool bHoldingW = PC->IsInputKeyDown(EKeys::W);
		const bool bHoldingS = PC->IsInputKeyDown(EKeys::S);
		bBoosting = !bLocalDead && !bOwnDocked && !bHoldingS && PC->IsInputKeyDown(EKeys::LeftShift);
		const bool bBrakeTurn = !bOwnDocked && PC->IsInputKeyDown(EKeys::X);
		const float CarriersMaxSpeedCm = SpaceArenaServerRules::Get().MaxSpeedCm;
		const float TurnSweetSpotFactor = (IsCarriersAssault() && CarriersMaxSpeedCm > 0.0f)
			? ComputeCarriersTurnSweetSpotFactor(LocalVelocityCm.Size() / CarriersMaxSpeedCm)
			: 1.0f;
		const float MaxTurnDeg = BaseMaxTurnDeg * (bBoosting ? 0.72f : (bBrakeTurn ? 1.28f : TurnSweetSpotFactor));
		const bool bAllowSteerInput = bMouseCaptured && bAppForeground && !bLocalDead && !bOwnDocked;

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

		// Q / E = Roll Left / Right around forward axis
		float RollCmd = 0.0f;
		if (!bLocalDead && !bOwnDocked)
		{
			if (PC->IsInputKeyDown(EKeys::Q))
			{
				RollCmd -= 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::E))
			{
				RollCmd += 1.0f;
			}
		}

		if (!bOwnDocked)
		{
			// A / D = Lateral Strafe Left / Right
			if (PC->IsInputKeyDown(EKeys::A))
			{
				RightCmd -= 1.0f;
			}
			if (PC->IsInputKeyDown(EKeys::D))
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

		const float RollRateAlpha = 1.0f - FMath::Exp(-SafeDt / SteeringRateTauSec);
		SmoothedRollRateDeg = FMath::Lerp(SmoothedRollRateDeg, RollCmd * ShipRollRateDeg, RollRateAlpha);
		if (FMath::IsNearlyZero(RollCmd) && FMath::Abs(SmoothedRollRateDeg) < 0.15f)
		{
			SmoothedRollRateDeg = 0.0f;
		}
		const float RollStepRad = FMath::DegreesToRadians(SmoothedRollRateDeg * SafeDt);

		const FQuat LocalYaw(FVector::UpVector, FMath::DegreesToRadians(SteerStepDeg.X));
		const FQuat LocalPitch(FVector::RightVector, FMath::DegreesToRadians(-SteerStepDeg.Y));
		// Positive RollCmd (D) banks right wing down: around UE +X forward, -angle rotates +Y right toward -Z down.
		const FQuat LocalRoll(FVector::ForwardVector, -RollStepRad);

		if (!bOwnDocked)
		{
			FQuat NextShipQuat = (ShipQuat * LocalYaw * LocalPitch * LocalRoll).GetNormalized();

			// Horizon auto-level keeps the ship upright in the arena plane; suspended while Q/E roll is active.
			const bool bRollingActive = !FMath::IsNearlyZero(RollCmd) || (FMath::Abs(SmoothedRollRateDeg) > 0.5f);
			if (!bRollingActive)
			{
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
			}

			if (!NextShipQuat.ContainsNaN())
			{
				ShipQuat = NextShipQuat;
			}
			PlayerVisualRollDeg = FMath::FInterpTo(PlayerVisualRollDeg, 0.0f, SafeDt, 8.0f);
		}

		const float TargetBankDeg = bCockpitView
			? FMath::Clamp(-(SmoothedYawRateDeg / BaseMaxTurnDeg) * 4.0f, -4.0f, 4.0f)
			: FMath::Clamp((SmoothedYawRateDeg / BaseMaxTurnDeg) * 30.0f, -30.0f, 30.0f);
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

		if (bAutoMatchSpeed && LockedTargetId != AutoMatchTargetId)
		{
			AutoMatchTargetId = LockedTargetId;
			const FRemoteShipState* NewTarget = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
			bMatchTargetSpeed = NewTarget && NewTarget->bClientAlive && !SpaceArenaAssault::IsSubsystem(NewTarget->EntityKind);
		}

		if (bMatchTargetSpeed)
		{
			const FRemoteShipState* TargetState = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
			// Re-targeting onto a static subsystem must not bleed the ship down to a standstill.
			if (!TargetState || TargetState->bIsFriendly || !TargetState->bClientAlive || SpaceArenaAssault::IsSubsystem(TargetState->EntityKind))
			{
				bMatchTargetSpeed = false;
			}
			else
			{
				const float EffectiveMaxSpeedCm = CruiseMaxSpeedCm(GameMode && GameMode->IsCarriersLayout()) * ((bBoosting || OverdriveTimer > 0.0f) ? BoostSpeedMultiplier(GameMode && GameMode->IsCarriersLayout()) : 1.0f);
				if (TargetState->bHasSnap && !TargetState->SnapVelocityCm.ContainsNaN() && !bHoldingW && !bHoldingS)
				{
					const FVector PawnPosCm = GetActorLocation();
					const FVector TargetPosCm = TargetState->Actor.IsValid()
						? TargetState->Actor->GetActorLocation()
						: TargetState->CurrSnapPosCm;
					const float TargetSpeedCm = static_cast<float>(TargetState->SnapVelocityCm.Size());
					const float DistCm = (!PawnPosCm.ContainsNaN() && !TargetPosCm.ContainsNaN())
						? static_cast<float>(FVector::Dist(PawnPosCm, TargetPosCm))
						: MatchSpeedStandoffCm;
					const float DesiredSpeedCm = TargetSpeedCm + MatchSpeedClosureGainPerSec * (DistCm - MatchSpeedStandoffCm);
					const float DesiredThrottle = FMath::Clamp(DesiredSpeedCm / EffectiveMaxSpeedCm, 0.0f, 1.0f);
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

		// FS2 afterburner: full thrust while held, independent of the cruise throttle setting.
		if (bBoosting)
		{
			ForwardCmd = 1.0f;
		}

		if (bOwnDocked)
		{
			RightCmd = 0.0f;
			UpCmd = 0.0f;
			if (bOwnLanded)
			{
				// Keep positive throttle-up flowing to the server so raising W/scroll launches from the pad.
				ForwardCmd = FMath::Max(0.0f, ForwardCmd);
			}
			else
			{
				ForwardCmd = 0.0f;
				CruiseThrottle = 0.0f;
			}
		}

		if (GameMode && GameMode->IsCarriersLayout() && !bOwnDocked)
		{
			const FVector Shaped = ShapeCarriersThrust(FVector(ForwardCmd, RightCmd, UpCmd), PC->IsInputKeyDown(EKeys::LeftAlt));
			ForwardCmd = Shaped.X;
			RightCmd = Shaped.Y;
			UpCmd = Shaped.Z;
		}

		if (!bSessionReady)
		{
			ForwardCmd = 0.0f;
			RightCmd = 0.0f;
			UpCmd = 0.0f;
			CruiseThrottle = 0.0f;
			bBoosting = false;
			bShouldFireLasers = false;
		}

		EffectiveThrottle = FMath::FInterpTo(EffectiveThrottle, bOwnDocked ? 0.0f : ForwardCmd, SafeDt, 7.0f);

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

			const bool bFire = bSessionReady && !bOwnDocked && ((bMouseCaptured && PC->IsInputKeyDown(EKeys::LeftMouseButton)) || PC->IsInputKeyDown(EKeys::F));
			const bool bMissilePressed = bSessionReady && !bOwnDocked && (
				(bMouseCaptured && PC->WasInputKeyJustPressed(EKeys::RightMouseButton)) ||
				PC->WasInputKeyJustPressed(EKeys::G));
			const bool bDrift = bSessionReady && !bOwnDocked && PC->IsInputKeyDown(EKeys::LeftAlt);

			if (bMissilePressed)
			{
				TryFireHomingMissile();
			}

			const bool bCarriersLayout = GameMode && GameMode->IsCarriersLayout();
			bool bMissileAimLatched = false;
			if (bCarriersLayout)
			{
				// Carriers aim is a full 3D direction; TryFireHomingMissile latches the ordnance target across the 20 Hz send window.
				const FVector Origin = GetActorLocation();
				if (!bMissileQueuedThisTick)
				{
					LatchedTorpedoAimTimerSec = FMath::Max(0.0f, LatchedTorpedoAimTimerSec - DeltaSeconds);
				}
				bMissileAimLatched = bMissileQueuedThisTick || (LatchedTorpedoAimTimerSec > 0.0f);
				const FVector AimPoint = bMissileAimLatched ? LatchedTorpedoAimWorld : GetAimConvergenceWorld();
				PopgunClient->SetAimInput(SpaceArenaAssault::EncodeAimOctahedral(SafeUnitDir(AimPoint - Origin, GetGimbalAimDirWorld())));
				PopgunClient->SetSpaceRoll(ComputeShipRollRad(ShipQuat));
			}

			// Replicate ship nose and locked missile target every input tick in all space modes.
			PopgunClient->SetSpaceNose(SpaceArenaAssault::EncodeAimOctahedral(SafeUnitDir(ShipQuat.GetForwardVector())));
			PopgunClient->SetSpaceMissileTarget(ResolveWireMissileTargetOwnerId(bCarriersLayout, bMissileAimLatched));

			// Suppress shared laser fire while missile aim is latched across the 20 Hz send window so lasers never fire along the latched ordnance vector.
			const bool bEffectiveFire = bSessionReady && bFire && !bMissileAimLatched;
			PopgunClient->SetFireInput(bEffectiveFire);
			PopgunClient->SetMissileInput(bSessionReady && bMissileQueuedThisTick);
			PopgunClient->SetBoostInput(bSessionReady && (bBoosting || OverdriveTimer > 0.0f));
			PopgunClient->SetDriftInput(bDrift);

			if (bEffectiveFire && LaserFireCooldown <= 0.0f)
			{
				bShouldFireLasers = true;
			}
		}
	}

	// Exact rules-space server physics match for local velocity & RTT-aware position prediction
	if (bHasLocalPosition && !bLocalDead)
	{
		if (OwnDockPhase != SpaceArenaDock::DockPhaseNone)
		{
			// Server owns position and attitude during Approach / Landed: follow smoothly without client prediction.
			LocalVelocityCm = FVector::ZeroVector;
			VisualCorrectionOffsetCm = FVector::ZeroVector;
			if (bHasServerDockPose && !ServerDockPosCm.ContainsNaN())
			{
				if (FVector::DistSquared(SimPositionCm, ServerDockPosCm) > 225000000.0)
				{
					SimPositionCm = ServerDockPosCm;
				}
				else
				{
					SimPositionCm = FMath::VInterpTo(SimPositionCm, ServerDockPosCm, SafeDt, 14.0f);
				}
				if (!ServerDockQuat.ContainsNaN())
				{
					ShipQuat = FQuat::Slerp(ShipQuat, ServerDockQuat, 1.0f - FMath::Exp(-SafeDt * 10.0f)).GetNormalized();
				}
				SetActorLocation(SimPositionCm);
			}
		}
		else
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

			const float HullImpactSpeedMps = StepPredictedPosition(bCarriers, SimPositionCm, LocalVelocityCm, LocalVelocityCm * SafeDt);
			const bool bInHullContact = HullImpactSpeedMps > 0.0f;
			if (bInHullContact && !bWasInHullContact && HullImpactSpeedMps >= 9.0f && Audio)
			{
				Audio->PlayCollision(World, HullImpactSpeedMps);
			}
			bWasInHullContact = bInHullContact;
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
	}
	else if (bLocalDead)
	{
		LocalVelocityCm = FVector::ZeroVector;
		bWasInHullContact = false;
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
			ClientPlayerShield = SpaceArenaServerRules::Get().MaxShield;
			ClientPlayerHp = FMath::Min(SpaceArenaServerRules::Get().MaxHull, ClientPlayerHp + 35.0f);
			if (Audio)
			{
				Audio->PlayBeaconHeal(World);
			}
		}
	}

	ReconcileEntities(SafeDt);
	const uint8 OwnGearPhase = bOwnExteriorDockApproach ? SpaceArenaDock::DockPhaseNone : OwnDockPhase;
	OwnGearAlpha = SpaceArenaDock::StepLandingGearAlpha(OwnGearAlpha, OwnGearPhase, SafeDt);
	OwnGearSettleCm = SpaceArenaDock::StepSettleCm(OwnGearSettleCm, OwnGearSettleMaxCm, OwnGearPhase, SafeDt);
	StepLandingCinematic(SafeDt);
	UpdateLocalThrusterPlumes();
	UpdateMissileLockAndRack(SafeDt);
	StepBotVisualFire(SafeDt);
	ApplyCameraMode(SafeDt);

	if (bShouldFireLasers && !bLocalDead)
	{
		FirePlayerLaserVolley();
	}

	// Out-of-bounds check
	const float ActiveOutOfBoundsRadiusCm = IsCarriersMode(World) ? SpaceArenaAssault::ArenaRadiusCm() : OutOfBoundsRadiusCm;
	bOutOfBounds = bHasLocalPosition && ActiveOutOfBoundsRadiusCm > 0.0f && (GetActorLocation().Size() > ActiveOutOfBoundsRadiusCm);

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
	TArray<FVector>& OutExhaustBaseOffsets,
	TWeakObjectPtr<USceneComponent>& OutLandingGearRoot,
	float& OutSettleDropCm
)
{
	OutLandingGearRoot.Reset();
	OutSettleDropCm = 0.0f;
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
	OutLandingGearRoot = BuildLandingGearComponents(
		ShipActor, ShipRoot, Assets, GetHullLocalBounds(bLoadedGlb ? ShipMesh : nullptr), OutSettleDropCm
	);
	return ShipActor;
}

void ASpaceArenaPawn::UpdatePlasmaBoltVisual(
	UWorld* World,
	const FPopgunEntity& Entity,
	uint32 CurrentSnapTick,
	float SafeDt,
	float ServerTickHz,
	const FVector& CameraLocCm,
	bool& bInOutHasFlakCandidate,
	FVector& InOutBestFlakPosCm,
	double& InOutBestFlakDistSq
)
{
	if (!World)
	{
		return;
	}

	constexpr int32 MaxPlasmaBoltPoolSize = 96;
	const bool bNewBolt = !ActivePlasmaBoltSlots.Contains(Entity.Id);
	int32 SlotIdx = INDEX_NONE;
	if (const int32* Existing = ActivePlasmaBoltSlots.Find(Entity.Id))
	{
		SlotIdx = *Existing;
	}
	else
	{
		for (int32 i = 0; i < PlasmaBoltPool.Num(); ++i)
		{
			if (PlasmaBoltPool[i].EntityId < 0)
			{
				SlotIdx = i;
				break;
			}
		}
		if (SlotIdx == INDEX_NONE)
		{
			if (PlasmaBoltPool.Num() >= MaxPlasmaBoltPoolSize)
			{
				return;
			}
			const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
			UStaticMesh* CoreMesh = Assets ? Assets->CylinderMesh.Get() : nullptr;
			UStaticMesh* HaloMesh = Assets ? Assets->SphereMesh.Get() : nullptr;
			if (!CoreMesh || !HaloMesh)
			{
				return;
			}
			if (!PlasmaBoltPoolActor.IsValid())
			{
				FActorSpawnParameters Params;
				Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
				AActor* PoolActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
				if (!PoolActor)
				{
					return;
				}
				USceneComponent* PoolRoot = NewObject<USceneComponent>(PoolActor);
				PoolActor->SetRootComponent(PoolRoot);
				PoolRoot->RegisterComponent();
				PlasmaBoltPoolActor = PoolActor;
			}

			AActor* PoolActor = PlasmaBoltPoolActor.Get();
			UStaticMeshComponent* CoreComp = NewObject<UStaticMeshComponent>(PoolActor);
			CoreComp->SetStaticMesh(CoreMesh);
			CoreComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			CoreComp->SetCastShadow(false);
			CoreComp->AttachToComponent(PoolActor->GetRootComponent(), FAttachmentTransformRules::KeepWorldTransform);
			CoreComp->RegisterComponent();

			UStaticMeshComponent* HaloComp = NewObject<UStaticMeshComponent>(PoolActor);
			HaloComp->SetStaticMesh(HaloMesh);
			HaloComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			HaloComp->SetCastShadow(false);
			HaloComp->AttachToComponent(PoolActor->GetRootComponent(), FAttachmentTransformRules::KeepWorldTransform);
			HaloComp->RegisterComponent();

			FPlasmaBoltPoolSlot NewSlot;
			NewSlot.CoreComponent = CoreComp;
			NewSlot.CoreMaterial = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(PoolActor, FLinearColor(0.68f, 0.96f, 1.0f), 6.2f);
			if (NewSlot.CoreMaterial.IsValid())
			{
				CoreComp->SetMaterial(0, NewSlot.CoreMaterial.Get());
			}
			NewSlot.HaloComponent = HaloComp;
			NewSlot.HaloMaterial = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(PoolActor, FLinearColor(0.28f, 0.88f, 1.0f), 2.1f);
			if (NewSlot.HaloMaterial.IsValid())
			{
				HaloComp->SetMaterial(0, NewSlot.HaloMaterial.Get());
			}
			SlotIdx = PlasmaBoltPool.Add(NewSlot);
		}

		FPlasmaBoltPoolSlot& Assigned = PlasmaBoltPool[SlotIdx];
		Assigned.EntityId = Entity.Id;
		Assigned.LastSnapTick = 0;
		Assigned.TimeSinceSnap = 0.0f;
		Assigned.LastRenderPosCm = Entity.PositionCm;
		Assigned.Team = 0;
		ActivePlasmaBoltSlots.Add(Entity.Id, SlotIdx);
	}

	FPlasmaBoltPoolSlot& Slot = PlasmaBoltPool[SlotIdx];
	Slot.bSeenThisFrame = true;

	// Server encodes plasma bolt flight dir as yaw = atan2(sz, sx), pitch = asin(sy);
	// server-to-UE direction mapping (sx, sy, sz) -> (-sz, sx, sy) yields (-sin(yaw)*cos(pitch), cos(yaw)*cos(pitch), sin(pitch)).
	const double YawRad = FMath::DegreesToRadians(static_cast<double>(Entity.Rotation.Yaw));
	const double PitchRad = FMath::DegreesToRadians(static_cast<double>(Entity.Rotation.Pitch));
	const double CosP = FMath::Cos(PitchRad);
	FVector DirUe(-FMath::Sin(YawRad) * CosP, FMath::Cos(YawRad) * CosP, FMath::Sin(PitchRad));
	if (!DirUe.Normalize())
	{
		DirUe = FVector::ForwardVector;
	}
	const float SpeedCmPerSec = FMath::Max(0.0f, Entity.Hp) * 100.0f;
	const FVector VelCm = DirUe * SpeedCmPerSec;
	if (bNewBolt && Entity.Owner > 0)
	{
		const float NowSec = World ? static_cast<float>(World->GetTimeSeconds()) : 0.0f;
		const float SafeTickHz = FMath::Max(ServerTickHz, 1.0f);
		const double MaxFreshDistCm = static_cast<double>(FMath::Max(4000.0f, SpeedCmPerSec * (2.5f / SafeTickHz)));
		const double MaxFreshDistSq = MaxFreshDistCm * MaxFreshDistCm;
		for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			FRemoteShipState& Remote = Entry.Value;
			if (Remote.EntityKind == SpaceArenaAssault::Turret
				&& Remote.Objective.OwnerId == Entity.Owner)
			{
				SpaceArenaAssault::NotifyObjectiveShot(Remote.Objective, DirUe, NowSec);
				if (bHasReconciledPlasmaSnapshot && Remote.Actor.IsValid())
				{
					const FVector TurretPosCm = Remote.Actor->GetActorLocation();
					if (FVector::DistSquared(Entity.PositionCm, TurretPosCm) <= MaxFreshDistSq)
					{
						const double DistSq = FVector::DistSquared(TurretPosCm, CameraLocCm);
						if (DistSq < InOutBestFlakDistSq)
						{
							InOutBestFlakDistSq = DistSq;
							InOutBestFlakPosCm = TurretPosCm;
							bInOutHasFlakCandidate = true;
						}
					}
				}
				break;
			}
		}
	}

	if (Slot.LastSnapTick != CurrentSnapTick || Slot.LastSnapTick == 0)
	{
		Slot.SnapPosCm = Entity.PositionCm;
		Slot.VelocityCm = VelCm;
		Slot.LastSnapTick = CurrentSnapTick;
		Slot.TimeSinceSnap = 0.0f;
	}
	else
	{
		Slot.TimeSinceSnap += SafeDt;
	}

	if (Slot.Team != Entity.Team)
	{
		Slot.Team = Entity.Team;
		const FLinearColor TeamColor = (Entity.Team == 1)
			? FLinearColor(0.28f, 0.88f, 1.0f)
			: FLinearColor(1.0f, 0.40f, 0.12f);
		const FLinearColor HotCoreColor = FMath::Lerp(TeamColor, FLinearColor::White, 0.55f);
		if (UMaterialInstanceDynamic* CoreMat = Slot.CoreMaterial.Get())
		{
			CoreMat->SetVectorParameterValue(TEXT("Color"), HotCoreColor);
			CoreMat->SetScalarParameterValue(TEXT("Intensity"), 6.2f);
		}
		if (UMaterialInstanceDynamic* HaloMat = Slot.HaloMaterial.Get())
		{
			HaloMat->SetVectorParameterValue(TEXT("Color"), TeamColor);
			HaloMat->SetScalarParameterValue(TEXT("Intensity"), 2.1f);
		}
	}

	const FVector RenderPos = Slot.SnapPosCm + Slot.VelocityCm * FMath::Min(Slot.TimeSinceSnap, 0.12f);
	Slot.LastRenderPosCm = RenderPos;

	// Slim bright streak: ~7 m elongated cylinder core (Z axis aligned to DirUe) + soft outer glow halo.
	const FQuat StreakQuat = (FRotationMatrix::MakeFromX(DirUe).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
	if (UStaticMeshComponent* CoreComp = Slot.CoreComponent.Get())
	{
		CoreComp->SetWorldLocationAndRotation(RenderPos, StreakQuat);
		CoreComp->SetWorldScale3D(FVector(0.18f, 0.18f, 7.0f));
		CoreComp->SetVisibility(true, false);
	}
	if (UStaticMeshComponent* HaloComp = Slot.HaloComponent.Get())
	{
		HaloComp->SetWorldLocationAndRotation(RenderPos, StreakQuat);
		HaloComp->SetWorldScale3D(FVector(0.55f, 0.55f, 8.4f));
		HaloComp->SetVisibility(true, false);
	}
}

void ASpaceArenaPawn::SpawnPlasmaImpactFx(
	UWorld* World,
	const FVector& HitPosCm,
	bool bShieldHit,
	int64 FollowEntityId,
	bool bFollowLocalPlayer,
	const FVector& ShipCenterCm
)
{
	if (!World || HitPosCm.ContainsNaN())
	{
		return;
	}

	constexpr int32 MaxPlasmaImpactPoolSize = 24;
	int32 SlotIdx = INDEX_NONE;
	float OldestAge = -1.0f;
	int32 OldestIdx = INDEX_NONE;
	for (int32 i = 0; i < PlasmaImpactPool.Num(); ++i)
	{
		if (!PlasmaImpactPool[i].bActive)
		{
			SlotIdx = i;
			break;
		}
		if (PlasmaImpactPool[i].Age > OldestAge)
		{
			OldestAge = PlasmaImpactPool[i].Age;
			OldestIdx = i;
		}
	}

	if (SlotIdx == INDEX_NONE)
	{
		if (PlasmaImpactPool.Num() < MaxPlasmaImpactPoolSize)
		{
			const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
			UStaticMesh* SphereMesh = Assets ? Assets->SphereMesh.Get() : nullptr;
			if (!SphereMesh)
			{
				return;
			}
			if (!PlasmaBoltPoolActor.IsValid())
			{
				FActorSpawnParameters Params;
				Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
				AActor* PoolActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
				if (!PoolActor)
				{
					return;
				}
				USceneComponent* PoolRoot = NewObject<USceneComponent>(PoolActor);
				PoolActor->SetRootComponent(PoolRoot);
				PoolRoot->RegisterComponent();
				PlasmaBoltPoolActor = PoolActor;
			}

			AActor* PoolActor = PlasmaBoltPoolActor.Get();
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(PoolActor);
			Comp->SetStaticMesh(SphereMesh);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			Comp->AttachToComponent(PoolActor->GetRootComponent(), FAttachmentTransformRules::KeepWorldTransform);
			Comp->RegisterComponent();

			FPlasmaImpactPoolSlot NewSlot;
			NewSlot.Component = Comp;
			NewSlot.Material = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(PoolActor, FLinearColor(0.45f, 0.88f, 1.0f), 3.4f);
			if (NewSlot.Material.IsValid())
			{
				Comp->SetMaterial(0, NewSlot.Material.Get());
			}
			SlotIdx = PlasmaImpactPool.Add(NewSlot);
		}
		else
		{
			SlotIdx = OldestIdx;
		}
	}

	if (SlotIdx == INDEX_NONE)
	{
		return;
	}

	FPlasmaImpactPoolSlot& Slot = PlasmaImpactPool[SlotIdx];
	Slot.bActive = true;
	Slot.bShieldShimmer = bShieldHit;
	Slot.Age = 0.0f;
	Slot.WorldPosCm = HitPosCm;
	Slot.AttachEntityId = bShieldHit ? FollowEntityId : -1;
	Slot.bAttachLocalPlayer = bShieldHit && bFollowLocalPlayer;

	if (bShieldHit)
	{
		// Keep shimmer centered on the ship's shield envelope, nudged slightly toward the impact side.
		FVector Offset = HitPosCm - ShipCenterCm;
		Offset = Offset.GetClampedToMaxSize(180.0);
		Slot.LocalOffsetCm = Offset;
		Slot.Lifetime = 0.42f;
		Slot.StartScale = 5.2f;
		Slot.EndScale = 10.5f;
		Slot.BaseIntensity = 3.2f;
		if (UMaterialInstanceDynamic* Mat = Slot.Material.Get())
		{
			Mat->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.45f, 0.88f, 1.0f));
			Mat->SetScalarParameterValue(TEXT("Intensity"), Slot.BaseIntensity);
		}
	}
	else
	{
		Slot.LocalOffsetCm = FVector::ZeroVector;
		Slot.Lifetime = 0.34f;
		Slot.StartScale = 1.6f;
		Slot.EndScale = 4.4f;
		Slot.BaseIntensity = 5.5f;
		if (UMaterialInstanceDynamic* Mat = Slot.Material.Get())
		{
			Mat->SetVectorParameterValue(TEXT("Color"), FLinearColor(1.0f, 0.52f, 0.14f));
			Mat->SetScalarParameterValue(TEXT("Intensity"), Slot.BaseIntensity);
		}
		SpawnHitSparks(HitPosCm, FLinearColor(1.0f, 0.56f, 0.16f), 4);
	}

	if (UStaticMeshComponent* Comp = Slot.Component.Get())
	{
		const FVector InitPos = bShieldHit ? (ShipCenterCm + Slot.LocalOffsetCm) : HitPosCm;
		Comp->SetWorldLocation(InitPos);
		Comp->SetWorldScale3D(FVector(Slot.StartScale));
		Comp->SetVisibility(true, false);
	}
}

void ASpaceArenaPawn::UpdatePlasmaImpactPool(float SafeDt)
{
	for (FPlasmaImpactPoolSlot& Slot : PlasmaImpactPool)
	{
		if (!Slot.bActive)
		{
			continue;
		}
		Slot.Age += SafeDt;
		if (Slot.Age >= Slot.Lifetime || Slot.Lifetime <= KINDA_SMALL_NUMBER)
		{
			Slot.bActive = false;
			if (UStaticMeshComponent* Comp = Slot.Component.Get())
			{
				Comp->SetVisibility(false, false);
			}
			continue;
		}

		const float Alpha = FMath::Clamp(Slot.Age / Slot.Lifetime, 0.0f, 1.0f);
		const float EaseOut = 1.0f - FMath::Square(1.0f - Alpha);
		const float Scale = FMath::Lerp(Slot.StartScale, Slot.EndScale, EaseOut);
		const float ShimmerPulse = Slot.bShieldShimmer
			? (0.85f + 0.15f * FMath::Sin(Slot.Age * 52.0f))
			: 1.0f;
		const float Intensity = Slot.BaseIntensity * FMath::Square(1.0f - Alpha) * ShimmerPulse;

		FVector PosCm = Slot.WorldPosCm;
		if (Slot.bAttachLocalPlayer && !bLocalDead)
		{
			PosCm = GetActorLocation() + Slot.LocalOffsetCm;
		}
		else if (Slot.AttachEntityId >= 0)
		{
			if (const FRemoteShipState* Target = RemoteShips.Find(Slot.AttachEntityId))
			{
				if (Target->Actor.IsValid())
				{
					PosCm = Target->Actor->GetActorLocation() + Slot.LocalOffsetCm;
				}
			}
		}

		if (UStaticMeshComponent* Comp = Slot.Component.Get())
		{
			if (!PosCm.ContainsNaN())
			{
				Comp->SetWorldLocation(PosCm);
			}
			Comp->SetWorldScale3D(FVector(Scale));
		}
		if (UMaterialInstanceDynamic* Mat = Slot.Material.Get())
		{
			Mat->SetScalarParameterValue(TEXT("Intensity"), Intensity);
		}
	}
}

void ASpaceArenaPawn::FinalizePlasmaBoltPool(UWorld* World)
{
	constexpr double ImpactMarginCm = 600.0; // +6 m beyond ship_radius
	const FVector LocalPosCm = GetActorLocation();
	const double LocalImpactRadiusCm = static_cast<double>(SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::Fighter)) + ImpactMarginCm;
	const double LocalImpactRadiusSq = LocalImpactRadiusCm * LocalImpactRadiusCm;

	for (int32 i = 0; i < PlasmaBoltPool.Num(); ++i)
	{
		FPlasmaBoltPoolSlot& Slot = PlasmaBoltPool[i];
		if (Slot.EntityId >= 0 && !Slot.bSeenThisFrame)
		{
			if (World && !Slot.LastRenderPosCm.ContainsNaN())
			{
				bool bSpawnedImpact = false;

				// Check local player first if hostile bolt despawned nearby.
				const bool bHostileToLocal = (Slot.Team == 0 || LocalTeam == 0 || Slot.Team != LocalTeam);
				if (bHasLocalPosition && !bLocalDead && bHostileToLocal
					&& FVector::DistSquared(Slot.LastRenderPosCm, LocalPosCm) <= LocalImpactRadiusSq)
				{
					const bool bShieldHit = (ClientPlayerShield > 0.5f || LastLocalShield > 0.5f);
					SpawnPlasmaImpactFx(World, Slot.LastRenderPosCm, bShieldHit, -1, true, LocalPosCm);
					bSpawnedImpact = true;
				}

				if (!bSpawnedImpact)
				{
					int64 BestShipId = -1;
					double BestDistSq = TNumericLimits<double>::Max();
					bool bBestShieldHit = false;
					FVector BestShipCenter = FVector::ZeroVector;
					for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
					{
						const FRemoteShipState& Remote = Entry.Value;
						const bool bIsCraft = (Remote.EntityKind <= SpaceArenaAssault::Bomber
							|| Remote.EntityKind == SpaceArenaAssault::Torpedo);
						if (!bIsCraft || !Remote.Actor.IsValid())
						{
							continue;
						}
						if (!Remote.bClientAlive && Remote.DeadTimer < 3.2f)
						{
							continue;
						}
						if (Slot.Team > 0 && Remote.Team > 0 && Remote.Team == Slot.Team)
						{
							continue;
						}
						const FVector ShipPos = Remote.Actor->GetActorLocation();
						const double MaxDistCm = static_cast<double>(SpaceArenaAssault::HitRadiusCm(Remote.EntityKind)) + ImpactMarginCm;
						const double DistSq = FVector::DistSquared(Slot.LastRenderPosCm, ShipPos);
						if (DistSq <= MaxDistCm * MaxDistCm && DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							BestShipId = Entry.Key;
							bBestShieldHit = (Remote.ClientShield > 0.5f || Remote.LastSrvShield > 0.5f);
							BestShipCenter = ShipPos;
						}
					}
					if (BestShipId >= 0)
					{
						SpawnPlasmaImpactFx(World, Slot.LastRenderPosCm, bBestShieldHit, BestShipId, false, BestShipCenter);
					}
				}
			}

			ActivePlasmaBoltSlots.Remove(Slot.EntityId);
			Slot.EntityId = -1;
			Slot.LastSnapTick = 0;
			Slot.TimeSinceSnap = 0.0f;
			if (UStaticMeshComponent* CoreComp = Slot.CoreComponent.Get())
			{
				CoreComp->SetVisibility(false, false);
			}
			if (UStaticMeshComponent* HaloComp = Slot.HaloComponent.Get())
			{
				HaloComp->SetVisibility(false, false);
			}
		}
	}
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
	const APlayerController* LocalPC = World ? World->GetFirstPlayerController() : nullptr;
	const FVector CameraLocCm = (LocalPC && LocalPC->PlayerCameraManager)
		? LocalPC->PlayerCameraManager->GetCameraLocation()
		: GetActorLocation();
	bool bHasFlakAudioCandidate = false;
	FVector BestFlakTurretPosCm = FVector::ZeroVector;
	double BestFlakDistSq = TNumericLimits<double>::Max();
	TSet<int64> SeenRemoteIds;
	const bool bCarriers = IsCarriersMode(World);
	for (FPlasmaBoltPoolSlot& Slot : PlasmaBoltPool)
	{
		Slot.bSeenThisFrame = false;
	}

	// First pass: locate local player team/id and pre-mark surviving plasma bolts so despawns near
	// the local player can be correlated with damage on the same reconciliation tick.
	for (const FPopgunEntity& Entity : Entities)
	{
		if (Entity.bIsOwn && Entity.Character <= SpaceArenaAssault::Bomber)
		{
			LocalEntityId = Entity.Id;
			LocalTeam = Entity.Team;
		}
		else if (bCarriers && SpaceArenaAssault::IsProjectile(Entity.Character)
			&& Entity.bAlive && !Entity.PositionCm.ContainsNaN())
		{
			if (const int32* ExistingSlotIdx = ActivePlasmaBoltSlots.Find(Entity.Id))
			{
				PlasmaBoltPool[*ExistingSlotIdx].bSeenThisFrame = true;
			}
		}
	}

	bool bHostilePlasmaDespawnedNearLocal = false;
	FVector HostilePlasmaHitPosCm = FVector::ZeroVector;
	if (bCarriers && !bLocalDead && bHasLocalPosition)
	{
		const FVector OwnPosCm = GetActorLocation();
		const double LocalPlasmaRadiusCm = static_cast<double>(SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::Fighter)) + 600.0;
		const double LocalPlasmaRadiusSq = LocalPlasmaRadiusCm * LocalPlasmaRadiusCm;
		for (const FPlasmaBoltPoolSlot& Slot : PlasmaBoltPool)
		{
			if (Slot.EntityId < 0 || Slot.bSeenThisFrame || Slot.LastRenderPosCm.ContainsNaN())
			{
				continue;
			}
			const bool bHostileBolt = (Slot.Team == 0 || LocalTeam == 0 || Slot.Team != LocalTeam);
			if (bHostileBolt && FVector::DistSquared(Slot.LastRenderPosCm, OwnPosCm) <= LocalPlasmaRadiusSq)
			{
				bHostilePlasmaDespawnedNearLocal = true;
				HostilePlasmaHitPosCm = Slot.LastRenderPosCm;
				break;
			}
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
				OwnDockPhase = SpaceArenaDock::DockPhaseNone;
				bOwnExteriorDockApproach = false;
				bHasServerDockPose = false;
				bHasLastOwnServerPos = false;
				EstimatedOwnServerVelCm = FVector::ZeroVector;
				TriggerLocalDeath(GetActorLocation());
			}
			else if (bLocalDead && RespawnTimer <= 0.0f && Entity.bAlive)
			{
				if (bCarriers)
				{
					ApplyLaunchFacing();
					MissileCooldown = 0.0f;
					TorpedoCooldown = 0.0f;
					// Respawn must not inherit pre-death motion or history; the next reconcile re-seeds it.
					bHasLocalPosition = false;
					OwnDockPhase = SpaceArenaDock::DockPhaseNone;
					bOwnExteriorDockApproach = false;
					bHasServerDockPose = false;
					bHasLastOwnServerPos = false;
					EstimatedOwnServerVelCm = FVector::ZeroVector;
					LocalVelocityCm = FVector::ZeroVector;
					VisualCorrectionOffsetCm = FVector::ZeroVector;
					PredictionHistoryHead = 0;
					PredictionHistoryCount = 0;
				}
				bLocalDead = false;
				RespawnTimer = 0.0f;
				ClientPlayerShield = SpaceArenaServerRules::Get().MaxShield;
				ClientPlayerHp = SpaceArenaServerRules::Get().MaxHull;
				PendingLocalDamage = 0.0f;
				PlayerShieldRegenTimer = 0.0f;
				PlayerHitIframeTimer = 0.0f;
				PlayerSpawnInvulnTimer = 1.8f;
				bMatchTargetSpeed = false;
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
					if (bHostilePlasmaDespawnedNearLocal)
					{
						LastDamageSourceEntityId = -1;
						LastDamageSourcePosCm = HostilePlasmaHitPosCm;
						DamageIndicatorAlpha = 1.0f;
					}
					else
					{
						// Attribute server-reconciled damage to nearest live enemy ship so directional arc still fires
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
					DamageLocalPlayer(
						Unexplained,
						bHostilePlasmaDespawnedNearLocal ? HostilePlasmaHitPosCm : LocalPosCm,
						true,
						bHostilePlasmaDespawnedNearLocal
					);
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

				if (bHasLastOwnServerPos && !Entity.PositionCm.ContainsNaN())
				{
					const double SnapDt = NowSec - LastOwnServerSnapTimeSec;
					if (SnapDt > 0.005 && SnapDt < 0.5)
					{
						EstimatedOwnServerVelCm = (Entity.PositionCm - LastOwnServerPosCm) / static_cast<float>(SnapDt);
					}
				}
				LastOwnServerPosCm = Entity.PositionCm;
				LastOwnServerSnapTimeSec = NowSec;
				bHasLastOwnServerPos = true;

				const uint8 PrevDockPhase = OwnDockPhase;
				const uint8 NewDockPhase = bCarriers
					? SpaceArenaDock::DecodeDockPhase(Entity.Aux)
					: SpaceArenaDock::DockPhaseNone;
				const bool bPrevExteriorDockApproach = bOwnExteriorDockApproach;
				bOwnExteriorDockApproach = bCarriers && ((Entity.Aux & 0x04u) != 0);
				// Only frame the final in-bay descent; the long exterior run-in reads badly as a cinematic.
				if (NewDockPhase == SpaceArenaDock::DockPhaseApproach && !bOwnExteriorDockApproach
					&& (PrevDockPhase != SpaceArenaDock::DockPhaseApproach || bPrevExteriorDockApproach))
				{
					LandingCinematicSec = 0.0f;
					LandingCinematicLandedSec = 0.0f;
				}

				if (NewDockPhase != SpaceArenaDock::DockPhaseNone)
				{
					ServerDockPosCm = Entity.PositionCm;
					if (NewDockPhase == SpaceArenaDock::DockPhaseApproach && EstimatedOwnServerVelCm.SizeSquared2D() > 2500.0)
					{
						const FVector HorizApproachDir = FVector(EstimatedOwnServerVelCm.X, EstimatedOwnServerVelCm.Y, 0.0).GetSafeNormal();
						ServerDockQuat = !HorizApproachDir.IsNearlyZero()
							? FRotationMatrix::MakeFromXZ(HorizApproachDir, FVector::UpVector).ToQuat()
							: SpaceArenaAssault::LaunchRotation(LocalTeam).Quaternion();
					}
					else
					{
						ServerDockQuat = SpaceArenaAssault::LaunchRotation(LocalTeam).Quaternion();
					}
					bHasServerDockPose = true;

					if (NewDockPhase == SpaceArenaDock::DockPhaseLanded && PrevDockPhase != SpaceArenaDock::DockPhaseLanded)
					{
						CruiseThrottle = 0.0f;
						EffectiveThrottle = 0.0f;
						bMatchTargetSpeed = false;
					}
					else if (NewDockPhase == SpaceArenaDock::DockPhaseApproach && PrevDockPhase != SpaceArenaDock::DockPhaseApproach)
					{
						CruiseThrottle = 0.0f;
						EffectiveThrottle = 0.0f;
						bMatchTargetSpeed = false;
						VirtualSteerStick = FVector2D::ZeroVector;
					}

					if (!bHasLocalPosition)
					{
						SimPositionCm = Entity.PositionCm;
						VisualCorrectionOffsetCm = FVector::ZeroVector;
						LocalVelocityCm = FVector::ZeroVector;
						ShipQuat = ServerDockQuat;
						ChaseCamQuat = ServerDockQuat;
						OwnGearAlpha = bOwnExteriorDockApproach ? 0.0f : 1.0f;
						OwnGearSettleCm = (NewDockPhase == SpaceArenaDock::DockPhaseLanded && !bOwnExteriorDockApproach)
							? OwnGearSettleMaxCm
							: 0.0f;
						CruiseThrottle = 0.0f;
						ClearAndSeedPredictionHistory(NowSec, SimPositionCm);
						bHasLocalPosition = true;
						SetActorLocation(SimPositionCm);
					}
					OwnDockPhase = NewDockPhase;
					continue;
				}

				if (PrevDockPhase != SpaceArenaDock::DockPhaseNone)
				{
					// Launch transition (Landed / Approach -> None): reseed prediction from server snapshot and launch velocity.
					OwnDockPhase = SpaceArenaDock::DockPhaseNone;
					bOwnExteriorDockApproach = false;
					bHasServerDockPose = false;
					SimPositionCm = Entity.PositionCm;
					VisualCorrectionOffsetCm = FVector::ZeroVector;
					bHasLocalPosition = true;

					const float DefaultLaunchSpeedCm = SpaceArenaServerRules::Get().MaxSpeedCm * 0.7f;
					FVector LaunchVelCm = (EstimatedOwnServerVelCm.SizeSquared() > 1000.0f * 1000.0f)
						? EstimatedOwnServerVelCm
						: (SpaceArenaAssault::LaunchRotation(LocalTeam).Vector() * DefaultLaunchSpeedCm);
					if (LaunchVelCm.ContainsNaN())
					{
						LaunchVelCm = SpaceArenaAssault::LaunchRotation(LocalTeam).Vector() * DefaultLaunchSpeedCm;
					}
					LocalVelocityCm = LaunchVelCm;

					const FVector LaunchDir = LaunchVelCm.GetSafeNormal();
					if (!LaunchDir.IsNearlyZero())
					{
						ShipQuat = FRotationMatrix::MakeFromXZ(LaunchDir, FVector::UpVector).ToQuat();
					}
					else
					{
						ApplyLaunchFacing();
					}
					CruiseThrottle = 0.7f;
					EffectiveThrottle = 0.7f;
					ClearAndSeedPredictionHistory(NowSec, SimPositionCm);
					SetActorLocation(SimPositionCm);
					continue;
				}

				OwnDockPhase = SpaceArenaDock::DockPhaseNone;
				bOwnExteriorDockApproach = false;
				bHasServerDockPose = false;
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

		if (SpaceArenaAssault::IsProjectile(Entity.Character))
		{
			if (bCarriers && Entity.bAlive && !Entity.PositionCm.ContainsNaN())
			{
				UpdatePlasmaBoltVisual(
					World,
					Entity,
					CurrentSnapTick,
					SafeDt,
					ServerTickHz,
					CameraLocCm,
					bHasFlakAudioCandidate,
					BestFlakTurretPosCm,
					BestFlakDistSq
				);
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
			State.LandingGearRoot.Reset();
			State.DockPhase = SpaceArenaDock::DockPhaseNone;
			State.GearAlpha = 0.0f;
			State.GearSettleCm = 0.0f;
			State.AppliedSettleOffsetCm = FVector::ZeroVector;
			State.Objective = SpaceArenaAssault::FObjectiveVisual();
		}
		State.bIsBot = Entity.bIsBot;
		State.bIsFriendly = bFriendly;
		State.OwnerId = Entity.Owner;
		State.EntityKind = Entity.Character;
		State.Team = Entity.Team;
		State.MaxHp = SpaceArenaAssault::MaxHp(Entity.Character);
		State.MaxShield = (Entity.Character <= SpaceArenaAssault::Bomber) ? SpaceArenaServerRules::Get().MaxShield : 0.0f;
		State.ShipId = static_cast<uint8>(FMath::Abs(Entity.Id) % 4);
		if (bFriendly && LockedTargetId == Entity.Id)
		{
			ResetMissileLock(-1);
		}

		const auto ComputeEngineOutwardRotation = [](float ReplicatedYawDeg, uint8 Team) -> FRotator
		{
			if (FMath::IsFinite(ReplicatedYawDeg))
			{
				// Server horizontal dir from yaw = atan2(sz, sx) is (cos(yaw), 0, sin(yaw));
				// server-to-UE direction mapping (sx, 0, sz) -> (-sz, sx, 0) gives (-sin(yaw), cos(yaw), 0).
				const double YawRad = FMath::DegreesToRadians(static_cast<double>(ReplicatedYawDeg));
				const FVector OutwardUe(-FMath::Sin(YawRad), FMath::Cos(YawRad), 0.0);
				if (!OutwardUe.IsNearlyZero())
				{
					return OutwardUe.Rotation();
				}
			}
			// Fallback to each carrier hull's aft (-X) direction: Aurora yaw 0 -> 180 deg, Bastion yaw -72 -> 108 deg.
			return FRotator(0.0, (Team == 1) ? 180.0 : 108.0, 0.0);
		};

		if (!State.Actor.IsValid())
		{
			const FVector SafeSpawnPos = Entity.PositionCm.ContainsNaN() ? FVector::ZeroVector : Entity.PositionCm;
			if (bCarriers && Entity.Character > SpaceArenaAssault::Bomber)
			{
				State.Actor = SpaceArenaAssault::SpawnObjectiveActor(
					World, Entity.Character, bFriendly, Entity.Team, Entity.Id, SafeSpawnPos, State.Objective
				);
				State.Objective.OwnerId = Entity.Owner;
				if (State.Actor.IsValid())
				{
					if (Entity.Character == SpaceArenaAssault::Engine)
					{
						State.Actor->SetActorRotation(ComputeEngineOutwardRotation(Entity.Rotation.Yaw, Entity.Team));
					}
					else if (Entity.Character == SpaceArenaAssault::Core)
					{
						State.Actor->SetActorHiddenInGame(true);
					}
				}
			}
			else
			{
				State.Actor = SpawnRemoteShipActor(
					Entity.Id, Entity.bIsBot, bFriendly, SafeSpawnPos,
					State.ThrusterPlumes, State.ThrusterMats, State.ExhaustBaseOffsets, State.LandingGearRoot,
					State.GearSettleMaxCm
				);
				if (State.Actor.IsValid() && bCarriers && Entity.Character == SpaceArenaAssault::Bomber)
				{
					constexpr float BomberScale = 1.45f;
					State.Actor->SetActorScale3D(FVector(BomberScale));
					// Settle is applied in world space: scale the leg reach, keep the pad depth.
					State.GearSettleMaxCm = FMath::Max(0.0f, LandedPadDepthCm + BomberScale * (State.GearSettleMaxCm - LandedPadDepthCm));
				}
				State.DockPhase = bCarriers ? SpaceArenaDock::DecodeDockPhase(Entity.Aux) : SpaceArenaDock::DockPhaseNone;
				State.GearAlpha = (State.DockPhase != SpaceArenaDock::DockPhaseNone) ? 1.0f : 0.0f;
				State.GearSettleCm = IsLandedOnPad(bCarriers, Entity.Aux) ? State.GearSettleMaxCm : 0.0f;
				State.AppliedSettleOffsetCm = FVector::ZeroVector;
				ApplyLandingGearVisual(
					State.LandingGearRoot.Get(),
					State.GearAlpha,
					State.Actor.IsValid() && !State.Actor->IsHidden()
				);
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
					State.GearSettleCm = IsLandedOnPad(bCarriers, Entity.Aux) ? State.GearSettleMaxCm : 0.0f;
					if (State.Actor.IsValid())
					{
						State.Actor->SetActorHiddenInGame(false);
						if (!Entity.PositionCm.ContainsNaN())
						{
							State.Actor->SetActorLocation(Entity.PositionCm);
							State.AppliedSettleOffsetCm = FVector::ZeroVector;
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
					const bool bRecentBoltHitOther = (LastPlayerBoltHitTargetId >= 0)
						&& (LastPlayerBoltHitTargetId != Entity.Id)
						&& ((NowSec - LastPlayerBoltHitWorldTimeSec) <= 0.25);
					const bool bOrdnanceTargetThis = bRecentOrdnance && (LastPlayerOrdnanceTargetId == Entity.Id);
					bool bNearAimRay = false;
					if (bRecentLaser && bHasLocalPosition && !bRecentBoltHitOther)
					{
						const FVector LocalPos = GetActorLocation();
						if (!LocalPos.ContainsNaN())
						{
							const FVector AimDir = SafeUnitDir(GetAimConvergenceWorld() - LocalPos, GetGimbalAimDirWorld());
							if (Entity.Character == SpaceArenaAssault::Core)
							{
								// Internal Core is damaged via hostile carrier hull contact once unlocked, not the internal core sphere.
								const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
								FVector HullHit = FVector::ZeroVector;
								FVector HullNormal = FVector::UpVector;
								int32 HullTeam = 0;
								if (GameMode && GameMode->RaycastCarrierHull(LocalPos, LocalPos + AimDir * 82000.0f, HullHit, HullNormal, HullTeam))
								{
									bNearAimRay = (HullTeam == Entity.Team);
								}
							}
							else
							{
								const FVector TargetPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
								if (!TargetPos.ContainsNaN())
								{
									const FVector ToTarget = TargetPos - LocalPos;
									const float DistCm = ToTarget.Size();
									if (DistCm <= 82000.0f && DistCm > 1.0f)
									{
										const FVector DirToTarget = ToTarget / DistCm;
										const float CosAngle = FVector::DotProduct(AimDir, DirToTarget);
										const float RadiusMargin = SpaceArenaAssault::HitRadiusCm(Entity.Character) + 400.0f;
										const float PerpDist = FVector::CrossProduct(ToTarget, AimDir).Size();
										bNearAimRay = (CosAngle > 0.0f && PerpDist <= RadiusMargin);
									}
								}
							}
						}
					}
					if (bRecentBoltHitThis || bOrdnanceTargetThis || bNearAimRay)
					{
						const bool bShieldHit = (Entity.Character <= SpaceArenaAssault::Bomber)
							&& ((SrvShieldDrop > 0.25f && SrvHpDrop <= 0.25f) || Entity.Shield > 0.5f);
						const SpaceArenaAssault::EHitFeedback Feedback = SpaceArenaAssault::ClassifyHit(Entity.Character, bShieldHit);
						const TCHAR* Label = TEXT("HULL HIT");
						switch (Entity.Character)
						{
						case SpaceArenaAssault::ShieldGen: Label = TEXT("SHIELD GEN HIT"); break;
						case SpaceArenaAssault::Turret:    Label = TEXT("TURRET HIT"); break;
						case SpaceArenaAssault::Engine:    Label = TEXT("ENGINE HIT"); break;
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
							const FVector HitPos = State.Actor.IsValid() ? State.Actor->GetActorLocation() : Entity.PositionCm;
							if (SpaceArenaAssault::IsSubsystem(Entity.Character))
							{
								Audio->PlayCapitalShipHit(World, false, &HitPos);
							}
							else
							{
								Audio->PlayEnemyShipHit(World, bShieldHit, Entity.Character == SpaceArenaAssault::Bomber, &HitPos);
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
					if (Entity.Character == SpaceArenaAssault::Core)
					{
						StartCarrierDeathSequence(State.Team, DeathPos);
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
			const bool bSubsystem = bCarriers && SpaceArenaAssault::IsSubsystem(Entity.Character);
			const bool bHiddenCore = bCarriers && (Entity.Character == SpaceArenaAssault::Core);
			const bool bWreckStaysVisible = bSubsystem && !bHiddenCore;
			RemoteActor->SetActorHiddenInGame(bHiddenCore || (!State.bClientAlive && !bWreckStaysVisible));
			if (bSubsystem)
			{
				State.Objective.OwnerId = Entity.Owner;
				if (Entity.Character == SpaceArenaAssault::Engine)
				{
					RemoteActor->SetActorRotation(ComputeEngineOutwardRotation(Entity.Rotation.Yaw, Entity.Team));
				}

				const bool bTurretEngaged = (Entity.Character == SpaceArenaAssault::Turret)
					&& State.bClientAlive
					&& ((Entity.Aux & 0x80u) != 0);
				FVector TurretAimDirUe = FVector::ZeroVector;
				if (bTurretEngaged)
				{
					TurretAimDirUe = SpaceArenaAssault::TurretAimDirFromEntityRotation(Entity.Rotation);
				}

				SpaceArenaAssault::UpdateObjectiveVisual(
					State.Objective, Entity.Character, State.MaxHp > 0.0f ? State.ClientHp / State.MaxHp : 1.0f,
					State.bClientAlive, static_cast<float>(NowSec), SafeDt,
					bTurretEngaged ? &TurretAimDirUe : nullptr
				);
				if (!bHiddenCore)
				{
					EmitSubsystemDamagePlume(State, Entity, *RemoteActor, NowSec);
				}
				continue;
			}
			if (!State.bClientAlive || Entity.PositionCm.ContainsNaN())
			{
				continue;
			}

			if (Entity.Character <= SpaceArenaAssault::Bomber)
			{
				State.DockPhase = bCarriers ? SpaceArenaDock::DecodeDockPhase(Entity.Aux) : SpaceArenaDock::DockPhaseNone;
				const bool bRemoteExteriorApproach = bCarriers && ((Entity.Aux & 0x04u) != 0);
				const uint8 RemoteGearPhase = bRemoteExteriorApproach ? SpaceArenaDock::DockPhaseNone : State.DockPhase;
				State.GearAlpha = SpaceArenaDock::StepLandingGearAlpha(State.GearAlpha, RemoteGearPhase, SafeDt);
				State.GearSettleCm = SpaceArenaDock::StepSettleCm(State.GearSettleCm, State.GearSettleMaxCm, RemoteGearPhase, SafeDt);
				ApplyLandingGearVisual(State.LandingGearRoot.Get(), State.GearAlpha, !RemoteActor->IsHidden());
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
				State.AppliedSettleOffsetCm = FVector::ZeroVector;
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
					State.AppliedSettleOffsetCm = FVector::ZeroVector;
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
			// Actor location carries the visual landing settle; interpolate in unsettled space.
			const FVector SettleOffsetCm(0.0f, 0.0f, State.GearSettleCm);
			const FVector NewRenderPos = FMath::VInterpTo(RemoteActor->GetActorLocation() + State.AppliedSettleOffsetCm, Extrapolated, SafeDt, 22.0f);
			if (!NewRenderPos.ContainsNaN())
			{
				RemoteActor->SetActorLocation(NewRenderPos - SettleOffsetCm);
				State.AppliedSettleOffsetCm = SettleOffsetCm;
			}

			// Gimbal-free quaternion orientation + FS2 turn-bank
			if (Entity.Character == SpaceArenaAssault::Torpedo)
			{
				if (State.SnapVelocityCm.SizeSquared() > 100.0f)
				{
					State.SmoothedQuat = State.SnapVelocityCm.GetSafeNormal().Rotation().Quaternion();
				}
				State.VisualBankDeg = 0.0f;
			}
			else if (State.DockPhase == SpaceArenaDock::DockPhaseLanded)
			{
				const FQuat RemoteDockQuat = SpaceArenaAssault::LaunchRotation(Entity.Team).Quaternion();
				State.SmoothedQuat = FQuat::Slerp(State.SmoothedQuat, RemoteDockQuat, 1.0f - FMath::Exp(-SafeDt * 10.0f)).GetNormalized();
				State.VisualBankDeg = FMath::FInterpTo(State.VisualBankDeg, 0.0f, SafeDt, 10.0f);
			}
			else if (State.SnapVelocityCm.SizeSquared() > 62500.0f)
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

	bHasReconciledPlasmaSnapshot = true;
	if (bHasFlakAudioCandidate && Audio)
	{
		Audio->PlayFlakTurretFire3D(World, BestFlakTurretPosCm);
	}
	FinalizePlasmaBoltPool(World);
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
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
	constexpr float MaxTurn = ASpaceArenaPawn::BaseMaxTurnDeg;
	constexpr float Dt60 = 1.0f / 60.0f;

	// Mouse-aim: one mouse flick turns the ship by exactly the commanded angle, then the turn stops on its own
	const float Dts[3] = { Dt60, 1.0f / 120.0f, 1.0f / 12.0f };
	for (const float Dt : Dts)
	{
		FVector2D Stick = FVector2D::ZeroVector;
		float YawRate = 0.0f, PitchRate = 0.0f;
		double TotalYaw = StepSteering(Stick, YawRate, PitchRate, FVector2D(0.5, 0.0), Dt, MaxTurn).X;
		double PeakYaw = TotalYaw;
		for (int32 i = 0, N = FMath::RoundToInt(3.0f / Dt); i < N; ++i)
		{
			TotalYaw += StepSteering(Stick, YawRate, PitchRate, FVector2D::ZeroVector, Dt, MaxTurn).X;
			PeakYaw = FMath::Max(PeakYaw, TotalYaw);
		}
		const double Commanded = 0.5 * AimConeDeg;
		TestTrue(FString::Printf(TEXT("Flick turns by the commanded angle at dt=%.4f"), Dt), FMath::IsNearlyEqual(TotalYaw, Commanded, 0.05));
		TestTrue(FString::Printf(TEXT("Turn never overshoots the aim point at dt=%.4f"), Dt), PeakYaw <= Commanded + 1e-3);
		TestTrue(FString::Printf(TEXT("Aim offset drains and the turn stops at dt=%.4f"), Dt), Stick.IsZero() && YawRate == 0.0f);
	}

	auto Run = [&](FVector2D& Stick, float& YawRate, float& PitchRate, const FVector2D& Delta, int32 Count)
	{
		for (int32 i = 0; i < Count; ++i) { StepSteering(Stick, YawRate, PitchRate, Delta, Dt60, MaxTurn); }
	};

	FVector2D Stick = FVector2D::ZeroVector;
	float YawRate = 0.0f, PitchRate = 0.0f;
	Run(Stick, YawRate, PitchRate, FVector2D(10.0, -10.0), 1);
	TestTrue(TEXT("Aim offset clamps to the cone"), Stick.Size() <= 1.0 + 1e-6);
	Run(Stick, YawRate, PitchRate, FVector2D(0.1, -0.1), 30);
	TestTrue(TEXT("Sustained mouse motion turns at the capped max rate"),
		FMath::IsNearlyEqual(FVector2D(YawRate, PitchRate).Size(), MaxTurn, 2.0f) && YawRate > 0.0f && PitchRate < 0.0f);

	Run(Stick, YawRate, PitchRate, -Stick, 1);
	TestTrue(TEXT("Pulling the mouse back onto the nose stops the turn at once"), Stick.IsZero() && YawRate == 0.0f && PitchRate == 0.0f);

	Run(Stick, YawRate, PitchRate, FVector2D(2.0, 0.0), 1);
	Run(Stick, YawRate, PitchRate, FVector2D::ZeroVector, 180);
	TestTrue(TEXT("Aim parked at the cone edge keeps turning at max rate without mouse travel"),
		FMath::IsNearlyEqual(Stick.X, 1.0, 1e-6) && FMath::IsNearlyEqual(YawRate, MaxTurn, 0.5f));
	Run(Stick, YawRate, PitchRate, FVector2D(-0.2, 0.0), 1);
	Run(Stick, YawRate, PitchRate, FVector2D::ZeroVector, 180);
	TestTrue(TEXT("Moving the aim back inside the edge lets the turn settle"), Stick.IsZero() && YawRate == 0.0f);

	const FVector Local(1.0, 1.0, 1.0);
	const FVector Shaped = ShapeCarriersThrust(Local, false);
	TestTrue(TEXT("Carriers non-drift attenuates strafe, keeps forward"), Shaped.Equals(FVector(1.0, 0.35, 0.35), 1e-4));
	TestTrue(TEXT("Carriers reverse is attenuated"), FMath::IsNearlyEqual(ShapeCarriersThrust(FVector(-1.0, 0.0, 0.0), false).X, -0.55, 1e-4));
	TestTrue(TEXT("Carriers drift keeps full strafe"), ShapeCarriersThrust(Local, true).Equals(Local));
	TestTrue(TEXT("Carriers cruise 130 m/s, boost 205 m/s"),
		FMath::IsNearlyEqual(CruiseMaxSpeedCm(true), 13000.0f) &&
		FMath::IsNearlyEqual(CruiseMaxSpeedCm(true) * BoostSpeedMultiplier(true), 20500.0f, 0.1f) &&
		FMath::IsNearlyEqual(CruiseMaxSpeedCm(false), 25000.0f));

	// Keyboard Q/E rolls around the forward axis instead of yawing; verify ComputeShipRollRad sign convention (right wing down > 0)
	const FQuat LevelQuat = FQuat::Identity;
	TestTrue(TEXT("Level ship has zero roll"), FMath::IsNearlyZero(ComputeShipRollRad(LevelQuat), 1e-4f));
	const FQuat RightWingDownQuat = (LevelQuat * FQuat(FVector::ForwardVector, -FMath::DegreesToRadians(35.0f))).GetNormalized();
	TestTrue(TEXT("Right wing down yields positive roll radians"), FMath::IsNearlyEqual(ComputeShipRollRad(RightWingDownQuat), FMath::DegreesToRadians(35.0f), 1e-3f));
	const FQuat LeftWingDownQuat = (LevelQuat * FQuat(FVector::ForwardVector, FMath::DegreesToRadians(35.0f))).GetNormalized();
	TestTrue(TEXT("Left wing down yields negative roll radians"), FMath::IsNearlyEqual(ComputeShipRollRad(LeftWingDownQuat), -FMath::DegreesToRadians(35.0f), 1e-3f));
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
	FSpaceArenaCarriersTurnSweetSpotTest,
	"SpaceArena.Carriers.TurnSweetSpot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarriersTurnSweetSpotTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestTrue(TEXT("f <= 0.3 stays at 1.0"),
		FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.0f), 1.0f, 1e-4f)
		&& FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.3f), 1.0f, 1e-4f));
	TestTrue(TEXT("f = 0.4 ramps halfway to 1.15"),
		FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.4f), 1.075f, 1e-4f));
	TestTrue(TEXT("f in [0.5, 0.7] hits 1.15 peak"),
		FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.5f), 1.15f, 1e-4f)
		&& FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.6f), 1.15f, 1e-4f)
		&& FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.7f), 1.15f, 1e-4f));
	TestTrue(TEXT("f = 0.85 ramps halfway from 1.15 to 0.92"),
		FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(0.85f), 1.035f, 1e-4f));
	TestTrue(TEXT("f >= 1.0 clamps to 0.92"),
		FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(1.0f), 0.92f, 1e-4f)
		&& FMath::IsNearlyEqual(ComputeCarriersTurnSweetSpotFactor(1.5f), 0.92f, 1e-4f));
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
	const SpaceArenaAssault::FScopedTestMapClient MapScope;
	if (!TestTrue(TEXT("Test client loads maps/carriers.toml"), MapScope.bMapLoaded))
	{
		return false;
	}

	// v6 Aurora twin lateral -Y bays derived from SpaceArenaAssault::CarrierOriginCm(1):
	// Bay 01 x -590..-340, Bay 02 x -920..-670, solid 80 m divider x -670..-590,
	// interior y -350..-170 (open exit at -Y, rear wall at y -170), z -50..12.
	const FVector AuroraOriginCm = SpaceArenaAssault::CarrierOriginCm(1);
	auto Hangar = [AuroraOriginCm](double X, double Y, double Z) { return AuroraOriginCm + FVector(X, Y, Z) * 100.0; };
	const FVector Inside = Hangar(-465.0, -220.0, -19.0);
	const FVector InsideBay02 = Hangar(-795.0, -220.0, -19.0);
	constexpr float Dt = 1.0f / 60.0f;

	FVector Sim = Inside;
	FVector Vel(0.0, -25000.0, 0.0);
	const float Exit1Impact = StepPredictedPosition(true, Sim, Vel, Hangar(-465.0, -420.0, -19.0) - Inside);
	TestTrue(TEXT("Bay 01 open -Y exit is not blocked"), Sim.Equals(Hangar(-465.0, -420.0, -19.0), 0.01) && Vel.Y == -25000.0 && Exit1Impact == 0.0f);

	Sim = InsideBay02;
	Vel = FVector(0.0, -25000.0, 0.0);
	const float Exit2Impact = StepPredictedPosition(true, Sim, Vel, Hangar(-795.0, -420.0, -19.0) - InsideBay02);
	TestTrue(TEXT("Bay 02 open -Y exit is not blocked"), Sim.Equals(Hangar(-795.0, -420.0, -19.0), 0.01) && Vel.Y == -25000.0 && Exit2Impact == 0.0f);

	Sim = Inside;
	Vel = FVector(25000.0, 25000.0, 0.0);
	const float RearWallImpact = StepPredictedPosition(true, Sim, Vel, Hangar(-465.0, -100.0, -19.0) - Inside);
	TestTrue(TEXT("Step into rear wall stays on the bay side"), Sim.Y < Hangar(0.0, -170.0, 0.0).Y);
	TestTrue(TEXT("Inward velocity is removed, tangential kept"), FMath::IsNearlyZero(Vel.Y, 0.01) && Vel.X == 25000.0);
	TestTrue(TEXT("Rear wall impact reports inward normal speed in m/s"), FMath::IsNearlyEqual(RearWallImpact, 250.0f, 1.0f));

	Sim = Inside;
	Vel = FVector(-25000.0, 0.0, 0.0);
	const float DividerImpact = StepPredictedPosition(true, Sim, Vel, InsideBay02 - Inside);
	TestTrue(TEXT("Solid 80 m divider blocks flight between Bay 01 and Bay 02"), Sim.X > Hangar(-590.0, 0.0, 0.0).X && FMath::IsNearlyZero(Vel.X, 0.01) && DividerImpact > 200.0f);

	Sim = Inside;
	Vel = FVector(25000.0, -25000.0, 0.0);
	const float DepartImpact = StepPredictedPosition(true, Sim, Vel, Vel * Dt);
	TestTrue(TEXT("Departing velocity is untouched"), Vel.Equals(FVector(25000.0, -25000.0, 0.0), 0.01) && DepartImpact == 0.0f);

	FVector HitPos, HitNormal;
	TestTrue(TEXT("Zero step inside the ejection radius reports contact"),
		SweepCarrierHull(Hangar(-465.0, -168.0, -19.0), Hangar(-465.0, -168.0, -19.0), HitPos, HitNormal));
	TestTrue(TEXT("Zero step inside the solid divider reports contact"),
		SweepCarrierHull(Hangar(-630.0, -220.0, -19.0), Hangar(-630.0, -220.0, -19.0), HitPos, HitNormal));

	// A correction that points through the rear wall must stop on the server's side.
	Vel = FVector(0.0, 25000.0, 0.0);
	const FVector ThroughWall = Hangar(-465.0, -100.0, -19.0) - Inside;
	const FVector Applied = ResolveSoftCorrection(true, Inside, Inside, Vel, ThroughWall);
	TestTrue(TEXT("Soft correction keeps the server's side of the rear wall"), (Inside + Applied).Y < Hangar(0.0, -170.0, 0.0).Y);

	// Legal path around the bay mouth: the Auth -> Sim chord clips the divider corner, but the correction step itself is free.
	const FVector AroundAuth = Hangar(-575.0, -240.0, -19.0);
	const FVector AroundSim = Hangar(-630.0, -330.0, -19.0);
	FVector AroundVel(1000.0, -2000.0, 0.0);
	const FVector ZeroApplied = ResolveSoftCorrection(true, AroundAuth, AroundSim, AroundVel, FVector::ZeroVector);
	TestTrue(TEXT("Zero correction is untouched and keeps velocity"),
		ZeroApplied.IsZero() && AroundVel.Equals(FVector(1000.0, -2000.0, 0.0), 0.01));
	const FVector SmallError(0.0, -100.0, 0.0);
	const FVector SmallApplied = ResolveSoftCorrection(true, AroundAuth, AroundSim, AroundVel, SmallError);
	TestTrue(TEXT("1m -Y correction past the mouth is applied in full without velocity change"),
		SmallApplied.Equals(SmallError, 0.01) && AroundVel.Equals(FVector(1000.0, -2000.0, 0.0), 0.01));

	// Sim sits on the wrong side of the rear wall; a correction back to the server's free side must not be vetoed.
	const FVector WrongSideSim = Hangar(-465.0, -100.0, -19.0);
	FVector WrongSideVel(0.0, 25000.0, 0.0);
	const FVector BackToServer = Inside - WrongSideSim;
	const FVector BackApplied = ResolveSoftCorrection(true, Inside, WrongSideSim, WrongSideVel, BackToServer);
	TestTrue(TEXT("Correction across the rear wall to the server's free side is allowed"),
		BackApplied.Equals(BackToServer, 0.01));

	FVector Offset = ThroughWall;
	ClampVisualOffsetToHull(true, Inside, Offset);
	TestTrue(TEXT("Visual smoothing cannot tunnel through the rear wall"), (Inside + Offset).Y < Hangar(0.0, -170.0, 0.0).Y);

	Sim = Inside;
	Vel = FVector(0.0, 25000.0, 0.0);
	const FVector LegacyStep = Hangar(-465.0, -100.0, -19.0) - Inside;
	StepPredictedPosition(false, Sim, Vel, LegacyStep);
	Offset = LegacyStep;
	ClampVisualOffsetToHull(false, Inside, Offset);
	TestTrue(TEXT("Legacy layout ignores the hull"),
		Sim.Equals(Inside + LegacyStep, 0.01) && Vel.Y == 25000.0 && Offset.Equals(LegacyStep, 0.01)
		&& ResolveSoftCorrection(false, Inside, Inside, Vel, LegacyStep).Equals(LegacyStep, 0.01));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaLandingGearDockTest,
	"SpaceArena.Carriers.LandingGearDock",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaLandingGearDockTest::RunTest(const FString& Parameters)
{
	(void)Parameters;

	// Aux low 2 bits decode dock phase; upper bits are ignored; 3 falls back to None.
	TestEqual(TEXT("Aux 0 decodes to None"), SpaceArenaDock::DecodeDockPhase(0x00), SpaceArenaDock::DockPhaseNone);
	TestEqual(TEXT("Aux 1 decodes to Approach"), SpaceArenaDock::DecodeDockPhase(0x01), SpaceArenaDock::DockPhaseApproach);
	TestEqual(TEXT("Aux 2 decodes to Landed"), SpaceArenaDock::DecodeDockPhase(0x02), SpaceArenaDock::DockPhaseLanded);
	TestEqual(TEXT("Aux upper bits ignored for Landed"), SpaceArenaDock::DecodeDockPhase(0xFE), SpaceArenaDock::DockPhaseLanded);
	TestEqual(TEXT("Aux 3 falls back to None"), SpaceArenaDock::DecodeDockPhase(0x03), SpaceArenaDock::DockPhaseNone);

	// Gear extends over 0.6 s on Approach/Landed and clamps at 1.0.
	float Alpha = 0.0f;
	Alpha = SpaceArenaDock::StepLandingGearAlpha(Alpha, SpaceArenaDock::DockPhaseApproach, 0.3f);
	TestTrue(TEXT("Gear is halfway extended after 0.3 s"), FMath::IsNearlyEqual(Alpha, 0.5f, 0.001f));
	Alpha = SpaceArenaDock::StepLandingGearAlpha(Alpha, SpaceArenaDock::DockPhaseLanded, 0.5f);
	TestTrue(TEXT("Gear clamps at 1.0"), FMath::IsNearlyEqual(Alpha, 1.0f, 0.001f));

	// Gear retracts over 0.4 s after launch (None) and clamps at 0.0.
	Alpha = SpaceArenaDock::StepLandingGearAlpha(Alpha, SpaceArenaDock::DockPhaseNone, 0.2f);
	TestTrue(TEXT("Gear is halfway retracted after 0.2 s"), FMath::IsNearlyEqual(Alpha, 0.5f, 0.001f));
	Alpha = SpaceArenaDock::StepLandingGearAlpha(Alpha, SpaceArenaDock::DockPhaseNone, 0.5f);
	TestTrue(TEXT("Gear clamps at 0.0"), FMath::IsNearlyEqual(Alpha, 0.0f, 0.001f));
	return true;
}

#endif
