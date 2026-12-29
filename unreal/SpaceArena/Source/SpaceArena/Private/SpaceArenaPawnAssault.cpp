#include "SpaceArenaPawn.h"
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

bool ASpaceArenaPawn::IsHostileTargetSelectable(const FRemoteShipState& State) const
{
	return State.bClientAlive && !State.bIsFriendly && State.Actor.IsValid();
}

void ASpaceArenaPawn::GatherAssaultMarkers(TArray<FDisplayedRemoteShip>& OutMarkers) const
{
	for (const TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		const FRemoteShipState& State = Entry.Value;
		const bool bWantedKind = State.EntityKind == SpaceArenaAssault::Bomber
			|| State.EntityKind == SpaceArenaAssault::Torpedo
			|| SpaceArenaAssault::IsSubsystem(State.EntityKind);
		FDisplayedRemoteShip Marker;
		if (bWantedKind && State.bClientAlive && State.Actor.IsValid() && TryGetDisplayedRemoteShip(Entry.Key, Marker))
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
	for (int32 Team = 0; Team < 3; ++Team)
	{
		Next.bShieldGenAlive[Team] = false;
		Next.bShieldGenSeen[Team] = false;
		Next.TurretAlive[Team] = 0;
		Next.TurretTotal[Team] = 0;
		Next.CoreHp[Team] = 0.0f;
		Next.bCoreSeen[Team] = false;
		Next.bCoreAlive[Team] = false;
	}

	for (const FPopgunEntity& Entity : Entities)
	{
		const int32 Team = TeamIndex(Entity.Team);
		if (Entity.Character == SpaceArenaAssault::ShieldGen)
		{
			Next.bShieldGenSeen[Team] = true;
			Next.bShieldGenAlive[Team] = Next.bShieldGenAlive[Team] || Entity.bAlive;
		}
		else if (Entity.Character == SpaceArenaAssault::Turret)
		{
			++Next.TurretTotal[Team];
			Next.TurretAlive[Team] += Entity.bAlive ? 1 : 0;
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

	enum class ESurface : uint8 { None, Entity, EnemyHull, FriendlyHull, Asteroid };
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
		if (Entry.Key != Bolt.OwnerEntityId && Target.bClientAlive && !Target.bIsFriendly && Target.Actor.IsValid())
		{
			const FVector TargetPos = Target.Actor->GetActorLocation();
			if (SegmentSphereEntry(PrevPos, InOutNextPos, TargetPos, SpaceArenaAssault::HitRadiusCm(Target.EntityKind), T)
				&& T <= BestT)
			{
				const bool bSubsystem = SpaceArenaAssault::IsSubsystem(Target.EntityKind);
				if (bHasHullHit && T > (bSubsystem ? (HullT + SubsystemHullGrazeCm) : HullT))
				{
					continue;
				}
				const FVector CandidateHitPos = PrevPos + Dir * T;
				// Match server's outward hit-point check so visual sparks never trigger from underneath the carrier belly
				if (bSubsystem && (CandidateHitPos - TargetPos).Z < -400.0f)
				{
					continue;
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
		Surface = (HullTeam == LocalTeam) ? ESurface::FriendlyHull : ESurface::EnemyHull;
		HitNormal = HullNormal;
		HitEntityId = -1;
		HitState = nullptr;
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
	const uint32 Seed = static_cast<uint32>(GFrameCounter);

	using SpaceArenaAssault::EHitFeedback;
	switch (Surface)
	{
	case ESurface::Entity:
	{
		// Visual impact only; server-confirmed hitmarkers and kill credit are driven by ReconcileEntities.
		LastPlayerBoltHitTargetId = HitEntityId;
		LastPlayerBoltHitWorldTimeSec = World ? World->GetTimeSeconds() : -10.0;
		const int32 Kind = HitState->EntityKind;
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
			if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, -Dir, false, 0.50f, Seed); }
		}
		break;
	}
	case ESurface::EnemyHull:
		if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, HitNormal, false, 0.60f, Seed); }
		if (Audio && DeflectSoundCooldown <= 0.0f) { Audio->PlayCapitalShipHit(World, false, true); DeflectSoundCooldown = 0.14f; }
		RegisterHitFeedback(
			SpaceArenaAssault::ClassifyHit(SpaceArenaAssault::HullSurface, false),
			TEXT("ARMOR DEFLECTED — AIM FOR SUBSYSTEM"));
		break;
	default:
		SpawnHitSparks(HitPos, Bolt.Color, 4);
		break;
	}
}
