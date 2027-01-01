#include "SpaceArenaGameMode.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/PointLightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "PopgunBlueprintLibrary.h"
#include "PopgunClientComponent.h"
#include "PopgunNativeApi.h"
#include "popgun_coords_math.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaCarrierAssault.h"
#include "SpaceArenaCarrierBatteries.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

DEFINE_LOG_CATEGORY_STATIC(LogSpaceArenaCarriers, Log, All);

// Stationary carriers map: Aurora (friendly, human spawn) vs Bastion (enemy).
// Hull profile numbers come from the hero_{aurora,bastion}7.py artwork (Blender metres).
namespace SpaceArenaCarriers
{
	constexpr float HangarFillIntensity = 5.8f;

	FTransform AuroraTransform()
	{
		return FTransform(
			FRotator(0.0, SpaceArenaAssault::CarrierYawDeg(1), 0.0),
			SpaceArenaAssault::CarrierOriginCm(1)
		);
	}

	// Yaw -72 degrees turns local +X toward world -Y, so the local -Y flank (hangar side) faces Aurora
	FTransform BastionTransform()
	{
		return FTransform(
			FRotator(0.0, SpaceArenaAssault::CarrierYawDeg(2), 0.0),
			SpaceArenaAssault::CarrierOriginCm(2)
		);
	}

	// Mirrors rules-space carriers::human_spawn: two lateral bays x[-590,-340] and x[-920,-670], 16 x 4 x 2 slots each, facing local -Y
	FVector AuroraHumanSpawnWorldCm(int32 PlayerId)
	{
		constexpr double BayCentersX[2] = { -465.0, -795.0 };
		const uint32 Id = static_cast<uint32>(PlayerId);
		const uint32 Bay = Id & 1u;
		const uint32 Local = Id >> 1u;
		const uint32 Col = Local % 16u;
		const uint32 Row = (Local / 16u) % 4u;
		const uint32 Layer = (Local / 64u) % 2u;
		const double SignedCol = (Col % 2u == 0u)
			? static_cast<double>(Col / 2u)
			: -(static_cast<double>(Col / 2u) + 1.0);
		const double X = BayCentersX[Bay] + 12.0 * SignedCol;
		const double Y = -244.0 + 16.0 * static_cast<double>(Row);
		const double Z = -27.0 + 16.0 * static_cast<double>(Layer);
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

	// Mirrors rules-space carriers::is_in_team_hangar_zone in carrier-local Unreal metres
	bool IsInEitherCarrierHangarCm(const FVector& WorldPosCm)
	{
		return IsInLocalBoxM(AuroraTransform(), WorldPosCm, FVector(-591.0, -350.0, -51.0), FVector(-339.0, -169.0, 13.0))
			|| IsInLocalBoxM(AuroraTransform(), WorldPosCm, FVector(-921.0, -350.0, -51.0), FVector(-669.0, -169.0, 13.0))
			|| IsInLocalBoxM(BastionTransform(), WorldPosCm, FVector(-130.0, -250.0, -80.0), FVector(410.0, -30.0, 90.0));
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
			{ -1300, 270, 62, 150, 0 }, { -1260, 290, 65, 160, 0 }, { -900, 290, 65, 160, 0 },
			{ -400, 270, 65, 160, 0 }, { 100, 250, 65, 160, 0 }, { 600, 225, 65, 155, 0 },
			{ 1100, 185, 65, 150, 0 }, { 1400, 130, 65, 130, 0 }, { 1500, 80, 60, 110, 0 },
		} };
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

	uint32 HashMix(uint32 X)
	{
		X ^= X >> 16;
		X *= 0x85ebca6bu;
		X ^= X >> 13;
		X *= 0xc2b2ae35u;
		X ^= X >> 16;
		return X;
	}

	// Deterministic stream in [0, 1): advances Seed, never touches global RNG state
	float NextRand(uint32& Seed)
	{
		Seed = HashMix(Seed + 0x9e3779b9u);
		return static_cast<float>(Seed >> 8) / 16777216.0f;
	}

	constexpr int32 RingPoolSize = 24;
	constexpr int32 SparkPoolSize = 64;
	constexpr int32 LightPoolSize = 8;
	constexpr int32 ScorchPoolSize = 16;
	constexpr int32 PendingBurstPoolSize = 24;
	constexpr int32 FirePuffPoolSize = 160;
	constexpr int32 SmokePuffPoolSize = 128;
	constexpr int32 TracerPoolSize = 40;
	constexpr int32 FlashPoolSize = 40;
	constexpr float FirePuffGrowthRate = 5.0f;
	constexpr float SmokePuffGrowthRate = 1.6f;

	struct FCarrierClock
	{
		bool bInitialized = false;
		int64 LastSnapshotTick = 0;
		double NowSec = 0.0;
	};

	// Deterministic server-tick clock (all clients agree on volley times)
	double AdvanceCarrierClock(FCarrierClock& Clock, float DeltaSeconds, int64 SnapshotTick, double TickHz)
	{
		const double SafeHz = TickHz > 0.0 ? TickHz : 30.0;
		if (SnapshotTick <= 0)
		{
			Clock.NowSec += DeltaSeconds;
			return Clock.NowSec;
		}
		const double TargetSec = static_cast<double>(SnapshotTick) / SafeHz;
		if (!Clock.bInitialized || SnapshotTick < Clock.LastSnapshotTick)
		{
			Clock.bInitialized = true;
			Clock.LastSnapshotTick = SnapshotTick;
			Clock.NowSec = TargetSec;
			return Clock.NowSec;
		}
		Clock.LastSnapshotTick = SnapshotTick;
		Clock.NowSec += DeltaSeconds;
		const double Drift = TargetSec - Clock.NowSec;
		if (FMath::Abs(Drift) > 0.75)
		{
			Clock.NowSec = TargetSec;
		}
		else
		{
			Clock.NowSec += Drift * FMath::Clamp(static_cast<double>(DeltaSeconds) * 6.0, 0.0, 1.0);
		}
		return Clock.NowSec;
	}

	// Impact point on the target carrier's facing flank (Aurora +Y, Bastion -Y)
	FVector FlankTargetLocalCm(bool bTargetIsBastion, uint32 Index)
	{
		const FHullProfile& Hull = bTargetIsBastion ? BastionHull() : AuroraHull();
		const uint32 Mix = HashMix(Index);
		const double XMin = bTargetIsBastion ? -1150.0 : -1100.0;
		const double XMax = bTargetIsBastion ? 1150.0 : 1200.0;
		const double X = FMath::Lerp(XMin, XMax, static_cast<double>(Mix & 0xffffu) / 65535.0);
		const FHullStation S = Hull.Sample(X);
		const double ZFrac = static_cast<double>((Mix >> 16) & 0xffffu) / 65535.0;
		const double Z = S.CenterZ + FMath::Lerp(-S.BottomHeight * 0.55, S.TopHeight * 0.7, ZFrac);
		return FVector(X, bTargetIsBastion ? -S.HalfWidth : S.HalfWidth, Z) * 100.0;
	}

	// Dim close-range impact flashes so nearby explosions do not blind the pilot (30 m -> 0.15, 150 m+ -> 1.0)
	float CameraFlashDimFactor(const FVector& PosCm, const FVector* CameraLoc)
	{
		if (!CameraLoc)
		{
			return 1.0f;
		}
		const float DistCm = static_cast<float>(FVector::Dist(PosCm, *CameraLoc));
		return FMath::Lerp(0.15f, 1.0f, FMath::SmoothStep(3000.0f, 15000.0f, DistCm));
	}

	struct FTracerFx
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		bool bActive = false;
		double StartSec = 0.0;
		float DurationSec = 2.8f;
		FVector Start = FVector::ZeroVector;
		FVector End = FVector::ZeroVector;
		FVector TargetNormal = FVector::UpVector;
		float LengthCm = 6000.0f;
		float WidthCm = 320.0f;
		float ImpactScale = 1.0f;
		uint32 ImpactSeed = 0;
		bool bShieldHit = true;
		FLinearColor Color = FLinearColor::White;
	};

	struct FFlashFx
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		TWeakObjectPtr<USceneComponent> MuzzleSocket;
		bool bActive = false;
		double StartSec = 0.0;
		float DurationSec = 0.09f;
		FVector Location = FVector::ZeroVector;
		FVector Forward = FVector::ForwardVector;
		float LengthCm = 700.0f;
		float RadiusCm = 300.0f;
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

	// Noise-shaded sphere (M_FireVolume) that grows, drifts and cools from white-hot fire to grey smoke
	struct FPuffFx
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		bool bActive = false;
		double StartSec = 0.0;
		float DurationSec = 1.0f;
		FVector Location = FVector::ZeroVector;
		FVector Velocity = FVector::ZeroVector;
		float Size0Cm = 100.0f;
		float Size1Cm = 1000.0f;
		float Heat0 = 1.0f;
		float Seed01 = 0.0f;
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

	struct FHangarForceFieldSpec
	{
		double XMinM = 0.0;
		double XMaxM = 0.0;
		double MouthYM = 0.0;
		double ZMinM = 0.0;
		double ZMaxM = 0.0;
		float PhaseRad = 0.0f;
	};

	struct FHangarFieldFx
	{
		TWeakObjectPtr<UMaterialInstanceDynamic> CurtainMaterial;
		TWeakObjectPtr<UMaterialInstanceDynamic> EdgeMaterial;
		TArray<TWeakObjectPtr<UStaticMeshComponent>> WaveGlows;
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> WaveGlowMaterials;
		float BaseCurtainIntensity = 0.07f;
		float BaseEdgeIntensity = 2.4f;
		float PhaseRad = 0.0f;
		double ZMinCm = 0.0;
		double HeightCm = 0.0;
	};

	// Soft radial glows drifting up the curtain read as a gentle energy ripple (no hard-edged geometry)
	constexpr int32 HangarWaveGlowCount = 3;
	constexpr double HangarWaveDriftHz = 0.07;
	constexpr float HangarWaveGlowIntensity = 0.16f;
	constexpr double HangarWaveHeightFrac = 0.5;
}

