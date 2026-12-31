#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class USceneComponent;
class UStaticMeshComponent;
class UWorld;

// Client-side rules for the carriers Assault mode (entity kinds mirror rules-space KIND_*).
namespace SpaceArenaAssault
{
	enum EKind : int32
	{
		Fighter = 0,
		Bomber = 1,
		ShieldGen = 2,
		Turret = 3,
		Core = 4,
		Torpedo = 5,
		Engine = 6,
		Plasma = 7,
	};

	enum class EHitFeedback : uint8
	{
		None,
		Shield,
		Hull,
		Subsystem,
		DeflectedArmor,
	};

	constexpr int32 HullSurface = -1;
	constexpr float MatchSecs = 540.0f;
	constexpr int32 MaxTorpedoes = 6;
	constexpr float TorpedoCooldownSec = 4.0f;
	constexpr float TorpedoLockRangeCm = 90000.0f;
	constexpr float TorpedoLockCos = 0.80f;
	constexpr float CarriersMissileLockRangeCm = 70000.0f;
	constexpr float ResupplyRangeCm = 18000.0f;
	constexpr float TorpedoAimLatchSec = 0.12f;
	// 6.0 m laser hit radius vs fighters/bombers in carriers mode (matches server assault::laser_hit_radius).
	constexpr float CarriersShipLaserHitRadiusCm = 600.0f;

	struct FFs2SeekerTriangle
	{
		bool bVisible = false;
		bool bLocked = false;
		FVector2D Center = FVector2D::ZeroVector;
		float RadiusPx = 0.0f;
		float AngleRad = -HALF_PI;
		FVector2D Vertices[3] = { FVector2D::ZeroVector, FVector2D::ZeroVector, FVector2D::ZeroVector };
		FVector2D TickStarts[3] = { FVector2D::ZeroVector, FVector2D::ZeroVector, FVector2D::ZeroVector };
		FVector2D TickEnds[3] = { FVector2D::ZeroVector, FVector2D::ZeroVector, FVector2D::ZeroVector };
	};

	SPACEARENA_API FFs2SeekerTriangle ComputeFs2SeekerTriangle(
		const FVector2D& OriginScreen,
		const FVector2D& TargetScreen,
		float LockProgress,
		bool bLocked,
		float TimeSec,
		float Scale
	);

	struct FThreatCandidate
	{
		int64 Id = 0;
		int32 Kind = Fighter;
		bool bFriendly = false;
		bool bAlive = true;
		FVector PosCm = FVector::ZeroVector;
	};

	struct FTurretAnimState
	{
		float DoorOpen = 0.0f;
		float ElevatorRise = 0.0f;
		float YawDeg = 0.0f;
		float PitchDeg = 0.0f;
		float TimeSinceTargetSec = 100.0f;
		float HeatFlash = 0.0f;
	};

	struct FObjectiveVisual
	{
		TWeakObjectPtr<AActor> OwnerActor;
		TArray<TWeakObjectPtr<UStaticMeshComponent>> Body;
		TArray<TStrongObjectPtr<UMaterialInterface>> OriginalBodyMaterials;
		TStrongObjectPtr<UMaterialInstanceDynamic> WreckMat;
		TWeakObjectPtr<UStaticMeshComponent> Shutter;
		TWeakObjectPtr<UStaticMeshComponent> Reactor;
		TWeakObjectPtr<UMaterialInstanceDynamic> ReactorMat;

		// Shield generator animated/damageable parts
		TWeakObjectPtr<UStaticMeshComponent> ShieldMainHousing;
		TWeakObjectPtr<UStaticMeshComponent> ShieldUpperPlate;
		TWeakObjectPtr<UStaticMeshComponent> ShieldMasts[3];
		float PhaseOffsetSec = 0.0f;
		uint32 VisualSeed = 0;

