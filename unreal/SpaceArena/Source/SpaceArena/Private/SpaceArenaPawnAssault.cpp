#include "SpaceArenaPawn.h"
#include "Camera/CameraComponent.h"
#include "Engine/World.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"

// Carrier Assault client logic: battle state, torpedo rack, target priority and hit feedback.

namespace
{
	constexpr float RoundResetSecs = 8.0f;
	constexpr float ShieldsDownBannerSecs = 3.0f;
	constexpr int32 ExpectedShieldGensPerHull = 2;
	constexpr int32 ExpectedTurretsPerHull = 12;
	constexpr int32 ExpectedEnginesPerHull = 4;
	constexpr int32 ExpectedOuterPerHull = ExpectedShieldGensPerHull + ExpectedTurretsPerHull + ExpectedEnginesPerHull;

	int32 TeamIndex(int32 Team) { return FMath::Clamp(Team, 0, 2); }

	// Distance along the segment at which it first enters the sphere, or false when it misses.
	bool SegmentSphereEntry(const FVector& Start, const FVector& End, const FVector& Center, float Radius, float& OutT)
	{
		const FVector Seg = End - Start;
		const float Len = Seg.Size();
		if (Len < KINDA_SMALL_NUMBER)
		{
			return false;
		}
		const FVector Dir = Seg / Len;
		const FVector ToCenter = Center - Start;
		const float Along = FVector::DotProduct(ToCenter, Dir);
		const float PerpSq = ToCenter.SizeSquared() - Along * Along;
		const float RadiusSq = Radius * Radius;
		if (PerpSq > RadiusSq)
		{
			return false;
		}
		const float Entry = Along - FMath::Sqrt(RadiusSq - PerpSq);
		if (Entry > Len || Along < -Radius)
		{
			return false;
		}
		OutT = FMath::Max(Entry, 0.0f);
		return true;
	}
}

bool ASpaceArenaPawn::IsCarriersAssault() const
{
	const UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	return GameMode && GameMode->IsCarriersLayout();
}

bool ASpaceArenaPawn::AreCarrierShieldsUp(uint8 Team) const
{
	return (Team == 1 || Team == 2) ? Assault.bShieldGenAlive[Team] : false;
}

bool ASpaceArenaPawn::IsCarrierCoreUnlocked(uint8 Team) const
{
	return (Team == 1 || Team == 2) ? Assault.bCoreUnlocked[Team] : false;
}

bool ASpaceArenaPawn::IsSubsystemImmune(int32 EntityKind, uint8 Team) const
{
	if (EntityKind == SpaceArenaAssault::Core)
	{
		return !IsCarrierCoreUnlocked(Team);
	}
	if (EntityKind == SpaceArenaAssault::Turret || EntityKind == SpaceArenaAssault::Engine)
	{
		return AreCarrierShieldsUp(Team);
	}
	return false;
}

bool ASpaceArenaPawn::IsHostileTargetSelectable(const FRemoteShipState& State) const
{
	if (!State.bClientAlive || State.bIsFriendly || !State.Actor.IsValid() || SpaceArenaAssault::IsProjectile(State.EntityKind))
	{
		return false;
	}
	if (SpaceArenaAssault::IsSubsystem(State.EntityKind) && State.ClientHp <= 0.0f)
	{
		return false;
	}
	if (State.EntityKind == SpaceArenaAssault::Core)
	{
		return State.Team > 0 && IsCarrierCoreUnlocked(static_cast<uint8>(State.Team));
	}
	return true;
}

void ASpaceArenaPawn::GatherAssaultMarkers(TArray<FDisplayedRemoteShip>& OutMarkers) const
{
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		const bool bSubsystem = SpaceArenaAssault::IsSubsystem(State.EntityKind);
		const bool bWantedKind = bSubsystem
			|| State.EntityKind == SpaceArenaAssault::Bomber
			|| State.EntityKind == SpaceArenaAssault::Torpedo;
		FDisplayedRemoteShip Marker;
		if (bWantedKind && (bSubsystem || State.bClientAlive) && State.Actor.IsValid() && TryGetDisplayedRemoteShip(Entry.Key, Marker))
		{
			OutMarkers.Add(Marker);
		}
	}
}

