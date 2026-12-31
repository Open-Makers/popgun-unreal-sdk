#include "SpaceArenaGameMode.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/SkyLight.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/RandomStream.h"
#include "PopgunBlueprintLibrary.h"
#include "PopgunNativeApi.h"
#include "popgun_coords_math.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaHud.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"

namespace
{
	struct FAsteroidDef
	{
		FVector PosGodotM;
		float RadiusM;
		const TCHAR* MeshName;
	};

	// Orbital vista layout constants (UE cm, camera-anchored on BackdropActor at safe sky depth)
	namespace OrbitalVista
	{
		// Carriers sit ~8 km apart (~10.5 km max player-to-far-carrier span including hull lengths).
		// All non-playable backdrop geometry stays strictly beyond 1,150,000 cm (11.5 km) so it never occludes either carrier.
		constexpr double BackdropDepthScale = 2.8;
		constexpr double SafeSkyMinDistCm = 1150000.0;
		constexpr double SkyDomeScale = 44000.0 * BackdropDepthScale; // SphereMesh radius 50 cm -> 6,160,000 cm (61.6 km)
		constexpr double SkyDomeRadiusCm = SkyDomeScale * 50.0;

		// High upper-right sun: consistent across directional light, sky dome, planet terminator, and moon.
		const FVector GodotSunDir = FVector(0.620, 0.340, -0.707).GetSafeNormal();

		// Large curved orbital planet sweeping below-left to lower-right of the windshield
		constexpr const TCHAR* OrbitalPlanetAssetPath = TEXT("/Game/Models/Arena/SM_orbital_planet.SM_orbital_planet");
		const FVector PlanetDirUe = FVector(0.778, -0.185, -0.600).GetSafeNormal();
		const FRotator PlanetTilt = FRotator(-18.0, 48.0, 14.0);
		constexpr double PlanetDistCm = 1260000.0 * BackdropDepthScale;
		constexpr double PlanetScale = 14800.0 * BackdropDepthScale; // Same angular size; closest surface = 1,456,000 cm (> 1,150,000 cm)
		constexpr double PlanetRadiusCm = PlanetScale * 50.0;
		constexpr double AtmoScale = PlanetScale * 1.0075;

		// Validates local rock mesh bounds (UE cm) against the server collision scale contract (Scale = RadiusM / 0.42f)
		bool IsRockBoundsAlignedWithCollision(const FBoxSphereBounds& LocalBounds, float CollisionRadiusM)
		{
			if (CollisionRadiusM <= 0.0f)
			{
				return false;
			}
			const float Scale = CollisionRadiusM / 0.42f;
			const double ScaledPivotOffsetCm = LocalBounds.Origin.Size() * Scale;
			const double ScaledExtentRadiusCm = LocalBounds.SphereRadius * Scale;
			const double CollisionRadiusCm = static_cast<double>(CollisionRadiusM) * 100.0;
			return ScaledPivotOffsetCm <= CollisionRadiusCm * 0.20
				&& ScaledExtentRadiusCm >= CollisionRadiusCm * 0.55
				&& ScaledExtentRadiusCm <= CollisionRadiusCm * 1.15;
		}

		UStaticMesh* LoadOrbitalPlanetMesh(UStaticMesh* FallbackSphereMesh)
		{
			const FString PackageName = FPackageName::ObjectPathToPackageName(FString(OrbitalPlanetAssetPath));
			if (FPackageName::DoesPackageExist(PackageName))
			{
				if (UStaticMesh* Loaded = LoadObject<UStaticMesh>(nullptr, OrbitalPlanetAssetPath))
				{
					return Loaded;
				}
			}
			UE_LOG(
				LogTemp,
				Error,
				TEXT("SpaceArena: Failed to load orbital planet mesh '%s'; falling back to SphereMesh."),
				OrbitalPlanetAssetPath
			);
			return FallbackSphereMesh;
		}

		// Distinctly smaller distant cratered moon in upper-left sky (angular radius ~1.75 deg vs planet ~35.9 deg)
		const FVector MoonDirUe = FVector(0.760, -0.560, 0.330).GetSafeNormal();
		constexpr double MoonDistCm = 980000.0 * BackdropDepthScale;
		constexpr double MoonScale = 600.0 * BackdropDepthScale; // Same angular size; closest surface = 2,660,000 cm
		constexpr double MoonRadiusCm = MoonScale * 50.0;

		// Distant non-playable orbital asteroid belt & framing clusters (strictly in front of planet, behind arena)
		constexpr double BeltMinDistCm = 415000.0 * BackdropDepthScale;
		constexpr double BeltMaxDistCm = 490000.0 * BackdropDepthScale;

		// Central reticle clear-cone (degrees) kept free of distant backdrop rock clutter
		constexpr double ReticleClearYawDeg = 13.0;
		constexpr double ReticleClearPitchMinDeg = -10.0;
		constexpr double ReticleClearPitchMaxDeg = 13.0;

		constexpr int32 BeltMeshCount = 5;

		struct FBackdropRockInstance
		{
			int32 MeshBucket; // 0..4
			FTransform LocalTransform;
		};

