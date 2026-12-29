#include "MobaArenaVisuals.h"
#include "MobaArenaArt.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "PopgunClientComponent.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	constexpr int32 KindHero = 0, KindMinion = 1, KindTower = 2, KindCore = 3;
	constexpr int32 FlagStunned = 1, FlagDead = 16;
	constexpr float TowerDangerCm = 1350.0f;

	using FV = FVector;
	using FR = FRotator;
	using FC = FLinearColor;

	FC TeamPri(int32 T) { return T == 1 ? FC(0.10f, 0.44f, 0.92f) : FC(0.86f, 0.16f, 0.16f); }
	FC TeamAcc(int32 T) { return T == 1 ? FC(0.24f, 0.92f, 1.0f)  : FC(1.0f, 0.42f, 0.14f); }
	FC ScaleRgb(const FC& C, float M) { return FC(C.R * M, C.G * M, C.B * M, C.A); }
	UTexture2D* RingTex(int32 S, float In, float Out, int32 Dash = 0, float Fill = 0.07f, bool bTicks = true)
	{ return FMobaArenaArt::CreateHollowRingTexture(S, In, Out, Dash, Fill, bTicks); }
	UTexture2D* GlowTex() { return FMobaArenaArt::CreateRadialGlowTexture(128); }
	void SetWorld(UStaticMeshComponent* C, const FV& L, const FR& R, const FV& S)
	{ C->SetWorldLocationAndRotation(L, R); C->SetWorldScale3D(S); }
	void SetTint(UMaterialInstanceDynamic* M, const FC& C)
	{ if (M) M->SetVectorParameterValue(TEXT("TintColorAndOpacity"), C); }
}

// ============================================================================
// AMobaUnitActor
// ============================================================================

