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

bool ASpaceArenaPawn::IsEnemyStage1Alive() const
{
	return LocalTeam > 0 && Assault.Stage1Alive[LocalTeam == 1 ? 2 : 1] > 0;
}

bool ASpaceArenaPawn::IsHostileTargetSelectable(const FRemoteShipState& State) const
{
	if (!State.bClientAlive || State.bIsFriendly || !State.Actor.IsValid())
	{
		return false;
	}
	return !(IsCarriersAssault() && SpaceArenaAssault::IsCoreGated(State.EntityKind, IsEnemyStage1Alive()));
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
	HitmarkerAlpha = 1.0f;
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
		Next.Stage1Alive[Team] = 0;
		Next.Stage1Total[Team] = 0;
		Next.TurretAlive[Team] = 0;
		Next.TurretTotal[Team] = 0;
		Next.CoreHp[Team] = 0.0f;
		Next.bCoreSeen[Team] = false;
		Next.bCoreAlive[Team] = false;
	}

	for (const FPopgunEntity& Entity : Entities)
	{
		const int32 Team = TeamIndex(Entity.Team);
		if (SpaceArenaAssault::IsStage1Kind(Entity.Character))
		{
			++Next.Stage1Total[Team];
			Next.Stage1Alive[Team] += Entity.bAlive ? 1 : 0;
			if (Entity.Character == SpaceArenaAssault::Turret)
			{
				++Next.TurretTotal[Team];
				Next.TurretAlive[Team] += Entity.bAlive ? 1 : 0;
			}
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
		const bool bStage1JustFell = Prev.Stage1Total[Team] > 0 && Prev.Stage1Alive[Team] > 0 && Next.Stage1Alive[Team] == 0;
		if (bStage1JustFell && LocalTeam > 0)
		{
			ShieldsDownBannerTimer = ShieldsDownBannerSecs;
			ShieldsDownBannerText = (Team != LocalTeam)
				? TEXT("ENEMY SHIELDS DOWN — HIT THE [2] CORE")
				: TEXT("OUR SHIELDS DOWN — PROTECT [2] CORE");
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
	const bool bEnemyStage1Alive = IsEnemyStage1Alive();
	bOutHit = false;
	if (!GameMode || Dir.IsNearlyZero())
	{
		return;
	}

	enum class ESurface : uint8 { None, Entity, EnemyHull, FriendlyHull, Asteroid };
	ESurface Surface = ESurface::None;
	float BestT = SegLen;
	FRemoteShipState* HitState = nullptr;
	FVector HitNormal = FVector::UpVector;

	for (TPair<int64, FRemoteShipState>& Entry : RemoteShips)
	{
		FRemoteShipState& Target = Entry.Value;
		float T = 0.0f;
		if (Entry.Key != Bolt.OwnerEntityId && Target.bClientAlive && !Target.bIsFriendly && Target.Actor.IsValid()
			&& SegmentSphereEntry(PrevPos, InOutNextPos, Target.Actor->GetActorLocation(), SpaceArenaAssault::HitRadiusCm(Target.EntityKind), T)
			&& T <= BestT)
		{
			BestT = T;
			Surface = ESurface::Entity;
			HitState = &Target;
		}
	}

	FVector HullHit = FVector::ZeroVector;
	FVector HullNormal = FVector::UpVector;
	int32 HullTeam = 0;
	if (GameMode->RaycastCarrierHull(PrevPos, InOutNextPos, HullHit, HullNormal, HullTeam))
	{
		const float T = FVector::Dist(PrevPos, HullHit);
		if (T < BestT)
		{
			BestT = T;
			Surface = (HullTeam == LocalTeam) ? ESurface::FriendlyHull : ESurface::EnemyHull;
			HitNormal = HullNormal;
			HitState = nullptr;
		}
	}

	FVector ObstacleHit = FVector::ZeroVector;
	if (GameMode->RaycastObstacle(PrevPos, InOutNextPos, ObstacleHit) && FVector::Dist(PrevPos, ObstacleHit) < BestT - 1.0f)
	{
		BestT = FVector::Dist(PrevPos, ObstacleHit);
		Surface = ESurface::Asteroid;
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
		const int32 Kind = HitState->EntityKind;
		if (Kind <= SpaceArenaAssault::Bomber)
		{
			HitState->bHitByPlayer = true;
		}
		const bool bBomber = (Kind == SpaceArenaAssault::Bomber);
		const EHitFeedback Feedback = SpaceArenaAssault::ClassifyHit(Kind, HitState->ClientShield > 0.0f, bEnemyStage1Alive);
		switch (Feedback)
		{
		case EHitFeedback::Shield:
			SpawnHitSparks(HitPos, FLinearColor(0.2f, 0.75f, 1.0f), 5);
			if (Audio) { Audio->PlayEnemyShipHit(World, true, bBomber); }
			RegisterHitFeedback(Feedback, TEXT("SHIELD"));
			break;
		case EHitFeedback::Subsystem:
			if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, -Dir, false, 0.72f, Seed); }
			if (Audio) { Audio->PlayCapitalShipHit(World, true, false); }
			RegisterHitFeedback(Feedback, Kind == SpaceArenaAssault::Core ? TEXT("[2] CORE HIT") : TEXT("[1] SUBSYSTEM HIT"));
			break;
		case EHitFeedback::DeflectedShielded:
			if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, -Dir, true, 0.60f, Seed); }
			if (Audio && DeflectSoundCooldown <= 0.0f) { Audio->PlayCapitalShipHit(World, false, true); DeflectSoundCooldown = 0.14f; }
			RegisterHitFeedback(Feedback, TEXT("CORE SHIELDED — DESTROY [1] FIRST"));
			break;
		default:
			if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, -Dir, false, 0.50f, Seed); }
			if (Audio) { Audio->PlayEnemyShipHit(World, false, bBomber); }
			RegisterHitFeedback(EHitFeedback::Hull, Kind == SpaceArenaAssault::Torpedo ? TEXT("TORPEDO HIT") : TEXT("HULL"));
			break;
		}
		break;
	}
	case ESurface::EnemyHull:
		if (MutableGameMode) { MutableGameMode->SpawnCarrierSurfaceImpact(HitPos, HitNormal, bEnemyStage1Alive, 0.60f, Seed); }
		if (Audio && DeflectSoundCooldown <= 0.0f) { Audio->PlayCapitalShipHit(World, false, true); DeflectSoundCooldown = 0.14f; }
		RegisterHitFeedback(
			SpaceArenaAssault::ClassifyHit(SpaceArenaAssault::HullSurface, false, bEnemyStage1Alive),
			bEnemyStage1Alive ? TEXT("SHIELDED — DESTROY [1] FIRST") : TEXT("ARMOR DEFLECTS"));
		break;
	default:
		SpawnHitSparks(HitPos, Bolt.Color, 4);
		break;
	}
}