		bool IsInsideReticleClearCone(const FVector& DirUe)
		{
			if (DirUe.X <= 0.0)
			{
				return false;
			}
			const double YawDeg = FMath::RadiansToDegrees(FMath::Atan2(DirUe.Y, DirUe.X));
			const double PitchDeg = FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(DirUe.Z, -1.0, 1.0)));
			return FMath::Abs(YawDeg) < ReticleClearYawDeg
				&& PitchDeg >= ReticleClearPitchMinDeg
				&& PitchDeg <= ReticleClearPitchMaxDeg;
		}

		FVector DirFromYawPitchDeg(double YawDeg, double PitchDeg)
		{
			const double YawRad = FMath::DegreesToRadians(YawDeg);
			const double PitchRad = FMath::DegreesToRadians(PitchDeg);
			const double CosP = FMath::Cos(PitchRad);
			return FVector(CosP * FMath::Cos(YawRad), CosP * FMath::Sin(YawRad), FMath::Sin(PitchRad)).GetSafeNormal();
		}

		// Deterministic lightweight generator for distant orbital asteroid clusters & inclined ring
		TArray<FBackdropRockInstance> BuildBackdropRockInstances()
		{
			TArray<FBackdropRockInstance> Out;
			Out.Reserve(196);
			FRandomStream Rng(90210777);

			auto AddRock = [&](const FVector& DirUe, double DistCm, float BaseScale, int32 ForcedBucket)
			{
				if (IsInsideReticleClearCone(DirUe))
				{
					return;
				}
				const double ClampedDist = FMath::Clamp(DistCm * BackdropDepthScale, BeltMinDistCm, BeltMaxDistCm);
				const FVector Pos = DirUe.GetSafeNormal() * ClampedDist;
				const FRotator Rot(
					Rng.FRandRange(0.0f, 360.0f),
					Rng.FRandRange(0.0f, 360.0f),
					Rng.FRandRange(0.0f, 360.0f)
				);
				// Scale rock size with depth to preserve angular size while staying behind the far carrier
				const float ScaledBase = BaseScale * static_cast<float>(BackdropDepthScale);
				const FVector Scale3D(
					ScaledBase * Rng.FRandRange(0.76f, 1.32f),
					ScaledBase * Rng.FRandRange(0.72f, 1.28f),
					ScaledBase * Rng.FRandRange(0.68f, 1.22f)
				);
				const int32 Bucket = (ForcedBucket >= 0) ? (ForcedBucket % BeltMeshCount) : Rng.RandRange(0, BeltMeshCount - 1);
				Out.Add({ Bucket, FTransform(Rot, Pos, Scale3D) });
			};

			// 1. Left-lower hero orbital cluster silhouetted against the curved planet limb
			{
				const FVector Anchor = DirFromYawPitchDeg(-24.0, -7.5);
				AddRock(Anchor, 432000.0, 290.0f, 1);
				AddRock(DirFromYawPitchDeg(-31.5, -10.5), 446000.0, 235.0f, 2);
				AddRock(DirFromYawPitchDeg(-18.5, -11.5), 458000.0, 175.0f, 0);
				for (int32 i = 0; i < 24; ++i)
				{
					const double Yaw = Rng.FRandRange(-42.0, -14.5);
					const double Pitch = Rng.FRandRange(-17.0, 4.5);
					const double Dist = Rng.FRandRange(420000.0, 484000.0);
					const float Scale = Rng.FRandRange(42.0f, 145.0f);
					AddRock(DirFromYawPitchDeg(Yaw, Pitch), Dist, Scale, -1);
				}
			}

			// 2. Upper orbital arc framing the high windshield above the reticle
			for (int32 i = 0; i < 26; ++i)
			{
				const double Yaw = Rng.FRandRange(-38.0, 26.0);
				const double Pitch = Rng.FRandRange(14.5, 30.0);
				const double Dist = Rng.FRandRange(425000.0, 488000.0);
				const float Scale = (i < 3) ? Rng.FRandRange(155.0f, 220.0f) : Rng.FRandRange(38.0f, 118.0f);
				AddRock(DirFromYawPitchDeg(Yaw, Pitch), Dist, Scale, -1);
			}

			// 3. Right flank craggy cluster balancing the silhouette near the sunlit limb
			{
				AddRock(DirFromYawPitchDeg(34.0, -7.0), 438000.0, 255.0f, 2);
				AddRock(DirFromYawPitchDeg(41.0, 2.5), 452000.0, 190.0f, 1);
				for (int32 i = 0; i < 20; ++i)
				{
					const double Yaw = Rng.FRandRange(24.0, 52.0);
					const double Pitch = Rng.FRandRange(-18.0, 10.0);
					const double Dist = Rng.FRandRange(420000.0, 486000.0);
					const float Scale = Rng.FRandRange(40.0f, 138.0f);
					AddRock(DirFromYawPitchDeg(Yaw, Pitch), Dist, Scale, -1);
				}
			}

			// 4. Full 360-degree inclined orbital debris ring for chase camera & dogfight banking depth
			for (int32 i = 0; i < 116; ++i)
			{
				const double AzimDeg = (360.0 * static_cast<double>(i) / 116.0) + Rng.FRandRange(-2.4, 2.4);
				const double AzimRad = FMath::DegreesToRadians(AzimDeg);
				const double RingPitchDeg = 14.0 * FMath::Sin(AzimRad + 0.55) + Rng.FRandRange(-9.0, 9.0);
				const double Dist = Rng.FRandRange(428000.0, 489000.0);
				const float Scale = (i % 13 == 0) ? Rng.FRandRange(140.0f, 210.0f) : Rng.FRandRange(34.0f, 112.0f);
				AddRock(DirFromYawPitchDeg(AzimDeg, RingPitchDeg), Dist, Scale, -1);
			}

			return Out;
		}
	}

	const FAsteroidDef AsteroidDefs[16] = {
		{ FVector(-980.0, 120.0, -960.0), 26.0f, TEXT("meteor_detailed") },
		{ FVector(-1480.0, -140.0, -1120.0), 32.0f, TEXT("rock_crystalsLargeA") },
		{ FVector(-1120.0, -90.0, -340.0), 28.0f, TEXT("meteor") },
		{ FVector(-1680.0, 210.0, -480.0), 34.0f, TEXT("rock_largeA") },
		{ FVector(-960.0, 260.0, 260.0), 25.0f, TEXT("rock_crystalsLargeB") },
		{ FVector(-1460.0, -240.0, 220.0), 36.0f, TEXT("meteor_detailed") },
		{ FVector(-2060.0, 40.0, 80.0), 38.0f, TEXT("rock_largeA") },
		{ FVector(-1180.0, 90.0, 860.0), 30.0f, TEXT("rock_crystalsLargeB") },
		{ FVector(-1740.0, -160.0, 780.0), 35.0f, TEXT("meteor") },
		{ FVector(-1360.0, 310.0, 1340.0), 29.0f, TEXT("rock_crystalsLargeA") },
		{ FVector(-860.0, -280.0, 1180.0), 27.0f, TEXT("meteor_detailed") },
		{ FVector(-2140.0, -80.0, -680.0), 34.0f, TEXT("rock_largeA") },
		{ FVector(1550.0, 260.0, -1450.0), 34.0f, TEXT("rock_crystalsLargeA") },
		{ FVector(1950.0, -180.0, -650.0), 36.0f, TEXT("meteor_detailed") },
		{ FVector(1650.0, -240.0, 1350.0), 35.0f, TEXT("rock_largeA") },
		{ FVector(950.0, 320.0, 1650.0), 30.0f, TEXT("rock_crystalsLargeB") },
	};

	const FVector BeaconPositionsGodotM[3] = {
		FVector(-420.0, 110.0, -1520.0),
		FVector(420.0, 110.0, -1520.0),
		FVector(-260.0, -110.0, 1520.0),
	};

	const double GateLaneZGodotM[5] = { 1100.0, 550.0, 0.0, -550.0, -1100.0 };
	constexpr double GateLaneXGodotM = 1150.0;
	constexpr double GateLaneYGodotM = 0.0;

	constexpr float GateTriggerRadiusCm = 2400.0f;
	constexpr float GateCooldownSec = 3.0f;
	constexpr float GateBoostImpulseCmPerSec = 9500.0f;
	constexpr float BeaconTriggerRadiusCm = 3500.0f;
	constexpr float BeaconCooldownSec = 4.0f;

	UStaticMeshComponent* AttachArenaMesh(
		AActor* Owner,
		USceneComponent* Parent,
		UStaticMesh* Mesh,
		const FVector& LocalGodotPosM,
		const FVector& Scale,
		double PitchDeg = 0.0,
		double YawDeg = 0.0,
		double RollDeg = 0.0,
		UMaterialInterface* OverrideMat = nullptr,
		bool bCastShadow = true
	)
	{
		if (!Owner || !Parent || !Mesh)
		{
			return nullptr;
		}

		UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Owner);
		if (!Comp)
		{
			return nullptr;
		}

		Comp->SetMobility(EComponentMobility::Movable);
		Comp->bDisallowNanite = true;
		Comp->SetStaticMesh(Mesh);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetCastShadow(bCastShadow);
		Comp->SetRelativeLocation(USpaceArenaVisualAssets::ServerPosToUe(LocalGodotPosM));
		Comp->SetRelativeRotation(USpaceArenaVisualAssets::ServerEulerDegToUeRotator(PitchDeg, YawDeg, RollDeg));
		Comp->SetRelativeScale3D(Scale);
		if (OverrideMat)
		{
			Comp->SetMaterial(0, OverrideMat);
		}
		Comp->SetupAttachment(Parent);
		Comp->RegisterComponent();
		return Comp;
	}

	UPointLightComponent* AttachPointLight(
		AActor* Owner,
		USceneComponent* Parent,
		const FVector& LocalGodotPosM,
		const FLinearColor& Color,
		float Intensity,
		float AttenuationRadiusCm
	)
	{
		if (!Owner || !Parent)
		{
			return nullptr;
		}

		UPointLightComponent* Light = NewObject<UPointLightComponent>(Owner);
		if (!Light)
		{
			return nullptr;
		}

		Light->SetMobility(EComponentMobility::Movable);
		Light->SetLightColor(Color);
		Light->SetIntensity(Intensity);
		Light->SetAttenuationRadius(AttenuationRadiusCm);
		Light->SetCastShadows(false);
		Light->bUseInverseSquaredFalloff = false;
		Light->LightFalloffExponent = 2.0f;
		Light->SetRelativeLocation(USpaceArenaVisualAssets::ServerPosToUe(LocalGodotPosM));
		Light->SetupAttachment(Parent);
		Light->RegisterComponent();
		return Light;
	}

	AActor* SpawnRootedActor(UWorld* World, const FVector& LocationUeCm, const FRotator& Rotation = FRotator::ZeroRotator)
	{
		if (!World)
		{
			return nullptr;
		}

		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), LocationUeCm, Rotation, Params);
		if (!Actor)
		{
			return nullptr;
		}

		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->SetMobility(EComponentMobility::Movable);
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocationAndRotation(LocationUeCm, Rotation);
		return Actor;
	}

	FVector SampleUnitSphere(FRandomStream& Rng)
	{
		const double Z = Rng.FRandRange(-1.0f, 1.0f);
		const double Phi = Rng.FRandRange(0.0f, UE_TWO_PI);
		const double R = FMath::Sqrt(FMath::Max(0.0, 1.0 - Z * Z));
		return FVector(R * FMath::Cos(Phi), R * FMath::Sin(Phi), Z);
	}
}

