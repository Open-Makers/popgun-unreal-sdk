#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PopgunClientComponent.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaVisuals.h"

namespace
{
	// FreeSpace 2 weapon & combat constants
	constexpr float LaserBaseSpeedCm = 95000.0f;       // 950 m/s
	constexpr float LaserLifetimeSec = 0.90f;
	constexpr float LaserFireIntervalSec = 0.14f;
	constexpr float LaserDefaultConvCm = 45000.0f;     // 450 m default convergence
	constexpr float LaserHitRadiusCm = 400.0f;         // 4.0 m hit sphere matching SpaceConfig::ship_radius
	constexpr float PlayerHitRadiusCm = 340.0f;
	constexpr float PlayerLaserDmg = 15.0f;
	constexpr float OverdriveLaserDmg = 22.5f;
	constexpr float ShieldRegenDelaySec = 2.0f;

	constexpr float TargetSensorRangeCm = 750000.0f;   // 7500 m full-arena target selection range
	constexpr float MissileSpeedCm = 42000.0f;         // 420 m/s
	constexpr float MissileLifetimeSec = 6.0f;
	constexpr float MissileLockTimeSec = 1.15f;
	constexpr float MissileLockRangeCm = 65000.0f;     // 650 m acquisition range
	constexpr float MissileSensorRangeCm = 180000.0f;  // 1800 m latched missile range
	constexpr float MissileLockCos = 0.9510565f;       // cos(18 deg)
	constexpr float MissileCooldownSec = 0.90f;
	constexpr float MissileRegenSec = 8.0f;
	constexpr float MissileDetonateCm = 900.0f;
	constexpr float MissileDamage = 80.0f;

	constexpr float BotFireConeCos = 0.9271838f;       // cos(22 deg)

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

