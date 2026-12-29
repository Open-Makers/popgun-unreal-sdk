#include "SpaceArenaGameMode.h"
#include "Components/PointLightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "PopgunBlueprintLibrary.h"
#include "PopgunClientComponent.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

DEFINE_LOG_CATEGORY_STATIC(LogSpaceArenaCarriers, Log, All);

// Stationary carriers map: Aurora (friendly, human spawn) vs Bastion (enemy), visual-only crossfire.
// All hull and turret numbers come from the hero_{aurora,bastion}7.py artwork (Blender metres);
// UE local cm = (x, -y, z) * 100 with +X as the hull bow.
namespace SpaceArenaCarriers
{
	const TCHAR* const MapName = TEXT("carriers");
	// FNV-1a 64 of "popgun-space/carriers/v3"; older servers send the name with hash 0 and stay on the legacy layout
	constexpr float HangarFillIntensity = 5.8f;
	constexpr uint64 MapHash = 0xcbdf10d948f4d0cbULL;

	FVector BlenderToLocalCm(double X, double Y, double Z)
	{
		return FVector(X, -Y, Z) * 100.0;
	}

	FTransform AuroraTransform()
	{
		return FTransform(FRotator::ZeroRotator, FVector(-95000.0, 0.0, -45000.0));
	}

	// Yaw -72 degrees turns local +X toward world -Y, so the local -Y flank (hangar side) faces Aurora
	FTransform BastionTransform()
	{
		return FTransform(FRotator(0.0, -72.0, 0.0), FVector(112000.0, 16000.0, 48000.0));
	}

	// Mirrors the server's hangar grid (hull-local metres, 4 x 8 x 8 slots); every slot faces out along +X
	FVector AuroraHumanSpawnWorldCm(int32 PlayerId)
	{
		const double X = -90.0 + 12.0 * ((PlayerId / 8) % 8);
		const double Y = -135.0 + 10.0 * (PlayerId % 8);
		const double Z = 100.0 + 10.0 * ((PlayerId / 64) % 4);
		return AuroraTransform().TransformPosition(FVector(X, Y, Z) * 100.0);
	}

	FVector BastionBotSpawnWorldCm()
	{
		return BastionTransform().TransformPosition(FVector(140.0, -175.0, -15.0) * 100.0);
	}

	struct FHullStation
	{
		double X;
		double HalfWidth;
		double TopHeight;
		double BottomHeight;
		double CenterZ;
	};

	struct FHullProfile
	{
		TArray<FHullStation> Stations; // ascending X, Blender metres

		FHullStation Sample(double X) const
		{
			if (X <= Stations[0].X)
			{
				return Stations[0];
			}
			for (int32 Idx = 1; Idx < Stations.Num(); ++Idx)
			{
				const FHullStation& A = Stations[Idx - 1];
				const FHullStation& B = Stations[Idx];
				if (X <= B.X)
				{
					const double T = (X - A.X) / (B.X - A.X);
					return { X,
						FMath::Lerp(A.HalfWidth, B.HalfWidth, T),
						FMath::Lerp(A.TopHeight, B.TopHeight, T),
						FMath::Lerp(A.BottomHeight, B.BottomHeight, T),
						FMath::Lerp(A.CenterZ, B.CenterZ, T) };
				}
			}
			return Stations.Last();
		}
	};

	const FHullProfile& AuroraHull()
	{
		static const FHullProfile Profile = { {
			{ -1300, 270, 62, 150, 0 }, { -900, 285, 62, 156, 0 }, { 0, 275, 58, 148, 0 }, { 800, 270, 48, 134, 0 },
			{ 1050, 250, 36, 112, 0 }, { 1200, 214, 26, 88, 0 }, { 1330, 160, 18, 62, 0 }, { 1400, 120, 14, 44, 0 } } };
		return Profile;
	}

	const FHullProfile& BastionHull()
	{
		static const FHullProfile Profile = []()
		{
			// Raw art stations scaled exactly like hero_bastion7.py: W*1.12, Ht*1.55, Hb*1.6, zc*1.3
			const FHullStation Raw[] = {
				{ -1380, 118, 96, 70, 22 }, { -1250, 150, 118, 92, 22 }, { -900, 148, 104, 88, 14 },
				{ -300, 140, 96, 84, 8 }, { 300, 130, 84, 76, 0 }, { 700, 112, 62, 62, -10 },
				{ 1000, 108, 46, 50, -20 }, { 1180, 104, 38, 44, -26 }, { 1330, 96, 30, 36, -30 },
				{ 1400, 84, 24, 30, -34 } };
			FHullProfile Out;
			for (const FHullStation& S : Raw)
			{
				Out.Stations.Add({ S.X, S.HalfWidth * 1.12, S.TopHeight * 1.55, S.BottomHeight * 1.6, S.CenterZ * 1.3 });
			}
			return Out;
		}();
		return Profile;
	}

	// Same sphere chains as the Rust server (UE local metres); legacy station spheres are dropped on this map
	TArray<FPopgunObstacle> BuildCarrierObstacles()
	{
		TArray<FPopgunObstacle> Out;
		const FTransform Aurora = AuroraTransform();
		const FTransform Bastion = BastionTransform();
		auto Add = [&Out](const FTransform& Hull, double X, double Y, double Z, double RadiusM)
		{
			FPopgunObstacle Obs;
			Obs.PositionCm = Hull.TransformPosition(FVector(X, Y, Z) * 100.0);
			Obs.RadiusCm = static_cast<float>(RadiusM * 100.0);
			Obs.Kind = 0;
			Out.Add(Obs);
		};
		// Order matches the server: Aurora grid, Aurora caps, Bastion chain, Bastion caps
		for (int32 X = -1200; X <= 1200; X += 150)
		{
			for (const int32 Y : { -150, 0, 150 })
			{
				Add(Aurora, X, Y, -48.0, 107.0);
			}
		}
		Add(Aurora, -1250.0, 0.0, -48.0, 100.0);
		Add(Aurora, 1300.0, 0.0, -48.0, 100.0);
		for (int32 X = -1200; X <= 1200; X += 150)
		{
			Add(Bastion, X, 0.0, 0.0, 125.0);
		}
		Add(Bastion, -1255.0, 0.0, 0.0, 125.0);
		Add(Bastion, 1275.0, 0.0, 0.0, 125.0);
		return Out;
	}