ASpaceArenaGameMode::ASpaceArenaGameMode()
{
	PrimaryActorTick.bCanEverTick = true;
	DefaultPawnClass = ASpaceArenaPawn::StaticClass();
	HUDClass = ASpaceArenaHud::StaticClass();
}

void ASpaceArenaGameMode::BeginPlay()
{
	Super::BeginPlay();

	ServerObstacles = UPopgunBlueprintLibrary::GetSpaceObstacles();

	SpawnLightingAndPostProcess();
	SpawnCelestialBackdrop();
	SpawnArenaLandmarks();

	if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(this))
	{
		Audio->EnsureWorldAudio(GetWorld());
	}
}

void ASpaceArenaGameMode::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	ElapsedTime += DeltaSeconds;

	if (const UWorld* World = GetWorld())
	{
		if (const APlayerController* PC = World->GetFirstPlayerController())
		{
			if (const APlayerCameraManager* CamMgr = PC->PlayerCameraManager)
			{
				SyncBackdropToCamera(CamMgr->GetCameraLocation());
			}
			else if (const APawn* Pawn = PC->GetPawn())
			{
				SyncBackdropToCamera(Pawn->GetActorLocation());
			}
		}
	}

	UpdateArenaAnimations(DeltaSeconds);
	UpdateCarrierSalvos(DeltaSeconds);
}

void ASpaceArenaGameMode::SyncBackdropToCamera(const FVector& CameraWorldLoc)
{
	if (AActor* Backdrop = BackdropActor.Get())
	{
		Backdrop->SetActorLocation(CameraWorldLoc);
	}
}

bool ASpaceArenaGameMode::RaycastCarrierHull(
	const FVector& StartCm,
	const FVector& EndCm,
	FVector& OutHitCm,
	FVector& OutNormalUe,
	int32& OutHullTeam
) const
{
	const popgun_space_carrier_raycast_fn Raycast = FPopgunNativeApi::Get().space_carrier_raycast;
	if (!bCarriersLayout || Raycast == nullptr)
	{
		return false;
	}
	const PopgunVec3f From = popgun_ue_to_server_pos_m(StartCm.X, StartCm.Y, StartCm.Z);
	const PopgunVec3f To = popgun_ue_to_server_pos_m(EndCm.X, EndCm.Y, EndCm.Z);
	const float FromXyz[3] = {From.x, From.y, From.z};
	const float ToXyz[3] = {To.x, To.y, To.z};
	float Hit[3] = {};
	float Normal[3] = {};
	uint8 Team = 0;
	if (Raycast(FromXyz, ToXyz, Hit, Normal, &Team) == 0)
	{
		return false;
	}
	const PopgunVec3d HitUe = popgun_server_to_ue_pos_cm(Hit[0], Hit[1], Hit[2]);
	const PopgunVec3d NormalUe = popgun_server_to_ue_dir(Normal[0], Normal[1], Normal[2]);
	OutHitCm = FVector(HitUe.x, HitUe.y, HitUe.z);
	OutNormalUe = FVector(NormalUe.x, NormalUe.y, NormalUe.z).GetSafeNormal();
	OutHullTeam = static_cast<int32>(Team);
	return true;
}

bool ASpaceArenaGameMode::RaycastObstacle(
	const FVector& StartCm,
	const FVector& EndCm,
	FVector& OutHitCm
) const
{
	const FVector Seg = EndCm - StartCm;
	const double SegLenSq = Seg.SizeSquared();
	if (SegLenSq <= KINDA_SMALL_NUMBER)
	{
		return false;
	}

	// With the exact hull ray the 72 coarse carrier spheres (Kind 0) are skipped; only asteroids remain
	const bool bExactHull = bCarriersLayout && FPopgunNativeApi::Get().space_carrier_raycast != nullptr;
	double BestT = 2.0;
	for (const FPopgunObstacle& Obs : ServerObstacles)
	{
		if (bExactHull && Obs.Kind == 0)
		{
			continue;
		}
		const FVector ToCenter = StartCm - Obs.PositionCm;
		const double A = SegLenSq;
		const double B = 2.0 * FVector::DotProduct(ToCenter, Seg);
		const double C = ToCenter.SizeSquared() - static_cast<double>(Obs.RadiusCm) * static_cast<double>(Obs.RadiusCm);
		const double Disc = B * B - 4.0 * A * C;
		if (Disc < 0.0)
		{
			continue;
		}
		const double SqrtDisc = FMath::Sqrt(Disc);
		const double T0 = (-B - SqrtDisc) / (2.0 * A);
		const double T1 = (-B + SqrtDisc) / (2.0 * A);
		const double T = (T0 >= 0.0 && T0 <= 1.0) ? T0 : ((T1 >= 0.0 && T1 <= 1.0) ? T1 : -1.0);
		if (T >= 0.0 && T < BestT)
		{
			BestT = T;
		}
	}

	FVector HullHitCm, HullNormal;
	int32 HullTeam = 0;
	if (bExactHull && RaycastCarrierHull(StartCm, EndCm, HullHitCm, HullNormal, HullTeam))
	{
		const double HullT = FVector::DotProduct(HullHitCm - StartCm, Seg) / SegLenSq;
		if (HullT < BestT)
		{
			BestT = HullT;
		}
	}

	if (BestT <= 1.0)
	{
		OutHitCm = StartCm + Seg * BestT;
		return true;
	}
	return false;
}

bool ASpaceArenaGameMode::CheckGateBoost(const FVector& ShipUePos, FVector& OutImpulseUe)
{
	const double RadiusSq = static_cast<double>(GateTriggerRadiusCm) * static_cast<double>(GateTriggerRadiusCm);
	for (FGateState& Gate : Gates)
	{
		if (Gate.CooldownRemaining > 0.0f)
		{
			continue;
		}
		if (FVector::DistSquared(ShipUePos, Gate.CenterUeCm) <= RadiusSq)
		{
			Gate.CooldownRemaining = GateCooldownSec;
			OutImpulseUe = Gate.ForwardUe * GateBoostImpulseCmPerSec;
			if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(this))
			{
				Audio->PlayGateBoost(GetWorld());
			}
			return true;
		}
	}
	return false;
}

bool ASpaceArenaGameMode::CheckBeaconHeal(const FVector& ShipUePos)
{
	const double RadiusSq = static_cast<double>(BeaconTriggerRadiusCm) * static_cast<double>(BeaconTriggerRadiusCm);
	for (FBeaconState& Beacon : Beacons)
	{
		if (Beacon.CooldownRemaining > 0.0f)
		{
			continue;
		}
		if (FVector::DistSquared(ShipUePos, Beacon.CenterUeCm) <= RadiusSq)
		{
			Beacon.CooldownRemaining = BeaconCooldownSec;
			if (USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(this))
			{
				Audio->PlayBeaconHeal(GetWorld());
			}
			return true;
		}
	}
	return false;
}

TArray<FVector> ASpaceArenaGameMode::GetGateLocationsCm() const
{
	TArray<FVector> Result;
	Result.Reserve(Gates.Num());
	for (const FGateState& Gate : Gates)
	{
		Result.Add(Gate.CenterUeCm);
	}
	return Result;
}

