#pragma once

#include "CoreMinimal.h"
#include "Subsystems/EngineSubsystem.h"
#include "UObject/Object.h"
#include "SpaceArenaVisuals.generated.h"

class AActor;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class USceneComponent;
class UStaticMesh;
class UStaticMeshComponent;

USTRUCT(BlueprintType)
struct SPACEARENA_API FSpaceShipArchetype
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	FString DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	FString RoleLabel;

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	FString ModelKey;

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	FLinearColor PrimaryColor = FLinearColor::White;

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	FLinearColor AccentColor = FLinearColor::White;

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	FLinearColor EngineColor = FLinearColor(0.20f, 0.94f, 1.0f);

	UPROPERTY(BlueprintReadOnly, Category = "SpaceArena")
	TArray<FVector> ExhaustOffsetsUeCm;
};

UCLASS()
class SPACEARENA_API USpaceArenaVisualAssets : public UObject
{
	GENERATED_BODY()

public:
	USpaceArenaVisualAssets();

	UPROPERTY()
	TObjectPtr<UStaticMesh> ConeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> SphereMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CubeMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> CylinderMesh;

	UPROPERTY()
	TObjectPtr<UStaticMesh> PlaneMesh;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> BasicMaterial;

	// Exact Server/Godot (right-handed, meters, -Z forward, +Y up) -> UE (left-handed, cm, +X forward, +Z up) conversions
	static FVector ServerPosToUe(double Sx, double Sy, double Sz);
	static FVector ServerPosToUe(const FVector& GodotMeters);
	static FVector ServerDirToUe(double Dx, double Dy, double Dz);
	static FVector ServerDirToUe(const FVector& GodotDir);
	static FRotator ServerBasisToUeRotator(const FVector& GodotFwd, const FVector& GodotUp);
	static FRotator ServerEulerDegToUeRotator(double PitchDeg, double YawDeg, double RollDeg);

	// Ship archetypes matching godot/addons/popgun/demo/demo.gd
	static FSpaceShipArchetype GetShipArchetype(uint8 ShipId);
	static TArray<FVector> GetExhaustOffsetsUeCm(const FString& ModelKey);

	// Lazy /Game/... asset loaders (safe in fresh source checkouts without imported assets)
	static UStaticMesh* LoadShipStaticMesh(uint8 ShipId, bool bIsBot, bool bFriendlyBot, int64 EntityId = 0);
	static UStaticMesh* LoadViperCockpitStaticMesh();
	static UStaticMesh* LoadArenaStaticMesh(const FString& AssetBaseName);

