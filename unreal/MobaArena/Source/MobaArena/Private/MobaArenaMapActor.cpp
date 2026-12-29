#include "MobaArenaMapActor.h"
#include "MobaArenaArt.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "RHI.h"
#include "UObject/ConstructorHelpers.h"
#include "popgun_coords_math.h"

namespace
{
	using C4 = FLinearColor; using V2 = FVector2D; using V3 = FVector; using R3 = FRotator;
	constexpr int32 FogN = 256; constexpr float FogSpanCm = 13200.f, FogDt = 0.065f;
	const R3 R0 = R3::ZeroRotator;
	FORCEINLINE V3 Z3(float Z) { return V3(0, 0, Z); }
	FORCEINLINE V3 Sim(float X, float Y, float Z) { const PopgunVec3d P = popgun_server_to_ue_pos_cm(X, Y, Z); return V3(P.x, P.y, P.z); }
	bool IsJungleClear(float X, float Z) { return FMath::Abs(X - Z) >= 11.f && FMath::Abs(X + Z) >= 10.5f && FMath::Abs(X) <= 42.5f && FMath::Abs(Z) <= 42.5f && FMath::Abs(X + Z) <= 72.f; }

	UMaterialInstanceDynamic* RegT(UObject* O, UMaterialInterface* B, UTexture2D* T, const C4& Tint, TArray<TObjectPtr<UTexture2D>>& TS, TArray<TObjectPtr<UMaterialInstanceDynamic>>& MS, bool bTr = true)
	{
		if (!T || !B) return nullptr;
		if (bTr) TS.Add(T);
		auto* M = FMobaArenaArt::CreateTranslucentMid(O, B, T, Tint);
		if (M) MS.Add(M);
		return M;
	}

	UStaticMeshComponent* MakeM(AActor* O, USceneComponent* P, UStaticMesh* M, UMaterialInterface* Mat, const V3& Pos, const R3& Rot, const V3& Sc, bool bSh = false, int32 Sort = 0)
	{
		if (!O || !P || !M) return nullptr;
		auto* C = NewObject<UStaticMeshComponent>(O); if (!C) return nullptr;
		C->SetStaticMesh(M); C->SetCollisionEnabled(ECollisionEnabled::NoCollision); C->SetCastShadow(bSh);
		if (Sort) C->TranslucencySortPriority = Sort;
		C->SetRelativeLocation(Pos); C->SetRelativeRotation(Rot); C->SetRelativeScale3D(Sc);
		if (Mat) C->SetMaterial(0, Mat);
		C->SetupAttachment(P); C->RegisterComponent(); return C;
	}
}

AMobaArenaMapActor::AMobaArenaMapActor()
{
	PrimaryActorTick.bCanEverTick = true;
	MapRoot = CreateDefaultSubobject<USceneComponent>(TEXT("MapRoot")); SetRootComponent(MapRoot);
	SunLight = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("SunLight")); SunLight->SetupAttachment(MapRoot);
	SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight")); SkyLight->SetupAttachment(MapRoot);
	HeightFog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("HeightFog")); HeightFog->SetupAttachment(MapRoot);
	PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess")); PostProcess->SetupAttachment(MapRoot); PostProcess->bUnbound = true;
	auto LM = [](const TCHAR* P) { ConstructorHelpers::FObjectFinder<UStaticMesh> F(P); return F.Object; };
	auto LA = [](const TCHAR* P) { ConstructorHelpers::FObjectFinder<UMaterialInterface> F(P); return F.Object; };
	CubeMesh = LM(TEXT("/Engine/BasicShapes/Cube.Cube")); CylinderMesh = LM(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	SphereMesh = LM(TEXT("/Engine/BasicShapes/Sphere.Sphere")); ConeMesh = LM(TEXT("/Engine/BasicShapes/Cone.Cone")); PlaneMesh = LM(TEXT("/Engine/BasicShapes/Plane.Plane"));
	BasicMaterial = LA(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	TranslucentMaterial = LA(TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));
}

FVector AMobaArenaMapActor::SimToUeCm(float X, float Y, float Z) { return Sim(X, Y, Z); }

