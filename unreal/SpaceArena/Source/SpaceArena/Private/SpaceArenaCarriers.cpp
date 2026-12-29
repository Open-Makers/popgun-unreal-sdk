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
#include "SpaceArenaCarrierAssault.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

DEFINE_LOG_CATEGORY_STATIC(LogSpaceArenaCarriers, Log, All);

// Stationary carriers map: Aurora (friendly, human spawn) vs Bastion (enemy), visual-only crossfire.
// All hull and turret numbers come from the hero_{aurora,bastion}7.py artwork (Blender metres);
// UE local cm = (x, -y, z) * 100 with +X as the hull bow.
namespace SpaceArenaCarriers
{
	const TCHAR* const MapName = TEXT("carriers");
	// FNV-1a 64 of "popgun-space/carriers/v4"; older servers send the name with hash 0 and stay on the legacy layout
	constexpr float HangarFillIntensity = 5.8f;
	constexpr uint64 MapHash = 0xcbdf15d948f4d94aULL;

	FVector BlenderToLocalCm(double X, double Y, double Z)
	{
		return FVector(X, -Y, Z) * 100.0;
	}

	FTransform AuroraTransform()
	{
		return FTransform(FRotator::ZeroRotator, FVector(-198500.0, -8000.0, -91500.0));
	}