	// Material instance factories for /Game/Materials/M_* with safe fallback to BasicShapeMaterial
	static UMaterialInstanceDynamic* CreateUnlitEmissiveMaterial(
		UObject* Outer,
		const FLinearColor& Color,
		float Glow = 4.0f
	);
	static UMaterialInstanceDynamic* CreateAdditiveGlowMaterial(
		UObject* Outer,
		const FLinearColor& Color,
		float Intensity = 2.0f
	);
	static UMaterialInstanceDynamic* CreateViperPlasmaGlowMaterial(
		UObject* Outer,
		const FLinearColor& CoreColor,
		const FLinearColor& HaloColor,
		float Intensity = 0.55f
	);
	// Null when M_FireVolume has not been imported (no opaque fallback for translucent fire)
	static UMaterialInstanceDynamic* CreateFireVolumeMaterial(UObject* Outer);
	// Null when M_ShieldOverlay has not been imported (no opaque fallback for carrier shield overlay)
	static UMaterialInstanceDynamic* CreateShieldOverlayMaterial(
		UObject* Outer,
		const FLinearColor& Color = FLinearColor(0.25f, 0.75f, 1.0f),
		float Intensity = 0.75f
	);
	// Lit PBR material for procedural carrier main-battery turrets; falls back to BasicMaterial when unimported.
	static UMaterialInstanceDynamic* CreateTurretPbrMaterial(
		UObject* Outer,
		const FLinearColor& BaseColor,
		float Metallic = 0.78f,
		float Roughness = 0.42f,
		const FLinearColor& EmissiveColor = FLinearColor(1.0f, 0.32f, 0.09f),
		float EmissiveStrength = 0.0f
	);
	static UMaterialInstanceDynamic* CreateHollowRingMaterial(
		UObject* Outer,
		const FLinearColor& Color,
		float Glow = 3.5f,
		float Opacity = 0.85f,
		float InnerRadius = 0.52f,
		float OuterRadius = 0.98f,
		float GapCenter = 0.76f,
		float GapHalfWidth = 0.0f,
		float EdgeSoftness = 0.035f
	);
	static UMaterialInstanceDynamic* CreateGasGiantMaterial(
		UObject* Outer,
		const FVector& UeSunDir,
		const FLinearColor& ColorA = FLinearColor(0.87f, 0.76f, 0.64f),
		const FLinearColor& ColorB = FLinearColor(0.31f, 0.27f, 0.43f),
		const FLinearColor& RimColor = FLinearColor(0.45f, 0.68f, 0.95f)
	);
	static UMaterialInstanceDynamic* CreateOrbitalPlanetMaterial(
		UObject* Outer,
		const FVector& UeSunDir,
		const FLinearColor& OceanColor = FLinearColor(0.035f, 0.115f, 0.245f),
		const FLinearColor& LandColor = FLinearColor(0.30f, 0.28f, 0.24f),
		const FLinearColor& CloudColor = FLinearColor(0.92f, 0.95f, 0.99f),
		const FLinearColor& AtmosphereColor = FLinearColor(0.24f, 0.62f, 1.0f)
	);
	static UMaterialInstanceDynamic* CreatePlanetAtmosphereMaterial(
		UObject* Outer,
		const FVector& UeSunDir,
		const FLinearColor& AtmosphereColor = FLinearColor(0.28f, 0.68f, 1.0f),
		float Intensity = 1.45f
	);
	static UMaterialInstanceDynamic* CreateRockyMoonMaterial(
		UObject* Outer,
		const FVector& UeSunDir,
		const FLinearColor& HighlandColor = FLinearColor(0.56f, 0.58f, 0.62f),
		const FLinearColor& MareColor = FLinearColor(0.22f, 0.24f, 0.28f)
	);
	static UMaterialInstanceDynamic* CreateAsteroidRockMaterial(
		UObject* Outer,
		const FLinearColor& BaseTint = FLinearColor(0.34f, 0.33f, 0.31f),
		const FLinearColor& CreviceTint = FLinearColor(0.11f, 0.11f, 0.12f),
		float DetailScale = 0.085f,
		float NormalStrength = 0.65f
	);
	static UMaterialInstanceDynamic* CreateSpaceSkyMaterial(
		UObject* Outer,
		const FVector& GodotSunDir = FVector(0.620, 0.340, -0.707)
	);

	static void ApplyColorMaterial(UStaticMeshComponent* MeshComponent, const FLinearColor& Color);

	static UStaticMeshComponent* CreateColoredMeshComponent(
		AActor* Owner,
		USceneComponent* Parent,
		UStaticMesh* Mesh,
		const FLinearColor& Color,
		const FVector& RelativeScale,
		const FRotator& RelativeRotation = FRotator::ZeroRotator,
		const FVector& RelativeLocation = FVector::ZeroVector
	);

private:
	static UStaticMesh* LoadStaticMeshLazy(const FString& PackagePath, const FString& ObjectPath, UStaticMesh* Fallback);
	static UMaterialInterface* LoadMaterialLazy(const FString& PackagePath, const FString& ObjectPath);
};

// Owns runtime-loaded assets: CDOs are DisregardForGC in Shipping, so caching on them leaves dangling pointers.
UCLASS()
class SPACEARENA_API USpaceArenaVisualSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;

	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UStaticMesh>> MeshCache;

	UPROPERTY(Transient)
	TMap<FString, TObjectPtr<UMaterialInterface>> MaterialCache;

	TSet<FString> MissingPackages;
};
