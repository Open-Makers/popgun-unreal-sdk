#include "SpaceArenaCarrierAssault.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "SpaceArenaVisuals.h"
#include "popgun_coords_math.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace SpaceArenaAssault
{
	namespace
	{
		constexpr float OctScale = 32767.0f;
		const FLinearColor DarkWreck(0.015f, 0.012f, 0.012f);

		UStaticMeshComponent* AddPart(
			AActor* Owner,
			USceneComponent* Parent,
			UStaticMesh* Mesh,
			const FLinearColor& Color,
			const FVector& Scale,
			const FRotator& Rot = FRotator::ZeroRotator,
			const FVector& Loc = FVector::ZeroVector
		)
		{
			return USpaceArenaVisualAssets::CreateColoredMeshComponent(Owner, Parent, Mesh, Color, Scale, Rot, Loc);
		}

		UStaticMeshComponent* AddGlowPart(
			AActor* Owner,
			USceneComponent* Parent,
			UStaticMesh* Mesh,
			const FLinearColor& Color,
			float Intensity,
			const FVector& Scale,
			const FVector& Loc,
			UMaterialInstanceDynamic** OutMat = nullptr
		)
		{
			UStaticMeshComponent* Comp = AddPart(Owner, Parent, Mesh, Color, Scale, FRotator::ZeroRotator, Loc);
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(Comp, Color, Intensity);
			if (Comp && Mat)
			{
				Comp->SetMaterial(0, Mat);
			}
			if (OutMat)
			{
				*OutMat = Mat;
			}
			return Comp;
		}
	}

	FFs2SeekerTriangle ComputeFs2SeekerTriangle(
		const FVector2D& OriginScreen,
		const FVector2D& TargetScreen,
		float LockProgress,
		bool bLocked,
		float TimeSec,
		float Scale
	)
	{
		FFs2SeekerTriangle Out;
		if (!bLocked && LockProgress <= 0.01f)
		{
			return Out;
		}

		Out.bVisible = true;
		Out.bLocked = bLocked;

		if (!bLocked)
		{
			const float Clamped = FMath::Clamp(LockProgress, 0.0f, 1.0f);
			const float Alpha = FMath::InterpEaseOut(0.0f, 1.0f, Clamped, 1.8f);
			const FVector2D Wobble = (1.0f - Alpha) * 18.0f * Scale
				* FVector2D(FMath::Cos(TimeSec * 7.5f), FMath::Sin(TimeSec * 9.3f));
			Out.Center = FMath::Lerp(OriginScreen, TargetScreen, Alpha) + Wobble;
			Out.RadiusPx = FMath::Lerp(28.0f * Scale, 19.0f * Scale, Alpha);
			Out.AngleRad = -HALF_PI + (1.0f - Alpha) * TimeSec * 5.2f;
		}
		else
		{
			Out.Center = TargetScreen;
			Out.AngleRad = -HALF_PI;
			Out.RadiusPx = 19.0f * Scale * (1.0f + 0.07f * FMath::Sin(TimeSec * 16.0f));
		}

		constexpr float StepRad = 2.0f * PI / 3.0f;
		for (int32 K = 0; K < 3; ++K)
		{
			const float Theta = Out.AngleRad + static_cast<float>(K) * StepRad;
			Out.Vertices[K] = Out.Center + Out.RadiusPx * FVector2D(FMath::Cos(Theta), FMath::Sin(Theta));
		}

		if (bLocked)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				const FVector2D Mid = 0.5f * (Out.Vertices[K] + Out.Vertices[(K + 1) % 3]);
				const FVector2D OutDir = (Mid - Out.Center).GetSafeNormal();
				Out.TickStarts[K] = Mid;
				Out.TickEnds[K] = Mid + OutDir * (6.5f * Scale);
			}
		}

		return Out;
	}

	FVector2D EncodeAimOctahedral(const FVector& DirUe)
	{
		const PopgunVec3f S = popgun_ue_to_server_dir(DirUe.X, DirUe.Y, DirUe.Z);
		const float Norm = FMath::Abs(S.x) + FMath::Abs(S.y) + FMath::Abs(S.z);
		if (!(Norm > 1e-9f))
		{
			return FVector2D(1.0 / OctScale, 0.0);
		}
		float U = S.x / Norm;
		float V = S.y / Norm;
		if (S.z < 0.0f)
		{
			const float FoldU = (1.0f - FMath::Abs(V)) * (U < 0.0f ? -1.0f : 1.0f);
			const float FoldV = (1.0f - FMath::Abs(U)) * (V < 0.0f ? -1.0f : 1.0f);
			U = FoldU;
			V = FoldV;
		}
		if (FMath::RoundToFloat(U * OctScale) == 0.0f && FMath::RoundToFloat(V * OctScale) == 0.0f)
		{
			return FVector2D(1.0 / OctScale, 0.0);
		}
		return FVector2D(U, V);
	}

	FRotator LaunchRotation(int32 Team)
	{
		return Team == 2 ? FRotator(0.0f, -162.0f, 0.0f) : FRotator::ZeroRotator;
	}

	float HitRadiusCm(int32 Kind)
	{
		switch (Kind)
		{
		case ShieldGen: return 3500.0f;
		case Turret: return 2800.0f;
		case Core: return 4500.0f;
		case Torpedo: return 800.0f;
		default: return 460.0f;
		}
	}

	float MaxHp(int32 Kind)
	{
		switch (Kind)
		{
		case ShieldGen: return 600.0f;
		case Turret: return 350.0f;
		case Core: return 2800.0f;
		case Torpedo: return 30.0f;
		default: return 100.0f;
		}
	}

	int64 SelectHighestPriorityThreat(const TArray<FThreatCandidate>& Candidates, const FVector& LocalPosCm)
	{
		auto Priority = [](int32 Kind) { return Kind == Torpedo ? 2 : (Kind == Bomber ? 1 : 0); };
		int64 BestId = -1;
		int32 BestPriority = -1;
		double BestDistSq = DBL_MAX;
		for (const FThreatCandidate& C : Candidates)
		{
			if (C.bFriendly || !C.bAlive || (C.Kind != Fighter && C.Kind != Bomber && C.Kind != Torpedo))
			{
				continue;
			}
			const int32 P = Priority(C.Kind);
			const double DistSq = FVector::DistSquared(C.PosCm, LocalPosCm);
			if (P > BestPriority || (P == BestPriority && DistSq < BestDistSq))
			{
				BestId = C.Id;
				BestPriority = P;
				BestDistSq = DistSq;
			}
		}
		return BestId;
	}

	bool IsInResupplyZone(int32 Team, const FVector& PosCm)
	{
		if (Team == 1)
		{
			const FVector AuroraOrigin(-198500.0, -8000.0, -91500.0);
			if (FVector::Dist(PosCm, AuroraOrigin + FVector(-9000.0, -13500.0, 10000.0)) <= ResupplyRangeCm)
			{
				return true;
			}
			const FVector Local = PosCm - AuroraOrigin;
			return Local.X >= -14800.0 && Local.X <= 18600.0
				&& Local.Y >= -16600.0 && Local.Y <= -3400.0
				&& Local.Z >= 5800.0 && Local.Z <= 15200.0;
		}
		if (Team == 2)
		{
			const FVector Spawn = FVector(215500.0, 24000.0, 94500.0) + FRotator(0.0, -72.0, 0.0).RotateVector(FVector(14000.0, -17500.0, -1500.0));
			return FVector::Dist(PosCm, Spawn) <= ResupplyRangeCm;
		}
		return false;
	}

	EHitFeedback ClassifyHit(int32 Kind, bool bHasShield)
	{
		switch (Kind)
		{
		case HullSurface: return EHitFeedback::DeflectedArmor;
		case Core:
		case ShieldGen:
		case Turret: return EHitFeedback::Subsystem;
		case Torpedo: return EHitFeedback::Hull;
		default: return bHasShield ? EHitFeedback::Shield : EHitFeedback::Hull;
		}
	}

	AActor* SpawnObjectiveActor(UWorld* World, int32 Kind, bool bFriendly, const FVector& PosCm, FObjectiveVisual& OutVisual)
	{
		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		if (!World || !Assets || PosCm.ContainsNaN())
		{
			return nullptr;
		}
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), PosCm, FRotator::ZeroRotator, Params);
		if (!Actor)
		{
			return nullptr;
		}
		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->SetMobility(EComponentMobility::Movable);
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocation(PosCm);

		const FLinearColor Team = bFriendly ? FLinearColor(0.15f, 0.85f, 1.0f) : FLinearColor(1.0f, 0.55f, 0.12f);
		const FLinearColor Dim = bFriendly ? FLinearColor(0.05f, 0.24f, 0.32f) : FLinearColor(0.34f, 0.16f, 0.05f);
		auto Track = [&OutVisual](UStaticMeshComponent* C) { OutVisual.Body.Add(C); };

		if (Kind == Torpedo)
		{
			Track(AddPart(Actor, Root, Assets->ConeMesh, FLinearColor(1.0f, 0.2f, 0.1f), FVector(2.0f, 2.0f, 6.0f), FRotator(-90.0f, 0.0f, 0.0f), FVector(300.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->SphereMesh, FLinearColor(1.0f, 0.9f, 0.4f), FVector(3.0f), FRotator::ZeroRotator, FVector::ZeroVector));
			AddGlowPart(Actor, Root, Assets->CylinderMesh, FLinearColor(1.0f, 0.45f, 0.1f), 3.0f, FVector(1.6f, 1.6f, 14.0f), FVector(-900.0f, 0.0f, 0.0f));
			return Actor;
		}

		if (Kind == ShieldGen)
		{
			Track(AddPart(Actor, Root, Assets->SphereMesh, Dim, FVector(48.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, Team, FVector(78.0f, 78.0f, 1.4f)));
			OutVisual.Fire = AddGlowPart(Actor, Root, Assets->SphereMesh, FLinearColor(1.0f, 0.35f, 0.05f), 2.5f, FVector(26.0f), FVector(0.0f, 0.0f, 1200.0f));
		}
		else if (Kind == Turret)
		{
			Track(AddPart(Actor, Root, Assets->CylinderMesh, Dim, FVector(46.0f, 46.0f, 14.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, FLinearColor(0.22f, 0.22f, 0.25f), FVector(7.0f, 7.0f, 60.0f), FRotator(0.0f, 0.0f, 90.0f), FVector(2600.0f, -1000.0f, 1500.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, FLinearColor(0.22f, 0.22f, 0.25f), FVector(7.0f, 7.0f, 60.0f), FRotator(0.0f, 0.0f, 90.0f), FVector(2600.0f, 1000.0f, 1500.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, Team, FVector(56.0f, 56.0f, 1.2f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, 700.0f)));
			OutVisual.Fire = AddGlowPart(Actor, Root, Assets->SphereMesh, FLinearColor(1.0f, 0.35f, 0.05f), 2.5f, FVector(22.0f), FVector(0.0f, 0.0f, 1800.0f));
		}
		else if (Kind == Core)
		{
			Track(AddPart(Actor, Root, Assets->SphereMesh, Dim, FVector(70.0f)));
			OutVisual.Reactor = AddGlowPart(Actor, Root, Assets->SphereMesh, FLinearColor(1.0f, 0.62f, 0.12f), 3.0f, FVector(46.0f), FVector::ZeroVector, nullptr);
			OutVisual.ReactorMat = nullptr;
			if (OutVisual.Reactor.IsValid())
			{
				OutVisual.ReactorMat = Cast<UMaterialInstanceDynamic>(OutVisual.Reactor->GetMaterial(0));
			}
			OutVisual.Shutter = AddPart(Actor, Root, Assets->SphereMesh, FLinearColor(0.07f, 0.07f, 0.09f), FVector(52.0f));
			OutVisual.Fire = AddGlowPart(Actor, Root, Assets->SphereMesh, FLinearColor(1.0f, 0.35f, 0.05f), 2.5f, FVector(30.0f), FVector(0.0f, 0.0f, 2800.0f));
		}
		if (UStaticMeshComponent* Fire = OutVisual.Fire.Get())
		{
			Fire->SetVisibility(false);
		}
		return Actor;
	}

	void UpdateObjectiveVisual(FObjectiveVisual& Visual, int32 Kind, float HpFraction, bool bAlive, float TimeSec)
	{
		if (!bAlive)
		{
			if (!Visual.bWreck)
			{
				Visual.bWreck = true;
				for (const TWeakObjectPtr<UStaticMeshComponent>& Body : Visual.Body)
				{
					if (UStaticMeshComponent* Comp = Body.Get())
					{
						USpaceArenaVisualAssets::ApplyColorMaterial(Comp, DarkWreck);
					}
				}
			}
			for (TWeakObjectPtr<UStaticMeshComponent> Part : { Visual.Reactor, Visual.Fire })
			{
				if (UStaticMeshComponent* Comp = Part.Get())
				{
					Comp->SetVisibility(false);
				}
			}
			return;
		}
		Visual.bWreck = false;
		if (UStaticMeshComponent* Fire = Visual.Fire.Get())
		{
			Fire->SetVisibility(HpFraction < 0.33f);
		}
		if (Kind == Core)
		{
			if (UStaticMeshComponent* Shutter = Visual.Shutter.Get())
			{
				Shutter->SetVisibility(false);
			}
			if (UStaticMeshComponent* Reactor = Visual.Reactor.Get())
			{
				Reactor->SetVisibility(true);
			}
			if (UMaterialInstanceDynamic* Mat = Visual.ReactorMat.Get())
			{
				Mat->SetScalarParameterValue(TEXT("Intensity"), 2.5f + 1.5f * FMath::Sin(TimeSec * 5.0f));
			}
		}
	}
}

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	bool DecodeOct(const FVector2D& Oct, FVector& OutServerDir)
	{
		float U = Oct.X;
		float V = Oct.Y;
		const float Z = 1.0f - FMath::Abs(U) - FMath::Abs(V);
		if (Z < 0.0f)
		{
			const float FoldU = (1.0f - FMath::Abs(V)) * (U < 0.0f ? -1.0f : 1.0f);
			const float FoldV = (1.0f - FMath::Abs(U)) * (V < 0.0f ? -1.0f : 1.0f);
			U = FoldU;
			V = FoldV;
		}
		OutServerDir = FVector(U, V, Z).GetSafeNormal();
		return !OutServerDir.IsNearlyZero();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierAimEncodingTest,
	"SpaceArena.CarrierAssault.OctahedralAimEncoding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierAimEncodingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	// UE (x, y, z) maps to server (y, z, -x): UE +Y is server +X, UE +Z is server +Y.
	TestTrue(TEXT("UE +Y encodes to (1, 0)"), EncodeAimOctahedral(FVector(0, 1, 0)).Equals(FVector2D(1, 0), 1e-5));
	TestTrue(TEXT("UE +Z encodes to (0, 1)"), EncodeAimOctahedral(FVector(0, 0, 1)).Equals(FVector2D(0, 1), 1e-5));
	TestTrue(TEXT("UE +X (server -Z) folds to (1, 1)"), EncodeAimOctahedral(FVector(1, 0, 0)).Equals(FVector2D(1, 1), 1e-5));
	const FVector2D Zero = EncodeAimOctahedral(FVector::ZeroVector);
	TestTrue(TEXT("Zero direction never encodes (0, 0)"), FMath::RoundToFloat(Zero.X * 32767.0) != 0.0f);

	const FVector Dirs[] = { FVector(1, 0.3, -0.2), FVector(-1, 0.1, 0.5), FVector(0.2, -1, -0.4), FVector(-0.3, -0.2, -1), FVector(0.001, 0.0, 0.0) };
	for (const FVector& Raw : Dirs)
	{
		const FVector Dir = Raw.GetSafeNormal();
		FVector Server;
		const FVector2D Oct = EncodeAimOctahedral(Dir);
		TestTrue(TEXT("Components stay in [-1, 1]"), FMath::Abs(Oct.X) <= 1.0 && FMath::Abs(Oct.Y) <= 1.0);
		TestTrue(TEXT("Decodes"), DecodeOct(Oct, Server));
		const PopgunVec3f Expected = popgun_ue_to_server_dir(Dir.X, Dir.Y, Dir.Z);
		TestTrue(TEXT("Round-trips to the server direction"), Server.Equals(FVector(Expected.x, Expected.y, Expected.z), 1e-3));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierLaunchThreatTest,
	"SpaceArena.CarrierAssault.LaunchRotationAndThreatPriority",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierLaunchThreatTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	TestTrue(TEXT("Team 1 launches along +X"), LaunchRotation(1).Equals(FRotator::ZeroRotator));
	TestTrue(TEXT("Team 2 launch yaw"), FMath::IsNearlyEqual(LaunchRotation(2).Yaw, -162.0f));

	TArray<FThreatCandidate> Threats = {
		{ 1, Fighter, false, true, FVector(1000, 0, 0) },
		{ 2, Bomber, false, true, FVector(9000, 0, 0) },
		{ 3, Bomber, false, true, FVector(5000, 0, 0) },
		{ 4, Torpedo, true, true, FVector(100, 0, 0) },
		{ 5, Torpedo, false, false, FVector(100, 0, 0) },
		{ 6, Core, false, true, FVector(100, 0, 0) },
	};
	TestEqual(TEXT("Nearest bomber beats fighters; friendly, dead and structures ignored"), SelectHighestPriorityThreat(Threats, FVector::ZeroVector), static_cast<int64>(3));
	Threats.Add({ 7, Torpedo, false, true, FVector(60000, 0, 0) });
	TestEqual(TEXT("Hostile torpedo outranks bombers"), SelectHighestPriorityThreat(Threats, FVector::ZeroVector), static_cast<int64>(7));
	Threats.Empty();
	TestEqual(TEXT("No threats"), SelectHighestPriorityThreat(Threats, FVector::ZeroVector), static_cast<int64>(-1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierStageGateFeedbackTest,
	"SpaceArena.CarrierAssault.StageGateAndHitFeedback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierStageGateFeedbackTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	TestTrue(TEXT("ShieldGen max HP is 600"), FMath::IsNearlyEqual(MaxHp(ShieldGen), 600.0f));
	TestTrue(TEXT("Turret max HP is 350"), FMath::IsNearlyEqual(MaxHp(Turret), 350.0f));
	TestTrue(TEXT("Core max HP is 2800"), FMath::IsNearlyEqual(MaxHp(Core), 2800.0f));
	TestTrue(TEXT("Torpedo max HP is 30"), FMath::IsNearlyEqual(MaxHp(Torpedo), 30.0f));
	TestTrue(TEXT("Fighter max HP is 100"), FMath::IsNearlyEqual(MaxHp(Fighter), 100.0f));

	TestTrue(TEXT("Hull always deflects armor"), ClassifyHit(HullSurface, false) == EHitFeedback::DeflectedArmor);
	TestTrue(TEXT("Core is always a subsystem hit"), ClassifyHit(Core, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("ShieldGen is a subsystem hit"), ClassifyHit(ShieldGen, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("Turret is a subsystem hit"), ClassifyHit(Turret, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("Fighter with shield"), ClassifyHit(Fighter, true) == EHitFeedback::Shield);
	TestTrue(TEXT("Fighter hull"), ClassifyHit(Bomber, false) == EHitFeedback::Hull);
	TestTrue(TEXT("Aurora slot 0 resupplies"), IsInResupplyZone(1, FVector(-207500.0, -21500.0, -81500.0)));
	TestTrue(TEXT("Aurora hangar resupplies"), IsInResupplyZone(1, FVector(-193500.0, -18000.0, -79500.0)));
	TestFalse(TEXT("Bastion cannot use the Aurora hangar"), IsInResupplyZone(2, FVector(-193500.0, -18000.0, -79500.0)));
	const FVector BastionSlot0 = FVector(215500.0, 24000.0, 94500.0) + FRotator(0.0, -72.0, 0.0).RotateVector(FVector(14000.0, -17500.0, -1500.0));
	TestTrue(TEXT("Bastion slot 0 resupplies"), IsInResupplyZone(2, BastionSlot0));
	TestFalse(TEXT("Old Bastion anchor is out of range"), IsInResupplyZone(2, FVector(99682.7, -2722.6, 46500.0)));
	TestTrue(TEXT("Torpedo hit is hull feedback"), ClassifyHit(Torpedo, false) == EHitFeedback::Hull);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaFs2SeekerTriangleTest,
	"SpaceArena.CarrierAssault.Fs2SeekerTriangle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaFs2SeekerTriangleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	const FVector2D Origin(960.0f, 540.0f);
	const FVector2D Target(1300.0f, 380.0f);
	const float Scale = 1.0f;

	const FFs2SeekerTriangle Hidden = ComputeFs2SeekerTriangle(Origin, Target, 0.0f, false, 1.0f, Scale);
	TestFalse(TEXT("Hidden when LockProgress=0 and not locked"), Hidden.bVisible);

	const FFs2SeekerTriangle Start = ComputeFs2SeekerTriangle(Origin, Target, 0.02f, false, 0.0f, Scale);
	TestTrue(TEXT("Visible at LockProgress=0.02"), Start.bVisible);
	TestFalse(TEXT("Not locked at LockProgress=0.02"), Start.bLocked);
	TestTrue(TEXT("Starts near OriginScreen within weave radius"), FVector2D::Distance(Start.Center, Origin) < 40.0f);

	const FFs2SeekerTriangle Early = ComputeFs2SeekerTriangle(Origin, Target, 0.05f, false, 1.0f, Scale);
	const FFs2SeekerTriangle MidA = ComputeFs2SeekerTriangle(Origin, Target, 0.5f, false, 1.0f, Scale);
	const FFs2SeekerTriangle MidB = ComputeFs2SeekerTriangle(Origin, Target, 0.5f, false, 2.0f, Scale);
	TestTrue(TEXT("Spins while acquiring"), !FMath::IsNearlyEqual(MidA.AngleRad, MidB.AngleRad, 1e-3f));
	TestTrue(TEXT("Moves closer to TargetScreen as LockProgress grows"),
		FVector2D::Distance(MidA.Center, Target) < FVector2D::Distance(Early.Center, Target));

	const FFs2SeekerTriangle Locked = ComputeFs2SeekerTriangle(Origin, Target, 1.0f, true, 1.25f, Scale);
	TestTrue(TEXT("Visible when locked"), Locked.bVisible);
	TestTrue(TEXT("Locked flag set"), Locked.bLocked);
	TestTrue(TEXT("Centered on TargetScreen when locked"), Locked.Center.Equals(Target, KINDA_SMALL_NUMBER));
	TestTrue(TEXT("Apex straight up (-HALF_PI) when locked"), FMath::IsNearlyEqual(Locked.AngleRad, -HALF_PI, KINDA_SMALL_NUMBER));

	const float Edge0 = FVector2D::Distance(Locked.Vertices[0], Locked.Vertices[1]);
	const float Edge1 = FVector2D::Distance(Locked.Vertices[1], Locked.Vertices[2]);
	const float Edge2 = FVector2D::Distance(Locked.Vertices[2], Locked.Vertices[0]);
	TestTrue(TEXT("Equilateral edge 0 == edge 1"), FMath::IsNearlyEqual(Edge0, Edge1, 1e-2f));
	TestTrue(TEXT("Equilateral edge 1 == edge 2"), FMath::IsNearlyEqual(Edge1, Edge2, 1e-2f));

	for (int32 K = 0; K < 3; ++K)
	{
		const FVector2D TickVec = Locked.TickEnds[K] - Locked.TickStarts[K];
		TestTrue(TEXT("Outward tick length ~6.5*Scale"), FMath::IsNearlyEqual(TickVec.Size(), 6.5f * Scale, 1e-2f));
		const FVector2D FromCenter = Locked.TickStarts[K] - Locked.Center;
		TestTrue(TEXT("Outward tick points away from Center"), FVector2D::DotProduct(TickVec.GetSafeNormal(), FromCenter.GetSafeNormal()) > 0.99f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaTargetFilterAndFlakTest,
	"SpaceArena.CarrierAssault.TargetFilterAndFlak",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaTargetFilterAndFlakTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	// Target filter separation: enemy units vs capital ship subsystems
	TestTrue(TEXT("ShipsOnly accepts Fighter"), MatchesTargetFilter(Fighter, ETargetFilter::ShipsOnly));
	TestTrue(TEXT("ShipsOnly accepts Bomber"), MatchesTargetFilter(Bomber, ETargetFilter::ShipsOnly));
	TestTrue(TEXT("ShipsOnly accepts Torpedo"), MatchesTargetFilter(Torpedo, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects ShieldGen"), MatchesTargetFilter(ShieldGen, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects Turret"), MatchesTargetFilter(Turret, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects Core"), MatchesTargetFilter(Core, ETargetFilter::ShipsOnly));

	TestFalse(TEXT("SubsystemsOnly rejects Fighter"), MatchesTargetFilter(Fighter, ETargetFilter::SubsystemsOnly));
	TestFalse(TEXT("SubsystemsOnly rejects Bomber"), MatchesTargetFilter(Bomber, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts ShieldGen"), MatchesTargetFilter(ShieldGen, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts Turret"), MatchesTargetFilter(Turret, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts Core"), MatchesTargetFilter(Core, ETargetFilter::SubsystemsOnly));

	// Flak envelope + 6.0 * N damage attribution
	const FVector TurretPos(100000.0, 0.0, 50000.0);
	TestTrue(TEXT("Rear/above target at 200 m is in flak envelope"), IsInFlakEnvelopeCm(TurretPos, TurretPos + FVector(-18000.0, 0.0, 8000.0)));
	TestFalse(TEXT("Target at 520 m is outside flak range"), IsInFlakEnvelopeCm(TurretPos, TurretPos + FVector(-52000.0, 0.0, 0.0)));
	TestFalse(TEXT("Deep below-deck target is outside flak envelope"), IsInFlakEnvelopeCm(TurretPos, TurretPos + FVector(0.0, 0.0, -20000.0)));

	TestTrue(TEXT("6.0 dmg with 1 turret attributed to flak"), IsLikelyFlakDamage(6.0f, 1));
	TestTrue(TEXT("12.0 dmg with 2 turrets attributed to flak"), IsLikelyFlakDamage(12.0f, 2));
	TestFalse(TEXT("12.0 dmg with only 1 turret is not flak"), IsLikelyFlakDamage(12.0f, 1));
	TestFalse(TEXT("6.0 dmg with 0 turrets is not flak"), IsLikelyFlakDamage(6.0f, 0));
	TestFalse(TEXT("25.0 dmg laser/missile hit is not flak"), IsLikelyFlakDamage(25.0f, 2));

	return true;
}

#endif