void ASpaceArenaPawn::GatherCarrierSubsystems(int32 Team, TArray<FDisplayedRemoteShip>& OutSubsystems) const
{
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		if (State.Team == Team && SpaceArenaAssault::IsSubsystem(State.EntityKind))
		{
			FDisplayedRemoteShip Sub;
			if (TryGetDisplayedRemoteShip(Entry.Key, Sub))
			{
				OutSubsystems.Add(Sub);
			}
		}
	}
	OutSubsystems.Sort([](const FDisplayedRemoteShip& A, const FDisplayedRemoteShip& B)
	{
		return A.EntityId < B.EntityId;
	});
}

bool ASpaceArenaPawn::IsNearResupply() const
{
	if (LocalTeam <= 0 || bLocalDead || !bHasLocalPosition)
	{
		return false;
	}
	return SpaceArenaAssault::IsInResupplyZone(LocalTeam, GetActorLocation());
}

void ASpaceArenaPawn::ApplyLaunchFacing()
{
	LatchedTorpedoAimTimerSec = 0.0f;
	if (LocalTeam == 0)
	{
		bPendingLaunchFacing = true;
		return;
	}
	ShipQuat = SpaceArenaAssault::LaunchRotation(LocalTeam).Quaternion();
	bPendingLaunchFacing = false;
}

void ASpaceArenaPawn::ShowMissileDenied(const TCHAR* Text)
{
	MissileWarningText = Text;
	MissileWarningTimer = 1.2f;
	UWorld* World = GetWorld();
	if (USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr)
	{
		Audio->PlayLockDenied(World);
	}
}

void ASpaceArenaPawn::RegisterHitFeedback(SpaceArenaAssault::EHitFeedback Kind, const TCHAR* Label)
{
	HitFeedbackKind = Kind;
	HitFeedbackLabel = Label;
	HitFeedbackAlpha = 1.0f;
	if (Kind != SpaceArenaAssault::EHitFeedback::DeflectedArmor)
	{
		HitmarkerAlpha = 1.0f;
	}
}

void ASpaceArenaPawn::StartCarrierDeathSequence(int32 Team, const FVector& CoreCm)
{
	FCarrierDeathSequence Sequence;
	Sequence.CoreCm = CoreCm;
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		if (State.Team == Team && SpaceArenaAssault::IsOuterSubsystem(State.EntityKind) && State.Actor.IsValid())
		{
			Sequence.BlastPointsCm.Add(State.Actor->GetActorLocation());
		}
	}
	CarrierDeath = MoveTemp(Sequence);
}

// Secondary blasts race across the hull with a quickening rhythm, then the reactor goes up in one huge flash.
void ASpaceArenaPawn::StepCarrierDeathSequence(float DeltaSeconds)
{
	if (!CarrierDeath.IsSet())
	{
		return;
	}
	constexpr float FinalBlastSec = 3.6f;
	constexpr float SequenceEndSec = FinalBlastSec + 3.0f;
	FCarrierDeathSequence& Sequence = CarrierDeath.GetValue();
	Sequence.ElapsedSec += DeltaSeconds;
	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	auto ShakeFrom = [this](const FVector& BlastCm, float Strength)
	{
		const float Falloff = FMath::Clamp(1.0f - FVector::Dist(GetActorLocation(), BlastCm) / 400000.0f, 0.2f, 1.0f);
		CameraShake = FMath::Min(1.0f, CameraShake + Strength * Falloff);
	};

	while (Sequence.NextBlastSec < FinalBlastSec && Sequence.ElapsedSec >= Sequence.NextBlastSec)
	{
		const FVector Base = Sequence.BlastPointsCm.Num() > 0
			? Sequence.BlastPointsCm[FMath::RandHelper(Sequence.BlastPointsCm.Num())]
			: Sequence.CoreCm;
		const FVector BlastCm = Base + FMath::VRand() * FMath::FRandRange(0.0f, 4000.0f);
		SpawnExplosionVfx(BlastCm, FLinearColor(1.0f, 0.5f, 0.15f), FMath::FRandRange(6.0f, 10.0f));
		if (Audio)
		{
			Audio->PlayExplosion3D(World, BlastCm, false);
		}
		ShakeFrom(BlastCm, 0.2f);
		Sequence.NextBlastSec += FMath::Lerp(0.45f, 0.12f, Sequence.NextBlastSec / FinalBlastSec);
	}

	if (!Sequence.bFinalBlastDone && Sequence.ElapsedSec >= FinalBlastSec)
	{
		Sequence.bFinalBlastDone = true;
		SpawnExplosionVfx(Sequence.CoreCm, FLinearColor(1.0f, 0.4f, 0.1f), 22.0f);
		SpawnExplosionVfx(Sequence.CoreCm, FLinearColor(1.0f, 0.85f, 0.55f), 36.0f);
		if (Audio)
		{
			// 2D so the reactor blast is heard across the whole battlefield.
			Audio->PlayExplosion3D(World, Sequence.CoreCm, true);
		}
		ShakeFrom(Sequence.CoreCm, 1.0f);
	}

	if (Sequence.ElapsedSec >= SequenceEndSec)
	{
		CarrierDeath.Reset();
	}
}