	// Yaw -72 degrees turns local +X toward world -Y, so the local -Y flank (hangar side) faces Aurora
	FTransform BastionTransform()
	{
		return FTransform(FRotator(0.0, -72.0, 0.0), FVector(215500.0, 24000.0, 94500.0));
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

	bool IsInLocalBoxM(const FTransform& HullXf, const FVector& WorldPosCm, const FVector& MinM, const FVector& MaxM)
	{
		const FVector LocalM = HullXf.InverseTransformPosition(WorldPosCm) * 0.01;
		return LocalM.X >= MinM.X && LocalM.X <= MaxM.X
			&& LocalM.Y >= MinM.Y && LocalM.Y <= MaxM.Y
			&& LocalM.Z >= MinM.Z && LocalM.Z <= MaxM.Z;
	}

	// Mirrors rules-space carriers::is_in_hangar_zone in carrier-local Unreal metres
	bool IsInEitherCarrierHangarCm(const FVector& WorldPosCm)
	{
		return IsInLocalBoxM(AuroraTransform(), WorldPosCm, FVector(-148.0, -166.0, 58.0), FVector(186.0, -34.0, 152.0))
			|| IsInLocalBoxM(BastionTransform(), WorldPosCm, FVector(-130.0, -250.0, -80.0), FVector(410.0, -30.0, 90.0));
	}

	FVector TurretDeckUpDir(int32 TurretTeam)
	{
		return ((TurretTeam == 1) ? AuroraTransform() : BastionTransform()).GetUnitAxis(EAxis::Z);
	}

	constexpr double FlakRangeCm = 48000.0;

	bool PassesFlakEnvelope(const FVector& TurretPosCm, const FVector& UpDir, const FVector& TargetPosCm)
	{
		if (IsInEitherCarrierHangarCm(TargetPosCm))
		{
			return false;
		}
		const FVector Delta = TargetPosCm - TurretPosCm;
		const double DistSq = Delta.SizeSquared();
		if (DistSq > FlakRangeCm * FlakRangeCm)
		{
			return false;
		}
		const double Dist = FMath::Sqrt(DistSq);
		return Dist <= 1.0 || FVector::DotProduct(Delta, UpDir) >= -0.15 * Dist;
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

	uint32 HashMix(uint32 X)
	{
		X ^= X >> 16;
		X *= 0x85ebca6bu;
		X ^= X >> 13;
		X *= 0xc2b2ae35u;
		X ^= X >> 16;
		return X;
	}

	uint32 HashCombine(uint32 Seed, uint32 Value)
	{
		return HashMix(Seed ^ (Value + 0x9e3779b9u + (Seed << 6) + (Seed >> 2)));
	}

	// Deterministic stream in [0, 1): advances Seed, never touches global RNG state
	float NextRand(uint32& Seed)
	{
		Seed = HashMix(Seed + 0x9e3779b9u);
		return static_cast<float>(Seed >> 8) / 16777216.0f;
	}

	// Locates the exact surface of the hull flank that faces the enemy carrier
	FVector FlankTargetLocalCm(bool bTargetIsBastion, int32 Index)
	{
		static const double AuroraX[6] = { -900, -500, -100, 300, 700, 1000 };
		static const double AuroraZ[6] = { -30, -70, 10, -50, -20, -60 };
		static const double BastionX[6] = { -1000, -650, -300, 100, 500, 800 };
		static const double BastionZ[6] = { 10, -12, 20, 0, -18, 8 };
		const int32 Slot = ((Index % 6) + 6) % 6;
		const FHullStation S = bTargetIsBastion ? BastionHull().Sample(BastionX[Slot]) : AuroraHull().Sample(AuroraX[Slot]);
		const double RawZ = S.CenterZ + (bTargetIsBastion ? BastionZ[Slot] : AuroraZ[Slot]);
		// Keep every impact on the real hull plating, never in empty space above or below it
		const double Z = FMath::Clamp(RawZ, S.CenterZ - S.BottomHeight * 0.75, S.CenterZ + S.TopHeight * 0.75);
		return FVector(S.X, bTargetIsBastion ? -S.HalfWidth : S.HalfWidth, Z) * 100.0;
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
		float ImpactScale = 1.0f;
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
		Light.SpeedCmPerSec = 110000.0f;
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
		Heavy.SpeedCmPerSec = 110000.0f;
		Heavy.TracerLengthCm = 4500.0f;
		Heavy.TracerWidthCm = 420.0f;
		Heavy.MuzzleFlashCm = 2200.0f;
		Heavy.ImpactScale = 1.4f;
		Heavy.Color = BastionColor;
		for (const double X : { -390.0, -335.0, -280.0 })
		{
			const double Width = BastionHull().Sample(X).HalfWidth;
			Heavy.Groups.Add({ BlenderToLocalCm(X, Width + 48.0, 3.0) });
		}

		return { BowFlank, MidFlank, AftFlank, Deck, Heavy };
	}

	const FCarrierBattery& FlakBatterySpec(bool bBastion)
	{
		static const FCarrierBattery AuroraFlak = []()
		{
			FCarrierBattery B;
			B.bBastion = false;
			B.SpeedCmPerSec = 120000.0f;
			B.TracerLengthCm = 2600.0f;
			B.TracerWidthCm = 95.0f;
			B.MuzzleFlashCm = 900.0f;
			B.ImpactScale = 0.45f;
			B.Color = FLinearColor(0.35f, 0.85f, 1.0f);
			return B;
		}();
		static const FCarrierBattery BastionFlak = []()
		{
			FCarrierBattery B;
			B.bBastion = true;
			B.SpeedCmPerSec = 120000.0f;
			B.TracerLengthCm = 2600.0f;
			B.TracerWidthCm = 95.0f;
			B.MuzzleFlashCm = 900.0f;
			B.ImpactScale = 0.45f;
			B.Color = FLinearColor(1.0f, 0.38f, 0.14f);
			return B;
		}();
		return bBastion ? BastionFlak : AuroraFlak;
	}

	struct FCarrierShot
	{
		int32 Battery = 0;
		bool bBastion = false;
		bool bShieldHit = false;
		bool bAirburst = false;
		float AirburstScale = 0.55f;
		FVector MuzzleWorldCm = FVector::ZeroVector;
		FVector TargetWorldCm = FVector::ZeroVector;
		FVector TargetNormalWorld = FVector::UpVector;
		uint32 ImpactSeed = 0;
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
						Shot.TargetNormalWorld = EnemyXf.TransformVectorNoScale(FVector(0.0, Battery.bBastion ? 1.0 : -1.0, 0.0)).GetSafeNormal();
						Shot.ImpactSeed = HashCombine(HashCombine(HashCombine(HashCombine(static_cast<uint32>(Salvo), BatteryIndex), Group), Barrel), Round);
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
	constexpr int32 FlakTracerPoolSize = 32;
	constexpr int32 FlashPoolSize = 40;
	constexpr int32 RingPoolSize = 24;
	constexpr int32 SparkPoolSize = 64;
	constexpr int32 LightPoolSize = 8;
	constexpr int32 ScorchPoolSize = 16;
	constexpr int32 PendingBurstPoolSize = 24;
	constexpr double BackfillSec = 6.0;
	constexpr double MuzzleFlashSec = 0.18;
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

	// Shared by rings (Axis = surface normal), sparks (Axis = travel direction) and scorches (Axis = surface normal)
	struct FImpactFx
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		bool bActive = false;
		double StartSec = 0.0;
		float DurationSec = 0.5f;
		FVector Location = FVector::ZeroVector;
		FVector Axis = FVector::UpVector;
		float SizeCm = 1000.0f;
		float SpeedCmPerSec = 0.0f;
		FLinearColor Color = FLinearColor::White;
	};

	struct FLightFx
	{
		TWeakObjectPtr<UPointLightComponent> Component;
		bool bActive = false;
		double StartSec = 0.0;
		float DurationSec = 0.18f;
		FVector Location = FVector::ZeroVector;
		float RadiusCm = 6000.0f;
		FLinearColor Color = FLinearColor::White;
	};

	// Secondary micro-explosion waiting for its start time; StartSec is the fire time
	struct FPendingBurst
	{
		bool bActive = false;
		double StartSec = 0.0;
		FVector Location = FVector::ZeroVector;
		FVector Normal = FVector::UpVector;
		float Scale = 1.0f;
		uint32 Seed = 0;
	};
}

struct FCarrierBattleState
{
	TWeakObjectPtr<AActor> AuroraActor;
	TWeakObjectPtr<AActor> BastionActor;
	TWeakObjectPtr<AActor> FxActor;
	TArray<SpaceArenaCarriers::FCarrierBattery> Batteries = SpaceArenaCarriers::BuildBatteries();
	TArray<SpaceArenaCarriers::FTracerFx> Tracers;
	TArray<SpaceArenaCarriers::FTracerFx> FlakTracers;
	TArray<SpaceArenaCarriers::FFlashFx> Flashes;
	TArray<SpaceArenaCarriers::FImpactFx> Rings;
	TArray<SpaceArenaCarriers::FImpactFx> Sparks;
	TArray<SpaceArenaCarriers::FImpactFx> Scorches;
	TArray<SpaceArenaCarriers::FLightFx> Lights;
	TArray<SpaceArenaCarriers::FPendingBurst> PendingBursts;
	TArray<SpaceArenaCarriers::FCarrierShot> ShotScratch;
	SpaceArenaCarriers::FCarrierClock Clock;
	double LocalEffectSec = 0.0; // effect clock while no server clock is synced (offline, tests)
	double LastProcessedSec = 0.0;
	double LastFlakProcessedSec = -1.0;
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

	// Bright plasma engine apertures and emissive nozzle cores on capital ship sterns (no flame cones)
	void AddCarrierPlasmaEngines(AActor* Carrier, bool bBastion)
	{
		if (!Carrier || !Carrier->GetRootComponent())
		{
			return;
		}

		const FLinearColor CoreColor = bBastion
			? FLinearColor(1.0f, 0.78f, 0.45f)
			: FLinearColor(0.68f, 0.94f, 1.0f);
		const FLinearColor HaloColor = bBastion
			? FLinearColor(1.0f, 0.42f, 0.10f)
			: FLinearColor(0.14f, 0.52f, 1.0f);

		if (UStaticMeshComponent* Hull = Carrier->FindComponentByClass<UStaticMeshComponent>())
		{
			if (UStaticMesh* Mesh = Hull->GetStaticMesh())
			{
				const TArray<FStaticMaterial>& Mats = Mesh->GetStaticMaterials();
				int32 EngineSlot = INDEX_NONE;
				for (int32 i = 0; i < Mats.Num(); ++i)
				{
					if (Mats[i].MaterialSlotName.ToString().Contains(TEXT("emit_eng"), ESearchCase::IgnoreCase))
					{
						EngineSlot = i;
						break;
					}
				}
				if (EngineSlot == INDEX_NONE && Mats.Num() > 3)
				{
					EngineSlot = 3;
				}
				if (EngineSlot != INDEX_NONE)
				{
					if (UMaterialInstanceDynamic* CoreMat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(Carrier, CoreColor, 22.0f))
					{
						Hull->SetMaterial(EngineSlot, CoreMat);
					}
				}
			}
		}

		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		struct FNozzleSpec
		{
			FVector LocalM;
			FVector PlaneScale;
		};
		TArray<FNozzleSpec> Nozzles;
		if (bBastion)
		{
			Nozzles.Add({ FVector(-1454.0, 70.0, 22.0), FVector(185.0f, 98.0f, 1.0f) });
			Nozzles.Add({ FVector(-1454.0, -70.0, 22.0), FVector(185.0f, 98.0f, 1.0f) });
		}
		else
		{
			for (const double Y : { -170.0, -60.0, 60.0, 170.0 })
			{
				Nozzles.Add({ FVector(-1366.0, Y, 0.0), FVector(96.0f, 96.0f, 1.0f) });
			}
		}

		if (Assets && Assets->PlaneMesh)
		{
			for (const FNozzleSpec& Nozzle : Nozzles)
			{
				UMaterialInstanceDynamic* GlowMat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(
					Carrier, CoreColor, HaloColor, 8.5f
				);
				if (!GlowMat)
				{
					continue;
				}
				UStaticMeshComponent* Aperture = NewObject<UStaticMeshComponent>(Carrier);
				Aperture->SetMobility(EComponentMobility::Movable);
				Aperture->bDisallowNanite = true;
				Aperture->SetStaticMesh(Assets->PlaneMesh);
				Aperture->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				Aperture->SetCastShadow(false);
				Aperture->SetRelativeLocation(Nozzle.LocalM * 100.0);
				Aperture->SetRelativeRotation(FRotator(90.0f, 0.0f, 0.0f));
				Aperture->SetRelativeScale3D(Nozzle.PlaneScale);
				Aperture->SetMaterial(0, GlowMat);
				Aperture->SetupAttachment(Carrier->GetRootComponent());
				Aperture->RegisterComponent();
			}
		}

		const double LightX = bBastion ? -1480.0 : -1395.0;
		const double LightZ = bBastion ? 22.0 : 0.0;
		const double LightYs[2] = { bBastion ? -70.0 : -115.0, bBastion ? 70.0 : 115.0 };
		for (const double Y : LightYs)
		{
			UPointLightComponent* Light = NewObject<UPointLightComponent>(Carrier);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetLightColor(CoreColor);
			Light->SetIntensity(18.0f);
			Light->SetAttenuationRadius(24000.0f);
			Light->SetCastShadows(false);
			Light->bUseInverseSquaredFalloff = false;
			Light->LightFalloffExponent = 2.0f;
			Light->SetSourceRadius(4500.0f);
			Light->SetRelativeLocation(FVector(LightX, Y, LightZ) * 100.0);
			Light->SetupAttachment(Carrier->GetRootComponent());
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

	template <typename FxT>
	void HideAll(TArray<FxT>& Pool)
	{
		for (FxT& Fx : Pool)
		{
			Fx.bActive = false;
			if (auto* Comp = Fx.Component.Get())
			{
				Comp->SetVisibility(false);
			}
		}
	}

	void DeactivateAllEffects(FCarrierBattleState& State)
	{
		HideAll(State.Tracers);
		HideAll(State.FlakTracers);
		HideAll(State.Flashes);
		HideAll(State.Rings);
		HideAll(State.Sparks);
		HideAll(State.Scorches);
		HideAll(State.Lights);
		for (FPendingBurst& Burst : State.PendingBursts)
		{
			Burst.bActive = false;
		}
	}

	// Oldest-first ring buffer: a free slot, else the slot with the smallest StartSec is recycled
	template <typename FxT>
	FxT* AcquireSlot(TArray<FxT>& Pool)
	{
		FxT* Oldest = nullptr;
		for (FxT& Fx : Pool)
		{
			if (!Fx.bActive)
			{
				return &Fx;
			}
			if (!Oldest || Fx.StartSec < Oldest->StartSec)
			{
				Oldest = &Fx;
			}
		}
		return Oldest;
	}

	void StartFlash(FCarrierBattleState& State, const FVector& LocationCm, double StartSec, double DurationSec, float DiameterCm, const FLinearColor& Color)
	{
		if (FFlashFx* Flash = AcquireSlot(State.Flashes))
		{
			Flash->bActive = true;
			Flash->LocationCm = LocationCm;
			Flash->StartSec = StartSec;
			Flash->DurationSec = static_cast<float>(DurationSec);
			Flash->PeakDiameterCm = DiameterCm;
			Flash->Color = Color;
		}
	}

	void StartImpactFx(TArray<FImpactFx>& Pool, const FVector& Location, const FVector& Axis, double StartSec, float DurationSec,
		float SizeCm, float SpeedCmPerSec, const FLinearColor& Color)
	{
		if (FImpactFx* Fx = AcquireSlot(Pool))
		{
			Fx->bActive = true;
			Fx->StartSec = StartSec;
			Fx->DurationSec = DurationSec;
			Fx->Location = Location;
			Fx->Axis = Axis;
			Fx->SizeCm = SizeCm;
			Fx->SpeedCmPerSec = SpeedCmPerSec;
			Fx->Color = Color;
		}
	}

	// Unit tangent in the plane perpendicular to Normal, picked by Angle01 around the circle
	FVector TangentAround(const FVector& Normal, float Angle01)
	{
		const FVector Ref = FMath::Abs(Normal.Z) < 0.9 ? FVector::UpVector : FVector::ForwardVector;
		const FVector U = FVector::CrossProduct(Normal, Ref).GetSafeNormal();
		const FVector V = FVector::CrossProduct(Normal, U);
		const float Angle = Angle01 * UE_TWO_PI;
		return U * FMath::Cos(Angle) + V * FMath::Sin(Angle);
	}

	// Streaks leaving the surface; CosMin..CosMax is the allowed dot(dir, Normal) range
	void SpawnSparkStreaks(FCarrierBattleState& State, const FVector& Pos, const FVector& Normal, double StartSec, int32 Count,
		float CosMin, float CosMax, float Scale, const FLinearColor& Color, uint32& Seed)
	{
		for (int32 Idx = 0; Idx < Count; ++Idx)
		{
			const float CosTheta = FMath::Lerp(CosMin, CosMax, NextRand(Seed));
			const FVector Tangent = TangentAround(Normal, NextRand(Seed));
			const FVector Dir = (Normal * CosTheta + Tangent * FMath::Sqrt(1.0f - CosTheta * CosTheta)).GetSafeNormal();
			const float Length = FMath::Lerp(1200.0f, 2400.0f, NextRand(Seed)) * Scale;
			const float Speed = FMath::Lerp(6000.0f, 12000.0f, NextRand(Seed)) * Scale;
			const float Life = FMath::Lerp(0.22f, 0.34f, NextRand(Seed));
			StartImpactFx(State.Sparks, Pos, Dir, StartSec, Life, Length, Speed, Color);
		}
	}

	// One pooled spawner for salvo arrivals and the public SpawnCarrierSurfaceImpact entry point
	void SpawnSurfaceImpact(FCarrierBattleState& State, const FVector& PosCm, const FVector& Normal, bool bShieldHit, float Scale, uint32 Seed, double NowSec)
	{
		uint32 Rng = HashMix(Seed ^ 0x51ed270bu);
		if (bShieldHit)
		{
			const FLinearColor Cyan(0.45f, 0.8f, 1.0f);
			StartImpactFx(State.Rings, PosCm, Normal, NowSec, FMath::Lerp(0.40f, 0.55f, NextRand(Rng)), 7000.0f * Scale, 0.0f, Cyan);
			StartFlash(State, PosCm, NowSec, 0.14, FMath::Lerp(1200.0f, 2200.0f, NextRand(Rng)) * Scale, FLinearColor(0.3f, 0.7f, 1.0f));
			SpawnSparkStreaks(State, PosCm, Normal, NowSec, 3 + static_cast<int32>(NextRand(Rng) * 2.0f), 0.05f, 0.5f, Scale, Cyan, Rng);
			return;
		}

		const FLinearColor Amber(1.0f, 0.62f, 0.22f);
		StartFlash(State, PosCm, NowSec, 0.11, FMath::Lerp(1400.0f, 2200.0f, NextRand(Rng)) * Scale, FLinearColor(1.0f, 0.92f, 0.7f));
		SpawnSparkStreaks(State, PosCm, Normal, NowSec, 4 + static_cast<int32>(NextRand(Rng) * 3.0f), 0.4f, 1.0f, Scale, Amber, Rng);
		const int32 BurstCount = 2 + static_cast<int32>(NextRand(Rng) * 2.0f);
		for (int32 Idx = 0; Idx < BurstCount; ++Idx)
		{
			const FVector Offset = TangentAround(Normal, NextRand(Rng)) * FMath::Lerp(200.0f, 800.0f, NextRand(Rng)) * Scale;
			if (FPendingBurst* Burst = AcquireSlot(State.PendingBursts))
			{
				Burst->bActive = true;
				Burst->StartSec = NowSec + FMath::Lerp(0.05, 0.18, NextRand(Rng));
				Burst->Location = PosCm + Offset;
				Burst->Normal = Normal;
				Burst->Scale = Scale;
				Burst->Seed = HashMix(Rng + Idx);
			}
		}
		StartImpactFx(State.Rings, PosCm, Normal, NowSec, 0.45f, FMath::Lerp(4000.0f, 5500.0f, NextRand(Rng)) * Scale, 0.0f, FLinearColor(1.0f, 0.5f, 0.12f));
		if (FLightFx* Light = AcquireSlot(State.Lights))
		{
			Light->bActive = true;
			Light->StartSec = NowSec;
			Light->DurationSec = 0.18f;
			Light->Location = PosCm + Normal * 600.0f;
			Light->RadiusCm = FMath::Lerp(6000.0f, 9000.0f, NextRand(Rng)) * Scale;
			Light->Color = FLinearColor(1.0f, 0.55f, 0.2f);
		}
		StartImpactFx(State.Scorches, PosCm + Normal * 25.0f, Normal, NowSec, FMath::Lerp(3.0f, 5.0f, NextRand(Rng)),
			FMath::Lerp(600.0f, 900.0f, NextRand(Rng)) * Scale, 0.0f, FLinearColor::White);
	}

	// Mid-air AA flak detonation: flash + sparks + shockwave ring, no hull scorch decal and no point light
	void SpawnAirburstImpact(FCarrierBattleState& State, const FVector& PosCm, const FVector& Normal, bool bBastion, float Scale, uint32 Seed, double NowSec)
	{
		uint32 Rng = HashMix(Seed ^ 0x4f1a2b3du);
		const FLinearColor FlashColor = bBastion ? FLinearColor(1.0f, 0.72f, 0.35f) : FLinearColor(0.55f, 0.92f, 1.0f);
		const FLinearColor SparkColor = bBastion ? FLinearColor(1.0f, 0.45f, 0.16f) : FLinearColor(0.35f, 0.85f, 1.0f);
		const FLinearColor RingColor = bBastion ? FLinearColor(1.0f, 0.38f, 0.12f) : FLinearColor(0.30f, 0.78f, 1.0f);

		StartFlash(State, PosCm, NowSec, 0.14, FMath::Lerp(1100.0f, 1700.0f, NextRand(Rng)) * Scale, FlashColor);
		SpawnSparkStreaks(State, PosCm, Normal, NowSec, 4 + static_cast<int32>(NextRand(Rng) * 3.0f), -0.4f, 1.0f, Scale, SparkColor, Rng);
		StartImpactFx(State.Rings, PosCm, Normal, NowSec, 0.36f, FMath::Lerp(2800.0f, 4000.0f, NextRand(Rng)) * Scale, 0.0f, RingColor);
	}

	FVector DeterministicFlakOffsetCm(uint32 Seed, const FVector& Normal)
	{
		uint32 Rng = HashMix(Seed ^ 0x7a1c3f11u);
		const FVector Tangent = TangentAround(Normal, NextRand(Rng));
		const float Elev = FMath::Lerp(-0.45f, 0.65f, NextRand(Rng));
		const FVector Dir = (Tangent + Normal * Elev).GetSafeNormal();
		return Dir * FMath::Lerp(180.0f, 350.0f, NextRand(Rng));
	}

	void FireBurst(FCarrierBattleState& State, const FPendingBurst& Burst)
	{
		uint32 Rng = Burst.Seed;
		StartFlash(State, Burst.Location, Burst.StartSec, 0.1, FMath::Lerp(600.0f, 1000.0f, NextRand(Rng)) * Burst.Scale, FLinearColor(1.0f, 0.8f, 0.45f));
		SpawnSparkStreaks(State, Burst.Location, Burst.Normal, Burst.StartSec, 2, 0.4f, 1.0f, Burst.Scale * 0.6f, FLinearColor(1.0f, 0.62f, 0.22f), Rng);
	}

	void StartTracerInPool(FCarrierBattleState& State, TArray<FTracerFx>& Pool, const FCarrierShot& Shot, const FCarrierBattery& Battery,
		double NowSec, bool bRecycleOldest)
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
		FTracerFx* Slot = nullptr;
		for (FTracerFx& Tracer : Pool)
		{
			if (!Tracer.bActive)
			{
				Slot = &Tracer;
				break;
			}
			if (bRecycleOldest && (!Slot || Tracer.Shot.FireSec < Slot->Shot.FireSec))
			{
				Slot = &Tracer;
			}
		}
		if (!Slot)
		{
			return;
		}
		Slot->bActive = true;
		Slot->Shot = Shot;
		Slot->Direction = (Shot.TargetWorldCm - Shot.MuzzleWorldCm).GetSafeNormal();
		Slot->Speed = Battery.SpeedCmPerSec;
		Slot->LengthCm = Battery.TracerLengthCm;
		Slot->WidthCm = Battery.TracerWidthCm;
		Slot->Color = Battery.Color;
	}

	void StartTracer(FCarrierBattleState& State, const FCarrierShot& Shot, const FCarrierBattery& Battery, double NowSec)
	{
		StartTracerInPool(State, State.Tracers, Shot, Battery, NowSec, false);
	}

	void UpdateTracerPool(FCarrierBattleState& State, TArray<FTracerFx>& Pool, double NowSec)
	{
		for (FTracerFx& Tracer : Pool)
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
					const double ArrivalSec = Tracer.Shot.FireSec + Tracer.Shot.FlightSec;
					if (Tracer.Shot.bAirburst)
					{
						SpawnAirburstImpact(State, Tracer.Shot.TargetWorldCm, Tracer.Shot.TargetNormalWorld, Tracer.Shot.bBastion,
							Tracer.Shot.AirburstScale, Tracer.Shot.ImpactSeed, ArrivalSec);
					}
					else if (State.Batteries.IsValidIndex(Tracer.Shot.Battery))
					{
						SpawnSurfaceImpact(State, Tracer.Shot.TargetWorldCm, Tracer.Shot.TargetNormalWorld, Tracer.Shot.bShieldHit,
							State.Batteries[Tracer.Shot.Battery].ImpactScale, Tracer.Shot.ImpactSeed, ArrivalSec);
					}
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

	void UpdateTracers(FCarrierBattleState& State, double NowSec)
	{
		UpdateTracerPool(State, State.Tracers, NowSec);
		UpdateTracerPool(State, State.FlakTracers, NowSec);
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

	// Returns progress in [0, 1) or -1 after retiring the effect
	template <typename FxT>
	float ProgressOrRetire(FxT& Fx, double NowSec)
	{
		const float T = static_cast<float>((NowSec - Fx.StartSec) / Fx.DurationSec);
		if (T >= 1.0f || !Fx.Component.Get())
		{
			Fx.bActive = false;
			if (auto* Comp = Fx.Component.Get())
			{
				Comp->SetVisibility(false);
			}
			return -1.0f;
		}
		return FMath::Max(T, 0.0f);
	}

	void UpdateImpactFx(FCarrierBattleState& State, double NowSec)
	{
		for (FPendingBurst& Burst : State.PendingBursts)
		{
			if (Burst.bActive && NowSec >= Burst.StartSec)
			{
				Burst.bActive = false;
				FireBurst(State, Burst);
			}
		}
		UpdateFlashes(State, NowSec);

		for (FImpactFx& Ring : State.Rings)
		{
			const float T = Ring.bActive ? ProgressOrRetire(Ring, NowSec) : -1.0f;
			if (T < 0.0f)
			{
				continue;
			}
			const float Fade = FMath::Square(1.0f - T);
			UStaticMeshComponent* Comp = Ring.Component.Get();
			Comp->SetWorldLocationAndRotation(Ring.Location, FRotationMatrix::MakeFromZ(Ring.Axis).ToQuat());
			Comp->SetWorldScale3D(FVector(Ring.SizeCm * (0.15f + 0.85f * FMath::Sqrt(T)) / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Ring.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Ring.Color);
				Mat->SetScalarParameterValue(TEXT("Opacity"), 0.9f * Fade);
			}
		}

		for (FImpactFx& Spark : State.Sparks)
		{
			const float T = Spark.bActive ? ProgressOrRetire(Spark, NowSec) : -1.0f;
			if (T < 0.0f)
			{
				continue;
			}
			const float Age = static_cast<float>(FMath::Max(0.0, NowSec - Spark.StartSec));
			const float Length = Spark.SizeCm * (1.0f - T);
			const float Width = FMath::Max(Spark.SizeCm * 0.05f, 30.0f);
			UStaticMeshComponent* Comp = Spark.Component.Get();
			Comp->SetWorldLocationAndRotation(Spark.Location + Spark.Axis * (Spark.SpeedCmPerSec * Age), FRotationMatrix::MakeFromX(Spark.Axis).ToQuat());
			Comp->SetWorldScale3D(FVector(Length / 100.0f, Width / 100.0f, Width / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Spark.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Spark.Color);
				Mat->SetScalarParameterValue(TEXT("Glow"), 4.0f * (1.0f - T));
			}
		}

		for (FImpactFx& Scorch : State.Scorches)
		{
			const float T = Scorch.bActive ? ProgressOrRetire(Scorch, NowSec) : -1.0f;
			if (T < 0.0f)
			{
				continue;
			}
			// Molten orange cooling to a dim ember
			const FLinearColor Heat = FMath::Lerp(FLinearColor(1.0f, 0.45f, 0.1f), FLinearColor(0.25f, 0.04f, 0.0f), FMath::Sqrt(T));
			const float Intensity = FMath::Lerp(2.4f, 0.15f, T);
			UStaticMeshComponent* Comp = Scorch.Component.Get();
			Comp->SetWorldLocationAndRotation(Scorch.Location, FRotationMatrix::MakeFromZ(Scorch.Axis).ToQuat());
			Comp->SetWorldScale3D(FVector(Scorch.SizeCm / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Scorch.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Heat);
				Mat->SetVectorParameterValue(TEXT("CoreColor"), Heat);
				Mat->SetVectorParameterValue(TEXT("HaloColor"), Heat * 0.5f);
				Mat->SetScalarParameterValue(TEXT("Intensity"), Intensity);
			}
		}

		for (FLightFx& Light : State.Lights)
		{
			const float T = Light.bActive ? ProgressOrRetire(Light, NowSec) : -1.0f;
			if (T < 0.0f)
			{
				continue;
			}
			UPointLightComponent* Comp = Light.Component.Get();
			Comp->SetWorldLocation(Light.Location);
			Comp->SetLightColor(Light.Color);
			Comp->SetAttenuationRadius(Light.RadiusCm);
			Comp->SetIntensity(12.0f * FMath::Square(1.0f - T));
			Comp->SetVisibility(true);
		}
	}

	void BuildEffectPools(FCarrierBattleState& State, AActor* FxActor, const USpaceArenaVisualAssets* Assets)
	{
		auto AddFlat = [&](TArray<FImpactFx>& Pool, int32 Count, UStaticMesh* Mesh, auto MakeMaterial)
		{
			for (int32 Idx = 0; Mesh && Idx < Count; ++Idx)
			{
				UMaterialInstanceDynamic* Mat = MakeMaterial();
				if (!Mat)
				{
					break;
				}
				FImpactFx& Fx = Pool.AddDefaulted_GetRef();
				Fx.Material = Mat;
				Fx.Component = CreateFxComponent(FxActor, Mesh, Mat);
			}
		};
		AddFlat(State.Rings, RingPoolSize, Assets->PlaneMesh, [&] { return USpaceArenaVisualAssets::CreateHollowRingMaterial(FxActor, FLinearColor::White); });
		AddFlat(State.Sparks, SparkPoolSize, Assets->SphereMesh, [&] { return USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(FxActor, FLinearColor::White, 4.0f); });
		AddFlat(State.Scorches, ScorchPoolSize, Assets->PlaneMesh, [&]
		{
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(FxActor, FLinearColor::White, FLinearColor::White);
			return Mat ? Mat : USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(FxActor, FLinearColor::White, 1.0f);
		});

		for (int32 Idx = 0; Idx < LightPoolSize; ++Idx)
		{
			UPointLightComponent* Light = NewObject<UPointLightComponent>(FxActor);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetCastShadows(false);
			Light->bUseInverseSquaredFalloff = false;
			Light->LightFalloffExponent = 2.0f;
			Light->SetVisibility(false);
			Light->SetupAttachment(FxActor->GetRootComponent());
			Light->RegisterComponent();
			State.Lights.AddDefaulted_GetRef().Component = Light;
		}
		State.PendingBursts.SetNum(PendingBurstPoolSize);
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
	SpaceArenaCarriers::AddCarrierPlasmaEngines(CarrierBattle->AuroraActor.Get(), false);
	CarrierBattle->BastionActor = SpaceArenaCarriers::SpawnCarrierActor(World, SpaceArenaCarriers::BastionTransform(), TEXT("bastion"));
	SpaceArenaCarriers::AddCarrierPlasmaEngines(CarrierBattle->BastionActor.Get(), true);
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
	auto InitTracerPool = [FxActor, Assets](TArray<SpaceArenaCarriers::FTracerFx>& Pool, int32 Count)
	{
		for (int32 Idx = 0; Idx < Count; ++Idx)
		{
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(FxActor, FLinearColor::White, 2.4f);
			if (!Mat)
			{
				break;
			}
			SpaceArenaCarriers::FTracerFx& Tracer = Pool.AddDefaulted_GetRef();
			Tracer.Material = Mat;
			Tracer.Component = SpaceArenaCarriers::CreateFxComponent(FxActor, Assets->SphereMesh, Mat);
		}
	};
	InitTracerPool(CarrierBattle->Tracers, SpaceArenaCarriers::TracerPoolSize);
	InitTracerPool(CarrierBattle->FlakTracers, SpaceArenaCarriers::FlakTracerPoolSize);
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
	SpaceArenaCarriers::BuildEffectPools(*CarrierBattle, FxActor, Assets);
}

void ASpaceArenaGameMode::SpawnCarrierSurfaceImpact(const FVector& PosCm, const FVector& NormalUe, bool bShieldHit, float Scale, uint32 Seed)
{
	if (!bCarriersLayout || !CarrierBattle.IsValid() || !CarrierBattle->FxActor.IsValid())
	{
		return;
	}
	FCarrierBattleState& State = *CarrierBattle;
	const FVector Normal = NormalUe.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
	const double NowSec = State.Clock.bValid ? State.Clock.SyncedSec : State.LocalEffectSec;
	SpaceArenaCarriers::SpawnSurfaceImpact(State, PosCm, Normal, bShieldHit, FMath::Clamp(Scale, 0.2f, 3.0f), Seed, NowSec);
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
		if (State.bHaveProcessed)
		{
			DeactivateAllEffects(State);
			State.bHaveProcessed = false;
		}
		State.LastFlakProcessedSec = -1.0;
		State.LocalEffectSec += DeltaSeconds;
		UpdateImpactFx(State, State.LocalEffectSec);
		return;
	}
	const double NowSec = State.Clock.SyncedSec;
	if (bJumped || !State.bHaveProcessed)
	{
		DeactivateAllEffects(State);
		// Look back one flight time so shells already in the air are shown to late joiners
		State.LastProcessedSec = NowSec - BackfillSec;
		State.LastFlakProcessedSec = NowSec;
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
		if (Pawn)
		{
			// Carrier AA fire thins out as its turret subsystems are destroyed
			const FCarrierAssaultHud& Battle = Pawn->GetAssaultHud();
			const int32 Team = Shot.bBastion ? 2 : 1;
			if (Battle.TurretTotal[Team] > 0
				&& (Battle.TurretAlive[Team] == 0 || static_cast<int32>(Shot.ImpactSeed % static_cast<uint32>(Battle.TurretTotal[Team])) >= Battle.TurretAlive[Team]))
			{
				continue;
			}
		}
		StartTracer(State, Shot, State.Batteries[Shot.Battery], NowSec);
	}

	// Visible AA flak tracers + mid-air airbursts from alive [1] TURRET entities
	if (Pawn && Client && Client->IsConnected() && !Pawn->GetAssaultHud().bRoundOver && !State.FlakTracers.IsEmpty())
	{
		const double FlakPeriodSec = 15.0 / FMath::Max(1.0, TickHz);
		if (State.LastFlakProcessedSec < 0.0)
		{
			State.LastFlakProcessedSec = NowSec;
		}
		if (NowSec - State.LastFlakProcessedSec > FlakPeriodSec * 2.0)
		{
			State.LastFlakProcessedSec = NowSec - FlakPeriodSec * 2.0;
		}
		if (State.LastFlakProcessedSec + FlakPeriodSec <= NowSec)
		{
			const TArray<FPopgunEntity> Entities = Client->GetEntities();
			TArray<const FPopgunEntity*> Turrets;
			TArray<const FPopgunEntity*> OtherFighters;
			for (const FPopgunEntity& E : Entities)
			{
				if (!E.bAlive)
				{
					continue;
				}
				if (E.Character == SpaceArenaAssault::Turret)
				{
					Turrets.Add(&E);
				}
				else if (!E.bIsOwn && E.Character <= SpaceArenaAssault::Bomber)
				{
					OtherFighters.Add(&E);
				}
			}
			Turrets.Sort([](const FPopgunEntity& A, const FPopgunEntity& B) { return A.Id < B.Id; });

			const bool bLocalPlayerAlive = !Pawn->IsLocalDead() && Pawn->GetLocalTeam() != 0;
			const int32 LocalTeam = Pawn->GetLocalTeam();
			const FVector LocalPosCm = Pawn->GetActorLocation();

			while (State.LastFlakProcessedSec + FlakPeriodSec <= NowSec)
			{
				State.LastFlakProcessedSec += FlakPeriodSec;
				const double StepSec = State.LastFlakProcessedSec;
				const uint32 StepIndex = static_cast<uint32>(FMath::Max<int64>(0, FMath::RoundToInt64(StepSec / FlakPeriodSec)));

				for (const FPopgunEntity* Turret : Turrets)
				{
					const FVector UpDir = TurretDeckUpDir(Turret->Team);
					const FVector MuzzleCm = Turret->PositionCm + UpDir * 400.0;
					const FVector LosStartCm = Turret->PositionCm + UpDir * 200.0;
					const bool bBastionTurret = (Turret->Team == 2);
					const FCarrierBattery& FlakSpec = FlakBatterySpec(bBastionTurret);

					auto FireFlakAt = [&](const FVector& TargetPosCm, uint32 TargetSalt) -> bool
					{
						if (!PassesFlakEnvelope(Turret->PositionCm, UpDir, TargetPosCm))
						{
							return false;
						}
						FVector HitCm, HitNormal;
						int32 HitTeam = 0;
						if (RaycastCarrierHull(LosStartCm, TargetPosCm, HitCm, HitNormal, HitTeam))
						{
							return false;
						}
						const uint32 Seed = HashMix(static_cast<uint32>(Turret->Id) ^ (StepIndex * 2654435761u) ^ TargetSalt);
						const FVector BurstPosCm = TargetPosCm + DeterministicFlakOffsetCm(Seed, UpDir);
						const double DistCm = FVector::Dist(MuzzleCm, BurstPosCm);

						FCarrierShot FlakShot;
						FlakShot.Battery = -1;
						FlakShot.bBastion = bBastionTurret;
						FlakShot.bShieldHit = false;
						FlakShot.bAirburst = true;
						FlakShot.AirburstScale = FlakSpec.ImpactScale;
						FlakShot.MuzzleWorldCm = MuzzleCm;
						FlakShot.TargetWorldCm = BurstPosCm;
						FlakShot.TargetNormalWorld = (MuzzleCm - BurstPosCm).GetSafeNormal(UE_SMALL_NUMBER, UpDir);
						FlakShot.ImpactSeed = Seed;
						FlakShot.FireSec = StepSec;
						FlakShot.FlightSec = FMath::Max(0.05f, static_cast<float>(DistCm / FlakSpec.SpeedCmPerSec));
						StartTracerInPool(State, State.FlakTracers, FlakShot, FlakSpec, NowSec, true);
						return true;
					};

					// Local player always takes priority so AA flak visibly tracks the predicted ship
					if (bLocalPlayerAlive && LocalTeam != Turret->Team)
					{
						FireFlakAt(LocalPosCm, 0x10ca1u);
					}

					// Secondary barrel: closest other valid enemy fighter/bomber (tie-break by Entity.Id)
					const FPopgunEntity* BestOther = nullptr;
					double BestDistSq = TNumericLimits<double>::Max();
					for (const FPopgunEntity* Fighter : OtherFighters)
					{
						if (Fighter->Team == Turret->Team)
						{
							continue;
						}
						if (!PassesFlakEnvelope(Turret->PositionCm, UpDir, Fighter->PositionCm))
						{
							continue;
						}
						const double DistSq = FVector::DistSquared(Turret->PositionCm, Fighter->PositionCm);
						if (!BestOther || DistSq < BestDistSq || (DistSq == BestDistSq && Fighter->Id < BestOther->Id))
						{
							FVector HitCm, HitNormal;
							int32 HitTeam = 0;
							if (!RaycastCarrierHull(LosStartCm, Fighter->PositionCm, HitCm, HitNormal, HitTeam))
							{
								BestOther = Fighter;
								BestDistSq = DistSq;
							}
						}
					}
					if (BestOther)
					{
						FireFlakAt(BestOther->PositionCm, static_cast<uint32>(BestOther->Id));
					}
				}
			}
		}
	}

	UpdateTracers(State, NowSec);
	UpdateImpactFx(State, NowSec);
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
	TestTrue(TEXT("Aurora first sphere center"), Chains[0].PositionCm.Equals(FVector(-198500.0 - 120000.0, -8000.0 - 15000.0, -91500.0 - 4800.0), 0.5));
	TestEqual(TEXT("Aurora grid radius"), Chains[0].RadiusCm, 10700.0f);
	TestTrue(TEXT("Aurora bow cap center and radius"), Chains[52].PositionCm.Equals(FVector(-198500.0 + 130000.0, -8000.0, -91500.0 - 4800.0), 0.5) && Chains[52].RadiusCm == 10000.0f);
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

	TestEqual(TEXT("Map hash is the v4 FNV-1a of popgun-space/carriers/v4"), MapHash, 0xcbdf15d948f4d94aULL);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierSurfaceImpactTest,
	"SpaceArena.Carriers.SurfaceImpacts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierSurfaceImpactTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;
	for (const bool bTargetBastion : { false, true })
	{
		const FHullProfile& Hull = bTargetBastion ? BastionHull() : AuroraHull();
		for (int32 Index = 0; Index < 12; ++Index)
		{
			const FVector Local = FlankTargetLocalCm(bTargetBastion, Index) / 100.0;
			const FHullStation S = Hull.Sample(Local.X);
			TestTrue(TEXT("Flank target Z stays within the hull height"), Local.Z >= S.CenterZ - S.BottomHeight && Local.Z <= S.CenterZ + S.TopHeight);
			TestTrue(TEXT("Flank target Y stays within the hull width"), FMath::Abs(Local.Y) <= S.HalfWidth + UE_KINDA_SMALL_NUMBER);
		}
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Transient world"), World))
	{
		return false;
	}
	auto MakeState = [World](FCarrierBattleState& State)
	{
		AActor* Fx = World->SpawnActor<AActor>();
		USceneComponent* Root = NewObject<USceneComponent>(Fx);
		Fx->SetRootComponent(Root);
		Root->RegisterComponent();
		BuildEffectPools(State, Fx, GetDefault<USpaceArenaVisualAssets>());
		State.FxActor = Fx;
		return Fx;
	};
	FCarrierBattleState A;
	FCarrierBattleState B;
	FCarrierBattleState C;
	AActor* FxA = MakeState(A);
	MakeState(B);
	MakeState(C);
	const FVector Pos(1000.0, 2000.0, 3000.0);
	const FVector Normal(0.0, 1.0, 0.0);
	SpawnSurfaceImpact(A, Pos, Normal, false, 1.0f, 77u, 5.0);
	SpawnSurfaceImpact(B, Pos, Normal, false, 1.0f, 77u, 5.0);
	SpawnSurfaceImpact(C, Pos, Normal, false, 1.0f, 78u, 5.0);
	TestTrue(TEXT("Hull impact emits sparks"), !A.Sparks.IsEmpty() && A.Sparks[0].bActive);
	bool bSame = true;
	bool bDiffer = false;
	for (int32 Idx = 0; Idx < A.Sparks.Num(); ++Idx)
	{
		bSame &= A.Sparks[Idx].Axis == B.Sparks[Idx].Axis && A.Sparks[Idx].SpeedCmPerSec == B.Sparks[Idx].SpeedCmPerSec;
		bDiffer |= A.Sparks[Idx].Axis != C.Sparks[Idx].Axis;
		if (A.Sparks[Idx].bActive)
		{
			TestTrue(TEXT("Hull sparks fly out along the normal cone"), FVector::DotProduct(A.Sparks[Idx].Axis, Normal) > 0.35);
		}
	}
	for (int32 Idx = 0; Idx < A.PendingBursts.Num(); ++Idx)
	{
		bSame &= A.PendingBursts[Idx].bActive == B.PendingBursts[Idx].bActive && A.PendingBursts[Idx].Location == B.PendingBursts[Idx].Location
			&& A.PendingBursts[Idx].StartSec == B.PendingBursts[Idx].StartSec;
		bDiffer |= A.PendingBursts[Idx].Location != C.PendingBursts[Idx].Location;
	}
	TestTrue(TEXT("Same seed gives identical impact state"), bSame);
	TestTrue(TEXT("Different seed varies the impact"), bDiffer);

	const int32 ComponentCount = FxA->GetComponents().Num();
	for (int32 Idx = 0; Idx < 200; ++Idx)
	{
		SpawnSurfaceImpact(A, Pos, Normal, (Idx & 1) != 0, 1.0f, static_cast<uint32>(Idx), 5.0 + Idx * 0.001);
	}
	TestEqual(TEXT("Impacts never add components"), FxA->GetComponents().Num(), ComponentCount);
	TestTrue(TEXT("Pools stay at fixed capacity"), A.Sparks.Num() == SparkPoolSize && A.Rings.Num() == RingPoolSize
		&& A.Scorches.Num() == ScorchPoolSize && A.Lights.Num() == LightPoolSize && A.PendingBursts.Num() == PendingBurstPoolSize);
	for (const FLightFx& Light : A.Lights)
	{
		TestTrue(TEXT("Impact lights never cast shadows"), Light.Component.IsValid() && !Light.Component->CastShadows);
	}

	World->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierFlakAirburstTest,
	"SpaceArena.Carriers.FlakAirburst",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierFlakAirburstTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;

	// Hangar zone parity with rules-space carriers::is_in_hangar_zone
	const FVector AuroraHangarInside = AuroraTransform().TransformPosition(FVector(0.0, -100.0, 100.0) * 100.0);
	const FVector AuroraHangarOutside = AuroraTransform().TransformPosition(FVector(0.0, 0.0, 300.0) * 100.0);
	const FVector BastionHangarInside = BastionTransform().TransformPosition(FVector(140.0, -150.0, 0.0) * 100.0);
	TestTrue(TEXT("Aurora hangar box detected"), IsInEitherCarrierHangarCm(AuroraHangarInside));
	TestFalse(TEXT("Open space outside Aurora hangar"), IsInEitherCarrierHangarCm(AuroraHangarOutside));
	TestTrue(TEXT("Bastion hangar box detected"), IsInEitherCarrierHangarCm(BastionHangarInside));

	const FVector TurretPos = AuroraTransform().TransformPosition(FVector(0.0, 0.0, 180.0) * 100.0);
	const FVector UpDir = TurretDeckUpDir(1);
	TestFalse(TEXT("Hangar target excluded from flak envelope"), PassesFlakEnvelope(TurretPos, UpDir, AuroraHangarInside));
	TestTrue(TEXT("In-range target above deck passes flak envelope"), PassesFlakEnvelope(TurretPos, UpDir, TurretPos + UpDir * 20000.0));
	TestFalse(TEXT("Out-of-range target rejected by flak envelope"), PassesFlakEnvelope(TurretPos, UpDir, TurretPos + UpDir * 50000.0));
	TestFalse(TEXT("Deep below-deck target rejected by flak envelope"), PassesFlakEnvelope(TurretPos, UpDir, TurretPos - UpDir * 20000.0));

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Transient world"), World))
	{
		return false;
	}
	FCarrierBattleState State;
	AActor* Fx = World->SpawnActor<AActor>();
	USceneComponent* Root = NewObject<USceneComponent>(Fx);
	Fx->SetRootComponent(Root);
	Root->RegisterComponent();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	for (int32 Idx = 0; Idx < FlakTracerPoolSize; ++Idx)
	{
		FTracerFx& Tracer = State.FlakTracers.AddDefaulted_GetRef();
		Tracer.Component = CreateFxComponent(Fx, Assets->SphereMesh, nullptr);
	}
	for (int32 Idx = 0; Idx < FlashPoolSize; ++Idx)
	{
		FFlashFx& Flash = State.Flashes.AddDefaulted_GetRef();
		Flash.Component = CreateFxComponent(Fx, Assets->SphereMesh, nullptr);
	}
	BuildEffectPools(State, Fx, Assets);
	State.FxActor = Fx;

	FCarrierShot Shot;
	Shot.Battery = -1;
	Shot.bBastion = true;
	Shot.bAirburst = true;
	Shot.AirburstScale = 0.55f;
	Shot.MuzzleWorldCm = TurretPos + UpDir * 150.0;
	Shot.TargetWorldCm = TurretPos + UpDir * 18000.0;
	Shot.TargetNormalWorld = -UpDir;
	Shot.ImpactSeed = 12345u;
	Shot.FireSec = 10.0;
	Shot.FlightSec = 0.25f;

	StartTracerInPool(State, State.FlakTracers, Shot, FlakBatterySpec(true), 10.02, true);
	TestTrue(TEXT("Airburst flak tracer activated in dedicated pool"), State.FlakTracers[0].bActive);
	UpdateTracers(State, 10.10);
	TestTrue(TEXT("Airburst flak tracer stays active in flight"), State.FlakTracers[0].bActive);

	// Advance past FlightSec: must spawn airburst flash/ring/sparks, never scorches or lights, never index Batteries[-1]
	UpdateTracers(State, 10.30);
	TestFalse(TEXT("Airburst flak tracer deactivates on arrival"), State.FlakTracers[0].bActive);
	const bool bHasFlash = State.Flashes.ContainsByPredicate([](const FFlashFx& F) { return F.bActive; });
	const bool bHasRing = State.Rings.ContainsByPredicate([](const FImpactFx& R) { return R.bActive; });
	const bool bHasSpark = State.Sparks.ContainsByPredicate([](const FImpactFx& Sp) { return Sp.bActive; });
	const bool bHasScorch = State.Scorches.ContainsByPredicate([](const FImpactFx& Sc) { return Sc.bActive; });
	const bool bHasLight = State.Lights.ContainsByPredicate([](const FLightFx& L) { return L.bActive; });
	TestTrue(TEXT("Airburst spawns flash"), bHasFlash);
	TestTrue(TEXT("Airburst spawns ring"), bHasRing);
	TestTrue(TEXT("Airburst spawns sparks"), bHasSpark);
	TestFalse(TEXT("Airburst does not spawn hull scorches"), bHasScorch);
	TestFalse(TEXT("Airburst does not consume salvo point lights"), bHasLight);

	World->DestroyWorld(false);
	return true;
}

#endif
