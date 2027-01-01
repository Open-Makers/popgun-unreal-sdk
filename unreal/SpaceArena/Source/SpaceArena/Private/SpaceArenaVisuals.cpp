#include "SpaceArenaVisuals.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Engine/Engine.h"
#include "Misc/PackageName.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/ConstructorHelpers.h"

USpaceArenaVisualAssets::USpaceArenaVisualAssets()
{
	static ConstructorHelpers::FObjectFinder<UStaticMesh> ConeFinder(TEXT("/Engine/BasicShapes/Cone"));
	if (ConeFinder.Succeeded())
	{
		ConeMesh = ConeFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/BasicShapes/Sphere"));
	if (SphereFinder.Succeeded())
	{
		SphereMesh = SphereFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube"));
	if (CubeFinder.Succeeded())
	{
		CubeMesh = CubeFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CylinderFinder(TEXT("/Engine/BasicShapes/Cylinder"));
	if (CylinderFinder.Succeeded())
	{
		CylinderMesh = CylinderFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> PlaneFinder(TEXT("/Engine/BasicShapes/Plane"));
	if (PlaneFinder.Succeeded())
	{
		PlaneMesh = PlaneFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> MaterialFinder(TEXT("/Engine/BasicShapes/BasicShapeMaterial"));
	if (MaterialFinder.Succeeded())
	{
		BasicMaterial = MaterialFinder.Object;
	}
}

void USpaceArenaVisualSubsystem::Deinitialize()
{
	MeshCache.Empty();
	MaterialCache.Empty();
	MissingPackages.Empty();
	Super::Deinitialize();
}

namespace
{
	// Null during early startup, CDO construction, commandlets and shutdown.
	USpaceArenaVisualSubsystem* GetVisualSubsystem()
	{
		return GEngine && !IsEngineExitRequested() ? GEngine->GetEngineSubsystem<USpaceArenaVisualSubsystem>() : nullptr;
	}
}

FVector USpaceArenaVisualAssets::ServerPosToUe(double Sx, double Sy, double Sz)
{
	return FVector(-Sz * 100.0, Sx * 100.0, Sy * 100.0);
}

FVector USpaceArenaVisualAssets::ServerPosToUe(const FVector& GodotMeters)
{
	return ServerPosToUe(GodotMeters.X, GodotMeters.Y, GodotMeters.Z);
}

FVector USpaceArenaVisualAssets::ServerDirToUe(double Dx, double Dy, double Dz)
{
	return FVector(-Dz, Dx, Dy);
}

FVector USpaceArenaVisualAssets::ServerDirToUe(const FVector& GodotDir)
{
	return ServerDirToUe(GodotDir.X, GodotDir.Y, GodotDir.Z);
}

FRotator USpaceArenaVisualAssets::ServerBasisToUeRotator(const FVector& GodotFwd, const FVector& GodotUp)
{
	const FVector UeFwd = ServerDirToUe(GodotFwd).GetSafeNormal();
	const FVector UeUp = ServerDirToUe(GodotUp).GetSafeNormal();
	if (UeFwd.IsNearlyZero())
	{
		return FRotator::ZeroRotator;
	}
	return FRotationMatrix::MakeFromXZ(UeFwd, UeUp.IsNearlyZero() ? FVector::UpVector : UeUp).Rotator();
}

FRotator USpaceArenaVisualAssets::ServerEulerDegToUeRotator(double PitchDeg, double YawDeg, double RollDeg)
{
	// Godot Basis.from_euler(Vector3(p, y, r), EULER_ORDER_YXZ) = Ry(y) * Rx(p) * Rz(r)
	const double P = FMath::DegreesToRadians(PitchDeg);
	const double Y = FMath::DegreesToRadians(YawDeg);
	const double R = FMath::DegreesToRadians(RollDeg);

	const double Sp = FMath::Sin(P);
	const double Cp = FMath::Cos(P);
	const double Sy = FMath::Sin(Y);
	const double Cy = FMath::Cos(Y);
	const double Sr = FMath::Sin(R);
	const double Cr = FMath::Cos(R);

	// Forward = -col_z, Up = col_y
	const FVector GodotFwd(-Sy * Cp, Sp, -Cy * Cp);
	const FVector GodotUp(-Cy * Sr + Sy * Sp * Cr, Cp * Cr, Sy * Sr + Cy * Sp * Cr);
	return ServerBasisToUeRotator(GodotFwd, GodotUp);
}

TArray<FVector> USpaceArenaVisualAssets::GetExhaustOffsetsUeCm(const FString& ModelKey)
{
	TArray<FVector> Out;
	auto AddGodot = [&Out](double X, double Y, double Z)
	{
		Out.Add(ServerPosToUe(X, Y, Z));
	};

	if (ModelKey == TEXT("vanguard_nova"))
	{
		AddGodot(-0.26, 0.01, 1.40);
		AddGodot(0.26, 0.01, 1.40);
	}
	else if (ModelKey == TEXT("vanguard_wraith"))
	{
		AddGodot(-0.30, 0.01, 1.05);
		AddGodot(0.30, 0.01, 1.05);
	}
	else if (ModelKey == TEXT("vanguard_bastion"))
	{
		AddGodot(-1.22, 0.01, 1.28);
		AddGodot(0.0, 0.01, 1.36);
		AddGodot(1.22, 0.01, 1.28);
	}
	else if (ModelKey == TEXT("syndicate_wasp"))
	{
		AddGodot(-0.32, 0.0, 1.12);
		AddGodot(0.32, 0.0, 1.12);
	}
	else if (ModelKey == TEXT("syndicate_raider"))
	{
		AddGodot(-0.76, 0.01, 1.18);
		AddGodot(0.76, 0.01, 1.18);
	}
	else if (ModelKey == TEXT("syndicate_shredder"))
	{
		AddGodot(-0.40, 0.01, 1.20);
		AddGodot(0.40, 0.01, 1.20);
	}
	else if (ModelKey == TEXT("syndicate_juggernaut"))
	{
		AddGodot(-1.10, 0.01, 1.24);
		AddGodot(0.0, 0.01, 1.32);
		AddGodot(1.10, 0.01, 1.24);
	}
	else if (ModelKey == TEXT("vanguard_viper"))
	{
		// Exact UE cm nozzle centers for SM_vanguard_viper (already in UE space, no Godot conversion)
		Out.Add(FVector(-130.92f, -46.04f, 1.44f));
		Out.Add(FVector(-130.92f, 46.04f, 1.44f));
	}
	else
	{
		// vanguard_ally and default fallback
		AddGodot(-0.36, 0.01, 1.35);
		AddGodot(0.36, 0.01, 1.35);
	}

	return Out;
}

FSpaceShipArchetype USpaceArenaVisualAssets::GetShipArchetype(uint8 ShipId)
{
	FSpaceShipArchetype Info;
	switch (ShipId % 4)
	{
	case 1:
		Info.DisplayName = TEXT("Vanguard Nova");
		Info.RoleLabel = TEXT("Interceptor");
		Info.ModelKey = TEXT("vanguard_nova");
		Info.PrimaryColor = FLinearColor(0.84f, 0.92f, 1.0f);
		Info.AccentColor = FLinearColor(0.14f, 0.78f, 0.98f);
		Info.EngineColor = FLinearColor(0.20f, 0.96f, 1.0f);
		break;
	case 2:
		Info.DisplayName = TEXT("Vanguard Wraith");
		Info.RoleLabel = TEXT("Stealth");
		Info.ModelKey = TEXT("vanguard_wraith");
		Info.PrimaryColor = FLinearColor(0.14f, 0.16f, 0.24f);
		Info.AccentColor = FLinearColor(0.55f, 0.24f, 0.90f);
		Info.EngineColor = FLinearColor(0.72f, 0.35f, 1.0f);
		break;
	case 3:
		Info.DisplayName = TEXT("Vanguard Bastion");
		Info.RoleLabel = TEXT("Gunship");
		Info.ModelKey = TEXT("vanguard_bastion");
		Info.PrimaryColor = FLinearColor(0.24f, 0.32f, 0.44f);
		Info.AccentColor = FLinearColor(0.88f, 0.64f, 0.18f);
		Info.EngineColor = FLinearColor(0.22f, 0.92f, 1.0f);
		break;
	case 0:
	default:
		Info.DisplayName = TEXT("Vanguard Viper");
		Info.RoleLabel = TEXT("Fighter");
		Info.ModelKey = TEXT("vanguard_viper");
		Info.PrimaryColor = FLinearColor(0.14f, 0.80f, 0.96f);
		Info.AccentColor = FLinearColor(0.22f, 0.30f, 0.44f);
		Info.EngineColor = FLinearColor(0.20f, 0.94f, 1.0f);
		break;
	}
	Info.ExhaustOffsetsUeCm = GetExhaustOffsetsUeCm(Info.ModelKey);
	return Info;
}

UStaticMesh* USpaceArenaVisualAssets::LoadStaticMeshLazy(
	const FString& PackagePath,
	const FString& ObjectPath,
	UStaticMesh* Fallback
)
{
	if (IsEngineExitRequested() || !UObjectInitialized())
	{
		return nullptr;
	}

	USpaceArenaVisualSubsystem* Cache = GetVisualSubsystem();
	if (!Cache)
	{
		UStaticMesh* Loaded = FPackageName::DoesPackageExist(PackagePath) ? LoadObject<UStaticMesh>(nullptr, *ObjectPath) : nullptr;
		return Loaded ? Loaded : Fallback;
	}

	if (const TObjectPtr<UStaticMesh>* Found = Cache->MeshCache.Find(ObjectPath))
	{
		if (IsValid(Found->Get()))
		{
			return Found->Get();
		}
		Cache->MeshCache.Remove(ObjectPath);
	}

	if (Cache->MissingPackages.Contains(PackagePath))
	{
		return Fallback;
	}

	if (FPackageName::DoesPackageExist(PackagePath))
	{
		if (UStaticMesh* Loaded = LoadObject<UStaticMesh>(nullptr, *ObjectPath))
		{
			Cache->MeshCache.Add(ObjectPath, Loaded);
			return Loaded;
		}
	}

	Cache->MissingPackages.Add(PackagePath);
	return Fallback;
}

UMaterialInterface* USpaceArenaVisualAssets::LoadMaterialLazy(
	const FString& PackagePath,
	const FString& ObjectPath
)
{
	if (IsEngineExitRequested() || !UObjectInitialized())
	{
		return nullptr;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	USpaceArenaVisualSubsystem* Cache = GetVisualSubsystem();
	if (!Cache)
	{
		UMaterialInterface* Loaded = FPackageName::DoesPackageExist(PackagePath) ? LoadObject<UMaterialInterface>(nullptr, *ObjectPath) : nullptr;
		return Loaded ? Loaded : Assets->BasicMaterial.Get();
	}

	if (const TObjectPtr<UMaterialInterface>* Found = Cache->MaterialCache.Find(ObjectPath))
	{
		if (IsValid(Found->Get()))
		{
			return Found->Get();
		}
		Cache->MaterialCache.Remove(ObjectPath);
	}

	if (!Cache->MissingPackages.Contains(PackagePath))
	{
		if (FPackageName::DoesPackageExist(PackagePath))
		{
			if (UMaterialInterface* Loaded = LoadObject<UMaterialInterface>(nullptr, *ObjectPath))
			{
				Cache->MaterialCache.Add(ObjectPath, Loaded);
				return Loaded;
			}
		}
		Cache->MissingPackages.Add(PackagePath);
	}

	return Assets->BasicMaterial.Get();
}

UStaticMesh* USpaceArenaVisualAssets::LoadShipStaticMesh(
	uint8 ShipId,
	bool bIsBot,
	bool bFriendlyBot,
	int64 EntityId
)
{
	if (IsEngineExitRequested() || !UObjectInitialized())
	{
		return nullptr;
	}

	static const TCHAR* PlayerModels[4] = {
		TEXT("vanguard_viper"),
		TEXT("vanguard_nova"),
		TEXT("vanguard_wraith"),
		TEXT("vanguard_bastion"),
	};
	static const TCHAR* SyndicateModels[4] = {
		TEXT("syndicate_wasp"),
		TEXT("syndicate_raider"),
		TEXT("syndicate_shredder"),
		TEXT("syndicate_juggernaut"),
	};

	const TCHAR* ModelName = PlayerModels[ShipId % 4];
	if (!bFriendlyBot)
	{
		const uint32 EnemyIdx = (EntityId != 0)
			? static_cast<uint32>(FMath::Abs(EntityId) % 4)
			: static_cast<uint32>(ShipId % 4);
		ModelName = SyndicateModels[EnemyIdx];
	}
	else if (bIsBot)
	{
		ModelName = TEXT("vanguard_ally");
	}

	const FString PackagePath = FString::Printf(TEXT("/Game/Models/Ships/SM_%s"), ModelName);
	const FString ObjectPath = FString::Printf(TEXT("%s.SM_%s"), *PackagePath, ModelName);
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	return LoadStaticMeshLazy(PackagePath, ObjectPath, Assets ? Assets->ConeMesh.Get() : nullptr);
}

UStaticMesh* USpaceArenaVisualAssets::LoadViperCockpitStaticMesh()
{
	if (IsEngineExitRequested() || !UObjectInitialized())
	{
		return nullptr;
	}

	return LoadStaticMeshLazy(
		TEXT("/Game/Models/Ships/SM_vanguard_viper_cockpit"),
		TEXT("/Game/Models/Ships/SM_vanguard_viper_cockpit.SM_vanguard_viper_cockpit"),
		nullptr
	);
}

UStaticMesh* USpaceArenaVisualAssets::LoadArenaStaticMesh(const FString& AssetBaseName)
{
	if (IsEngineExitRequested() || !UObjectInitialized())
	{
		return nullptr;
	}

	const FString PackagePath = FString::Printf(TEXT("/Game/Models/Arena/SM_%s"), *AssetBaseName);
	const FString ObjectPath = FString::Printf(TEXT("%s.SM_%s"), *PackagePath, *AssetBaseName);
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UStaticMesh* Fallback = Assets
		? (AssetBaseName.Contains(TEXT("meteor")) || AssetBaseName.Contains(TEXT("rock"))
			? Assets->SphereMesh.Get()
			: Assets->CubeMesh.Get())
		: nullptr;
	return LoadStaticMeshLazy(PackagePath, ObjectPath, Fallback);
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(
	UObject* Outer,
	const FLinearColor& Color,
	float Glow
)
{
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_UnlitEmissive"),
		TEXT("/Game/Materials/M_UnlitEmissive.M_UnlitEmissive")
	);
	if (!Base || !Outer)
	{
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("Color"), Color);
		Dyn->SetScalarParameterValue(TEXT("Glow"), Glow);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(
	UObject* Outer,
	const FLinearColor& Color,
	float Intensity
)
{
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_AdditiveGlow"),
		TEXT("/Game/Materials/M_AdditiveGlow.M_AdditiveGlow")
	);
	if (!Base || !Outer)
	{
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("Color"), Color);
		Dyn->SetScalarParameterValue(TEXT("Intensity"), Intensity);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(
	UObject* Outer,
	const FLinearColor& CoreColor,
	const FLinearColor& HaloColor,
	float Intensity
)
{
	if (!Outer)
	{
		return nullptr;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_ViperPlasmaGlow"),
		TEXT("/Game/Materials/M_ViperPlasmaGlow.M_ViperPlasmaGlow")
	);
	if (!Base || (Assets && Base == Assets->BasicMaterial.Get()))
	{
		static bool bLoggedMissingPlasmaMat = false;
		if (!bLoggedMissingPlasmaMat)
		{
			bLoggedMissingPlasmaMat = true;
			UE_LOG(
				LogTemp,
				Warning,
				TEXT("SpaceArenaVisualAssets: /Game/Materials/M_ViperPlasmaGlow missing; skipping Viper aperture glow to avoid opaque fallback square")
			);
		}
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("CoreColor"), CoreColor);
		Dyn->SetVectorParameterValue(TEXT("HaloColor"), HaloColor);
		Dyn->SetScalarParameterValue(TEXT("Intensity"), Intensity);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateHollowRingMaterial(
	UObject* Outer,
	const FLinearColor& Color,
	float Glow,
	float Opacity,
	float InnerRadius,
	float OuterRadius,
	float GapCenter,
	float GapHalfWidth,
	float EdgeSoftness
)
{
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_HollowRing"),
		TEXT("/Game/Materials/M_HollowRing.M_HollowRing")
	);
	if (!Base || !Outer)
	{
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("Color"), Color);
		Dyn->SetScalarParameterValue(TEXT("Glow"), Glow);
		Dyn->SetScalarParameterValue(TEXT("Opacity"), Opacity);
		Dyn->SetScalarParameterValue(TEXT("InnerRadius"), InnerRadius);
		Dyn->SetScalarParameterValue(TEXT("OuterRadius"), OuterRadius);
		Dyn->SetScalarParameterValue(TEXT("GapCenter"), GapCenter);
		Dyn->SetScalarParameterValue(TEXT("GapHalfWidth"), GapHalfWidth);
		Dyn->SetScalarParameterValue(TEXT("EdgeSoftness"), EdgeSoftness);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateFireVolumeMaterial(UObject* Outer)
{
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_FireVolume"),
		TEXT("/Game/Materials/M_FireVolume.M_FireVolume")
	);
	if (!Base || !Outer || Base == GetDefault<USpaceArenaVisualAssets>()->BasicMaterial.Get())
	{
		return nullptr;
	}
	return UMaterialInstanceDynamic::Create(Base, Outer);
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateShieldOverlayMaterial(
	UObject* Outer,
	const FLinearColor& Color,
	float Intensity
)
{
	static bool bLoggedMissingShieldOverlay = false;
	const FString PackagePath = TEXT("/Game/Materials/M_ShieldOverlay");
	if (!FPackageName::DoesPackageExist(PackagePath))
	{
		if (!bLoggedMissingShieldOverlay)
		{
			bLoggedMissingShieldOverlay = true;
			UE_LOG(LogTemp, Warning, TEXT("SpaceArena: M_ShieldOverlay asset missing; carrier shield overlay disabled."));
		}
		return nullptr;
	}
	UMaterialInterface* Base = LoadMaterialLazy(
		PackagePath,
		TEXT("/Game/Materials/M_ShieldOverlay.M_ShieldOverlay")
	);
	if (!Base || !Outer || Base == GetDefault<USpaceArenaVisualAssets>()->BasicMaterial.Get())
	{
		return nullptr;
	}
	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("ShieldColor"), Color);
		Dyn->SetScalarParameterValue(TEXT("Intensity"), Intensity);
		Dyn->SetVectorParameterValue(TEXT("HitPosLocal"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
		Dyn->SetScalarParameterValue(TEXT("HitPulse"), 0.0f);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateTurretPbrMaterial(
	UObject* Outer,
	const FLinearColor& BaseColor,
	float Metallic,
	float Roughness,
	const FLinearColor& EmissiveColor,
	float EmissiveStrength
)
{
	if (!Outer)
	{
		return nullptr;
	}
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_TurretPbr"),
		TEXT("/Game/Materials/M_TurretPbr.M_TurretPbr")
	);
	if (!Base)
	{
		Base = GetDefault<USpaceArenaVisualAssets>()->BasicMaterial.Get();
	}
	if (!Base)
	{
		return nullptr;
	}
	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("BaseColor"), BaseColor);
		Dyn->SetVectorParameterValue(TEXT("Color"), BaseColor);
		Dyn->SetScalarParameterValue(TEXT("Metallic"), Metallic);
		Dyn->SetScalarParameterValue(TEXT("Roughness"), Roughness);
		Dyn->SetVectorParameterValue(TEXT("EmissiveColor"), EmissiveColor);
		Dyn->SetScalarParameterValue(TEXT("EmissiveStrength"), EmissiveStrength);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateGasGiantMaterial(
	UObject* Outer,
	const FVector& UeSunDir,
	const FLinearColor& ColorA,
	const FLinearColor& ColorB,
	const FLinearColor& RimColor
)
{
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_GasGiant"),
		TEXT("/Game/Materials/M_GasGiant.M_GasGiant")
	);
	if (!Base || !Outer)
	{
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		const FVector SunNorm = UeSunDir.GetSafeNormal();
		Dyn->SetVectorParameterValue(TEXT("SunDir"), FLinearColor(SunNorm.X, SunNorm.Y, SunNorm.Z, 1.0f));
		Dyn->SetVectorParameterValue(TEXT("ColorA"), ColorA);
		Dyn->SetVectorParameterValue(TEXT("ColorB"), ColorB);
		Dyn->SetVectorParameterValue(TEXT("RimColor"), RimColor);
		// Fallback color if BasicShapeMaterial was returned
		Dyn->SetVectorParameterValue(TEXT("Color"), ColorA);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateOrbitalPlanetMaterial(
	UObject* Outer,
	const FVector& UeSunDir,
	const FLinearColor& OceanColor,
	const FLinearColor& LandColor,
	const FLinearColor& CloudColor,
	const FLinearColor& AtmosphereColor
)
{
	if (!Outer)
	{
		return nullptr;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_OrbitalPlanet"),
		TEXT("/Game/Materials/M_OrbitalPlanet.M_OrbitalPlanet")
	);
	if (!Base || (Assets && Base == Assets->BasicMaterial.Get()))
	{
		// Graceful fallback before controlled reimport creates /Game/Materials/M_OrbitalPlanet
		return CreateGasGiantMaterial(Outer, UeSunDir, CloudColor, OceanColor, AtmosphereColor);
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		const FVector SunNorm = UeSunDir.GetSafeNormal();
		Dyn->SetVectorParameterValue(TEXT("SunDir"), FLinearColor(SunNorm.X, SunNorm.Y, SunNorm.Z, 1.0f));
		Dyn->SetVectorParameterValue(TEXT("OceanColor"), OceanColor);
		Dyn->SetVectorParameterValue(TEXT("LandColor"), LandColor);
		Dyn->SetVectorParameterValue(TEXT("CloudColor"), CloudColor);
		Dyn->SetVectorParameterValue(TEXT("AtmosphereColor"), AtmosphereColor);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreatePlanetAtmosphereMaterial(
	UObject* Outer,
	const FVector& UeSunDir,
	const FLinearColor& AtmosphereColor,
	float Intensity
)
{
	if (!Outer)
	{
		return nullptr;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_PlanetAtmosphere"),
		TEXT("/Game/Materials/M_PlanetAtmosphere.M_PlanetAtmosphere")
	);
	if (!Base || (Assets && Base == Assets->BasicMaterial.Get()))
	{
		// Never fall back to an opaque BasicShapeMaterial on the outer atmosphere shell
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		const FVector SunNorm = UeSunDir.GetSafeNormal();
		Dyn->SetVectorParameterValue(TEXT("SunDir"), FLinearColor(SunNorm.X, SunNorm.Y, SunNorm.Z, 1.0f));
		Dyn->SetVectorParameterValue(TEXT("AtmosphereColor"), AtmosphereColor);
		Dyn->SetScalarParameterValue(TEXT("Intensity"), Intensity);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateRockyMoonMaterial(
	UObject* Outer,
	const FVector& UeSunDir,
	const FLinearColor& HighlandColor,
	const FLinearColor& MareColor
)
{
	if (!Outer)
	{
		return nullptr;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_RockyMoon"),
		TEXT("/Game/Materials/M_RockyMoon.M_RockyMoon")
	);
	if (!Base || (Assets && Base == Assets->BasicMaterial.Get()))
	{
		return CreateGasGiantMaterial(
			Outer,
			UeSunDir,
			HighlandColor,
			MareColor,
			FLinearColor(0.32f, 0.36f, 0.44f)
		);
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		const FVector SunNorm = UeSunDir.GetSafeNormal();
		Dyn->SetVectorParameterValue(TEXT("SunDir"), FLinearColor(SunNorm.X, SunNorm.Y, SunNorm.Z, 1.0f));
		Dyn->SetVectorParameterValue(TEXT("HighlandColor"), HighlandColor);
		Dyn->SetVectorParameterValue(TEXT("MareColor"), MareColor);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateAsteroidRockMaterial(
	UObject* Outer,
	const FLinearColor& BaseTint,
	const FLinearColor& CreviceTint,
	float DetailScale,
	float NormalStrength
)
{
	if (!Outer)
	{
		return nullptr;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_AsteroidRock"),
		TEXT("/Game/Materials/M_AsteroidRock.M_AsteroidRock")
	);
	if (!Base || (Assets && Base == Assets->BasicMaterial.Get()))
	{
		// Keep imported GLB rock materials intact until /Game/Materials/M_AsteroidRock is imported
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		Dyn->SetVectorParameterValue(TEXT("BaseTint"), BaseTint);
		Dyn->SetVectorParameterValue(TEXT("CreviceTint"), CreviceTint);
		Dyn->SetScalarParameterValue(TEXT("DetailScale"), DetailScale);
		Dyn->SetScalarParameterValue(TEXT("NormalStrength"), NormalStrength);
	}
	return Dyn;
}

UMaterialInstanceDynamic* USpaceArenaVisualAssets::CreateSpaceSkyMaterial(
	UObject* Outer,
	const FVector& GodotSunDir
)
{
	UMaterialInterface* Base = LoadMaterialLazy(
		TEXT("/Game/Materials/M_SpaceSky"),
		TEXT("/Game/Materials/M_SpaceSky.M_SpaceSky")
	);
	if (!Base || !Outer)
	{
		return nullptr;
	}

	UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Base, Outer);
	if (Dyn)
	{
		const FVector SunNorm = GodotSunDir.GetSafeNormal();
		Dyn->SetVectorParameterValue(TEXT("SunDir"), FLinearColor(SunNorm.X, SunNorm.Y, SunNorm.Z, 1.0f));
		Dyn->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.004f, 0.006f, 0.015f, 1.0f));
	}
	return Dyn;
}

void USpaceArenaVisualAssets::ApplyColorMaterial(UStaticMeshComponent* MeshComponent, const FLinearColor& Color)
{
	if (!MeshComponent)
	{
		return;
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	if (!Assets || !Assets->BasicMaterial)
	{
		return;
	}

	UMaterialInstanceDynamic* DynamicMaterial = UMaterialInstanceDynamic::Create(Assets->BasicMaterial, MeshComponent);
	if (DynamicMaterial)
	{
		DynamicMaterial->SetVectorParameterValue(TEXT("Color"), Color);
		MeshComponent->SetMaterial(0, DynamicMaterial);
	}
}

UStaticMeshComponent* USpaceArenaVisualAssets::CreateColoredMeshComponent(
	AActor* Owner,
	USceneComponent* Parent,
	UStaticMesh* Mesh,
	const FLinearColor& Color,
	const FVector& RelativeScale,
	const FRotator& RelativeRotation,
	const FVector& RelativeLocation
)
{
	if (!Owner || !Mesh)
	{
		return nullptr;
	}

	UStaticMeshComponent* MeshComponent = NewObject<UStaticMeshComponent>(Owner);
	if (!MeshComponent)
	{
		return nullptr;
	}

	MeshComponent->SetMobility(EComponentMobility::Movable);
	MeshComponent->SetStaticMesh(Mesh);
	MeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	MeshComponent->SetRelativeLocation(RelativeLocation);
	MeshComponent->SetRelativeRotation(RelativeRotation);
	MeshComponent->SetRelativeScale3D(RelativeScale);

	if (Parent)
	{
		MeshComponent->SetupAttachment(Parent);
	}
	else
	{
		Owner->SetRootComponent(MeshComponent);
	}

	MeshComponent->RegisterComponent();
	ApplyColorMaterial(MeshComponent, Color);
	return MeshComponent;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaVisualCacheSurvivesGcTest,
	"SpaceArena.Visuals.CacheSurvivesGc",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaVisualCacheSurvivesGcTest::RunTest(const FString& Parameters)
{
	USpaceArenaVisualSubsystem* Cache = GEngine ? GEngine->GetEngineSubsystem<USpaceArenaVisualSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("Visual subsystem exists"), Cache))
	{
		return false;
	}

	UMaterialInstanceDynamic* First = USpaceArenaVisualAssets::CreateHollowRingMaterial(GetTransientPackage(), FLinearColor::White);
	TestNotNull(TEXT("Hollow ring MID created"), First);
	const TObjectPtr<UMaterialInterface>* Cached = Cache->MaterialCache.Find(TEXT("/Game/Materials/M_HollowRing.M_HollowRing"));
	if (!TestNotNull(TEXT("Hollow ring parent cached in subsystem"), Cached))
	{
		return false;
	}

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	Cached = Cache->MaterialCache.Find(TEXT("/Game/Materials/M_HollowRing.M_HollowRing"));
	TestTrue(TEXT("Cached material survives GC"), Cached && IsValid(Cached->Get()));
	TestNotNull(TEXT("Hollow ring MID created after GC"), USpaceArenaVisualAssets::CreateHollowRingMaterial(GetTransientPackage(), FLinearColor::White));
	return true;
}
#endif
