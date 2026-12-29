#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PopgunClientComponent.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaVisuals.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
	// FreeSpace 2 weapon & combat constants
	constexpr float LaserBaseSpeedCm = 95000.0f;       // 950 m/s
	constexpr float CarriersLaserRangeCm = 80000.0f;   // 800 m matching server carriers hitscan laser range
	constexpr float LaserLifetimeSec = 0.90f;
	constexpr float LaserFireIntervalSec = 0.14f;
	constexpr float LaserDefaultConvCm = 45000.0f;     // 450 m default convergence
	constexpr float LaserHitRadiusCm = 400.0f;         // 4.0 m hit sphere matching SpaceConfig::ship_radius
	constexpr float PlayerHitRadiusCm = 340.0f;
	constexpr float PlayerLaserDmg = 15.0f;
	constexpr float OverdriveLaserDmg = 22.5f;
	constexpr float ShieldRegenDelaySec = 2.0f;

	constexpr float TargetSensorRangeCm = 750000.0f;   // 7500 m full-arena target selection range
	constexpr float MissileSpeedCm = 42000.0f;         // 420 m/s (arena)
	constexpr float CarriersMissileSpeedCm = 32000.0f; // 320 m/s (carriers server-aligned)
	constexpr float MissileLifetimeSec = 6.0f;
	constexpr float MissileLockTimeSec = 1.15f;
	constexpr float MissileLockWindowSec = 3.0f;       // Fixed firing opportunity window once locked
	constexpr float MissileLockMinRangeCm = 400.0f;    // > 4 m minimum lock distance
	constexpr float MissileLockMaxRangeCm = 40000.0f;  // <= 400 m matching default rules-space guidance search
	constexpr float MissileLockCos = 0.9510565f;       // cos(18 deg) ship-forward half-angle
	constexpr float MissileCooldownSec = 0.90f;
	constexpr float CarriersMissileCooldownSec = 1.50f;
	constexpr float MissileRegenSec = 8.0f;
	constexpr float MissileDetonateCm = 900.0f;
	constexpr float MissileDamage = 80.0f;

	constexpr float BotFireConeCos = 0.9271838f;       // cos(22 deg)

	struct FMissileLockState
	{
		float Progress = 0.0f;
		float RemainingSec = 0.0f;
		bool bLockAcquired = false;
	};

	enum class EMissileLockStepResult : uint8
	{
		Cleared,
		Acquiring,
		JustLocked,
		Locked,
		Expired
	};

	bool IsFiniteVector(const FVector& V)
	{
		return FMath::IsFinite(V.X) && FMath::IsFinite(V.Y) && FMath::IsFinite(V.Z);
	}

	bool IsPointInCameraFrustum(
		const FVector& CamLoc,
		const FRotator& CamRot,
		float HorizFovDeg,
		float AspectRatio,
		const FVector& TargetPosCm
	)
	{
		if (!IsFiniteVector(CamLoc) || !IsFiniteVector(TargetPosCm) || CamRot.ContainsNaN()
			|| !FMath::IsFinite(HorizFovDeg) || HorizFovDeg <= 1.0f || HorizFovDeg >= 179.0f
			|| !FMath::IsFinite(AspectRatio) || AspectRatio <= KINDA_SMALL_NUMBER)
		{
			return false;
		}

		const FRotationMatrix CamMat(CamRot);
		const FVector CamFwd = CamMat.GetUnitAxis(EAxis::X);
		const FVector CamRight = CamMat.GetUnitAxis(EAxis::Y);
		const FVector CamUp = CamMat.GetUnitAxis(EAxis::Z);

		const FVector ToTarget = TargetPosCm - CamLoc;
		const double Depth = FVector::DotProduct(ToTarget, CamFwd);
		if (!FMath::IsFinite(Depth) || Depth <= 0.0)
		{
			return false;
		}

		const double TanHalfHoriz = FMath::Tan(FMath::DegreesToRadians(static_cast<double>(HorizFovDeg) * 0.5));
		const double TanHalfVert = TanHalfHoriz / static_cast<double>(AspectRatio);
		const double Right = FVector::DotProduct(ToTarget, CamRight);
		const double Up = FVector::DotProduct(ToTarget, CamUp);
		return FMath::IsFinite(Right) && FMath::IsFinite(Up)
			&& FMath::Abs(Right) <= Depth * TanHalfHoriz
			&& FMath::Abs(Up) <= Depth * TanHalfVert;
	}

	bool EvaluateMissileLockGeometry(
		const FVector& LocalPosCm,
		const FVector& ShipFwd,
		const FVector& TargetPosCm,
		float MaxRangeCm = MissileLockMaxRangeCm,
		float MinCos = MissileLockCos
	)
	{
		if (!IsFiniteVector(LocalPosCm) || !IsFiniteVector(ShipFwd) || !IsFiniteVector(TargetPosCm))
		{
			return false;
		}

		const FVector UnitFwd = ShipFwd.GetSafeNormal();
		if (UnitFwd.IsNearlyZero() || !IsFiniteVector(UnitFwd))
		{
			return false;
		}

		const FVector ToTarget = TargetPosCm - LocalPosCm;
		const float DistCm = ToTarget.Size();
		if (!FMath::IsFinite(DistCm) || DistCm <= MissileLockMinRangeCm || DistCm > MaxRangeCm)
		{
			return false;
		}

		const FVector DirToTarget = ToTarget / DistCm;
		const float Dot = FVector::DotProduct(UnitFwd, DirToTarget);
		return FMath::IsFinite(Dot) && Dot >= MinCos;
	}

	EMissileLockStepResult StepMissileLockState(
		FMissileLockState& State,
		bool bEligible,
		float AcquireDeltaSeconds,
		float WindowDeltaSeconds = -1.0f,
		float LockTimeSec = MissileLockTimeSec
	)
	{
		if (!bEligible)
		{
			State.Progress = 0.0f;
			State.RemainingSec = 0.0f;
			State.bLockAcquired = false;
			return EMissileLockStepResult::Cleared;
		}

		const float SafeAcquireDt = (FMath::IsFinite(AcquireDeltaSeconds) && AcquireDeltaSeconds > 0.0f) ? AcquireDeltaSeconds : 0.0f;
		const float SafeWindowDt = (WindowDeltaSeconds >= 0.0f && FMath::IsFinite(WindowDeltaSeconds))
			? FMath::Max(SafeAcquireDt, WindowDeltaSeconds)
			: SafeAcquireDt;
		if (State.bLockAcquired)
		{
			State.RemainingSec -= SafeWindowDt;
			if (State.RemainingSec <= 0.0f)
			{
				State.Progress = 0.0f;
				State.RemainingSec = 0.0f;
				State.bLockAcquired = false;
				return EMissileLockStepResult::Expired;
			}
			State.Progress = 1.0f;
			return EMissileLockStepResult::Locked;
		}

		const float EffectiveLockTimeSec = (FMath::IsFinite(LockTimeSec) && LockTimeSec > KINDA_SMALL_NUMBER)
			? LockTimeSec
			: MissileLockTimeSec;
		State.Progress += SafeAcquireDt / EffectiveLockTimeSec;
		if (State.Progress >= 1.0f)
		{
			State.Progress = 1.0f;
			State.RemainingSec = MissileLockWindowSec;
			State.bLockAcquired = true;
			return EMissileLockStepResult::JustLocked;
		}

		State.RemainingSec = 0.0f;
		return EMissileLockStepResult::Acquiring;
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

FVector ASpaceArenaPawn::GetMuzzleOriginWorld() const
{
	return GetActorLocation() + ShipQuat.RotateVector(FVector(110.0f, 0.0f, 0.0f));
}

void ASpaceArenaPawn::GetViewAimRay(FVector& OutOrigin, FVector& OutDir) const
{
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	if (!bCockpitView && Camera != nullptr)
	{
		OutOrigin = Camera->GetComponentLocation();
		OutDir = SafeUnitDir(Camera->GetComponentRotation().Vector(), ShipFwd);
	}
	else
	{
		OutOrigin = GetMuzzleOriginWorld();
		OutDir = ShipFwd;
	}
}

FVector ASpaceArenaPawn::GetAimDirWorld() const
{
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	if (bCockpitView || Camera == nullptr)
	{
		return ShipFwd;
	}
	FVector ViewOrigin, ViewDir;
	GetViewAimRay(ViewOrigin, ViewDir);
	const FVector FocalWorld = ViewOrigin + ViewDir * LaserDefaultConvCm;
	return SafeUnitDir(FocalWorld - GetMuzzleOriginWorld(), ShipFwd);
}

FVector ASpaceArenaPawn::GetGimbalAimDirWorld() const
{
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector AimDir = GetAimDirWorld();
	const float CosAngle = FMath::Clamp(FVector::DotProduct(ShipFwd, AimDir), -1.0f, 1.0f);
	const float AngleRad = FMath::Acos(CosAngle);
	const float MaxRad = FMath::DegreesToRadians(GimbalConeDeg);
	if (AngleRad <= MaxRad || AngleRad < 1e-4f)
	{
		return AimDir;
	}
	const FVector Ortho = (AimDir - ShipFwd * CosAngle).GetSafeNormal();
	if (Ortho.IsNearlyZero())
	{
		return ShipFwd;
	}
	return SafeUnitDir(ShipFwd * FMath::Cos(MaxRad) + Ortho * FMath::Sin(MaxRad), ShipFwd);
}

FVector ASpaceArenaPawn::ComputeTargetLeadPosition(const FVector& TargetPosCm, const FVector& TargetVelCm) const
{
	const FVector SafeVel = TargetVelCm.ContainsNaN() ? FVector::ZeroVector : TargetVelCm;
	const FVector MuzzleOrigin = GetMuzzleOriginWorld();
	const float BoltSpeed = FMath::Max(GetEffectiveLaserSpeedCm(), 10000.0f);
	const float T0 = FMath::Clamp(FVector::Dist(MuzzleOrigin, TargetPosCm) / BoltSpeed, 0.0f, 2.5f);
	const FVector P1 = TargetPosCm + SafeVel * T0;
	const float T1 = FMath::Clamp(FVector::Dist(MuzzleOrigin, P1) / BoltSpeed, 0.0f, 2.5f);
	return TargetPosCm + SafeVel * T1;
}

FVector ASpaceArenaPawn::GetAimConvergenceWorld(float* OutAimRangeCm, bool* bOutSnappedToLead, int64* OutSnappedTargetId) const
{
	const FVector MuzzleOrigin = GetMuzzleOriginWorld();
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector GimbalDir = GetGimbalAimDirWorld();
	FVector ViewOrigin, ViewDir;
	GetViewAimRay(ViewOrigin, ViewDir);
	const float MaxGimbalRad = FMath::DegreesToRadians(GimbalConeDeg);
	const float MaxGimbalCos = FMath::Cos(MaxGimbalRad);

	auto ClampToGimbalCone = [&](const FVector& Dir) -> FVector
	{
		const FVector UnitDir = SafeUnitDir(Dir, ShipFwd);
		const float CosA = FMath::Clamp(FVector::DotProduct(ShipFwd, UnitDir), -1.0f, 1.0f);
		if (CosA >= MaxGimbalCos)
		{
			return UnitDir;
		}
		const FVector Ortho = (UnitDir - ShipFwd * CosA).GetSafeNormal();
		if (Ortho.IsNearlyZero())
		{
			return ShipFwd;
		}
		return SafeUnitDir(ShipFwd * FMath::Cos(MaxGimbalRad) + Ortho * FMath::Sin(MaxGimbalRad), ShipFwd);
	};

	const float SnapEnterCos = FMath::Cos(FMath::DegreesToRadians(6.2f));
	const float SnapExitCos = FMath::Cos(FMath::DegreesToRadians(7.8f));
	const float BestCos = FMath::Cos(FMath::DegreesToRadians(18.0f));
	const bool bCarriers = IsCarriersAssault();
	const float MaxLaserRangeCm = bCarriers ? CarriersLaserRangeCm : 150000.0f;

	auto ComputeValidHostileAimPoint = [&](const FRemoteShipState& Ship, float& OutDistCm, FVector& OutAimPos, FVector& OutToAimDir) -> bool
	{
		if (Ship.bIsFriendly || !Ship.bClientAlive || !Ship.Actor.IsValid())
		{
			return false;
		}
		const FVector EnemyPos = Ship.Actor->GetActorLocation();
		if (EnemyPos.ContainsNaN())
		{
			return false;
		}
		OutDistCm = FVector::Dist(MuzzleOrigin, EnemyPos);
		if (OutDistCm < 300.0f || OutDistCm > MaxLaserRangeCm)
		{
			return false;
		}
		// Carriers lasers are server hitscan with lag compensation: aim at current displayed position, never lead ahead.
		OutAimPos = bCarriers ? EnemyPos : ComputeTargetLeadPosition(EnemyPos, Ship.SnapVelocityCm);
		OutToAimDir = SafeUnitDir(OutAimPos - MuzzleOrigin, GimbalDir);
		return true;
	};

	// 1. Magnetic snap against center-screen view ray (6.2 deg enter / 7.8 deg exit), gated by muzzle gimbal cone
	bool bSnapped = false;
	int64 SnapId = -1;
	FVector SnapAimPos = FVector::ZeroVector;
	FVector SnapToAimDir = GimbalDir;
	float BestSnapDot = -1.0f;

	auto TrySnapShip = [&](int64 Id, const FRemoteShipState& Ship, bool bRequireBest) -> bool
	{
		float DistCm = 0.0f;
		FVector AimPos, ToAimDir;
		const float MaxSnapDistCm = bCarriers ? CarriersLaserRangeCm : 145000.0f;
		if (!ComputeValidHostileAimPoint(Ship, DistCm, AimPos, ToAimDir) || DistCm > MaxSnapDistCm)
		{
			return false;
		}
		if (FVector::DotProduct(ShipFwd, ToAimDir) < MaxGimbalCos)
		{
			return false;
		}
		const float ThresholdCos = (bAimMagnetLatched && AimMagnetTargetId == Id) ? SnapExitCos : SnapEnterCos;
		const FVector ViewToAimDir = SafeUnitDir(AimPos - ViewOrigin, ViewDir);
		const float ViewDot = FVector::DotProduct(ViewDir, ViewToAimDir);
		if (ViewDot < ThresholdCos)
		{
			return false;
		}
		if (!bRequireBest || ViewDot > BestSnapDot)
		{
			bSnapped = true;
			SnapId = Id;
			SnapAimPos = AimPos;
			SnapToAimDir = ToAimDir;
			BestSnapDot = ViewDot;
			return true;
		}
		return false;
	};

	if (LockedTargetId >= 0)
	{
		if (const FRemoteShipState* LockedState = RemoteShips.Find(LockedTargetId))
		{
			TrySnapShip(LockedTargetId, *LockedState, false);
		}
	}
	if (!bSnapped)
	{
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (Entry.Key == LockedTargetId)
			{
				continue;
			}
			TrySnapShip(Entry.Key, Entry.Value, true);
		}
	}

	if (bSnapped)
	{
		bAimMagnetLatched = true;
		AimMagnetTargetId = SnapId;
		const float AimDistCm = FVector::Dist(MuzzleOrigin, SnapAimPos);
		const float AimRangeCm = FMath::Clamp(AimDistCm, 3000.0f, MaxLaserRangeCm);
		if (OutAimRangeCm)
		{
			*OutAimRangeCm = AimRangeCm;
		}
		if (bOutSnappedToLead)
		{
			*bOutSnappedToLead = true;
		}
		if (OutSnappedTargetId)
		{
			*OutSnappedTargetId = SnapId;
		}
		return MuzzleOrigin + ClampToGimbalCone(SnapToAimDir) * AimDistCm;
	}

	// 2. Non-snapped convergence range: closest-to-reticle hostile in 18 deg cone, else forward locked target, else default/raycast
	bAimMagnetLatched = false;
	AimMagnetTargetId = 0;

	float AimRangeCm = bCarriers ? CarriersLaserRangeCm : LaserDefaultConvCm;
	float BestRangeDot = BestCos;
	bool bFoundConeHostile = false;
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		float DistCm = 0.0f;
		FVector AimPos, ToAimDir;
		if (!ComputeValidHostileAimPoint(Entry.Value, DistCm, AimPos, ToAimDir))
		{
			continue;
		}
		if (FVector::DotProduct(ShipFwd, ToAimDir) < MaxGimbalCos)
		{
			continue;
		}
		const FVector ViewToAimDir = SafeUnitDir(AimPos - ViewOrigin, ViewDir);
		const float ViewDot = FVector::DotProduct(ViewDir, ViewToAimDir);
		if (ViewDot >= BestRangeDot)
		{
			BestRangeDot = ViewDot;
			AimRangeCm = FMath::Clamp(FVector::Dist(MuzzleOrigin, AimPos), 3000.0f, MaxLaserRangeCm);
			bFoundConeHostile = true;
		}
	}

	if (!bFoundConeHostile && LockedTargetId >= 0)
	{
		if (const FRemoteShipState* LockedState = RemoteShips.Find(LockedTargetId))
		{
			float DistCm = 0.0f;
			FVector AimPos, ToAimDir;
			if (ComputeValidHostileAimPoint(*LockedState, DistCm, AimPos, ToAimDir)
				&& FVector::DotProduct(ShipFwd, ToAimDir) > 0.25f)
			{
				AimRangeCm = FMath::Clamp(FVector::Dist(MuzzleOrigin, AimPos), 3000.0f, MaxLaserRangeCm);
				bFoundConeHostile = true;
			}
		}
	}

	if (bCarriers && !bFoundConeHostile)
	{
		if (const UWorld* World = GetWorld())
		{
			if (const ASpaceArenaGameMode* GameMode = Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()))
			{
				const FVector RayStart = (!bCockpitView && Camera != nullptr) ? ViewOrigin : MuzzleOrigin;
				const FVector RayDir = (!bCockpitView && Camera != nullptr) ? ViewDir : GimbalDir;
				const FVector RayEnd = RayStart + RayDir * CarriersLaserRangeCm;
				FVector HitPos = FVector::ZeroVector;
				FVector HitNormal = FVector::UpVector;
				int32 HullTeam = 0;
				if (GameMode->RaycastCarrierHull(RayStart, RayEnd, HitPos, HitNormal, HullTeam))
				{
					AimRangeCm = FMath::Clamp(FVector::Dist(RayStart, HitPos), 3000.0f, CarriersLaserRangeCm);
				}
				if (GameMode->RaycastObstacle(RayStart, RayStart + RayDir * AimRangeCm, HitPos))
				{
					AimRangeCm = FMath::Clamp(FVector::Dist(RayStart, HitPos), 3000.0f, CarriersLaserRangeCm);
				}
			}
		}
	}

	if (OutAimRangeCm)
	{
		*OutAimRangeCm = AimRangeCm;
	}
	if (bOutSnappedToLead)
	{
		*bOutSnappedToLead = false;
	}
	if (OutSnappedTargetId)
	{
		*OutSnappedTargetId = -1;
	}
	const FVector DesiredConv = (!bCockpitView && Camera != nullptr)
		? (ViewOrigin + ViewDir * AimRangeCm)
		: (MuzzleOrigin + GimbalDir * AimRangeCm);
	const FVector MuzzleToConv = DesiredConv - MuzzleOrigin;
	const float ConvDist = FMath::Max(MuzzleToConv.Size(), 3000.0f);
	return MuzzleOrigin + ClampToGimbalCone(MuzzleToConv) * ConvDist;
}

