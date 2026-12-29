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
	};

	enum class EHitFeedback : uint8
	{
		None,
		Shield,
		Hull,
		Subsystem,
		DeflectedShielded,
		DeflectedArmor,
	};

	constexpr int32 HullSurface = -1;
	constexpr float MatchSecs = 540.0f;
	constexpr int32 MaxTorpedoes = 2;
	constexpr float TorpedoCooldownSec = 12.0f;
	constexpr float TorpedoLockRangeCm = 70000.0f;
	constexpr float TorpedoLockCos = 0.80f;
	constexpr float CarriersMissileLockRangeCm = 32000.0f;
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

	inline bool IsSubsystem(int32 Kind) { return Kind >= ShieldGen && Kind <= Core; }
	inline bool IsStage1Kind(int32 Kind) { return Kind == ShieldGen || Kind == Turret; }
	inline bool MatchesTargetFilter(int32 Kind, ETargetFilter Filter)
	{
		switch (Filter)
		{
		case ETargetFilter::ShipsOnly: return !IsSubsystem(Kind);
		case ETargetFilter::SubsystemsOnly: return IsSubsystem(Kind);
		default: return true;
		}
	}

	// Matches rules-space/src/assault.rs AA flak envelope (480 m range, dorsal hemisphere)
	constexpr double FlakRangeCm = 48000.0;
	constexpr float FlakDamagePerSalvo = 6.0f;

	inline bool IsInFlakEnvelopeCm(const FVector& TurretPosCm, const FVector& TargetPosCm)
	{
		const FVector Delta = TargetPosCm - TurretPosCm;
		if (Delta.SizeSquared() > FlakRangeCm * FlakRangeCm)
		{
			return false;
		}
		return Delta.Z >= -12000.0;
	}

	inline bool IsLikelyFlakDamage(float UnexplainedDamage, int32 ThreateningTurretCount)
	{
		if (ThreateningTurretCount <= 0 || UnexplainedDamage <= 0.25f)
		{
			return false;
		}
		for (int32 N = 1; N <= ThreateningTurretCount; ++N)
		{
			if (FMath::Abs(UnexplainedDamage - FlakDamagePerSalvo * static_cast<float>(N)) <= 0.6f)
			{
				return true;
			}
		}
		return false;
	}

	// Mirrors rules_space::encode_aim_oct on the server-space direction; (0, 0) is never returned.
	SPACEARENA_API FVector2D EncodeAimOctahedral(const FVector& DirUe);
	SPACEARENA_API FRotator LaunchRotation(int32 Team);
	SPACEARENA_API float HitRadiusCm(int32 Kind);
	// Mirrors rules-space carriers::carrier_spawn(team, 0) and (Aurora only) is_in_hangar_zone.
	SPACEARENA_API bool IsInResupplyZone(int32 Team, const FVector& PosCm);
	SPACEARENA_API float MaxHp(int32 Kind);
	// The core is invulnerable (and cannot be missile-locked) while its team's Stage 1 stands.
	inline bool IsCoreGated(int32 Kind, bool bStage1Alive) { return Kind == Core && bStage1Alive; }
	// Torpedo, then bomber, then fighter; nearest first inside a class. Returns -1 when nothing qualifies.
	SPACEARENA_API int64 SelectHighestPriorityThreat(const TArray<FThreatCandidate>& Candidates, const FVector& LocalPosCm);
	// Kind is an entity kind, or HullSurface for a carrier hull.
	SPACEARENA_API EHitFeedback ClassifyHit(int32 Kind, bool bHasShield, bool bEnemyStage1Alive);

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
		bool bStage1Down,
		float TimeSec
	);
}