struct FCarrierBattleState
{
	TWeakObjectPtr<AActor> AuroraActor;
	TWeakObjectPtr<AActor> BastionActor;
	TWeakObjectPtr<AActor> FxActor;
	TWeakObjectPtr<UStaticMeshComponent> HullMesh[3];
	TWeakObjectPtr<UMaterialInstanceDynamic> ShieldOverlayMat[3];
	float ShieldOverlayIntensity[3] = { 0.0f, 1.0f, 1.0f };
	float ShieldOverlayHitPulse[3] = { 0.0f, 0.0f, 0.0f };
	FVector ShieldHitPosLocal[3] = { FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector };
	double LastCrossfireShieldPulseSec[3] = { -100.0, -100.0, -100.0 };
	bool bShieldOverlayApplied[3] = { false, false, false };
	TArray<SpaceArenaCarriers::FCarrierTurretState> Batteries;
	TArray<SpaceArenaCarriers::FTracerFx> Tracers;
	TArray<SpaceArenaCarriers::FFlashFx> Flashes;
	TArray<SpaceArenaCarriers::FImpactFx> Rings;
	TArray<SpaceArenaCarriers::FImpactFx> Sparks;
	TArray<SpaceArenaCarriers::FImpactFx> Scorches;
	TArray<SpaceArenaCarriers::FLightFx> Lights;
	TArray<SpaceArenaCarriers::FPuffFx> FirePuffs;
	TArray<SpaceArenaCarriers::FPuffFx> SmokePuffs;
	TArray<SpaceArenaCarriers::FPendingBurst> PendingBursts;
	TArray<SpaceArenaCarriers::FHangarFieldFx> HangarFields;
	TArray<SpaceArenaCarriers::FCarrierShot> ShotScratch;
	SpaceArenaCarriers::FCarrierClock Clock;
	double LocalEffectSec = 0.0;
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

	// Soft shadowless overhead fill inside both Aurora lateral bays (hull-local cm, ceiling at z12 m); the scene sun/sky barely reach inside
	void AddHangarFillLights(AActor* Aurora)
	{
		if (!Aurora || !Aurora->GetRootComponent())
		{
			return;
		}
		constexpr double LightXMeters[] = { -540.0, -465.0, -390.0, -870.0, -795.0, -720.0 };
		for (const double X : LightXMeters)
		{
			UPointLightComponent* Light = NewObject<UPointLightComponent>(Aurora);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetLightColor(FLinearColor(1.0f, 0.88f, 0.74f));
			Light->SetIntensity(HangarFillIntensity);
			Light->SetAttenuationRadius(8500.0f);
			Light->SetCastShadows(false);
			Light->bUseInverseSquaredFalloff = false;
			Light->LightFalloffExponent = 2.0f;
			Light->SetSourceRadius(1500.0f);
			Light->SetRelativeLocation(FVector(X, -225.0, 4.0) * 100.0);
			Light->SetupAttachment(Aurora->GetRootComponent());
			Light->RegisterComponent();
		}
	}

	FHangarForceFieldSpec BastionBayForceFieldSpec()
	{
		// Matches bastion_boxes() in crates/rules-space/src/carriers.rs (x[-120, 400], mid x=140, recessed inside forward flank lip at x=400)
		const FHullProfile& Hull = BastionHull();
		const FHullStation Mid = Hull.Sample(140.0);
		const double R4 = Mid.CenterZ + Mid.TopHeight * 0.42 - 8.0;
		const double R5 = Mid.CenterZ - 0.38 * Mid.BottomHeight;
		const double MouthYM = -Hull.Sample(400.0).HalfWidth + 1.0;
		return { -120.0, 400.0, MouthYM, R4 + (R5 - R4) * 0.98, R4 + (R5 - R4) * 0.34, 3.1f };
	}

	// Purely visual two-sided additive force field (no opaque fallback, no shadows, NoCollision) across a carrier bay mouth
	void AddHangarForceField(AActor* Carrier, const FHangarForceFieldSpec& Spec, const USpaceArenaVisualAssets* Assets, TArray<FHangarFieldFx>& OutFields)
	{
		if (!Carrier || !Carrier->GetRootComponent() || !Assets || !Assets->PlaneMesh)
		{
			return;
		}
		FHangarFieldFx Fx;
		Fx.PhaseRad = Spec.PhaseRad;
		UMaterialInstanceDynamic* CurtainMat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
			Carrier, FLinearColor(0.08f, 0.44f, 1.0f), Fx.BaseCurtainIntensity);
		if (!CurtainMat)
		{
			return;
		}
		UMaterialInstanceDynamic* EdgeMat = Assets->CubeMesh
			? USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(Carrier, FLinearColor(0.24f, 0.92f, 1.0f), Fx.BaseEdgeIntensity)
			: nullptr;

		const double WidthM = Spec.XMaxM - Spec.XMinM;
		const double HeightM = Spec.ZMaxM - Spec.ZMinM;
		const double CenterX = 0.5 * (Spec.XMinM + Spec.XMaxM);
		const double CenterZ = 0.5 * (Spec.ZMinM + Spec.ZMaxM);
		// BasicShapes/Plane is 100 cm x 100 cm in XY with +Z normal: MakeFromXZ(+X, -Y) maps local X->+X (width), Y->+Z (height), Z->-Y (mouth normal)
		const FRotator CurtainRot = FRotationMatrix::MakeFromXZ(FVector::ForwardVector, FVector(0.0, -1.0, 0.0)).Rotator();