float ASpaceArenaPawn::GetEffectiveLaserSpeedCm() const
{
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const float FwdSpeed = LocalVelocityCm.ContainsNaN()
		? 0.0f
		: FMath::Max(0.0f, FVector::DotProduct(LocalVelocityCm, ShipFwd));
	return LaserBaseSpeedCm + FwdSpeed;
}

void ASpaceArenaPawn::EnsureCombatMaterials()
{
	if (!PlayerBoltMat)
	{
		PlayerBoltMat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(
			this, FLinearColor(0.20f, 0.96f, 0.78f), 3.2f
		);
	}
	if (!OverdriveBoltMat)
	{
		OverdriveBoltMat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(
			this, FLinearColor(1.0f, 0.88f, 0.25f), 3.6f
		);
	}
	if (!EnemyBoltMat)
	{
		EnemyBoltMat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(
			this, FLinearColor(1.0f, 0.22f, 0.36f), 3.4f
		);
	}
	if (!MissileBodyMat)
	{
		MissileBodyMat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(
			this, FLinearColor(1.0f, 0.62f, 0.16f), 3.4f
		);
	}
	if (!ShieldSparkMat)
	{
		ShieldSparkMat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
			this, FLinearColor(0.22f, 0.82f, 1.0f), 2.8f
		);
	}
	if (!HullSparkMat)
	{
		HullSparkMat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
			this, FLinearColor(1.0f, 0.56f, 0.16f), 2.8f
		);
	}
}