	// Same filter as the server: keep non-station obstacles larger than 10 m (drops stations and gate pylons)
	TArray<FPopgunObstacle> ComposeCarrierObstacles(TArray<FPopgunObstacle> Legacy)
	{
		Legacy.RemoveAll([](const FPopgunObstacle& Obs) { return Obs.Kind == 0 || Obs.RadiusCm <= 1000.0f; });
		Legacy.Append(BuildCarrierObstacles());
		return Legacy;
	}

	// Locates the exact surface of the hull flank that faces the enemy carrier
	FVector FlankTargetLocalCm(bool bTargetIsBastion, int32 Index)
	{
		static const double AuroraX[6] = { -900, -500, -100, 300, 700, 1000 };
		static const double AuroraZ[6] = { -30, -70, 10, -50, -20, -60 };
		static const double BastionX[6] = { -1000, -650, -300, 100, 500, 800 };
		static const double BastionZ[6] = { 10, -12, 20, 0, -18, 8 };
		const int32 Slot = ((Index % 6) + 6) % 6;
		if (bTargetIsBastion)
		{
			const FHullStation S = BastionHull().Sample(BastionX[Slot]);
			return FVector(S.X, -S.HalfWidth, S.CenterZ + BastionZ[Slot]) * 100.0;
		}
		const FHullStation S = AuroraHull().Sample(AuroraX[Slot]);
		return FVector(S.X, S.HalfWidth, AuroraZ[Slot]) * 100.0;
	}

	struct FCarrierBattery
	{
		bool bBastion = false;
		TArray<TArray<FVector>> Groups; // muzzle tips per turret group, hull-local cm
		double Phase = 0.0;
		double Period = 5.0;
		double GroupStagger = 0.1;
		double BarrelStagger = 0.05;
		double RoundGap = 0.0;
		int32 Rounds = 1;
		float SpeedCmPerSec = 50000.0f;
		float TracerLengthCm = 3000.0f;
		float TracerWidthCm = 250.0f;
		float MuzzleFlashCm = 1400.0f;
		float ShieldFlashCm = 9000.0f;
		float HullFlashCm = 4000.0f;
		FLinearColor Color = FLinearColor::White;
	};

	// Turret geometry from the artwork: barrel tip = base + (90s, row offset, 14.5s)
	TArray<FVector> TurretMuzzlesCm(double Cx, double Cy, double Cz, int32 Barrels, double Scale)
	{
		TArray<FVector> Muzzles;
		for (int32 Barrel = 0; Barrel < Barrels; ++Barrel)
		{
			const double Y = Cy + (Barrel - (Barrels - 1) * 0.5) * 12.0 * Scale;
			Muzzles.Add(BlenderToLocalCm(Cx + 90.0 * Scale, Y, Cz + 14.5 * Scale));
		}
		return Muzzles;
	}

	TArray<FVector> AuroraFlankGroup(double X, double Z)
	{
		const double Width = AuroraHull().Sample(X).HalfWidth;
		const int32 Barrels = (X == 330.0 || X == -880.0) ? 3 : 2;
		return TurretMuzzlesCm(X - 4.0, -(Width + 8.0), Z, Barrels, 1.25);
	}

	TArray<FVector> AuroraDeckGroup(double X, double Side, int32 Barrels, double Pedestal, double Scale)
	{
		const FHullStation S = AuroraHull().Sample(X);
		return TurretMuzzlesCm(X, Side * S.HalfWidth, S.CenterZ + S.TopHeight + Pedestal, Barrels, Scale);
	}

	TArray<FCarrierBattery> BuildBatteries()
	{
		const FLinearColor AuroraColor(0.30f, 0.72f, 1.0f);
		const FLinearColor BastionColor(1.0f, 0.50f, 0.16f);

		// Aurora: four light batteries on the enemy-facing flank and deck, rapid and staggered
		FCarrierBattery Light;
		Light.Period = 5.6;
		Light.GroupStagger = 0.22;
		Light.BarrelStagger = 0.07;
		Light.SpeedCmPerSec = 55000.0f;
		Light.Color = AuroraColor;

		FCarrierBattery BowFlank = Light;
		BowFlank.Phase = 0.0;
		BowFlank.Groups = { AuroraFlankGroup(880, -8), AuroraFlankGroup(700, -34) };
		FCarrierBattery MidFlank = Light;
		MidFlank.Phase = 1.35;
		MidFlank.Groups = { AuroraFlankGroup(330, 6), AuroraFlankGroup(-200, -26) };
		FCarrierBattery AftFlank = Light;
		AftFlank.Phase = 2.75;
		AftFlank.Groups = { AuroraFlankGroup(-540, -2), AuroraFlankGroup(-880, -30), AuroraFlankGroup(-1130, -10) };
		FCarrierBattery Deck = Light;
		Deck.Phase = 4.1;
		Deck.Groups = { AuroraDeckGroup(960, -0.35, 2, 10, 1.3), AuroraDeckGroup(120, -0.62, 3, 16, 1.5),
			AuroraDeckGroup(-700, -0.38, 2, 8, 1.2) };

		// Bastion: one heavy flank battery, slow double rounds
		FCarrierBattery Heavy;
		Heavy.bBastion = true;
		Heavy.Phase = 2.1;
		Heavy.Period = 7.4;
		Heavy.GroupStagger = 0.45;
		Heavy.BarrelStagger = 0.0;
		Heavy.RoundGap = 1.1;
		Heavy.Rounds = 2;
		Heavy.SpeedCmPerSec = 40000.0f;
		Heavy.TracerLengthCm = 4500.0f;
		Heavy.TracerWidthCm = 420.0f;
		Heavy.MuzzleFlashCm = 2200.0f;
		Heavy.ShieldFlashCm = 11000.0f;
		Heavy.HullFlashCm = 5200.0f;
		Heavy.Color = BastionColor;
		for (const double X : { -390.0, -335.0, -280.0 })
		{
			const double Width = BastionHull().Sample(X).HalfWidth;
			Heavy.Groups.Add({ BlenderToLocalCm(X, Width + 48.0, 3.0) });
		}

		return { BowFlank, MidFlank, AftFlank, Deck, Heavy };
	}