void ASpaceArenaPawn::CyclePriorityThreat()
{
	TArray<SpaceArenaAssault::FThreatCandidate> Candidates;
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		if (State.Actor.IsValid())
		{
			SpaceArenaAssault::FThreatCandidate Candidate;
			Candidate.Id = Entry.Key;
			Candidate.Kind = State.EntityKind;
			Candidate.bFriendly = State.bIsFriendly;
			Candidate.bAlive = State.bClientAlive;
			Candidate.PosCm = State.Actor->GetActorLocation();
			Candidates.Add(Candidate);
		}
	}

	UWorld* World = GetWorld();
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const int64 ThreatId = SpaceArenaAssault::SelectHighestPriorityThreat(Candidates, GetActorLocation());
	if (ThreatId < 0)
	{
		if (Audio)
		{
			Audio->PlayLockDenied(World);
		}
		return;
	}
	ResetMissileLock(ThreatId);
	bManualTargetPinned = true;
	if (Audio)
	{
		Audio->PlayLockBeep(World, 1.0f);
	}
}

void ASpaceArenaPawn::UpdateAssaultState(const TArray<FPopgunEntity>& Entities, float DeltaSeconds)
{
	const FCarrierAssaultHud Prev = Assault;
	FCarrierAssaultHud Next = Prev;
	int32 ShieldGenSeen[3] = {};
	int32 ShieldGenAlive[3] = {};
	int32 EngineSeen[3] = {};
	int32 EngineAlive[3] = {};
	for (int32 Team = 0; Team < 3; ++Team)
	{
		Next.bShieldGenAlive[Team] = true;
		Next.bShieldGenSeen[Team] = false;
		Next.ShieldGenAlive[Team] = ExpectedShieldGensPerHull;
		Next.TurretAlive[Team] = 0;
		Next.TurretTotal[Team] = 0;
		Next.EngineAlive[Team] = ExpectedEnginesPerHull;
		Next.OuterAlive[Team] = ExpectedOuterPerHull;
		Next.bCoreUnlocked[Team] = false;
		Next.CoreHp[Team] = 0.0f;
		Next.bCoreSeen[Team] = false;
		Next.bCoreAlive[Team] = false;
	}

	for (const FPopgunEntity& Entity : Entities)
	{
		const int32 Team = TeamIndex(Entity.Team);
		if (Entity.Character == SpaceArenaAssault::ShieldGen)
		{
			++ShieldGenSeen[Team];
			ShieldGenAlive[Team] += Entity.bAlive ? 1 : 0;
		}
		else if (Entity.Character == SpaceArenaAssault::Turret)
		{
			++Next.TurretTotal[Team];
			Next.TurretAlive[Team] += Entity.bAlive ? 1 : 0;
		}
		else if (Entity.Character == SpaceArenaAssault::Engine)
		{
			++EngineSeen[Team];
			EngineAlive[Team] += Entity.bAlive ? 1 : 0;
		}
		else if (Entity.Character == SpaceArenaAssault::Core)
		{
			// The core's shield field carries the match clock
			Next.RemainingSecs = FMath::Clamp(Entity.Shield, 0.0f, SpaceArenaAssault::MatchSecs);
			Next.bCoreSeen[Team] = true;
			Next.bCoreAlive[Team] = Entity.bAlive;
			Next.CoreHp[Team] = FMath::Clamp(Entity.Hp / SpaceArenaAssault::MaxHp(SpaceArenaAssault::Core), 0.0f, 1.0f);
		}
	}

	for (int32 Team = 1; Team <= 2; ++Team)
	{
		// Fail closed: unseen shield gens, turrets and engines stay alive until accounted for.
		const int32 EffectiveShieldGenAlive = ShieldGenAlive[Team] + FMath::Max(0, ExpectedShieldGensPerHull - ShieldGenSeen[Team]);
		const int32 EffectiveTurretAlive = Next.TurretAlive[Team] + FMath::Max(0, ExpectedTurretsPerHull - Next.TurretTotal[Team]);
		const int32 EffectiveEngineAlive = EngineAlive[Team] + FMath::Max(0, ExpectedEnginesPerHull - EngineSeen[Team]);
		// Core unlocks once all same-team shield gens AND engines are dead (turrets are optional).
		const bool bAllCoreGatesSeen = (ShieldGenSeen[Team] >= ExpectedShieldGensPerHull)
			&& (EngineSeen[Team] >= ExpectedEnginesPerHull);

		Next.ShieldGenAlive[Team] = EffectiveShieldGenAlive;
		Next.EngineAlive[Team] = EffectiveEngineAlive;
		Next.OuterAlive[Team] = EffectiveShieldGenAlive + EffectiveTurretAlive + EffectiveEngineAlive;
		Next.bCoreUnlocked[Team] = bAllCoreGatesSeen && (EffectiveShieldGenAlive == 0) && (EffectiveEngineAlive == 0);
		Next.bShieldGenSeen[Team] = (ShieldGenSeen[Team] >= ExpectedShieldGensPerHull);
		Next.bShieldGenAlive[Team] = (EffectiveShieldGenAlive > 0);
	}

	const bool bBothCoresSeen = Next.bCoreSeen[1] && Next.bCoreSeen[2];
	const bool bBothCoresAlive = Next.bCoreAlive[1] && Next.bCoreAlive[2];

	for (int32 Team = 1; Team <= 2; ++Team)
	{
		const bool bShieldGenJustFell = Prev.bShieldGenSeen[Team] && Prev.bShieldGenAlive[Team]
			&& Next.bShieldGenSeen[Team] && !Next.bShieldGenAlive[Team];
		if (bShieldGenJustFell && LocalTeam > 0)
		{
			ShieldsDownBannerTimer = ShieldsDownBannerSecs;
			ShieldsDownBannerText = (Team != LocalTeam)
				? TEXT("ENEMY SHIELD GENERATOR DESTROYED")
				: TEXT("OUR SHIELD GENERATOR DESTROYED");
		}
	}

	Next.bRoundOver = Prev.bRoundOver;
	Next.WinnerTeam = Prev.WinnerTeam;
	Next.NextSortieSecs = Prev.NextSortieSecs;
	if (!Prev.bRoundOver && bBothCoresSeen && (!bBothCoresAlive || Next.RemainingSecs <= 0.05f))
	{
		Next.bRoundOver = true;
		Next.NextSortieSecs = RoundResetSecs;
		if (!Next.bCoreAlive[1] || !Next.bCoreAlive[2])
		{
			Next.WinnerTeam = Next.bCoreAlive[1] ? 1 : 2;
		}
		else
		{
			Next.WinnerTeam = Next.CoreHp[1] > Next.CoreHp[2] ? 1 : (Next.CoreHp[2] > Next.CoreHp[1] ? 2 : 0);
		}
	}
	else if (Prev.bRoundOver)
	{
		Next.NextSortieSecs = FMath::Max(0.0f, Prev.NextSortieSecs - DeltaSeconds);
		if (bBothCoresAlive && Next.RemainingSecs > SpaceArenaAssault::MatchSecs - 10.0f)
		{
			Next.bRoundOver = false;
			Next.WinnerTeam = 0;
			MissileAmmo = MaxMissiles;
			MissileCooldown = 0.0f;
			TorpedoAmmo = SpaceArenaAssault::MaxTorpedoes;
			TorpedoCooldown = 0.0f;
			bManualTargetPinned = false;
			ResetMissileLock(-1);
			ApplyLaunchFacing();
		}
	}
	Assault = Next;

	TorpedoCooldown = FMath::Max(0.0f, TorpedoCooldown - DeltaSeconds);
	if (IsNearResupply() && (TorpedoAmmo < SpaceArenaAssault::MaxTorpedoes || TorpedoCooldown > 0.0f))
	{
		TorpedoAmmo = SpaceArenaAssault::MaxTorpedoes;
		TorpedoCooldown = 0.0f;
		ResupplyFlashAlpha = 1.0f;
		UWorld* World = GetWorld();
		if (USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr)
		{
			Audio->PlayBeaconHeal(World);
		}
	}

	HitFeedbackAlpha = FMath::Max(0.0f, HitFeedbackAlpha - DeltaSeconds * 2.5f);
	ResupplyFlashAlpha = FMath::Max(0.0f, ResupplyFlashAlpha - DeltaSeconds * 0.8f);
	ShieldsDownBannerTimer = FMath::Max(0.0f, ShieldsDownBannerTimer - DeltaSeconds);
	DeflectSoundCooldown = FMath::Max(0.0f, DeflectSoundCooldown - DeltaSeconds);
}