	auto ComputeValidHostileLead = [&](const FRemoteShipState& Ship, float& OutDistCm, FVector& OutLeadPos, FVector& OutToLeadDir) -> bool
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
		if (OutDistCm < 300.0f || OutDistCm > 150000.0f)
		{
			return false;
		}
		OutLeadPos = ComputeTargetLeadPosition(EnemyPos, Ship.SnapVelocityCm);
		OutToLeadDir = SafeUnitDir(OutLeadPos - MuzzleOrigin, GimbalDir);
		return true;
	};

	// 1. Magnetic lead-snap against center-screen view ray (6.2 deg enter / 7.8 deg exit), gated by muzzle gimbal cone
	bool bSnapped = false;
	int64 SnapId = -1;
	FVector SnapLeadPos = FVector::ZeroVector;
	FVector SnapToLeadDir = GimbalDir;
	float BestSnapDot = -1.0f;

	auto TrySnapShip = [&](int64 Id, const FRemoteShipState& Ship, bool bRequireBest) -> bool
	{
		float DistCm = 0.0f;
		FVector LeadPos, ToLeadDir;
		if (!ComputeValidHostileLead(Ship, DistCm, LeadPos, ToLeadDir) || DistCm > 145000.0f)
		{
			return false;
		}
		if (FVector::DotProduct(ShipFwd, ToLeadDir) < MaxGimbalCos)
		{
			return false;
		}
		const float ThresholdCos = (bAimMagnetLatched && AimMagnetTargetId == Id) ? SnapExitCos : SnapEnterCos;
		const FVector ViewToLeadDir = SafeUnitDir(LeadPos - ViewOrigin, ViewDir);
		const float ViewDot = FVector::DotProduct(ViewDir, ViewToLeadDir);
		if (ViewDot < ThresholdCos)
		{
			return false;
		}
		if (!bRequireBest || ViewDot > BestSnapDot)
		{
			bSnapped = true;
			SnapId = Id;
			SnapLeadPos = LeadPos;
			SnapToLeadDir = ToLeadDir;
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
		const float LeadDistCm = FVector::Dist(MuzzleOrigin, SnapLeadPos);
		const float AimRangeCm = FMath::Clamp(LeadDistCm, 3000.0f, 150000.0f);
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
		return MuzzleOrigin + ClampToGimbalCone(SnapToLeadDir) * LeadDistCm;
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
		FVector LeadPos, ToLeadDir;
		if (!ComputeValidHostileLead(Entry.Value, DistCm, LeadPos, ToLeadDir))
		{
			continue;
		}
		if (FVector::DotProduct(ShipFwd, ToLeadDir) < MaxGimbalCos)
		{
			continue;
		}
		const FVector ViewToLeadDir = SafeUnitDir(LeadPos - ViewOrigin, ViewDir);
		const float ViewDot = FVector::DotProduct(ViewDir, ViewToLeadDir);
		if (ViewDot >= BestRangeDot)
		{
			BestRangeDot = ViewDot;
			AimRangeCm = FMath::Clamp(FVector::Dist(MuzzleOrigin, LeadPos), 3000.0f, 150000.0f);
			bFoundConeHostile = true;
		}
	}

	if (!bFoundConeHostile && LockedTargetId >= 0)
	{
		if (const FRemoteShipState* LockedState = RemoteShips.Find(LockedTargetId))
		{
			float DistCm = 0.0f;
			FVector LeadPos, ToLeadDir;
			if (ComputeValidHostileLead(*LockedState, DistCm, LeadPos, ToLeadDir)
				&& FVector::DotProduct(ShipFwd, ToLeadDir) > 0.25f)
			{
				AimRangeCm = FMath::Clamp(FVector::Dist(MuzzleOrigin, LeadPos), 3000.0f, 150000.0f);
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

	// Soft target acquisition when firing with no live locked target
	const FRemoteShipState* ExistingLock = (LockedTargetId >= 0) ? RemoteShips.Find(LockedTargetId) : nullptr;
	if (!ExistingLock || ExistingLock->bIsFriendly || !ExistingLock->bClientAlive || !ExistingLock->Actor.IsValid())
	{
		const float AcquireCos = FMath::Cos(FMath::DegreesToRadians(18.0f));
		int64 BestId = -1;
		float BestDot = AcquireCos;
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (Entry.Value.bIsFriendly || !Entry.Value.bClientAlive || !Entry.Value.Actor.IsValid())
			{
				continue;
			}
			const FVector EnemyPos = Entry.Value.Actor->GetActorLocation();
			if (EnemyPos.ContainsNaN())
			{
				continue;
			}
			const FVector ToEnemy = EnemyPos - PawnPos;
			const float DistCm = ToEnemy.Size();
			if (DistCm < 300.0f || DistCm > TargetSensorRangeCm)
			{
				continue;
			}
			const float Dot = FVector::DotProduct(GimbalDir, ToEnemy / DistCm);
			if (Dot > BestDot)
			{
				BestDot = Dot;
				BestId = Entry.Key;
			}
		}
		if (BestId >= 0)
		{
			ResetMissileLock(BestId);
		}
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
		if (GameMode && GameMode->RaycastObstacle(PrevPos, NextPos, ObstacleHit) && !ObstacleHit.ContainsNaN())
		{
			NextPos = ObstacleHit;
			bHit = true;
			SpawnHitSparks(ObstacleHit, Bolt.Color, 4);
		}

		if (!bHit)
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

void ASpaceArenaPawn::DamageLocalPlayer(float Damage, const FVector& HitPosCm, bool bIsServerReconcile)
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
		CameraShake = FMath::Max(CameraShake, 0.55f);
		SpawnHitSparks(SafeHitPos, FLinearColor(1.0f, 0.56f, 0.16f), 5);
		if (Audio)
		{
			Audio->PlayHullHit(World);
		}
	}
	else if (bShieldHit)
	{
		ShieldFlashAlpha = 1.0f;
		SpawnHitSparks(SafeHitPos, FLinearColor(0.22f, 0.82f, 1.0f), 5);
		if (Audio)
		{
			Audio->PlayShieldHit(World);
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
	RespawnTimer = 3.5f;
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
		if (!Bot.bIsBot || Bot.bIsFriendly || !Bot.bClientAlive || !Bot.Actor.IsValid())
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

void ASpaceArenaPawn::ResetMissileLock(int64 NewTargetId)
{
	LockedTargetId = NewTargetId;
	if (NewTargetId < 0)
	{
		bMatchTargetSpeed = false;
	}
	MissileLockProgress = 0.0f;
	bLockAcquiredPlayed = false;
	LockBeepTimer = 0.0f;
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
		if (!bShouldClear && bHasLocalPosition && !LocalPos.ContainsNaN())
		{
			const FVector TargetPos = TargetState->Actor->GetActorLocation();
			if (!TargetPos.ContainsNaN() && FVector::Dist(LocalPos, TargetPos) > TargetSensorRangeCm)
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
	if (LockedTargetId < 0 && !bLocalDead && bHasLocalPosition && !LocalPos.ContainsNaN())
	{
		int64 BestFrontId = -1;
		float BestFrontScore = -FLT_MAX;
		int64 BestFallbackId = -1;
		float BestFallbackDist = FLT_MAX;
		for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
		{
			if (!Entry.Value.bClientAlive || Entry.Value.bIsFriendly || !Entry.Value.Actor.IsValid())
			{
				continue;
			}
			const FVector EnemyPos = Entry.Value.Actor->GetActorLocation();
			if (EnemyPos.ContainsNaN())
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

	UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;

	if (bLocalDead || !bHasLocalPosition || !TargetState || !TargetState->bClientAlive || !TargetState->Actor.IsValid())
	{
		return;
	}

	const FVector TargetPos = TargetState->Actor->GetActorLocation();
	const bool bValidPositions = !LocalPos.ContainsNaN() && !TargetPos.ContainsNaN();
	const FVector ToTarget = bValidPositions ? (TargetPos - LocalPos) : FVector::ZeroVector;
	const float Dist = bValidPositions ? ToTarget.Size() : FLT_MAX;

	// Case A: Already locked — LATCH IT within MissileSensorRangeCm; decay lock (without dropping target) beyond it
	if (MissileLockProgress >= 1.0f)
	{
		if (bValidPositions && Dist <= MissileSensorRangeCm)
		{
			MissileLockProgress = 1.0f;
			if (!bLockAcquiredPlayed)
			{
				bLockAcquiredPlayed = true;
				if (Audio)
				{
					Audio->PlayLockAcquired(World);
				}
			}
			LockBeepTimer = 0.0f;
		}
		else
		{
			MissileLockProgress = FMath::Max(0.0f, MissileLockProgress - 0.85f * DeltaSeconds);
			bLockAcquiredPlayed = false;
			LockBeepTimer = 0.0f;
		}
		return;
	}

	// Case B: Still acquiring — requires target in center aiming cone, within acquisition range, and LOS
	bool bInAcquireCone = false;
	if (bValidPositions && Dist > 400.0f && Dist <= MissileLockRangeCm)
	{
		const FVector DirToTarget = ToTarget / Dist;
		const float Dot = FMath::Max(FVector::DotProduct(ShipFwd, DirToTarget), FVector::DotProduct(GimbalDir, DirToTarget));
		if (Dot >= MissileLockCos)
		{
			FVector DummyHit = FVector::ZeroVector;
			const bool bBlocked = GameMode && GameMode->RaycastObstacle(LocalPos, TargetPos, DummyHit);
			bInAcquireCone = !bBlocked;
		}
	}

	if (bInAcquireCone)
	{
		const float PrevProgress = MissileLockProgress;
		MissileLockProgress = FMath::Min(1.0f, MissileLockProgress + DeltaSeconds / MissileLockTimeSec);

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
		MissileLockProgress = FMath::Max(0.0f, MissileLockProgress - 0.85f * DeltaSeconds);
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

	if (MissileCooldown > 0.0f || MissileLockProgress < 1.0f || LockedTargetId < 0)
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

	EnsureCombatMaterials();

	MissileAmmo = FMath::Max(0, MissileAmmo - 1);
	MissileCooldown = MissileCooldownSec;
	bMissileQueuedThisTick = true;

	const FVector Fwd = SafeUnitDir(ShipQuat.GetForwardVector());
	const FVector Up = SafeUnitDir(ShipQuat.GetUpVector(), FVector::UpVector);
	const FVector SpawnPos = GetActorLocation() + Fwd * 160.0f - Up * 35.0f;
	if (SpawnPos.ContainsNaN())
	{
		return;
	}

	// Off-boresight gimbal launch: blend 35% toward latched target when forward hemisphere Dot > 0.15
	FVector LaunchDir = Fwd;
	if (const FRemoteShipState* Target = RemoteShips.Find(LockedTargetId))
	{
		if (Target->bClientAlive && Target->Actor.IsValid())
		{
			const FVector TargetPos = Target->Actor->GetActorLocation();
			if (!TargetPos.ContainsNaN())
			{
				const FVector ToTargetDir = SafeUnitDir(TargetPos - SpawnPos, Fwd);
				if (FVector::DotProduct(Fwd, ToTargetDir) > 0.15f)
				{
					LaunchDir = SafeUnitDir(FMath::Lerp(Fwd, ToTargetDir, 0.35f), Fwd);
				}
			}
		}
	}

	const FVector InitVel = LaunchDir * MissileSpeedCm;
	const FQuat DirQuat = (FRotationMatrix::MakeFromX(LaunchDir).ToQuat() * FQuat(FRotator(-90.0f, 0.0f, 0.0f))).GetNormalized();
	if (DirQuat.ContainsNaN())
	{
		return;
	}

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
						const float TimeToGo = Dist / MissileSpeedCm;
						const FVector InterceptPos = TargetPos + Target->SnapVelocityCm * FMath::Clamp(TimeToGo, 0.0f, 1.2f);
						const FVector CurrentDir = SafeUnitDir(Missile.VelocityCm);
						const FVector DesiredDir = SafeUnitDir(InterceptPos - Missile.PositionCm, CurrentDir);
						const FVector SteeredDir = SafeUnitDir(
							FMath::VInterpNormalRotationTo(CurrentDir, DesiredDir, DeltaSeconds, 320.0f),
							CurrentDir
						);
						Missile.VelocityCm = SteeredDir * MissileSpeedCm;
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
					DamageRemoteShip(Entry.Key, Entry.Value, MissileDamage, Closest, true);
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