		// Retractable rail pod (PD-02) pivots, parts, MIDs and state
		TWeakObjectPtr<USceneComponent> TurretElevatorPivot;
		TWeakObjectPtr<USceneComponent> TurretYawPivot;
		TWeakObjectPtr<USceneComponent> TurretPitchPivot;
		TWeakObjectPtr<UStaticMeshComponent> TurretDoorPos;
		TWeakObjectPtr<UStaticMeshComponent> TurretDoorNeg;
		TWeakObjectPtr<UStaticMeshComponent> TurretSideArmourPos;
		TWeakObjectPtr<UStaticMeshComponent> TurretSideArmourNeg;
		TWeakObjectPtr<UStaticMeshComponent> TurretRoofFairing;
		TWeakObjectPtr<UStaticMeshComponent> TurretSensorEye;
		TWeakObjectPtr<UStaticMeshComponent> TurretAccelChannel;
		TWeakObjectPtr<USceneComponent> TurretMuzzleFlash;
		TWeakObjectPtr<UMaterialInstanceDynamic> TurretHatchMat;
		TWeakObjectPtr<UMaterialInstanceDynamic> TurretSensorMat;
		TWeakObjectPtr<UMaterialInstanceDynamic> TurretChannelMat;
		TWeakObjectPtr<UMaterialInstanceDynamic> TurretMuzzleFlashMat;
		FLinearColor TeamIndicatorColor = FLinearColor::White;
		FTurretAnimState TurretState;
		float LastTargetSec = -100.0f;
		float LastShotSec = -100.0f;
		FVector LastShotDirWorld = FVector::ZeroVector;
		int64 OwnerId = 0;
		int64 StickyTargetId = -1;
		float NextTargetQuerySec = -100.0f;
		FVector MountNormalUe = FVector::UpVector;

		bool bWreck = false;
	};

	enum class ETargetFilter : uint8
	{
		All,
		ShipsOnly,
		SubsystemsOnly,
	};

	inline bool IsOuterSubsystem(int32 Kind)
	{
		return Kind == ShieldGen || Kind == Turret || Kind == Engine;
	}
	inline bool IsSubsystem(int32 Kind)
	{
		return IsOuterSubsystem(Kind) || Kind == Core;
	}
	inline bool IsProjectile(EKind K)
	{
		return K == Plasma;
	}
	inline bool IsProjectile(int32 Kind)
	{
		return Kind == Plasma;
	}
	inline bool MatchesTargetFilter(int32 Kind, ETargetFilter Filter)
	{
		if (IsProjectile(Kind))
		{
			return false;
		}
		switch (Filter)
		{
		case ETargetFilter::ShipsOnly: return !IsSubsystem(Kind);
		case ETargetFilter::SubsystemsOnly: return IsSubsystem(Kind);
		default: return true;
		}
	}

	// Matches rules-space/src/assault.rs plasma flak engagement range (960 m).
	constexpr double FlakRangeCm = 96000.0;

	// Carrier origin in UE cm (Aurora team 1, Bastion team 2).
	inline FVector CarrierOriginCm(int32 Team)
	{
		return (Team == 1) ? FVector(-355500.0, -20000.0, -162000.0) : FVector(372500.0, 36000.0, 165000.0);
	}

	// Carrier origin Z in UE cm (Aurora team 1 = -162000 cm, Bastion team 2 = +165000 cm).
	inline double CarrierOriginZCm(int32 Team)
	{
		return CarrierOriginCm(Team).Z;
	}

	// Carrier world yaw in degrees (Aurora team 1 = 0 deg, Bastion team 2 = -72 deg).
	inline double CarrierYawDeg(int32 Team)
	{
		return (Team == 2) ? -72.0 : 0.0;
	}

	// Horizontal outward normal for a flank-mounted ShieldGen derived from which side of the
	// carrier's long axis PosCm sits on.
	inline FVector ShieldGenOutwardNormal(int32 Team, const FVector& PosCm)
	{
		const FVector CarrierRight = FRotator(0.0, CarrierYawDeg(Team), 0.0).RotateVector(FVector::RightVector);
		const double Lateral = FVector::DotProduct(PosCm - CarrierOriginCm(Team), CarrierRight);
		return (Lateral >= 0.0) ? CarrierRight : -CarrierRight;
	}