UMaterialInstanceDynamic* AMobaArenaMapActor::GetOrCreateOpaqueMid(const FLinearColor& C)
{
	if (!BasicMaterial) return nullptr;
	const uint32 K = C.ToFColor(false).DWColor();
	if (const int32* I = OpaqueMidCacheIndex.Find(K)) if (CachedOpaqueMids.IsValidIndex(*I)) return CachedOpaqueMids[*I];
	auto* M = FMobaArenaArt::CreateOpaqueMid(this, BasicMaterial, C);
	if (M) OpaqueMidCacheIndex.Add(K, CachedOpaqueMids.Add(M));
	return M;
}

UStaticMeshComponent* AMobaArenaMapActor::AddProp(UStaticMesh* M, const FLinearColor& C, const FVector& P, const FRotator& R, const FVector& S, bool bSh) { return MakeM(this, MapRoot, M, GetOrCreateOpaqueMid(C), P, R, S, bSh); }
UStaticMeshComponent* AMobaArenaMapActor::AddDecalPlane(UMaterialInstanceDynamic* M, const FVector& P, const FRotator& R, const FVector& S, int32 Pr) { return M ? MakeM(this, MapRoot, PlaneMesh, M, P, R, S, false, Pr) : nullptr; }

void AMobaArenaMapActor::AddAccentLight(const FVector& P, const FLinearColor& C, float Int, float Rad)
{
	auto* L = NewObject<UPointLightComponent>(this); if (!L) return;
	L->SetMobility(EComponentMobility::Movable); L->SetCastShadows(false); L->SetLightColor(C); L->SetIntensity(Int); L->SetAttenuationRadius(Rad);
	L->SetRelativeLocation(P); L->SetupAttachment(MapRoot); L->RegisterComponent(); AccentLights.Add(L);
}

void AMobaArenaMapActor::SpawnFloatingCrystal(const FVector& PosCm, const FLinearColor& CrystalColor, const FLinearColor& HaloTint, float Scale)
{
	if (!ConeMesh) return;
	auto* Pv = NewObject<USceneComponent>(this); if (!Pv) return;
	Pv->SetRelativeLocation(PosCm); Pv->SetupAttachment(MapRoot); Pv->RegisterComponent();
	auto* Mid = GetOrCreateOpaqueMid(CrystalColor);
	for (float D : { 1.f, -1.f }) MakeM(this, Pv, ConeMesh, Mid, Z3(D * 34 * Scale), D > 0 ? R0 : R3(180, 0, 0), V3(0.45f, 0.45f, 0.72f) * Scale);
	if (ProceduralTextures.Num() > 0) if (auto* H = RegT(this, TranslucentMaterial, ProceduralTextures[0], HaloTint, ProceduralTextures, TranslucentMids, false)) AddDecalPlane(H, PosCm - Z3(14), R0, V3(2.2f * Scale, 2.2f * Scale, 1), 1);
	FloatingCrystals.Add({ Pv, PosCm.Z, 20 * Scale });
}

void AMobaArenaMapActor::BeginPlay()
{
	Super::BeginPlay();
	if (auto* G = FMobaArenaArt::CreateRadialGlowTexture(64)) ProceduralTextures.Add(G); // index 0: halo
	BuildLighting(); BuildTerrainAndCliffs(); BuildRiverAndBridge(); BuildLanes(); BuildBases(); BuildJungleAndObelisks(); BuildFogOfWarPlane();
	TArray<FMobaVisionCircle> E; UpdateGroundFogOfWar(E, false);
}

void AMobaArenaMapActor::Tick(float Dt)
{
	Super::Tick(Dt); ElapsedTime += Dt;
	for (int32 i = 0; i < FloatingCrystals.Num(); ++i)
		if (auto* C = FloatingCrystals[i].Comp.Get())
		{
			R3 R = C->GetRelativeRotation(); R.Yaw += Dt * 44.f; C->SetRelativeRotation(R);
			V3 L = C->GetRelativeLocation(); L.Z = FloatingCrystals[i].BaseZ + FMath::Sin(ElapsedTime * 1.9f + i * 1.25f) * FloatingCrystals[i].Amplitude; C->SetRelativeLocation(L);
		}
}