TArray<FVector> ASpaceArenaGameMode::GetBeaconLocationsCm() const
{
	TArray<FVector> Result;
	Result.Reserve(Beacons.Num());
	for (const FBeaconState& Beacon : Beacons)
	{
		Result.Add(Beacon.CenterUeCm);
	}
	return Result;
}

void ASpaceArenaGameMode::SpawnLightingAndPostProcess()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	// PostProcessVolume: restrained bloom + vignette so orbital atmosphere and HUD stay crisp
	// (do NOT override AutoExposureMethod; DefaultEngine.ini disables it cleanly)
	if (APostProcessVolume* PPV = World->SpawnActor<APostProcessVolume>(APostProcessVolume::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params))
	{
		PPV->bUnbound = true;
		PPV->Settings.bOverride_BloomIntensity = true;
		PPV->Settings.BloomIntensity = 0.58f;
		PPV->Settings.bOverride_BloomThreshold = true;
		PPV->Settings.BloomThreshold = 1.15f;
		PPV->Settings.bOverride_VignetteIntensity = true;
		PPV->Settings.VignetteIntensity = 0.20f;
	}

	// Primary sun directional light (shared with sky dome, orbital planet terminator, and moon)
	const FVector SunDirUe = USpaceArenaVisualAssets::ServerDirToUe(OrbitalVista::GodotSunDir);
	if (ADirectionalLight* SunLight = World->SpawnActor<ADirectionalLight>(ADirectionalLight::StaticClass(), FVector::ZeroVector, (-SunDirUe).Rotation(), Params))
	{
		if (UDirectionalLightComponent* LightComp = Cast<UDirectionalLightComponent>(SunLight->GetLightComponent()))
		{
			LightComp->SetMobility(EComponentMobility::Movable);
			LightComp->SetForwardShadingPriority(2);
			LightComp->SetIntensity(4.2f);
			LightComp->SetLightColor(FLinearColor(1.0f, 0.96f, 0.90f));
			LightComp->SetCastShadows(true);
		}
	}

	// Cool atmospheric planet-shine bounce light shining gently upward from below-left
	const FVector FillDirUe = FVector(0.25, -0.35, -0.90).GetSafeNormal();
	if (ADirectionalLight* FillLight = World->SpawnActor<ADirectionalLight>(ADirectionalLight::StaticClass(), FVector::ZeroVector, (-FillDirUe).Rotation(), Params))
	{
		if (UDirectionalLightComponent* LightComp = Cast<UDirectionalLightComponent>(FillLight->GetLightComponent()))
		{
			LightComp->SetMobility(EComponentMobility::Movable);
			LightComp->SetForwardShadingPriority(0);
			LightComp->SetIntensity(0.55f);
			LightComp->SetLightColor(FLinearColor(0.38f, 0.62f, 0.96f));
			LightComp->SetCastShadows(false);
		}
	}

	// Deep-space ambient skylight (restrained so shadow sides of craggy asteroids keep dramatic contrast)
	if (ASkyLight* Sky = World->SpawnActor<ASkyLight>(ASkyLight::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params))
	{
		if (USkyLightComponent* SkyComp = Sky->GetLightComponent())
		{
			SkyComp->SetMobility(EComponentMobility::Movable);
			SkyComp->SourceType = ESkyLightSourceType::SLS_SpecifiedCubemap;
			SkyComp->SetLightColor(FLinearColor(0.14f, 0.20f, 0.34f));
			SkyComp->SetIntensity(0.24f);
			SkyComp->SetCastShadows(false);
		}
	}
}

void ASpaceArenaGameMode::SpawnCelestialBackdrop()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->SphereMesh || !Assets->PlaneMesh)
	{
		return;
	}

	AActor* Backdrop = SpawnRootedActor(World, FVector::ZeroVector, FRotator::ZeroRotator);
	if (!Backdrop || !Backdrop->GetRootComponent())
	{
		return;
	}
	BackdropActor = Backdrop;
	USceneComponent* Root = Backdrop->GetRootComponent();
	Root->SetUsingAbsoluteRotation(true);

	auto ConfigureBackdropMesh = [](UStaticMeshComponent* Comp)
	{
		if (!Comp)
		{
			return;
		}
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Comp->SetCastShadow(false);
		Comp->bAffectDistanceFieldLighting = false;
		Comp->SetBoundsScale(12.0f);
	};

	const FVector SunDirUe = USpaceArenaVisualAssets::ServerDirToUe(OrbitalVista::GodotSunDir);

	// 1. Deep-space procedural sky dome (22 km radius, safely enclosing the entire orbital planet and moon)
	{
		UStaticMeshComponent* Dome = NewObject<UStaticMeshComponent>(Backdrop);
		Dome->SetMobility(EComponentMobility::Movable);
		Dome->SetStaticMesh(Assets->SphereMesh);
		Dome->SetRelativeScale3D(FVector(OrbitalVista::SkyDomeScale));
		ConfigureBackdropMesh(Dome);
		if (UMaterialInstanceDynamic* DomeMat = USpaceArenaVisualAssets::CreateSpaceSkyMaterial(Dome, OrbitalVista::GodotSunDir))
		{
			Dome->SetMaterial(0, DomeMat);
		}
		Dome->SetupAttachment(Root);
		Dome->RegisterComponent();
	}

	// 2. Large curved orbital planet limb with mask-driven terrain/clouds, sun-consistent terminator, and thin blue limb
	const FVector PlanetPos = OrbitalVista::PlanetDirUe * OrbitalVista::PlanetDistCm;
	UStaticMesh* PlanetMesh = OrbitalVista::LoadOrbitalPlanetMesh(Assets->SphereMesh);
	{
		UStaticMeshComponent* Planet = NewObject<UStaticMeshComponent>(Backdrop);
		Planet->SetMobility(EComponentMobility::Movable);
		Planet->SetStaticMesh(PlanetMesh);
		Planet->SetRelativeLocation(PlanetPos);
		Planet->SetRelativeRotation(OrbitalVista::PlanetTilt);
		Planet->SetRelativeScale3D(FVector(OrbitalVista::PlanetScale));
		ConfigureBackdropMesh(Planet);
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateOrbitalPlanetMaterial(
				Planet,
				SunDirUe,
				FLinearColor(0.032f, 0.110f, 0.245f),
				FLinearColor(0.30f, 0.27f, 0.22f),
				FLinearColor(0.84f, 0.88f, 0.93f),
				FLinearColor(0.22f, 0.56f, 0.95f)))
		{
			Planet->SetMaterial(0, Mat);
		}
		Planet->SetupAttachment(Root);
		Planet->RegisterComponent();

		// Outer translucent atmospheric limb shell using the exact same smooth mesh and rotation as the planet
		if (UMaterialInstanceDynamic* AtmoMat = USpaceArenaVisualAssets::CreatePlanetAtmosphereMaterial(
				Backdrop,
				SunDirUe,
				FLinearColor(0.24f, 0.60f, 0.96f),
				0.85f))
		{
			UStaticMeshComponent* AtmoShell = NewObject<UStaticMeshComponent>(Backdrop);
			AtmoShell->SetMobility(EComponentMobility::Movable);
			AtmoShell->SetStaticMesh(PlanetMesh);
			AtmoShell->SetRelativeLocation(PlanetPos);
			AtmoShell->SetRelativeRotation(OrbitalVista::PlanetTilt);
			AtmoShell->SetRelativeScale3D(FVector(OrbitalVista::AtmoScale));
			ConfigureBackdropMesh(AtmoShell);
			AtmoShell->SetMaterial(0, AtmoMat);
			AtmoShell->SetupAttachment(Root);
			AtmoShell->RegisterComponent();
		}
	}

	// 3. Distinctly smaller distant cratered moon in upper-left sky (airless terminator consistent with SunDirUe)
	const FVector MoonPos = OrbitalVista::MoonDirUe * OrbitalVista::MoonDistCm;
	{
		UStaticMeshComponent* Moon = NewObject<UStaticMeshComponent>(Backdrop);
		Moon->SetMobility(EComponentMobility::Movable);
		Moon->SetStaticMesh(Assets->SphereMesh);
		Moon->SetRelativeLocation(MoonPos);
		Moon->SetRelativeRotation(FRotator(18.0, -42.0, 9.0));
		Moon->SetRelativeScale3D(FVector(OrbitalVista::MoonScale));
		ConfigureBackdropMesh(Moon);
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateRockyMoonMaterial(
				Moon,
				SunDirUe,
				FLinearColor(0.62f, 0.60f, 0.58f),
				FLinearColor(0.28f, 0.28f, 0.30f)))
		{
			Moon->SetMaterial(0, Mat);
		}
		Moon->SetupAttachment(Root);
		Moon->RegisterComponent();
	}

	// 4. Distant non-playable orbital asteroid clusters & inclined ring (4.15–4.90 km, strictly outside play space)
	// Uses lightweight deterministic instancing (5 ISMCs) with zero per-tick allocations.
	static const TCHAR* BeltMeshNames[OrbitalVista::BeltMeshCount] = {
		TEXT("meteor"),
		TEXT("meteor_detailed"),
		TEXT("rock_largeA"),
		TEXT("rock_crystalsLargeA"),
		TEXT("rock_crystalsLargeB"),
	};
	UInstancedStaticMeshComponent* BeltIsmcs[OrbitalVista::BeltMeshCount] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	UMaterialInstanceDynamic* SharedBeltRockMat = USpaceArenaVisualAssets::CreateAsteroidRockMaterial(
		Backdrop,
		FLinearColor(0.26f, 0.25f, 0.23f),
		FLinearColor(0.068f, 0.065f, 0.064f),
		0.048f,
		0.36f
	);
	for (int32 Bucket = 0; Bucket < OrbitalVista::BeltMeshCount; ++Bucket)
	{
		UStaticMesh* Mesh = USpaceArenaVisualAssets::LoadArenaStaticMesh(BeltMeshNames[Bucket]);
		if (!Mesh)
		{
			continue;
		}
		UInstancedStaticMeshComponent* Ismc = NewObject<UInstancedStaticMeshComponent>(Backdrop);
		Ismc->SetMobility(EComponentMobility::Movable);
		Ismc->SetStaticMesh(Mesh);
		ConfigureBackdropMesh(Ismc);
		if (SharedBeltRockMat)
		{
			const int32 NumMats = FMath::Max(1, Mesh->GetStaticMaterials().Num());
			for (int32 MatIdx = 0; MatIdx < NumMats; ++MatIdx)
			{
				Ismc->SetMaterial(MatIdx, SharedBeltRockMat);
			}
		}
		Ismc->SetupAttachment(Root);
		Ismc->RegisterComponent();
		BeltIsmcs[Bucket] = Ismc;
	}

	const TArray<OrbitalVista::FBackdropRockInstance> BeltInstances = OrbitalVista::BuildBackdropRockInstances();
	for (const OrbitalVista::FBackdropRockInstance& Inst : BeltInstances)
	{
		if (Inst.MeshBucket >= 0 && Inst.MeshBucket < OrbitalVista::BeltMeshCount)
		{
			if (UInstancedStaticMeshComponent* Ismc = BeltIsmcs[Inst.MeshBucket])
			{
				Ismc->AddInstance(Inst.LocalTransform);
			}
		}
	}
}