void ASpaceArenaPawn::UpdateCarrierLaserHits(
	const FLaserBoltState& Bolt,
	const FVector& PrevPos,
	FVector& InOutNextPos,
	bool& bOutHit
)
{
	UWorld* World = GetWorld();
	const ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	ASpaceArenaGameMode* MutableGameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	USpaceArenaAudioSubsystem* Audio = World ? USpaceArenaAudioSubsystem::Get(World) : nullptr;
	const FVector Dir = (InOutNextPos - PrevPos).GetSafeNormal();
	const float SegLen = (InOutNextPos - PrevPos).Size();
	bOutHit = false;
	if (!GameMode || Dir.IsNearlyZero())
	{
		return;
	}

	enum class ESurface : uint8 { None, Entity, UnlockedCoreHull, EnemyHull, FriendlyHull, Asteroid };
	ESurface Surface = ESurface::None;
	float BestT = SegLen;
	int64 HitEntityId = -1;
	FRemoteShipState* HitState = nullptr;
	FVector HitNormal = FVector::UpVector;

	FVector HullHit = FVector::ZeroVector;
	FVector HullNormal = FVector::UpVector;
	int32 HullTeam = 0;
	const bool bHasHullHit = GameMode->RaycastCarrierHull(PrevPos, InOutNextPos, HullHit, HullNormal, HullTeam);
	const float HullT = bHasHullHit ? FVector::Dist(PrevPos, HullHit) : SegLen;
	constexpr float SubsystemHullGrazeCm = 400.0f;

	for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		FRemoteShipState& Target = Entry.Value;
		float T = 0.0f;
		// Internal Core is damaged via first hostile carrier hull impact once unlocked, never the center sphere.
		if (Target.EntityKind == SpaceArenaAssault::Core)
		{
			continue;
		}
		if (Entry.Key != Bolt.OwnerEntityId && Target.bClientAlive && !Target.bIsFriendly && Target.Actor.IsValid())
		{
			const FVector TargetPos = Target.Actor->GetActorLocation();
			if (SegmentSphereEntry(PrevPos, InOutNextPos, TargetPos, SpaceArenaAssault::CarriersLaserHitRadiusCm(Target.EntityKind), T)
				&& T <= BestT)
			{
				const bool bOuterSubsystem = SpaceArenaAssault::IsOuterSubsystem(Target.EntityKind);
				const bool bAllowHullGraze = bOuterSubsystem && (HullTeam == Target.Team);
				if (bHasHullHit && T > (bAllowHullGraze ? (HullT + SubsystemHullGrazeCm) : HullT))
				{
					continue;
				}
				const FVector CandidateHitPos = PrevPos + Dir * T;
				// Match server's outward hit-point check using cached/FFI mount normal.
				if (bOuterSubsystem)
				{
					const FVector OutwardNormal = !Target.Objective.MountNormalUe.IsNearlyZero()
						? Target.Objective.MountNormalUe
						: SpaceArenaAssault::SubsystemMountNormalUe(Target.EntityKind, Target.Team, TargetPos);
					if (!OutwardNormal.IsNearlyZero()
						&& FVector::DotProduct(CandidateHitPos - TargetPos, OutwardNormal) < -SubsystemHullGrazeCm)
					{
						continue;
					}
				}
				BestT = T;
				Surface = ESurface::Entity;
				HitEntityId = Entry.Key;
				HitState = &Target;
			}
		}
	}

	if (Surface == ESurface::None && bHasHullHit && HullT <= BestT)
	{
		BestT = HullT;
		HitNormal = HullNormal;
		HitEntityId = -1;
		HitState = nullptr;
		if (HullTeam == LocalTeam)
		{
			Surface = ESurface::FriendlyHull;
		}
		else
		{
			Surface = ESurface::EnemyHull;
			if (HullTeam > 0 && IsCarrierCoreUnlocked(static_cast<uint8>(HullTeam)))
			{
				for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
				{
					FRemoteShipState& Candidate = Entry.Value;
					if (Candidate.Team == HullTeam
						&& Candidate.EntityKind == SpaceArenaAssault::Core
						&& Candidate.bClientAlive
						&& !Candidate.bIsFriendly)
					{
						Surface = ESurface::UnlockedCoreHull;
						HitEntityId = Entry.Key;
						HitState = &Candidate;
						break;
					}
				}
			}
		}
	}

	FVector ObstacleHit = FVector::ZeroVector;
	if (GameMode->RaycastObstacle(PrevPos, InOutNextPos, ObstacleHit) && FVector::Dist(PrevPos, ObstacleHit) < BestT - 1.0f)
	{
		BestT = FVector::Dist(PrevPos, ObstacleHit);
		Surface = ESurface::Asteroid;
		HitEntityId = -1;
		HitState = nullptr;
	}

	if (Surface == ESurface::None)
	{
		return;
	}

	bOutHit = true;
	const FVector HitPos = PrevPos + Dir * BestT;
	InOutNextPos = HitPos;
	const uint32 Seed = static_cast<uint32>(GFrameCounter) ^ GetTypeHash(HitPos);

	using SpaceArenaAssault::EHitFeedback;
	switch (Surface)
	{
	case ESurface::Entity:
	{
		// Visual impact only; server-confirmed hitmarkers and kill credit are driven by ReconcileEntities.
		const int32 Kind = HitState->EntityKind;
		const uint8 TargetTeam = static_cast<uint8>(FMath::Clamp(HitState->Team, 0, 255));
		const bool bShieldDeflect = SpaceArenaAssault::IsSubsystem(Kind)
			&& IsSubsystemImmune(Kind, TargetTeam)
			&& AreCarrierShieldsUp(TargetTeam);
		if (bShieldDeflect)
		{
			if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, -Dir, true, 0.55f, Seed); }
			SpawnHitSparks(HitPos, FLinearColor(0.2f, 0.75f, 1.0f), 6);
			if (Audio && DeflectSoundCooldown <= 0.0f) { Audio->PlayCapitalShipHit(World, true, true); DeflectSoundCooldown = 0.14f; }
			// Shield-hit feedback without triggering the hull-damage hitmarker.
			HitFeedbackKind = SpaceArenaAssault::ClassifyHit(Kind, true);
			HitFeedbackLabel = TEXT("SHIELDED — DESTROY SHIELD EMITTERS");
			HitFeedbackAlpha = 1.0f;
			break;
		}
		LastPlayerBoltHitTargetId = HitEntityId;
		LastPlayerBoltHitWorldTimeSec = World ? World->GetTimeSeconds() : -10.0;
		if (SpaceArenaAssault::IsSubsystem(Kind))
		{
			if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, -Dir, false, 0.72f, Seed); }
		}
		else if (HitState->ClientShield > 0.5f)
		{
			SpawnHitSparks(HitPos, FLinearColor(0.2f, 0.75f, 1.0f), 5);
		}
		else
		{
			SpawnHitSparks(HitPos, FLinearColor(1.0f, 0.62f, 0.22f), 6);
		}
		break;
	}
	case ESurface::UnlockedCoreHull:
		// Core damage lands on the first enemy hull impact once unlocked; server confirms hitmarkers in ReconcileEntities.
		LastPlayerBoltHitTargetId = HitEntityId;
		LastPlayerBoltHitWorldTimeSec = World ? World->GetTimeSeconds() : -10.0;
		if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, HitNormal, false, 0.72f, Seed); }
		break;
	case ESurface::EnemyHull:
	{
		const bool bHullShieldsUp = HullTeam > 0 && AreCarrierShieldsUp(static_cast<uint8>(HullTeam));
		if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, HitNormal, bHullShieldsUp, 0.60f, Seed); }
		if (Audio && DeflectSoundCooldown <= 0.0f) { Audio->PlayCapitalShipHit(World, bHullShieldsUp, true); DeflectSoundCooldown = 0.14f; }
		RegisterHitFeedback(
			SpaceArenaAssault::ClassifyHit(SpaceArenaAssault::HullSurface, bHullShieldsUp),
			bHullShieldsUp ? TEXT("SHIELDED — DESTROY SHIELD EMITTERS") : TEXT("ARMOR DEFLECTED — AIM FOR SUBSYSTEM"));
		break;
	}
	default:
		SpawnHitSparks(HitPos, Bolt.Color, 4);
		break;
	}
}