void AMobaArenaMapActor::BuildLighting()
{
	if (SunLight) { SunLight->SetMobility(EComponentMobility::Movable); SunLight->SetRelativeRotation(R3(-50, 38, 0)); SunLight->SetIntensity(2.8f); SunLight->SetLightColor(C4(0.66f, 0.8f, 1)); SunLight->bAffectsWorld = true; SunLight->SetCastShadows(true); SunLight->DynamicShadowDistanceMovableLight = 36000.f; }
	if (SkyLight) { SkyLight->SourceType = ESkyLightSourceType::SLS_CapturedScene; SkyLight->bRealTimeCapture = false; SkyLight->SetIntensity(1.05f); SkyLight->SetLightColor(C4(0.25f, 0.38f, 0.66f)); SkyLight->bLowerHemisphereIsBlack = false; SkyLight->LowerHemisphereColor = C4(0.03f, 0.05f, 0.1f); SkyLight->RecaptureSky(); }
	if (HeightFog) { HeightFog->SetFogDensity(0.00005f); HeightFog->SetFogInscatteringColor(C4(0.035f, 0.075f, 0.15f)); HeightFog->SetStartDistance(18000.f); }
	if (PostProcess) { auto& S = PostProcess->Settings; S.bOverride_BloomIntensity = true; S.BloomIntensity = 0.8f; S.bOverride_BloomThreshold = true; S.BloomThreshold = 0.85f; S.bOverride_VignetteIntensity = true; S.VignetteIntensity = 0.38f; S.bOverride_AutoExposureMinBrightness = true; S.AutoExposureMinBrightness = 0.72f; S.bOverride_AutoExposureMaxBrightness = true; S.AutoExposureMaxBrightness = 1.1f; S.bOverride_AutoExposureBias = true; S.AutoExposureBias = 0.15f; S.bOverride_MotionBlurAmount = true; S.MotionBlurAmount = 0.f; S.bOverride_MotionBlurMax = true; S.MotionBlurMax = 0.f; }
	AddProp(SphereMesh, C4(0.015f, 0.025f, 0.055f), V3::ZeroVector, R0, V3(950)); AddProp(CubeMesh, C4(0.015f, 0.022f, 0.042f), Z3(-340), R0, V3(950, 950, 1));
	AddAccentLight(Z3(280), C4(0.55f, 0.88f, 1), 5000, 2000);
	const R3 Br(0, -45, 0);
	for (float X : { -680.f, 680.f }) for (float Y : { -450.f, 450.f }) AddAccentLight(Br.RotateVector(V3(X, Y, 340)), C4(0.2f, 0.9f, 1), 2400, 950);
	AddAccentLight(Sim(-47, 2.8f, -47), C4(0.18f, 0.82f, 1), 7500, 2500); AddAccentLight(Sim(47, 2.8f, 47), C4(1, 0.32f, 0.15f), 7500, 2500);
	AddAccentLight(Sim(26, 2, -26), C4(0.12f, 0.8f, 0.88f), 3500, 1800); AddAccentLight(Sim(-26, 2, 26), C4(0.12f, 0.8f, 0.88f), 3500, 1800);
}

void AMobaArenaMapActor::BuildTerrainAndCliffs()
{
	auto B = [&](const C4& C, const V3& P, const R3& R, const V3& S, bool bS = false) { AddProp(CubeMesh, C, P, R, S, bS); };
	const C4 Az(0.045f, 0.095f, 0.102f), Cr(0.072f, 0.055f, 0.078f), Dk(0.045f, 0.055f, 0.085f), Cg(0.075f, 0.09f, 0.13f);
	B(C4(0.035f, 0.072f, 0.088f), V3(0, 0, -50), R0, V3(130, 130, 1));
	B(Az, Sim(-22, 0.01f, 22), R0, V3(32, 32, 0.04f)); B(Az, Sim(-24, 0.01f, -24), R0, V3(28, 28, 0.04f));
	B(Cr, Sim(22, 0.01f, -22), R0, V3(32, 32, 0.04f)); B(Cr, Sim(24, 0.01f, 24), R0, V3(28, 28, 0.04f));
	for (float S : { -63.f, 63.f }) { B(Dk, Sim(S, 1.3f, 0), R0, V3(132, 4.5f, 2.6f)); B(Dk, Sim(0, 1.3f, S), R0, V3(4.5f, 132, 2.6f)); }
	int32 n = 0;
	for (int32 i = -42; i <= 42; i += 14)
	{
		const float F = i, H = 2.4f + FMath::Abs(FMath::Sin(F * 0.23f)) * 1.9f; const bool bS = ((n++ % 2) == 0);
		B(Cg, Sim(62, H * 0.5f, F), R3(0, F * 3, 0), V3(4, 3.4f, H), bS); B(Cg, Sim(-62, H * 0.5f, F), R3(0, -F * 2.5f, 0), V3(4, 3.4f, H), bS);
		B(Cg, Sim(F, H * 0.5f, 62), R3(0, F * 2, 0), V3(3.4f, 4, H)); B(Cg, Sim(F, H * 0.5f, -62), R3(0, -F * 3.5f, 0), V3(3.4f, 4, H));
	}
}