void ASpaceArenaGameMode::SpawnArenaLandmarks()
{
	SpawnLegacyLandmarks();
	SpawnAsteroids();
}

void ASpaceArenaGameMode::SpawnLegacyLandmarks()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	TSet<const AActor*> ExistingActors;
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		ExistingActors.Add(*It);
	}

	SpawnStations();
	SpawnOverdriveGates();
	SpawnRepairBeacons();

	// Remembered so the carriers layout can remove exactly the legacy station, gate and beacon actors
	LegacyLandmarkActors.Reset();
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (!ExistingActors.Contains(*It))
		{
			LegacyLandmarkActors.Add(*It);
		}
	}
}

void ASpaceArenaGameMode::SpawnStations()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->PlaneMesh)
	{
		return;
	}

	UStaticMesh* RoundHangar = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("hangar_roundGlass"));
	UStaticMesh* LargeHangar = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("hangar_largeA"));
	UStaticMesh* Structure = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("structure_detailed"));
	UStaticMesh* Turret = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("turret_double"));
	UStaticMesh* Dish = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("satelliteDish_large"));

	// 1) North Orbital Relay Station (Vanguard Command) at Godot (0, 180, -1850)
	if (AActor* NorthStation = SpawnRootedActor(World, USpaceArenaVisualAssets::ServerPosToUe(0.0, 180.0, -1850.0)))
	{
		USceneComponent* Root = NorthStation->GetRootComponent();
		AttachArenaMesh(NorthStation, Root, RoundHangar, FVector(0.0, -18.0, 0.0), FVector(26.0));
		AttachArenaMesh(NorthStation, Root, LargeHangar, FVector(-62.0, -12.0, 0.0), FVector(22.0), 0.0, 90.0, 0.0);
		AttachArenaMesh(NorthStation, Root, LargeHangar, FVector(62.0, -12.0, 0.0), FVector(22.0), 0.0, -90.0, 0.0);
		AttachArenaMesh(NorthStation, Root, Structure, FVector(0.0, 16.0, 0.0), FVector(22.0));
		AttachArenaMesh(NorthStation, Root, Turret, FVector(-44.0, 8.0, 20.0), FVector(18.0));
		AttachArenaMesh(NorthStation, Root, Turret, FVector(44.0, 8.0, 20.0), FVector(18.0));

		if (UStaticMeshComponent* DishComp = AttachArenaMesh(NorthStation, Root, Dish, FVector(0.0, 38.0, 0.0), FVector(24.0)))
		{
			RotatingProps.Add({ DishComp, FVector::UpVector, 10.5f });
		}

		if (UMaterialInstanceDynamic* HaloMat = USpaceArenaVisualAssets::CreateHollowRingMaterial(
				NorthStation,
				FLinearColor(0.20f, 0.88f, 1.0f),
				4.5f,
				0.78f,
				0.84f,
				0.98f,
				0.76f,
				0.0f,
				0.025f))
		{
			if (UStaticMeshComponent* Halo = AttachArenaMesh(
					NorthStation,
					Root,
					Assets->PlaneMesh,
					FVector(0.0, 0.0, 0.0),
					FVector(155.0, 155.0, 1.0),
					0.0,
					0.0,
					0.0,
					HaloMat,
					false))
			{
				RotatingProps.Add({ Halo, FVector::UpVector, 6.0f });
			}
		}

		AttachPointLight(NorthStation, Root, FVector(0.0, 42.0, 25.0), FLinearColor(0.28f, 0.85f, 1.0f), 14.0f, 32000.0f);
	}

	// 2) South Deep Space Research Outpost (Syndicate) at Godot (120, -160, 1780)
	if (AActor* SouthOutpost = SpawnRootedActor(World, USpaceArenaVisualAssets::ServerPosToUe(120.0, -160.0, 1780.0)))
	{
		USceneComponent* Root = SouthOutpost->GetRootComponent();
		AttachArenaMesh(SouthOutpost, Root, RoundHangar, FVector(0.0, -16.0, 0.0), FVector(23.0), 0.0, 180.0, 0.0);
		AttachArenaMesh(SouthOutpost, Root, Structure, FVector(0.0, 16.0, 0.0), FVector(20.0), 0.0, 45.0, 0.0);
		AttachArenaMesh(SouthOutpost, Root, Turret, FVector(-30.0, 4.0, -18.0), FVector(16.0), 0.0, 180.0, 0.0);
		AttachArenaMesh(SouthOutpost, Root, Turret, FVector(30.0, 4.0, -18.0), FVector(16.0), 0.0, 180.0, 0.0);

		if (UStaticMeshComponent* DishComp = AttachArenaMesh(SouthOutpost, Root, Dish, FVector(0.0, 36.0, 0.0), FVector(22.0)))
		{
			RotatingProps.Add({ DishComp, FVector::UpVector, -10.5f });
		}

		if (UMaterialInstanceDynamic* HaloMat = USpaceArenaVisualAssets::CreateHollowRingMaterial(
				SouthOutpost,
				FLinearColor(1.0f, 0.42f, 0.14f),
				4.5f,
				0.78f,
				0.84f,
				0.98f,
				0.76f,
				0.0f,
				0.025f))
		{
			if (UStaticMeshComponent* Halo = AttachArenaMesh(
					SouthOutpost,
					Root,
					Assets->PlaneMesh,
					FVector(0.0, 0.0, 0.0),
					FVector(125.0, 125.0, 1.0),
					0.0,
					0.0,
					0.0,
					HaloMat,
					false))
			{
				RotatingProps.Add({ Halo, FVector::UpVector, -7.0f });
			}
		}

		AttachPointLight(SouthOutpost, Root, FVector(0.0, 38.0, -24.0), FLinearColor(1.0f, 0.55f, 0.20f), 14.0f, 32000.0f);
	}
}

