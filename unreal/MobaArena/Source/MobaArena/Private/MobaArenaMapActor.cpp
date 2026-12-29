#include "MobaArenaMapActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"
#include "popgun_coords_math.h"

AMobaArenaMapActor::AMobaArenaMapActor()
{
	PrimaryActorTick.bCanEverTick = true;

	MapRoot = CreateDefaultSubobject<USceneComponent>(TEXT("MapRoot"));
	SetRootComponent(MapRoot);

	SunLight = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("SunLight"));
	SunLight->SetupAttachment(MapRoot);

	SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
	SkyLight->SetupAttachment(MapRoot);

	HeightFog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("HeightFog"));
	HeightFog->SetupAttachment(MapRoot);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (CubeFinder.Succeeded())
	{
		CubeMesh = CubeFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CylinderFinder(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	if (CylinderFinder.Succeeded())
	{
		CylinderMesh = CylinderFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (SphereFinder.Succeeded())
	{
		SphereMesh = SphereFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UStaticMesh> ConeFinder(TEXT("/Engine/BasicShapes/Cone.Cone"));
	if (ConeFinder.Succeeded())
	{
		ConeMesh = ConeFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> BasicMatFinder(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (BasicMatFinder.Succeeded())
	{
		BasicMaterial = BasicMatFinder.Object;
	}
}

FVector AMobaArenaMapActor::SimToUeCm(float SimX, float SimY, float SimZ)
{
	const PopgunVec3d P = popgun_server_to_ue_pos_cm(SimX, SimY, SimZ);
	return FVector(P.x, P.y, P.z);
}

UStaticMeshComponent* AMobaArenaMapActor::AddProp(
	UStaticMesh* Mesh,
	const FLinearColor& Color,
	const FVector& PosCm,
	const FRotator& Rot,
	const FVector& Scale)
{
	if (!Mesh)
	{
		return nullptr;
	}

	UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(this);
	Comp->SetStaticMesh(Mesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCastShadow(false);
	Comp->SetRelativeLocation(PosCm);
	Comp->SetRelativeRotation(Rot);
	Comp->SetRelativeScale3D(Scale);
	Comp->SetupAttachment(MapRoot);
	Comp->RegisterComponent();

	if (BasicMaterial)
	{
		UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BasicMaterial, this);
		if (Mid)
		{
			Mid->SetVectorParameterValue(TEXT("Color"), Color);
			Comp->SetMaterial(0, Mid);
		}
	}

	return Comp;
}

void AMobaArenaMapActor::BeginPlay()
{
	Super::BeginPlay();

	BuildLighting();
	BuildTerrainAndCliffs();
	BuildRiverAndBridge();
	BuildLanes();
	BuildBases();
	BuildJungleAndObelisks();
}

void AMobaArenaMapActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	ElapsedTime += DeltaSeconds;

	for (int32 Index = 0; Index < FloatingCrystals.Num(); ++Index)
	{
		if (USceneComponent* Crystal = FloatingCrystals[Index].Get())
		{
			const float Phase = ElapsedTime * 1.9f + static_cast<float>(Index) * 1.3f;
			FRotator Rot = Crystal->GetRelativeRotation();
			Rot.Yaw += DeltaSeconds * 42.0f;
			Crystal->SetRelativeRotation(Rot);

			FVector Loc = Crystal->GetRelativeLocation();
			Loc.Z = 330.0f + FMath::Sin(Phase) * 28.0f;
			Crystal->SetRelativeLocation(Loc);
		}
	}
}

void AMobaArenaMapActor::BuildLighting()
{
	if (SunLight)
	{
		SunLight->SetRelativeRotation(FRotator(-52.0f, 38.0f, 0.0f));
		SunLight->SetIntensity(3.4f);
		SunLight->SetLightColor(FLinearColor(1.0f, 0.93f, 0.80f));
		SunLight->bAffectsWorld = true;
		SunLight->SetCastShadows(false);
	}

	if (SkyLight)
	{
		SkyLight->SourceType = ESkyLightSourceType::SLS_CapturedScene;
		SkyLight->bRealTimeCapture = false;
		SkyLight->SetIntensity(1.35f);
		SkyLight->SetLightColor(FLinearColor(0.45f, 0.65f, 0.95f));
		SkyLight->bLowerHemisphereIsBlack = false;
		SkyLight->LowerHemisphereColor = FLinearColor(0.06f, 0.09f, 0.16f);
		SkyLight->RecaptureSky();
	}

	if (HeightFog)
	{
		HeightFog->SetFogDensity(0.00014f);
		HeightFog->SetFogInscatteringColor(FLinearColor(0.07f, 0.12f, 0.22f));
		HeightFog->SetStartDistance(2800.0f);
	}

	// Giant dark-indigo sky dome & deep abyss floor so no black void is ever visible
	AddProp(SphereMesh, FLinearColor(0.03f, 0.05f, 0.11f), FVector::ZeroVector, FRotator::ZeroRotator, FVector(450.0f, 450.0f, 450.0f));
	AddProp(CubeMesh, FLinearColor(0.04f, 0.06f, 0.12f), FVector(0.0f, 0.0f, -340.0f), FRotator::ZeroRotator, FVector(420.0f, 420.0f, 1.0f));
}

void AMobaArenaMapActor::BuildTerrainAndCliffs()
{
	// Emerald-moss main terrain (126m x 126m, top surface cleanly at Z = 0)
	AddProp(CubeMesh, FLinearColor(0.09f, 0.23f, 0.14f), FVector(0.0f, 0.0f, -50.0f), FRotator::ZeroRotator, FVector(126.0f, 126.0f, 1.0f));

	// Subtle lighter moss inner quadrants for visual contrast
	const FLinearColor MeadowColor(0.11f, 0.27f, 0.16f);
	AddProp(CubeMesh, MeadowColor, SimToUeCm(22.0f, 0.01f, -22.0f), FRotator::ZeroRotator, FVector(34.0f, 34.0f, 0.04f));
	AddProp(CubeMesh, MeadowColor, SimToUeCm(-22.0f, 0.01f, 22.0f), FRotator::ZeroRotator, FVector(34.0f, 34.0f, 0.04f));
	AddProp(CubeMesh, FLinearColor(0.08f, 0.20f, 0.16f), SimToUeCm(-24.0f, 0.01f, -24.0f), FRotator::ZeroRotator, FVector(28.0f, 28.0f, 0.04f));
	AddProp(CubeMesh, FLinearColor(0.16f, 0.14f, 0.13f), SimToUeCm(24.0f, 0.01f, 24.0f), FRotator::ZeroRotator, FVector(28.0f, 28.0f, 0.04f));

	// Raised slate border cliffs well outside the +-50m bases/lanes (+-61.5m) so the isometric camera is never occluded
	const FLinearColor CliffDark(0.13f, 0.15f, 0.20f);
	const FLinearColor CliffRim(0.20f, 0.23f, 0.29f);

	// 4 perimeter cliff walls
	AddProp(CubeMesh, CliffDark, SimToUeCm(62.0f, 1.1f, 0.0f), FRotator::ZeroRotator, FVector(128.0f, 4.0f, 2.2f));
	AddProp(CubeMesh, CliffDark, SimToUeCm(-62.0f, 1.1f, 0.0f), FRotator::ZeroRotator, FVector(128.0f, 4.0f, 2.2f));
	AddProp(CubeMesh, CliffDark, SimToUeCm(0.0f, 1.1f, 62.0f), FRotator::ZeroRotator, FVector(4.0f, 128.0f, 2.2f));
	AddProp(CubeMesh, CliffDark, SimToUeCm(0.0f, 1.1f, -62.0f), FRotator::ZeroRotator, FVector(4.0f, 128.0f, 2.2f));

	// Staggered slate crags along outer rim (clear of base corners)
	for (int32 i = -38; i <= 38; i += 14)
	{
		const float Fi = static_cast<float>(i);
		const float H = 2.0f + FMath::Abs(FMath::Sin(Fi * 0.23f)) * 1.6f;
		AddProp(CubeMesh, CliffRim, SimToUeCm(61.0f, H * 0.5f, Fi), FRotator(0.0f, Fi * 3.0f, 0.0f), FVector(3.8f, 3.2f, H));
		AddProp(CubeMesh, CliffRim, SimToUeCm(-61.0f, H * 0.5f, Fi), FRotator(0.0f, -Fi * 2.5f, 0.0f), FVector(3.8f, 3.2f, H));
		AddProp(CubeMesh, CliffRim, SimToUeCm(Fi, H * 0.5f, 61.0f), FRotator(0.0f, Fi * 2.0f, 0.0f), FVector(3.2f, 3.8f, H));
		AddProp(CubeMesh, CliffRim, SimToUeCm(Fi, H * 0.5f, -61.0f), FRotator(0.0f, -Fi * 3.5f, 0.0f), FVector(3.2f, 3.8f, H));
	}
}

void AMobaArenaMapActor::BuildRiverAndBridge()
{
	// River runs diagonally from Top-Left (+52, -52) to Bottom-Right (-52, +52)
	// In UE coords: (+52,-52) -> (+5200, +5200), (-52,+52) -> (-5200, -5200), angle = +45 deg around Z
	const FRotator RiverRot(0.0f, 45.0f, 0.0f);
	AddProp(CubeMesh, FLinearColor(0.06f, 0.20f, 0.34f), FVector(0.0f, 0.0f, 2.0f), RiverRot, FVector(152.0f, 8.8f, 0.06f));
	AddProp(CubeMesh, FLinearColor(0.08f, 0.44f, 0.58f), FVector(0.0f, 0.0f, 4.0f), RiverRot, FVector(150.0f, 6.4f, 0.05f));
	AddProp(CubeMesh, FLinearColor(0.18f, 0.72f, 0.85f), FVector(0.0f, 0.0f, 6.0f), RiverRot, FVector(148.0f, 2.0f, 0.04f));

	// Carved stone Center Bridge at (0, 0) spanning across the river along Mid Lane (-50,-50) -> (+50,+50)
	// Mid lane direction in UE: (-5000,+5000) - (+5000,-5000) = (-10000, +10000), angle = -45 deg
	const FRotator BridgeRot(0.0f, -45.0f, 0.0f);
	const FLinearColor BridgeStone(0.38f, 0.36f, 0.33f);
	const FLinearColor BridgeTrim(0.55f, 0.50f, 0.40f);

	AddProp(CubeMesh, BridgeStone, FVector(0.0f, 0.0f, 16.0f), BridgeRot, FVector(13.5f, 8.0f, 0.32f));
	// Bridge parapet rails
	const FVector RailOffsetA = BridgeRot.RotateVector(FVector(0.0f, 380.0f, 65.0f));
	const FVector RailOffsetB = BridgeRot.RotateVector(FVector(0.0f, -380.0f, 65.0f));
	AddProp(CubeMesh, BridgeTrim, RailOffsetA, BridgeRot, FVector(12.5f, 0.65f, 0.75f));
	AddProp(CubeMesh, BridgeTrim, RailOffsetB, BridgeRot, FVector(12.5f, 0.65f, 0.75f));

	// 4 glowing arcane bridge lanterns
	const FVector LanternOffsets[4] = {
		FVector(580.0f, 380.0f, 130.0f),
		FVector(-580.0f, 380.0f, 130.0f),
		FVector(580.0f, -380.0f, 130.0f),
		FVector(-580.0f, -380.0f, 130.0f),
	};
	for (const FVector& LocalOff : LanternOffsets)
	{
		const FVector WorldPos = BridgeRot.RotateVector(LocalOff);
		AddProp(CylinderMesh, BridgeTrim, FVector(WorldPos.X, WorldPos.Y, 90.0f), FRotator::ZeroRotator, FVector(0.55f, 0.55f, 1.8f));
		AddProp(SphereMesh, FLinearColor(0.35f, 0.88f, 1.0f), FVector(WorldPos.X, WorldPos.Y, 195.0f), FRotator::ZeroRotator, FVector(0.65f, 0.65f, 0.65f));
	}
}

void AMobaArenaMapActor::BuildLanes()
{
	const FLinearColor LaneStone(0.32f, 0.30f, 0.25f);
	const FLinearColor LaneBorder(0.24f, 0.22f, 0.19f);

	auto AddLaneStrip = [&](const FVector& StartCm, const FVector& EndCm, float WidthM)
	{
		const FVector Mid = (StartCm + EndCm) * 0.5f;
		const FVector Delta = EndCm - StartCm;
		const float LengthM = Delta.Size() * 0.01f;
		const FRotator Rot(0.0f, FMath::RadiansToDegrees(FMath::Atan2(Delta.Y, Delta.X)), 0.0f);
		AddProp(CubeMesh, LaneBorder, FVector(Mid.X, Mid.Y, 3.0f), Rot, FVector(LengthM, WidthM + 1.1f, 0.05f));
		AddProp(CubeMesh, LaneStone, FVector(Mid.X, Mid.Y, 6.0f), Rot, FVector(LengthM, WidthM, 0.05f));
	};

	const FVector Base1 = SimToUeCm(-48.0f, 0.0f, -48.0f);
	const FVector TopCorner = SimToUeCm(48.0f, 0.0f, -48.0f);
	const FVector BotCorner = SimToUeCm(-48.0f, 0.0f, 48.0f);
	const FVector Base2 = SimToUeCm(48.0f, 0.0f, 48.0f);

	// Mid Lane (split cleanly around center bridge)
	AddLaneStrip(Base1, SimToUeCm(-5.5f, 0.0f, -5.5f), 6.5f);
	AddLaneStrip(SimToUeCm(5.5f, 0.0f, 5.5f), Base2, 6.5f);

	// Top Lane (Bottom-Left -> Top-Left -> Top-Right)
	AddLaneStrip(Base1, TopCorner, 6.5f);
	AddLaneStrip(TopCorner, Base2, 6.5f);

	// Bot Lane (Bottom-Left -> Bottom-Right -> Top-Right)
	AddLaneStrip(Base1, BotCorner, 6.5f);
	AddLaneStrip(BotCorner, Base2, 6.5f);

	// Corner plazas at Top-Left and Bot-Right
	AddProp(CylinderMesh, LaneStone, TopCorner + FVector(0.0f, 0.0f, 6.0f), FRotator::ZeroRotator, FVector(8.5f, 8.5f, 0.06f));
	AddProp(CylinderMesh, LaneStone, BotCorner + FVector(0.0f, 0.0f, 6.0f), FRotator::ZeroRotator, FVector(8.5f, 8.5f, 0.06f));
}

void AMobaArenaMapActor::BuildBases()
{
	// Team 1: Azure Sanctum at (-50, -50) — Bottom-Left on screen
	{
		const FVector Sanctum = SimToUeCm(-49.0f, 0.0f, -49.0f);
		AddProp(CylinderMesh, FLinearColor(0.25f, 0.34f, 0.48f), Sanctum + FVector(0.0f, 0.0f, 8.0f), FRotator::ZeroRotator, FVector(16.0f, 16.0f, 0.16f));
		AddProp(CylinderMesh, FLinearColor(0.36f, 0.48f, 0.65f), Sanctum + FVector(0.0f, 0.0f, 18.0f), FRotator::ZeroRotator, FVector(11.5f, 11.5f, 0.16f));
		AddProp(CylinderMesh, FLinearColor(0.18f, 0.85f, 1.0f), Sanctum + FVector(0.0f, 0.0f, 26.0f), FRotator::ZeroRotator, FVector(6.2f, 6.2f, 0.08f));

		const FVector2D PillarOffsets[4] = {
			FVector2D(-5.0f, 5.0f), FVector2D(5.0f, -5.0f),
			FVector2D(-6.0f, -2.0f), FVector2D(-2.0f, -6.0f),
		};
		for (const FVector2D& Off : PillarOffsets)
		{
			const FVector P = SimToUeCm(-49.0f + Off.X, 0.0f, -49.0f + Off.Y);
			AddProp(CylinderMesh, FLinearColor(0.55f, 0.68f, 0.82f), P + FVector(0.0f, 0.0f, 160.0f), FRotator::ZeroRotator, FVector(1.0f, 1.0f, 3.2f));
			AddProp(SphereMesh, FLinearColor(0.20f, 0.88f, 1.0f), P + FVector(0.0f, 0.0f, 340.0f), FRotator::ZeroRotator, FVector(0.95f, 0.95f, 0.95f));
		}
	}

	// Team 2: Crimson Pact at (+50, +50) — Top-Right on screen
	{
		const FVector Pact = SimToUeCm(49.0f, 0.0f, 49.0f);
		AddProp(CylinderMesh, FLinearColor(0.24f, 0.14f, 0.17f), Pact + FVector(0.0f, 0.0f, 8.0f), FRotator::ZeroRotator, FVector(16.0f, 16.0f, 0.16f));
		AddProp(CylinderMesh, FLinearColor(0.36f, 0.18f, 0.20f), Pact + FVector(0.0f, 0.0f, 18.0f), FRotator::ZeroRotator, FVector(11.5f, 11.5f, 0.16f));
		AddProp(CylinderMesh, FLinearColor(1.0f, 0.28f, 0.16f), Pact + FVector(0.0f, 0.0f, 26.0f), FRotator::ZeroRotator, FVector(6.2f, 6.2f, 0.08f));

		const FVector2D SpireOffsets[4] = {
			FVector2D(5.0f, -5.0f), FVector2D(-5.0f, 5.0f),
			FVector2D(6.0f, 2.0f), FVector2D(2.0f, 6.0f),
		};
		for (const FVector2D& Off : SpireOffsets)
		{
			const FVector P = SimToUeCm(49.0f + Off.X, 0.0f, 49.0f + Off.Y);
			AddProp(ConeMesh, FLinearColor(0.22f, 0.15f, 0.18f), P + FVector(0.0f, 0.0f, 180.0f), FRotator::ZeroRotator, FVector(1.3f, 1.3f, 3.6f));
			AddProp(SphereMesh, FLinearColor(1.0f, 0.34f, 0.16f), P + FVector(0.0f, 0.0f, 365.0f), FRotator::ZeroRotator, FVector(0.95f, 0.95f, 0.95f));
		}
	}
}

void AMobaArenaMapActor::BuildJungleAndObelisks()
{
	// 14 jungle pine & rock clusters distributed across the 4 jungle quadrants (well clear of all 3 lanes & river)
	const FVector2D JungleClusters[] = {
		FVector2D(24.0f, -10.0f), FVector2D(10.0f, -26.0f), FVector2D(32.0f, -28.0f),
		FVector2D(-24.0f, 10.0f), FVector2D(-10.0f, 26.0f), FVector2D(-32.0f, 28.0f),
		FVector2D(-18.0f, -34.0f), FVector2D(-34.0f, -18.0f), FVector2D(-30.0f, -32.0f),
		FVector2D(18.0f, 34.0f), FVector2D(34.0f, 18.0f), FVector2D(30.0f, 32.0f),
		FVector2D(16.0f, -36.0f), FVector2D(-16.0f, 36.0f),
	};

	const FLinearColor TrunkColor(0.24f, 0.16f, 0.10f);
	const FLinearColor PineDark(0.06f, 0.24f, 0.13f);
	const FLinearColor PineLight(0.09f, 0.33f, 0.18f);
	const FLinearColor RockColor(0.24f, 0.26f, 0.30f);

	for (int32 i = 0; i < UE_ARRAY_COUNT(JungleClusters); ++i)
	{
		const float Sx = JungleClusters[i].X;
		const float Sz = JungleClusters[i].Y;
		const FVector Base = SimToUeCm(Sx, 0.0f, Sz);

		// Central boulder
		AddProp(SphereMesh, RockColor, Base + FVector(0.0f, 0.0f, 65.0f), FRotator(0.0f, i * 37.0f, 0.0f), FVector(2.8f, 2.2f, 1.5f));

		// 3 stylized arcane pine trees around each cluster
		for (int32 t = 0; t < 3; ++t)
		{
			const float Angle = static_cast<float>(t) * 2.094f + static_cast<float>(i) * 0.7f;
			const float Dist = 240.0f + (t % 2) * 90.0f;
			const FVector TreePos = Base + FVector(FMath::Cos(Angle) * Dist, FMath::Sin(Angle) * Dist, 0.0f);
			const float TreeScale = 0.85f + 0.15f * static_cast<float>((i + t) % 3);

			AddProp(CylinderMesh, TrunkColor, TreePos + FVector(0.0f, 0.0f, 70.0f * TreeScale), FRotator::ZeroRotator, FVector(0.45f, 0.45f, 1.4f) * TreeScale);
			AddProp(ConeMesh, PineDark, TreePos + FVector(0.0f, 0.0f, 200.0f * TreeScale), FRotator::ZeroRotator, FVector(2.2f, 2.2f, 2.8f) * TreeScale);
			AddProp(ConeMesh, PineLight, TreePos + FVector(0.0f, 0.0f, 320.0f * TreeScale), FRotator::ZeroRotator, FVector(1.6f, 1.6f, 2.3f) * TreeScale);
		}
	}

	// 4 glowing arcane rune obelisks in the 4 jungle quadrants
	struct FObeliskDef
	{
		float SimX;
		float SimZ;
		FLinearColor Glow;
	};
	const FObeliskDef Obelisks[4] = {
		{ 22.0f, -8.0f, FLinearColor(0.58f, 0.30f, 1.0f) },
		{ -8.0f, 22.0f, FLinearColor(0.58f, 0.30f, 1.0f) },
		{ -22.0f, 8.0f, FLinearColor(0.18f, 0.88f, 1.0f) },
		{ 8.0f, -22.0f, FLinearColor(0.18f, 0.88f, 1.0f) },
	};

	for (const FObeliskDef& Ob : Obelisks)
	{
		const FVector Pos = SimToUeCm(Ob.SimX, 0.0f, Ob.SimZ);
		AddProp(CylinderMesh, FLinearColor(0.18f, 0.20f, 0.27f), Pos + FVector(0.0f, 0.0f, 20.0f), FRotator::ZeroRotator, FVector(3.4f, 3.4f, 0.4f));
		AddProp(CylinderMesh, Ob.Glow * 0.45f, Pos + FVector(0.0f, 0.0f, 32.0f), FRotator::ZeroRotator, FVector(2.6f, 2.6f, 0.08f));
		AddProp(CubeMesh, FLinearColor(0.26f, 0.28f, 0.36f), Pos + FVector(0.0f, 0.0f, 145.0f), FRotator(0.0f, 45.0f, 0.0f), FVector(1.0f, 1.0f, 2.6f));
		if (UStaticMeshComponent* Crystal = AddProp(CubeMesh, Ob.Glow, Pos + FVector(0.0f, 0.0f, 330.0f), FRotator(35.0f, 45.0f, 20.0f), FVector(0.85f, 0.85f, 0.85f)))
		{
			FloatingCrystals.Add(Crystal);
		}
	}
}