void AMobaArenaMapActor::BuildRiverAndBridge()
{
	auto B = [&](const C4& C, const V3& P, const R3& R, const V3& S) { AddProp(CubeMesh, C, P, R, S); };
	auto TM = [&](UTexture2D* T, const C4& C) { return RegT(this, TranslucentMaterial, T, C, ProceduralTextures, TranslucentMids); };
	const R3 Rv(0, 45, 0), Br(0, -45, 0);
	B(C4(0.07f, 0.09f, 0.13f), Z3(1.5f), Rv, V3(156, 11.2f, 0.05f)); B(C4(0.03f, 0.22f, 0.32f), Z3(3.2f), Rv, V3(154, 8.4f, 0.05f)); B(C4(0.08f, 0.52f, 0.66f), Z3(4.2f), Rv, V3(152, 4.2f, 0.04f));
	if (auto* RM = TM(FMobaArenaArt::CreateRiverCurrentTexture(128), C4(0.22f, 1.25f, 1.45f, 0.62f)))
		for (int32 s = -4; s <= 4; ++s) AddDecalPlane(RM, Rv.RotateVector(V3(s * 1650.f, 0, 5)), Rv, V3(16.6f, 7.6f, 1), 0);
	const C4 Deck(0.16f, 0.18f, 0.23f), Wall(0.11f, 0.13f, 0.18f), Gold(0.46f, 0.38f, 0.24f);
	B(Deck, Z3(7), Br, V3(16.5f, 9.6f, 0.14f));
	for (float S : { -1.f, 1.f }) B(Deck, Br.RotateVector(V3(S * 920, 0, 5)), Br + R3(-3 * S, 0, 0), V3(2.8f, 9.2f, 0.1f));
	for (float Sd : { -450.f, 450.f })
	{
		B(Wall, Br.RotateVector(V3(0, Sd, 48)), Br, V3(14, 0.72f, 0.8f)); B(Gold, Br.RotateVector(V3(0, Sd, 90)), Br, V3(14.2f, 0.82f, 0.12f));
		for (int32 c = -4; c <= 4; c += 2) B(Wall, Br.RotateVector(V3(c * 130.f, Sd, 108)), Br, V3(1, 0.76f, 0.28f));
	}
	if (auto* CM = TM(FMobaArenaArt::CreateCobblestoneTexture(128), C4(0.56f, 0.64f, 0.80f, 0.72f)))
		for (float Ox : { -410.f, 410.f }) AddDecalPlane(CM, Br.RotateVector(V3(Ox, 0, 18.5f)), Br, V3(8.2f, 8.6f, 1), 1);
	if (auto* SM = TM(FMobaArenaArt::CreateArcaneSealTexture(256), C4(1.45f, 1.05f, 0.42f, 0.85f))) AddDecalPlane(SM, Z3(19.5f), Br, V3(7.4f, 7.4f, 1), 2);
	for (float X : { -680.f, 680.f }) for (float Y : { -450.f, 450.f })
	{
		const V3 W = Br.RotateVector(V3(X, Y, 0));
		B(Wall, W + Z3(35), Br, V3(1.55f, 1.55f, 0.7f)); AddProp(CylinderMesh, Deck, W + Z3(170), Br, V3(1.05f, 1.05f, 2.85f), true);
		B(Gold, W + Z3(315), Br, V3(1.3f, 1.3f, 0.24f)); SpawnFloatingCrystal(W + Z3(378), C4(0.22f, 0.92f, 1), C4(0.25f, 1.35f, 1.65f, 0.68f), 1);
	}
}