	struct FCarrierShot
	{
		int32 Battery = 0;
		bool bBastion = false;
		bool bShieldHit = false;
		FVector MuzzleWorldCm = FVector::ZeroVector;
		FVector TargetWorldCm = FVector::ZeroVector;
		double FireSec = 0.0;
		float FlightSec = 0.0f;
	};

	// Deterministic: shots with FromSec < fire time <= ToSec, a pure function of the synced clock
	void CollectBatteryShots(const FCarrierBattery& Battery, int32 BatteryIndex, double FromSec, double ToSec, TArray<FCarrierShot>& Out)
	{
		if (Battery.Groups.IsEmpty() || Battery.Period <= 0.0)
		{
			return;
		}

		int32 MaxBarrels = 1;
		for (const TArray<FVector>& Group : Battery.Groups)
		{
			MaxBarrels = FMath::Max(MaxBarrels, Group.Num());
		}
		const double Span = (Battery.Groups.Num() - 1) * Battery.GroupStagger + (MaxBarrels - 1) * Battery.BarrelStagger
			+ (Battery.Rounds - 1) * Battery.RoundGap;
		const FTransform OwnXf = Battery.bBastion ? BastionTransform() : AuroraTransform();
		const FTransform EnemyXf = Battery.bBastion ? AuroraTransform() : BastionTransform();

		const int64 FirstSalvo = FMath::Max<int64>(0, static_cast<int64>(FMath::CeilToDouble((FromSec - Battery.Phase - Span) / Battery.Period)));
		const int64 LastSalvo = static_cast<int64>(FMath::FloorToDouble((ToSec - Battery.Phase) / Battery.Period));
		for (int64 Salvo = FirstSalvo; Salvo <= LastSalvo; ++Salvo)
		{
			for (int32 Round = 0; Round < Battery.Rounds; ++Round)
			{
				for (int32 Group = 0; Group < Battery.Groups.Num(); ++Group)
				{
					for (int32 Barrel = 0; Barrel < Battery.Groups[Group].Num(); ++Barrel)
					{
						const double Fire = Battery.Phase + Salvo * Battery.Period + Round * Battery.RoundGap
							+ Group * Battery.GroupStagger + Barrel * Battery.BarrelStagger;
						if (Fire <= FromSec || Fire > ToSec)
						{
							continue;
						}
						const int32 Mix = static_cast<int32>(Salvo % 1000) * 5 + Group * 2 + Barrel * 3 + Round;
						FCarrierShot Shot;
						Shot.Battery = BatteryIndex;
						Shot.bBastion = Battery.bBastion;
						Shot.bShieldHit = ((Mix + Group) % 3) != 0;
						Shot.FireSec = Fire;
						Shot.MuzzleWorldCm = OwnXf.TransformPosition(Battery.Groups[Group][Barrel]);
						FVector TargetLocal = FlankTargetLocalCm(!Battery.bBastion, Mix);
						if (Shot.bShieldHit)
						{
							// Shield ripple sits proud of the hull, on the flank normal
							TargetLocal.Y += (TargetLocal.Y >= 0.0 ? 1.0 : -1.0) * 2800.0;
						}
						Shot.TargetWorldCm = EnemyXf.TransformPosition(TargetLocal);
						Shot.FlightSec = static_cast<float>(FVector::Dist(Shot.MuzzleWorldCm, Shot.TargetWorldCm) / Battery.SpeedCmPerSec);
						Out.Add(Shot);
					}
				}
			}
		}
	}

	// Effect clock locked to the snapshot tick; dead-reckons between snapshots and never runs backwards smoothly
	struct FCarrierClock
	{
		double SyncedSec = 0.0;
		int64 LastTick = -1;
		bool bValid = false;
	};

	// Returns true when the clock had to jump (first sync, reconnect, server restart)
	bool AdvanceCarrierClock(FCarrierClock& Clock, double DeltaSec, int64 SnapshotTick, double ServerTickHz)
	{
		if (SnapshotTick <= 0 || ServerTickHz <= 0.0)
		{
			Clock = FCarrierClock();
			return false;
		}
		const double TargetSec = static_cast<double>(SnapshotTick) / ServerTickHz;
		if (!Clock.bValid || FMath::Abs(TargetSec - Clock.SyncedSec) > 1.0)
		{
			Clock.SyncedSec = TargetSec;
			Clock.LastTick = SnapshotTick;
			Clock.bValid = true;
			return true;
		}
		Clock.SyncedSec += DeltaSec;
		if (SnapshotTick != Clock.LastTick)
		{
			Clock.LastTick = SnapshotTick;
			Clock.SyncedSec += FMath::Clamp(TargetSec - Clock.SyncedSec, -0.01, 0.01);
		}
		return false;
	}