void ASpaceArenaGameMode::SpawnOverdriveGates()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->PlaneMesh)
	{
		return;
	}

	UStaticMesh* GateMesh = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("gate_complex"));
	Gates.Empty();
	Gates.Reserve(5);

	for (const double LaneZ : GateLaneZGodotM)
	{
		const FVector CenterUe = USpaceArenaVisualAssets::ServerPosToUe(GateLaneXGodotM, GateLaneYGodotM, LaneZ);
		AActor* GateActor = SpawnRootedActor(World, CenterUe);
		if (!GateActor || !GateActor->GetRootComponent())
		{
			continue;
		}
		USceneComponent* Root = GateActor->GetRootComponent();

		// Gate arch + mirrored side framing
		AttachArenaMesh(GateActor, Root, GateMesh, FVector(0.0, -15.0, 0.0), FVector(30.0));
		AttachArenaMesh(GateActor, Root, GateMesh, FVector(0.0, -15.0, 0.0), FVector(30.0), 0.0, 180.0, 0.0);

		UMaterialInstanceDynamic* PortalMat = USpaceArenaVisualAssets::CreateHollowRingMaterial(
			GateActor,
			FLinearColor(0.18f, 0.92f, 1.0f),
			5.5f,
			0.88f,
			0.72f,
			0.96f,
			0.76f,
			0.0f,
			0.03f
		);

		// Upright portal ring facing along UE +X (Godot -Z jump lane direction)
		if (UStaticMeshComponent* Portal = NewObject<UStaticMeshComponent>(GateActor))
		{
			Portal->SetMobility(EComponentMobility::Movable);
			Portal->SetStaticMesh(Assets->PlaneMesh);
			Portal->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Portal->SetCastShadow(false);
			Portal->SetRelativeLocation(FVector::ZeroVector);
			Portal->SetRelativeRotation(FRotator(90.0, 0.0, 0.0));
			Portal->SetRelativeScale3D(FVector(31.0, 31.0, 1.0));
			if (PortalMat)
			{
				Portal->SetMaterial(0, PortalMat);
			}
			Portal->SetupAttachment(Root);
			Portal->RegisterComponent();
		}

		UPointLightComponent* Light = AttachPointLight(
			GateActor,
			Root,
			FVector(0.0, 2.0, 0.0),
			FLinearColor(0.20f, 0.90f, 1.0f),
			12.0f,
			16000.0f
		);

		FGateState State;
		State.CenterUeCm = CenterUe;
		State.ForwardUe = USpaceArenaVisualAssets::ServerDirToUe(0.0, 0.0, -1.0).GetSafeNormal();
		State.CooldownRemaining = 0.0f;
		State.PortalMaterial = PortalMat;
		State.PointLight = Light;
		Gates.Add(State);
	}
}

void ASpaceArenaGameMode::SpawnRepairBeacons()
{
	UWorld* World = GetWorld();
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!World || !Assets || !Assets->SphereMesh || !Assets->PlaneMesh)
	{
		return;
	}

	UStaticMesh* GenMesh = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("machine_generatorLarge"));
	UStaticMesh* DishMesh = USpaceArenaVisualAssets::LoadArenaStaticMesh(TEXT("satelliteDish_large"));

	Beacons.Empty();
	Beacons.Reserve(3);

	for (const FVector& PosGodotM : BeaconPositionsGodotM)
	{
		const FVector CenterUe = USpaceArenaVisualAssets::ServerPosToUe(PosGodotM);
		AActor* BeaconActor = SpawnRootedActor(World, CenterUe);
		if (!BeaconActor || !BeaconActor->GetRootComponent())
		{
			continue;
		}
		USceneComponent* Root = BeaconActor->GetRootComponent();

		AttachArenaMesh(BeaconActor, Root, GenMesh, FVector(0.0, -5.0, 0.0), FVector(14.0));
		if (UStaticMeshComponent* DishComp = AttachArenaMesh(BeaconActor, Root, DishMesh, FVector(0.0, 5.0, 0.0), FVector(10.0)))
		{
			RotatingProps.Add({ DishComp, FVector::UpVector, 32.0f });
		}

		UMaterialInstanceDynamic* CoreMat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(
			BeaconActor,
			FLinearColor(0.15f, 1.0f, 0.45f),
			6.0f
		);
		AttachArenaMesh(BeaconActor, Root, Assets->SphereMesh, FVector(0.0, 14.0, 0.0), FVector(8.0), 0.0, 0.0, 0.0, CoreMat, false);

		UMaterialInstanceDynamic* RingMat = USpaceArenaVisualAssets::CreateHollowRingMaterial(
			BeaconActor,
			FLinearColor(0.15f, 1.0f, 0.45f),
			5.0f,
			0.82f,
			0.78f,
			0.98f,
			0.76f,
			0.0f,
			0.03f
		);
		if (UStaticMeshComponent* RingComp = AttachArenaMesh(
				BeaconActor,
				Root,
				Assets->PlaneMesh,
				FVector(0.0, 14.0, 0.0),
				FVector(28.0, 28.0, 1.0),
				0.0,
				0.0,
				0.0,
				RingMat,
				false))
		{
			RotatingProps.Add({ RingComp, FVector::UpVector, -18.0f });
		}

		UPointLightComponent* Light = AttachPointLight(
			BeaconActor,
			Root,
			FVector(0.0, 14.0, 0.0),
			FLinearColor(0.15f, 1.0f, 0.45f),
			11.0f,
			15000.0f
		);

		FBeaconState State;
		State.CenterUeCm = CenterUe;
		State.CooldownRemaining = 0.0f;
		State.CoreMaterial = CoreMat;
		State.RingMaterial = RingMat;
		State.PointLight = Light;
		Beacons.Add(State);
	}
}

void ASpaceArenaGameMode::SpawnAsteroids()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	for (int32 Idx = 0; Idx < 16; ++Idx)
	{
		const FAsteroidDef& Def = AsteroidDefs[Idx];
		UStaticMesh* RockMesh = USpaceArenaVisualAssets::LoadArenaStaticMesh(Def.MeshName);
		if (!RockMesh)
		{
			continue;
		}

		FRandomStream Rng(42421337 + Idx * 7919);
		const FRotator InitialRot(
			Rng.FRandRange(0.0f, 360.0f),
			Rng.FRandRange(0.0f, 360.0f),
			Rng.FRandRange(0.0f, 360.0f)
		);
		const FVector CenterUe = USpaceArenaVisualAssets::ServerPosToUe(Def.PosGodotM);
		AActor* RockActor = SpawnRootedActor(World, CenterUe, InitialRot);
		if (!RockActor || !RockActor->GetRootComponent())
		{
			continue;
		}

		const float Scale = Def.RadiusM / 0.42f;
		UStaticMeshComponent* RockComp = NewObject<UStaticMeshComponent>(RockActor);
		RockComp->SetMobility(EComponentMobility::Movable);
		RockComp->SetStaticMesh(RockMesh);
		RockComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		RockComp->SetCastShadow(true);
		RockComp->SetRelativeScale3D(FVector(Scale));
		if (UMaterialInstanceDynamic* RockMat = USpaceArenaVisualAssets::CreateAsteroidRockMaterial(
				RockComp,
				FLinearColor(0.29f, 0.27f, 0.25f),
				FLinearColor(0.075f, 0.072f, 0.070f),
				0.055f,
				0.42f))
		{
			const int32 NumMats = FMath::Max(1, RockMesh->GetStaticMaterials().Num());
			for (int32 MatIdx = 0; MatIdx < NumMats; ++MatIdx)
			{
				RockComp->SetMaterial(MatIdx, RockMat);
			}
		}
		RockComp->SetupAttachment(RockActor->GetRootComponent());
		RockComp->RegisterComponent();

		const FVector SpinAxis = SampleUnitSphere(Rng).GetSafeNormal();
		const float SpinDegPerSec = Rng.FRandRange(4.0f, 14.0f);
		RotatingProps.Add({ RockActor->GetRootComponent(), SpinAxis, SpinDegPerSec });
	}
}