void AMobaArenaMapActor::BuildLanes()
{
	const C4 Bd(0.1f, 0.11f, 0.15f), St(0.14f, 0.16f, 0.21f);
	auto* Cob = RegT(this, TranslucentMaterial, FMobaArenaArt::CreateCobblestoneTexture(128), C4(0.54f, 0.60f, 0.76f, 0.68f), ProceduralTextures, TranslucentMids);
	auto Cy = [&](const C4& C, const V3& P, const V3& S) { AddProp(CylinderMesh, C, P, R0, S); };
	auto Ln = [&](const V3& A, const V3& B, float W)
	{
		const V3 M = (A + B) * 0.5f, D = B - A; const float L = D.Size() * 0.01f; const R3 R(0, FMath::RadiansToDegrees(FMath::Atan2(D.Y, D.X)), 0);
		AddProp(CubeMesh, Bd, M + Z3(2.5f), R, V3(L, W + 1.2f, 0.05f)); AddProp(CubeMesh, St, M + Z3(5.5f), R, V3(L, W, 0.05f));
		if (Cob)
		{
			const int32 Tiles = FMath::Max(1, FMath::RoundToInt(L / 8.0f)); const float StepM = L / Tiles; const V3 Dir = D.GetSafeNormal();
			for (int32 t = 0; t < Tiles; ++t) AddDecalPlane(Cob, A + Dir * ((t + 0.5f) * StepM * 100.f) + Z3(8.6f), R, V3(StepM, W * 0.94f, 1), 1);
		}
	};
	const V3 B1 = Sim(-48, 0, -48), B2 = Sim(48, 0, 48), Tc = Sim(49.5f, 0, -49.5f), Bc = Sim(-49.5f, 0, 49.5f);
	Ln(B1, Sim(-7.5f, 0, -7.5f), 8); Ln(Sim(7.5f, 0, 7.5f), B2, 8); Ln(B1, Tc, 8.2f); Ln(Tc, B2, 8.2f); Ln(B1, Bc, 8.2f); Ln(Bc, B2, 8.2f);
	Cy(St, Tc + Z3(6), V3(10.5f, 10.5f, 0.07f)); Cy(St, Bc + Z3(6), V3(10.5f, 10.5f, 0.07f));
	auto Pl = [&](const V2& Pt, const C4& Tr) { const V3 P = Sim(Pt.X, 0, Pt.Y); Cy(Bd, P + Z3(6.5f), V3(7.2f, 7.2f, 0.1f)); Cy(St, P + Z3(9.5f), V3(5.8f, 5.8f, 0.09f)); Cy(Tr, P + Z3(14.8f), V3(4.4f, 4.4f, 0.05f)); };
	for (const V2& T : { V2(-50, 10), V2(-20, -20), V2(10, -50) }) Pl(T, C4(0.14f, 0.54f, 0.78f));
	for (const V2& T : { V2(-10, 50), V2(20, 20), V2(50, -10) }) Pl(T, C4(0.76f, 0.22f, 0.16f));
}