	inline bool IsVentralTurret(int32 Kind, int32 Team, double PosZCm)
	{
		return Kind == Turret && PosZCm < CarrierOriginZCm(Team);
	}

	inline FVector TurretOutwardNormal(int32 Team, double PosZCm)
	{
		return (PosZCm < CarrierOriginZCm(Team)) ? -FVector::UpVector : FVector::UpVector;
	}

	// Queries popgun_space_subsystem_mount_normal when available, falling back to heuristic normals.
	SPACEARENA_API FVector SubsystemMountNormalUe(int32 Kind, int32 Team, const FVector& PosCm);

	// Mirrors rules_space::encode_aim_oct on the server-space direction; (0, 0) is never returned.
	SPACEARENA_API FVector2D EncodeAimOctahedral(const FVector& DirUe);
	// Converts FPopgunEntity.Rotation for server-slewed turrets and plasma bolts into a UE world unit direction.
	SPACEARENA_API FVector TurretAimDirFromEntityRotation(const FRotator& EntityRotation);
	// Computes world muzzle position matching server PD geometry (pivot = anchor + normal*7 m, muzzle = pivot + aim*20 m).
	SPACEARENA_API FVector TurretMuzzleCm(const FVector& AnchorCm, const FVector& MountNormalUe, const FVector& AimDirUe);
	SPACEARENA_API FRotator LaunchRotation(int32 Team);
	SPACEARENA_API float HitRadiusCm(int32 Kind);
	inline float CarriersLaserHitRadiusCm(int32 Kind)
	{
		return (Kind == Fighter || Kind == Bomber) ? CarriersShipLaserHitRadiusCm : HitRadiusCm(Kind);
	}
	// Mirrors rules-space carriers::carrier_spawn(team, 0) and (Aurora only) is_in_hangar_zone.
	SPACEARENA_API bool IsInResupplyZone(int32 Team, const FVector& PosCm);
	SPACEARENA_API float MaxHp(int32 Kind);
	// Torpedo, then bomber, then fighter; nearest first inside a class. Returns -1 when nothing qualifies.
	SPACEARENA_API int64 SelectHighestPriorityThreat(const TArray<FThreatCandidate>& Candidates, const FVector& LocalPosCm);
	// Kind is an entity kind, or HullSurface for a carrier hull.
	SPACEARENA_API EHitFeedback ClassifyHit(int32 Kind, bool bHasShield);

	// Pure turret deploy/retract/slew state machine (unit-testable without components).
	SPACEARENA_API void StepTurretState(
		FTurretAnimState& State,
		float Dt,
		bool bHasTarget,
		float DesiredYawDeg,
		float DesiredPitchDeg,
		float HpFraction,
		bool bAlive
	);

	SPACEARENA_API AActor* SpawnObjectiveActor(
		UWorld* World,
		int32 Kind,
		bool bFriendly,
		int32 Team,
		int64 EntityId,
		const FVector& PosCm,
		FObjectiveVisual& OutVisual
	);
	// Updates procedural subsystem visuals; Dt is required so animations advance deterministically.
	// EngagedAimDirUe: non-null unit UE world direction when the server reports an engaged turret.
	SPACEARENA_API void UpdateObjectiveVisual(
		FObjectiveVisual& Visual,
		int32 Kind,
		float HpFraction,
		bool bAlive,
		float TimeSec,
		float Dt,
		const FVector* EngagedAimDirUe = nullptr
	);
	// Notifies a turret visual that its server entity emitted a plasma bolt along BoltDirWorld.
	SPACEARENA_API void NotifyObjectiveShot(
		FObjectiveVisual& Visual,
		const FVector& BoltDirWorld,
		float TimeSec
	);
}