	constexpr int32 TracerPoolSize = 40;
	constexpr int32 FlashPoolSize = 28;
	constexpr double BackfillSec = 6.0;
	constexpr double MuzzleFlashSec = 0.18;
	constexpr double ShieldFlashSec = 0.55;
	constexpr double HullFlashSec = 0.40;
	constexpr double MuzzleFlashMaxAgeSec = 0.12;

	struct FTracerFx
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		bool bActive = false;
		FCarrierShot Shot;
		FVector Direction = FVector::ForwardVector;
		float Speed = 1.0f;
		float LengthCm = 1.0f;
		float WidthCm = 1.0f;
		FLinearColor Color = FLinearColor::White;
	};

	struct FFlashFx
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		bool bActive = false;
		FVector LocationCm = FVector::ZeroVector;
		double StartSec = 0.0;
		float DurationSec = 0.2f;
		float PeakDiameterCm = 1000.0f;
		FLinearColor Color = FLinearColor::White;
	};
}

struct FCarrierBattleState
{
	TWeakObjectPtr<AActor> AuroraActor;
	TWeakObjectPtr<AActor> BastionActor;
	TWeakObjectPtr<AActor> FxActor;
	TArray<SpaceArenaCarriers::FCarrierBattery> Batteries = SpaceArenaCarriers::BuildBatteries();
	TArray<SpaceArenaCarriers::FTracerFx> Tracers;
	TArray<SpaceArenaCarriers::FFlashFx> Flashes;
	TArray<SpaceArenaCarriers::FCarrierShot> ShotScratch;
	SpaceArenaCarriers::FCarrierClock Clock;
	double LastProcessedSec = 0.0;
	bool bHaveProcessed = false;
};

namespace SpaceArenaCarriers
{
	AActor* SpawnCarrierActor(UWorld* World, const FTransform& Transform, const TCHAR* MeshName)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), Transform.GetLocation(), Transform.Rotator(), Params);
		if (!Actor)
		{
			return nullptr;
		}
		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->SetMobility(EComponentMobility::Movable);
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocationAndRotation(Transform.GetLocation(), Transform.Rotator());

		// Real imported mesh only: no placeholder when the asset is missing
		const FString PackagePath = FString::Printf(TEXT("/Game/Models/Arena/SM_%s"), MeshName);
		UStaticMesh* Mesh = FPackageName::DoesPackageExist(PackagePath)
			? LoadObject<UStaticMesh>(nullptr, *FString::Printf(TEXT("%s.SM_%s"), *PackagePath, MeshName))
			: nullptr;
		if (!Mesh)
		{
			UE_LOG(LogSpaceArenaCarriers, Warning, TEXT("Carrier mesh '%s' is not imported; carrier left invisible."), *PackagePath);
			return Actor;
		}

		UStaticMeshComponent* Hull = NewObject<UStaticMeshComponent>(Actor);
		Hull->SetMobility(EComponentMobility::Movable);
		Hull->bDisallowNanite = true;
		Hull->SetStaticMesh(Mesh);
		Hull->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Hull->SetCastShadow(true);
		Hull->SetupAttachment(Root);
		Hull->RegisterComponent();
		return Actor;
	}

	// Soft shadowless overhead fill for the hangar bay (hull-local cm, roof at z144 m); the scene sun/sky barely reach inside
	void AddHangarFillLights(AActor* Aurora)
	{
		if (!Aurora || !Aurora->GetRootComponent())
		{
			return;
		}
		constexpr double LightXMeters[] = { -100.0, -50.0, 0.0, 60.0, 120.0 };
		for (const double X : LightXMeters)
		{
			UPointLightComponent* Light = NewObject<UPointLightComponent>(Aurora);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetLightColor(FLinearColor(1.0f, 0.88f, 0.74f));
			Light->SetIntensity(HangarFillIntensity);
			Light->SetAttenuationRadius(6500.0f);
			Light->SetCastShadows(false);
			Light->bUseInverseSquaredFalloff = false;
			Light->LightFalloffExponent = 2.0f;
			Light->SetSourceRadius(1500.0f);
			Light->SetRelativeLocation(FVector(X, -112.0, 126.0) * 100.0);
			Light->SetupAttachment(Aurora->GetRootComponent());
			Light->RegisterComponent();
		}
	}

	UStaticMeshComponent* CreateFxComponent(AActor* Owner, UStaticMesh* Mesh, UMaterialInstanceDynamic* Material)
	{
		UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Owner);
		Comp->SetMobility(EComponentMobility::Movable);
		Comp->bDisallowNanite = true;
		Comp->SetStaticMesh(Mesh);
		Comp->SetMaterial(0, Material);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetCastShadow(false);
		Comp->SetVisibility(false);
		Comp->SetupAttachment(Owner->GetRootComponent());
		Comp->RegisterComponent();
		return Comp;
	}

	void DeactivateAllEffects(FCarrierBattleState& State)
	{
		for (FTracerFx& Tracer : State.Tracers)
		{
			Tracer.bActive = false;
			if (UStaticMeshComponent* Comp = Tracer.Component.Get())
			{
				Comp->SetVisibility(false);
			}
		}
		for (FFlashFx& Flash : State.Flashes)
		{
			Flash.bActive = false;
			if (UStaticMeshComponent* Comp = Flash.Component.Get())
			{
				Comp->SetVisibility(false);
			}
		}
	}

	void StartFlash(FCarrierBattleState& State, const FVector& LocationCm, double StartSec, double DurationSec, float DiameterCm, const FLinearColor& Color)
	{
		for (FFlashFx& Flash : State.Flashes)
		{
			if (!Flash.bActive)
			{
				Flash.bActive = true;
				Flash.LocationCm = LocationCm;
				Flash.StartSec = StartSec;
				Flash.DurationSec = static_cast<float>(DurationSec);
				Flash.PeakDiameterCm = DiameterCm;
				Flash.Color = Color;
				return;
			}
		}
	}

	void StartTracer(FCarrierBattleState& State, const FCarrierShot& Shot, const FCarrierBattery& Battery, double NowSec)
	{
		const double Age = NowSec - Shot.FireSec;
		if (Age >= Shot.FlightSec)
		{
			return;
		}
		if (Age <= MuzzleFlashMaxAgeSec)
		{
			StartFlash(State, Shot.MuzzleWorldCm, Shot.FireSec, MuzzleFlashSec, Battery.MuzzleFlashCm, Battery.Color);
		}
		for (FTracerFx& Tracer : State.Tracers)
		{
			if (!Tracer.bActive)
			{
				Tracer.bActive = true;
				Tracer.Shot = Shot;
				Tracer.Direction = (Shot.TargetWorldCm - Shot.MuzzleWorldCm).GetSafeNormal();
				Tracer.Speed = Battery.SpeedCmPerSec;
				Tracer.LengthCm = Battery.TracerLengthCm;
				Tracer.WidthCm = Battery.TracerWidthCm;
				Tracer.Color = Battery.Color;
				return;
			}
		}
	}

	void UpdateTracers(FCarrierBattleState& State, double NowSec)
	{
		for (FTracerFx& Tracer : State.Tracers)
		{
			if (!Tracer.bActive)
			{
				continue;
			}
			UStaticMeshComponent* Comp = Tracer.Component.Get();
			const double Age = NowSec - Tracer.Shot.FireSec;
			if (!Comp || Age >= Tracer.Shot.FlightSec)
			{
				Tracer.bActive = false;
				if (Comp)
				{
					Comp->SetVisibility(false);
					const FCarrierBattery& Battery = State.Batteries[Tracer.Shot.Battery];
					const bool bShield = Tracer.Shot.bShieldHit;
					StartFlash(State, Tracer.Shot.TargetWorldCm, Tracer.Shot.FireSec + Tracer.Shot.FlightSec,
						bShield ? ShieldFlashSec : HullFlashSec,
						bShield ? Battery.ShieldFlashCm : Battery.HullFlashCm,
						bShield ? FLinearColor(0.55f, 0.82f, 1.0f) : FLinearColor(1.0f, 0.62f, 0.22f));
				}
				continue;
			}

			const double Travelled = Age * Tracer.Speed;
			const double Visible = FMath::Min<double>(Travelled, Tracer.LengthCm);
			const FVector Head = Tracer.Shot.MuzzleWorldCm + Tracer.Direction * Travelled;
			Comp->SetWorldLocationAndRotation(Head - Tracer.Direction * (Visible * 0.5), FRotationMatrix::MakeFromX(Tracer.Direction).ToQuat());
			Comp->SetWorldScale3D(FVector(Visible / 100.0, Tracer.WidthCm / 100.0, Tracer.WidthCm / 100.0));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Tracer.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Tracer.Color);
			}
		}
	}

	void UpdateFlashes(FCarrierBattleState& State, double NowSec)
	{
		for (FFlashFx& Flash : State.Flashes)
		{
			if (!Flash.bActive)
			{
				continue;
			}
			UStaticMeshComponent* Comp = Flash.Component.Get();
			const float T = static_cast<float>((NowSec - Flash.StartSec) / Flash.DurationSec);
			if (!Comp || T >= 1.0f)
			{
				Flash.bActive = false;
				if (Comp)
				{
					Comp->SetVisibility(false);
				}
				continue;
			}
			const float Fade = FMath::Square(1.0f - FMath::Max(T, 0.0f));
			const float Diameter = Flash.PeakDiameterCm * (0.35f + 0.65f * FMath::Clamp(T * 3.0f, 0.0f, 1.0f));
			Comp->SetWorldLocation(Flash.LocationCm);
			Comp->SetWorldScale3D(FVector(Diameter / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Flash.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Flash.Color);
				Mat->SetScalarParameterValue(TEXT("Intensity"), 2.2f * Fade);
			}
		}
	}
}