void AMobaArenaMapActor::BuildBases()
{
	auto* Ring = FMobaArenaArt::CreateHollowRingTexture(256, 0.86f, 0.96f, 0, 0.08f, true); if (Ring) ProceduralTextures.Add(Ring);
	auto Cy = [&](const C4& C, const V3& P, const V3& S) { AddProp(CylinderMesh, C, P, R0, S); };
	auto Sanct = [&](float S, const C4& Dk, const C4& Md, const C4& Tr, const C4& Cr, const C4& Hl)
	{
		const V3 Co = Sim(S * 46, 0, S * 46);
		Cy(Dk, Sim(S * 50, 0, S * 50) + Z3(6), V3(16, 16, 0.12f)); Cy(Dk, Co + Z3(9), V3(17.5f, 17.5f, 0.18f));
		Cy(Md, Co + Z3(17), V3(12.2f, 12.2f, 0.14f)); Cy(Tr, Co + Z3(22), V3(7, 7, 0.07f));
		if (auto* RM = RegT(this, TranslucentMaterial, Ring, Hl, ProceduralTextures, TranslucentMids, false)) AddDecalPlane(RM, Co + Z3(20.5f), R0, V3(14.5f, 14.5f, 1), 1);
		for (int32 i = 0; i < 6; ++i)
		{
			const float A = i * (PI / 3.f) + 0.28f; const V3 P = Co + V3(FMath::Cos(A) * 760, FMath::Sin(A) * 760, 0);
			AddProp(CubeMesh, Dk, P + Z3(35), R3(0, i * 60.f, 0), V3(1.5f, 1.5f, 0.7f));
			AddProp(ConeMesh, Md, P + Z3(195), R0, V3(1.15f, 1.15f, 3.3f), true); SpawnFloatingCrystal(P + Z3(395), Cr, Hl, 0.85f);
		}
	};
	Sanct(-1, C4(0.11f, 0.16f, 0.24f), C4(0.17f, 0.25f, 0.36f), C4(0.14f, 0.68f, 0.9f), C4(0.22f, 0.92f, 1), C4(0.22f, 1.25f, 1.65f, 0.72f));
	Sanct(1, C4(0.18f, 0.09f, 0.12f), C4(0.26f, 0.13f, 0.15f), C4(0.88f, 0.24f, 0.14f), C4(1, 0.36f, 0.16f), C4(1.55f, 0.45f, 0.2f, 0.72f));
}

void AMobaArenaMapActor::BuildJungleAndObelisks()
{
	auto Cn = [&](const C4& C, const V3& P, const V3& S, bool bS = false) { AddProp(ConeMesh, C, P, R0, S, bS); };
	const V2 Cl[] = { {14,-26},{24,-12},{32,-20},{36,-34},{20,-38},{8,-36},{38,-10},{-14,26},{-24,12},{-32,20},{-36,34},{-20,38},{-8,36},{-38,10},{-16,-34},{-34,-16},{-26,-40},{-40,-26},{-10,-24},{-24,-10},{-36,-2},{16,34},{34,16},{26,40},{40,26},{10,24},{24,10},{36,2},{-55,-34},{-34,-55},{-56,-20},{-20,-56},{55,34},{34,55},{56,20},{20,56} };
	const C4 Trk(0.11f, 0.08f, 0.06f), S0(0.03f, 0.08f, 0.09f), S1(0.04f, 0.105f, 0.11f), S2(0.05f, 0.13f, 0.13f);
	for (int32 i = 0; i < UE_ARRAY_COUNT(Cl); ++i)
	{
		const float Cx = Cl[i].X, Cz = Cl[i].Y; if (!IsJungleClear(Cx, Cz)) continue;
		const V3 B = Sim(Cx, 0, Cz); AddProp(SphereMesh, C4(0.11f, 0.13f, 0.17f), B + Z3(52), R3(0, i * 37.f, 0), V3(2.5f, 2, 1.3f));
		for (int32 t = 0; t < 2 + (i % 2); ++t)
		{
			const float A = t * 2.15f + i * 0.85f, D = 2.1f + 0.6f * (t % 2), Tx = Cx + FMath::Cos(A) * D, Tz = Cz + FMath::Sin(A) * D;
			if (!IsJungleClear(Tx, Tz)) continue;
			const V3 Tp = Sim(Tx, 0, Tz); const float S = 0.88f + 0.16f * ((i + t) % 3);
			AddProp(CylinderMesh, Trk, Tp + Z3(65 * S), R0, V3(0.42f, 0.42f, 1.3f) * S);
			Cn(S0, Tp + Z3(175 * S), V3(2.35f, 2.35f, 2.4f) * S, t == 0); Cn(S1, Tp + Z3(275 * S), V3(1.85f, 1.85f, 2.1f) * S); Cn(S2, Tp + Z3(365 * S), V3(1.25f, 1.25f, 1.8f) * S);
		}
		if ((i % 4) == 0) AddProp(ConeMesh, (Cx + Cz < 0) ? C4(0.18f, 0.82f, 1) : C4(0.62f, 0.3f, 1), B + V3(90, -70, 55), R3(12, 20, -10), V3(0.55f, 0.55f, 1.25f));
	}
	const V2 Ob[4] = { {22,-8}, {-8,22}, {-22,8}, {8,-22} };
	for (int32 i = 0; i < 4; ++i)
	{
		const V3 P = Sim(Ob[i].X, 0, Ob[i].Y);
		AddProp(CylinderMesh, C4(0.11f, 0.13f, 0.18f), P + Z3(18), R0, V3(3.4f, 3.4f, 0.36f));
		AddProp(CubeMesh, C4(0.16f, 0.18f, 0.25f), P + Z3(140), R3(0, 45, 0), V3(0.95f, 0.95f, 2.5f));
		SpawnFloatingCrystal(P + Z3(325), (i < 2) ? C4(0.6f, 0.32f, 1) : C4(0.18f, 0.88f, 1), (i < 2) ? C4(0.85f, 0.45f, 1.55f, 0.65f) : C4(0.22f, 1.25f, 1.55f, 0.65f), 0.9f);
	}
}

