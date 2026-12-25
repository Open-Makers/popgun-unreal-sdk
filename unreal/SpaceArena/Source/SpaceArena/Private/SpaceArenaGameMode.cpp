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
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/RandomStream.h"
#include "PopgunBlueprintLibrary.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaHud.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

namespace
{
	struct FAsteroidDef
	{
		FVector PosGodotM;
		float RadiusM;
		const TCHAR* MeshName;
	};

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
}

void ASpaceArenaGameMode::SyncBackdropToCamera(const FVector& CameraWorldLoc)
{
	if (AActor* Backdrop = BackdropActor.Get())
	{
		Backdrop->SetActorLocation(CameraWorldLoc);
	}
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

	double BestT = 2.0;
	for (const FPopgunObstacle& Obs : ServerObstacles)
	{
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

	// PostProcessVolume: bloom + vignette only (do NOT override AutoExposureMethod; DefaultEngine.ini disables it cleanly)
	if (APostProcessVolume* PPV = World->SpawnActor<APostProcessVolume>(APostProcessVolume::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params))
	{
		PPV->bUnbound = true;
		PPV->Settings.bOverride_BloomIntensity = true;
		PPV->Settings.BloomIntensity = 1.25f;
		PPV->Settings.bOverride_BloomThreshold = true;
		PPV->Settings.BloomThreshold = 0.80f;
		PPV->Settings.bOverride_VignetteIntensity = true;
		PPV->Settings.VignetteIntensity = 0.22f;
	}

	// Primary sun directional light (matches Godot SUN_DIR = (0.433, 0.156, -0.888))
	const FVector GodotSunDir = FVector(0.433, 0.156, -0.888).GetSafeNormal();
	const FVector SunDirUe = USpaceArenaVisualAssets::ServerDirToUe(GodotSunDir);
	if (ADirectionalLight* SunLight = World->SpawnActor<ADirectionalLight>(ADirectionalLight::StaticClass(), FVector::ZeroVector, (-SunDirUe).Rotation(), Params))
	{
		if (UDirectionalLightComponent* LightComp = Cast<UDirectionalLightComponent>(SunLight->GetLightComponent()))
		{
			LightComp->SetMobility(EComponentMobility::Movable);
			LightComp->SetForwardShadingPriority(2);
			LightComp->SetIntensity(3.8f);
			LightComp->SetLightColor(FLinearColor(1.0f, 0.96f, 0.88f));
			LightComp->SetCastShadows(true);
		}
	}

	// Soft cool-blue rim fill directional light (lower forward shading priority so it never competes with SunLight)
	const FVector FillDirUe = USpaceArenaVisualAssets::ServerDirToUe(FVector(-0.438, -0.25, 0.86).GetSafeNormal());
	if (ADirectionalLight* FillLight = World->SpawnActor<ADirectionalLight>(ADirectionalLight::StaticClass(), FVector::ZeroVector, (-FillDirUe).Rotation(), Params))
	{
		if (UDirectionalLightComponent* LightComp = Cast<UDirectionalLightComponent>(FillLight->GetLightComponent()))
		{
			LightComp->SetMobility(EComponentMobility::Movable);
			LightComp->SetForwardShadingPriority(0);
			LightComp->SetIntensity(0.48f);
			LightComp->SetLightColor(FLinearColor(0.45f, 0.62f, 0.95f));
			LightComp->SetCastShadows(false);
		}
	}

	// Subtle space ambient skylight
	if (ASkyLight* Sky = World->SpawnActor<ASkyLight>(ASkyLight::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params))
	{
		if (USkyLightComponent* SkyComp = Sky->GetLightComponent())
		{
			SkyComp->SetMobility(EComponentMobility::Movable);
			SkyComp->SourceType = ESkyLightSourceType::SLS_SpecifiedCubemap;
			SkyComp->SetLightColor(FLinearColor(0.18f, 0.24f, 0.38f));
			SkyComp->SetIntensity(0.35f);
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
		Comp->SetBoundsScale(10.0f);
	};

	const FVector GodotSunDir = FVector(0.433, 0.156, -0.888).GetSafeNormal();
	const FVector SunDirUe = USpaceArenaVisualAssets::ServerDirToUe(GodotSunDir);

	// Procedural space sky dome (1:1 Godot SKY_SHADER_CODE: 3 twinkling star layers, FBM nebulae, blazing sun + corona + flare)
	// SphereMesh radius is 50 cm -> scale 9000 = 450,000 cm (4.5 km), safely enclosing the Gas Giant (2.8 km) and arena (+/-1 km).
	{
		UStaticMeshComponent* Dome = NewObject<UStaticMeshComponent>(Backdrop);
		Dome->SetMobility(EComponentMobility::Movable);
		Dome->SetStaticMesh(Assets->SphereMesh);
		Dome->SetRelativeScale3D(FVector(9000.0));
		ConfigureBackdropMesh(Dome);
		if (UMaterialInstanceDynamic* DomeMat = USpaceArenaVisualAssets::CreateSpaceSkyMaterial(Dome, GodotSunDir))
		{
			Dome->SetMaterial(0, DomeMat);
		}
		Dome->SetupAttachment(Root);
		Dome->RegisterComponent();
	}

	// Ringed Gas Giant (matches Godot PLANET_DIR = (-0.438, 0.052, -0.897) and angular radius 882 / 5040 = 0.175 rad)
	const FVector GiantDirUe = USpaceArenaVisualAssets::ServerDirToUe(FVector(-0.438, 0.052, -0.897).GetSafeNormal());
	const FVector GiantPos = GiantDirUe * 280000.0;
	const FRotator GiantTilt = USpaceArenaVisualAssets::ServerEulerDegToUeRotator(13.0, 0.0, 19.0);
	{
		UStaticMeshComponent* Planet = NewObject<UStaticMeshComponent>(Backdrop);
		Planet->SetMobility(EComponentMobility::Movable);
		Planet->SetStaticMesh(Assets->SphereMesh);
		Planet->SetRelativeLocation(GiantPos);
		Planet->SetRelativeRotation(GiantTilt);
		Planet->SetRelativeScale3D(FVector(980.0));
		ConfigureBackdropMesh(Planet);
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateGasGiantMaterial(
				Planet,
				SunDirUe,
				FLinearColor(0.87f, 0.76f, 0.64f),
				FLinearColor(0.31f, 0.27f, 0.43f),
				FLinearColor(0.45f, 0.68f, 0.95f)))
		{
			Planet->SetMaterial(0, Mat);
		}
		Planet->SetupAttachment(Root);
		Planet->RegisterComponent();

		UStaticMeshComponent* Ring = NewObject<UStaticMeshComponent>(Backdrop);
		Ring->SetMobility(EComponentMobility::Movable);
		Ring->SetStaticMesh(Assets->PlaneMesh);
		Ring->SetRelativeLocation(GiantPos);
		Ring->SetRelativeRotation(GiantTilt);
		Ring->SetRelativeScale3D(FVector(2235.0, 2235.0, 1.0));
		ConfigureBackdropMesh(Ring);
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateHollowRingMaterial(
				Ring,
				FLinearColor(0.82f, 0.75f, 0.78f),
				1.35f,
				0.78f,
				0.54f,
				0.98f,
				0.77f,
				0.038f,
				0.025f))
		{
			Ring->SetMaterial(0, Mat);
		}
		Ring->SetupAttachment(Root);
		Ring->RegisterComponent();
	}

	// Orbiting Ice Moon near the Gas Giant (matches Godot MOON_ORBIT_RADIUS = 1736 at PLANET_DIST = 5040)
	const FVector MoonDirUe = USpaceArenaVisualAssets::ServerDirToUe(FVector(-0.185, 0.145, -0.972).GetSafeNormal());
	const FVector MoonPos = MoonDirUe * 265000.0;
	{
		UStaticMeshComponent* Moon = NewObject<UStaticMeshComponent>(Backdrop);
		Moon->SetMobility(EComponentMobility::Movable);
		Moon->SetStaticMesh(Assets->SphereMesh);
		Moon->SetRelativeLocation(MoonPos);
		Moon->SetRelativeScale3D(FVector(155.0));
		ConfigureBackdropMesh(Moon);
		if (UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateGasGiantMaterial(
				Moon,
				SunDirUe,
				FLinearColor(0.76f, 0.80f, 0.88f),
				FLinearColor(0.36f, 0.40f, 0.50f),
				FLinearColor(0.68f, 0.84f, 1.0f)))
		{
			Moon->SetMaterial(0, Mat);
		}
		Moon->SetupAttachment(Root);
		Moon->RegisterComponent();
	}
}

void ASpaceArenaGameMode::SpawnArenaLandmarks()
{
	SpawnStations();
	SpawnOverdriveGates();
	SpawnRepairBeacons();
	SpawnAsteroids();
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