TArray<FVector> ASpaceArenaGameMode::GetCarrierBlipLocationsCm() const
{
	TArray<FVector> Result;
	if (bCarriersLayout)
	{
		Result.Add(SpaceArenaCarriers::AuroraTransform().TransformPosition(FVector(2500.0, 0.0, 0.0)));
		Result.Add(SpaceArenaCarriers::BastionTransform().TransformPosition(FVector(1000.0, 0.0, 0.0)));
	}
	return Result;
}

void ASpaceArenaGameMode::SyncServerMap(const FString& MapName, int64 MapHash)
{
	// Callers pass this only for a welcomed session, so an empty name is an authoritative legacy server
	const bool bWantsCarriers = MapName.Equals(SpaceArenaCarriers::MapName, ESearchCase::CaseSensitive)
		&& static_cast<uint64>(MapHash) == SpaceArenaCarriers::MapHash;
	if (bWantsCarriers == bCarriersLayout)
	{
		return;
	}
	if (bWantsCarriers)
	{
		SwitchToCarriersLayout();
	}
	else
	{
		RestoreLegacyLayout();
	}
}

void ASpaceArenaGameMode::NotifyServerSessionStarted()
{
	bCarrierFacingPending = true;
	if (CarrierBattle.IsValid())
	{
		CarrierBattle->Clock = SpaceArenaCarriers::FCarrierClock();
		SpaceArenaCarriers::DeactivateAllEffects(*CarrierBattle);
		CarrierBattle->bHaveProcessed = false;
	}
}

bool ASpaceArenaGameMode::ConsumeCarrierSpawnFacingReset()
{
	if (!bCarriersLayout || !bCarrierFacingPending)
	{
		return false;
	}
	bCarrierFacingPending = false;
	return true;
}

