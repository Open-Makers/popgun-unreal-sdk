#pragma once

#include "CoreMinimal.h"

class AActor;
class UMaterialInstanceDynamic;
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
	constexpr float TorpedoLockRangeCm = 70000.0f;
	constexpr float TorpedoLockCos = 0.80f;
	constexpr float CarriersMissileLockRangeCm = 70000.0f;
	constexpr float ResupplyRangeCm = 18000.0f;
	constexpr float TorpedoAimLatchSec = 0.12f;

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

	struct FObjectiveVisual
	{
		TArray<TWeakObjectPtr<UStaticMeshComponent>> Body;
		TWeakObjectPtr<UStaticMeshComponent> Shutter;
		TWeakObjectPtr<UStaticMeshComponent> Reactor;
		TWeakObjectPtr<UStaticMeshComponent> Fire;
		TWeakObjectPtr<UMaterialInstanceDynamic> ReactorMat;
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

	// Carrier origin Z in UE cm (Aurora team 1 = -91500 cm, Bastion team 2 = +94500 cm).
	inline double CarrierOriginZCm(int32 Team)
	{
		return (Team == 1) ? -91500.0 : 94500.0;
	}

	inline bool IsVentralTurret(int32 Kind, int32 Team, double PosZCm)
	{
		return Kind == Turret && PosZCm < CarrierOriginZCm(Team);
	}

	inline FVector TurretOutwardNormal(int32 Team, double PosZCm)
	{
		return (PosZCm < CarrierOriginZCm(Team)) ? -FVector::UpVector : FVector::UpVector;
	}

	// Mirrors rules_space::encode_aim_oct on the server-space direction; (0, 0) is never returned.
	SPACEARENA_API FVector2D EncodeAimOctahedral(const FVector& DirUe);
	SPACEARENA_API FRotator LaunchRotation(int32 Team);
	SPACEARENA_API float HitRadiusCm(int32 Kind);
	// Mirrors rules-space carriers::carrier_spawn(team, 0) and (Aurora only) is_in_hangar_zone.
	SPACEARENA_API bool IsInResupplyZone(int32 Team, const FVector& PosCm);
	SPACEARENA_API float MaxHp(int32 Kind);
	// Torpedo, then bomber, then fighter; nearest first inside a class. Returns -1 when nothing qualifies.
	SPACEARENA_API int64 SelectHighestPriorityThreat(const TArray<FThreatCandidate>& Candidates, const FVector& LocalPosCm);
	// Kind is an entity kind, or HullSurface for a carrier hull.
	SPACEARENA_API EHitFeedback ClassifyHit(int32 Kind, bool bHasShield);

	SPACEARENA_API AActor* SpawnObjectiveActor(
		UWorld* World,
		int32 Kind,
		bool bFriendly,
		const FVector& PosCm,
		FObjectiveVisual& OutVisual
	);
	// Damage stages: sparks below 66%, fire glow below 33%, dark wreck once dead.
	SPACEARENA_API void UpdateObjectiveVisual(
		FObjectiveVisual& Visual,
		int32 Kind,
		float HpFraction,
		bool bAlive,
		float TimeSec
	);
}
