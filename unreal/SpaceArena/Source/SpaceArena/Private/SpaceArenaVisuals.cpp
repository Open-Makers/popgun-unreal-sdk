#include "SpaceArenaVisuals.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	TMap<FString, TStrongObjectPtr<UStaticMesh>>& GetStaticMeshCache()
	{
		static TMap<FString, TStrongObjectPtr<UStaticMesh>> Cache;
		return Cache;
	}

	TMap<FString, TStrongObjectPtr<UMaterialInterface>>& GetMaterialCache()
	{
		static TMap<FString, TStrongObjectPtr<UMaterialInterface>> Cache;
		return Cache;
	}

	TSet<FString>& GetMissingPackageCache()
	{
		static TSet<FString> Missing;
		return Missing;
	}
}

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
	else
	{
		// vanguard_viper / vanguard_ally default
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
	TMap<FString, TStrongObjectPtr<UStaticMesh>>& Cache = GetStaticMeshCache();
	if (const TStrongObjectPtr<UStaticMesh>* Found = Cache.Find(ObjectPath))
	{
		if (Found->IsValid())
		{
			return Found->Get();
		}
	}

	TSet<FString>& Missing = GetMissingPackageCache();
	if (Missing.Contains(PackagePath))
	{
		return Fallback;
	}

	if (!FPackageName::DoesPackageExist(PackagePath))
	{
		Missing.Add(PackagePath);
		return Fallback;
	}

	if (UStaticMesh* Loaded = LoadObject<UStaticMesh>(nullptr, *ObjectPath))
	{
		Cache.Add(ObjectPath, TStrongObjectPtr<UStaticMesh>(Loaded));
		return Loaded;
	}

	Missing.Add(PackagePath);
	return Fallback;
}

UMaterialInterface* USpaceArenaVisualAssets::LoadMaterialLazy(
	const FString& PackagePath,
	const FString& ObjectPath
)
{
	TMap<FString, TStrongObjectPtr<UMaterialInterface>>& Cache = GetMaterialCache();
	if (const TStrongObjectPtr<UMaterialInterface>* Found = Cache.Find(ObjectPath))
	{
		if (Found->IsValid())
		{
			return Found->Get();
		}
	}

	TSet<FString>& Missing = GetMissingPackageCache();
	if (!Missing.Contains(PackagePath))
	{
		if (FPackageName::DoesPackageExist(PackagePath))
		{
			if (UMaterialInterface* Loaded = LoadObject<UMaterialInterface>(nullptr, *ObjectPath))
			{
				Cache.Add(ObjectPath, TStrongObjectPtr<UMaterialInterface>(Loaded));
				return Loaded;
			}
		}
		Missing.Add(PackagePath);
	}

	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	return Assets ? Assets->BasicMaterial.Get() : nullptr;
}

UStaticMesh* USpaceArenaVisualAssets::LoadShipStaticMesh(
	uint8 ShipId,
	bool bIsBot,
	bool bFriendlyBot,
	int64 EntityId
)
{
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
	if (bIsBot)
	{
		if (bFriendlyBot)
		{
			ModelName = TEXT("vanguard_ally");
		}
		else
		{
			const uint32 BotIdx = (EntityId != 0)
				? static_cast<uint32>(FMath::Abs(EntityId) % 4)
				: static_cast<uint32>(ShipId % 4);
			ModelName = SyndicateModels[BotIdx];
		}
	}

	const FString PackagePath = FString::Printf(TEXT("/Game/Models/Ships/SM_%s"), ModelName);
	const FString ObjectPath = FString::Printf(TEXT("%s.SM_%s"), *PackagePath, ModelName);
	const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
	return LoadStaticMeshLazy(PackagePath, ObjectPath, Assets ? Assets->ConeMesh.Get() : nullptr);
}

UStaticMesh* USpaceArenaVisualAssets::LoadArenaStaticMesh(const FString& AssetBaseName)
{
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