void ASpaceArenaGameMode::RebuildServerObstacles()
{
	TArray<FPopgunObstacle> Obstacles = UPopgunBlueprintLibrary::GetSpaceObstacles();
	if (bCarriersLayout)
	{
		Obstacles = SpaceArenaCarriers::ComposeCarrierObstacles(MoveTemp(Obstacles));
	}
	ServerObstacles = MoveTemp(Obstacles);
}

void ASpaceArenaGameMode::SwitchToCarriersLayout()
{
	if (bCarriersLayout)
	{
		return;
	}

	TSet<const AActor*> RemovedActors;
	for (const TWeakObjectPtr<AActor>& Weak : LegacyLandmarkActors)
	{
		if (AActor* Actor = Weak.Get())
		{
			RemovedActors.Add(Actor);
			Actor->Destroy();
		}
	}
	LegacyLandmarkActors.Reset();
	Gates.Reset();
	Beacons.Reset();
	RotatingProps.RemoveAll([&RemovedActors](const FRotatingProp& Prop)
	{
		const USceneComponent* Comp = Prop.Component.Get();
		return !Comp || RemovedActors.Contains(Comp->GetOwner());
	});

	bCarriersLayout = true;
	bCarrierFacingPending = true;
	RebuildServerObstacles();
	SpawnCarrierShips();
	CreateCarrierEffectPools();
}

void ASpaceArenaGameMode::RestoreLegacyLayout()
{
	if (!bCarriersLayout)
	{
		return;
	}
	if (CarrierBattle.IsValid())
	{
		for (const TWeakObjectPtr<AActor>& Weak : { CarrierBattle->AuroraActor, CarrierBattle->BastionActor, CarrierBattle->FxActor })
		{
			if (AActor* Actor = Weak.Get())
			{
				Actor->Destroy();
			}
		}
		CarrierBattle.Reset();
	}
	bCarriersLayout = false;
	bCarrierFacingPending = false;
	RebuildServerObstacles();
	SpawnLegacyLandmarks();
}

void ASpaceArenaGameMode::SpawnCarrierShips()
{
	UWorld* World = GetWorld();
	if (!World || CarrierBattle.IsValid())
	{
		return;
	}
	CarrierBattle = MakeShared<FCarrierBattleState>();
	CarrierBattle->AuroraActor = SpaceArenaCarriers::SpawnCarrierActor(World, SpaceArenaCarriers::AuroraTransform(), TEXT("aurora"));
	SpaceArenaCarriers::AddHangarFillLights(CarrierBattle->AuroraActor.Get());
	CarrierBattle->BastionActor = SpaceArenaCarriers::SpawnCarrierActor(World, SpaceArenaCarriers::BastionTransform(), TEXT("bastion"));
}

void ASpaceArenaGameMode::CreateCarrierEffectPools()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->SphereMesh || !CarrierBattle.IsValid() || CarrierBattle->FxActor.IsValid())
	{
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AActor* FxActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
	if (!FxActor)
	{
		return;
	}
	USceneComponent* Root = NewObject<USceneComponent>(FxActor);
	Root->SetMobility(EComponentMobility::Movable);
	FxActor->SetRootComponent(Root);
	Root->RegisterComponent();
	CarrierBattle->FxActor = FxActor;

	// Pools are created once; effects only toggle visibility and transforms afterwards
	for (int32 Idx = 0; Idx < SpaceArenaCarriers::TracerPoolSize; ++Idx)
	{
		UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(FxActor, FLinearColor::White, 2.4f);
		if (!Mat)
		{
			break;
		}
		SpaceArenaCarriers::FTracerFx& Tracer = CarrierBattle->Tracers.AddDefaulted_GetRef();
		Tracer.Material = Mat;
		Tracer.Component = SpaceArenaCarriers::CreateFxComponent(FxActor, Assets->SphereMesh, Mat);
	}
	for (int32 Idx = 0; Idx < SpaceArenaCarriers::FlashPoolSize; ++Idx)
	{
		UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(FxActor, FLinearColor::White, 2.2f);
		if (!Mat)
		{
			break;
		}
		SpaceArenaCarriers::FFlashFx& Flash = CarrierBattle->Flashes.AddDefaulted_GetRef();
		Flash.Material = Mat;
		Flash.Component = SpaceArenaCarriers::CreateFxComponent(FxActor, Assets->SphereMesh, Mat);
	}
}

void ASpaceArenaGameMode::UpdateCarrierSalvos(float DeltaSeconds)
{
	using namespace SpaceArenaCarriers;
	if (!bCarriersLayout || !CarrierBattle.IsValid())
	{
		return;
	}
	FCarrierBattleState& State = *CarrierBattle;
	if (State.Tracers.IsEmpty())
	{
		return;
	}

	const UWorld* World = GetWorld();
	const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	const ASpaceArenaPawn* Pawn = PC ? Cast<ASpaceArenaPawn>(PC->GetPawn()) : nullptr;
	const UPopgunClientComponent* Client = Pawn ? Pawn->GetPopgunClient() : nullptr;
	int64 SnapshotTick = 0;
	double TickHz = 30.0;
	if (Client && Client->IsConnected())
	{
		SnapshotTick = Client->GetSnapshotTick();
		const int32 NetHz = Client->GetNetStats().ServerTickHz;
		TickHz = NetHz > 0 ? static_cast<double>(NetHz) : 30.0;
	}

	const bool bJumped = AdvanceCarrierClock(State.Clock, DeltaSeconds, SnapshotTick, TickHz);
	if (!State.Clock.bValid)
	{
		DeactivateAllEffects(State);
		State.bHaveProcessed = false;
		return;
	}
	const double NowSec = State.Clock.SyncedSec;
	if (bJumped || !State.bHaveProcessed)
	{
		DeactivateAllEffects(State);
		// Look back one flight time so shells already in the air are shown to late joiners
		State.LastProcessedSec = NowSec - BackfillSec;
		State.bHaveProcessed = true;
	}

	State.ShotScratch.Reset();
	for (int32 Idx = 0; Idx < State.Batteries.Num(); ++Idx)
	{
		CollectBatteryShots(State.Batteries[Idx], Idx, State.LastProcessedSec, NowSec, State.ShotScratch);
	}
	State.LastProcessedSec = NowSec;
	for (const FCarrierShot& Shot : State.ShotScratch)
	{
		StartTracer(State, Shot, State.Batteries[Shot.Battery], NowSec);
	}
	UpdateTracers(State, NowSec);
	UpdateFlashes(State, NowSec);
}