AMobaUnitActor::AMobaUnitActor()
{
	PrimaryActorTick.bCanEverTick = true;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
	VisualRoot = CreateDefaultSubobject<USceneComponent>(TEXT("VisualRoot"));
	VisualRoot->SetupAttachment(Root);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> Cu(TEXT("/Engine/BasicShapes/Cube.Cube"));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Cy(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Sp(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Co(TEXT("/Engine/BasicShapes/Cone.Cone"));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Pl(TEXT("/Engine/BasicShapes/Plane.Plane"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Op(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Tr(TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));

	if (Cu.Succeeded()) CubeMesh = Cu.Object;
	if (Cy.Succeeded()) CylinderMesh = Cy.Object;
	if (Sp.Succeeded()) SphereMesh = Sp.Object;
	if (Co.Succeeded()) ConeMesh = Co.Object;
	if (Pl.Succeeded()) PlaneMesh = Pl.Object;
	if (Op.Succeeded()) BasicMaterial = Op.Object;
	if (Tr.Succeeded()) TranslucentMaterial = Tr.Object;
}

UStaticMeshComponent* AMobaUnitActor::AddPart(
	USceneComponent* Parent, UStaticMesh* Mesh, const FC& Color,
	const FV& Loc, const FR& Rot, const FV& Scale, bool bShadow)
{
	if (!Mesh || !Parent) return nullptr;
	auto* Comp = NewObject<UStaticMeshComponent>(this);
	Comp->SetStaticMesh(Mesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCastShadow(bShadow);
	Comp->SetRelativeLocationAndRotation(Loc, Rot);
	Comp->SetRelativeScale3D(Scale);
	Comp->SetupAttachment(Parent);
	Comp->RegisterComponent();
	if (auto* Mid = FMobaArenaArt::CreateOpaqueMid(this, BasicMaterial, Color))
	{
		Comp->SetMaterial(0, Mid);
		OwnedMids.Add(Mid);
		ColoredParts.Add({ Mid, Color, false });
	}
	return Comp;
}

UStaticMeshComponent* AMobaUnitActor::AddDecal(
	USceneComponent* Parent, UTexture2D* Tex, const FC& Tint,
	const FV& Loc, const FR& Rot, const FV& Scale, int32 Sort)
{
	if (!PlaneMesh || !Parent || !Tex) return nullptr;
	OwnedTextures.Add(Tex);
	auto* Comp = NewObject<UStaticMeshComponent>(this);
	Comp->SetStaticMesh(PlaneMesh);
	Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Comp->SetCastShadow(false);
	Comp->TranslucencySortPriority = Sort;
	Comp->SetRelativeLocationAndRotation(Loc, Rot);
	Comp->SetRelativeScale3D(Scale);
	Comp->SetupAttachment(Parent);
	Comp->RegisterComponent();
	if (auto* Mid = FMobaArenaArt::CreateTranslucentMid(this, TranslucentMaterial, Tex, Tint))
	{
		Comp->SetMaterial(0, Mid);
		OwnedMids.Add(Mid);
		ColoredParts.Add({ Mid, Tint, true });
	}
	return Comp;
}

void AMobaUnitActor::Configure(int32 InUnitKind, int32 InTeam, bool bInIsLocal)
{
	if (bConfigured) return;
	bConfigured = true;
	UnitKind = InUnitKind;
	Team = InTeam;
	bIsLocal = bInIsLocal;
	switch (UnitKind)
	{
	case KindHero:   BuildHeroVisuals(); break;
	case KindMinion: BuildMinionVisuals(); break;
	case KindTower:  BuildTowerVisuals(); break;
	case KindCore:   BuildCoreVisuals(); break;
	default:         BuildMinionVisuals(); break;
	}
	RefreshMaterialTint();
}

void AMobaUnitActor::BuildHeroVisuals()
{
	const FC Pri = TeamPri(Team), Acc = TeamAcc(Team), Gold(0.92f, 0.74f, 0.24f), Obs(0.10f, 0.11f, 0.15f);
	const FR Z = FR::ZeroRotator;
	auto P = [&](USceneComponent* Par, UStaticMesh* M, const FC& C, FV L, FR R, FV S, bool Sh = false)
	{ AddPart(Par, M, C, L, R, S, Sh); };
	auto OrbAt = [&](FV L)
	{
		auto* O = NewObject<USceneComponent>(this);
		O->SetRelativeLocation(L); O->SetupAttachment(VisualRoot); O->RegisterComponent();
		FloatingOrb = O; OrbBaseZ = L.Z; return O;
	};

	if (bIsLocal)
	{
		AddDecal(VisualRoot, RingTex(256, 0.85f, 0.97f, 0, 0.08f), FC(1.08f, 0.86f, 0.26f, 0.92f), FV(0, 0, 25), Z, FV(2.55f, 2.55f, 1), 4);
		AddDecal(VisualRoot, RingTex(256, 0.86f, 0.96f, 0, 0.05f, false), FC(0.26f, 0.95f, 1.0f, 0.85f), FV(0, 0, 25.4f), Z, FV(2.15f, 2.15f, 1), 4);
	}
	else
	{
		const FC Rc = Team == 1 ? FC(0.24f, 0.88f, 1.0f, 0.88f) : FC(1.0f, 0.24f, 0.18f, 0.88f);
		AddDecal(VisualRoot, RingTex(256, 0.84f, 0.97f), Rc, FV(0, 0, 25), Z, FV(2.45f, 2.45f, 1), 4);
	}

	if (Team == 1)
	{
		// Team 1: Azure Hooded Archmage
		P(VisualRoot, ConeMesh, FC(0.07f, 0.13f, 0.34f), FV(0, 0, 88), Z, FV(1.25f, 1.25f, 1.72f), true);
		P(VisualRoot, CubeMesh, Pri, FV(34, 0, 92), FR(-10, 0, 0), FV(0.16f, 0.44f, 1.15f));
		P(VisualRoot, CubeMesh, Gold, FV(37, 0, 92), FR(-10, 0, 0), FV(0.12f, 0.14f, 1.18f));
		P(VisualRoot, CylinderMesh, Pri * 0.92f, FV(0, 0, 140), Z, FV(0.76f, 0.76f, 0.82f), true);
		for (float S : { -1.0f, 1.0f })
		{
			P(VisualRoot, SphereMesh, Pri, FV(-2, S * 54, 166), FR(0, 0, S * -18), FV(0.48f, 0.56f, 0.36f));
			P(VisualRoot, CubeMesh, Gold, FV(8, S * 62, 164), FR(0, 0, S * -18), FV(0.32f, 0.18f, 0.10f));
			P(VisualRoot, SphereMesh, Acc * 1.8f, FV(26, S * 10, 204), Z, FV(0.09f, 0.09f, 0.08f));
		}
		P(VisualRoot, SphereMesh, Obs, FV(4, 0, 202), Z, FV(0.50f, 0.50f, 0.56f));
		P(VisualRoot, ConeMesh, Pri * 0.88f, FV(-14, 0, 232), FR(-24, 0, 0), FV(0.78f, 0.76f, 0.95f));
		P(VisualRoot, CylinderMesh, FC(0.36f, 0.24f, 0.14f), FV(32, 62, 142), FR(14, 0, -6), FV(0.11f, 0.11f, 2.35f));
		P(VisualRoot, CylinderMesh, Gold, FV(52, 66, 238), FR(14, 0, -6), FV(0.24f, 0.24f, 0.20f));

		auto* Orb = OrbAt(FV(62, 68, 272));
		P(Orb, ConeMesh, Acc * 1.7f, FV(0, 0, 18), Z, FV(0.30f, 0.30f, 0.38f));
		if (ColoredParts.Num() > 0) { AccentMid = ColoredParts.Last().Mid; AccentBaseColor = Acc * 1.7f; }
		P(Orb, ConeMesh, Acc * 1.5f, FV(0, 0, -18), FR(180, 0, 0), FV(0.30f, 0.30f, 0.38f));
		CrystalGlowComp = AddDecal(Orb, GlowTex(), FC(0.35f, 1.35f, 1.65f, 0.85f), FV::ZeroVector, Z, FV(1.35f, 1.35f, 1), 7);
		OrbitRingA = AddDecal(VisualRoot, RingTex(128, 0.86f, 0.96f, 8, 0, false), FC(1.25f, 0.96f, 0.30f, 0.72f), FV(0, 0, 138), FR(18, 0, 12), FV(1.95f, 1.95f, 1), 7);
		OrbitRingB = AddDecal(VisualRoot, RingTex(128, 0.86f, 0.96f, 12, 0, false), FC(0.35f, 1.10f, 1.35f, 0.62f), FV(0, 0, 152), FR(-22, 45, -14), FV(1.65f, 1.65f, 1), 7);
	}
	else
	{
		// Team 2: Crimson Horned Warlord
		const FC Molt(1.0f, 0.44f, 0.12f);
		P(VisualRoot, ConeMesh, Obs * 1.1f, FV(0, 0, 72), Z, FV(1.18f, 1.18f, 1.30f), true);
		P(VisualRoot, CylinderMesh, Pri * 0.85f, FV(0, 0, 108), Z, FV(0.90f, 0.86f, 0.28f));
		P(VisualRoot, CubeMesh, Pri * 0.92f, FV(0, 0, 148), Z, FV(0.84f, 1.08f, 0.88f), true);
		for (float S : { -1.0f, 1.0f })
		{
			P(VisualRoot, SphereMesh, Pri, FV(0, S * 68, 174), Z, FV(0.56f, 0.56f, 0.48f));
			P(VisualRoot, ConeMesh, Obs, FV(-6, S * 84, 206), FR(-14, 0, S * 32), FV(0.24f, 0.24f, 0.56f));
			P(VisualRoot, CubeMesh, Molt, FV(18, S * 68, 172), Z, FV(0.18f, 0.34f, 0.10f));
			P(VisualRoot, ConeMesh, FC(0.24f, 0.20f, 0.22f), FV(-18, S * 34, 240), FR(-36, S * 18, S * 34), FV(0.18f, 0.18f, 0.68f));
		}
		P(VisualRoot, SphereMesh, Obs, FV(0, 0, 208), Z, FV(0.58f, 0.56f, 0.62f));
		P(VisualRoot, CubeMesh, Molt * 1.9f, FV(27, 0, 206), Z, FV(0.12f, 0.38f, 0.10f));
		P(VisualRoot, CylinderMesh, Obs, FV(46, 58, 148), FR(38, 10, -8), FV(0.13f, 0.13f, 2.30f));
		P(VisualRoot, CubeMesh, Pri * 0.95f, FV(98, 68, 214), FR(38, 10, -8), FV(0.58f, 0.12f, 0.85f));
		P(VisualRoot, ConeMesh, Obs, FV(110, 70, 226), FR(38, 10, 82), FV(0.22f, 0.56f, 0.42f));

		auto* Orb = OrbAt(FV(96, 68, 212));
		P(Orb, SphereMesh, Molt * 1.8f, FV::ZeroVector, Z, FV(0.32f, 0.32f, 0.32f));
		if (ColoredParts.Num() > 0) { AccentMid = ColoredParts.Last().Mid; AccentBaseColor = Molt * 1.8f; }
		CrystalGlowComp = AddDecal(Orb, GlowTex(), FC(1.65f, 0.52f, 0.18f, 0.85f), FV::ZeroVector, Z, FV(1.30f, 1.30f, 1), 7);
		OrbitRingA = AddDecal(VisualRoot, RingTex(128, 0.84f, 0.97f, 6, 0.04f, false), FC(1.35f, 0.38f, 0.12f, 0.72f), FV(0, 0, 110), FR(10, 0, -10), FV(2.05f, 2.05f, 1), 7);
	}
}

void AMobaUnitActor::BuildMinionVisuals()
{
	const FC Pri = TeamPri(Team), Acc = TeamAcc(Team), Iron(0.22f, 0.24f, 0.30f), Gold(0.86f, 0.70f, 0.24f);
	const FC Rc = Team == 1 ? FC(0.22f, 0.84f, 1.0f, 0.78f) : FC(1.0f, 0.24f, 0.18f, 0.78f);
	const FR Z = FR::ZeroRotator;
	AddDecal(VisualRoot, RingTex(128, 0.82f, 0.97f, 0, 0.06f, false), Rc, FV(0, 0, 25), Z, FV(1.36f, 1.36f, 1), 4);
	AddPart(VisualRoot, CylinderMesh, Iron, FV(0, 0, 64), Z, FV(0.58f, 0.58f, 0.96f), true);
	AddPart(VisualRoot, CubeMesh, Pri * 1.15f, FV(0, 0, 70), Z, FV(0.68f, 0.50f, 0.74f));
	AddPart(VisualRoot, SphereMesh, Iron * 1.1f, FV(0, 0, 126), Z, FV(0.48f, 0.46f, 0.52f));
	AddPart(VisualRoot, CubeMesh, Pri * 1.2f, FV(-4, 0, 152), FR(-12, 0, 0), FV(0.44f, 0.12f, 0.22f));
	AddPart(VisualRoot, CubeMesh, Acc * 1.5f, FV(22, 0, 125), Z, FV(0.14f, 0.30f, 0.10f));
	if (ColoredParts.Num() > 0) { AccentMid = ColoredParts.Last().Mid; AccentBaseColor = Acc * 1.5f; }
	AddPart(VisualRoot, CubeMesh, Gold, FV(16, -40, 74), FR(0, 22, 0), FV(0.12f, 0.52f, 0.68f));
	AddPart(VisualRoot, CubeMesh, Pri, FV(20, -41, 74), FR(0, 22, 0), FV(0.10f, 0.42f, 0.56f));
	AddPart(VisualRoot, CylinderMesh, FC(0.36f, 0.26f, 0.16f), FV(24, 38, 82), FR(48, 0, 0), FV(0.08f, 0.08f, 1.35f));
	AddPart(VisualRoot, ConeMesh, FC(0.76f, 0.80f, 0.86f), FV(74, 38, 126), FR(-42, 0, 0), FV(0.14f, 0.14f, 0.34f));
}

void AMobaUnitActor::BuildTowerVisuals()
{
	const FC Acc = TeamAcc(Team), Obs(0.18f, 0.20f, 0.26f), Slate(0.28f, 0.31f, 0.38f);
	const FC Danger = Team == 1 ? FC(0.22f, 0.82f, 1.0f, 0.55f) : FC(1.0f, 0.22f, 0.16f, 0.62f);
	const FR Z = FR::ZeroRotator;

	// Dashed danger ring (Z=24, SortPriority=3, 1350 cm) + base team ring (Z=25, SortPriority=4)
	DangerRingComp = AddDecal(VisualRoot, RingTex(256, 0.945f, 0.985f, 48, 0.03f), Danger, FV(0, 0, 24), Z, FV(TowerDangerCm / 50.0f, TowerDangerCm / 50.0f, 1), 3);
	AddDecal(VisualRoot, RingTex(256, 0.84f, 0.97f), FC(Acc.R, Acc.G, Acc.B, 0.82f), FV(0, 0, 25), Z, FV(4.1f, 4.1f, 1), 4);
	AddPart(VisualRoot, CylinderMesh, Obs, FV(0, 0, 34), Z, FV(3.4f, 3.4f, 0.68f), true);
	AddPart(VisualRoot, CylinderMesh, Slate, FV(0, 0, 84), Z, FV(2.55f, 2.55f, 0.52f));
	AddPart(VisualRoot, CylinderMesh, Slate * 1.05f, FV(0, 0, 224), Z, FV(1.50f, 1.50f, 2.55f), true);
	for (int32 i = 0; i < 4; ++i)
	{
		const float A0 = i * 90.0f, A45 = A0 + 45.0f;
		const FV D0(FMath::Cos(FMath::DegreesToRadians(A0)), FMath::Sin(FMath::DegreesToRadians(A0)), 0);
		const FV D45(FMath::Cos(FMath::DegreesToRadians(A45)), FMath::Sin(FMath::DegreesToRadians(A45)), 0);
		AddPart(VisualRoot, CubeMesh, Obs * 1.15f, D0 * 115 + FV(0, 0, 118), FR(0, A0, 0), FV(0.68f, 0.42f, 1.55f));
		AddPart(VisualRoot, CubeMesh, Acc * 1.35f, D45 * 74 + FV(0, 0, 228), FR(0, A45, 0), FV(0.10f, 0.18f, 2.15f));
		AddPart(VisualRoot, CubeMesh, Obs * 1.2f, D45 * 88 + FV(0, 0, 368), FR(-22, A45, 0), FV(0.32f, 0.34f, 0.92f));
		AddPart(VisualRoot, ConeMesh, Slate * 1.15f, D45 * 82 + FV(0, 0, 434), FR(28, A45, 0), FV(0.30f, 0.30f, 0.78f));
	}

	auto* Orb = NewObject<USceneComponent>(this);
	Orb->SetRelativeLocation(FV(0, 0, 430)); Orb->SetupAttachment(VisualRoot); Orb->RegisterComponent();
	FloatingOrb = Orb; OrbBaseZ = 430.0f;

	const FC Cry = Team == 1 ? FC(0.32f, 1.45f, 1.85f) : FC(1.85f, 0.52f, 0.16f);
	AddPart(Orb, ConeMesh, Cry, FV(0, 0, 42), Z, FV(0.72f, 0.72f, 0.85f));
	if (ColoredParts.Num() > 0) { AccentMid = ColoredParts.Last().Mid; AccentBaseColor = Cry; }
	AddPart(Orb, ConeMesh, Cry * 0.92f, FV(0, 0, -42), FR(180, 0, 0), FV(0.72f, 0.72f, 0.85f));
	CrystalGlowComp = AddDecal(Orb, GlowTex(), FC(Cry.R, Cry.G, Cry.B, 0.90f), FV::ZeroVector, Z, FV(2.8f, 2.8f, 1), 7);
}

void AMobaUnitActor::BuildCoreVisuals()
{
	const FC Pri = TeamPri(Team), Acc = TeamAcc(Team);
	const FC Stone = Team == 1 ? FC(0.24f, 0.30f, 0.42f) : FC(0.26f, 0.16f, 0.20f);
	const FR Z = FR::ZeroRotator;

	AddDecal(VisualRoot, RingTex(256, 0.84f, 0.97f, 0, 0.08f), FC(Acc.R, Acc.G, Acc.B, 0.88f), FV(0, 0, 25), Z, FV(6.8f, 6.8f, 1), 4);
	AddPart(VisualRoot, CylinderMesh, Stone * 0.78f, FV(0, 0, 36), Z, FV(5.4f, 5.4f, 0.72f), true);
	AddPart(VisualRoot, CylinderMesh, Stone, FV(0, 0, 88), Z, FV(4.0f, 4.0f, 0.52f), true);
	AddPart(VisualRoot, CylinderMesh, Pri * 1.15f, FV(0, 0, 122), Z, FV(3.3f, 3.3f, 0.18f));
	for (int32 i = 0; i < 6; ++i)
	{
		const float Deg = i * 60.0f, Rad = FMath::DegreesToRadians(Deg);
		AddPart(VisualRoot, ConeMesh, Stone * 1.15f, FV(FMath::Cos(Rad) * 215, FMath::Sin(Rad) * 215, 185), FR(18, Deg, 0), FV(0.55f, 0.55f, 2.15f));
	}

	auto* Orb = NewObject<USceneComponent>(this);
	Orb->SetRelativeLocation(FV(0, 0, 380)); Orb->SetupAttachment(VisualRoot); Orb->RegisterComponent();
	FloatingOrb = Orb; OrbBaseZ = 380.0f;

	const FC Nex = Acc * 1.65f;
	AddPart(Orb, ConeMesh, Nex, FV(0, 0, 75), Z, FV(1.28f, 1.28f, 1.55f));
	if (ColoredParts.Num() > 0) { AccentMid = ColoredParts.Last().Mid; AccentBaseColor = Nex; }
	AddPart(Orb, ConeMesh, Nex * 0.90f, FV(0, 0, -75), FR(180, 0, 0), FV(1.28f, 1.28f, 1.55f));
	for (float S : { -1.0f, 1.0f })
		AddPart(Orb, ConeMesh, Pri * 1.35f, FV(S * 92, 0, 18), FR(0, 0, S * -16), FV(0.45f, 0.45f, 0.95f));
	CrystalGlowComp = AddDecal(Orb, GlowTex(), FC(Nex.R, Nex.G, Nex.B, 0.92f), FV::ZeroVector, Z, FV(4.6f, 4.6f, 1), 7);
	OrbitRingA = AddDecal(VisualRoot, RingTex(256, 0.87f, 0.97f, 16, 0), FC(1.30f, 0.98f, 0.34f, 0.82f), FV(0, 0, 360), FR(26, 0, 16), FV(5.2f, 5.2f, 1), 7);
	OrbitRingB = AddDecal(VisualRoot, RingTex(256, 0.87f, 0.97f, 12, 0), FC(Acc.R * 1.25f, Acc.G * 1.25f, Acc.B * 1.25f, 0.78f), FV(0, 0, 360), FR(-30, 45, -18), FV(4.3f, 4.3f, 1), 7);
}

void AMobaUnitActor::ApplySnapshot(const FPopgunEntity& Entity, const FVector& TargetLocationCm, bool bSnapImmediate)
{
	CurrentHp = FMath::RoundToInt(Entity.Hp);
	CurrentMana = FMath::RoundToInt(Entity.Shield);
	StatusFlags = Entity.Weapon;
	UnitLevel = FMath::Max(1, UPopgunClientComponent::UnpackMobaUnitLevel(Entity.Character));
	LastShotSeq = static_cast<uint32>(FMath::Max(0, Entity.ShotSeq));
	TargetLocation = TargetLocationCm;
	TargetRotation = FR(0, Entity.Rotation.Yaw, 0);

	if (bSnapImmediate || FV::Dist(GetActorLocation(), TargetLocation) > 1200.0f)
		SetActorLocationAndRotation(TargetLocation, TargetRotation);

	const bool bDead = !Entity.bAlive || (StatusFlags & FlagDead) != 0 || CurrentHp <= 0;
	if (VisualRoot)
	{
		VisualRoot->SetVisibility(!bDead, true);
		if (!bDead && bFogDimmed)
		{
			if (DangerRingComp) DangerRingComp->SetVisibility(false);
			if (CrystalGlowComp) CrystalGlowComp->SetVisibility(false);
		}
	}
}

void AMobaUnitActor::TriggerActionPulse(const FLinearColor& PulseColor) { PulseTimeRemaining = 0.35f; ActivePulseColor = PulseColor; }

void AMobaUnitActor::SetFogDimmed(bool bInDimmed)
{
	if (bFogDimmed == bInDimmed) return;
	bFogDimmed = bInDimmed;
	RefreshMaterialTint();
}

void AMobaUnitActor::RefreshMaterialTint()
{
	if (UnitKind != KindTower && UnitKind != KindCore)
	{
		SetActorHiddenInGame(bFogDimmed);
		return;
	}
	SetActorHiddenInGame(false);
	const float Scale = bFogDimmed ? 0.28f : 1.0f;
	for (const FColoredPart& Part : ColoredParts)
	{
		if (auto* Mid = Part.Mid.Get())
		{
			if (Part.bTranslucent)
				Mid->SetVectorParameterValue(TEXT("TintColorAndOpacity"), FC(Part.BaseColor.R * Scale, Part.BaseColor.G * Scale, Part.BaseColor.B * Scale, Part.BaseColor.A * (bFogDimmed ? 0.35f : 1.0f)));
			else
				Mid->SetVectorParameterValue(TEXT("Color"), ScaleRgb(Part.BaseColor, Scale));
		}
	}
	const bool bLive = !bFogDimmed && VisualRoot && VisualRoot->IsVisible();
	if (DangerRingComp) DangerRingComp->SetVisibility(bLive);
	if (CrystalGlowComp) CrystalGlowComp->SetVisibility(bLive);
}

FVector AMobaUnitActor::GetCrystalWorldLocation() const
{
	return FloatingOrb ? FloatingOrb->GetComponentLocation() : GetActorLocation() + FV(0, 0, 220);
}

void AMobaUnitActor::Tick(float Dt)
{
	Super::Tick(Dt);
	AnimTime += Dt;
	SetActorLocationAndRotation(
		FMath::VInterpTo(GetActorLocation(), TargetLocation, Dt, 14.0f),
		FMath::RInterpTo(GetActorRotation(), TargetRotation, Dt, 12.0f));

	if (FloatingOrb && (UnitKind == KindTower || UnitKind == KindCore || UnitKind == KindHero))
	{
		const float Spin = UnitKind == KindTower ? 68.0f : (UnitKind == KindCore ? 48.0f : 85.0f);
		const float Bob = UnitKind == KindHero ? 7.0f : (UnitKind == KindTower ? 18.0f : 24.0f);
		FR R = FloatingOrb->GetRelativeRotation(); R.Yaw += Dt * Spin; FloatingOrb->SetRelativeRotation(R);
		FV L = FloatingOrb->GetRelativeLocation(); L.Z = OrbBaseZ + FMath::Sin(AnimTime * 2.4f) * Bob; FloatingOrb->SetRelativeLocation(L);
	}
	if (OrbitRingA) { FR R = OrbitRingA->GetRelativeRotation(); R.Yaw += Dt * 55.0f; OrbitRingA->SetRelativeRotation(R); }
	if (OrbitRingB) { FR R = OrbitRingB->GetRelativeRotation(); R.Yaw -= Dt * 70.0f; OrbitRingB->SetRelativeRotation(R); }

	if (auto* Mid = AccentMid.Get())
	{
		const bool bStunned = (StatusFlags & FlagStunned) != 0;
		if (PulseTimeRemaining > 0.0f)
		{
			PulseTimeRemaining = FMath::Max(0.0f, PulseTimeRemaining - Dt);
			const FC Col = FMath::Lerp(AccentBaseColor, ActivePulseColor * 2.2f, PulseTimeRemaining / 0.35f);
			Mid->SetVectorParameterValue(TEXT("Color"), bFogDimmed ? ScaleRgb(Col, 0.28f) : Col);
		}
		else if (bStunned)
		{
			const float Blink = 0.5f + 0.5f * FMath::Sin(AnimTime * 16.0f);
			const FC Col = FMath::Lerp(AccentBaseColor, FC(1.0f, 0.92f, 0.25f) * 1.8f, Blink);
			Mid->SetVectorParameterValue(TEXT("Color"), bFogDimmed ? ScaleRgb(Col, 0.28f) : Col);
		}
		else if (bWasStunned)
		{
			Mid->SetVectorParameterValue(TEXT("Color"), bFogDimmed ? ScaleRgb(AccentBaseColor, 0.28f) : AccentBaseColor);
		}
		bWasStunned = bStunned;
	}
}

// ============================================================================
// AMobaVfxActor
// ============================================================================

AMobaVfxActor::AMobaVfxActor()
{
	PrimaryActorTick.bCanEverTick = true;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	auto MakeMesh = [this](const TCHAR* Name)
	{
		auto* C = CreateDefaultSubobject<UStaticMeshComponent>(Name);
		C->SetupAttachment(Root);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetCastShadow(false);
		C->SetVisibility(false);
		return C;
	};
	PrimaryMesh = MakeMesh(TEXT("PrimaryMesh"));
	SecondaryMesh = MakeMesh(TEXT("SecondaryMesh"));
	StartFlashMesh = MakeMesh(TEXT("StartFlashMesh"));
	EndFlashMesh = MakeMesh(TEXT("EndFlashMesh"));

	static ConstructorHelpers::FObjectFinder<UStaticMesh> Cy(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Pl(TEXT("/Engine/BasicShapes/Plane.Plane"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Tr(TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));
	if (Cy.Succeeded()) CylinderMesh = Cy.Object;
	if (Pl.Succeeded()) PlaneMesh = Pl.Object;
	if (Tr.Succeeded()) TranslucentMaterial = Tr.Object;
}

UMaterialInstanceDynamic* AMobaVfxActor::ApplyTranslucent(
	UStaticMeshComponent* Comp, UTexture2D* Tex, const FC& Tint, int32 Sort)
{
	if (!Comp || !Tex) return nullptr;
	OwnedTextures.Add(Tex);
	Comp->TranslucencySortPriority = Sort;
	auto* Mid = FMobaArenaArt::CreateTranslucentMid(this, TranslucentMaterial, Tex, Tint);
	if (Mid) { OwnedMids.Add(Mid); Comp->SetMaterial(0, Mid); }
	return Mid;
}

void AMobaVfxActor::InitClickRing(const FV& WorldPosCm, const FC& Color)
{
	Mode = EVfxMode::ClickRing; Elapsed = 0.0f; Lifetime = 0.44f; BaseRadiusCm = 125.0f;
	SetActorLocationAndRotation(FV(WorldPosCm.X, WorldPosCm.Y, 29.0f), FR::ZeroRotator);
	PrimaryColor = FC(Color.R * 1.25f, Color.G * 1.25f, Color.B * 1.25f, 0.92f);
	SecondaryColor = FC(Color.R * 1.6f, Color.G * 1.6f, Color.B * 1.6f, 0.88f);
	if (PlaneMesh) { PrimaryMesh->SetStaticMesh(PlaneMesh); SecondaryMesh->SetStaticMesh(PlaneMesh); }
	PrimaryMid = ApplyTranslucent(PrimaryMesh, RingTex(256, 0.85f, 0.97f, 0, 0.05f), PrimaryColor, 5);
	SecondaryMid = ApplyTranslucent(SecondaryMesh, RingTex(128, 0.72f, 0.94f, 4, 0.16f, false), SecondaryColor, 5);
	PrimaryMesh->SetRelativeLocation(FV::ZeroVector);
	SecondaryMesh->SetRelativeLocation(FV(0, 0, 0.5f));
	PrimaryMesh->SetVisibility(true); SecondaryMesh->SetVisibility(true);
	StartFlashMesh->SetVisibility(false); EndFlashMesh->SetVisibility(false);
}

void AMobaVfxActor::InitSpellBurst(const FV& WorldPosCm, float RadiusCm, const FC& Color, float DurationSec)
{
	Mode = EVfxMode::SpellBurst; Elapsed = 0.0f;
	Lifetime = FMath::Max(0.18f, DurationSec); BaseRadiusCm = FMath::Max(70.0f, RadiusCm);
	SetActorLocationAndRotation(FV(WorldPosCm.X, WorldPosCm.Y, 34.0f), FR::ZeroRotator);
	PrimaryColor = FC(Color.R * 1.45f, Color.G * 1.45f, Color.B * 1.45f, 0.95f);
	SecondaryColor = FC(Color.R * 1.75f, Color.G * 1.75f, Color.B * 1.75f, 0.72f);
	if (PlaneMesh) { PrimaryMesh->SetStaticMesh(PlaneMesh); SecondaryMesh->SetStaticMesh(PlaneMesh); }
	PrimaryMid = ApplyTranslucent(PrimaryMesh, RingTex(256, 0.83f, 0.98f, 12, 0.10f), PrimaryColor, 7);
	SecondaryMid = ApplyTranslucent(SecondaryMesh, GlowTex(), SecondaryColor, 7);
	PrimaryMesh->SetRelativeLocation(FV::ZeroVector);
	SecondaryMesh->SetRelativeLocation(FV(0, 0, 0.6f));
	PrimaryMesh->SetVisibility(true); SecondaryMesh->SetVisibility(true);
	StartFlashMesh->SetVisibility(false); EndFlashMesh->SetVisibility(false);
}

void AMobaVfxActor::InitBeam(const FV& StartCm, const FV& EndCm, const FC& Color, float ThicknessCm, float DurationSec)
{
	Mode = EVfxMode::Beam; Elapsed = 0.0f;
	Lifetime = FMath::Max(0.10f, DurationSec); BeamThicknessCm = FMath::Max(10.0f, ThicknessCm);

	const FV Delta = EndCm - StartCm;
	BeamLengthCm = FMath::Max(10.0f, Delta.Size());
	SetActorLocationAndRotation((StartCm + EndCm) * 0.5f, FQuat::FindBetweenNormals(FV::UpVector, Delta.GetSafeNormal()).Rotator());

	PrimaryColor = FC(2.6f, 2.4f, 2.1f, 0.96f);
	SecondaryColor = FC(Color.R * 2.4f, Color.G * 2.4f, Color.B * 2.4f, 0.62f);
	FlashColor = FC(Color.R * 2.2f, Color.G * 2.2f, Color.B * 2.2f, 0.95f);

	if (CylinderMesh) { PrimaryMesh->SetStaticMesh(CylinderMesh); SecondaryMesh->SetStaticMesh(CylinderMesh); }
	if (PlaneMesh) { StartFlashMesh->SetStaticMesh(PlaneMesh); EndFlashMesh->SetStaticMesh(PlaneMesh); }

	UTexture2D* White = FMobaArenaArt::CreateSolidWhiteTexture();
	UTexture2D* Glow = GlowTex();
	PrimaryMid = ApplyTranslucent(PrimaryMesh, White, PrimaryColor, 7);
	SecondaryMid = ApplyTranslucent(SecondaryMesh, White, SecondaryColor, 7);
	StartFlashMid = ApplyTranslucent(StartFlashMesh, Glow, FlashColor, 7);
	EndFlashMid = ApplyTranslucent(EndFlashMesh, Glow, FlashColor, 7);

	const float CoreXY = BeamThicknessCm / 100.0f, LenScale = BeamLengthCm / 100.0f;
	PrimaryMesh->SetRelativeLocation(FV::ZeroVector); PrimaryMesh->SetRelativeScale3D(FV(CoreXY, CoreXY, LenScale));
	SecondaryMesh->SetRelativeLocation(FV::ZeroVector); SecondaryMesh->SetRelativeScale3D(FV(CoreXY * 2.6f, CoreXY * 2.6f, LenScale));
	StartFlashMesh->SetWorldLocationAndRotation(StartCm, FR::ZeroRotator); StartFlashMesh->SetWorldScale3D(FV(2.2f, 2.2f, 1));
	EndFlashMesh->SetWorldLocationAndRotation(EndCm, FR::ZeroRotator); EndFlashMesh->SetWorldScale3D(FV(2.8f, 2.8f, 1));
	PrimaryMesh->SetVisibility(true); SecondaryMesh->SetVisibility(true);
	StartFlashMesh->SetVisibility(true); EndFlashMesh->SetVisibility(true);
}

void AMobaVfxActor::Tick(float Dt)
{
	Super::Tick(Dt);
	Elapsed += Dt;
	if (Elapsed >= Lifetime) { Destroy(); return; }

	const float T = FMath::Clamp(Elapsed / Lifetime, 0.0f, 1.0f), Fade = 1.0f - T;
	auto SetA = [](TWeakObjectPtr<UMaterialInstanceDynamic>& W, const FC& B, float A)
	{ if (auto* M = W.Get()) M->SetVectorParameterValue(TEXT("TintColorAndOpacity"), FC(B.R, B.G, B.B, B.A * A)); };

	if (Mode == EVfxMode::ClickRing)
	{
		const float Out = (BaseRadiusCm * FMath::InterpEaseOut(0.45f, 1.20f, T, 2.0f)) / 50.0f;
		const float In = (BaseRadiusCm * (0.72f - 0.52f * T)) / 50.0f;
		PrimaryMesh->SetRelativeScale3D(FV(Out, Out, 1)); SecondaryMesh->SetRelativeScale3D(FV(In, In, 1));
		SetA(PrimaryMid, PrimaryColor, Fade); SetA(SecondaryMid, SecondaryColor, Fade);
	}
	else if (Mode == EVfxMode::SpellBurst)
	{
		const float R = (BaseRadiusCm * FMath::InterpEaseOut(0.28f, 1.08f, T, 2.2f)) / 50.0f;
		const float G = (BaseRadiusCm * (0.85f + 0.35f * T)) / 50.0f;
		PrimaryMesh->SetRelativeScale3D(FV(R, R, 1)); SecondaryMesh->SetRelativeScale3D(FV(G, G, 1));
		SetA(PrimaryMid, PrimaryColor, Fade); SetA(SecondaryMid, SecondaryColor, Fade * Fade);
	}
	else if (Mode == EVfxMode::Beam)
	{
		const float Pulse = 1.0f + 0.18f * FMath::Sin(Elapsed * 48.0f);
		const float Cxy = (BeamThicknessCm / 100.0f) * (0.55f + 0.45f * Fade) * Pulse, L = BeamLengthCm / 100.0f;
		PrimaryMesh->SetRelativeScale3D(FV(Cxy, Cxy, L)); SecondaryMesh->SetRelativeScale3D(FV(Cxy * 2.6f, Cxy * 2.6f, L));
		const float Fs = (1.6f + 1.4f * Fade) * Pulse;
		StartFlashMesh->SetWorldScale3D(FV(Fs * 0.85f, Fs * 0.85f, 1)); EndFlashMesh->SetWorldScale3D(FV(Fs * 1.15f, Fs * 1.15f, 1));
		SetA(PrimaryMid, PrimaryColor, Fade); SetA(SecondaryMid, SecondaryColor, Fade);
		SetA(StartFlashMid, FlashColor, Fade); SetA(EndFlashMid, FlashColor, Fade);
	}
}

// ============================================================================
// AMobaTargetingActor
// ============================================================================

AMobaTargetingActor::AMobaTargetingActor()
{
	PrimaryActorTick.bCanEverTick = false;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> Pl(TEXT("/Engine/BasicShapes/Plane.Plane"));
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> Tr(TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));
	if (Pl.Succeeded()) PlaneMesh = Pl.Object;
	if (Tr.Succeeded()) TranslucentMaterial = Tr.Object;

	auto MakePlane = [this](const TCHAR* Name, int32 Sort)
	{
		auto* C = CreateDefaultSubobject<UStaticMeshComponent>(Name);
		C->SetupAttachment(Root); C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetCastShadow(false); C->TranslucencySortPriority = Sort; C->SetVisibility(false);
		if (PlaneMesh) C->SetStaticMesh(PlaneMesh);
		return C;
	};
	RangeRingMesh = MakePlane(TEXT("RangeRingMesh"), 6);
	AoeRingMesh = MakePlane(TEXT("AoeRingMesh"), 6);
	AoeCenterDot = MakePlane(TEXT("AoeCenterDot"), 6);
	MovePathMesh = MakePlane(TEXT("MovePathMesh"), 5);
	MoveGoalRingMesh = MakePlane(TEXT("MoveGoalRingMesh"), 5);
	SpotlightRingMesh = MakePlane(TEXT("SpotlightRingMesh"), 4);
	SpotlightGlowMesh = MakePlane(TEXT("SpotlightGlowMesh"), 4);
}

void AMobaTargetingActor::BeginPlay() { Super::BeginPlay(); EnsureMaterials(); }

void AMobaTargetingActor::EnsureMaterials()
{
	if (bMaterialsInitialized || !TranslucentMaterial) return;
	bMaterialsInitialized = true;

	RangeRingTex = RingTex(256, 0.94f, 0.985f, 36, 0.025f);
	AoeRingTex = RingTex(256, 0.88f, 0.98f, 0, 0.14f);
	RadialGlowTex = GlowTex();
	ChevronPathTex = FMobaArenaArt::CreateChevronPathTexture(128);
	SolidRingTex = RingTex(256, 0.84f, 0.97f, 0, 0.08f);

	auto Bind = [this](UStaticMeshComponent* Comp, UTexture2D* Tex, const FC& Tint)
	{
		auto* M = FMobaArenaArt::CreateTranslucentMid(this, TranslucentMaterial, Tex, Tint);
		if (M && Comp) Comp->SetMaterial(0, M);
		return M;
	};
	RangeMid = Bind(RangeRingMesh, RangeRingTex, FC(0.3f, 0.85f, 1.0f, 0.65f));
	AoeMid = Bind(AoeRingMesh, AoeRingTex, FC(0.3f, 0.85f, 1.0f, 0.85f));
	AoeDotMid = Bind(AoeCenterDot, RadialGlowTex, FC(0.5f, 0.95f, 1.0f, 0.95f));
	MovePathMid = Bind(MovePathMesh, ChevronPathTex, FC(0.20f, 0.95f, 0.88f, 0.78f));
	MoveGoalMid = Bind(MoveGoalRingMesh, SolidRingTex, FC(0.20f, 0.95f, 0.88f, 0.78f));
	SpotlightRingMid = Bind(SpotlightRingMesh, SolidRingTex, FC(1.35f, 1.05f, 0.35f, 0.82f));
	SpotlightGlowMid = Bind(SpotlightGlowMesh, RadialGlowTex, FC(1.35f, 1.05f, 0.35f, 0.28f));
}

FVector AMobaTargetingActor::ClampTargetToRange(const FV& CasterPosCm, const FV& CursorPosCm, float RangeCm)
{
	FV Delta = CursorPosCm - CasterPosCm; Delta.Z = 0.0f;
	const float Dist = Delta.Size();
	return (Dist > RangeCm && Dist > 1.0f) ? (CasterPosCm + Delta * (RangeCm / Dist)) : CursorPosCm;
}

void AMobaTargetingActor::UpdateReticle(
	bool bVisible, const FV& CasterPosCm, const FV& CursorPosCm,
	float RangeCm, float AoeRadiusCm, const FC& AccentColor)
{
	EnsureMaterials();
	RangeRingMesh->SetVisibility(bVisible); AoeRingMesh->SetVisibility(bVisible); AoeCenterDot->SetVisibility(bVisible);
	if (!bVisible) return;

	const float RScale = FMath::Max(1.0f, RangeCm / 50.0f);
	SetWorld(RangeRingMesh, FV(CasterPosCm.X, CasterPosCm.Y, 30), FR::ZeroRotator, FV(RScale, RScale, 1));

	const FV Clamped = ClampTargetToRange(CasterPosCm, CursorPosCm, RangeCm);
	const float AScale = FMath::Max(1.4f, (AoeRadiusCm > 1.0f ? AoeRadiusCm : 140.0f) / 50.0f);
	SetWorld(AoeRingMesh, FV(Clamped.X, Clamped.Y, 32), FR::ZeroRotator, FV(AScale, AScale, 1));
	SetWorld(AoeCenterDot, FV(Clamped.X, Clamped.Y, 33), FR::ZeroRotator, FV(0.95f, 0.95f, 1));

	SetTint(RangeMid, FC(AccentColor.R, AccentColor.G, AccentColor.B, 0.65f));
	SetTint(AoeMid, FC(AccentColor.R, AccentColor.G, AccentColor.B, 0.85f));
	SetTint(AoeDotMid, FC(AccentColor.R * 1.4f, AccentColor.G * 1.4f, AccentColor.B * 1.4f, 0.95f));
}

void AMobaTargetingActor::UpdateMoveIndicator(bool bVisible, const FV& HeroPosCm, const FV& GoalPosCm, bool bIsAttackMove)
{
	EnsureMaterials();
	const float Dist = FV::Dist2D(HeroPosCm, GoalPosCm);
	const bool bShow = bVisible && Dist > 85.0f;
	MovePathMesh->SetVisibility(bShow); MoveGoalRingMesh->SetVisibility(bShow);
	if (!bShow) return;

	const FC Tint = bIsAttackMove ? FC(1.0f, 0.28f, 0.20f, 0.85f) : FC(0.20f, 0.95f, 0.88f, 0.78f);
	const float Yaw = FMath::RadiansToDegrees(FMath::Atan2(GoalPosCm.Y - HeroPosCm.Y, GoalPosCm.X - HeroPosCm.X));
	SetWorld(MovePathMesh, FV((HeroPosCm.X + GoalPosCm.X) * 0.5f, (HeroPosCm.Y + GoalPosCm.Y) * 0.5f, 28), FR(0, Yaw, 0), FV(Dist / 100.0f, 0.55f, 1));
	SetWorld(MoveGoalRingMesh, FV(GoalPosCm.X, GoalPosCm.Y, 28.4f), FR::ZeroRotator, FV(1.35f, 1.35f, 1));
	SetTint(MovePathMid, Tint);
	SetTint(MoveGoalMid, Tint);
}

void AMobaTargetingActor::UpdateHeroSpotlight(bool bVisible, const FV& HeroPosCm)
{
	EnsureMaterials();
	SpotlightRingMesh->SetVisibility(bVisible); SpotlightGlowMesh->SetVisibility(bVisible);
	if (!bVisible) return;
	SetWorld(SpotlightRingMesh, FV(HeroPosCm.X, HeroPosCm.Y, 26), FR::ZeroRotator, FV(5.6f, 5.6f, 1));
	SetWorld(SpotlightGlowMesh, FV(HeroPosCm.X, HeroPosCm.Y, 25.8f), FR::ZeroRotator, FV(5.2f, 5.2f, 1));
}