		auto AttachFieldMesh = [Carrier](UStaticMesh* Mesh, UMaterialInstanceDynamic* Mat, const FVector& RelLocCm, const FRotator& RelRot, const FVector& RelScale) -> UStaticMeshComponent*
		{
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Carrier);
			Comp->SetMobility(EComponentMobility::Movable);
			Comp->bDisallowNanite = true;
			Comp->SetStaticMesh(Mesh);
			Comp->SetMaterial(0, Mat);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			Comp->SetRelativeLocation(RelLocCm);
			Comp->SetRelativeRotation(RelRot);
			Comp->SetRelativeScale3D(RelScale);
			Comp->SetupAttachment(Carrier->GetRootComponent());
			Comp->RegisterComponent();
			return Comp;
		};

		AttachFieldMesh(Assets->PlaneMesh, CurtainMat, FVector(CenterX, Spec.MouthYM, CenterZ) * 100.0, CurtainRot, FVector(WidthM, HeightM, 1.0));

		if (EdgeMat && Assets->CubeMesh)
		{
			// Thin luminous cyan frame bars (BasicShapes/Cube is 100 cm per side, so scale in metres matches world cm)
			constexpr double EdgeThicknessM = 1.6;
			constexpr double EdgeDepthM = 1.2;
			AttachFieldMesh(Assets->CubeMesh, EdgeMat, FVector(CenterX, Spec.MouthYM, Spec.ZMaxM - EdgeThicknessM * 0.5) * 100.0, FRotator::ZeroRotator, FVector(WidthM, EdgeDepthM, EdgeThicknessM));
			AttachFieldMesh(Assets->CubeMesh, EdgeMat, FVector(CenterX, Spec.MouthYM, Spec.ZMinM + EdgeThicknessM * 0.5) * 100.0, FRotator::ZeroRotator, FVector(WidthM, EdgeDepthM, EdgeThicknessM));
			AttachFieldMesh(Assets->CubeMesh, EdgeMat, FVector(Spec.XMinM + EdgeThicknessM * 0.5, Spec.MouthYM, CenterZ) * 100.0, FRotator::ZeroRotator, FVector(EdgeThicknessM, EdgeDepthM, HeightM));
			AttachFieldMesh(Assets->CubeMesh, EdgeMat, FVector(Spec.XMaxM - EdgeThicknessM * 0.5, Spec.MouthYM, CenterZ) * 100.0, FRotator::ZeroRotator, FVector(EdgeThicknessM, EdgeDepthM, HeightM));

		}

		// Black halo keeps M_ViperPlasmaGlow a pure smooth falloff (no rim ring); slightly proud of the curtain to avoid coplanar sorting
		for (int32 Wave = 0; Wave < HangarWaveGlowCount; ++Wave)
		{
			UMaterialInstanceDynamic* WaveMat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(
				Carrier, FLinearColor(0.10f, 0.58f, 1.0f), FLinearColor::Black, 0.0f);
			if (!WaveMat)
			{
				break;
			}
			Fx.WaveGlows.Add(AttachFieldMesh(Assets->PlaneMesh, WaveMat, FVector(CenterX, Spec.MouthYM - 0.15, CenterZ) * 100.0, CurtainRot, FVector(WidthM * 0.96, HeightM * HangarWaveHeightFrac, 1.0)));
			Fx.WaveGlowMaterials.Add(WaveMat);
		}
		Fx.ZMinCm = Spec.ZMinM * 100.0;
		Fx.HeightCm = HeightM * 100.0;

		Fx.CurtainMaterial = CurtainMat;
		Fx.EdgeMaterial = EdgeMat;
		OutFields.Add(Fx);
	}

	void AddHangarForceFields(FCarrierBattleState& State, const USpaceArenaVisualAssets* Assets)
	{
		const FHangarForceFieldSpec AuroraBay01{ -590.0, -340.0, -280.0, -50.0, 12.0, 0.0f };
		const FHangarForceFieldSpec AuroraBay02{ -920.0, -670.0, -283.0, -50.0, 12.0, 1.6f };
		AddHangarForceField(State.AuroraActor.Get(), AuroraBay01, Assets, State.HangarFields);
		AddHangarForceField(State.AuroraActor.Get(), AuroraBay02, Assets, State.HangarFields);
		AddHangarForceField(State.BastionActor.Get(), BastionBayForceFieldSpec(), Assets, State.HangarFields);
	}

	void UpdateHangarFields(FCarrierBattleState& State, double NowSec)
	{
		for (FHangarFieldFx& Field : State.HangarFields)
		{
			const float Wave = 0.5f + 0.5f * FMath::Sin(static_cast<float>(NowSec * 1.4) + Field.PhaseRad);
			if (UMaterialInstanceDynamic* Curtain = Field.CurtainMaterial.Get())
			{
				Curtain->SetScalarParameterValue(TEXT("Intensity"), Field.BaseCurtainIntensity * (0.86f + 0.28f * Wave));
			}
			if (UMaterialInstanceDynamic* Edge = Field.EdgeMaterial.Get())
			{
				Edge->SetScalarParameterValue(TEXT("Intensity"), Field.BaseEdgeIntensity * (0.90f + 0.20f * Wave));
			}
			for (int32 GlowIdx = 0; GlowIdx < Field.WaveGlows.Num(); ++GlowIdx)
			{
				UStaticMeshComponent* Comp = Field.WaveGlows[GlowIdx].Get();
				UMaterialInstanceDynamic* Mat = Field.WaveGlowMaterials.IsValidIndex(GlowIdx) ? Field.WaveGlowMaterials[GlowIdx].Get() : nullptr;
				if (!Comp || !Mat)
				{
					continue;
				}
				// Glow centre rises through the middle half of the mouth so its soft edge never leaves the frame; fades in and out at the ends
				const double Frac = FMath::Frac(NowSec * HangarWaveDriftHz + Field.PhaseRad + static_cast<double>(GlowIdx) / HangarWaveGlowCount);
				const double HalfSpan = 0.5 * HangarWaveHeightFrac;
				FVector Loc = Comp->GetRelativeLocation();
				Loc.Z = Field.ZMinCm + Field.HeightCm * (HalfSpan + (1.0 - 2.0 * HalfSpan) * Frac);
				Comp->SetRelativeLocation(Loc);
				const float Envelope = FMath::Square(FMath::Sin(static_cast<float>(Frac * PI)));
				Mat->SetScalarParameterValue(TEXT("Intensity"), HangarWaveGlowIntensity * Envelope);
			}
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
		HideAll(State.Flashes);
		HideAll(State.Rings);
		HideAll(State.Sparks);
		HideAll(State.Scorches);
		HideAll(State.Lights);
		HideAll(State.FirePuffs);
		HideAll(State.SmokePuffs);
		for (FPendingBurst& Burst : State.PendingBursts)
		{
			Burst.bActive = false;
		}
		State.Clock = FCarrierClock();
		ResetCarrierBatteries(State.Batteries);
		for (int32 Team = 1; Team <= 2; ++Team)
		{
			State.ShieldOverlayHitPulse[Team] = 0.0f;
			State.LastCrossfireShieldPulseSec[Team] = -100.0;
		}
	}

	void PulseShieldOverlayAt(FCarrierBattleState& State, const FVector& PosCm, bool bFromCrossfire, double NowSec)
	{
		const double DistAuroraSq = FVector::DistSquared(PosCm, AuroraTransform().GetLocation());
		const double DistBastionSq = FVector::DistSquared(PosCm, BastionTransform().GetLocation());
		const int32 Team = (DistAuroraSq <= DistBastionSq) ? 1 : 2;

		float Amplitude = 1.0f;
		if (bFromCrossfire)
		{
			constexpr double CrossfireCooldownSec = 0.85;
			constexpr float CrossfireAmplitude = 0.25f;
			if (NowSec - State.LastCrossfireShieldPulseSec[Team] < CrossfireCooldownSec
				|| State.ShieldOverlayHitPulse[Team] > CrossfireAmplitude)
			{
				return;
			}
			State.LastCrossfireShieldPulseSec[Team] = NowSec;
			Amplitude = CrossfireAmplitude;
		}

		const FTransform HullXf = State.HullMesh[Team].IsValid()
			? State.HullMesh[Team]->GetComponentTransform()
			: (Team == 1 ? AuroraTransform() : BastionTransform());
		State.ShieldHitPosLocal[Team] = HullXf.InverseTransformPosition(PosCm);
		State.ShieldOverlayHitPulse[Team] = Amplitude;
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

	void StartPuff(TArray<FPuffFx>& Pool, double StartSec, float DurationSec, const FVector& Location, const FVector& Velocity,
		float Size0Cm, float Size1Cm, float Heat0, float Seed01)
	{
		if (FPuffFx* Puff = AcquireSlot(Pool))
		{
			Puff->bActive = true;
			Puff->StartSec = StartSec;
			Puff->DurationSec = DurationSec;
			Puff->Location = Location;
			Puff->Velocity = Velocity;
			Puff->Size0Cm = Size0Cm;
			Puff->Size1Cm = Size1Cm;
			Puff->Heat0 = Heat0;
			Puff->Seed01 = Seed01;
			if (UStaticMeshComponent* Comp = Puff->Component.Get())
			{
				Comp->SetVisibility(false);
			}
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

	// Pooled spawner for the public SpawnCarrierSurfaceImpact entry point
	void SpawnSurfaceImpact(FCarrierBattleState& State, const FVector& PosCm, const FVector& Normal, bool bShieldHit, float Scale, uint32 Seed, double NowSec, bool bFromCrossfire = false)
	{
		uint32 Rng = HashMix(Seed ^ 0x51ed270bu);
		if (bShieldHit)
		{
			const FLinearColor Cyan(0.45f, 0.8f, 1.0f);
			StartImpactFx(State.Rings, PosCm, Normal, NowSec, FMath::Lerp(0.40f, 0.55f, NextRand(Rng)), 7000.0f * Scale, 0.0f, Cyan);
			SpawnSparkStreaks(State, PosCm, Normal, NowSec, 3 + static_cast<int32>(NextRand(Rng) * 2.0f), 0.05f, 0.5f, Scale, Cyan, Rng);
			PulseShieldOverlayAt(State, PosCm, bFromCrossfire, NowSec);
			return;
		}

		const FLinearColor Amber(1.0f, 0.62f, 0.22f);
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

		const int32 FireCount = 3 + static_cast<int32>(NextRand(Rng) * 2.0f);
		for (int32 Idx = 0; Idx < FireCount; ++Idx)
		{
			const FVector Tangent = TangentAround(Normal, NextRand(Rng));
			const FVector Origin = PosCm + (Normal * FMath::Lerp(150.0f, 500.0f, NextRand(Rng)) + Tangent * FMath::Lerp(0.0f, 450.0f, NextRand(Rng))) * Scale;
			const FVector Drift = (Normal * FMath::Lerp(300.0f, 700.0f, NextRand(Rng)) + Tangent * 200.0f) * Scale;
			StartPuff(State.FirePuffs, NowSec + Idx * 0.03, FMath::Lerp(0.6f, 1.0f, NextRand(Rng)), Origin, Drift,
				400.0f * Scale, FMath::Lerp(1100.0f, 1600.0f, NextRand(Rng)) * Scale, FMath::Lerp(0.9f, 1.1f, NextRand(Rng)), NextRand(Rng));
		}
		for (int32 Idx = 0; Idx < 2; ++Idx)
		{
			const FVector Tangent = TangentAround(Normal, NextRand(Rng));
			const FVector Origin = PosCm + (Normal * FMath::Lerp(300.0f, 600.0f, NextRand(Rng)) + Tangent * 250.0f) * Scale;
			StartPuff(State.SmokePuffs, NowSec + 0.25 + Idx * 0.1, FMath::Lerp(2.0f, 2.8f, NextRand(Rng)), Origin,
				(Normal * 300.0f + Tangent * 80.0f) * Scale, 600.0f * Scale, 2200.0f * Scale, 0.12f, NextRand(Rng));
		}
	}

	// Rising damage plume on a subsystem: flickering fire jet when bFire, else a slow smoke column
	void SpawnDamagePlume(FCarrierBattleState& State, const FVector& PosCm, const FVector& Normal, bool bFire, uint32 Seed, double NowSec)
	{
		uint32 Rng = HashMix(Seed ^ 0x2c1b3c6du);
		const FVector Tangent = TangentAround(Normal, NextRand(Rng));
		if (bFire)
		{
			StartPuff(State.FirePuffs, NowSec, FMath::Lerp(0.5f, 0.7f, NextRand(Rng)), PosCm + Tangent * FMath::Lerp(0.0f, 120.0f, NextRand(Rng)),
				Normal * 1500.0f + Tangent * 150.0f, 300.0f, 900.0f, 0.95f, NextRand(Rng));
			return;
		}
		StartPuff(State.SmokePuffs, NowSec, FMath::Lerp(2.3f, 2.9f, NextRand(Rng)), PosCm + Normal * 200.0f,
			Normal * 600.0f + Tangent * 120.0f, 500.0f, 2500.0f, 0.08f, NextRand(Rng));
	}

	void FireBurst(FCarrierBattleState& State, const FPendingBurst& Burst)
	{
		uint32 Rng = Burst.Seed;
		SpawnSparkStreaks(State, Burst.Location, Burst.Normal, Burst.StartSec, 2, 0.4f, 1.0f, Burst.Scale * 0.6f, FLinearColor(1.0f, 0.62f, 0.22f), Rng);
		StartPuff(State.FirePuffs, Burst.StartSec, 0.5f, Burst.Location + Burst.Normal * 150.0f * Burst.Scale, Burst.Normal * 400.0f * Burst.Scale,
			200.0f * Burst.Scale, 700.0f * Burst.Scale, 1.0f, NextRand(Rng));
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

	// CameraLoc fades puffs out as the camera enters them (one-sided sphere would otherwise pop)
	void UpdatePuffs(TArray<FPuffFx>& Pool, double NowSec, const FVector* CameraLoc, float GrowthRate, float Glow)
	{
		for (FPuffFx& Puff : Pool)
		{
			if (!Puff.bActive)
			{
				continue;
			}
			UStaticMeshComponent* Comp = Puff.Component.Get();
			if (Comp && NowSec < Puff.StartSec)
			{
				Comp->SetVisibility(false);
				continue;
			}
			const float T = ProgressOrRetire(Puff, NowSec);
			if (T < 0.0f)
			{
				continue;
			}
			const float Age = static_cast<float>(NowSec - Puff.StartSec);
			const float SizeCm = Puff.Size0Cm + (Puff.Size1Cm - Puff.Size0Cm) * (1.0f - FMath::Exp(-GrowthRate * Age));
			const FVector Location = Puff.Location + Puff.Velocity * Age;
			float Opacity = FMath::SmoothStep(0.0f, 0.08f, T) * (1.0f - FMath::SmoothStep(0.5f, 1.0f, T));
			if (CameraLoc)
			{
				const float RadiusCm = SizeCm * 0.5f;
				Opacity *= FMath::SmoothStep(RadiusCm, RadiusCm * 1.6f, static_cast<float>(FVector::Dist(Location, *CameraLoc)));
			}
			Comp->SetWorldLocation(Location);
			Comp->SetWorldScale3D(FVector(SizeCm / 100.0f));
			Comp->SetVisibility(Opacity > 0.01f);
			if (UMaterialInstanceDynamic* Mat = Puff.Material.Get())
			{
				const float Dim = CameraFlashDimFactor(Location, CameraLoc);
				Mat->SetScalarParameterValue(TEXT("Heat"), Puff.Heat0 * FMath::Exp(-2.1f * Age) * FMath::Lerp(0.55f, 1.0f, Dim));
				Mat->SetScalarParameterValue(TEXT("Opacity"), Opacity);
				Mat->SetScalarParameterValue(TEXT("Seed"), Puff.Seed01);
				Mat->SetScalarParameterValue(TEXT("Glow"), Glow * Dim);
			}
		}
	}

	void StartTracer(FCarrierBattleState& State, const FCarrierShot& Shot)
	{
		if (FTracerFx* Tracer = AcquireSlot(State.Tracers))
		{
			Tracer->bActive = true;
			Tracer->StartSec = Shot.FireSec;
			Tracer->DurationSec = Shot.FlightSec;
			Tracer->Start = Shot.Start;
			Tracer->End = Shot.End;
			Tracer->TargetNormal = Shot.TargetNormal;
			Tracer->LengthCm = Shot.TracerLengthCm;
			Tracer->WidthCm = Shot.TracerWidthCm;
			Tracer->ImpactScale = Shot.ImpactScale;
			Tracer->ImpactSeed = Shot.ImpactSeed;
			Tracer->bShieldHit = Shot.bShieldHit;
			Tracer->Color = Shot.Color;
		}
	}

	void StartFlash(FCarrierBattleState& State, const FCarrierShot& Shot)
	{
		if (FFlashFx* Flash = AcquireSlot(State.Flashes))
		{
			Flash->bActive = true;
			Flash->StartSec = Shot.FireSec;
			Flash->DurationSec = Shot.FlashDurationSec;
			Flash->Location = Shot.Start;
			Flash->Forward = (Shot.End - Shot.Start).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
			Flash->LengthCm = Shot.FlashLengthCm;
			Flash->RadiusCm = Shot.FlashRadiusCm;
			Flash->Color = Shot.Color;
			Flash->MuzzleSocket = Shot.MuzzleSocket;
		}
	}

	void UpdateTracers(FCarrierBattleState& State, double SimNowSec, double ImpactNowSec)
	{
		for (FTracerFx& Tracer : State.Tracers)
		{
			if (!Tracer.bActive)
			{
				continue;
			}
			const float T = static_cast<float>((SimNowSec - Tracer.StartSec) / Tracer.DurationSec);
			if (T >= 1.0f || !Tracer.Component.Get())
			{
				const bool bArrived = T >= 1.0f;
				Tracer.bActive = false;
				if (UStaticMeshComponent* Comp = Tracer.Component.Get())
				{
					Comp->SetVisibility(false);
				}
				if (bArrived)
				{
					SpawnSurfaceImpact(State, Tracer.End, Tracer.TargetNormal, Tracer.bShieldHit, Tracer.ImpactScale, Tracer.ImpactSeed, ImpactNowSec, /*bFromCrossfire=*/true);
				}
				continue;
			}
			if (T < 0.0f)
			{
				continue;
			}
			const FVector Dir = (Tracer.End - Tracer.Start).GetSafeNormal();
			const FVector Pos = FMath::Lerp(Tracer.Start, Tracer.End, T);
			UStaticMeshComponent* Comp = Tracer.Component.Get();
			Comp->SetWorldLocationAndRotation(Pos, FRotationMatrix::MakeFromX(Dir).ToQuat());
			Comp->SetWorldScale3D(FVector(Tracer.LengthCm / 100.0f, Tracer.WidthCm / 100.0f, Tracer.WidthCm / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Tracer.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Tracer.Color);
				Mat->SetScalarParameterValue(TEXT("Glow"), 4.5f);
			}
		}
	}

	void UpdateFlashes(FCarrierBattleState& State, double SimNowSec, const FVector* CameraLoc)
	{
		for (FFlashFx& Flash : State.Flashes)
		{
			const float T = Flash.bActive ? ProgressOrRetire(Flash, SimNowSec) : -1.0f;
			if (T < 0.0f)
			{
				continue;
			}
			const float Fade = FMath::Square(1.0f - T);
			FVector Pos = Flash.Location;
			FVector Dir = Flash.Forward;
			if (USceneComponent* Socket = Flash.MuzzleSocket.Get())
			{
				const FTransform MuzzleXf = Socket->GetComponentTransform();
				Pos = MuzzleXf.GetLocation();
				Dir = MuzzleXf.GetUnitAxis(EAxis::X);
			}
			const float Dim = CameraFlashDimFactor(Pos, CameraLoc);
			const float Grow = 0.55f + 0.45f * T;
			UStaticMeshComponent* Comp = Flash.Component.Get();
			Comp->SetWorldLocationAndRotation(Pos + Dir * (Flash.LengthCm * 0.35f * Grow), FRotationMatrix::MakeFromX(Dir).ToQuat());
			Comp->SetWorldScale3D(FVector(Flash.LengthCm * Grow / 100.0f, Flash.RadiusCm * Grow / 100.0f, Flash.RadiusCm * Grow / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Flash.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Flash.Color);
				Mat->SetScalarParameterValue(TEXT("Intensity"), 2.4f * Fade * Dim);
			}
		}
	}

	void UpdateShieldOverlays(FCarrierBattleState& State, float DeltaSeconds, const int32 ShieldGenAlive[3])
	{
		for (int32 Team = 1; Team <= 2; ++Team)
		{
			UStaticMeshComponent* Hull = State.HullMesh[Team].Get();
			UMaterialInstanceDynamic* Mat = State.ShieldOverlayMat[Team].Get();
			if (!Hull || !Mat)
			{
				continue;
			}
			const float TargetIntensity = FMath::Clamp(static_cast<float>(ShieldGenAlive[Team]) / 2.0f, 0.0f, 1.0f);
			State.ShieldOverlayIntensity[Team] = FMath::FInterpTo(State.ShieldOverlayIntensity[Team], TargetIntensity, DeltaSeconds, 4.0f);
			State.ShieldOverlayHitPulse[Team] = FMath::Max(0.0f, State.ShieldOverlayHitPulse[Team] - DeltaSeconds / 0.45f);

			if (ShieldGenAlive[Team] <= 0 && State.ShieldOverlayIntensity[Team] <= 0.01f)
			{
				if (State.bShieldOverlayApplied[Team])
				{
					Hull->SetOverlayMaterial(nullptr);
					State.bShieldOverlayApplied[Team] = false;
				}
				continue;
			}
			if (!State.bShieldOverlayApplied[Team])
			{
				Hull->SetOverlayMaterial(Mat);
				State.bShieldOverlayApplied[Team] = true;
			}
			Mat->SetScalarParameterValue(TEXT("Intensity"), State.ShieldOverlayIntensity[Team]);
			Mat->SetVectorParameterValue(TEXT("HitPosLocal"), FLinearColor(State.ShieldHitPosLocal[Team]));
			Mat->SetScalarParameterValue(TEXT("HitPulse"), State.ShieldOverlayHitPulse[Team]);
		}
	}

	void UpdateImpactFx(FCarrierBattleState& State, double NowSec, const FVector* CameraLoc = nullptr)
	{
		for (FPendingBurst& Burst : State.PendingBursts)
		{
			if (Burst.bActive && NowSec >= Burst.StartSec)
			{
				Burst.bActive = false;
				FireBurst(State, Burst);
			}
		}

		for (FImpactFx& Ring : State.Rings)
		{
			const float T = Ring.bActive ? ProgressOrRetire(Ring, NowSec) : -1.0f;
			if (T < 0.0f)
			{
				continue;
			}
			const float Fade = FMath::Square(1.0f - T);
			const float Dim = CameraFlashDimFactor(Ring.Location, CameraLoc);
			UStaticMeshComponent* Comp = Ring.Component.Get();
			Comp->SetWorldLocationAndRotation(Ring.Location, FRotationMatrix::MakeFromZ(Ring.Axis).ToQuat());
			Comp->SetWorldScale3D(FVector(Ring.SizeCm * (0.15f + 0.85f * FMath::Sqrt(T)) / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Ring.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Ring.Color);
				Mat->SetScalarParameterValue(TEXT("Opacity"), 0.9f * Fade * Dim);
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
			const FVector SparkPos = Spark.Location + Spark.Axis * (Spark.SpeedCmPerSec * Age);
			const float Dim = CameraFlashDimFactor(SparkPos, CameraLoc);
			UStaticMeshComponent* Comp = Spark.Component.Get();
			Comp->SetWorldLocationAndRotation(SparkPos, FRotationMatrix::MakeFromX(Spark.Axis).ToQuat());
			Comp->SetWorldScale3D(FVector(Length / 100.0f, Width / 100.0f, Width / 100.0f));
			Comp->SetVisibility(true);
			if (UMaterialInstanceDynamic* Mat = Spark.Material.Get())
			{
				Mat->SetVectorParameterValue(TEXT("Color"), Spark.Color);
				Mat->SetScalarParameterValue(TEXT("Glow"), 4.0f * (1.0f - T) * Dim);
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
			const float Dim = CameraFlashDimFactor(Light.Location, CameraLoc);
			UPointLightComponent* Comp = Light.Component.Get();
			Comp->SetWorldLocation(Light.Location);
			Comp->SetLightColor(Light.Color);
			Comp->SetAttenuationRadius(Light.RadiusCm);
			Comp->SetIntensity(12.0f * FMath::Square(1.0f - T) * Dim);
			Comp->SetVisibility(true);
		}

		UpdatePuffs(State.FirePuffs, NowSec, CameraLoc, FirePuffGrowthRate, 6.0f);
		UpdatePuffs(State.SmokePuffs, NowSec, CameraLoc, SmokePuffGrowthRate, 6.0f);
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

		for (int32 Idx = 0; Assets->SphereMesh && Idx < TracerPoolSize; ++Idx)
		{
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(FxActor, FLinearColor::White, 4.5f);
			if (!Mat)
			{
				break;
			}
			FTracerFx& Tracer = State.Tracers.AddDefaulted_GetRef();
			Tracer.Material = Mat;
			Tracer.Component = CreateFxComponent(FxActor, Assets->SphereMesh, Mat);
		}
		for (int32 Idx = 0; Assets->SphereMesh && Idx < FlashPoolSize; ++Idx)
		{
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(FxActor, FLinearColor::White, 2.2f);
			if (!Mat)
			{
				break;
			}
			FFlashFx& Flash = State.Flashes.AddDefaulted_GetRef();
			Flash.Material = Mat;
			Flash.Component = CreateFxComponent(FxActor, Assets->SphereMesh, Mat);
		}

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

		auto AddPuffs = [&](TArray<FPuffFx>& Pool, int32 Count)
		{
			for (int32 Idx = 0; Assets->SphereMesh && Idx < Count; ++Idx)
			{
				UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateFireVolumeMaterial(FxActor);
				if (!Mat)
				{
					break;
				}
				FPuffFx& Puff = Pool.AddDefaulted_GetRef();
				Puff.Material = Mat;
				Puff.Component = CreateFxComponent(FxActor, Assets->SphereMesh, Mat);
			}
		};
		AddPuffs(State.FirePuffs, FirePuffPoolSize);
		AddPuffs(State.SmokePuffs, SmokePuffPoolSize);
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

namespace SpaceArenaCarriers
{
	bool LoadMenuBackdropMapBytes(TArray<uint8>& OutBytes, FString& OutPath)
	{
		// Prefer the live repo map in dev checkouts; fall back to the UFS-staged map in packaged builds.
		const FString Candidates[] = {
			FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("../../maps/carriers.toml"))),
			FPaths::Combine(FPaths::ProjectContentDir(), TEXT("Maps/carriers.toml"))
		};
		for (const FString& Candidate : Candidates)
		{
			OutBytes.Reset();
			if (FFileHelper::LoadFileToArray(OutBytes, *Candidate) && !OutBytes.IsEmpty())
			{
				OutPath = Candidate;
				return true;
			}
		}
		return false;
	}

	void ReadObstaclesFromNativeClient(const PopgunClient* NativeClient, TArray<FPopgunObstacle>& OutObstacles)
	{
		OutObstacles.Reset();
		const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
		if (NativeClient == nullptr || !Api.IsLoaded() || Api.space_obstacles == nullptr)
		{
			return;
		}
		const uint32 Count = Api.space_obstacles(NativeClient, nullptr, 0);
		if (Count == 0u || Count == UINT32_MAX)
		{
			return;
		}
		TArray<PopgunObstacle> Raw;
		Raw.SetNumZeroed(static_cast<int32>(Count));
		const uint32 Written = Api.space_obstacles(NativeClient, Raw.GetData(), Count);
		if (Written == UINT32_MAX)
		{
			return;
		}
		OutObstacles.Reserve(static_cast<int32>(Written));
		for (uint32 Idx = 0; Idx < Written; ++Idx)
		{
			const PopgunObstacle& R = Raw[static_cast<int32>(Idx)];
			const PopgunVec3d Pos = popgun_server_to_ue_pos_cm(R.x, R.y, R.z);
			FPopgunObstacle Obs;
			Obs.PositionCm = FVector(Pos.x, Pos.y, Pos.z);
			Obs.RadiusCm = R.radius * 100.0f;
			Obs.Kind = static_cast<int32>(R.kind);
			OutObstacles.Add(Obs);
		}
	}
}

void ASpaceArenaGameMode::SyncMapReady(const UPopgunClientComponent* Client)
{
	const bool bReady = Client != nullptr && Client->IsMapReady();
	if (bReady == bCarriersLayout)
	{
		return;
	}
	if (bReady)
	{
		ClearCarriersLayout();
		BuildCarriersLayout(Client);
	}
	else
	{
		ClearCarriersLayout();
		BuildMenuBackdropLayout();
	}
}

void ASpaceArenaGameMode::BuildMenuBackdropLayout()
{
	if (bCarriersLayout || bMenuBackdropLayout)
	{
		return;
	}

	FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	if (!Api.IsLoaded() || Api.client_set_map_bytes == nullptr || Api.space_obstacles == nullptr)
	{
		UE_LOG(LogSpaceArenaCarriers, Warning, TEXT("Skipping menu backdrop: Popgun native API is not loaded."));
		return;
	}

	TArray<uint8> Bytes;
	FString MapPath;
	if (!SpaceArenaCarriers::LoadMenuBackdropMapBytes(Bytes, MapPath))
	{
		UE_LOG(LogSpaceArenaCarriers, Warning, TEXT("Skipping menu backdrop: carriers.toml not found."));
		return;
	}

	PopgunClient* TempClient = Api.CreateClient();
	if (TempClient == nullptr)
	{
		return;
	}

	const uint8 Rc = Api.client_set_map_bytes(TempClient, Bytes.GetData(), static_cast<size_t>(Bytes.Num()));
	if (Rc != 0)
	{
		UE_LOG(LogSpaceArenaCarriers, Warning, TEXT("Skipping menu backdrop: failed to load '%s' (rc=%u)."), *MapPath, static_cast<uint32>(Rc));
		Api.DestroyClient(TempClient);
		return;
	}

	const PopgunClient* PreviousClient = SpaceArenaAssault::GetActiveNativeClient();
	SpaceArenaAssault::SetActiveNativeClient(TempClient);

	SpaceArenaCarriers::ReadObstaclesFromNativeClient(TempClient, ServerObstacles);
	SpawnAsteroidsFromObstacles();
	SpawnCarrierShips();

	SpaceArenaAssault::SetActiveNativeClient(PreviousClient);
	Api.DestroyClient(TempClient);

	bMenuBackdropLayout = true;
}

void ASpaceArenaGameMode::NotifyServerSessionStarted()
{
	bCarrierFacingPending = true;
	if (CarrierBattle.IsValid())
	{
		SpaceArenaCarriers::DeactivateAllEffects(*CarrierBattle);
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

void ASpaceArenaGameMode::RebuildServerObstacles(const UPopgunClientComponent* Client)
{
	ServerObstacles = UPopgunBlueprintLibrary::GetSpaceObstacles(Client);
}

void ASpaceArenaGameMode::BuildCarriersLayout(const UPopgunClientComponent* Client)
{
	if (bCarriersLayout || Client == nullptr || !Client->IsMapReady())
	{
		return;
	}
	if (bMenuBackdropLayout)
	{
		ClearCarriersLayout();
	}

	bCarriersLayout = true;
	bCarrierFacingPending = true;
	RebuildServerObstacles(Client);
	SpawnAsteroidsFromObstacles();
	SpawnCarrierShips();
	CreateCarrierEffectPools();
}

void ASpaceArenaGameMode::ClearCarriersLayout()
{
	if (!bCarriersLayout && !bMenuBackdropLayout)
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
	for (const TWeakObjectPtr<AActor>& Weak : AsteroidActors)
	{
		if (AActor* Actor = Weak.Get())
		{
			Actor->Destroy();
		}
	}
	AsteroidActors.Reset();
	RotatingProps.Reset();
	ServerObstacles.Reset();
	bCarriersLayout = false;
	bMenuBackdropLayout = false;
	bCarrierFacingPending = false;
}

void ASpaceArenaGameMode::SpawnCarrierShips()
{
	UWorld* World = GetWorld();
	if (!World || CarrierBattle.IsValid())
	{
		return;
	}
	CarrierBattle = MakeShared<FCarrierBattleState>();
	AActor* Aurora = SpaceArenaCarriers::SpawnCarrierActor(World, SpaceArenaCarriers::AuroraTransform(), TEXT("aurora"));
	CarrierBattle->AuroraActor = Aurora;
	if (Aurora)
	{
		CarrierBattle->HullMesh[1] = Aurora->FindComponentByClass<UStaticMeshComponent>();
		CarrierBattle->ShieldOverlayMat[1] = USpaceArenaVisualAssets::CreateShieldOverlayMaterial(Aurora);
	}
	SpaceArenaCarriers::AddHangarFillLights(Aurora);

	AActor* Bastion = SpaceArenaCarriers::SpawnCarrierActor(World, SpaceArenaCarriers::BastionTransform(), TEXT("bastion"));
	CarrierBattle->BastionActor = Bastion;
	if (Bastion)
	{
		CarrierBattle->HullMesh[2] = Bastion->FindComponentByClass<UStaticMeshComponent>();
		CarrierBattle->ShieldOverlayMat[2] = USpaceArenaVisualAssets::CreateShieldOverlayMaterial(Bastion);
	}
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	SpaceArenaCarriers::AddHangarForceFields(*CarrierBattle, Assets);
	SpaceArenaCarriers::InitCarrierBatteries(CarrierBattle->Batteries);
	SpaceArenaCarriers::SpawnCarrierBatteryVisuals(Aurora, Bastion, Assets, CarrierBattle->Batteries);
}

void ASpaceArenaGameMode::CreateCarrierEffectPools()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !CarrierBattle.IsValid() || CarrierBattle->FxActor.IsValid())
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
	SpaceArenaCarriers::SpawnSurfaceImpact(State, PosCm, Normal, bShieldHit, FMath::Clamp(Scale, 0.2f, 3.0f), Seed, State.LocalEffectSec);
}

void ASpaceArenaGameMode::SpawnCarrierDamagePlume(const FVector& PosCm, const FVector& NormalUe, bool bFire, uint32 Seed)
{
	if (!bCarriersLayout || !CarrierBattle.IsValid() || !CarrierBattle->FxActor.IsValid())
	{
		return;
	}
	FCarrierBattleState& State = *CarrierBattle;
	SpaceArenaCarriers::SpawnDamagePlume(State, PosCm, NormalUe.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector), bFire, Seed, State.LocalEffectSec);
}

void ASpaceArenaGameMode::UpdateCarrierSalvos(float DeltaSeconds)
{
	using namespace SpaceArenaCarriers;
	if (!bCarriersLayout || !CarrierBattle.IsValid())
	{
		return;
	}
	FCarrierBattleState& State = *CarrierBattle;
	State.LocalEffectSec += DeltaSeconds;
	const APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	const FVector CameraLoc = (PC && PC->PlayerCameraManager) ? PC->PlayerCameraManager->GetCameraLocation() : FVector::ZeroVector;
	const FVector* CameraPtr = (PC && PC->PlayerCameraManager) ? &CameraLoc : nullptr;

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

	FCrossfireGate Gate;
	int32 ShieldGenAlive[3] = { 0, 2, 2 };
	if (Pawn)
	{
		const FCarrierAssaultHud& Battle = Pawn->GetAssaultHud();
		const bool bAnyCoreDead = (Battle.bCoreSeen[1] && !Battle.bCoreAlive[1]) || (Battle.bCoreSeen[2] && !Battle.bCoreAlive[2]);
		Gate.bRoundFrozen = Battle.bRoundOver;
		Gate.bMatchOver = Battle.bRoundOver || Battle.WinnerTeam != 0 || bAnyCoreDead;
		for (int32 Team = 1; Team <= 2; ++Team)
		{
			Gate.bCoreAlive[Team] = !Battle.bCoreSeen[Team] || Battle.bCoreAlive[Team];
			Gate.bShieldsUp[Team] = Battle.ShieldGenAlive[Team] > 0;
			Gate.TurretAlive[Team] = Battle.TurretAlive[Team];
			Gate.TurretTotal[Team] = Battle.TurretTotal[Team];
			ShieldGenAlive[Team] = Battle.ShieldGenAlive[Team];
		}
	}

	const double SimNowSec = AdvanceCarrierClock(State.Clock, DeltaSeconds, SnapshotTick, TickHz);
	const FTransform AuroraXf = AuroraTransform();
	const FTransform BastionXf = BastionTransform();
	StepCarrierBatteries(State.Batteries, AuroraXf, BastionXf, SimNowSec, Gate, &FlankTargetLocalCm, State.ShotScratch);
	bool bHasAudioShot = false;
	FVector BestAudioShotStart = FVector::ZeroVector;
	double BestAudioShotDistSq = TNumericLimits<double>::Max();
	for (const FCarrierShot& Shot : State.ShotScratch)
	{
		StartTracer(State, Shot);
		StartFlash(State, Shot);
		const double DistSq = CameraPtr ? FVector::DistSquared(Shot.Start, *CameraPtr) : 0.0;
		if (!bHasAudioShot || DistSq < BestAudioShotDistSq)
		{
			bHasAudioShot = true;
			BestAudioShotDistSq = DistSq;
			BestAudioShotStart = Shot.Start;
		}
	}
	if (bHasAudioShot)
	{
		if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(this))
		{
			Audio->PlayCapitalMainGunFire3D(GetWorld(), BestAudioShotStart);
		}
	}

	UpdateTracers(State, SimNowSec, State.LocalEffectSec);
	UpdateFlashes(State, SimNowSec, CameraPtr);
	UpdateImpactFx(State, State.LocalEffectSec, CameraPtr);
	UpdateHangarFields(State, State.LocalEffectSec);
	UpdateShieldOverlays(State, DeltaSeconds, ShieldGenAlive);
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
	const SpaceArenaAssault::FScopedTestMapClient MapScope;
	TestTrue(TEXT("Test client loads maps/carriers.toml"), MapScope.bMapLoaded);
	if (!MapScope.bMapLoaded)
	{
		return false;
	}

	const FPopgunNativeApi& Api = FPopgunNativeApi::Get();
	TestTrue(TEXT("space_obstacles FFI bound"), Api.space_obstacles != nullptr);
	if (!Api.space_obstacles)
	{
		return false;
	}
	const uint32 Count = Api.space_obstacles(MapScope.Client, nullptr, 0);
	TestTrue(TEXT("Map obstacle count is valid"), Count != UINT32_MAX && Count > 0u);
	TArray<PopgunObstacle> Raw;
	Raw.SetNumZeroed(Count);
	Api.space_obstacles(MapScope.Client, Raw.GetData(), Count);

	TArray<FPopgunObstacle> AllObstacles;
	TArray<FPopgunObstacle> Chains;
	TArray<FPopgunObstacle> Asteroids;
	AllObstacles.Reserve(Raw.Num());
	for (const PopgunObstacle& R : Raw)
	{
		const PopgunVec3d Pos = popgun_server_to_ue_pos_cm(R.x, R.y, R.z);
		FPopgunObstacle Obs;
		Obs.PositionCm = FVector(Pos.x, Pos.y, Pos.z);
		Obs.RadiusCm = R.radius * 100.0f;
		Obs.Kind = static_cast<int32>(R.kind);
		AllObstacles.Add(Obs);
		if (Obs.Kind == 0)
		{
			Chains.Add(Obs);
		}
		else
		{
			Asteroids.Add(Obs);
		}
	}

	TestEqual(TEXT("51 + 2 Aurora and 17 + 2 Bastion spheres"), Chains.Num(), 72);
	TestEqual(TEXT("16 asteroids in map"), Asteroids.Num(), 16);
	TestEqual(TEXT("16 asteroids + 72 hull spheres"), AllObstacles.Num(), 88);

	// First Aurora sphere (x=-1200,y=-150,z=-48, r=107) and last Bastion sphere (x=1275, r=125) in world cm
	const FVector AuroraOrigin = SpaceArenaAssault::CarrierOriginCm(1);
	TestTrue(TEXT("Aurora first sphere center"), Chains[0].PositionCm.Equals(AuroraOrigin + FVector(-120000.0, -15000.0, -4800.0), 1.0));
	TestEqual(TEXT("Aurora grid radius"), Chains[0].RadiusCm, 10700.0f);
	TestTrue(TEXT("Aurora bow cap center and radius"), Chains[52].PositionCm.Equals(AuroraOrigin + FVector(130000.0, 0.0, -4800.0), 1.0) && Chains[52].RadiusCm == 10000.0f);
	const FVector BastionFirst = BastionTransform().TransformPosition(FVector(-120000.0, 0.0, 0.0));
	TestTrue(TEXT("Bastion chain starts at x=-1200"), Chains[53].PositionCm.Equals(BastionFirst, 1.0) && Chains[53].RadiusCm == 12500.0f);
	const FVector BastionBowCap = BastionTransform().TransformPosition(FVector(127500.0, 0.0, 0.0));
	TestTrue(TEXT("Bastion bow cap is last"), Chains.Last().PositionCm.Equals(BastionBowCap, 1.0) && Chains.Last().RadiusCm == 12500.0f);
	TestTrue(TEXT("Map arena radius from FFI is positive"), SpaceArenaAssault::ArenaRadiusCm() > 100000.0f);

	// Server samples: ids 0, 1, 2, 3, 128 and 255 in hull-local metres (dual lateral bays)
	const FTransform Aurora = AuroraTransform();
	auto SpawnLocalM = [&Aurora](int32 Id) { return Aurora.InverseTransformPosition(AuroraHumanSpawnWorldCm(Id)) / 100.0; };
	TestTrue(TEXT("Spawn 0 (Bay 01 center)"), SpawnLocalM(0).Equals(FVector(-465.0, -244.0, -27.0), 0.01));
	TestTrue(TEXT("Spawn 1 (Bay 02 center)"), SpawnLocalM(1).Equals(FVector(-795.0, -244.0, -27.0), 0.01));
	TestTrue(TEXT("Spawn 2 (Bay 01 col -1)"), SpawnLocalM(2).Equals(FVector(-477.0, -244.0, -27.0), 0.01));
	TestTrue(TEXT("Spawn 3 (Bay 02 col -1)"), SpawnLocalM(3).Equals(FVector(-807.0, -244.0, -27.0), 0.01));
	TestTrue(TEXT("Spawn 128 (Bay 01 layer 1)"), SpawnLocalM(128).Equals(FVector(-465.0, -244.0, -11.0), 0.01));
	TestTrue(TEXT("Spawn 255 (Bay 02 far corner)"), SpawnLocalM(255).Equals(FVector(-891.0, -196.0, -11.0), 0.01));

	// Dual lateral bays: Bay 01 x[-590,-340], Bay 02 x[-920,-670], y[-280,-170], floor z-50, roof z12
	constexpr double Radius = 4.0;
	TSet<FIntVector> UniqueSlots;
	for (int32 Id = 0; Id < 256; ++Id)
	{
		const FVector WorldPos = AuroraHumanSpawnWorldCm(Id);
		const FVector Local = Aurora.InverseTransformPosition(WorldPos) / 100.0;
		const double XMin = (Id & 1) == 0 ? -590.0 : -920.0;
		const double XMax = (Id & 1) == 0 ? -340.0 : -670.0;
		UniqueSlots.Add(FIntVector(FMath::RoundToInt(Local.X), FMath::RoundToInt(Local.Y), FMath::RoundToInt(Local.Z)));
		TestTrue(*FString::Printf(TEXT("Spawn %d keeps 4 m clearance inside its lateral bay"), Id),
			Local.X - Radius > XMin && Local.X + Radius < XMax
			&& Local.Y - Radius > -280.0 && Local.Y + Radius < -170.0
			&& Local.Z - Radius > -50.0 && Local.Z + Radius < 12.0);
		TestTrue(*FString::Printf(TEXT("Spawn %d is inside hangar protection zone"), Id), IsInEitherCarrierHangarCm(WorldPos));

		// Past the lateral bay mouth (y=-350 m), the -Y launch path out to open space is clear of every carrier sphere
		const FVector ApronStart = Aurora.TransformPosition(FVector(Local.X, -350.0, Local.Z) * 100.0);
		TestFalse(*FString::Printf(TEXT("Spawn %d -Y launch path past mouth is clear of carrier spheres"), Id),
			SegmentHitsAny(ApronStart, ApronStart + FVector(0.0, -300000.0, 0.0), Chains));
	}
	TestEqual(TEXT("All 256 dual-bay spawn slots are distinct"), UniqueSlots.Num(), 256);

	const FHangarForceFieldSpec BastionSpec = BastionBayForceFieldSpec();
	TestEqual(TEXT("Bastion force field XMin"), BastionSpec.XMinM, -120.0);
	TestEqual(TEXT("Bastion force field XMax"), BastionSpec.XMaxM, 400.0);
	TestTrue(TEXT("Bastion force field sits inside the forward flank lip and ahead of back wall"),
		BastionSpec.MouthYM > -140.56 && BastionSpec.MouthYM < -53.6);
	TestTrue(TEXT("Bastion force field Z matches bay height"),
		FMath::IsNearlyEqual(BastionSpec.ZMinM, -42.806, 0.05) && FMath::IsNearlyEqual(BastionSpec.ZMaxM, 18.808, 0.05));

	if (UWorld* World = UWorld::CreateWorld(EWorldType::Game, false))
	{
		FCarrierBattleState State;
		auto MakeTestCarrier = [World](const FTransform& Xf)
		{
			AActor* Actor = World->SpawnActor<AActor>();
			USceneComponent* Root = NewObject<USceneComponent>(Actor);
			Root->SetMobility(EComponentMobility::Movable);
			Actor->SetRootComponent(Root);
			Root->RegisterComponent();
			Actor->SetActorLocationAndRotation(Xf.GetLocation(), Xf.Rotator());
			return Actor;
		};
		State.AuroraActor = MakeTestCarrier(Aurora);
		State.BastionActor = MakeTestCarrier(BastionTransform());
		AddHangarFillLights(State.AuroraActor.Get());
		AddHangarForceFields(State, GetDefault<USpaceArenaVisualAssets>());

		TArray<UPointLightComponent*> FillLights;
		State.AuroraActor->GetComponents(FillLights);
		TestEqual(TEXT("Six overhead fill lights across both Aurora bays"), FillLights.Num(), 6);
		for (const UPointLightComponent* Light : FillLights)
		{
			const FVector LocalM = Light->GetRelativeLocation() * 0.01;
			const bool bInBay01 = LocalM.X > -590.0 && LocalM.X < -340.0;
			const bool bInBay02 = LocalM.X > -920.0 && LocalM.X < -670.0;
			TestTrue(TEXT("Fill light is inside Bay 01 or Bay 02"),
				(bInBay01 || bInBay02) && LocalM.Y > -280.0 && LocalM.Y < -170.0 && LocalM.Z > -50.0 && LocalM.Z < 12.0);
			TestFalse(TEXT("Fill light casts no shadows"), Light->CastShadows != 0);
		}

		for (AActor* Carrier : { State.AuroraActor.Get(), State.BastionActor.Get() })
		{
			TArray<UStaticMeshComponent*> Meshes;
			Carrier->GetComponents(Meshes);
			for (const UStaticMeshComponent* Comp : Meshes)
			{
				TestEqual(TEXT("Force field mesh has NoCollision"), Comp->GetCollisionEnabled(), ECollisionEnabled::NoCollision);
				TestFalse(TEXT("Force field mesh casts no shadows"), Comp->CastShadow != 0);
			}
		}
		UpdateHangarFields(State, 1.0);
		TestEqual(TEXT("Three hangar force fields"), State.HangarFields.Num(), 3);
		if (State.HangarFields.Num() > 0 && State.HangarFields[0].WaveGlows.Num() == HangarWaveGlowCount)
		{
			const FHangarFieldFx& Field = State.HangarFields[0];
			const double QuarterCm = 0.25 * Field.HeightCm;
			const double ZBefore = Field.WaveGlows[0]->GetRelativeLocation().Z;
			TestTrue(TEXT("Wave glow edge stays within the bay mouth"),
				ZBefore >= Field.ZMinCm + QuarterCm - 1.0 && ZBefore <= Field.ZMinCm + Field.HeightCm - QuarterCm + 1.0);
			UpdateHangarFields(State, 2.0);
			TestNotEqual(TEXT("Wave glow drifts over time"), Field.WaveGlows[0]->GetRelativeLocation().Z, ZBefore);
		}
		else
		{
			AddError(TEXT("Hangar force field has no wave glows"));
		}
		World->DestroyWorld(false);
	}

	const FVector BotSpawn = BastionBotSpawnWorldCm();
	TestFalse(TEXT("Bastion bot spawn is outside every carrier sphere"), SegmentHitsAny(BotSpawn, BotSpawn + FVector(1.0, 0.0, 0.0), Chains));

	const FVector BastionBow = BastionTransform().TransformVector(FVector::ForwardVector);
	TestTrue(TEXT("Bastion local +X points toward world -Y"), BastionBow.Equals(FVector(FMath::Cos(FMath::DegreesToRadians(72.0)), -FMath::Sin(FMath::DegreesToRadians(72.0)), 0.0), 1e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierSurfaceImpactTest,
	"SpaceArena.Carriers.SurfaceImpacts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierSurfaceImpactTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;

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

	if (FPackageName::DoesPackageExist(TEXT("/Game/Materials/M_FireVolume")))
	{
		TestEqual(TEXT("Fire puff pool built"), A.FirePuffs.Num(), FirePuffPoolSize);
		TestTrue(TEXT("Hull impact emits fire puffs"), A.FirePuffs.FilterByPredicate([](const FPuffFx& Puff) { return Puff.bActive; }).Num() >= 3);
		UpdateImpactFx(A, 5.05);
		int32 QueuedSmoke = 0;
		bool bSmokeHidden = true;
		for (const FPuffFx& Smoke : A.SmokePuffs)
		{
			if (Smoke.bActive)
			{
				++QueuedSmoke;
				bSmokeHidden &= !Smoke.Component->IsVisible();
			}
		}
		TestEqual(TEXT("Hull impact queues two smoke puffs"), QueuedSmoke, 2);
		TestTrue(TEXT("Delayed smoke stays hidden before its start"), bSmokeHidden);
		TestTrue(TEXT("Fire puff shows right after impact"), A.FirePuffs[0].Component->IsVisible());
	}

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
	FSpaceArenaCarrierHangarZonesTest,
	"SpaceArena.Carriers.HangarZones",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierHangarZonesTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;

	// Hangar zone parity with rules-space carriers::is_in_team_hangar_zone
	const FVector AuroraBay01Inside = AuroraTransform().TransformPosition(FVector(-465.0, -244.0, -20.0) * 100.0);
	const FVector AuroraBay02Inside = AuroraTransform().TransformPosition(FVector(-795.0, -244.0, -20.0) * 100.0);
	const FVector AuroraDivider = AuroraTransform().TransformPosition(FVector(-630.0, -244.0, -20.0) * 100.0);
	const FVector AuroraOldDorsal = AuroraTransform().TransformPosition(FVector(0.0, -100.0, 100.0) * 100.0);
	const FVector AuroraHangarOutside = AuroraTransform().TransformPosition(FVector(0.0, 0.0, 300.0) * 100.0);
	const FVector BastionHangarInside = BastionTransform().TransformPosition(FVector(140.0, -150.0, 0.0) * 100.0);
	TestTrue(TEXT("Aurora Bay 01 detected"), IsInEitherCarrierHangarCm(AuroraBay01Inside));
	TestTrue(TEXT("Aurora Bay 02 detected"), IsInEitherCarrierHangarCm(AuroraBay02Inside));
	TestFalse(TEXT("Aurora solid divider excluded"), IsInEitherCarrierHangarCm(AuroraDivider));
	TestFalse(TEXT("Legacy dorsal hangar excluded"), IsInEitherCarrierHangarCm(AuroraOldDorsal));
	TestFalse(TEXT("Open space outside Aurora hangar"), IsInEitherCarrierHangarCm(AuroraHangarOutside));
	TestTrue(TEXT("Bastion hangar box detected"), IsInEitherCarrierHangarCm(BastionHangarInside));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierSalvoTest,
	"SpaceArena.Carriers.SalvoSchedule",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaCarrierSalvoTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaCarriers;

	const FTransform AuroraXf = AuroraTransform();
	const FTransform BastionXf = BastionTransform();
	const FCrossfireGate ActiveGate;

	auto SimulateWindow = [&](double EndSec, double StepSec, const FCrossfireGate& Gate)
	{
		TArray<FCarrierTurretState> Turrets;
		InitCarrierBatteries(Turrets);
		TArray<FCarrierShot> AllShots;
		TArray<FCarrierShot> FrameShots;
		for (double T = 0.0; T <= EndSec + 1e-6; T += StepSec)
		{
			StepCarrierBatteries(Turrets, AuroraXf, BastionXf, T, Gate, &FlankTargetLocalCm, FrameShots);
			AllShots.Append(FrameShots);
		}
		return AllShots;
	};

	const TArray<FCarrierShot> RunA = SimulateWindow(20.0, 1.0 / 30.0, ActiveGate);
	const TArray<FCarrierShot> RunB = SimulateWindow(20.0, 1.0 / 30.0, ActiveGate);
	TestTrue(TEXT("Live turret state produces crossfire shots"), RunA.Num() >= 10);
	TestEqual(TEXT("Repeated runs produce identical shot count"), RunA.Num(), RunB.Num());

	bool bIdentical = RunA.Num() == RunB.Num();
	int32 AuroraShots = 0;
	int32 BastionShots = 0;
	for (int32 Idx = 0; Idx < RunA.Num(); ++Idx)
	{
		bIdentical &= FMath::IsNearlyEqual(RunA[Idx].FireSec, RunB[Idx].FireSec, 1e-6)
			&& RunA[Idx].Start.Equals(RunB[Idx].Start, 1e-2)
			&& RunA[Idx].End.Equals(RunB[Idx].End, 1e-2)
			&& RunA[Idx].ImpactSeed == RunB[Idx].ImpactSeed;
		TestTrue(TEXT("8 km tracer flight time is 1.4-4.0 s"), RunA[Idx].FlightSec >= 1.4f && RunA[Idx].FlightSec <= 4.0f);
		TestTrue(TEXT("Shielded target produces shield hit"), RunA[Idx].bShieldHit);
		(RunA[Idx].bBastion ? BastionShots : AuroraShots)++;
	}
	TestTrue(TEXT("Repeated runs produce identical shots"), bIdentical);
	TestTrue(TEXT("Both carriers fire from aligned turrets"), AuroraShots > 0 && BastionShots > 0);

	// Alignment gate + recoil + bore heat + clock rewind + hitch clamp
	{
		TArray<FCarrierTurretState> Turrets;
		InitCarrierBatteries(Turrets);
		TArray<FCarrierShot> FrameShots;
		StepCarrierBatteries(Turrets, AuroraXf, BastionXf, 0.0, ActiveGate, &FlankTargetLocalCm, FrameShots);
		// Force all turrets far off-target right at the first fire window; none may fire while unaligned
		for (FCarrierTurretState& T : Turrets)
		{
			T.YawDeg = 120.0;
			T.PitchDeg = 0.0;
		}
		StepCarrierBatteries(Turrets, AuroraXf, BastionXf, 0.45, ActiveGate, &FlankTargetLocalCm, FrameShots);
		TestEqual(TEXT("Unaligned turret does not fire before slewing onto target"), FrameShots.Num(), 0);

		// Hitch catch-up clamp: jumping 30 s in a single step must not dump a multi-cycle burst
		StepCarrierBatteries(Turrets, AuroraXf, BastionXf, 30.45, ActiveGate, &FlankTargetLocalCm, FrameShots);
		TestEqual(TEXT("Hitch jump is clamped and emits no burst"), FrameShots.Num(), 0);

		// Step smoothly until a shot fires, then verify recoil and bore heat activate
		bool bSawShotWithRecoilAndHeat = false;
		for (double T = 30.50; T <= 40.0; T += 1.0 / 30.0)
		{
			StepCarrierBatteries(Turrets, AuroraXf, BastionXf, T, ActiveGate, &FlankTargetLocalCm, FrameShots);
			if (!FrameShots.IsEmpty())
			{
				for (const FCarrierTurretState& Turret : Turrets)
				{
					if (Turret.BarrelHeat[0] > 0.5f && Turret.BarrelRecoilAgeSec[0] >= 0.0f)
					{
						bSawShotWithRecoilAndHeat = true;
						break;
					}
				}
				if (bSawShotWithRecoilAndHeat)
				{
					break;
				}
			}
		}
		TestTrue(TEXT("Firing activates barrel recoil and heated bore"), bSawShotWithRecoilAndHeat);

		// Clock rewind resets turret state cleanly without emitting shots
		StepCarrierBatteries(Turrets, AuroraXf, BastionXf, 1.0, ActiveGate, &FlankTargetLocalCm, FrameShots);
		TestEqual(TEXT("Clock rewind emits no shots"), FrameShots.Num(), 0);
		TestTrue(TEXT("Clock rewind resets yaw, pitch, recoil, and heat"),
			FMath::IsNearlyZero(Turrets[0].YawDeg)
			&& FMath::IsNearlyZero(Turrets[0].PitchDeg)
			&& Turrets[0].BarrelRecoilAgeSec[0] < 0.0f
			&& FMath::IsNearlyZero(Turrets[0].BarrelHeat[0]));
	}

	FCrossfireGate FrozenGate;
	FrozenGate.bRoundFrozen = true;
	TestEqual(TEXT("Frozen round suppresses crossfire"), SimulateWindow(20.0, 1.0 / 30.0, FrozenGate).Num(), 0);

	FCrossfireGate MatchOverGate;
	MatchOverGate.bMatchOver = true;
	TestEqual(TEXT("Match over suppresses crossfire"), SimulateWindow(20.0, 1.0 / 30.0, MatchOverGate).Num(), 0);

	FCrossfireGate AuroraDeadGate;
	AuroraDeadGate.bCoreAlive[1] = false;
	const TArray<FCarrierShot> OnlyBastion = SimulateWindow(20.0, 1.0 / 30.0, AuroraDeadGate);
	TestTrue(TEXT("Dead Aurora stops firing while Bastion continues"),
		OnlyBastion.Num() > 0 && OnlyBastion.FilterByPredicate([](const FCarrierShot& S) { return !S.bBastion; }).IsEmpty());

	FCrossfireGate ShieldsDownGate;
	ShieldsDownGate.bShieldsUp[1] = false;
	ShieldsDownGate.bShieldsUp[2] = false;
	const TArray<FCarrierShot> HullShots = SimulateWindow(20.0, 1.0 / 30.0, ShieldsDownGate);
	TestTrue(TEXT("Shields down turns impacts into hull hits"),
		HullShots.Num() > 0 && HullShots.FilterByPredicate([](const FCarrierShot& S) { return S.bShieldHit; }).IsEmpty());

	// Close-range flash dimming check
	const FVector Origin(0.0, 0.0, 0.0);
	const FVector NearCam(2000.0, 0.0, 0.0);
	const FVector FarCam(20000.0, 0.0, 0.0);
	TestTrue(TEXT("Close impact dimmed to ~0.15"), FMath::IsNearlyEqual(CameraFlashDimFactor(Origin, &NearCam), 0.15f, 1e-3f));
	TestTrue(TEXT("Far impact stays at 1.0"), FMath::IsNearlyEqual(CameraFlashDimFactor(Origin, &FarCam), 1.0f, 1e-3f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaMenuBackdropTest,
	"SpaceArena.Carriers.MenuBackdropFromFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaMenuBackdropTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	TestNotNull(TEXT("Transient world created"), World);
	if (!World)
	{
		return false;
	}

	ASpaceArenaGameMode* GameMode = World->SpawnActor<ASpaceArenaGameMode>();
	TestNotNull(TEXT("GameMode spawned"), GameMode);
	if (!GameMode)
	{
		World->DestroyWorld(false);
		return false;
	}

	const PopgunClient* PrevClient = SpaceArenaAssault::GetActiveNativeClient();
	GameMode->BuildMenuBackdropLayout();

	TestTrue(TEXT("Menu backdrop builds from maps/carriers.toml when offline"), GameMode->IsMenuBackdropLayout());
	TestFalse(TEXT("Menu backdrop does not activate live carriers match state"), GameMode->IsCarriersLayout());
	TestEqual(TEXT("Menu backdrop loads all 88 carrier map obstacles"), GameMode->GetServerObstacles().Num(), 88);
	TestEqual(TEXT("Active native client is restored after backdrop load"), SpaceArenaAssault::GetActiveNativeClient(), PrevClient);

	GameMode->ClearCarriersLayout();
	TestFalse(TEXT("ClearCarriersLayout tears down menu backdrop"), GameMode->IsMenuBackdropLayout());
	TestEqual(TEXT("ClearCarriersLayout empties obstacles"), GameMode->GetServerObstacles().Num(), 0);

	World->DestroyWorld(false);
	return true;
}

#endif