void ASpaceArenaPawn::FirePlayerLaserVolley()
{
	const float Interval = (OverdriveTimer > 0.0f) ? (LaserFireIntervalSec * 0.55f) : LaserFireIntervalSec;
	LaserFireCooldown = Interval;
	WeaponFlashAlpha = 1.0f;

	const FQuat BankQuat = FRotator(0.0f, 0.0f, bCockpitView ? 0.0f : (PlayerVisualRollDeg + VisualBankDeg)).Quaternion();
	const FQuat HullQuat = (ShipQuat * BankQuat).GetNormalized();
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector GimbalDir = GetGimbalAimDirWorld();
	const FVector MuzzleRight = SafeUnitDir(HullQuat.GetRightVector(), FVector::RightVector);
	const FVector PawnPos = GetActorLocation();
	if (PawnPos.ContainsNaN())
	{
		return;
	}

	const float EffectiveBoltSpeedCm = GetEffectiveLaserSpeedCm();
	const float ShotDamage = (OverdriveTimer > 0.0f) ? OverdriveLaserDmg : PlayerLaserDmg;
	const FVector ConvergencePoint = GetAimConvergenceWorld(nullptr, nullptr);

	if (const UWorld* World = GetWorld())
	{
		LastPlayerLaserFireWorldTimeSec = World->GetTimeSeconds();
	}

	const FLinearColor BoltColor = (OverdriveTimer > 0.0f)
		? FLinearColor(1.0f, 0.88f, 0.25f)
		: FLinearColor(0.20f, 0.96f, 0.78f);

	const float WingOffsetCm = 105.0f;
	const float Sides[2] = { -WingOffsetCm, WingOffsetCm };
	for (const float Side : Sides)
	{
		const FVector MuzzlePos = PawnPos + ShipFwd * 110.0f + MuzzleRight * Side;
		const FVector BarrelAimDir = SafeUnitDir(ConvergencePoint - MuzzlePos, GimbalDir);
		SpawnLaserBolt(MuzzlePos, BarrelAimDir * EffectiveBoltSpeedCm, LocalEntityId, BoltColor, true, ShotDamage);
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
	bool bFromPlayer,
	float Damage
)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->CylinderMesh)
	{
		return;
	}
	if (OriginCm.ContainsNaN() || VelocityCm.ContainsNaN() || VelocityCm.SizeSquared() <= 1.0f)
	{
		return;
	}

	EnsureCombatMaterials();

	// Cap active bolts by evicting oldest cleanly
	while (ActiveBolts.Num() >= MaxActiveBolts)
	{
		if (ActiveBolts[0].Actor.IsValid())
		{
			ActiveBolts[0].Actor->Destroy();
		}
		ActiveBolts.RemoveAt(0);
	}

	const FVector Dir = SafeUnitDir(VelocityCm);
	const FQuat DirQuat = FRotationMatrix::MakeFromX(Dir).ToQuat();
	const FQuat MeshQuat = (DirQuat * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
	if (MeshQuat.ContainsNaN())
	{
		return;
	}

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
	const float RadiusScale = bFromPlayer ? 0.16f : 0.22f;
	Comp->SetRelativeScale3D(FVector(RadiusScale, RadiusScale, 3.60f));

	UMaterialInstanceDynamic* SharedMat = bFromPlayer
		? ((OverdriveTimer > 0.0f) ? OverdriveBoltMat.Get() : PlayerBoltMat.Get())
		: EnemyBoltMat.Get();
	if (SharedMat)
	{
		Comp->SetMaterial(0, SharedMat);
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
	Bolt.Damage = Damage;
	Bolt.bFromPlayer = bFromPlayer;
	const float BoltSpeedCm = FMath::Max(VelocityCm.Size(), 1.0f);
	Bolt.RemainingTime = IsCarriersAssault()
		? FMath::Min(LaserLifetimeSec, CarriersLaserRangeCm / BoltSpeedCm)
		: LaserLifetimeSec;
	ActiveBolts.Add(Bolt);
}

void ASpaceArenaPawn::UpdateLaserBolts(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	const bool bCarriers = IsCarriersAssault();
	const FVector LocalPos = GetActorLocation();

	for (int32 Index = ActiveBolts.Num() - 1; Index >= 0; --Index)
	{
		FLaserBoltState& Bolt = ActiveBolts[Index];
		Bolt.RemainingTime -= DeltaSeconds;
		const FVector PrevPos = Bolt.PositionCm;
		FVector NextPos = PrevPos + Bolt.VelocityCm * DeltaSeconds;

		if (NextPos.ContainsNaN())
		{
			if (Bolt.Actor.IsValid())
			{
				Bolt.Actor->Destroy();
			}
			ActiveBolts.RemoveAtSwap(Index);
			continue;
		}

		bool bHit = false;
		FVector ObstacleHit = FVector::ZeroVector;
		if (bCarriers && Bolt.bFromPlayer)
		{
			UpdateCarrierLaserHits(Bolt, PrevPos, NextPos, bHit);
		}
		else if (GameMode && GameMode->RaycastObstacle(PrevPos, NextPos, ObstacleHit) && !ObstacleHit.ContainsNaN())
		{
			NextPos = ObstacleHit;
			bHit = true;
			SpawnHitSparks(ObstacleHit, Bolt.Color, 4);
		}

		if (!bHit && !bCarriers)
		{
			if (Bolt.bFromPlayer)
			{
				// Only player-fired bolts may damage alive remote ships
				for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
				{
					FRemoteShipState& Target = Entry.Value;
					if (Entry.Key == Bolt.OwnerEntityId || !Target.bClientAlive || !Target.Actor.IsValid())
					{
						continue;
					}
					if (Target.bIsFriendly)
					{
						continue;
					}
					const FVector TargetPos = Target.Actor->GetActorLocation();
					if (TargetPos.ContainsNaN())
					{
						continue;
					}
					FVector Closest = FVector::ZeroVector;
					if (PointToSegmentDistanceCm(TargetPos, PrevPos, NextPos, Closest) <= LaserHitRadiusCm)
					{
						bHit = true;
						NextPos = Closest;
						DamageRemoteShip(Entry.Key, Target, Bolt.Damage, Closest, true);
						break;
					}
				}
			}
			else if (!bLocalDead && !bMenuVisible && bHasLocalPosition
				&& Bolt.OwnerEntityId != LocalEntityId && !LocalPos.ContainsNaN())
			{
				// Enemy bot bolts only test against the local player ship
				FVector Closest = FVector::ZeroVector;
				if (PointToSegmentDistanceCm(LocalPos, PrevPos, NextPos, Closest) <= PlayerHitRadiusCm)
				{
					bHit = true;
					NextPos = Closest;
					LastDamageSourceEntityId = Bolt.OwnerEntityId;
					LastDamageSourcePosCm = PrevPos;
					DamageIndicatorAlpha = 1.0f;
					DamageLocalPlayer(Bolt.Damage, Closest);
				}
			}
		}

		Bolt.PositionCm = NextPos;
		if (Bolt.Actor.IsValid() && !NextPos.ContainsNaN())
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

void ASpaceArenaPawn::DamageRemoteShip(
	int64 EntityId,
	FRemoteShipState& State,
	float Damage,
	const FVector& HitPosCm,
	bool bByPlayer,
	bool bIsServerReconcile
)
{
	if (!State.bClientAlive)
	{
		return;
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const FVector SafeHitPos = HitPosCm.ContainsNaN()
		? (State.Actor.IsValid() ? State.Actor->GetActorLocation() : FVector::ZeroVector)
		: HitPosCm;

	if (bByPlayer)
	{
		HitmarkerAlpha = 1.0f;
		State.bHitByPlayer = true;
	}

	if (State.bIsFriendly)
	{
		return;
	}

	// Client-reconciled damage for all hostile remote ships: strip shield first, overflow into hull
	float RemainingDmg = FMath::Max(0.0f, Damage);
	bool bHitShield = false;
	bool bHitHull = false;

	if (State.ClientShield > 0.0f && RemainingDmg > 0.0f)
	{
		const float Absorbed = FMath::Min(State.ClientShield, RemainingDmg);
		State.ClientShield -= Absorbed;
		RemainingDmg -= Absorbed;
		bHitShield = true;
	}
	if (RemainingDmg > 0.0f)
	{
		State.ClientHp -= RemainingDmg;
		bHitHull = true;
	}

	State.ShieldRegenTimer = ShieldRegenDelaySec;
	if (!bIsServerReconcile)
	{
		State.PendingClientDmg += Damage;
	}

	if (bHitShield)
	{
		SpawnHitSparks(SafeHitPos, FLinearColor(0.22f, 0.82f, 1.0f), 5);
	}
	if (bHitHull)
	{
		SpawnHitSparks(SafeHitPos, FLinearColor(1.0f, 0.56f, 0.16f), 6);
	}
	if (bByPlayer && Audio && !bIsServerReconcile && (bHitShield || bHitHull))
	{
		if (SpaceArenaAssault::IsSubsystem(State.EntityKind))
		{
			Audio->PlayCapitalShipHit(World, true, false);
		}
		else
		{
			Audio->PlayEnemyShipHit(World, bHitShield && !bHitHull, State.EntityKind == SpaceArenaAssault::Bomber);
		}
	}

	if (State.ClientHp <= 0.0f)
	{
		State.ClientHp = 0.0f;
		State.ClientShield = 0.0f;
		State.bClientAlive = false;
		State.DeadTimer = 3.5f;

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
		if (LockedTargetId == EntityId)
		{
			ResetMissileLock(-1);
		}

		SpawnExplosionVfx(
			SafeHitPos,
			State.bIsFriendly ? FLinearColor(0.20f, 1.0f, 0.65f) : FLinearColor(1.0f, 0.45f, 0.14f)
		);
		if (Audio)
		{
			Audio->PlayExplosion3D(World, SafeHitPos, false);
		}
		CameraShake = FMath::Min(0.65f, CameraShake + 0.25f);
	}
}

void ASpaceArenaPawn::DamageLocalPlayer(float Damage, const FVector& HitPosCm, bool bIsServerReconcile, bool bFlak)
{
	if (bLocalDead || (!bIsServerReconcile && bMenuVisible))
	{
		return;
	}
	if (!bIsServerReconcile && (PlayerSpawnInvulnTimer > 0.0f || PlayerHitIframeTimer > 0.0f))
	{
		return;
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const FVector SafeHitPos = HitPosCm.ContainsNaN() ? GetActorLocation() : HitPosCm;

	PlayerShieldRegenTimer = 2.0f;
	if (!bIsServerReconcile)
	{
		PlayerHitIframeTimer = 0.25f;
		PendingLocalDamage += Damage;
	}

	float RemainingDmg = FMath::Max(0.0f, Damage);
	bool bShieldHit = false;
	bool bHullHit = false;

	if (ClientPlayerShield > 0.0f && RemainingDmg > 0.0f)
	{
		const float Absorbed = FMath::Min(ClientPlayerShield, RemainingDmg);
		ClientPlayerShield -= Absorbed;
		RemainingDmg -= Absorbed;
		bShieldHit = true;
	}
	if (RemainingDmg > 0.0f)
	{
		ClientPlayerHp -= RemainingDmg;
		bHullHit = true;
	}

	// Keep local survival server-authoritative: only !Entity.bAlive triggers TriggerLocalDeath
	ClientPlayerHp = FMath::Max(1.0f, ClientPlayerHp);

	if (bHullHit)
	{
		DamageFlashAlpha = 1.0f;
		CameraShake = FMath::Max(CameraShake, bFlak ? 0.65f : 0.55f);
		SpawnHitSparks(SafeHitPos, FLinearColor(1.0f, 0.56f, 0.16f), 5);
		if (Audio)
		{
			Audio->PlayPlayerHit(World, false, bFlak);
		}
	}
	else if (bShieldHit)
	{
		ShieldFlashAlpha = 1.0f;
		if (bFlak)
		{
			CameraShake = FMath::Max(CameraShake, 0.35f);
		}
		SpawnHitSparks(SafeHitPos, FLinearColor(0.22f, 0.82f, 1.0f), 5);
		if (Audio)
		{
			Audio->PlayPlayerHit(World, true, bFlak);
		}
	}
}

void ASpaceArenaPawn::TriggerLocalDeath(const FVector& ExplosionPosCm)
{
	if (bLocalDead)
	{
		return;
	}

	bLocalDead = true;
	ClientPlayerHp = 0.0f;
	ClientPlayerShield = 0.0f;
	RespawnTimer = LocalRespawnDelaySec;
	++Deaths;
	DamageFlashAlpha = 1.0f;
	CameraShake = 1.0f;
	PlayerVisualRollDeg = 0.0f;
	SmoothedRollRateDeg = 0.0f;
	ResetSteeringAndCameraState(false);
	bMatchTargetSpeed = false;
	ResetMissileLock(-1);

	if (HullRoot)
	{
		HullRoot->SetVisibility(false, true);
	}
	if (PopgunClient)
	{
		PopgunClient->ClearMoveInput();
		PopgunClient->SetFireInput(false);
		PopgunClient->SetMissileInput(false);
		PopgunClient->SetBoostInput(false);
	}

	const FVector SafePos = ExplosionPosCm.ContainsNaN() ? FVector::ZeroVector : ExplosionPosCm;
	SpawnExplosionVfx(SafePos, FLinearColor(0.20f, 0.88f, 1.0f));

	if (UWorld* World = GetWorld())
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(World))
		{
			Audio->PlayExplosion3D(World, SafePos, true);
		}
	}
}

void ASpaceArenaPawn::StepBotVisualFire(float DeltaSeconds)
{
	if (!bHasLocalPosition || bLocalDead || bMenuVisible)
	{
		return;
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const FVector LocalPos = GetActorLocation();
	if (LocalPos.ContainsNaN())
	{
		return;
	}

	// Difficulty-scaled enemy bot combat parameters
	float FireRangeCm = 20000.0f;
	float IntervalMin = 0.38f;
	float IntervalMax = 0.60f;
	float SpreadDeg = 2.6f;
	float BotBoltDmg = 11.0f;

	if (BotDifficultyCached <= 0)
	{
		FireRangeCm = 15000.0f;
		IntervalMin = 0.55f;
		IntervalMax = 0.85f;
		SpreadDeg = 4.5f;
		BotBoltDmg = 7.0f;
	}
	else if (BotDifficultyCached >= 2)
	{
		FireRangeCm = 25000.0f;
		IntervalMin = 0.26f;
		IntervalMax = 0.44f;
		SpreadDeg = 1.3f;
		BotBoltDmg = 15.0f;
	}

	const float SpreadRad = FMath::DegreesToRadians(SpreadDeg);
	const float BotBoltSpeedCm = LaserBaseSpeedCm * 0.80f;

	for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		FRemoteShipState& Bot = Entry.Value;
		if (!Bot.bIsBot || Bot.bIsFriendly || !Bot.bClientAlive || !Bot.Actor.IsValid()
			|| Bot.EntityKind > SpaceArenaAssault::Bomber)
		{
			continue;
		}

		Bot.NextBotFireTime -= DeltaSeconds;
		if (Bot.NextBotFireTime > 0.0f)
		{
			continue;
		}

		const FVector BotPos = Bot.Actor->GetActorLocation();
		if (BotPos.ContainsNaN())
		{
			continue;
		}
		const FVector BotFwd = SafeUnitDir(Bot.SmoothedQuat.GetForwardVector());

		FVector TargetPos = FVector::ZeroVector;
		bool bFoundTarget = false;

		if (!Bot.bIsFriendly)
		{
			const FVector ToLocal = LocalPos - BotPos;
			const float Dist = ToLocal.Size();
			if (Dist > 800.0f && Dist <= FireRangeCm)
			{
				if (FVector::DotProduct(BotFwd, ToLocal / Dist) >= BotFireConeCos)
				{
					TargetPos = LocalPos + LocalVelocityCm * (Dist / BotBoltSpeedCm);
					bFoundTarget = true;
				}
			}
		}

		if (!bFoundTarget)
		{
			for (const TPair<int64, FRemoteShipState>& Other : RemoteShips)
			{
				if (Other.Key == Entry.Key || !Other.Value.bClientAlive || !Other.Value.Actor.IsValid())
				{
					continue;
				}
				if (Other.Value.bIsFriendly == Bot.bIsFriendly)
				{
					continue;
				}
				const FVector OtherPos = Other.Value.Actor->GetActorLocation();
				if (OtherPos.ContainsNaN())
				{
					continue;
				}
				const FVector ToOther = OtherPos - BotPos;
				const float Dist = ToOther.Size();
				if (Dist > 800.0f && Dist <= FireRangeCm && FVector::DotProduct(BotFwd, ToOther / Dist) >= BotFireConeCos)
				{
					TargetPos = OtherPos + Other.Value.SnapVelocityCm * (Dist / BotBoltSpeedCm);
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

		Bot.NextBotFireTime = FMath::FRandRange(IntervalMin, IntervalMax);

		const FVector BaseDir = SafeUnitDir(TargetPos - BotPos, BotFwd);
		const FVector AimDir = FMath::VRandCone(BaseDir, SpreadRad);
		const FVector SafeAimDir = SafeUnitDir(AimDir, BaseDir);

		const FVector BotRight = SafeUnitDir(Bot.SmoothedQuat.GetRightVector(), FVector::RightVector);
		const FLinearColor BoltColor = Bot.bIsFriendly
			? FLinearColor(0.20f, 1.0f, 0.55f)
			: FLinearColor(1.0f, 0.22f, 0.36f);

		const float Sides[2] = { -110.0f, 110.0f };
		for (const float Side : Sides)
		{
			SpawnLaserBolt(
				BotPos + SafeAimDir * 160.0f + BotRight * Side,
				SafeAimDir * BotBoltSpeedCm,
				Entry.Key,
				BoltColor,
				false,
				BotBoltDmg
			);
		}

		if (Audio)
		{
			Audio->PlayRemoteLaser3D(World, BotPos);
		}
	}
}

void ASpaceArenaPawn::ClearMissileLockProgress()
{
	MissileLockProgress = 0.0f;
	MissileLockRemainingSec = 0.0f;
	LockBeepTimer = 0.0f;
}

void ASpaceArenaPawn::ResetMissileLock(int64 NewTargetId)
{
	LockedTargetId = NewTargetId;
	if (NewTargetId < 0)
	{
		bMatchTargetSpeed = false;
		bManualTargetPinned = false;
	}
	ClearMissileLockProgress();
}

bool ASpaceArenaPawn::IsMissileGameplayActive() const
{
	if (bMenuVisible || bLocalDead || !bHasLocalPosition)
	{
		return false;
	}
	if (PopgunClient && !PopgunClient->IsConnected())
	{
		return false;
	}
	if (const UWorld* World = GetWorld())
	{
		if (World->IsPaused())
		{
			return false;
		}
	}
	return true;
}

bool ASpaceArenaPawn::HasContinuousMissileLockTick() const
{
	if (LastMissileLockUpdateFrame == MAX_uint64)
	{
		return false;
	}
	return GFrameCounter == LastMissileLockUpdateFrame || GFrameCounter == LastMissileLockUpdateFrame + 1;
}

bool ASpaceArenaPawn::IsTargetInCameraViewport(const FVector& TargetPosCm) const
{
	if (!IsFiniteVector(TargetPosCm))
	{
		return false;
	}

	if (const APlayerController* PC = Cast<APlayerController>(GetController()))
	{
		int32 ViewW = 0;
		int32 ViewH = 0;
		PC->GetViewportSize(ViewW, ViewH);
		if (PC->GetLocalPlayer() != nullptr && ViewW > 0 && ViewH > 0)
		{
			FVector2D ScreenPos = FVector2D::ZeroVector;
			if (!PC->ProjectWorldLocationToScreen(TargetPosCm, ScreenPos, true))
			{
				return false;
			}
			return FMath::IsFinite(ScreenPos.X) && FMath::IsFinite(ScreenPos.Y)
				&& ScreenPos.X >= 0.0 && ScreenPos.X <= static_cast<double>(ViewW)
				&& ScreenPos.Y >= 0.0 && ScreenPos.Y <= static_cast<double>(ViewH);
		}
	}

	if (Camera != nullptr)
	{
		const float Aspect = (Camera->AspectRatio > KINDA_SMALL_NUMBER) ? Camera->AspectRatio : (16.0f / 9.0f);
		return IsPointInCameraFrustum(
			Camera->GetComponentLocation(),
			Camera->GetComponentRotation(),
			Camera->FieldOfView,
			Aspect,
			TargetPosCm
		);
	}

	return false;
}

bool ASpaceArenaPawn::IsSelectedTargetMissileLockEligible() const
{
	if (!IsMissileGameplayActive() || LockedTargetId < 0 || ShipQuat.ContainsNaN())
	{
		return false;
	}

	const FRemoteShipState* TargetState = RemoteShips.Find(LockedTargetId);
	if (!TargetState || !TargetState->bClientAlive || TargetState->bIsFriendly || !TargetState->Actor.IsValid()
		|| TargetState->EntityKind == SpaceArenaAssault::HullSurface)
	{
		return false;
	}

	const FVector LocalPos = GetActorLocation();
	const FVector TargetPos = TargetState->Actor->GetActorLocation();
	const bool bCarriers = IsCarriersAssault();
	const bool bSubsystem = SpaceArenaAssault::IsSubsystem(TargetState->EntityKind);
	if (bSubsystem && !bCarriers)
	{
		return false;
	}

	const bool bGeometryOk = bSubsystem
		? EvaluateMissileLockGeometry(
			LocalPos,
			SafeUnitDir(GetGimbalAimDirWorld(), ShipQuat.GetForwardVector()),
			TargetPos,
			SpaceArenaAssault::TorpedoLockRangeCm,
			SpaceArenaAssault::TorpedoLockCos)
		: EvaluateMissileLockGeometry(
			LocalPos,
			ShipQuat.GetForwardVector(),
			TargetPos,
			bCarriers ? SpaceArenaAssault::CarriersMissileLockRangeCm : MissileLockMaxRangeCm,
			MissileLockCos);
	if (!bGeometryOk)
	{
		return false;
	}

	if (!IsTargetInCameraViewport(TargetPos))
	{
		return false;
	}

	// Match server pick_torpedo_target: aim subsystem LOS at Pos + Up * Radius * 0.6 so shallow deck approaches succeed.
	const FVector LosEnd = (bCarriers && bSubsystem)
		? TargetPos + FVector::UpVector * (SpaceArenaAssault::HitRadiusCm(TargetState->EntityKind) * 0.6f)
		: TargetPos;

	if (const UWorld* World = GetWorld())
	{
		if (const ASpaceArenaGameMode* GameMode = Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()))
		{
			FVector DummyHit = FVector::ZeroVector;
			if (GameMode->RaycastObstacle(LocalPos, LosEnd, DummyHit))
			{
				return false;
			}
		}
	}

	return true;
}

void ASpaceArenaPawn::UpdateMissileLockAndRack(float DeltaSeconds)
{
	if (!IsMissileGameplayActive())
	{
		LastMissileLockUpdateFrame = MAX_uint64;
		LastMissileLockWorldTimeSec = -1.0;
		if (bLocalDead)
		{
			ResetMissileLock(-1);
		}
		else
		{
			ClearMissileLockProgress();
		}
		return;
	}

	const bool bContinuous = HasContinuousMissileLockTick();
	if (!bContinuous)
	{
		ClearMissileLockProgress();
	}

	UWorld* World = GetWorld();
	const float SafeDt = (FMath::IsFinite(DeltaSeconds) && DeltaSeconds > 0.0f) ? DeltaSeconds : 0.0f;
	const float RawWorldDt = (World && FMath::IsFinite(World->GetDeltaSeconds()) && World->GetDeltaSeconds() > 0.0f)
		? World->GetDeltaSeconds()
		: 0.0f;
	double WorldTimeDelta = 0.0;
	if (World && bContinuous && LastMissileLockWorldTimeSec >= 0.0)
	{
		const double NowSec = World->GetTimeSeconds();
		if (FMath::IsFinite(NowSec) && NowSec > LastMissileLockWorldTimeSec)
		{
			WorldTimeDelta = NowSec - LastMissileLockWorldTimeSec;
		}
	}
	const float WindowDt = FMath::Max3(SafeDt, RawWorldDt, static_cast<float>(WorldTimeDelta));

	LastMissileLockUpdateFrame = GFrameCounter;
	LastMissileLockWorldTimeSec = (World && FMath::IsFinite(World->GetTimeSeconds())) ? World->GetTimeSeconds() : -1.0;

	// Regenerate regular homing missile rack on all maps; carrier torpedoes resupply separately in UpdateAssaultState
	if (MissileAmmo < MaxMissiles)
	{
		MissileRegenTimer += SafeDt;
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

	// Validate existing target; clear ONLY if player died, target died/friendly/gone, or beyond full-arena sensor range
	const FVector LocalPos = GetActorLocation();
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector GimbalDir = GetGimbalAimDirWorld();
	const FRemoteShipState* TargetState = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
	if (LockedTargetId >= 0)
	{
		bool bShouldClear = bLocalDead
			|| !TargetState
			|| !TargetState->bClientAlive
			|| TargetState->bIsFriendly
			|| !TargetState->Actor.IsValid();
		if (!bShouldClear && bHasLocalPosition && IsFiniteVector(LocalPos))
		{
			const FVector TargetPos = TargetState->Actor->GetActorLocation();
			if (IsFiniteVector(TargetPos) && FVector::Dist(LocalPos, TargetPos) > TargetSensorRangeCm)
			{
				bShouldClear = true;
			}
		}
		if (bShouldClear)
		{
			ResetMissileLock(-1);
			TargetState = nullptr;
		}
	}

	// Auto-select initial target ONLY when no target is currently selected
	if (LockedTargetId < 0 && !bLocalDead && bHasLocalPosition && IsFiniteVector(LocalPos))
	{
		int64 BestFrontId = -1;
		float BestFrontScore = -FLT_MAX;
		int64 BestFallbackId = -1;
		float BestFallbackDist = FLT_MAX;
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (!IsHostileTargetSelectable(Entry.Value))
			{
				continue;
			}
			const FVector EnemyPos = Entry.Value.Actor->GetActorLocation();
			if (!IsFiniteVector(EnemyPos))
			{
				continue;
			}
			const FVector ToEnemy = EnemyPos - LocalPos;
			const float Dist = ToEnemy.Size();
			if (Dist < 10.0f || Dist > TargetSensorRangeCm)
			{
				continue;
			}
			const FVector DirToEnemy = ToEnemy / Dist;
			const float Dot = FMath::Max(FVector::DotProduct(ShipFwd, DirToEnemy), FVector::DotProduct(GimbalDir, DirToEnemy));
			if (Dot > -0.35f)
			{
				const float Score = Dot - (Dist / 120000.0f) * 0.45f;
				if (Score > BestFrontScore)
				{
					BestFrontScore = Score;
					BestFrontId = Entry.Key;
				}
			}
			if (Dist < BestFallbackDist)
			{
				BestFallbackDist = Dist;
				BestFallbackId = Entry.Key;
			}
		}
		const int64 BestId = (BestFrontId >= 0) ? BestFrontId : BestFallbackId;
		if (BestId >= 0)
		{
			ResetMissileLock(BestId);
			TargetState = RemoteShips.Find(BestId);
		}
	}

	// If current target is not lock-eligible (and not manually pinned via R/T/H), auto-switch to any hostile under the reticle
	bool bEligible = IsSelectedTargetMissileLockEligible();
	if (!bEligible && !bManualTargetPinned && !bLocalDead && bHasLocalPosition && IsFiniteVector(LocalPos))
	{
		const bool bCarriers = IsCarriersAssault();
		int64 BestReticleId = -1;
		float BestReticleDot = 0.975f; // ~12.8 deg cone around reticle
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (Entry.Key == LockedTargetId || !IsHostileTargetSelectable(Entry.Value))
			{
				continue;
			}
			const FVector EnemyPos = Entry.Value.Actor->GetActorLocation();
			if (!IsFiniteVector(EnemyPos))
			{
				continue;
			}
			const FVector ToEnemy = EnemyPos - LocalPos;
			const float Dist = ToEnemy.Size();
			const bool bSub = SpaceArenaAssault::IsSubsystem(Entry.Value.EntityKind);
			const float MaxRange = bSub
				? SpaceArenaAssault::TorpedoLockRangeCm
				: (bCarriers ? SpaceArenaAssault::CarriersMissileLockRangeCm : MissileLockMaxRangeCm);
			if (Dist < 10.0f || Dist > MaxRange)
			{
				continue;
			}
			const FVector DirToEnemy = ToEnemy / Dist;
			const float Dot = FMath::Max(FVector::DotProduct(GimbalDir, DirToEnemy), FVector::DotProduct(ShipFwd, DirToEnemy));
			if (Dot > BestReticleDot)
			{
				BestReticleDot = Dot;
				BestReticleId = Entry.Key;
			}
		}
		if (BestReticleId >= 0)
		{
			ResetMissileLock(BestReticleId);
			TargetState = RemoteShips.Find(BestReticleId);
			bEligible = IsSelectedTargetMissileLockEligible();
		}
	}

	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	FMissileLockState LockState;
	LockState.Progress = MissileLockProgress;
	LockState.RemainingSec = MissileLockRemainingSec;
	LockState.bLockAcquired = (MissileLockProgress >= 1.0f && MissileLockRemainingSec > 0.0f);

	const bool bSubsystemTarget = IsCarriersAssault() && TargetState && SpaceArenaAssault::IsSubsystem(TargetState->EntityKind);
	const float LockTimeSec = bSubsystemTarget ? 1.10f : MissileLockTimeSec;
	const EMissileLockStepResult StepResult = StepMissileLockState(LockState, bEligible, SafeDt, WindowDt, LockTimeSec);
	MissileLockProgress = LockState.Progress;
	MissileLockRemainingSec = LockState.RemainingSec;

	switch (StepResult)
	{
	case EMissileLockStepResult::JustLocked:
		LockBeepTimer = 0.0f;
		if (Audio)
		{
			Audio->PlayLockAcquired(World);
		}
		break;
	case EMissileLockStepResult::Locked:
		LockBeepTimer = 0.0f;
		break;
	case EMissileLockStepResult::Acquiring:
		LockBeepTimer -= SafeDt;
		if (LockBeepTimer <= 0.0f)
		{
			LockBeepTimer = 0.28f;
			if (Audio)
			{
				Audio->PlayLockBeep(World, MissileLockProgress);
			}
		}
		break;
	case EMissileLockStepResult::Cleared:
	case EMissileLockStepResult::Expired:
		LockBeepTimer = 0.0f;
		break;
	}
}

void ASpaceArenaPawn::TryFireHomingMissile()
{
	if (!IsMissileGameplayActive())
	{
		ClearMissileLockProgress();
		LastMissileLockUpdateFrame = MAX_uint64;
		LastMissileLockWorldTimeSec = -1.0;
		return;
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	// Re-check continuity, live eligibility, and unclamped window expiry because Tick invokes TryFireHomingMissile before UpdateMissileLockAndRack
	const bool bContinuous = HasContinuousMissileLockTick();
	const bool bEligible = bContinuous && IsSelectedTargetMissileLockEligible();
	float PendingDt = 0.0f;
	if (World && bContinuous && LastMissileLockUpdateFrame != GFrameCounter)
	{
		const float RawWorldDt = (FMath::IsFinite(World->GetDeltaSeconds()) && World->GetDeltaSeconds() > 0.0f)
			? World->GetDeltaSeconds()
			: 0.0f;
		double WorldTimeDelta = 0.0;
		if (LastMissileLockWorldTimeSec >= 0.0)
		{
			const double NowSec = World->GetTimeSeconds();
			if (FMath::IsFinite(NowSec) && NowSec > LastMissileLockWorldTimeSec)
			{
				WorldTimeDelta = NowSec - LastMissileLockWorldTimeSec;
			}
		}
		PendingDt = FMath::Max(RawWorldDt, static_cast<float>(WorldTimeDelta));
	}
	const float EffectiveRemainingSec = MissileLockRemainingSec - PendingDt;
	const bool bHasValidLock = bEligible && (MissileLockProgress >= 1.0f) && (EffectiveRemainingSec > 0.0f);
	if (!bEligible || (MissileLockProgress >= 1.0f && EffectiveRemainingSec <= 0.0f))
	{
		ClearMissileLockProgress();
		if (!bContinuous)
		{
			LastMissileLockUpdateFrame = MAX_uint64;
			LastMissileLockWorldTimeSec = -1.0;
		}
	}

	const bool bCarriers = IsCarriersAssault();
	if (bCarriers)
	{
		const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
		const FVector LocalPos = GetActorLocation();
		const FVector GimbalDir = SafeUnitDir(GetGimbalAimDirWorld(), ShipQuat.GetForwardVector());

		auto CheckSubsystemCandidate = [&](const FRemoteShipState& State, FVector& OutAimPoint, float& OutCos) -> bool
		{
			if (!State.bClientAlive || State.bIsFriendly || !State.Actor.IsValid()
				|| !SpaceArenaAssault::IsSubsystem(State.EntityKind))
			{
				return false;
			}
			const FVector Pos = State.Actor->GetActorLocation();
			if (!IsFiniteVector(Pos))
			{
				return false;
			}
			const FVector ToTarget = Pos - LocalPos;
			const float DistCm = ToTarget.Size();
			if (DistCm <= MissileLockMinRangeCm || DistCm > SpaceArenaAssault::TorpedoLockRangeCm)
			{
				return false;
			}
			OutCos = FVector::DotProduct(GimbalDir, ToTarget / DistCm);
			if (OutCos < SpaceArenaAssault::TorpedoLockCos)
			{
				return false;
			}
			OutAimPoint = Pos + FVector::UpVector * (SpaceArenaAssault::HitRadiusCm(State.EntityKind) * 0.6f);
			if (GameMode)
			{
				FVector DummyHit = FVector::ZeroVector;
				if (GameMode->RaycastObstacle(LocalPos, OutAimPoint, DummyHit))
				{
					return false;
				}
			}
			return true;
		};

		auto CheckFighterCandidate = [&](const FRemoteShipState& State, FVector& OutAimPoint, float& OutCos) -> bool
		{
			if (!State.bClientAlive || State.bIsFriendly || !State.Actor.IsValid()
				|| SpaceArenaAssault::IsSubsystem(State.EntityKind)
				|| State.EntityKind == SpaceArenaAssault::HullSurface)
			{
				return false;
			}
			const FVector Pos = State.Actor->GetActorLocation();
			if (!IsFiniteVector(Pos))
			{
				return false;
			}
			const FVector ToTarget = Pos - LocalPos;
			const float DistCm = ToTarget.Size();
			if (DistCm <= MissileLockMinRangeCm || DistCm > SpaceArenaAssault::CarriersMissileLockRangeCm)
			{
				return false;
			}
			OutCos = FVector::DotProduct(GimbalDir, ToTarget / DistCm);
			if (OutCos < 0.85f)
			{
				return false;
			}
			OutAimPoint = Pos;
			if (GameMode)
			{
				FVector DummyHit = FVector::ZeroVector;
				if (GameMode->RaycastObstacle(LocalPos, OutAimPoint, DummyHit))
				{
					return false;
				}
			}
			return true;
		};

		int64 ChosenTargetId = -1;
		bool bChosenSubsystem = false;
		FVector ChosenAimPoint = FVector::ZeroVector;

		if (const FRemoteShipState* Locked = RemoteShips.Find(LockedTargetId))
		{
			float DummyCos = -1.0f;
			if (CheckSubsystemCandidate(*Locked, ChosenAimPoint, DummyCos))
			{
				ChosenTargetId = LockedTargetId;
				bChosenSubsystem = true;
			}
			else if (bHasValidLock && !SpaceArenaAssault::IsSubsystem(Locked->EntityKind) && Locked->Actor.IsValid())
			{
				ChosenTargetId = LockedTargetId;
				bChosenSubsystem = false;
				ChosenAimPoint = Locked->Actor->GetActorLocation();
			}
			else if (CheckFighterCandidate(*Locked, ChosenAimPoint, DummyCos))
			{
				ChosenTargetId = LockedTargetId;
				bChosenSubsystem = false;
			}
		}

		if (ChosenTargetId < 0)
		{
			int64 BestSubId = -1;
			float BestSubCos = -1.0f;
			FVector BestSubAim = FVector::ZeroVector;
			int64 BestFighterId = -1;
			float BestFighterCos = -1.0f;
			FVector BestFighterAim = FVector::ZeroVector;

			for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
			{
				FVector CandidateAim = FVector::ZeroVector;
				float CandidateCos = -1.0f;
				if (CheckSubsystemCandidate(Entry.Value, CandidateAim, CandidateCos))
				{
					if (CandidateCos > BestSubCos)
					{
						BestSubCos = CandidateCos;
						BestSubId = Entry.Key;
						BestSubAim = CandidateAim;
					}
				}
				else if (CheckFighterCandidate(Entry.Value, CandidateAim, CandidateCos))
				{
					if (CandidateCos > BestFighterCos)
					{
						BestFighterCos = CandidateCos;
						BestFighterId = Entry.Key;
						BestFighterAim = CandidateAim;
					}
				}
			}

			if (BestSubId >= 0)
			{
				ChosenTargetId = BestSubId;
				bChosenSubsystem = true;
				ChosenAimPoint = BestSubAim;
			}
			else if (BestFighterId >= 0)
			{
				ChosenTargetId = BestFighterId;
				bChosenSubsystem = false;
				ChosenAimPoint = BestFighterAim;
			}
		}

		if (bChosenSubsystem)
		{
			if (TorpedoCooldown > 0.0f)
			{
				ShowMissileDenied(TEXT("TORPEDO RELOADING"));
				return;
			}
			if (TorpedoAmmo <= 0)
			{
				ShowMissileDenied(TEXT("NO TORPEDOES - RESUPPLY AT CARRIER"));
				return;
			}

			// Fire Torpedo immediately without warmup lock delay; server replicates the real 85 m/s torpedo (no local phantom actor).
			TorpedoAmmo = FMath::Max(0, TorpedoAmmo - 1);
			TorpedoCooldown = SpaceArenaAssault::TorpedoCooldownSec;
			LatchedTorpedoAimWorld = ChosenAimPoint;
			LatchedTorpedoAimTimerSec = SpaceArenaAssault::TorpedoAimLatchSec;
			LastPlayerOrdnanceTargetId = ChosenTargetId;
			LastPlayerOrdnanceFireWorldTimeSec = World ? World->GetTimeSeconds() : -10.0;
			bMissileQueuedThisTick = true;

			if (Audio)
			{
				Audio->PlayMissileLaunch(World);
			}
			CameraShake = FMath::Min(0.45f, CameraShake + 0.16f);
			return;
		}

		// Fighter missile or unlocked dumbfire on Carriers
		if (MissileCooldown > 0.0f)
		{
			ShowMissileDenied(TEXT("CYCLING TUBE"));
			return;
		}
		if (MissileAmmo <= 0)
		{
			ShowMissileDenied(TEXT("MISSILES REARMING"));
			return;
		}

		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		if (!World || !Assets || !Assets->ConeMesh)
		{
			return;
		}

		const FVector Fwd = SafeUnitDir(ShipQuat.GetForwardVector());
		const FVector Up = SafeUnitDir(ShipQuat.GetUpVector(), FVector::UpVector);
		const FVector SpawnPos = GetActorLocation() + Fwd * 160.0f - Up * 35.0f;
		const FVector LaunchDir = (ChosenTargetId >= 0) ? SafeUnitDir(ChosenAimPoint - SpawnPos, GimbalDir) : GimbalDir;
		const FQuat DirQuat = (FRotationMatrix::MakeFromX(LaunchDir).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
		if (!IsFiniteVector(SpawnPos) || DirQuat.ContainsNaN())
		{
			return;
		}

		EnsureCombatMaterials();

		MissileAmmo = FMath::Max(0, MissileAmmo - 1);
		MissileCooldown = CarriersMissileCooldownSec;
		if (ChosenTargetId >= 0)
		{
			LatchedTorpedoAimWorld = ChosenAimPoint;
			LatchedTorpedoAimTimerSec = SpaceArenaAssault::TorpedoAimLatchSec;
		}
		LastPlayerOrdnanceTargetId = ChosenTargetId;
		LastPlayerOrdnanceFireWorldTimeSec = World->GetTimeSeconds();
		bMissileQueuedThisTick = true;

		const FVector InitVel = LaunchDir * CarriersMissileSpeedCm;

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
			if (MissileBodyMat)
			{
				Body->SetMaterial(0, MissileBodyMat);
			}
			MissileActor->SetRootComponent(Body);
			Body->RegisterComponent();
			MissileActor->SetActorLocationAndRotation(SpawnPos, DirQuat);

			FHomingMissileState State;
			State.Actor = MissileActor;
			State.PositionCm = SpawnPos;
			State.VelocityCm = InitVel;
			State.TargetEntityId = ChosenTargetId;
			State.RemainingTime = MissileLifetimeSec;
			ActiveMissiles.Add(State);
		}

		if (Audio)
		{
			Audio->PlayMissileLaunch(World);
		}
		CameraShake = FMath::Min(0.45f, CameraShake + 0.16f);
		return;
	}

	if (!bHasValidLock)
	{
		ShowMissileDenied(TEXT("NO MISSILE LOCK"));
		return;
	}
	if (MissileCooldown > 0.0f)
	{
		ShowMissileDenied(TEXT("CYCLING TUBE"));
		return;
	}
	if (MissileAmmo <= 0)
	{
		ShowMissileDenied(TEXT("MISSILES REARMING"));
		return;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->ConeMesh)
	{
		return;
	}

	const FVector Fwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector Up = SafeUnitDir(ShipQuat.GetUpVector(), FVector::UpVector);
	const FVector SpawnPos = GetActorLocation() + Fwd * 160.0f - Up * 35.0f;
	const FVector LaunchDir = Fwd;
	const FQuat DirQuat = (FRotationMatrix::MakeFromX(LaunchDir).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
	if (!IsFiniteVector(SpawnPos) || DirQuat.ContainsNaN())
	{
		return;
	}

	EnsureCombatMaterials();

	MissileAmmo = FMath::Max(0, MissileAmmo - 1);
	MissileCooldown = MissileCooldownSec;
	bMissileQueuedThisTick = true;

	const FVector InitVel = LaunchDir * MissileSpeedCm;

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
		if (MissileBodyMat)
		{
			Body->SetMaterial(0, MissileBodyMat);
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
	const float EffectiveMissileSpeedCm = IsCarriersAssault() ? CarriersMissileSpeedCm : MissileSpeedCm;

	for (int32 Index = ActiveMissiles.Num() - 1; Index >= 0; --Index)
	{
		FHomingMissileState& Missile = ActiveMissiles[Index];
		Missile.RemainingTime -= DeltaSeconds;

		// Proportional navigation steering toward alive target
		if (FRemoteShipState* Target = RemoteShips.Find(Missile.TargetEntityId))
		{
			if (Target->bClientAlive && Target->Actor.IsValid())
			{
				const FVector TargetPos = Target->Actor->GetActorLocation();
				if (!TargetPos.ContainsNaN())
				{
					const FVector RelPos = TargetPos - Missile.PositionCm;
					const float Dist = RelPos.Size();
					if (Dist > 10.0f)
					{
						const float TimeToGo = Dist / EffectiveMissileSpeedCm;
						const FVector InterceptPos = TargetPos + Target->SnapVelocityCm * FMath::Clamp(TimeToGo, 0.0f, 1.2f);
						const FVector CurrentDir = SafeUnitDir(Missile.VelocityCm);
						const FVector DesiredDir = SafeUnitDir(InterceptPos - Missile.PositionCm, CurrentDir);
						const FVector SteeredDir = SafeUnitDir(
							FMath::VInterpNormalRotationTo(CurrentDir, DesiredDir, DeltaSeconds, 320.0f),
							CurrentDir
						);
						Missile.VelocityCm = SteeredDir * EffectiveMissileSpeedCm;
					}
				}
			}
		}

		const FVector PrevPos = Missile.PositionCm;
		FVector NextPos = PrevPos + Missile.VelocityCm * DeltaSeconds;
		if (NextPos.ContainsNaN())
		{
			if (Missile.Actor.IsValid())
			{
				Missile.Actor->Destroy();
			}
			ActiveMissiles.RemoveAtSwap(Index);
			continue;
		}

		bool bDetonate = false;
		FVector ObstacleHit = FVector::ZeroVector;
		if (GameMode && GameMode->RaycastObstacle(PrevPos, NextPos, ObstacleHit) && !ObstacleHit.ContainsNaN())
		{
			NextPos = ObstacleHit;
			bDetonate = true;
		}

		if (!bDetonate)
		{
			for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
			{
				if (!Entry.Value.bClientAlive || Entry.Value.bIsFriendly || !Entry.Value.Actor.IsValid())
				{
					continue;
				}
				const FVector TargetPos = Entry.Value.Actor->GetActorLocation();
				if (TargetPos.ContainsNaN())
				{
					continue;
				}
				FVector Closest = FVector::ZeroVector;
				if (PointToSegmentDistanceCm(TargetPos, PrevPos, NextPos, Closest) <= MissileDetonateCm)
				{
					NextPos = Closest;
					bDetonate = true;
					if (!IsCarriersAssault())
					{
						DamageRemoteShip(Entry.Key, Entry.Value, MissileDamage, Closest, true);
					}
					else if (Entry.Value.EntityKind <= SpaceArenaAssault::Bomber)
					{
						Entry.Value.bHitByPlayer = true;
					}
					break;
				}
			}
		}

		Missile.PositionCm = NextPos;
		if (Missile.Actor.IsValid() && !NextPos.ContainsNaN())
		{
			const FVector VelDir = SafeUnitDir(Missile.VelocityCm);
			const FQuat DirQuat = (FRotationMatrix::MakeFromX(VelDir).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
			if (!DirQuat.ContainsNaN())
			{
				Missile.Actor->SetActorLocationAndRotation(NextPos, DirQuat);
			}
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
	if (!World || !Assets || !Assets->SphereMesh || LocationCm.ContainsNaN() || Count <= 0)
	{
		return;
	}

	EnsureCombatMaterials();

	const bool bIsBlueShield = (Color.B > Color.R);
	UMaterialInstanceDynamic* SharedMat = bIsBlueShield ? ShieldSparkMat.Get() : HullSparkMat.Get();

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	for (int32 i = 0; i < Count; ++i)
	{
		while (ActiveSparks.Num() >= MaxActiveSparks)
		{
			if (ActiveSparks[0].Actor.IsValid())
			{
				ActiveSparks[0].Actor->Destroy();
			}
			ActiveSparks.RemoveAt(0);
		}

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
		if (SharedMat)
		{
			Comp->SetMaterial(0, SharedMat);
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

void ASpaceArenaPawn::SpawnExplosionVfx(const FVector& LocationCm, const FLinearColor& CoreColor)
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || LocationCm.ContainsNaN())
	{
		return;
	}

	EnsureCombatMaterials();

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	// 1) Bright fireball core sphere (reuses cached HullSparkMat / ShieldSparkMat)
	if (Assets->SphereMesh)
	{
		while (ActiveSparks.Num() >= MaxActiveSparks)
		{
			if (ActiveSparks[0].Actor.IsValid())
			{
				ActiveSparks[0].Actor->Destroy();
			}
			ActiveSparks.RemoveAt(0);
		}

		AActor* CoreActor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationCm, FRotator::ZeroRotator, Params);
		if (CoreActor)
		{
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(CoreActor);
			Comp->SetMobility(EComponentMobility::Movable);
			Comp->SetStaticMesh(Assets->SphereMesh);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			Comp->SetRelativeScale3D(FVector(3.8f));
			UMaterialInstanceDynamic* CoreMat = (CoreColor.B > CoreColor.R) ? ShieldSparkMat.Get() : HullSparkMat.Get();
			if (CoreMat)
			{
				Comp->SetMaterial(0, CoreMat);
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

	// 2) Expanding hollow shockwave ring (capped to MaxActiveShockwaves)
	if (Assets->PlaneMesh)
	{
		while (ActiveShockwaves.Num() >= MaxActiveShockwaves)
		{
			if (ActiveShockwaves[0].Actor.IsValid())
			{
				ActiveShockwaves[0].Actor->Destroy();
			}
			ActiveShockwaves.RemoveAt(0);
		}

		FRotator RingRot = FRotator::ZeroRotator;
		if (Camera)
		{
			const FVector ToCam = Camera->GetComponentLocation() - LocationCm;
			if (!ToCam.ContainsNaN() && ToCam.SizeSquared() > 1.0f)
			{
				RingRot = ToCam.Rotation() + FRotator(90.0f, 0.0f, 0.0f);
			}
		}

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

	// 3) 8 radial glowing ember streaks over 0.75s using cached material
	if (Assets->SphereMesh)
	{
		UMaterialInstanceDynamic* EmberMat = (CoreColor.B > CoreColor.R) ? ShieldSparkMat.Get() : HullSparkMat.Get();
		for (int32 i = 0; i < 8; ++i)
		{
			while (ActiveSparks.Num() >= MaxActiveSparks)
			{
				if (ActiveSparks[0].Actor.IsValid())
				{
					ActiveSparks[0].Actor->Destroy();
				}
				ActiveSparks.RemoveAt(0);
			}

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
			if (EmberMat)
			{
				Comp->SetMaterial(0, EmberMat);
			}
			EmberActor->SetRootComponent(Comp);
			Comp->RegisterComponent();
			EmberActor->SetActorLocation(LocationCm);

			FSparkParticleState Ember;
			Ember.Actor = EmberActor;
			Ember.PositionCm = LocationCm;
			Ember.VelocityCm = FMath::VRand() * FMath::FRandRange(1200.0f, 3400.0f);
			Ember.InitialScale = InitScale;
			Ember.Lifetime = FMath::FRandRange(0.55f, 0.75f);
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
		if (Spark.Age >= Spark.Lifetime || !Spark.Actor.IsValid() || Spark.Lifetime <= KINDA_SMALL_NUMBER)
		{
			if (Spark.Actor.IsValid())
			{
				Spark.Actor->Destroy();
			}
			ActiveSparks.RemoveAtSwap(Index);
			continue;
		}

		const float Alpha = FMath::Clamp(1.0f - (Spark.Age / Spark.Lifetime), 0.0f, 1.0f);
		Spark.PositionCm += Spark.VelocityCm * DeltaSeconds;
		Spark.VelocityCm *= FMath::Max(0.0f, 1.0f - DeltaSeconds * 1.4f);
		if (AActor* Actor = Spark.Actor.Get())
		{
			if (!Spark.PositionCm.ContainsNaN())
			{
				Actor->SetActorLocation(Spark.PositionCm);
			}
			const float SafeScale = FMath::Max(0.01f, Spark.InitialScale * Alpha);
			Actor->SetActorScale3D(FVector(SafeScale));
		}
	}

	for (int32 Index = ActiveShockwaves.Num() - 1; Index >= 0; --Index)
	{
		FShockwaveState& Wave = ActiveShockwaves[Index];
		Wave.Age += DeltaSeconds;
		if (Wave.Age >= Wave.Lifetime || !Wave.Actor.IsValid() || Wave.Lifetime <= KINDA_SMALL_NUMBER)
		{
			if (Wave.Actor.IsValid())
			{
				Wave.Actor->Destroy();
			}
			ActiveShockwaves.RemoveAtSwap(Index);
			continue;
		}

		const float T = FMath::Clamp(Wave.Age / Wave.Lifetime, 0.0f, 1.0f);
		const float Scale = FMath::Max(0.01f, FMath::Lerp(2.0f, Wave.MaxScale, 1.0f - FMath::Square(1.0f - T)));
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

#if WITH_DEV_AUTOMATION_TESTS

struct FSpaceArenaMissileLockTestAccess
{
	static void ConfigureGameplay(ASpaceArenaPawn* Pawn, AActor* TargetActor, int64 TargetId)
	{
		Pawn->PopgunClient = nullptr;
		Pawn->bMenuVisible = false;
		Pawn->bLocalDead = false;
		Pawn->bHasLocalPosition = true;
		Pawn->ShipQuat = FQuat::Identity;
		Pawn->bMatchTargetSpeed = true;
		Pawn->MissileAmmo = ASpaceArenaPawn::MaxMissiles;
		Pawn->MissileCooldown = 0.0f;
		Pawn->bMissileQueuedThisTick = false;

		ASpaceArenaPawn::FRemoteShipState State;
		State.Actor = TargetActor;
		State.bClientAlive = true;
		State.bIsFriendly = false;
		Pawn->RemoteShips.Add(TargetId, State);
		Pawn->ResetMissileLock(TargetId);
	}

	static void SetCameraPose(ASpaceArenaPawn* Pawn, bool bCockpit, const FVector& CamLoc, const FRotator& CamRot, float FovDeg)
	{
		Pawn->bCockpitView = bCockpit;
		if (Pawn->Camera)
		{
			Pawn->Camera->SetWorldLocationAndRotation(CamLoc, CamRot);
			Pawn->Camera->SetFieldOfView(FovDeg);
			Pawn->Camera->AspectRatio = 16.0f / 9.0f;
		}
	}

	static void SetShipQuat(ASpaceArenaPawn* Pawn, const FQuat& Quat) { Pawn->ShipQuat = Quat; }
	static void SetMenuVisible(ASpaceArenaPawn* Pawn, bool bVisible) { Pawn->bMenuVisible = bVisible; }
	static void SetMissileCooldown(ASpaceArenaPawn* Pawn, float Sec) { Pawn->MissileCooldown = Sec; }
	static void ClearQueuedInput(ASpaceArenaPawn* Pawn) { Pawn->bMissileQueuedThisTick = false; }
	static bool IsMissileQueued(const ASpaceArenaPawn* Pawn) { return Pawn->bMissileQueuedThisTick; }
	static bool IsMatchSpeed(const ASpaceArenaPawn* Pawn) { return Pawn->bMatchTargetSpeed; }
	static int32 ActiveMissileCount(const ASpaceArenaPawn* Pawn) { return Pawn->ActiveMissiles.Num(); }
	static FVector LastMissileVel(const ASpaceArenaPawn* Pawn)
	{
		return Pawn->ActiveMissiles.Num() > 0 ? Pawn->ActiveMissiles.Last().VelocityCm : FVector::ZeroVector;
	}
	static void SetRemainingAndStaleFrame(ASpaceArenaPawn* Pawn, float RemainingSec)
	{
		Pawn->MissileLockRemainingSec = RemainingSec;
		Pawn->LastMissileLockUpdateFrame = (GFrameCounter > 0) ? (GFrameCounter - 1) : MAX_uint64;
	}
	static void SimulateSkippedFrames(ASpaceArenaPawn* Pawn, uint64 SkippedFrames)
	{
		Pawn->LastMissileLockUpdateFrame = (GFrameCounter >= SkippedFrames) ? (GFrameCounter - SkippedFrames) : MAX_uint64;
	}
	static void StepRack(ASpaceArenaPawn* Pawn, float Dt) { Pawn->UpdateMissileLockAndRack(Dt); }
	static void Fire(ASpaceArenaPawn* Pawn) { Pawn->TryFireHomingMissile(); }
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaMissileLockRulesTest,
	"SpaceArena.Combat.MissileLockRules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaMissileLockRulesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector Origin = FVector::ZeroVector;
	const FVector Fwd = FVector::ForwardVector;

	// Range and angle boundaries: >4 m (400 cm), <=400 m (40000 cm), <=18 deg ship-forward cone
	TestFalse(TEXT("Rejects distance at 4m lower bound"), EvaluateMissileLockGeometry(Origin, Fwd, FVector(400.0, 0.0, 0.0)));
	TestTrue(TEXT("Accepts distance just above 4m"), EvaluateMissileLockGeometry(Origin, Fwd, FVector(401.0, 0.0, 0.0)));
	TestTrue(TEXT("Accepts distance at 400m upper bound"), EvaluateMissileLockGeometry(Origin, Fwd, FVector(40000.0, 0.0, 0.0)));
	TestFalse(TEXT("Rejects distance beyond 400m"), EvaluateMissileLockGeometry(Origin, Fwd, FVector(40001.0, 0.0, 0.0)));

	const FVector InsideCone = FRotator(0.0, 17.0, 0.0).RotateVector(Fwd) * 20000.0;
	const FVector SideTarget = FRotator(0.0, 20.0, 0.0).RotateVector(Fwd) * 20000.0;
	const FVector FlankTarget = FVector(0.0, 20000.0, 0.0);
	const FVector RearTarget = FVector(-20000.0, 0.0, 0.0);
	TestTrue(TEXT("Accepts target inside 18-deg forward cone"), EvaluateMissileLockGeometry(Origin, Fwd, InsideCone));
	TestFalse(TEXT("Rejects side target outside 18-deg cone"), EvaluateMissileLockGeometry(Origin, Fwd, SideTarget));
	TestFalse(TEXT("Rejects 90-deg flank target"), EvaluateMissileLockGeometry(Origin, Fwd, FlankTarget));
	TestFalse(TEXT("Rejects rear target"), EvaluateMissileLockGeometry(Origin, Fwd, RearTarget));

	const double NaNVal = static_cast<double>(NAN);
	const double InfVal = static_cast<double>(INFINITY);
	TestFalse(TEXT("Rejects NaN target position"), EvaluateMissileLockGeometry(Origin, Fwd, FVector(NaNVal, 0.0, 0.0)));
	TestFalse(TEXT("Rejects Inf target position"), EvaluateMissileLockGeometry(Origin, Fwd, FVector(InfVal, 0.0, 0.0)));
	TestFalse(TEXT("Rejects NaN local position"), EvaluateMissileLockGeometry(FVector(NaNVal, 0.0, 0.0), Fwd, FVector(10000.0, 0.0, 0.0)));

	// Camera frustum checks (cockpit and chase)
	TestTrue(TEXT("Cockpit frustum accepts centered target"), IsPointInCameraFrustum(FVector(40.0, 0.0, 42.0), FRotator::ZeroRotator, 86.0f, 16.0f / 9.0f, FVector(20000.0, 0.0, 0.0)));
	TestFalse(TEXT("Cockpit frustum rejects behind-camera target"), IsPointInCameraFrustum(FVector(40.0, 0.0, 42.0), FRotator::ZeroRotator, 86.0f, 16.0f / 9.0f, FVector(-5000.0, 0.0, 0.0)));
	TestFalse(TEXT("Chase frustum rejects target outside viewport"), IsPointInCameraFrustum(FVector(-540.0, 0.0, 212.0), FRotator(-3.2, 55.0, 0.0), 76.0f, 16.0f / 9.0f, FVector(20000.0, 0.0, 0.0)));

	// Timed 1.15s continuous acquisition -> fixed 3.0s window
	FMissileLockState State;
	TestEqual(TEXT("Acquiring at 1.10s"), StepMissileLockState(State, true, 1.10f), EMissileLockStepResult::Acquiring);
	TestFalse(TEXT("Not yet locked at 1.10s"), State.bLockAcquired);
	TestEqual(TEXT("Locks at 1.15s"), StepMissileLockState(State, true, 0.06f), EMissileLockStepResult::JustLocked);
	TestTrue(TEXT("Lock acquired flag set"), State.bLockAcquired);
	TestTrue(TEXT("Fixed 3.0s window granted"), FMath::IsNearlyEqual(State.RemainingSec, MissileLockWindowSec, 1e-4f));

	// Immediate loss on leaving field (no decay) and full fresh 1.15s reacquisition
	TestEqual(TEXT("Immediate loss when ineligible"), StepMissileLockState(State, false, 0.016f), EMissileLockStepResult::Cleared);
	TestFalse(TEXT("Lock cleared immediately"), State.bLockAcquired);
	TestTrue(TEXT("Progress reset to 0"), FMath::IsNearlyZero(State.Progress));
	TestTrue(TEXT("Remaining reset to 0"), FMath::IsNearlyZero(State.RemainingSec));

	TestEqual(TEXT("Partial reacquisition at 0.8s"), StepMissileLockState(State, true, 0.80f), EMissileLockStepResult::Acquiring);
	TestEqual(TEXT("Ineligible during acquisition resets immediately"), StepMissileLockState(State, false, 0.016f), EMissileLockStepResult::Cleared);
	TestTrue(TEXT("No lingering progress after loss"), FMath::IsNearlyZero(State.Progress));

	TestEqual(TEXT("Needs full 1.15s again (1.0s insufficient)"), StepMissileLockState(State, true, 1.00f), EMissileLockStepResult::Acquiring);
	TestEqual(TEXT("Locks on completing fresh 1.15s"), StepMissileLockState(State, true, 0.16f), EMissileLockStepResult::JustLocked);

	// Expiry edge: staying on target does not refresh the 3.0s window
	TestEqual(TEXT("Still locked after 2.95s"), StepMissileLockState(State, true, 2.95f), EMissileLockStepResult::Locked);
	TestTrue(TEXT("Remaining time decremented to 0.05s"), FMath::IsNearlyEqual(State.RemainingSec, 0.05f, 1e-3f));
	TestEqual(TEXT("Expires at 3.00s boundary"), StepMissileLockState(State, true, 0.05f), EMissileLockStepResult::Expired);
	TestFalse(TEXT("Lock cleared on expiry"), State.bLockAcquired);
	TestTrue(TEXT("Progress zeroed on expiry"), FMath::IsNearlyZero(State.Progress));
	TestTrue(TEXT("Remaining zeroed on expiry"), FMath::IsNearlyZero(State.RemainingSec));
	TestEqual(TEXT("Fresh acquisition starts from 0 after expiry"), StepMissileLockState(State, true, 0.50f), EMissileLockStepResult::Acquiring);
	TestFalse(TEXT("Not locked at 0.50s after expiry"), State.bLockAcquired);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaMissileLockPawnStaleFireTest,
	"SpaceArena.Combat.MissileLockStaleFire",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaMissileLockPawnStaleFireTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Transient UWorld created"), TestWorld))
	{
		return false;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	ASpaceArenaPawn* Pawn = TestWorld->SpawnActor<ASpaceArenaPawn>(ASpaceArenaPawn::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	AActor* Target = TestWorld->SpawnActor<AActor>(AActor::StaticClass(), FVector(20000.0, 0.0, 0.0), FRotator::ZeroRotator, Params);
	if (!TestNotNull(TEXT("Pawn spawned"), Pawn) || !TestNotNull(TEXT("Target spawned"), Target))
	{
		TestWorld->DestroyWorld(false);
		return false;
	}

	USceneComponent* TargetRoot = NewObject<USceneComponent>(Target);
	TargetRoot->SetMobility(EComponentMobility::Movable);
	Target->SetRootComponent(TargetRoot);
	TargetRoot->RegisterComponent();
	Target->SetActorLocation(FVector(20000.0, 0.0, 0.0));

	constexpr int64 HostileId = 42;
	FSpaceArenaMissileLockTestAccess::ConfigureGameplay(Pawn, Target, HostileId);
	FSpaceArenaMissileLockTestAccess::SetCameraPose(Pawn, false, FVector(-540.0, 0.0, 212.0), FRotator(-3.2, 0.0, 0.0), 76.0f);

	// Acquire lock over 1.15s
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.60f);
	TestFalse(TEXT("Not locked at 0.60s"), Pawn->IsMissileLocked());
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.56f);
	TestTrue(TEXT("Locked at 1.16s"), Pawn->IsMissileLocked());
	TestTrue(TEXT("Window starts at 3.0s"), FMath::IsNearlyEqual(Pawn->GetMissileLockRemainingSeconds(), MissileLockWindowSec, 1e-3f));

	// Stale fire: target leaves cone BEFORE UpdateMissileLockAndRack runs
	FSpaceArenaMissileLockTestAccess::SetShipQuat(Pawn, FRotator(0.0, 35.0, 0.0).Quaternion());
	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	const int32 AmmoBeforeStale = Pawn->GetMissileAmmo();
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Stale fire does not consume ammo"), Pawn->GetMissileAmmo(), AmmoBeforeStale);
	TestFalse(TEXT("Stale fire does not queue network input"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));
	TestEqual(TEXT("Stale fire does not spawn local missile"), FSpaceArenaMissileLockTestAccess::ActiveMissileCount(Pawn), 0);
	TestFalse(TEXT("Stale fire clears lock immediately"), Pawn->IsMissileLocked());
	TestEqual(TEXT("Stale fire preserves navigation selection"), Pawn->GetLockedTargetId(), HostileId);
	TestTrue(TEXT("Stale fire preserves speed match"), FSpaceArenaMissileLockTestAccess::IsMatchSpeed(Pawn));

	// Reacquire with target 10 deg off-boresight in cockpit view; verify forward launch and no window refresh
	FSpaceArenaMissileLockTestAccess::SetShipQuat(Pawn, FQuat::Identity);
	FSpaceArenaMissileLockTestAccess::SetCameraPose(Pawn, true, FVector(40.0, 0.0, 42.0), FRotator::ZeroRotator, 86.0f);
	Target->SetActorLocation(FRotator(0.0, 10.0, 0.0).RotateVector(FVector::ForwardVector) * 20000.0);
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 1.16f);
	TestTrue(TEXT("Reacquired lock in cockpit view"), Pawn->IsMissileLocked());
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 1.00f);
	const float RemainingBeforeFire = Pawn->GetMissileLockRemainingSeconds();
	TestTrue(TEXT("Window counted down to 2.0s"), FMath::IsNearlyEqual(RemainingBeforeFire, 2.0f, 1e-2f));

	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Valid fire consumes 1 missile"), Pawn->GetMissileAmmo(), AmmoBeforeStale - 1);
	TestTrue(TEXT("Valid fire queues network input"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));
	TestTrue(TEXT("Valid fire does not refresh lock window"), FMath::IsNearlyEqual(Pawn->GetMissileLockRemainingSeconds(), RemainingBeforeFire, 1e-3f));
	if (TestEqual(TEXT("Valid fire spawns 1 local missile"), FSpaceArenaMissileLockTestAccess::ActiveMissileCount(Pawn), 1))
	{
		const FVector LaunchUnit = FSpaceArenaMissileLockTestAccess::LastMissileVel(Pawn).GetSafeNormal();
		TestTrue(TEXT("Missile launches straight forward"), FVector::DotProduct(LaunchUnit, FVector::ForwardVector) > 0.999f);
	}

	// Cooldown blocks immediate second shot inside window
	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Cooldown prevents second shot"), Pawn->GetMissileAmmo(), AmmoBeforeStale - 1);
	TestFalse(TEXT("Cooldown prevents queued input"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));

	// Clamped 0.1s simulation step cannot extend the 3.0s deadline during a long hitch
	TestWorld->DeltaTimeSeconds = 1.5f;
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.1f);
	TestTrue(TEXT("Hitch decrements window by full unclamped delta"), FMath::IsNearlyEqual(Pawn->GetMissileLockRemainingSeconds(), 0.5f, 1e-2f));

	// Expired fire on a hitched next frame before UpdateMissileLockAndRack runs
	TestWorld->DeltaTimeSeconds = 0.6f;
	FSpaceArenaMissileLockTestAccess::SetMissileCooldown(Pawn, 0.0f);
	FSpaceArenaMissileLockTestAccess::SetRemainingAndStaleFrame(Pawn, 0.5f);
	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Hitch-expired fire does not consume ammo"), Pawn->GetMissileAmmo(), AmmoBeforeStale - 1);
	TestFalse(TEXT("Hitch-expired fire does not queue input"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));
	TestEqual(TEXT("Hitch-expired fire does not spawn local missile"), FSpaceArenaMissileLockTestAccess::ActiveMissileCount(Pawn), 1);
	TestFalse(TEXT("Hitch-expired fire clears lock"), Pawn->IsMissileLocked());
	TestEqual(TEXT("Hitch-expired fire preserves navigation selection"), Pawn->GetLockedTargetId(), HostileId);

	// Skipped interval (e.g. multiplayer hangar menu returning before rack tick) followed by immediate fire
	TestWorld->DeltaTimeSeconds = 0.016f;
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 1.16f);
	TestTrue(TEXT("Acquired lock before skipped interval"), Pawn->IsMissileLocked());
	FSpaceArenaMissileLockTestAccess::SimulateSkippedFrames(Pawn, 3);
	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Skipped-interval fire does not consume ammo"), Pawn->GetMissileAmmo(), AmmoBeforeStale - 1);
	TestFalse(TEXT("Skipped-interval fire does not queue input"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));
	TestEqual(TEXT("Skipped-interval fire does not spawn local missile"), FSpaceArenaMissileLockTestAccess::ActiveMissileCount(Pawn), 1);
	TestFalse(TEXT("Skipped-interval fire clears lock"), Pawn->IsMissileLocked());
	TestTrue(TEXT("Skipped-interval fire clears progress"), FMath::IsNearlyZero(Pawn->GetMissileLockProgress()));
	TestEqual(TEXT("Skipped-interval fire preserves navigation selection"), Pawn->GetLockedTargetId(), HostileId);
	TestTrue(TEXT("Skipped-interval fire preserves speed match"), FSpaceArenaMissileLockTestAccess::IsMatchSpeed(Pawn));

	// Full reacquisition required after skipped interval (partial charge also invalidated on resume)
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 1.00f);
	TestFalse(TEXT("1.00s is insufficient after skipped interval"), Pawn->IsMissileLocked());
	FSpaceArenaMissileLockTestAccess::SimulateSkippedFrames(Pawn, 3);
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.30f);
	TestFalse(TEXT("Skipped interval invalidates partial acquisition before update resumes"), Pawn->IsMissileLocked());
	TestTrue(TEXT("Fresh acquisition starts from 0 on resumed tick"), Pawn->GetMissileLockProgress() < 0.35f);
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.90f);
	TestTrue(TEXT("Completing full fresh 1.15s acquires lock"), Pawn->IsMissileLocked());

	// Menu invalidates active lock while preserving navigation selection
	FSpaceArenaMissileLockTestAccess::SetMenuVisible(Pawn, true);
	FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.016f);
	TestFalse(TEXT("Menu clears active lock"), Pawn->IsMissileLocked());
	TestTrue(TEXT("Menu clears lock remaining time"), FMath::IsNearlyZero(Pawn->GetMissileLockRemainingSeconds()));
	TestEqual(TEXT("Menu preserves navigation selection"), Pawn->GetLockedTargetId(), HostileId);

	TestWorld->DestroyWorld(false);
	return true;
}

#endif