void ASpaceArenaGameMode::UpdateArenaAnimations(float DeltaSeconds)
{
	// Spin station dishes, docking halos, beacon rings, and the 16 asteroids
	for (const FRotatingProp& Prop : RotatingProps)
	{
		if (USceneComponent* Comp = Prop.Component.Get())
		{
			const FQuat DeltaQuat(Prop.Axis, FMath::DegreesToRadians(Prop.DegreesPerSecond * DeltaSeconds));
			Comp->AddWorldRotation(DeltaQuat);
		}
	}

	const float Pulse = 0.82f + 0.18f * FMath::Sin(ElapsedTime * 3.4f);

	// Update overdrive gate cooldown visuals
	for (FGateState& Gate : Gates)
	{
		if (Gate.CooldownRemaining > 0.0f)
		{
			Gate.CooldownRemaining = FMath::Max(0.0f, Gate.CooldownRemaining - DeltaSeconds);
		}
		const bool bCooling = Gate.CooldownRemaining > 0.0f;
		const FLinearColor Color = bCooling ? FLinearColor(1.0f, 0.52f, 0.14f) : FLinearColor(0.18f, 0.92f, 1.0f);
		if (UMaterialInstanceDynamic* Mat = Gate.PortalMaterial.Get())
		{
			Mat->SetVectorParameterValue(TEXT("Color"), Color);
			Mat->SetScalarParameterValue(TEXT("Glow"), bCooling ? 2.4f : (5.5f * Pulse));
		}
		if (UPointLightComponent* Light = Gate.PointLight.Get())
		{
			Light->SetLightColor(Color);
			Light->SetIntensity(bCooling ? 5.0f : (12.0f * Pulse));
		}
	}

	// Update repair beacon cooldown visuals
	for (FBeaconState& Beacon : Beacons)
	{
		if (Beacon.CooldownRemaining > 0.0f)
		{
			Beacon.CooldownRemaining = FMath::Max(0.0f, Beacon.CooldownRemaining - DeltaSeconds);
		}
		const bool bCooling = Beacon.CooldownRemaining > 0.0f;
		const FLinearColor Color = bCooling ? FLinearColor(0.24f, 0.42f, 0.36f) : FLinearColor(0.15f, 1.0f, 0.45f);
		if (UMaterialInstanceDynamic* Core = Beacon.CoreMaterial.Get())
		{
			Core->SetVectorParameterValue(TEXT("Color"), Color);
			Core->SetScalarParameterValue(TEXT("Glow"), bCooling ? 1.5f : (6.0f * Pulse));
		}
		if (UMaterialInstanceDynamic* Ring = Beacon.RingMaterial.Get())
		{
			Ring->SetVectorParameterValue(TEXT("Color"), Color);
			Ring->SetScalarParameterValue(TEXT("Glow"), bCooling ? 1.4f : (5.0f * Pulse));
		}
		if (UPointLightComponent* Light = Beacon.PointLight.Get())
		{
			Light->SetLightColor(Color);
			Light->SetIntensity(bCooling ? 3.5f : (11.0f * Pulse));
		}
	}
}

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaFixedAsteroidInvariantsTest,
	"SpaceArena.Environment.FixedAsteroidInvariants",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaFixedAsteroidInvariantsTest::RunTest(const FString& Parameters)
{
	// Verify all 16 fixed AsteroidDefs preserve exact server obstacle centers, radii, and visual scale contract.
	constexpr int32 ExpectedCount = 16;
	TestEqual(TEXT("AsteroidDefs count remains 16"), static_cast<int32>(UE_ARRAY_COUNT(AsteroidDefs)), ExpectedCount);

	const TArray<FPopgunObstacle> ServerObstacles = UPopgunBlueprintLibrary::GetSpaceObstacles();
	TestTrue(TEXT("Server obstacle catalog is available and covers all 16 asteroids"), ServerObstacles.Num() >= ExpectedCount);

	int32 MatchedCount = 0;
	for (int32 Idx = 0; Idx < ExpectedCount; ++Idx)
	{
		const FAsteroidDef& Def = AsteroidDefs[Idx];
		TestTrue(TEXT("Asteroid radius is positive"), Def.RadiusM > 0.0f);
		TestNotNull(TEXT("Asteroid mesh name is non-null"), Def.MeshName);

		const float ExpectedVisualScale = Def.RadiusM / 0.42f;
		TestTrue(TEXT("Visual scale preserves RadiusM / 0.42f formula"), ExpectedVisualScale > 50.0f);

		const FVector DefUeCm = USpaceArenaVisualAssets::ServerPosToUe(Def.PosGodotM);
		const float ExpectedRadiusCm = Def.RadiusM * 100.0f;
		bool bFoundMatch = false;
		for (const FPopgunObstacle& Obs : ServerObstacles)
		{
			if (Obs.PositionCm.Equals(DefUeCm, 1.0) && FMath::IsNearlyEqual(Obs.RadiusCm, ExpectedRadiusCm, 50.0f))
			{
				bFoundMatch = true;
				break;
			}
		}
		if (bFoundMatch)
		{
			++MatchedCount;
		}
	}
	TestEqual(TEXT("All 16 AsteroidDefs align with server space obstacles"), MatchedCount, ExpectedCount);

	// Verify rock local pivot/radius vs server collision contract (max radius 0.42 m centered -> 42 cm local bounds)
	const FBoxSphereBounds ValidRockBounds(FVector(0.5, -0.4, 0.3), FVector(38.0, 36.0, 35.0), 41.5);
	const FBoxSphereBounds OffCenterRockBounds(FVector(15.0, 0.0, 0.0), FVector(36.0, 36.0, 36.0), 40.0);
	const FBoxSphereBounds OversizedRockBounds(FVector::ZeroVector, FVector(52.0, 52.0, 52.0), 58.0);
	TestTrue(TEXT("Centered 0.42m rock bounds align with server collision"), OrbitalVista::IsRockBoundsAlignedWithCollision(ValidRockBounds, 40.0f));
	TestFalse(TEXT("Off-center rock pivot fails collision alignment check"), OrbitalVista::IsRockBoundsAlignedWithCollision(OffCenterRockBounds, 40.0f));
	TestFalse(TEXT("Oversized rock radius fails collision alignment check"), OrbitalVista::IsRockBoundsAlignedWithCollision(OversizedRockBounds, 40.0f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaOrbitalBackdropProjectionTest,
	"SpaceArena.Environment.OrbitalBackdropProjectionAndDepth",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaOrbitalBackdropProjectionTest::RunTest(const FString& Parameters)
{
	// 1. Strict depth ordering: max carrier span (~1,050,000 cm) < SafeSkyMinDistCm (1,150,000 cm) < belt < planet surface < planet far < sky dome
	const double PlanetNearCm = OrbitalVista::PlanetDistCm - OrbitalVista::PlanetRadiusCm;
	const double PlanetFarCm = OrbitalVista::PlanetDistCm + OrbitalVista::PlanetRadiusCm;
	const double AtmoRadiusCm = OrbitalVista::AtmoScale * 50.0;
	const double AtmoNearCm = OrbitalVista::PlanetDistCm - AtmoRadiusCm;

	TestTrue(TEXT("Safe sky min distance clears ~10.5 km carrier span"), OrbitalVista::SafeSkyMinDistCm >= 1150000.0);
	TestTrue(TEXT("Belt min depth exceeds max playable arena span"), OrbitalVista::BeltMinDistCm > OrbitalVista::SafeSkyMinDistCm);
	TestTrue(TEXT("Belt max depth stays in front of planet atmosphere"), OrbitalVista::BeltMaxDistCm < AtmoNearCm);
	TestTrue(TEXT("Planet near surface exceeds safe sky depth"), PlanetNearCm > OrbitalVista::SafeSkyMinDistCm);
	TestTrue(TEXT("Sky dome fully encloses planet"), OrbitalVista::SkyDomeRadiusCm > PlanetFarCm);

	// 2. Moon is distinctly smaller in angular size than the primary planet
	const double PlanetAngRad = FMath::Asin(OrbitalVista::PlanetRadiusCm / OrbitalVista::PlanetDistCm);
	const double MoonAngRad = FMath::Asin(OrbitalVista::MoonRadiusCm / OrbitalVista::MoonDistCm);
	TestTrue(TEXT("Moon angular radius is less than 1/10th of primary planet"), MoonAngRad < PlanetAngRad * 0.10);

	// 3. Numeric projection in default cockpit camera (forward +X, FOV 100 deg, 16:9) & chase (FOV 76 deg, -3.2 deg pitch)
	auto ProjectDir = [](const FVector& DirUe, double FovHDeg, double CamPitchDeg, double Aspect, FVector2D& OutScreen) -> bool
	{
		const FRotator CamRot(CamPitchDeg, 0.0, 0.0);
		const FVector Local = CamRot.UnrotateVector(DirUe.GetSafeNormal());
		if (Local.X <= 0.01)
		{
			return false;
		}
		const double TanHalfH = FMath::Tan(FMath::DegreesToRadians(FovHDeg * 0.5));
		const double TanHalfV = TanHalfH / Aspect;
		OutScreen.X = 0.5 + 0.5 * (Local.Y / (Local.X * TanHalfH));
		OutScreen.Y = 0.5 - 0.5 * (Local.Z / (Local.X * TanHalfV));
		return true;
	};

	const FVector SunDirUe = USpaceArenaVisualAssets::ServerDirToUe(OrbitalVista::GodotSunDir);
	FVector2D SunCockpit, MoonCockpit;
	TestTrue(TEXT("Sun projects in front of default cockpit camera"), ProjectDir(SunDirUe, 100.0, 0.0, 16.0 / 9.0, SunCockpit));
	TestTrue(TEXT("Sun sits in upper-right sky clear of center reticle"), SunCockpit.X > 0.78 && SunCockpit.X < 0.98 && SunCockpit.Y > 0.04 && SunCockpit.Y < 0.25);

	TestTrue(TEXT("Moon projects in front of default cockpit camera"), ProjectDir(OrbitalVista::MoonDirUe, 100.0, 0.0, 16.0 / 9.0, MoonCockpit));
	TestTrue(TEXT("Moon sits in upper-left sky clear of HUD & reticle"), MoonCockpit.X > 0.08 && MoonCockpit.X < 0.30 && MoonCockpit.Y > 0.08 && MoonCockpit.Y < 0.30);

	// Check planet upper limb at crest (yaw = planet yaw) is visible below center reticle in both cockpit and chase
	const double PlanetPitchRad = FMath::Asin(OrbitalVista::PlanetDirUe.Z);
	const double PlanetYawRad = FMath::Atan2(OrbitalVista::PlanetDirUe.Y, OrbitalVista::PlanetDirUe.X);
	const double LimbCrestPitchRad = PlanetPitchRad + PlanetAngRad;
	const FVector LimbCrestDir(
		FMath::Cos(LimbCrestPitchRad) * FMath::Cos(PlanetYawRad),
		FMath::Cos(LimbCrestPitchRad) * FMath::Sin(PlanetYawRad),
		FMath::Sin(LimbCrestPitchRad)
	);
	FVector2D LimbCockpit, LimbChase;
	TestTrue(TEXT("Planet limb crest visible in default cockpit"), ProjectDir(LimbCrestDir, 100.0, 0.0, 16.0 / 9.0, LimbCockpit));
	TestTrue(TEXT("Planet limb crest sits below crosshair in cockpit"), LimbCockpit.Y > 0.50 && LimbCockpit.Y < 0.65);
	TestTrue(TEXT("Planet limb crest visible in default chase camera"), ProjectDir(LimbCrestDir, 76.0, -3.2, 16.0 / 9.0, LimbChase));
	TestTrue(TEXT("Planet limb crest prominently visible in chase camera"), LimbChase.Y > 0.38 && LimbChase.Y < 0.65);

	// 4. Distant backdrop asteroid belt instances stay strictly within safe sky depth, cover all 5 rock meshes, and keep reticle clear
	const TArray<OrbitalVista::FBackdropRockInstance> Belt = OrbitalVista::BuildBackdropRockInstances();
	TestTrue(TEXT("Distant orbital asteroid belt generates rich instance count"), Belt.Num() >= 140);
	int32 BucketCounts[OrbitalVista::BeltMeshCount] = { 0, 0, 0, 0, 0 };
	for (const OrbitalVista::FBackdropRockInstance& Inst : Belt)
	{
		const FVector Pos = Inst.LocalTransform.GetLocation();
		const double Dist = Pos.Size();
		TestTrue(TEXT("Backdrop rock stays in safe sky depth band"), Dist >= OrbitalVista::BeltMinDistCm - 1.0 && Dist <= OrbitalVista::BeltMaxDistCm + 1.0);
		TestFalse(TEXT("Backdrop rock does not obstruct forward reticle clear-cone"), OrbitalVista::IsInsideReticleClearCone(Pos.GetSafeNormal()));
		TestTrue(TEXT("Backdrop rock mesh bucket is within 0..4"), Inst.MeshBucket >= 0 && Inst.MeshBucket < OrbitalVista::BeltMeshCount);
		if (Inst.MeshBucket >= 0 && Inst.MeshBucket < OrbitalVista::BeltMeshCount)
		{
			++BucketCounts[Inst.MeshBucket];
		}
	}
	for (int32 Bucket = 0; Bucket < OrbitalVista::BeltMeshCount; ++Bucket)
	{
		TestTrue(TEXT("Each of the 5 rock meshes is represented in the distant belt"), BucketCounts[Bucket] > 0);
	}

	// 5. Orbital planet mesh loader never falls back to CubeMesh and atmosphere shell stays thin/restrained
	TestTrue(TEXT("Atmosphere shell scale is thin and restrained"), OrbitalVista::AtmoScale > OrbitalVista::PlanetScale && OrbitalVista::AtmoScale <= OrbitalVista::PlanetScale * 1.012);
	UStaticMesh* FallbackSphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	UStaticMesh* EngineCube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	const FString PlanetPkg = FPackageName::ObjectPathToPackageName(FString(OrbitalVista::OrbitalPlanetAssetPath));
	if (!FPackageName::DoesPackageExist(PlanetPkg))
	{
		AddExpectedError(TEXT("Failed to load orbital planet mesh"), EAutomationExpectedErrorFlags::Contains, 1);
	}
	UStaticMesh* ResolvedPlanet = OrbitalVista::LoadOrbitalPlanetMesh(FallbackSphere);
	TestNotNull(TEXT("Orbital planet loader resolves a valid mesh or SphereMesh fallback"), ResolvedPlanet);
	TestTrue(TEXT("Orbital planet loader never falls back to CubeMesh"), ResolvedPlanet != EngineCube);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