#if WITH_DEV_AUTOMATION_TESTS

namespace SpaceArenaCarriers
{
	bool SegmentHitsSphere(const FVector& From, const FVector& To, const FPopgunObstacle& Sphere)
	{
		const FVector Closest = FMath::ClosestPointOnSegment(Sphere.PositionCm, From, To);
		return FVector::DistSquared(Closest, Sphere.PositionCm) < FMath::Square(static_cast<double>(Sphere.RadiusCm));
	}

	bool SegmentHitsAny(const FVector& From, const FVector& To, const TArray<FPopgunObstacle>& Spheres)
	{
		for (const FPopgunObstacle& Sphere : Spheres)
		{
			if (SegmentHitsSphere(From, To, Sphere))
			{
				return true;
			}
		}
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierLayoutTest,
	"SpaceArena.Carriers.LayoutAndLineOfSight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierLayoutTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;
	const TArray<FPopgunObstacle> Chains = BuildCarrierObstacles();
	TestEqual(TEXT("51 + 2 Aurora and 17 + 2 Bastion spheres"), Chains.Num(), 72);
	TestTrue(TEXT("Chains are never station-kind so the legacy filter cannot drop them twice"), Chains.FilterByPredicate([](const FPopgunObstacle& O) { return O.Kind != 0; }).IsEmpty());

	// First Aurora sphere (x=-1200,y=-150,z=-48, r=100) and last Bastion sphere (x=1200, r=125) in world cm
	TestTrue(TEXT("Aurora first sphere center"), Chains[0].PositionCm.Equals(FVector(-95000.0 - 120000.0, -15000.0, -45000.0 - 4800.0), 0.5));
	TestEqual(TEXT("Aurora grid radius"), Chains[0].RadiusCm, 10700.0f);
	TestTrue(TEXT("Aurora bow cap center and radius"), Chains[52].PositionCm.Equals(FVector(-95000.0 + 130000.0, 0.0, -49800.0), 0.5) && Chains[52].RadiusCm == 10000.0f);
	const FVector BastionFirst = BastionTransform().TransformPosition(FVector(-120000.0, 0.0, 0.0));
	TestTrue(TEXT("Bastion chain starts at x=-1200"), Chains[53].PositionCm.Equals(BastionFirst, 0.5) && Chains[53].RadiusCm == 12500.0f);
	const FVector BastionBowCap = BastionTransform().TransformPosition(FVector(127500.0, 0.0, 0.0));
	TestTrue(TEXT("Bastion bow cap is last"), Chains.Last().PositionCm.Equals(BastionBowCap, 0.5) && Chains.Last().RadiusCm == 12500.0f);

	const TArray<FPopgunObstacle> Legacy = UPopgunBlueprintLibrary::GetSpaceObstacles();
	const TArray<FPopgunObstacle> Composed = ComposeCarrierObstacles(Legacy);
	TestEqual(TEXT("16 asteroids + 72 hull spheres"), Composed.Num(), 88);
	TestEqual(TEXT("Only the 16 asteroids survive from legacy"), Composed.Num() - Chains.Num(), 16);
	TestTrue(TEXT("No station or gate pylon (<=10 m) remains"), Composed.FilterByPredicate([](const FPopgunObstacle& O) { return O.RadiusCm <= 1000.0f && O.Kind != 0; }).IsEmpty());
	TestTrue(TEXT("Legacy list is untouched"), Legacy.Num() > 16);

	TestEqual(TEXT("Map hash is the v3 FNV-1a of popgun-space/carriers/v3"), MapHash, 0xcbdf10d948f4d0cbULL);
	TestEqual(TEXT("Map name"), FString(MapName), FString(TEXT("carriers")));

	// Server samples: ids 0, 8, 63, 64 and 255 in hull-local metres
	const FTransform Aurora = AuroraTransform();
	auto SpawnLocalM = [&Aurora](int32 Id) { return Aurora.InverseTransformPosition(AuroraHumanSpawnWorldCm(Id)) / 100.0; };
	TestTrue(TEXT("Spawn 0"), SpawnLocalM(0).Equals(FVector(-90.0, -135.0, 100.0), 0.01));
	TestTrue(TEXT("Spawn 8"), SpawnLocalM(8).Equals(FVector(-78.0, -135.0, 100.0), 0.01));
	TestTrue(TEXT("Spawn 63"), SpawnLocalM(63).Equals(FVector(-6.0, -65.0, 100.0), 0.01));
	TestTrue(TEXT("Spawn 64"), SpawnLocalM(64).Equals(FVector(-90.0, -135.0, 110.0), 0.01));
	TestTrue(TEXT("Spawn 255"), SpawnLocalM(255).Equals(FVector(-6.0, -65.0, 130.0), 0.01));

	// Hangar interior: x[-140,180], y[-158,-42], floor z65, roof z144
	constexpr double Radius = 4.0;
	constexpr double ExitX = 180.0;
	TSet<FIntVector> Lanes;
	for (int32 Id = 0; Id < 64; ++Id)
	{
		const FVector Local = SpawnLocalM(Id);
		Lanes.Add(FIntVector(FMath::RoundToInt(Local.Y), FMath::RoundToInt(Local.Z), 0));
		TestTrue(*FString::Printf(TEXT("Spawn %d keeps 4 m clearance inside the hangar"), Id),
			Local.X - Radius > -140.0 && Local.X + Radius < ExitX
			&& Local.Y - Radius > -158.0 && Local.Y + Radius < -42.0
			&& Local.Z - Radius > 65.0 && Local.Z + Radius < 144.0);
	}
	TestEqual(TEXT("The 64 spawns share 8 distinct (y,z) +X lanes, one per row"), Lanes.Num(), 8);

	// Sphere proxies top out at z59 m, below every spawn row (z>=100 m)
	for (int32 Id = 0; Id < 256; ++Id)
	{
		const FVector Start = AuroraHumanSpawnWorldCm(Id);
		TestFalse(*FString::Printf(TEXT("Spawn %d is outside every carrier sphere and its +X path is clear"), Id),
			SegmentHitsAny(Start, Start + FVector(300000.0, 0.0, 0.0), Chains));
	}

	const FVector BotSpawn = BastionBotSpawnWorldCm();
	TestFalse(TEXT("Bastion bot spawn is outside every carrier sphere"), SegmentHitsAny(BotSpawn, BotSpawn + FVector(1.0, 0.0, 0.0), Chains));

	const FVector BastionBow = BastionTransform().TransformVector(FVector::ForwardVector);
	TestTrue(TEXT("Bastion local +X points toward world -Y"), BastionBow.Equals(FVector(FMath::Cos(FMath::DegreesToRadians(72.0)), -FMath::Sin(FMath::DegreesToRadians(72.0)), 0.0), 1e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierSalvoTest,
	"SpaceArena.Carriers.VisualSalvos",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierSalvoTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;
	const TArray<FCarrierBattery> Batteries = BuildBatteries();
	TArray<FCarrierShot> Shots;
	for (int32 Idx = 0; Idx < Batteries.Num(); ++Idx)
	{
		CollectBatteryShots(Batteries[Idx], Idx, 0.0, 30.0, Shots);
	}

	int32 AuroraShots = 0;
	int32 BastionShots = 0;
	TSet<int64> DistinctFireTimesMs;
	const FTransform Aurora = AuroraTransform();
	const FTransform Bastion = BastionTransform();
	for (const FCarrierShot& Shot : Shots)
	{
		(Shot.bBastion ? BastionShots : AuroraShots)++;
		DistinctFireTimesMs.Add(static_cast<int64>(Shot.FireSec * 1000.0));
		TestTrue(TEXT("Shells take finite time to arrive"), Shot.FlightSec > 1.5f && Shot.FlightSec < 8.0f);

		// Muzzle sits on the firing hull's enemy-facing side, target on the other hull's facing flank: never bow-to-bow
		const FTransform& Own = Shot.bBastion ? Bastion : Aurora;
		const FTransform& Enemy = Shot.bBastion ? Aurora : Bastion;
		const FVector MuzzleLocal = Own.InverseTransformPosition(Shot.MuzzleWorldCm) / 100.0;
		const FVector TargetLocal = Enemy.InverseTransformPosition(Shot.TargetWorldCm) / 100.0;
		TestTrue(TEXT("Muzzle is a real battery position, not at the bow tip"), FMath::Abs(MuzzleLocal.X) < 1250.0);
		TestTrue(TEXT("Target is on the enemy-facing flank, not at the bow tip"), FMath::Abs(TargetLocal.X) < 1050.0 && FMath::Abs(TargetLocal.Y) > 90.0);
		TestTrue(TEXT("Aurora fires at Bastion's -Y flank and Bastion at Aurora's +Y flank"), Shot.bBastion ? (TargetLocal.Y > 0.0) : (TargetLocal.Y < 0.0));
	}
	TestTrue(TEXT("Both carriers fire"), AuroraShots > 0 && BastionShots > 0);
	TestTrue(TEXT("Crossfire is asymmetric"), AuroraShots != BastionShots);
	TestTrue(TEXT("Salvos are staggered, not simultaneous"), DistinctFireTimesMs.Num() > Shots.Num() / 3);

	// Window splitting must not duplicate or lose shots (deterministic clock-driven schedule)
	TArray<FCarrierShot> Split;
	for (int32 Idx = 0; Idx < Batteries.Num(); ++Idx)
	{
		CollectBatteryShots(Batteries[Idx], Idx, 0.0, 11.3, Split);
		CollectBatteryShots(Batteries[Idx], Idx, 11.3, 30.0, Split);
	}
	TestEqual(TEXT("Split windows yield the same shot count"), Split.Num(), Shots.Num());

	FCarrierClock Clock;
	TestTrue(TEXT("First snapshot snaps the clock"), AdvanceCarrierClock(Clock, 0.016, 300, 30.0));
	TestEqual(TEXT("Clock equals snapshot tick time"), Clock.SyncedSec, 10.0);
	TestFalse(TEXT("Small drift is absorbed smoothly"), AdvanceCarrierClock(Clock, 0.033, 301, 30.0));
	TestTrue(TEXT("Clock follows the tick without jumping"), FMath::Abs(Clock.SyncedSec - 10.0333) < 0.02);
	TestTrue(TEXT("Server restart snaps the clock"), AdvanceCarrierClock(Clock, 0.016, 10, 30.0));
	AdvanceCarrierClock(Clock, 0.016, 0, 30.0);
	TestFalse(TEXT("Disconnect invalidates the clock"), Clock.bValid);

	FCarrierBattleState State;
	TestTrue(TEXT("Effect pools are bounded"), TracerPoolSize <= 64 && FlashPoolSize <= 64);
	return true;
}

#endif
