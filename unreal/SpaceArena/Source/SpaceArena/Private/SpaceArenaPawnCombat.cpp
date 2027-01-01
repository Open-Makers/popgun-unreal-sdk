#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PopgunClientComponent.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaServerRules.h"
#include "SpaceArenaVisuals.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
	// FreeSpace 2 weapon & combat constants
	constexpr float LaserBaseSpeedCm = 95000.0f;       // 950 m/s
	inline float GetCarriersLaserRangeCm() { return SpaceArenaServerRules::Get().LaserRangeCm; }
	constexpr float LaserLifetimeSec = 0.90f;
	constexpr float LaserFireIntervalSec = 0.14f;
	constexpr float LaserDefaultConvCm = 45000.0f;     // 450 m default convergence
	constexpr float LaserHitRadiusCm = 400.0f;         // 4.0 m hit sphere matching SpaceConfig::ship_radius
	constexpr float PlayerHitRadiusCm = 340.0f;
	constexpr float PlayerLaserDmg = 15.0f;
	constexpr float OverdriveLaserDmg = 22.5f;
	constexpr float ShieldRegenDelaySec = 2.0f;

	constexpr float TargetSensorRangeCm = 1200000.0f;  // 12000 m full-arena target selection range
	constexpr float MissileSpeedCm = 42000.0f;         // 420 m/s (legacy arena)
	inline float GetCarriersMissileSpeedCm() { return SpaceArenaServerRules::Get().MissileSpeedCm; }
	inline float GetMissileLifetimeSec() { return SpaceArenaServerRules::Get().MissileLifetimeSec; }
	constexpr float MissileLockTimeSec = 1.15f;
	constexpr float MissileLockWindowSec = 3.0f;       // Fixed firing opportunity window once locked
	constexpr float MissileLockMinRangeCm = 400.0f;    // > 4 m minimum lock distance
	constexpr float MissileLockMaxRangeCm = 40000.0f;  // <= 400 m matching default rules-space guidance search
	constexpr float MissileLockCos = 0.9510565f;       // cos(18 deg) ship-forward / gimbal acquire half-angle
	constexpr float CarriersFighterLockHoldCos = 0.9335804f; // cos(21 deg) +3 deg hold hysteresis on Carriers
	constexpr float CarriersTorpedoLockHoldCos = 0.7660444f; // cos(40 deg) ~3.1 deg hold hysteresis on Carriers
	constexpr float MissileCooldownSec = 0.90f;
	// 2 ticks (30 Hz) client margin so the client never counts a shot the server drops.
	constexpr float CarriersMissileCooldownClientMarginSec = 2.0f / 30.0f;
	inline float GetCarriersMissileCooldownSec() { return SpaceArenaServerRules::Get().MissileCooldownSec + CarriersMissileCooldownClientMarginSec; }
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

	float GetCarriersMissileLockMinCos(bool bSubsystem, bool bAlreadyLocked)
	{
		if (bSubsystem)
		{
			return bAlreadyLocked ? CarriersTorpedoLockHoldCos : SpaceArenaAssault::TorpedoLockCos();
		}
		return bAlreadyLocked ? CarriersFighterLockHoldCos : MissileLockCos;
	}

	bool ShouldReticleRayTestShipSphere(int32 EntityKind)
	{
		return EntityKind != SpaceArenaAssault::HullSurface
			&& EntityKind != SpaceArenaAssault::Core
			&& !SpaceArenaAssault::IsProjectile(EntityKind);
	}

	bool IsProtectedCarrierCoreTarget(int32 EntityKind, bool bCoreUnlocked)
	{
		return EntityKind == SpaceArenaAssault::Core && !bCoreUnlocked;
	}

	// Computes the Carriers hitscan aim-assist cone half-angle in degrees.
	// BotDifficultyIndex: 0 = Easy (5 deg cap for bots/subsystems), 1+ = Medium/Hard (3 deg cap).
	// Human-controlled ships are capped at 1.5 deg.
	float ComputeCarriersAimAssistConeDeg(
		float TargetRadiusCm,
		float DistanceCm,
		bool bIsBotOrSubsystem,
		int32 InBotDifficultyIndex
	)
	{
		const float CapDeg = !bIsBotOrSubsystem
			? 1.5f
			: ((InBotDifficultyIndex == 0) ? 5.0f : 3.0f);
		if (DistanceCm <= 1.0f || TargetRadiusCm <= 0.0f)
		{
			return CapDeg;
		}
		const float AngularRadiusDeg = FMath::RadiansToDegrees(FMath::Atan(TargetRadiusCm / DistanceCm));
		return FMath::Clamp(1.5f * AngularRadiusDeg, 1.0f, CapDeg);
	}

	FVector ComputeOuterSubsystemLosEnd(
		int32 EntityKind,
		const FVector& TargetPosCm,
		const FVector& ActorForwardDir,
		double CarrierOriginZCm = 0.0,
		int32 Team = 1,
		const FVector* CachedMountNormalUe = nullptr
	)
	{
		FVector OutwardDir = FVector::UpVector;
		if (CachedMountNormalUe && IsFiniteVector(*CachedMountNormalUe) && !CachedMountNormalUe->IsNearlyZero())
		{
			OutwardDir = CachedMountNormalUe->GetSafeNormal();
		}
		else if (EntityKind == SpaceArenaAssault::Engine)
		{
			const FVector SafeFwd = IsFiniteVector(ActorForwardDir)
				? ActorForwardDir.GetSafeNormal()
				: FVector::ZeroVector;
			OutwardDir = !SafeFwd.IsNearlyZero() ? SafeFwd : FVector::ForwardVector;
		}
		else if (EntityKind == SpaceArenaAssault::ShieldGen || EntityKind == SpaceArenaAssault::Turret)
		{
			OutwardDir = SpaceArenaAssault::SubsystemMountNormalUe(EntityKind, Team, TargetPosCm);
			if (EntityKind == SpaceArenaAssault::Turret && TargetPosCm.Z < CarrierOriginZCm && OutwardDir.Equals(FVector::UpVector))
			{
				OutwardDir = -FVector::UpVector;
			}
		}
		return TargetPosCm + OutwardDir * (SpaceArenaAssault::HitRadiusCm(EntityKind) * 0.6f);
	}

	struct FCarrierCoreHullContact
	{
		bool bValid = false;
		FVector AimPointCm = FVector::ZeroVector;
		float DistanceCm = 0.0f;
		float AimCos = -1.0f;
	};

	template <typename RaycastHullFn, typename IsClearFn, typename IsInViewportFn>
	FCarrierCoreHullContact ResolveUnlockedCoreHullContact(
		const FVector& LocalPosCm,
		const FVector& AimDir,
		const FVector& CorePosCm,
		int32 TargetTeam,
		float MaxRangeCm,
		float MinCos,
		RaycastHullFn&& RaycastHull,
		IsClearFn&& IsClear,
		IsInViewportFn&& IsInViewport
	)
	{
		FCarrierCoreHullContact Result;
		if (!IsFiniteVector(LocalPosCm) || !IsFiniteVector(AimDir) || !IsFiniteVector(CorePosCm))
		{
			return Result;
		}
		const FVector UnitAim = AimDir.GetSafeNormal();
		if (UnitAim.IsNearlyZero() || !IsFiniteVector(UnitAim))
		{
			return Result;
		}

		// Candidate A: direct aim ray onto enemy hull (covers bow/stern even when carrier center is beyond MaxRangeCm).
		{
			const FVector RayEnd = LocalPosCm + UnitAim * MaxRangeCm;
			FVector HitPos = FVector::ZeroVector;
			int32 HullTeam = 0;
			if (RaycastHull(LocalPosCm, RayEnd, HitPos, HullTeam)
				&& HullTeam == TargetTeam
				&& IsFiniteVector(HitPos))
			{
				const float DistCm = FVector::Dist(LocalPosCm, HitPos);
				if (FMath::IsFinite(DistCm) && DistCm > MissileLockMinRangeCm && DistCm <= MaxRangeCm
					&& IsInViewport(HitPos)
					&& IsClear(LocalPosCm, HitPos))
				{
					Result.bValid = true;
					Result.AimPointCm = HitPos;
					Result.DistanceCm = DistCm;
					Result.AimCos = 1.0f;
					return Result;
				}
			}
		}

		// Candidate B: nearest hull surface along the line toward CorePos within the lock cone/hysteresis.
		{
			FVector HitPos = FVector::ZeroVector;
			int32 HullTeam = 0;
			if (RaycastHull(LocalPosCm, CorePosCm, HitPos, HullTeam)
				&& HullTeam == TargetTeam
				&& IsFiniteVector(HitPos)
				&& EvaluateMissileLockGeometry(LocalPosCm, UnitAim, HitPos, MaxRangeCm, MinCos)
				&& IsInViewport(HitPos)
				&& IsClear(LocalPosCm, HitPos))
			{
				const FVector ToHit = HitPos - LocalPosCm;
				const float DistCm = ToHit.Size();
				Result.bValid = true;
				Result.AimPointCm = HitPos;
				Result.DistanceCm = DistCm;
				Result.AimCos = FVector::DotProduct(UnitAim, ToHit / FMath::Max(DistCm, 1e-3f));
				return Result;
			}
		}

		return Result;
	}

	bool IsCarrierHullContactLosClear(
		const ASpaceArenaGameMode* GameMode,
		const FVector& FromCm,
		const FVector& ContactCm
	)
	{
		if (!GameMode)
		{
			return true;
		}
		const FVector Seg = ContactCm - FromCm;
		const float DistCm = Seg.Size();
		constexpr float HullSurfacePullbackCm = 50.0f;
		if (!FMath::IsFinite(DistCm) || DistCm <= HullSurfacePullbackCm)
		{
			return true;
		}
		FVector ObstacleHit = FVector::ZeroVector;
		const FVector SafeEnd = FromCm + (Seg / DistCm) * (DistCm - HullSurfacePullbackCm);
		return !GameMode->RaycastObstacle(FromCm, SafeEnd, ObstacleHit);
	}

	template <typename IsInViewportFn>
	FCarrierCoreHullContact ResolveUnlockedCoreHullContactInWorld(
		const ASpaceArenaGameMode* GameMode,
		const FVector& LocalPosCm,
		const FVector& AimDir,
		const FVector& CorePosCm,
		int32 TargetTeam,
		float MaxRangeCm,
		float MinCos,
		IsInViewportFn&& IsInViewport
	)
	{
		return ResolveUnlockedCoreHullContact(
			LocalPosCm,
			AimDir,
			CorePosCm,
			TargetTeam,
			MaxRangeCm,
			MinCos,
			[GameMode](const FVector& Start, const FVector& End, FVector& OutHit, int32& OutTeam) -> bool
			{
				FVector UnusedNormal = FVector::UpVector;
				return GameMode && GameMode->RaycastCarrierHull(Start, End, OutHit, UnusedNormal, OutTeam);
			},
			[GameMode](const FVector& From, const FVector& ContactPos) -> bool
			{
				return IsCarrierHullContactLosClear(GameMode, From, ContactPos);
			},
			Forward<IsInViewportFn>(IsInViewport));
	}

	// Distance along the ray (Origin + Dir * T, T in [0, MaxDist]) where it first enters the sphere, or false on miss.
	bool RaySphereEntryCm(const FVector& RayOrigin, const FVector& RayDir, float MaxDist, const FVector& Center, float Radius, float& OutT)
	{
		const FVector ToCenter = Center - RayOrigin;
		const float Along = FVector::DotProduct(ToCenter, RayDir);
		if (Along < -Radius)
		{
			return false;
		}
		const float PerpSq = ToCenter.SizeSquared() - Along * Along;
		const float RadiusSq = Radius * Radius;
		if (PerpSq > RadiusSq)
		{
			return false;
		}
		const float Entry = Along - FMath::Sqrt(FMath::Max(0.0f, RadiusSq - PerpSq));
		if (Entry > MaxDist)
		{
			return false;
		}
		OutT = FMath::Max(Entry, 0.0f);
		return true;
	}

	EMissileLockStepResult StepMissileLockState(
		FMissileLockState& State,
		bool bEligible,
		float AcquireDeltaSeconds,
		float WindowDeltaSeconds = -1.0f,
		float LockTimeSec = MissileLockTimeSec,
		bool bHoldLockWhileEligible = false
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
			if (bHoldLockWhileEligible)
			{
				// Keep RemainingSec positive so IsMissileLocked() stays true indefinitely while eligible on Carriers.
				State.Progress = 1.0f;
				State.RemainingSec = MissileLockWindowSec;
				return EMissileLockStepResult::Locked;
			}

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
	if (bCarriers)
	{
		bAimMagnetLatched = false;
		AimMagnetTargetId = 0;

		const FVector RayStart = (!bCockpitView && Camera != nullptr) ? ViewOrigin : MuzzleOrigin;
		const FVector RayDir = (!bCockpitView && Camera != nullptr) ? ViewDir : GimbalDir;

		// Carriers lasers are server lag-compensated hitscan: snap toward the locked target's
		// current rendered position (not lead) when within the assist cone and 26 deg server gimbal.
		if (LockedTargetId >= 0)
		{
			if (const FRemoteShipState* LockedState = RemoteShips.Find(LockedTargetId))
			{
				const bool bLockedSubsystem = SpaceArenaAssault::IsSubsystem(LockedState->EntityKind);
				const uint8 LockedTeam = static_cast<uint8>(FMath::Clamp(LockedState->Team, 0, 255));
				const bool bValidAssistTarget = !LockedState->bIsFriendly
					&& LockedState->bClientAlive
					&& LockedState->Actor.IsValid()
					&& !SpaceArenaAssault::IsProjectile(LockedState->EntityKind)
					&& LockedState->EntityKind != SpaceArenaAssault::HullSurface
					&& LockedState->EntityKind != SpaceArenaAssault::Core
					&& (!bLockedSubsystem || (LockedState->ClientHp > 0.0f && !IsSubsystemImmune(LockedState->EntityKind, LockedTeam)));
				if (bValidAssistTarget)
				{
					const FVector TargetPos = LockedState->Actor->GetActorLocation();
					if (IsFiniteVector(TargetPos))
					{
						const FVector MuzzleToTarget = TargetPos - MuzzleOrigin;
						const float DistCm = MuzzleToTarget.Size();
						if (DistCm >= 300.0f && DistCm <= GetCarriersLaserRangeCm())
						{
							const FVector ToTargetDir = MuzzleToTarget / DistCm;
							const float ServerGimbalCos = FMath::Cos(FMath::DegreesToRadians(26.0f));
							if (FVector::DotProduct(ShipFwd, ToTargetDir) >= ServerGimbalCos)
							{
								const bool bIsBotOrSub = LockedState->bIsBot || bLockedSubsystem;
								const float ConeDeg = ComputeCarriersAimAssistConeDeg(
									SpaceArenaAssault::CarriersLaserHitRadiusCm(LockedState->EntityKind),
									DistCm,
									bIsBotOrSub,
									BotDifficultyIndex);
								const FVector RayToTargetDir = SafeUnitDir(TargetPos - RayStart, RayDir);
								if (FVector::DotProduct(RayDir, RayToTargetDir) >= FMath::Cos(FMath::DegreesToRadians(ConeDeg)))
								{
									if (OutAimRangeCm)
									{
										*OutAimRangeCm = DistCm;
									}
									if (bOutSnappedToLead)
									{
										*bOutSnappedToLead = false;
									}
									if (OutSnappedTargetId)
									{
										*OutSnappedTargetId = LockedTargetId;
									}
									return TargetPos;
								}
							}
						}
					}
				}
			}
		}

		const float CarriersLaserRange = GetCarriersLaserRangeCm();
		float BestHitDistCm = CarriersLaserRange;
		bool bHasRayHit = false;

		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			const FRemoteShipState& Ship = Entry.Value;
			if (Ship.bIsFriendly || !Ship.bClientAlive || !Ship.Actor.IsValid()
				|| !ShouldReticleRayTestShipSphere(Ship.EntityKind))
			{
				continue;
			}
			const bool bSub = SpaceArenaAssault::IsSubsystem(Ship.EntityKind);
			if (bSub && Ship.ClientHp <= 0.0f)
			{
				continue;
			}
			const FVector EnemyPos = Ship.Actor->GetActorLocation();
			if (!IsFiniteVector(EnemyPos))
			{
				continue;
			}
			const float HitRadius = SpaceArenaAssault::CarriersLaserHitRadiusCm(Ship.EntityKind);
			float HitT = 0.0f;
			if (RaySphereEntryCm(RayStart, RayDir, BestHitDistCm, EnemyPos, HitRadius, HitT) && HitT < BestHitDistCm)
			{
				BestHitDistCm = HitT;
				bHasRayHit = true;
			}
		}

		if (const UWorld* World = GetWorld())
		{
			if (const ASpaceArenaGameMode* GameMode = Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()))
			{
				const FVector RayEnd = RayStart + RayDir * BestHitDistCm;
				FVector HitPos = FVector::ZeroVector;
				FVector HitNormal = FVector::UpVector;
				int32 HullTeam = 0;
				if (GameMode->RaycastCarrierHull(RayStart, RayEnd, HitPos, HitNormal, HullTeam))
				{
					const float HullDist = FVector::Dist(RayStart, HitPos);
					if (HullDist < BestHitDistCm)
					{
						BestHitDistCm = HullDist;
						bHasRayHit = true;
					}
				}
				if (GameMode->RaycastObstacle(RayStart, RayStart + RayDir * BestHitDistCm, HitPos))
				{
					const float ObsDist = FVector::Dist(RayStart, HitPos);
					if (ObsDist < BestHitDistCm)
					{
						BestHitDistCm = ObsDist;
						bHasRayHit = true;
					}
				}
			}
		}

		const float AimRangeCm = bHasRayHit
			? FMath::Clamp(BestHitDistCm, 300.0f, CarriersLaserRange)
			: CarriersLaserRange;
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
		const FVector DesiredConv = RayStart + RayDir * AimRangeCm;
		const FVector MuzzleToConv = DesiredConv - MuzzleOrigin;
		const float ConvDist = FMath::Max(MuzzleToConv.Size(), 300.0f);
		return MuzzleOrigin + ClampToGimbalCone(MuzzleToConv) * ConvDist;
	}

	const float MaxLaserRangeCm = 150000.0f;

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
		OutAimPos = ComputeTargetLeadPosition(EnemyPos, Ship.SnapVelocityCm);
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
		constexpr float MaxSnapDistCm = 145000.0f;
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

	// 2. Non-snapped convergence range: closest-to-reticle hostile in 18 deg cone, else forward locked target, else default
	bAimMagnetLatched = false;
	AimMagnetTargetId = 0;

	float AimRangeCm = LaserDefaultConvCm;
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
	if (!PlayerBoltGlowMat)
	{
		PlayerBoltGlowMat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
			this, FLinearColor(0.20f, 0.96f, 0.78f), 3.0f
		);
	}
	if (!OverdriveBoltGlowMat)
	{
		OverdriveBoltGlowMat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
			this, FLinearColor(1.0f, 0.80f, 0.22f), 3.2f
		);
	}
	if (!EnemyBoltGlowMat)
	{
		EnemyBoltGlowMat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
			this, FLinearColor(1.0f, 0.22f, 0.36f), 3.0f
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

	USceneComponent* BoltRoot = NewObject<USceneComponent>(BoltActor);
	BoltRoot->SetMobility(EComponentMobility::Movable);
	BoltActor->SetRootComponent(BoltRoot);
	BoltRoot->RegisterComponent();

	const bool bOverdrive = bFromPlayer && OverdriveTimer > 0.0f;
	UMaterialInstanceDynamic* CoreMat = bFromPlayer
		? (bOverdrive ? OverdriveBoltMat.Get() : PlayerBoltMat.Get())
		: EnemyBoltMat.Get();
	UMaterialInstanceDynamic* GlowMat = bFromPlayer
		? (bOverdrive ? OverdriveBoltGlowMat.Get() : PlayerBoltGlowMat.Get())
		: EnemyBoltGlowMat.Get();

	// Stretched spheres along local +Z (flight direction): thin hot core inside a soft additive spindle.
	// Both start at the muzzle so nothing trails behind the ship.
	UStaticMesh* BoltMesh = Assets->SphereMesh ? Assets->SphereMesh.Get() : Assets->CylinderMesh.Get();
	const float CoreRadius = bFromPlayer ? 0.07f : 0.09f;
	const float CoreLength = bFromPlayer ? 2.2f : 2.6f;
	auto AddBoltPart = [BoltActor, BoltRoot, BoltMesh](UMaterialInstanceDynamic* Mat, float Radius, float Length)
	{
		UStaticMeshComponent* Part = NewObject<UStaticMeshComponent>(BoltActor);
		Part->SetMobility(EComponentMobility::Movable);
		Part->SetStaticMesh(BoltMesh);
		Part->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Part->SetCastShadow(false);
		Part->SetupAttachment(BoltRoot);
		Part->SetRelativeLocation(FVector(0.0f, 0.0f, Length * 50.0f));
		Part->SetRelativeScale3D(FVector(Radius, Radius, Length));
		if (Mat)
		{
			Part->SetMaterial(0, Mat);
		}
		Part->RegisterComponent();
	};
	AddBoltPart(CoreMat, CoreRadius, CoreLength);
	AddBoltPart(GlowMat, CoreRadius * 3.0f, CoreLength * 1.2f);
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
		? FMath::Min(LaserLifetimeSec, GetCarriersLaserRangeCm() / BoltSpeedCm)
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
			Audio->PlayCapitalShipHit(World, false, &SafeHitPos);
		}
		else
		{
			Audio->PlayEnemyShipHit(World, bHitShield && !bHitHull, State.EntityKind == SpaceArenaAssault::Bomber, &SafeHitPos);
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
	if (bFlak)
	{
		FlakWarningAlpha = 1.0f;
	}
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
	RespawnTimer = GetLocalRespawnDelaySec();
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
			Audio->PlayRemoteLaser3D(World, BotPos, Bot.EntityKind == SpaceArenaAssault::Bomber);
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

	const AActor* TargetActor = TargetState->Actor.Get();
	if (!TargetActor)
	{
		return false;
	}

	const FVector LocalPos = GetActorLocation();
	const FVector TargetPos = TargetActor->GetActorLocation();
	const bool bCarriers = IsCarriersAssault();
	const bool bSubsystem = SpaceArenaAssault::IsSubsystem(TargetState->EntityKind);
	if (bCarriers && bSubsystem != (SelectedSecondary == ESecondary::Torpedo))
	{
		return false;
	}
	const uint8 TargetTeam = static_cast<uint8>(FMath::Clamp(TargetState->Team, 0, 255));
	if (bSubsystem && (!bCarriers || TargetState->ClientHp <= 0.0f))
	{
		return false;
	}
	if (bCarriers && bSubsystem && IsSubsystemImmune(TargetState->EntityKind, TargetTeam))
	{
		return false;
	}
	if (IsProtectedCarrierCoreTarget(
		TargetState->EntityKind,
		IsCarrierCoreUnlocked(TargetTeam)))
	{
		return false;
	}

	const bool bAlreadyLocked = (MissileLockProgress >= 1.0f && MissileLockRemainingSec > 0.0f);
	const UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;

	if (bCarriers && TargetState->EntityKind == SpaceArenaAssault::Core)
	{
		const FVector AimDir = SafeUnitDir(GetGimbalAimDirWorld(), ShipQuat.GetForwardVector());
		const FCarrierCoreHullContact Contact = ResolveUnlockedCoreHullContactInWorld(
			GameMode,
			LocalPos,
			AimDir,
			TargetPos,
			TargetState->Team,
			SpaceArenaAssault::TorpedoLockRangeCm(),
			GetCarriersMissileLockMinCos(true, bAlreadyLocked),
			[this](const FVector& Point) -> bool
			{
				return IsTargetInCameraViewport(Point);
			});
		return Contact.bValid;
	}

	const bool bGeometryOk = bCarriers
		? EvaluateMissileLockGeometry(
			LocalPos,
			SafeUnitDir(GetGimbalAimDirWorld(), ShipQuat.GetForwardVector()),
			TargetPos,
			bSubsystem ? SpaceArenaAssault::TorpedoLockRangeCm() : SpaceArenaAssault::CarriersMissileLockRangeCm(),
			GetCarriersMissileLockMinCos(bSubsystem, bAlreadyLocked))
		: EvaluateMissileLockGeometry(
			LocalPos,
			ShipQuat.GetForwardVector(),
			TargetPos,
			MissileLockMaxRangeCm,
			MissileLockCos);
	if (!bGeometryOk)
	{
		return false;
	}

	if (!IsTargetInCameraViewport(TargetPos))
	{
		return false;
	}

	// Match server pick_torpedo_target: aim outer subsystem LOS along outward normal * Radius * 0.6
	// (horizontal flank normal for ShieldGen, +-Z deck normal for Turret, aft actor local +X for Engine).
	const FVector LosEnd = (bCarriers && bSubsystem)
		? ComputeOuterSubsystemLosEnd(
			TargetState->EntityKind,
			TargetPos,
			TargetActor->GetActorForwardVector(),
			SpaceArenaAssault::CarrierOriginZCm(TargetState->Team),
			TargetState->Team,
			&TargetState->Objective.MountNormalUe)
		: TargetPos;

	if (GameMode)
	{
		FVector DummyHit = FVector::ZeroVector;
		if (GameMode->RaycastObstacle(LocalPos, LosEnd, DummyHit))
		{
			return false;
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

	const bool bCarriersMode = IsCarriersAssault();

	// Validate existing target; clear ONLY if player died, target died/friendly/gone, or beyond full-arena sensor range
	const FVector LocalPos = GetActorLocation();
	const FVector ShipFwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector GimbalDir = GetGimbalAimDirWorld();
	const FRemoteShipState* TargetState = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
	if (LockedTargetId >= 0)
	{
		const bool bProtectedCore = TargetState
			&& IsProtectedCarrierCoreTarget(
				TargetState->EntityKind,
				IsCarrierCoreUnlocked(static_cast<uint8>(FMath::Clamp(TargetState->Team, 0, 255))));
		bool bShouldClear = bLocalDead
			|| !TargetState
			|| !TargetState->bClientAlive
			|| TargetState->bIsFriendly
			|| !TargetState->Actor.IsValid()
			|| (SpaceArenaAssault::IsSubsystem(TargetState->EntityKind) && TargetState->ClientHp <= 0.0f)
			|| bProtectedCore;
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
	const SpaceArenaAssault::ETargetFilter SecondaryFilter = (SelectedSecondary == ESecondary::Torpedo)
		? SpaceArenaAssault::ETargetFilter::SubsystemsOnly
		: SpaceArenaAssault::ETargetFilter::ShipsOnly;
	if (LockedTargetId < 0 && !bLocalDead && bHasLocalPosition && IsFiniteVector(LocalPos))
	{
		int64 BestFrontId = -1;
		float BestFrontScore = -FLT_MAX;
		int64 BestFallbackId = -1;
		float BestFallbackDist = FLT_MAX;
		int64 BestCraftId = -1;
		float BestCraftDist = FLT_MAX;
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (!IsHostileTargetSelectable(Entry.Value)
				|| (bCarriersMode && !SpaceArenaAssault::MatchesTargetFilter(Entry.Value.EntityKind, SecondaryFilter))
				|| (SpaceArenaAssault::IsSubsystem(Entry.Value.EntityKind) && Entry.Value.ClientHp <= 0.0f)
				|| IsProtectedCarrierCoreTarget(
					Entry.Value.EntityKind,
					IsCarrierCoreUnlocked(static_cast<uint8>(FMath::Clamp(Entry.Value.Team, 0, 255)))))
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
			const int32 Kind = Entry.Value.EntityKind;
			if ((Kind == SpaceArenaAssault::Fighter || Kind == SpaceArenaAssault::Bomber) && Dist < BestCraftDist)
			{
				BestCraftDist = Dist;
				BestCraftId = Entry.Key;
			}
		}
		// FS2: after a kill pick the nearest hostile fighter/bomber, otherwise the best target ahead.
		const int64 BestId = (BestCraftId >= 0) ? BestCraftId : ((BestFrontId >= 0) ? BestFrontId : BestFallbackId);
		if (BestId >= 0)
		{
			ResetMissileLock(BestId);
			TargetState = RemoteShips.Find(BestId);
		}
	}

	// If current target is not lock-eligible (and not manually pinned via R/T/H), auto-switch to any matching hostile under the reticle.
	// A live craft target is never stolen while Missile is selected (FS2); switching to Torpedo releases it so subsystems acquire immediately.
	bool bEligible = IsSelectedTargetMissileLockEligible();
	const bool bProtectCurrentTarget = TargetState
		&& !SpaceArenaAssault::IsSubsystem(TargetState->EntityKind)
		&& (!bCarriersMode || SelectedSecondary == ESecondary::Missile);
	if (!bEligible && !bManualTargetPinned && !bProtectCurrentTarget && !bLocalDead && bHasLocalPosition && IsFiniteVector(LocalPos))
	{
		const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
		int64 BestReticleId = -1;
		float BestReticleDot = 0.975f; // ~12.8 deg cone around reticle
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (Entry.Key == LockedTargetId || !IsHostileTargetSelectable(Entry.Value)
				|| (bCarriersMode && !SpaceArenaAssault::MatchesTargetFilter(Entry.Value.EntityKind, SecondaryFilter))
				|| (SpaceArenaAssault::IsSubsystem(Entry.Value.EntityKind) && Entry.Value.ClientHp <= 0.0f)
				|| IsProtectedCarrierCoreTarget(
					Entry.Value.EntityKind,
					IsCarrierCoreUnlocked(static_cast<uint8>(FMath::Clamp(Entry.Value.Team, 0, 255)))))
			{
				continue;
			}
			const FVector EnemyPos = Entry.Value.Actor->GetActorLocation();
			if (!IsFiniteVector(EnemyPos))
			{
				continue;
			}
			if (bCarriersMode && Entry.Value.EntityKind == SpaceArenaAssault::Core)
			{
				const FCarrierCoreHullContact Contact = ResolveUnlockedCoreHullContactInWorld(
					GameMode,
					LocalPos,
					GimbalDir,
					EnemyPos,
					Entry.Value.Team,
					SpaceArenaAssault::TorpedoLockRangeCm(),
					BestReticleDot,
					[this](const FVector& Point) -> bool
					{
						return IsTargetInCameraViewport(Point);
					});
				if (Contact.bValid && Contact.DistanceCm >= 10.0f)
				{
					const FVector DirToContact = (Contact.AimPointCm - LocalPos) / Contact.DistanceCm;
					const float Dot = FMath::Max(FVector::DotProduct(GimbalDir, DirToContact), FVector::DotProduct(ShipFwd, DirToContact));
					if (Dot > BestReticleDot)
					{
						BestReticleDot = Dot;
						BestReticleId = Entry.Key;
					}
				}
				continue;
			}
			const FVector ToEnemy = EnemyPos - LocalPos;
			const float Dist = ToEnemy.Size();
			const bool bSub = SpaceArenaAssault::IsSubsystem(Entry.Value.EntityKind);
			const float MaxRange = bSub
				? SpaceArenaAssault::TorpedoLockRangeCm()
				: (bCarriersMode ? SpaceArenaAssault::CarriersMissileLockRangeCm() : MissileLockMaxRangeCm);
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

	const bool bCarriers = IsCarriersAssault();
	const bool bSubsystemTarget = bCarriers && TargetState && SpaceArenaAssault::IsSubsystem(TargetState->EntityKind);
	const float LockTimeSec = bSubsystemTarget ? 1.10f : MissileLockTimeSec;
	const EMissileLockStepResult StepResult = StepMissileLockState(LockState, bEligible, SafeDt, WindowDt, LockTimeSec, bCarriers);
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
	const bool bCarriers = IsCarriersAssault();
	const float EffectiveRemainingSec = bCarriers ? MissileLockRemainingSec : (MissileLockRemainingSec - PendingDt);
	const bool bHasValidLock = bEligible && (MissileLockProgress >= 1.0f) && (EffectiveRemainingSec > 0.0f);
	if (!bEligible || (!bCarriers && MissileLockProgress >= 1.0f && EffectiveRemainingSec <= 0.0f))
	{
		ClearMissileLockProgress();
		if (!bContinuous)
		{
			LastMissileLockUpdateFrame = MAX_uint64;
			LastMissileLockWorldTimeSec = -1.0;
		}
	}

	if (bCarriers)
	{
		const bool bWantTorpedo = (SelectedSecondary == ESecondary::Torpedo);
		const TCHAR* NeedLockMsg = bWantTorpedo
			? TEXT("TORPEDO NEEDS CAPITAL TARGET")
			: TEXT("MISSILE NEEDS FIGHTER LOCK");

		// Require a live, valid lock matching the selected secondary; never silently retarget or dumbfire on Carriers.
		if (!bHasValidLock)
		{
			ShowMissileDenied(NeedLockMsg);
			return;
		}

		const FRemoteShipState* Locked = RemoteShips.Find(LockedTargetId);
		if (!Locked || !Locked->bClientAlive || Locked->bIsFriendly || !Locked->Actor.IsValid()
			|| Locked->EntityKind == SpaceArenaAssault::HullSurface)
		{
			ClearMissileLockProgress();
			ShowMissileDenied(NeedLockMsg);
			return;
		}

		const bool bChosenSubsystem = SpaceArenaAssault::IsSubsystem(Locked->EntityKind);
		if (bChosenSubsystem != bWantTorpedo)
		{
			ClearMissileLockProgress();
			ShowMissileDenied(NeedLockMsg);
			return;
		}
		if ((bChosenSubsystem && Locked->ClientHp <= 0.0f)
			|| IsProtectedCarrierCoreTarget(
				Locked->EntityKind,
				IsCarrierCoreUnlocked(static_cast<uint8>(FMath::Clamp(Locked->Team, 0, 255)))))
		{
			ClearMissileLockProgress();
			ShowMissileDenied(NeedLockMsg);
			return;
		}

		FVector ChosenAimPoint = Locked->Actor->GetActorLocation();
		if (Locked->EntityKind == SpaceArenaAssault::Core)
		{
			const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
			const FVector LocalPos = GetActorLocation();
			const FVector AimDir = SafeUnitDir(GetGimbalAimDirWorld(), ShipQuat.GetForwardVector());
			const FCarrierCoreHullContact Contact = ResolveUnlockedCoreHullContactInWorld(
				GameMode,
				LocalPos,
				AimDir,
				ChosenAimPoint,
				Locked->Team,
				SpaceArenaAssault::TorpedoLockRangeCm(),
				GetCarriersMissileLockMinCos(true, true),
				[this](const FVector& Point) -> bool
				{
					return IsTargetInCameraViewport(Point);
				});
			if (!Contact.bValid)
			{
				ClearMissileLockProgress();
				ShowMissileDenied(NeedLockMsg);
				return;
			}
			ChosenAimPoint = Contact.AimPointCm;
		}
		if (!IsFiniteVector(ChosenAimPoint))
		{
			ClearMissileLockProgress();
			ShowMissileDenied(NeedLockMsg);
			return;
		}

		if (bWantTorpedo)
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

			// Server replicates the real torpedo and owns ammo; keep lock steady after firing.
			TorpedoCooldown = SpaceArenaAssault::TorpedoCooldownSec();
			LatchedTorpedoAimWorld = ChosenAimPoint;
			LatchedTorpedoAimTimerSec = SpaceArenaAssault::TorpedoAimLatchSec;
			LatchedMissileTargetOwnerId = 0;
			LastPlayerOrdnanceTargetId = LockedTargetId;
			LastPlayerOrdnanceFireWorldTimeSec = World ? World->GetTimeSeconds() : -10.0;
			bMissileQueuedThisTick = true;

			if (Audio)
			{
				Audio->PlayTorpedoLaunch(World);
			}
			CameraShake = FMath::Min(0.45f, CameraShake + 0.16f);
			return;
		}

		if (MissileCooldown > 0.0f)
		{
			ShowMissileDenied(TEXT("CYCLING TUBE"));
			return;
		}
		if (MissileAmmo <= 0)
		{
			ShowMissileDenied(TEXT("NO MISSILES - RESUPPLY AT CARRIER"));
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
		// Launch along the ship nose and home onto the locked target, matching server guidance.
		const FVector LaunchDir = Fwd;
		const FQuat DirQuat = (FRotationMatrix::MakeFromX(LaunchDir).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
		if (!IsFiniteVector(SpawnPos) || DirQuat.ContainsNaN())
		{
			return;
		}

		EnsureCombatMaterials();

		// Latch aim and target owner id across the 20 Hz send window; server owns ammo.
		MissileCooldown = GetCarriersMissileCooldownSec();
		LatchedTorpedoAimWorld = ChosenAimPoint;
		LatchedTorpedoAimTimerSec = SpaceArenaAssault::TorpedoAimLatchSec;
		LatchedMissileTargetOwnerId = static_cast<int32>(FMath::Max<int64>(0, Locked->OwnerId));
		LastPlayerOrdnanceTargetId = LockedTargetId;
		LastPlayerOrdnanceFireWorldTimeSec = World->GetTimeSeconds();
		bMissileQueuedThisTick = true;

		const FVector InitVel = LaunchDir * GetCarriersMissileSpeedCm();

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
			State.RemainingTime = GetMissileLifetimeSec();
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
		State.RemainingTime = GetMissileLifetimeSec();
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
	const float EffectiveMissileSpeedCm = IsCarriersAssault() ? GetCarriersMissileSpeedCm() : MissileSpeedCm;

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

void ASpaceArenaPawn::SpawnExplosionVfx(const FVector& LocationCm, const FLinearColor& CoreColor, float Size)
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
			Comp->SetRelativeScale3D(FVector(3.8f * Size));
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
			Core.InitialScale = 4.2f * Size;
			Core.Lifetime = 0.50f * FMath::Sqrt(Size);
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
			Wave.Lifetime = 0.70f * FMath::Sqrt(Size);
			Wave.MaxScale = 26.0f * Size;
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
			const float InitScale = FMath::FRandRange(0.45f, 0.85f) * Size;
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
			Ember.VelocityCm = FMath::VRand() * FMath::FRandRange(1200.0f, 3400.0f) * Size;
			Ember.InitialScale = InitScale;
			Ember.Lifetime = FMath::FRandRange(0.55f, 0.75f) * FMath::Sqrt(Size);
			ActiveSparks.Add(Ember);
		}
	}
}

void ASpaceArenaPawn::UpdateTransientVfx(float DeltaSeconds)
{
	UpdatePlasmaImpactPool(DeltaSeconds);
	StepCarrierDeathSequence(DeltaSeconds);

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
		Pawn->MissileAmmo = SpaceArenaServerRules::Get().MaxMissiles;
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
	static float GetMissileCooldown(const ASpaceArenaPawn* Pawn) { return Pawn->MissileCooldown; }
	static void SetMissileAmmo(ASpaceArenaPawn* Pawn, int32 Ammo) { Pawn->MissileAmmo = Ammo; }
	static void SetTorpedoAmmo(ASpaceArenaPawn* Pawn, int32 Ammo) { Pawn->TorpedoAmmo = Ammo; }
	static void SetCarriersAssault(ASpaceArenaPawn* Pawn, bool bCarriers, uint8 LocalTeam = 1)
	{
		Pawn->TestCarriersAssaultOverride = bCarriers ? 1 : 0;
		Pawn->LocalTeam = LocalTeam;
	}
	static void AddTarget(ASpaceArenaPawn* Pawn, int64 TargetId, AActor* TargetActor, uint8 EntityKind, int64 OwnerId, uint8 Team = 2)
	{
		ASpaceArenaPawn::FRemoteShipState State;
		State.Actor = TargetActor;
		State.bClientAlive = true;
		State.bIsFriendly = false;
		State.EntityKind = EntityKind;
		State.OwnerId = OwnerId;
		State.Team = Team;
		State.ClientHp = 100.0f;
		Pawn->RemoteShips.Add(TargetId, State);
	}
	static void SetTargetAlive(ASpaceArenaPawn* Pawn, int64 TargetId, bool bAlive)
	{
		if (ASpaceArenaPawn::FRemoteShipState* State = Pawn->RemoteShips.Find(TargetId))
		{
			State->bClientAlive = bAlive;
		}
	}
	static void SetLockedTarget(ASpaceArenaPawn* Pawn, int64 TargetId) { Pawn->ResetMissileLock(TargetId); }
	static void WheelInput(ASpaceArenaPawn* Pawn, bool bScrollUp) { Pawn->HandleMouseWheelInput(bScrollUp); }
	static float GetCruiseThrottle(const ASpaceArenaPawn* Pawn) { return Pawn->CruiseThrottle; }
	static void SetCruiseThrottle(ASpaceArenaPawn* Pawn, float Val) { Pawn->CruiseThrottle = Val; }
	static int32 ResolveWireTarget(const ASpaceArenaPawn* Pawn, bool bCarriersLayout, bool bMissileAimLatched)
	{
		return Pawn->ResolveWireMissileTargetOwnerId(bCarriersLayout, bMissileAimLatched);
	}
	static void StepAssault(ASpaceArenaPawn* Pawn, float Dt)
	{
		const TArray<FPopgunEntity> EmptyEntities;
		Pawn->UpdateAssaultState(EmptyEntities, Dt);
	}
	static FString GetDeniedMsg(const ASpaceArenaPawn* Pawn) { return Pawn->MissileWarningText; }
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
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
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

	// Expiry edge (non-Carriers): staying on target does not refresh the 3.0s window
	TestEqual(TEXT("Still locked after 2.95s"), StepMissileLockState(State, true, 2.95f), EMissileLockStepResult::Locked);
	TestTrue(TEXT("Remaining time decremented to 0.05s"), FMath::IsNearlyEqual(State.RemainingSec, 0.05f, 1e-3f));
	TestEqual(TEXT("Expires at 3.00s boundary"), StepMissileLockState(State, true, 0.05f), EMissileLockStepResult::Expired);
	TestFalse(TEXT("Lock cleared on expiry"), State.bLockAcquired);
	TestTrue(TEXT("Progress zeroed on expiry"), FMath::IsNearlyZero(State.Progress));
	TestTrue(TEXT("Remaining zeroed on expiry"), FMath::IsNearlyZero(State.RemainingSec));
	TestEqual(TEXT("Fresh acquisition starts from 0 after expiry"), StepMissileLockState(State, true, 0.50f), EMissileLockStepResult::Acquiring);
	TestFalse(TEXT("Not locked at 0.50s after expiry"), State.bLockAcquired);

	// Carriers held lock: never expires after 3s while eligible, breaks immediately on loss, requires fresh acquisition
	FMissileLockState CarriersState;
	TestEqual(TEXT("Carriers acquires after 1.15s"), StepMissileLockState(CarriersState, true, 1.16f, -1.0f, MissileLockTimeSec, true), EMissileLockStepResult::JustLocked);
	TestTrue(TEXT("Carriers lock acquired"), CarriersState.bLockAcquired);
	TestEqual(TEXT("Carriers holds lock past 3s (5s step)"), StepMissileLockState(CarriersState, true, 5.0f, 5.0f, MissileLockTimeSec, true), EMissileLockStepResult::Locked);
	TestEqual(TEXT("Carriers holds lock past 10s"), StepMissileLockState(CarriersState, true, 5.0f, 5.0f, MissileLockTimeSec, true), EMissileLockStepResult::Locked);
	TestTrue(TEXT("Carriers held lock keeps positive RemainingSec for IsMissileLocked()"), CarriersState.RemainingSec > 0.0f);
	TestEqual(TEXT("Carriers lock breaks immediately when ineligible"), StepMissileLockState(CarriersState, false, 0.016f, 0.016f, MissileLockTimeSec, true), EMissileLockStepResult::Cleared);
	TestFalse(TEXT("Carriers lock cleared on loss"), CarriersState.bLockAcquired);
	TestTrue(TEXT("Carriers lock progress reset on loss"), FMath::IsNearlyZero(CarriersState.Progress));
	TestEqual(TEXT("Carriers requires fresh acquisition after loss"), StepMissileLockState(CarriersState, true, 0.50f, 0.50f, MissileLockTimeSec, true), EMissileLockStepResult::Acquiring);
	TestFalse(TEXT("Carriers not locked mid-reacquisition"), CarriersState.bLockAcquired);

	// Carriers gimbal-aligned angle hysteresis (fighter: 18 deg acquire / 21 deg hold; subsystem: ~36.9 deg acquire / 40 deg hold)
	const FVector FighterAt19Deg = FRotator(0.0, 19.5, 0.0).RotateVector(Fwd) * 20000.0;
	const FVector FighterAt23Deg = FRotator(0.0, 23.0, 0.0).RotateVector(Fwd) * 20000.0;
	TestFalse(TEXT("Carriers fighter cannot acquire at 19.5 deg"), EvaluateMissileLockGeometry(Origin, Fwd, FighterAt19Deg, SpaceArenaAssault::CarriersMissileLockRangeCm(), GetCarriersMissileLockMinCos(false, false)));
	TestTrue(TEXT("Carriers fighter holds lock at 19.5 deg via hysteresis"), EvaluateMissileLockGeometry(Origin, Fwd, FighterAt19Deg, SpaceArenaAssault::CarriersMissileLockRangeCm(), GetCarriersMissileLockMinCos(false, true)));
	TestFalse(TEXT("Carriers fighter breaks lock at 23 deg past hysteresis"), EvaluateMissileLockGeometry(Origin, Fwd, FighterAt23Deg, SpaceArenaAssault::CarriersMissileLockRangeCm(), GetCarriersMissileLockMinCos(false, true)));

	const FVector SubAt38Deg = FRotator(0.0, 38.5, 0.0).RotateVector(Fwd) * 30000.0;
	const FVector SubAt42Deg = FRotator(0.0, 42.0, 0.0).RotateVector(Fwd) * 30000.0;
	TestFalse(TEXT("Carriers subsystem cannot acquire at 38.5 deg"), EvaluateMissileLockGeometry(Origin, Fwd, SubAt38Deg, SpaceArenaAssault::TorpedoLockRangeCm(), GetCarriersMissileLockMinCos(true, false)));
	TestTrue(TEXT("Carriers subsystem holds lock at 38.5 deg via hysteresis"), EvaluateMissileLockGeometry(Origin, Fwd, SubAt38Deg, SpaceArenaAssault::TorpedoLockRangeCm(), GetCarriersMissileLockMinCos(true, true)));
	TestFalse(TEXT("Carriers subsystem breaks lock at 42 deg past hysteresis"), EvaluateMissileLockGeometry(Origin, Fwd, SubAt42Deg, SpaceArenaAssault::TorpedoLockRangeCm(), GetCarriersMissileLockMinCos(true, true)));

	// Independent reticle raycast: aiming at ShieldGen intersects ShieldGen and misses adjacent Core
	const FVector GenPos(20000.0, 6000.0, 0.0);
	const FVector CorePos(24000.0, 0.0, 0.0);
	const FVector ReticleDir = (GenPos - Origin).GetSafeNormal();
	float GenHitT = 0.0f;
	float CoreHitT = 0.0f;
	TestTrue(TEXT("Independent reticle ray hits aimed ShieldGen"), RaySphereEntryCm(Origin, ReticleDir, GetCarriersLaserRangeCm(), GenPos, SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::ShieldGen), GenHitT));
	TestFalse(TEXT("Independent reticle ray does not snap onto adjacent Core"), RaySphereEntryCm(Origin, ReticleDir, GetCarriersLaserRangeCm(), CorePos, SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::Core), CoreHitT));

	// Laser reticle excludes internal Core and HullSurface spheres, includes outer Engine subsystem
	TestFalse(TEXT("Laser reticle skips internal Core sphere"), ShouldReticleRayTestShipSphere(SpaceArenaAssault::Core));
	TestFalse(TEXT("Laser reticle skips HullSurface sentinel"), ShouldReticleRayTestShipSphere(SpaceArenaAssault::HullSurface));
	TestTrue(TEXT("Laser reticle tests outer Engine sphere"), ShouldReticleRayTestShipSphere(SpaceArenaAssault::Engine));
	TestTrue(TEXT("Laser reticle tests ShieldGen sphere"), ShouldReticleRayTestShipSphere(SpaceArenaAssault::ShieldGen));

	// Protected internal Core gating vs outer Engine subsystem
	TestTrue(TEXT("Core is protected before unlock"), IsProtectedCarrierCoreTarget(SpaceArenaAssault::Core, false));
	TestFalse(TEXT("Core is targetable once unlocked"), IsProtectedCarrierCoreTarget(SpaceArenaAssault::Core, true));
	TestFalse(TEXT("Outer Engine is never gated by Core lock"), IsProtectedCarrierCoreTarget(SpaceArenaAssault::Engine, false));

	// Engine=6 outer subsystem LOS aims aft along actor local +X, ShieldGen aims laterally off the flank
	const FVector EnginePos(40000.0, 5000.0, 0.0);
	const FVector EngineAftFwd = FRotator(0.0, 108.0, 0.0).Vector().GetSafeNormal();
	const FVector EngineLos = ComputeOuterSubsystemLosEnd(SpaceArenaAssault::Engine, EnginePos, EngineAftFwd);
	const FVector ExpectedEngineLos = EnginePos + EngineAftFwd * (SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::Engine) * 0.6f);
	TestTrue(TEXT("Engine LOS offsets aft along actor local +X"), EngineLos.Equals(ExpectedEngineLos, 1e-2));
	const FVector AuroraOriginCm = SpaceArenaAssault::CarrierOriginCm(1);
	const FVector GenStarboardPos = AuroraOriginCm + FVector(21500.0, 28000.0, -1800.0);
	const FVector GenLos = ComputeOuterSubsystemLosEnd(SpaceArenaAssault::ShieldGen, GenStarboardPos, EngineAftFwd, SpaceArenaAssault::CarrierOriginZCm(1), 1);
	const FVector ExpectedGenLos = GenStarboardPos + SpaceArenaAssault::ShieldGenOutwardNormal(1, GenStarboardPos) * (SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::ShieldGen) * 0.6f);
	TestTrue(TEXT("ShieldGen LOS offsets along horizontal starboard flank normal"), GenLos.Equals(ExpectedGenLos, 1e-2));
	const FVector GenPortPos = AuroraOriginCm + FVector(21500.0, -28000.0, -1800.0);
	const FVector GenPortLos = ComputeOuterSubsystemLosEnd(SpaceArenaAssault::ShieldGen, GenPortPos, EngineAftFwd, SpaceArenaAssault::CarrierOriginZCm(1), 1);
	const FVector ExpectedGenPortLos = GenPortPos + SpaceArenaAssault::ShieldGenOutwardNormal(1, GenPortPos) * (SpaceArenaAssault::HitRadiusCm(SpaceArenaAssault::ShieldGen) * 0.6f);
	TestTrue(TEXT("ShieldGen LOS offsets along horizontal port flank normal"), GenPortLos.Equals(ExpectedGenPortLos, 1e-2));

	// Unlocked Core hull contact: bow/stern beyond center range, hull aim point, LOS and hysteresis
	const FVector DistantCorePos(90000.0, 0.0, 0.0); // 900 m > 700 m TorpedoLockRangeCm
	const FVector EnemyBowHit(55000.0, 0.0, 0.0);    // 550 m <= 700 m
	const auto AlwaysClear = [](const FVector&, const FVector&) { return true; };
	const auto AlwaysBlocked = [](const FVector&, const FVector&) { return false; };
	const auto AlwaysInView = [](const FVector&) { return true; };
	const auto OutOfView = [](const FVector&) { return false; };

	const FCarrierCoreHullContact BowContact = ResolveUnlockedCoreHullContact(
		Origin,
		Fwd,
		DistantCorePos,
		2,
		SpaceArenaAssault::TorpedoLockRangeCm(),
		GetCarriersMissileLockMinCos(true, false),
		[&](const FVector&, const FVector& End, FVector& OutHit, int32& OutTeam)
		{
			if (End.X <= SpaceArenaAssault::TorpedoLockRangeCm() + 1.0)
			{
				OutHit = EnemyBowHit;
				OutTeam = 2;
				return true;
			}
			return false;
		},
		AlwaysClear,
		AlwaysInView);
	TestTrue(TEXT("Unlocked Core locks bow hull beyond center range"), BowContact.bValid);
	TestTrue(TEXT("Unlocked Core aims at hull surface contact"), BowContact.AimPointCm.Equals(EnemyBowHit, 1e-2));

	const FCarrierCoreHullContact FriendlyHullBlocked = ResolveUnlockedCoreHullContact(
		Origin,
		Fwd,
		DistantCorePos,
		2,
		SpaceArenaAssault::TorpedoLockRangeCm(),
		GetCarriersMissileLockMinCos(true, false),
		[&](const FVector&, const FVector&, FVector& OutHit, int32& OutTeam)
		{
			OutHit = EnemyBowHit;
			OutTeam = 1; // Friendly hull in the way
			return true;
		},
		AlwaysClear,
		AlwaysInView);
	TestFalse(TEXT("Unlocked Core rejects friendly hull hit"), FriendlyHullBlocked.bValid);

	const FCarrierCoreHullContact AsteroidBlocked = ResolveUnlockedCoreHullContact(
		Origin,
		Fwd,
		DistantCorePos,
		2,
		SpaceArenaAssault::TorpedoLockRangeCm(),
		GetCarriersMissileLockMinCos(true, false),
		[&](const FVector&, const FVector&, FVector& OutHit, int32& OutTeam)
		{
			OutHit = EnemyBowHit;
			OutTeam = 2;
			return true;
		},
		AlwaysBlocked,
		AlwaysInView);
	TestFalse(TEXT("Unlocked Core rejects asteroid-blocked hull LOS"), AsteroidBlocked.bValid);

	const FCarrierCoreHullContact OffScreenBlocked = ResolveUnlockedCoreHullContact(
		Origin,
		Fwd,
		DistantCorePos,
		2,
		SpaceArenaAssault::TorpedoLockRangeCm(),
		GetCarriersMissileLockMinCos(true, false),
		[&](const FVector&, const FVector&, FVector& OutHit, int32& OutTeam)
		{
			OutHit = EnemyBowHit;
			OutTeam = 2;
			return true;
		},
		AlwaysClear,
		OutOfView);
	TestFalse(TEXT("Unlocked Core rejects hull contact outside viewport"), OffScreenBlocked.bValid);

	// Candidate B fallback: aim slightly off hull within hold hysteresis (38.5 deg), nearest hull along core ray succeeds
	const FVector OffHullAim = FRotator(0.0, 38.5, 0.0).RotateVector(Fwd);
	const FCarrierCoreHullContact HoldContact = ResolveUnlockedCoreHullContact(
		Origin,
		OffHullAim,
		DistantCorePos,
		2,
		SpaceArenaAssault::TorpedoLockRangeCm(),
		GetCarriersMissileLockMinCos(true, true),
		[&](const FVector&, const FVector& End, FVector& OutHit, int32& OutTeam)
		{
			if (End.Equals(DistantCorePos, 1.0))
			{
				OutHit = EnemyBowHit;
				OutTeam = 2;
				return true;
			}
			return false;
		},
		AlwaysClear,
		AlwaysInView);
	TestTrue(TEXT("Unlocked Core holds lock via nearest hull surface within hysteresis cone"), HoldContact.bValid);
	TestTrue(TEXT("Unlocked Core fallback aims at hull surface"), HoldContact.AimPointCm.Equals(EnemyBowHit, 1e-2));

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
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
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
	TestEqual(TEXT("Valid fire leaves server-authoritative ammo unchanged locally"), Pawn->GetMissileAmmo(), AmmoBeforeStale);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarriersAimAssistConeTest,
	"SpaceArena.Combat.CarriersAimAssistCone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FSpaceArenaCarriersAimAssistConeTest::RunTest(const FString& Parameters)
{
	// Far target clamps to 1.0 deg minimum regardless of cap.
	TestTrue(TEXT("Far bot clamps to 1.0 deg min"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(350.0f, 100000.0f, true, 1), 1.0f, 1e-4f));
	TestTrue(TEXT("Far human clamps to 1.0 deg min"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(350.0f, 100000.0f, false, 0), 1.0f, 1e-4f));

	// Close target clamps to CapDeg: 5.0 Easy bot/sub, 3.0 Medium/Hard bot/sub, 1.5 human.
	TestTrue(TEXT("Close Easy bot/sub caps at 5.0 deg"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(600.0f, 5000.0f, true, 0), 5.0f, 1e-4f));
	TestTrue(TEXT("Close Medium bot/sub caps at 3.0 deg"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(600.0f, 5000.0f, true, 1), 3.0f, 1e-4f));
	TestTrue(TEXT("Close Hard bot/sub caps at 3.0 deg"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(600.0f, 5000.0f, true, 2), 3.0f, 1e-4f));
	TestTrue(TEXT("Close human ship caps at 1.5 deg even on Easy"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(600.0f, 5000.0f, false, 0), 1.5f, 1e-4f));

	// Mid-range target scales with 1.5 * atan(r / d).
	const float ExpectedMidDeg = 1.5f * FMath::RadiansToDegrees(FMath::Atan(600.0f / 25000.0f));
	TestTrue(TEXT("Mid-range bot scales with 1.5 * angular radius"),
		FMath::IsNearlyEqual(ComputeCarriersAimAssistConeDeg(600.0f, 25000.0f, true, 1), ExpectedMidDeg, 1e-4f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarriersSecondaryWeaponsTest,
	"SpaceArena.Combat.CarriersSecondaryWeapons",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarriersSecondaryWeaponsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Created test world"), TestWorld))
	{
		return false;
	}
	TestWorld->DeltaTimeSeconds = 0.016f;

	ASpaceArenaPawn* Pawn = TestWorld->SpawnActor<ASpaceArenaPawn>(FVector::ZeroVector, FRotator::ZeroRotator);
	AActor* FighterTarget = TestWorld->SpawnActor<AActor>(FVector(20000.0, 0.0, 0.0), FRotator::ZeroRotator);
	AActor* SubTarget = TestWorld->SpawnActor<AActor>(FVector(25000.0, 0.0, 0.0), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("Spawned pawn"), Pawn)
		|| !TestNotNull(TEXT("Spawned fighter"), FighterTarget)
		|| !TestNotNull(TEXT("Spawned subsystem"), SubTarget))
	{
		TestWorld->DestroyWorld(false);
		return false;
	}

	auto InitTargetRoot = [](AActor* Actor, const FVector& Location)
	{
		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->SetMobility(EComponentMobility::Movable);
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocation(Location);
	};
	InitTargetRoot(FighterTarget, FVector(20000.0, 0.0, 0.0));
	InitTargetRoot(SubTarget, FVector(25000.0, 0.0, 0.0));

	const int64 FighterId = 201;
	const int64 SubId = 202;
	const int64 FighterOwnerId = 77;
	FSpaceArenaMissileLockTestAccess::ConfigureGameplay(Pawn, FighterTarget, FighterId);
	FSpaceArenaMissileLockTestAccess::AddTarget(Pawn, FighterId, FighterTarget, SpaceArenaAssault::Fighter, FighterOwnerId, 2);
	FSpaceArenaMissileLockTestAccess::AddTarget(Pawn, SubId, SubTarget, SpaceArenaAssault::ShieldGen, 88, 2);
	FSpaceArenaMissileLockTestAccess::SetLockedTarget(Pawn, FighterId);
	FSpaceArenaMissileLockTestAccess::SetCameraPose(Pawn, true, FVector(40.0, 0.0, 42.0), FRotator::ZeroRotator, 86.0f);

	// 1. Wheel toggles throttle on non-Carriers maps and keeps SelectedSecondary unchanged.
	FSpaceArenaMissileLockTestAccess::SetCarriersAssault(Pawn, false);
	FSpaceArenaMissileLockTestAccess::SetCruiseThrottle(Pawn, 0.50f);
	FSpaceArenaMissileLockTestAccess::WheelInput(Pawn, true);
	TestTrue(TEXT("Non-carriers wheel up increases throttle"),
		FMath::IsNearlyEqual(FSpaceArenaMissileLockTestAccess::GetCruiseThrottle(Pawn), 0.60f, 1e-3f));
	TestEqual(TEXT("Non-carriers wheel keeps Missile selected"),
		Pawn->GetSelectedSecondary(), ESecondary::Missile);

	// 2. Client never regenerates missiles locally (ammo is server-authoritative).
	FSpaceArenaMissileLockTestAccess::SetMissileAmmo(Pawn, 5);
	for (int32 i = 0; i < 85; ++i)
	{
		FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.1f);
	}
	TestEqual(TEXT("Client does not locally regenerate missiles"), Pawn->GetMissileAmmo(), 5);

	// 3. Carriers mode: no local missile regen over 10+ seconds.
	FSpaceArenaMissileLockTestAccess::SetCarriersAssault(Pawn, true, 1);
	FSpaceArenaMissileLockTestAccess::SetMissileAmmo(Pawn, 4);
	for (int32 i = 0; i < 120; ++i)
	{
		FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.1f);
	}
	TestEqual(TEXT("Carriers mode does not regenerate missiles"), Pawn->GetMissileAmmo(), 4);

	// 4. Carriers resupply zone leaves server-authoritative ammo untouched locally and preserves missile cooldown.
	Pawn->SetActorLocation(SpaceArenaAssault::CarrierOriginCm(1) + FVector(-46500.0, -24400.0, -2700.0));
	FSpaceArenaMissileLockTestAccess::SetMissileAmmo(Pawn, 3);
	FSpaceArenaMissileLockTestAccess::SetTorpedoAmmo(Pawn, 2);
	FSpaceArenaMissileLockTestAccess::SetMissileCooldown(Pawn, 1.25f);
	FSpaceArenaMissileLockTestAccess::StepAssault(Pawn, 0.1f);
	TestEqual(TEXT("Resupply zone does not mutate missiles locally"), Pawn->GetMissileAmmo(), 3);
	TestEqual(TEXT("Resupply zone does not mutate torpedoes locally"), Pawn->GetTorpedoAmmo(), 2);
	TestTrue(TEXT("Resupply zone does not reset missile cooldown"),
		FMath::IsNearlyEqual(FSpaceArenaMissileLockTestAccess::GetMissileCooldown(Pawn), 1.25f, 1e-3f));

	// 5. Carriers wheel toggles secondary without changing throttle.
	Pawn->SetActorLocation(FVector::ZeroVector);
	FSpaceArenaMissileLockTestAccess::SetCameraPose(Pawn, true, FVector(40.0, 0.0, 42.0), FRotator::ZeroRotator, 86.0f);
	FSpaceArenaMissileLockTestAccess::SetMissileCooldown(Pawn, 0.0f);
	FSpaceArenaMissileLockTestAccess::SetCruiseThrottle(Pawn, 0.50f);
	FSpaceArenaMissileLockTestAccess::WheelInput(Pawn, true);
	TestEqual(TEXT("Carriers wheel toggles Missile -> Torpedo"),
		Pawn->GetSelectedSecondary(), ESecondary::Torpedo);
	TestTrue(TEXT("Carriers wheel does not change throttle"),
		FMath::IsNearlyEqual(FSpaceArenaMissileLockTestAccess::GetCruiseThrottle(Pawn), 0.50f, 1e-3f));

	// 6. Torpedo selected: forces wire target 0 even with fighter locked, and denies firing without capital lock.
	FSpaceArenaMissileLockTestAccess::SetLockedTarget(Pawn, FighterId);
	TestEqual(TEXT("Torpedo selection forces wire target 0"),
		FSpaceArenaMissileLockTestAccess::ResolveWireTarget(Pawn, true, false), 0);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Torpedo fire without capital lock shows denial message"),
		FSpaceArenaMissileLockTestAccess::GetDeniedMsg(Pawn), FString(TEXT("TORPEDO NEEDS CAPITAL TARGET")));

	// 7. Toggle back to Missile, acquire fighter lock, fire, and verify wire latch holds target AS-IS
	// even if the player scrolls to Torpedo or the target dies mid-latch window.
	FSpaceArenaMissileLockTestAccess::WheelInput(Pawn, false);
	TestEqual(TEXT("Carriers wheel toggles Torpedo -> Missile"),
		Pawn->GetSelectedSecondary(), ESecondary::Missile);
	FSpaceArenaMissileLockTestAccess::SetLockedTarget(Pawn, FighterId);
	for (int32 i = 0; i < 15; ++i)
	{
		FSpaceArenaMissileLockTestAccess::StepRack(Pawn, 0.1f);
	}
	TestTrue(TEXT("Acquired fighter lock in Carriers"), Pawn->IsMissileLocked());
	TestEqual(TEXT("Locked fighter wire target resolves to owner id"),
		FSpaceArenaMissileLockTestAccess::ResolveWireTarget(Pawn, true, false), static_cast<int32>(FighterOwnerId));

	const int32 AmmoBeforeFire = Pawn->GetMissileAmmo();
	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestTrue(TEXT("Carriers missile fire queues network input"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));
	TestEqual(TEXT("Carriers missile fire leaves server-authoritative ammo unchanged locally"), Pawn->GetMissileAmmo(), AmmoBeforeFire);
	TestTrue(TEXT("Carriers missile cooldown is server cooldown + 2 ticks"),
		FMath::IsNearlyEqual(FSpaceArenaMissileLockTestAccess::GetMissileCooldown(Pawn), GetCarriersMissileCooldownSec(), 1e-3f));

	// Zero server ammo gates firing.
	FSpaceArenaMissileLockTestAccess::SetMissileCooldown(Pawn, 0.0f);
	FSpaceArenaMissileLockTestAccess::SetMissileAmmo(Pawn, 0);
	FSpaceArenaMissileLockTestAccess::ClearQueuedInput(Pawn);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestFalse(TEXT("Zero server missile ammo blocks firing"), FSpaceArenaMissileLockTestAccess::IsMissileQueued(Pawn));

	// Mid-latch: toggle wheel to Torpedo AND mark fighter dead; latched wire target must remain FighterOwnerId.
	FSpaceArenaMissileLockTestAccess::WheelInput(Pawn, true);
	FSpaceArenaMissileLockTestAccess::SetTargetAlive(Pawn, FighterId, false);
	TestEqual(TEXT("Latched missile wire target stays intact after wheel toggle and target death"),
		FSpaceArenaMissileLockTestAccess::ResolveWireTarget(Pawn, true, true), static_cast<int32>(FighterOwnerId));
	// After latch expires, Torpedo selection resolves to 0.
	TestEqual(TEXT("After latch expires, Torpedo selection resolves to 0"),
		FSpaceArenaMissileLockTestAccess::ResolveWireTarget(Pawn, true, false), 0);

	// 8. Missile selected with no lock shows fighter lock denial message.
	FSpaceArenaMissileLockTestAccess::WheelInput(Pawn, false);
	FSpaceArenaMissileLockTestAccess::Fire(Pawn);
	TestEqual(TEXT("Missile fire without fighter lock shows denial message"),
		FSpaceArenaMissileLockTestAccess::GetDeniedMsg(Pawn), FString(TEXT("MISSILE NEEDS FIGHTER LOCK")));

	TestWorld->DestroyWorld(false);
	return true;
}

#endif