// Damaged subsystems smoke below 50% HP, also burn below 25%, and wrecks keep burning (emission thins with camera distance)
void ASpaceArenaPawn::EmitSubsystemDamagePlume(FRemoteShipState& State, const FPopgunEntity& Entity, const AActor& SubsystemActor, double NowSec)
{
	const bool bWreck = !State.bClientAlive;
	const float HpFrac = State.MaxHp > 0.0f ? State.ClientHp / State.MaxHp : 1.0f;
	if (!bWreck && HpFrac >= 0.5f)
	{
		return;
	}
	UWorld* World = GetWorld();
	ASpaceArenaGameMode* GameMode = World ? Cast<ASpaceArenaGameMode>(World->GetAuthGameMode()) : nullptr;
	if (!GameMode || !Camera)
	{
		return;
	}
	const FVector ActorPos = SubsystemActor.GetActorLocation();
	const float CameraDistCm = static_cast<float>(FVector::Dist(ActorPos, Camera->GetComponentLocation()));
	constexpr float MaxPlumeDistCm = 80000.0f;
	if (CameraDistCm > MaxPlumeDistCm)
	{
		return;
	}
	const float IntervalScale = FMath::Max(1.0f, CameraDistCm / 25000.0f);
	const FVector Normal = !State.Objective.MountNormalUe.IsNearlyZero()
		? State.Objective.MountNormalUe
		: SpaceArenaAssault::SubsystemMountNormalUe(Entity.Character, Entity.Team, ActorPos);
	const FVector Origin = ActorPos + Normal * (SpaceArenaAssault::HitRadiusCm(Entity.Character) * 0.6f);
	const uint32 Seed = HashCombine(GetTypeHash(Entity.Id), static_cast<uint32>(GFrameCounter));
	if ((bWreck || HpFrac < 0.25f) && NowSec >= State.NextDamageSparkTime)
	{
		State.NextDamageSparkTime = static_cast<float>(NowSec) + (bWreck ? 0.2f : 0.09f) * IntervalScale;
		GameMode->SpawnCarrierDamagePlume(Origin, Normal, true, Seed);
	}
	if (NowSec >= State.NextDamageSmokeTime)
	{
		State.NextDamageSmokeTime = static_cast<float>(NowSec) + (bWreck ? 0.6f : 0.3f) * IntervalScale;
		GameMode->SpawnCarrierDamagePlume(Origin, Normal, false, Seed ^ 0x9e3779b9u);
	}
}