void AMobaArenaMapActor::BuildFogOfWarPlane()
{
	if (!PlaneMesh || !TranslucentMaterial) return;
	TArray<FColor> InitPx; InitPx.Init(FColor(7, 12, 26, 158), FogN * FogN);
	FogTexture = FMobaArenaArt::CreateBgraTexture(FogN, FogN, InitPx, false, TA_Clamp);
	if (!FogTexture) return;
	FogMid = FMobaArenaArt::CreateTranslucentMid(this, TranslucentMaterial, FogTexture, C4(1, 1, 1, 1));
	if (FogMid) FogPlaneComp = AddDecalPlane(FogMid, Z3(22), R0, V3(132, 132, 1), 2);
}

void AMobaArenaMapActor::UpdateGroundFogOfWar(const TArray<FMobaVisionCircle>& In, bool bAct)
{
	if (!FogTexture || !FogTexture->GetResource()) return;
	if (bHasUploadedFog && bAct == bLastFogMatchActive && (ElapsedTime - LastFogUploadTime) < FogDt) return;
	TArray<FMobaVisionCircle> Cs = (bAct && In.Num() > 0) ? In : TArray<FMobaVisionCircle>({ { 0, 0, 34 }, { -46, -46, 24 }, { 46, 46, 20 } });
	uint8* Src = new uint8[FogN * FogN * 4];
	constexpr float Inv = 1.f / FogN;
	for (int32 Py = 0; Py < FogN; ++Py)
	{
		// Plane UV: V (Py) maps -UE.Y..+UE.Y = +SimX..-SimX; U (Px) maps -UE.X..+UE.X = -SimZ..+SimZ
		const float Sx = -((Py + 0.5f) * Inv - 0.5f) * FogSpanCm * 0.01f;
		for (int32 Px = 0; Px < FogN; ++Px)
		{
			const float Sz = ((Px + 0.5f) * Inv - 0.5f) * FogSpanCm * 0.01f; float MinD = 1e6f;
			for (const auto& C : Cs) { const float Dx = Sx - C.SimX, Dz = Sz - C.SimZ; MinD = FMath::Min(MinD, FMath::Sqrt(Dx * Dx + Dz * Dz) - C.RadiusM); }
			const int32 I = (Py * FogN + Px) * 4;
			Src[I] = 26; Src[I + 1] = 12; Src[I + 2] = 7; Src[I + 3] = static_cast<uint8>(FMath::RoundToInt(FMath::SmoothStep(-2.2f, 1.8f, MinD) * 158.f));
		}
	}
	FogTexture->UpdateTextureRegions(0, 1, new FUpdateTextureRegion2D(0, 0, 0, 0, FogN, FogN), FogN * 4, 4, Src, [](uint8* D, const FUpdateTextureRegion2D* R) { delete[] D; delete R; });
	bHasUploadedFog = true; bLastFogMatchActive = bAct; LastFogUploadTime = ElapsedTime;
}
