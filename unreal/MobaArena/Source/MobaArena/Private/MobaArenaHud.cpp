#include "MobaArenaHud.h"
#include "CanvasItem.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "GameFramework/PlayerController.h"
#include "MobaArenaArt.h"
#include "MobaArenaGameMode.h"
#include "MobaArenaMapActor.h"
#include "MobaArenaPawn.h"
#include "PopgunClientComponent.h"
#include "RenderUtils.h"
#include "UObject/ConstructorHelpers.h"
#include "popgun_coords_math.h"

namespace
{
	constexpr float MinimapSizePx = 236.0f;
	constexpr float MinimapMarginPx = 16.0f;
	constexpr float MinimapHalfExtentM = 60.0f;
	constexpr float MinimapSpanM = 120.0f;

	// Arcane Fantasy palette (Mockups 1 & 2) — sRGB-converted for FCanvas linear-to-gamma encoding
	const FLinearColor ColObsidian = FLinearColor::FromSRGBColor(FColor(14, 21, 38, 240));
	const FLinearColor ColObsidianDeep = FLinearColor::FromSRGBColor(FColor(9, 14, 26, 246));
	const FLinearColor ColBevelHi(0.55f, 0.72f, 0.95f, 0.14f);
	const FLinearColor ColGoldOuter = FLinearColor::FromSRGBColor(FColor(204, 162, 82, 245));
	const FLinearColor ColGoldBright = FLinearColor::FromSRGBColor(FColor(250, 218, 122, 255));
	const FLinearColor ColGoldInner = FLinearColor::FromSRGBColor(FColor(122, 96, 52, 210));
	const FLinearColor ColAzure = FLinearColor::FromSRGBColor(FColor(38, 172, 242, 255));
	const FLinearColor ColCrimson = FLinearColor::FromSRGBColor(FColor(226, 58, 48, 255));
	const FLinearColor ColAzureText = FLinearColor::FromSRGBColor(FColor(156, 234, 255, 255));
	const FLinearColor ColCrimsonText = FLinearColor::FromSRGBColor(FColor(255, 172, 162, 255));
	const FLinearColor ColEmerald = FLinearColor::FromSRGBColor(FColor(34, 168, 92, 255));
	const FLinearColor ColSapphire = FLinearColor::FromSRGBColor(FColor(36, 114, 228, 255));
	const FLinearColor ColTextPrimary = FLinearColor::FromSRGBColor(FColor(244, 248, 255, 255));
	const FLinearColor ColTextMuted = FLinearColor::FromSRGBColor(FColor(168, 186, 214, 255));

	struct FShopItemDesc
	{
		int32 Id;
		const TCHAR* Name;
		int32 Cost;
		const TCHAR* Stats;
		FLinearColor Accent;
	};

	const FShopItemDesc ShopItems[4] = {
		{ 1, TEXT("Windstrider Boots"), 300, TEXT("+1.2 Move Speed"),   FLinearColor(0.28f, 0.90f, 0.82f) },
		{ 2, TEXT("Runic Tome"),        400, TEXT("+18 Attack Damage"), FLinearColor(0.96f, 0.74f, 0.28f) },
		{ 3, TEXT("Vitality Ruby"),     350, TEXT("+180 Max Health"),   FLinearColor(0.98f, 0.34f, 0.30f) },
		{ 4, TEXT("Mana Sapphire"),     300, TEXT("+140 Max Mana"),     FLinearColor(0.24f, 0.74f, 1.0f)  },
	};

	struct FAbilityHudDesc
	{
		const TCHAR* Key;
		const TCHAR* ShortName;
		const TCHAR* FullName;
		int32 ManaCost;
		float MaxCooldown;
		FLinearColor Color;
	};

	const FAbilityHudDesc AbilityHudDescs[4] = {
		{ TEXT("Q"), TEXT("Bolt"),   TEXT("Arcane Bolt"),   45,  4.0f,  FLinearColor(0.22f, 0.84f, 1.0f) },
		{ TEXT("W"), TEXT("Wave"),   TEXT("Shockwave"),     80,  8.0f,  FLinearColor(0.96f, 0.78f, 0.22f) },
		{ TEXT("E"), TEXT("Blink"),  TEXT("Phase Step"),    60,  7.0f,  FLinearColor(0.70f, 0.38f, 1.0f) },
		{ TEXT("R"), TEXT("Meteor"), TEXT("Astral Meteor"), 120, 18.0f, FLinearColor(1.0f,  0.34f, 0.18f) },
	};

	FVector2D SimToMinimapUv(float SimX, float SimZ)
	{
		const float U = FMath::Clamp((SimZ + MinimapHalfExtentM) / MinimapSpanM, 0.0f, 1.0f);
		const float V = FMath::Clamp(1.0f - (SimX + MinimapHalfExtentM) / MinimapSpanM, 0.0f, 1.0f);
		return FVector2D(U, V);
	}

	FString FormatClockMmSs(float Seconds)
	{
		const int32 Total = FMath::Max(0, FMath::FloorToInt(Seconds));
		return FString::Printf(TEXT("%02d:%02d"), Total / 60, Total % 60);
	}

	FCanvasUVTri MakeColoredTri(const FVector2D& A, const FVector2D& B, const FVector2D& C, const FLinearColor& Color)
	{
		FCanvasUVTri Tri;
		Tri.V0_Pos = A;
		Tri.V1_Pos = B;
		Tri.V2_Pos = C;
		Tri.V0_UV = FVector2D::ZeroVector;
		Tri.V1_UV = FVector2D::ZeroVector;
		Tri.V2_UV = FVector2D::ZeroVector;
		Tri.V0_Color = Color;
		Tri.V1_Color = Color;
		Tri.V2_Color = Color;
		return Tri;
	}
}

AMobaArenaHud::AMobaArenaHud()
{
	static ConstructorHelpers::FObjectFinder<UFont> RobotoFinder(TEXT("/Engine/EngineFonts/Roboto.Roboto"));
	if (RobotoFinder.Succeeded())
	{
		HudFont = RobotoFinder.Object;
	}
}

void AMobaArenaHud::EnsureHudResources()
{
	if (bHudResourcesInitialized)
	{
		return;
	}
	bHudResourcesInitialized = true;

	HeroPortraitTex = FMobaArenaArt::CreateHeroPortraitTexture(96);
	AbilityIconTextures.SetNum(4);
	RelicIconTextures.SetNum(4);
	for (int32 i = 0; i < 4; ++i)
	{
		AbilityIconTextures[i] = FMobaArenaArt::CreateAbilityIconTexture(i, 64);
		RelicIconTextures[i] = FMobaArenaArt::CreateRelicIconTexture(i, 64);
	}
	AzureCrystalTex = FMobaArenaArt::CreateCrystalBadgeTexture(true, 64);
	CrimsonCrystalTex = FMobaArenaArt::CreateCrystalBadgeTexture(false, 64);
}

UFont* AMobaArenaHud::GetHudFont() const
{
	if (HudFont)
	{
		return HudFont.Get();
	}
	return GEngine ? GEngine->GetMediumFont() : nullptr;
}

bool AMobaArenaHud::TryMinimapScreenToWorldCm(const FVector2D& ScreenPos, FVector2D& OutUv, FVector& OutWorldCm) const
{
	if (!MinimapRect.bIsValid || !MinimapRect.IsInside(ScreenPos))
	{
		return false;
	}

	const FVector2D Size = MinimapRect.GetSize();
	if (Size.X <= 1.0f || Size.Y <= 1.0f)
	{
		return false;
	}

	const float U = FMath::Clamp((ScreenPos.X - MinimapRect.Min.X) / Size.X, 0.0f, 1.0f);
	const float V = FMath::Clamp((ScreenPos.Y - MinimapRect.Min.Y) / Size.Y, 0.0f, 1.0f);
	OutUv = FVector2D(U, V);

	const float SimZ = U * MinimapSpanM - MinimapHalfExtentM;
	const float SimX = (1.0f - V) * MinimapSpanM - MinimapHalfExtentM;
	OutWorldCm = AMobaArenaMapActor::SimToUeCm(SimX, 0.0f, SimZ);
	return true;
}

bool AMobaArenaHud::TryMinimapScreenToWorldCm(const FVector2D& ScreenPos, FVector& OutWorldCm) const
{
	FVector2D DummyUv;
	return TryMinimapScreenToWorldCm(ScreenPos, DummyUv, OutWorldCm);
}

bool AMobaArenaHud::TryShopScreenToItemId(const FVector2D& ScreenPos, int32& OutItemId) const
{
	for (int32 i = 0; i < 4; ++i)
	{
		if (ShopItemRects[i].bIsValid && ShopItemRects[i].IsInside(ScreenPos))
		{
			OutItemId = ShopItems[i].Id;
			return true;
		}
	}
	return false;
}

bool AMobaArenaHud::TryHitAbilitySlot(const FVector2D& ScreenPos, int32& OutSlotIndex) const
{
	for (int32 i = 0; i < 4; ++i)
	{
		if (AbilitySlotRects[i].bIsValid && AbilitySlotRects[i].IsInside(ScreenPos))
		{
			OutSlotIndex = i;
			return true;
		}
	}
	return false;
}

bool AMobaArenaHud::IsShopToggleHit(const FVector2D& ScreenPos) const
{
	return ShopToggleRect.bIsValid && ShopToggleRect.IsInside(ScreenPos);
}

bool AMobaArenaHud::IsShopCloseHit(const FVector2D& ScreenPos) const
{
	return ShopCloseRect.bIsValid && ShopCloseRect.IsInside(ScreenPos);
}

bool AMobaArenaHud::IsCameraLockPillHit(const FVector2D& ScreenPos) const
{
	return CameraLockPillRect.bIsValid && CameraLockPillRect.IsInside(ScreenPos);
}

bool AMobaArenaHud::IsMenuPillHit(const FVector2D& ScreenPos) const
{
	return MenuPillRect.bIsValid && MenuPillRect.IsInside(ScreenPos);
}

bool AMobaArenaHud::IsPointOverInteractiveHud(const FVector2D& ScreenPos) const
{
	if (ActionBarRect.bIsValid && ActionBarRect.IsInside(ScreenPos)) return true;
	if (MinimapRect.bIsValid && MinimapRect.IsInside(ScreenPos)) return true;
	if (MenuPillRect.bIsValid && MenuPillRect.IsInside(ScreenPos)) return true;
	if (CameraLockPillRect.bIsValid && CameraLockPillRect.IsInside(ScreenPos)) return true;
	if (ShopPanelRect.bIsValid && ShopPanelRect.IsInside(ScreenPos)) return true;
	return false;
}

void AMobaArenaHud::DrawBoxWithBorder(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& Border, float BorderPx)
{
	if (!Canvas)
	{
		return;
	}
	FCanvasTileItem FillTile(FVector2D(X, Y), FVector2D(W, H), Fill);
	FillTile.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(FillTile);

	if (BorderPx > 0.0f && Border.A > 0.0f)
	{
		FCanvasBoxItem Box(FVector2D(X, Y), FVector2D(W, H));
		Box.SetColor(Border);
		Box.LineThickness = BorderPx;
		Canvas->DrawItem(Box);
	}
}

void AMobaArenaHud::DrawOrnatePanel(
	float X, float Y, float W, float H,
	const FLinearColor& Fill, const FLinearColor& OuterGold, const FLinearColor& InnerTrim, float ChamferPx)
{
	if (!Canvas)
	{
		return;
	}

	const float C = FMath::Clamp(ChamferPx, 0.0f, FMath::Min(W, H) * 0.25f);
	const FVector2D V[8] = {
		{ X + C,     Y },
		{ X + W - C, Y },
		{ X + W,     Y + C },
		{ X + W,     Y + H - C },
		{ X + W - C, Y + H },
		{ X + C,     Y + H },
		{ X,         Y + H - C },
		{ X,         Y + C },
	};

	const FVector2D Center(X + W * 0.5f, Y + H * 0.5f);
	TArray<FCanvasUVTri> Tris;
	Tris.Reserve(8);
	for (int32 i = 0; i < 8; ++i)
	{
		Tris.Add(MakeColoredTri(Center, V[i], V[(i + 1) % 8], Fill));
	}
	FCanvasTriangleItem Poly(Tris, GWhiteTexture);
	Poly.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Poly);

	// Subtle top bevel highlight
	FCanvasTileItem Bevel(FVector2D(X + C + 2.0f, Y + 2.0f), FVector2D(FMath::Max(1.0f, W - 2.0f * C - 4.0f), 2.0f), ColBevelHi);
	Bevel.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Bevel);

	// Inner trim rectangle
	if (InnerTrim.A > 0.0f && W > 16.0f && H > 16.0f)
	{
		FCanvasBoxItem InnerBox(FVector2D(X + 4.0f, Y + 4.0f), FVector2D(W - 8.0f, H - 8.0f));
		InnerBox.SetColor(InnerTrim);
		InnerBox.LineThickness = 1.0f;
		Canvas->DrawItem(InnerBox);
	}

	// Outer chamfered gold frame
	for (int32 i = 0; i < 8; ++i)
	{
		FCanvasLineItem Edge(V[i], V[(i + 1) % 8]);
		Edge.SetColor(OuterGold);
		Edge.LineThickness = 1.75f;
		Canvas->DrawItem(Edge);
	}
}

void AMobaArenaHud::DrawTextureQuad(UTexture2D* Tex, float X, float Y, float W, float H, const FLinearColor& Tint)
{
	if (!Canvas || !Tex || !Tex->GetResource())
	{
		return;
	}
	FCanvasTileItem Tile(FVector2D(X, Y), Tex->GetResource(), FVector2D(W, H), Tint);
	Tile.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Tile);
}

void AMobaArenaHud::DrawShadowedText(const FString& Text, float X, float Y, const FLinearColor& Color, float Scale, bool bCenterX)
{
	UFont* Font = GetHudFont();
	if (!Canvas || !Font)
	{
		return;
	}
	FCanvasTextItem Item(FVector2D(X, Y), FText::FromString(Text), Font, Color);
	Item.Scale = FVector2D(Scale, Scale);
	Item.bCentreX = bCenterX;
	Item.EnableShadow(FLinearColor(0.0f, 0.0f, 0.0f, 0.88f), FVector2D(1.25f, 1.25f));
	Canvas->DrawItem(Item);
}

void AMobaArenaHud::DrawFilledCircle(const FVector2D& Center, float Radius, const FLinearColor& Color, int32 Segments)
{
	if (!Canvas || Radius <= 0.5f || Segments < 6)
	{
		return;
	}
	TArray<FCanvasUVTri> Tris;
	Tris.Reserve(Segments);
	const float Step = (2.0f * PI) / static_cast<float>(Segments);
	for (int32 i = 0; i < Segments; ++i)
	{
		const float A0 = Step * static_cast<float>(i);
		const float A1 = Step * static_cast<float>(i + 1);
		const FVector2D P0(Center.X + FMath::Cos(A0) * Radius, Center.Y + FMath::Sin(A0) * Radius);
		const FVector2D P1(Center.X + FMath::Cos(A1) * Radius, Center.Y + FMath::Sin(A1) * Radius);
		Tris.Add(MakeColoredTri(Center, P0, P1, Color));
	}
	FCanvasTriangleItem Circle(Tris, GWhiteTexture);
	Circle.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Circle);
}

void AMobaArenaHud::DrawDiamond(const FVector2D& Center, float HalfW, float HalfH, const FLinearColor& Color)
{
	if (!Canvas)
	{
		return;
	}
	const FVector2D Top(Center.X, Center.Y - HalfH);
	const FVector2D Right(Center.X + HalfW, Center.Y);
	const FVector2D Bottom(Center.X, Center.Y + HalfH);
	const FVector2D Left(Center.X - HalfW, Center.Y);
	TArray<FCanvasUVTri> Tris;
	Tris.Add(MakeColoredTri(Top, Right, Bottom, Color));
	Tris.Add(MakeColoredTri(Top, Bottom, Left, Color));
	FCanvasTriangleItem Item(Tris, GWhiteTexture);
	Item.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Item);
}

void AMobaArenaHud::DrawRadialCooldownOverlay(float X, float Y, float W, float H, float Fraction)
{
	if (!Canvas)
	{
		return;
	}
	const float Clamped = FMath::Clamp(Fraction, 0.0f, 1.0f);
	if (Clamped <= 0.005f)
	{
		return;
	}

	const FLinearColor Shade(0.01f, 0.02f, 0.05f, 0.74f);
	const FVector2D Center(X + W * 0.5f, Y + H * 0.5f);
	const float HalfW = W * 0.5f;
	const float HalfH = H * 0.5f;
	const int32 TotalSlices = 16;
	const float SweepRad = Clamped * 2.0f * PI;
	const int32 ActiveSlices = FMath::Clamp(FMath::CeilToInt(Clamped * static_cast<float>(TotalSlices)), 1, TotalSlices);

	auto ProjectToBoxEdge = [&](float AngleRad) -> FVector2D
	{
		const float Dx = FMath::Sin(AngleRad);
		const float Dy = -FMath::Cos(AngleRad);
		const float Tx = (FMath::Abs(Dx) > 1e-4f) ? (HalfW / FMath::Abs(Dx)) : 1e6f;
		const float Ty = (FMath::Abs(Dy) > 1e-4f) ? (HalfH / FMath::Abs(Dy)) : 1e6f;
		const float T = FMath::Min(Tx, Ty);
		return FVector2D(Center.X + Dx * T, Center.Y + Dy * T);
	};

	TArray<FCanvasUVTri> Tris;
	Tris.Reserve(ActiveSlices);
	for (int32 i = 0; i < ActiveSlices; ++i)
	{
		const float A0 = (SweepRad * static_cast<float>(i)) / static_cast<float>(ActiveSlices);
		const float A1 = (SweepRad * static_cast<float>(i + 1)) / static_cast<float>(ActiveSlices);
		Tris.Add(MakeColoredTri(Center, ProjectToBoxEdge(A0), ProjectToBoxEdge(A1), Shade));
	}

	FCanvasTriangleItem Fan(Tris, GWhiteTexture);
	Fan.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Fan);
}

void AMobaArenaHud::DrawHUD()
{
	Super::DrawHUD();

	if (!Canvas || Canvas->ClipX < 100.0f || Canvas->ClipY < 100.0f)
	{
		return;
	}

	EnsureHudResources();

	const AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	const AMobaArenaPawn* Pawn = GetOwningPlayerController() ? Cast<AMobaArenaPawn>(GetOwningPlayerController()->GetPawn()) : nullptr;
	if (!GM)
	{
		return;
	}

	// Reset transient hit rects every frame
	ShopPanelRect = FBox2D(ForceInit);
	ShopCloseRect = FBox2D(ForceInit);
	for (int32 i = 0; i < 4; ++i)
	{
		ShopItemRects[i] = FBox2D(ForceInit);
	}

	if (!GM->IsConnectedToMatch() && GM->IsMenuOpen())
	{
		return;
	}

	FPopgunMobaHud HudData;
	GM->GetMobaHudData(HudData);
	const FPopgunNetStats NetStats = GM->GetPopgunClient() ? GM->GetPopgunClient()->GetNetStats() : FPopgunNetStats();

	DrawOverheadUnitBars(GM, HudData);
	DrawTopScorebar(GM, Pawn, HudData, NetStats);
	DrawChampionActionBar(GM, Pawn, HudData);
	DrawMinimap(GM, Pawn);
	if (Pawn && Pawn->IsShopOpen() && !GM->IsMenuOpen())
	{
		DrawRelicShop(HudData);
	}
	DrawBanners(GM, HudData);
}

void AMobaArenaHud::DrawTopScorebar(
	const AMobaArenaGameMode* GM,
	const AMobaArenaPawn* Pawn,
	const FPopgunMobaHud& HudData,
	const FPopgunNetStats& NetStats)
{
	// 1. Top-Left Compact Telemetry / Menu Pill (clickable)
	{
		const float Px = 14.0f;
		const float Py = 12.0f;
		const float Pw = 342.0f;
		const float Ph = 28.0f;
		MenuPillRect = FBox2D(FVector2D(Px, Py), FVector2D(Px + Pw, Py + Ph));
		DrawOrnatePanel(Px, Py, Pw, Ph, ColObsidian, ColGoldOuter, ColGoldInner, 6.0f);

		const FLinearColor DotCol = NetStats.bConnected ? ColEmerald : ColCrimson;
		DrawFilledCircle(FVector2D(Px + 14.0f, Py + Ph * 0.5f), 4.0f, DotCol, 12);

		const int32 TickHz = (NetStats.ServerTickHz > 0) ? NetStats.ServerTickHz : 60;
		const FString Telemetry = FString::Printf(
			TEXT("[Esc] Menu  ·  POPGUN %d Hz  ·  RTT %.0f ms  ·  Tick #%lld"),
			TickHz, NetStats.RttMs, NetStats.SnapshotTick
		);
		DrawShadowedText(Telemetry, Px + 24.0f, Py + 7.0f, ColTextPrimary, 0.72f, false);
	}

	// 2. Top-Right Camera Mode Pill (clickable)
	{
		const float Pw = 224.0f;
		const float Ph = 28.0f;
		const float Px = Canvas->ClipX - Pw - 14.0f;
		const float Py = 12.0f;
		CameraLockPillRect = FBox2D(FVector2D(Px, Py), FVector2D(Px + Pw, Py + Ph));

		const bool bCentering = Pawn && Pawn->IsSpaceCentering();
		const bool bLocked = Pawn && Pawn->IsCameraLocked();
		FString CamLabel;
		FLinearColor LabelCol = FLinearColor(0.58f, 0.86f, 0.96f, 1.0f);
		FLinearColor FrameCol = ColGoldOuter;

		if (bCentering)
		{
			CamLabel = TEXT("[Space] Centering");
			LabelCol = ColGoldBright;
			FrameCol = ColGoldBright;
		}
		else if (bLocked)
		{
			CamLabel = TEXT("[Y] Cam: LOCKED");
			LabelCol = ColGoldBright;
		}
		else
		{
			CamLabel = TEXT("[Y] Cam: FREE  ·  Edge / MMB");
		}

		DrawOrnatePanel(Px, Py, Pw, Ph, ColObsidian, FrameCol, ColGoldInner, 6.0f);
		DrawShadowedText(CamLabel, Px + Pw * 0.5f, Py + 7.0f, LabelCol, 0.74f, true);
	}

	// 3. Top-Center Ornate Winged Scorebar (faithful to Mockup 1)
	const float W = 576.0f;
	const float H = 56.0f;
	const float X = (Canvas->ClipX - W) * 0.5f;
	const float Y = 10.0f;
	const float CenterX = X + W * 0.5f;

	// Left Azure wing & Right Crimson wing tinted backdrops
	DrawOrnatePanel(X, Y, W, H, ColObsidian, ColGoldOuter, ColGoldInner, 14.0f);
	DrawBoxWithBorder(X + 12.0f, Y + 4.0f, 212.0f, H - 8.0f, FLinearColor::FromSRGBColor(FColor(14, 48, 86, 138)), FLinearColor::Transparent, 0.0f);
	DrawBoxWithBorder(X + W - 224.0f, Y + 4.0f, 212.0f, H - 8.0f, FLinearColor::FromSRGBColor(FColor(86, 20, 24, 138)), FLinearColor::Transparent, 0.0f);

	// Center clock crest
	const float CrestW = 136.0f;
	const float CrestH = 66.0f;
	DrawOrnatePanel(CenterX - CrestW * 0.5f, Y - 2.0f, CrestW, CrestH, ColObsidianDeep, ColGoldOuter, ColGoldInner, 12.0f);
	DrawDiamond(FVector2D(CenterX, Y + CrestH - 2.0f), 6.0f, 5.0f, ColGoldBright);

	// Left wing: Azure Crystal + AZURE SANCTUM + Core HP bar + Kills
	DrawTextureQuad(AzureCrystalTex.Get(), X + 18.0f, Y + 12.0f, 32.0f, 32.0f);
	DrawShadowedText(TEXT("AZURE SANCTUM"), X + 56.0f, Y + 10.0f, ColAzureText, 0.78f, false);
	const float CoreBarW = 104.0f;
	const float CoreBarH = 7.0f;
	const float AzurePct = FMath::Clamp(static_cast<float>(HudData.Team1CoreHpPct) * 0.01f, 0.0f, 1.0f);
	DrawBoxWithBorder(X + 56.0f, Y + 28.0f, CoreBarW, CoreBarH, FLinearColor(0.02f, 0.04f, 0.08f, 0.90f), ColGoldInner, 1.0f);
	DrawRect(ColAzure, X + 57.0f, Y + 29.0f, (CoreBarW - 2.0f) * AzurePct, CoreBarH - 2.0f);
	DrawShadowedText(FString::Printf(TEXT("Core %d%%"), HudData.Team1CoreHpPct), X + 56.0f, Y + 37.0f, ColTextMuted, 0.65f, false);
	DrawShadowedText(FString::FromInt(HudData.Team1Kills), X + 196.0f, Y + 12.0f, ColAzureText, 1.55f, true);

	// Center crest: Match Clock + Wave sub-pill
	DrawShadowedText(FormatClockMmSs(GM->GetMatchElapsedSeconds()), CenterX, Y + 9.0f, ColGoldBright, 1.32f, true);
	const FString WaveText = FString::Printf(TEXT("WAVE #%d  ·  %ds"), FMath::Max(1, HudData.WaveNumber), FMath::Max(0, FMath::CeilToInt(HudData.WaveTimerSecs)));
	DrawShadowedText(WaveText, CenterX, Y + 39.0f, ColTextMuted, 0.70f, true);

	// Right wing: Kills + CRIMSON PACT + Core HP bar + Crimson Crystal
	DrawShadowedText(FString::FromInt(HudData.Team2Kills), X + W - 196.0f, Y + 12.0f, ColCrimsonText, 1.55f, true);
	DrawTextureQuad(CrimsonCrystalTex.Get(), X + W - 50.0f, Y + 12.0f, 32.0f, 32.0f);
	DrawShadowedText(TEXT("CRIMSON PACT"), X + W - 160.0f, Y + 10.0f, ColCrimsonText, 0.78f, false);
	const float CrimsonPct = FMath::Clamp(static_cast<float>(HudData.Team2CoreHpPct) * 0.01f, 0.0f, 1.0f);
	DrawBoxWithBorder(X + W - 160.0f, Y + 28.0f, CoreBarW, CoreBarH, FLinearColor(0.02f, 0.04f, 0.08f, 0.90f), ColGoldInner, 1.0f);
	DrawRect(ColCrimson, X + W - 159.0f, Y + 29.0f, (CoreBarW - 2.0f) * CrimsonPct, CoreBarH - 2.0f);
	DrawShadowedText(FString::Printf(TEXT("Core %d%%"), HudData.Team2CoreHpPct), X + W - 160.0f, Y + 37.0f, ColTextMuted, 0.65f, false);
}

void AMobaArenaHud::DrawOverheadUnitBars(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData)
{
	const float TimeSec = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
	const TArray<FPopgunEntity>& Entities = GM->GetLatestEntities();
	const int32 LocalTeam = (HudData.LocalTeam != 0) ? HudData.LocalTeam : 1;
	const AMobaArenaPawn* Pawn = GetOwningPlayerController() ? Cast<AMobaArenaPawn>(GetOwningPlayerController()->GetPawn()) : nullptr;
	const float ArmCm = Pawn ? Pawn->GetArmLengthCm() : 3000.0f;
	const float BarZoomScale = FMath::Clamp(FMath::Sqrt(3000.0f / FMath::Max(1300.0f, ArmCm)), 0.56f, 1.15f);

	for (const FPopgunEntity& E : Entities)
	{
		if (!E.bAlive || E.Hp <= 0.0f || !GM->IsEntityVisibleInFog(E.Id))
		{
			continue;
		}

		const EPopgunMobaUnitKind Kind = UPopgunClientComponent::UnpackMobaUnitKind(E.Character);
		const int32 Level = FMath::Max(1, UPopgunClientComponent::UnpackMobaUnitLevel(E.Character));

		float HeadZ = 235.0f;
		float BarW = 108.0f;
		float BarH = 11.0f;
		float MaxHp = 600.0f;
		float TickStepHp = 100.0f;

		if (Kind == EPopgunMobaUnitKind::Hero)
		{
			HeadZ = 235.0f;
			BarW = 108.0f;
			BarH = 11.0f;
			MaxHp = (E.bIsOwn && HudData.MaxHp > 1.0f) ? HudData.MaxHp : (600.0f + static_cast<float>(Level - 1) * 90.0f);
			TickStepHp = 100.0f;
		}
		else if (Kind == EPopgunMobaUnitKind::Minion)
		{
			HeadZ = 155.0f;
			BarW = 48.0f;
			BarH = 5.0f;
			MaxHp = (E.Shield > 1.0f) ? E.Shield : 260.0f;
			TickStepHp = 0.0f;
		}
		else if (Kind == EPopgunMobaUnitKind::Tower)
		{
			HeadZ = 500.0f;
			BarW = 128.0f;
			BarH = 12.0f;
			MaxHp = (E.Shield > 1.0f) ? E.Shield : 1800.0f;
			TickStepHp = 250.0f;
		}
		else if (Kind == EPopgunMobaUnitKind::Core)
		{
			HeadZ = 460.0f;
			BarW = 140.0f;
			BarH = 13.0f;
			MaxHp = (E.Shield > 1.0f) ? E.Shield : 3000.0f;
			TickStepHp = 250.0f;
		}

		BarW *= BarZoomScale;
		BarH = FMath::Max(4.0f, BarH * BarZoomScale);

		const FVector ScreenPos = Canvas->Project(E.PositionCm + FVector(0.0f, 0.0f, HeadZ));
		if (ScreenPos.Z <= 0.0f || ScreenPos.X < -80.0f || ScreenPos.X > Canvas->ClipX + 80.0f || ScreenPos.Y < -50.0f || ScreenPos.Y > Canvas->ClipY + 50.0f)
		{
			continue;
		}

		const float HpFrac = FMath::Clamp(E.Hp / FMath::Max(1.0f, MaxHp), 0.0f, 1.0f);
		const float Bx = ScreenPos.X - BarW * 0.5f;
		const float By = ScreenPos.Y;

		FLinearColor FillColor = (E.Team == LocalTeam) ? ColAzure : ColCrimson;
		if (E.bIsOwn)
		{
			FillColor = ColEmerald;
		}

		const bool bIsStructure = (Kind == EPopgunMobaUnitKind::Tower || Kind == EPopgunMobaUnitKind::Core);
		const FLinearColor FrameCol = bIsStructure ? ColGoldOuter : FLinearColor(0.03f, 0.05f, 0.10f, 0.92f);

		DrawBoxWithBorder(Bx - 1.5f, By - 1.5f, BarW + 3.0f, BarH + 3.0f, FLinearColor(0.02f, 0.03f, 0.06f, 0.88f), FrameCol, bIsStructure ? 1.5f : 1.0f);
		DrawRect(FillColor, Bx, By, BarW * HpFrac, BarH);

		// Segmented HP tick dividers (100-HP for heroes, 250-HP for structures)
		if (TickStepHp > 0.0f && MaxHp > TickStepHp)
		{
			const int32 NumTicks = FMath::Min(24, FMath::FloorToInt(MaxHp / TickStepHp));
			for (int32 T = 1; T <= NumTicks; ++T)
			{
				const float Frac = (static_cast<float>(T) * TickStepHp) / MaxHp;
				if (Frac >= 0.98f) break;
				const float Tx = Bx + BarW * Frac;
				const bool bMajor = (T % 5 == 0);
				DrawRect(FLinearColor(0.01f, 0.02f, 0.04f, bMajor ? 0.90f : 0.65f), Tx, By, bMajor ? 1.6f : 1.0f, BarH);
			}
		}

		if (Kind == EPopgunMobaUnitKind::Hero)
		{
			// Mana strip underneath
			const float MaxMp = (E.bIsOwn && HudData.MaxMana > 1.0f) ? HudData.MaxMana : 350.0f;
			const float MpFrac = FMath::Clamp(E.Shield / FMath::Max(1.0f, MaxMp), 0.0f, 1.0f);
			DrawBoxWithBorder(Bx - 1.5f, By + BarH + 1.5f, BarW + 3.0f, 6.0f, FLinearColor(0.02f, 0.03f, 0.06f, 0.88f), FLinearColor(0.08f, 0.14f, 0.24f, 0.85f), 1.0f);
			DrawRect(ColSapphire, Bx, By + BarH + 2.5f, BarW * MpFrac, 4.0f);

			// Ornate diamond level badge on the left
			const FVector2D LvCenter(Bx - 13.0f, By + BarH * 0.5f + 2.0f);
			DrawDiamond(LvCenter, 12.0f, 12.0f, ColGoldOuter);
			DrawDiamond(LvCenter, 10.0f, 10.0f, ColObsidianDeep);
			DrawShadowedText(FString::FromInt(Level), LvCenter.X, LvCenter.Y - 7.5f, ColGoldBright, 0.72f, true);

			// Champion label above bar
			const FString HeroLabel = E.bIsOwn
				? TEXT("Archmage (You)")
				: (E.bIsBot ? FString::Printf(TEXT("Bot_%lld"), E.Id % 100) : (E.Team == LocalTeam ? TEXT("Ally Hero") : TEXT("Enemy Hero")));
			DrawShadowedText(HeroLabel, ScreenPos.X, By - 17.0f, E.bIsOwn ? ColTextPrimary : (E.Team == LocalTeam ? ColAzure : FLinearColor(1.0f, 0.72f, 0.68f)), 0.74f, true);

			// Status badges above champion label
			const int32 Flags = E.bIsOwn ? (E.Weapon | HudData.StatusFlags) : E.Weapon;
			float BadgeY = By - 37.0f;
			if ((Flags & 8) != 0)
			{
				const float Pulse = 0.65f + 0.35f * FMath::Sin(TimeSec * 9.0f);
				const FLinearColor AggroCol(1.0f, 0.22f, 0.16f, Pulse);
				DrawBoxWithBorder(ScreenPos.X - 58.0f, BadgeY, 116.0f, 18.0f, FLinearColor(0.24f, 0.03f, 0.04f, 0.92f), AggroCol, 1.5f);
				DrawDiamond(FVector2D(ScreenPos.X - 48.0f, BadgeY + 9.0f), 4.5f, 5.0f, AggroCol);
				DrawShadowedText(TEXT("! TOWER AGGRO"), ScreenPos.X + 4.0f, BadgeY + 2.0f, FLinearColor(1.0f, 0.85f, 0.78f), 0.68f, true);
				BadgeY -= 21.0f;
			}
			if ((Flags & 1) != 0)
			{
				DrawBoxWithBorder(ScreenPos.X - 38.0f, BadgeY, 76.0f, 17.0f, FLinearColor(0.20f, 0.14f, 0.03f, 0.92f), ColGoldBright, 1.2f);
				DrawShadowedText(TEXT("STUNNED"), ScreenPos.X, BadgeY + 2.0f, ColGoldBright, 0.68f, true);
			}
			else if ((Flags & 2) != 0)
			{
				DrawBoxWithBorder(ScreenPos.X - 34.0f, BadgeY, 68.0f, 17.0f, FLinearColor(0.04f, 0.14f, 0.22f, 0.92f), ColAzure, 1.2f);
				DrawShadowedText(TEXT("SLOWED"), ScreenPos.X, BadgeY + 2.0f, FLinearColor(0.70f, 0.94f, 1.0f), 0.68f, true);
			}
		}
		else if (bIsStructure)
		{
			DrawDiamond(FVector2D(Bx - 10.0f, By + BarH * 0.5f), 7.0f, 7.0f, ColGoldOuter);
			DrawDiamond(FVector2D(Bx - 10.0f, By + BarH * 0.5f), 4.5f, 4.5f, FillColor);
			const FString StructTitle = (Kind == EPopgunMobaUnitKind::Core)
				? (E.Team == 1 ? TEXT("Azure Sanctum Core") : TEXT("Crimson Pact Core"))
				: (E.Team == 1 ? TEXT("Azure Runic Tower") : TEXT("Crimson Runic Tower"));
			DrawShadowedText(StructTitle, ScreenPos.X, By - 18.0f, ColTextPrimary, 0.74f, true);
			DrawShadowedText(FString::Printf(TEXT("%.0f / %.0f"), E.Hp, MaxHp), ScreenPos.X, By - 0.5f, ColTextPrimary, 0.66f, true);
		}
	}
}

void AMobaArenaHud::DrawChampionActionBar(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn, const FPopgunMobaHud& HudData)
{
	const float BarW = 684.0f;
	const float BarH = 128.0f;
	const float X = (Canvas->ClipX - BarW) * 0.5f;
	const float Y = Canvas->ClipY - BarH - 12.0f;
	ActionBarRect = FBox2D(FVector2D(X, Y), FVector2D(X + BarW, Y + BarH));

	const int32 ArmedSlot = Pawn ? Pawn->GetArmedAbilitySlot() : INDEX_NONE;
	const bool bAttackMoveArmed = Pawn && Pawn->IsAttackMoveArmed();

	// Floating targeting / attack-move hint pill above action bar
	if (ArmedSlot >= 0 && ArmedSlot < 4)
	{
		const float HintW = 340.0f;
		const float HintH = 26.0f;
		const float Hx = (Canvas->ClipX - HintW) * 0.5f;
		const float Hy = Y - HintH - 8.0f;
		DrawOrnatePanel(Hx, Hy, HintW, HintH, ColObsidianDeep, AbilityHudDescs[ArmedSlot].Color, ColGoldInner, 6.0f);
		const FString Hint = FString::Printf(TEXT("[%s] %s  ·  Click / Release to Cast  ·  RMB / Esc Cancel"),
			AbilityHudDescs[ArmedSlot].Key, AbilityHudDescs[ArmedSlot].FullName);
		DrawShadowedText(Hint, Hx + HintW * 0.5f, Hy + 6.0f, ColGoldBright, 0.72f, true);
	}
	else if (bAttackMoveArmed)
	{
		const float HintW = 310.0f;
		const float HintH = 26.0f;
		const float Hx = (Canvas->ClipX - HintW) * 0.5f;
		const float Hy = Y - HintH - 8.0f;
		DrawOrnatePanel(Hx, Hy, HintW, HintH, ColObsidianDeep, ColCrimson, ColGoldInner, 6.0f);
		DrawShadowedText(TEXT("[A] Attack-Move  ·  LMB Target  ·  RMB / Esc Cancel"), Hx + HintW * 0.5f, Hy + 6.0f, FLinearColor(1.0f, 0.72f, 0.62f), 0.72f, true);
	}

	DrawOrnatePanel(X, Y, BarW, BarH, ColObsidian, ColGoldOuter, ColGoldInner, 14.0f);
	DrawDiamond(FVector2D(X + BarW * 0.5f, Y), 6.0f, 5.0f, ColGoldBright);

	// Local Hero HP & Mana
	FPopgunEntity LocalEnt;
	const bool bHasLocal = GM->GetPopgunClient() && GM->GetPopgunClient()->TryGetLocalEntity(LocalEnt);
	const float CurHp = bHasLocal ? FMath::Max(0.0f, LocalEnt.Hp) : 0.0f;
	const float CurMp = bHasLocal ? FMath::Max(0.0f, LocalEnt.Shield) : 0.0f;
	const float MaxHp = FMath::Max(1.0f, HudData.MaxHp > 1.0f ? HudData.MaxHp : 600.0f);
	const float MaxMp = FMath::Max(1.0f, HudData.MaxMana > 1.0f ? HudData.MaxMana : 300.0f);

	// LEFT: Champion Portrait (78x78) + Level diamond + XP strip + ATK/SPD stats
	const float PortX = X + 18.0f;
	const float PortY = Y + 14.0f;
	const float PortSize = 78.0f;
	const bool bDead = HudData.RespawnTimerSecs > 0.05f;
	const FLinearColor PortTint = bDead ? FLinearColor(0.42f, 0.30f, 0.32f, 1.0f) : FLinearColor::White;
	DrawBoxWithBorder(PortX - 2.0f, PortY - 2.0f, PortSize + 4.0f, PortSize + 4.0f, ColObsidianDeep, ColGoldOuter, 2.0f);
	DrawTextureQuad(HeroPortraitTex.Get(), PortX, PortY, PortSize, PortSize, PortTint);

	if (bDead)
	{
		DrawRect(FLinearColor(0.06f, 0.02f, 0.03f, 0.55f), PortX, PortY, PortSize, PortSize);
		DrawShadowedText(TEXT("RESPAWN"), PortX + PortSize * 0.5f, PortY + 22.0f, FLinearColor(1.0f, 0.52f, 0.45f), 0.72f, true);
		DrawShadowedText(FString::Printf(TEXT("%ds"), FMath::CeilToInt(HudData.RespawnTimerSecs)), PortX + PortSize * 0.5f, PortY + 40.0f, ColGoldBright, 1.10f, true);
	}

	// Level badge at bottom-left corner of portrait
	const FVector2D LvPos(PortX + 10.0f, PortY + PortSize - 6.0f);
	DrawDiamond(LvPos, 15.0f, 15.0f, ColGoldOuter);
	DrawDiamond(LvPos, 12.5f, 12.5f, ColObsidianDeep);
	DrawShadowedText(FString::Printf(TEXT("%d"), FMath::Max(1, HudData.Level)), LvPos.X, LvPos.Y - 8.5f, ColGoldBright, 0.80f, true);

	// Subtle XP progress bar under portrait
	const float XpFrac = FMath::Clamp(static_cast<float>(HudData.Xp % 300) / 300.0f, 0.0f, 1.0f);
	DrawRect(FLinearColor(0.04f, 0.06f, 0.12f, 0.95f), PortX, PortY + PortSize + 5.0f, PortSize, 4.0f);
	DrawRect(FLinearColor(0.68f, 0.42f, 0.98f, 0.95f), PortX, PortY + PortSize + 5.0f, PortSize * XpFrac, 4.0f);

	const float MoveSpd = (HudData.MoveSpeed > 0.1f) ? HudData.MoveSpeed : 5.5f;
	const int32 AtkVal = (HudData.AttackDamage > 0) ? HudData.AttackDamage : 55;
	DrawShadowedText(FString::Printf(TEXT("ATK %d  ·  SPD %.1f"), AtkVal, MoveSpd), PortX + PortSize * 0.5f, PortY + PortSize + 13.0f, ColTextMuted, 0.66f, true);

	// CENTER: Q / W / E / R Ability Cards (58x58) + Emerald HP & Sapphire Mana Bars
	const float Cooldowns[4] = { HudData.CooldownQ, HudData.CooldownW, HudData.CooldownE, HudData.CooldownR };
	const float CenterStartX = X + 114.0f;
	const float SlotSize = 58.0f;
	const float SlotStep = 86.0f;
	const float SlotY = Y + 11.0f;

	for (int32 i = 0; i < 4; ++i)
	{
		const float Sx = CenterStartX + static_cast<float>(i) * SlotStep;
		AbilitySlotRects[i] = FBox2D(FVector2D(Sx, SlotY), FVector2D(Sx + SlotSize, SlotY + SlotSize));

		const bool bOnCd = Cooldowns[i] > 0.05f;
		const bool bNoMana = !bOnCd && CurMp < static_cast<float>(AbilityHudDescs[i].ManaCost);
		const bool bArmed = (ArmedSlot == i);

		if (bArmed)
		{
			DrawBoxWithBorder(Sx - 3.0f, SlotY - 3.0f, SlotSize + 6.0f, SlotSize + 6.0f, FLinearColor(0.18f, 0.78f, 1.0f, 0.22f), ColGoldBright, 2.5f);
		}

		const FLinearColor BorderCol = bArmed ? ColGoldBright : (bOnCd ? FLinearColor(0.28f, 0.30f, 0.36f, 0.90f) : ColGoldOuter);
		const FLinearColor IconTint = bOnCd
			? FLinearColor(0.45f, 0.48f, 0.55f, 1.0f)
			: (bNoMana ? FLinearColor(0.35f, 0.52f, 0.92f, 1.0f) : FLinearColor::White);

		DrawBoxWithBorder(Sx - 1.5f, SlotY - 1.5f, SlotSize + 3.0f, SlotSize + 3.0f, ColObsidianDeep, BorderCol, 1.5f);
		if (AbilityIconTextures.IsValidIndex(i))
		{
			DrawTextureQuad(AbilityIconTextures[i].Get(), Sx, SlotY, SlotSize, SlotSize, IconTint);
		}

		if (bOnCd)
		{
			const float CdFrac = FMath::Clamp(Cooldowns[i] / FMath::Max(0.1f, AbilityHudDescs[i].MaxCooldown), 0.0f, 1.0f);
			DrawRadialCooldownOverlay(Sx, SlotY, SlotSize, SlotSize, CdFrac);
			const FString CdStr = (Cooldowns[i] < 10.0f)
				? FString::Printf(TEXT("%.1f"), Cooldowns[i])
				: FString::Printf(TEXT("%d"), FMath::CeilToInt(Cooldowns[i]));
			DrawShadowedText(CdStr, Sx + SlotSize * 0.5f, SlotY + 19.0f, ColTextPrimary, 1.05f, true);
		}
		else if (bNoMana)
		{
			DrawRect(FLinearColor(0.06f, 0.16f, 0.42f, 0.42f), Sx, SlotY, SlotSize, SlotSize);
		}

		// Top-left keycap badge
		DrawBoxWithBorder(Sx + 2.0f, SlotY + 2.0f, 17.0f, 16.0f, FLinearColor(0.02f, 0.04f, 0.08f, 0.90f), ColGoldOuter, 1.0f);
		DrawShadowedText(AbilityHudDescs[i].Key, Sx + 10.5f, SlotY + 3.0f, ColTextPrimary, 0.68f, true);

		// Bottom-right mana cost
		DrawShadowedText(FString::FromInt(AbilityHudDescs[i].ManaCost), Sx + SlotSize - 11.0f, SlotY + SlotSize - 15.0f, FLinearColor(0.45f, 0.85f, 1.0f), 0.64f, true);

		// Short name below card
		DrawShadowedText(bArmed ? TEXT("CASTING") : AbilityHudDescs[i].ShortName, Sx + SlotSize * 0.5f, SlotY + SlotSize + 3.0f, bArmed ? ColGoldBright : ColTextMuted, 0.66f, true);
	}

	// Wide HP & Mana Bars beneath the 4 ability cards
	const float MeterX = CenterStartX;
	const float MeterW = 316.0f;
	const float HpY = Y + 86.0f;
	const float MpY = Y + 106.0f;

	DrawBoxWithBorder(MeterX, HpY, MeterW, 16.0f, FLinearColor(0.03f, 0.06f, 0.08f, 0.95f), ColGoldInner, 1.0f);
	DrawRect(ColEmerald, MeterX + 1.0f, HpY + 1.0f, (MeterW - 2.0f) * FMath::Clamp(CurHp / MaxHp, 0.0f, 1.0f), 14.0f);
	DrawShadowedText(TEXT("HP"), MeterX + 6.0f, HpY + 1.5f, ColTextPrimary, 0.66f, false);
	DrawShadowedText(FString::Printf(TEXT("%.0f / %.0f"), CurHp, MaxHp), MeterX + MeterW * 0.5f, HpY + 1.0f, ColTextPrimary, 0.74f, true);
	DrawShadowedText(TEXT("+4.5/s"), MeterX + MeterW - 22.0f, HpY + 1.5f, FLinearColor(0.76f, 0.98f, 0.82f), 0.64f, true);

	DrawBoxWithBorder(MeterX, MpY, MeterW, 15.0f, FLinearColor(0.03f, 0.05f, 0.10f, 0.95f), ColGoldInner, 1.0f);
	DrawRect(ColSapphire, MeterX + 1.0f, MpY + 1.0f, (MeterW - 2.0f) * FMath::Clamp(CurMp / MaxMp, 0.0f, 1.0f), 13.0f);
	DrawShadowedText(TEXT("MP"), MeterX + 6.0f, MpY + 1.0f, ColTextPrimary, 0.66f, false);
	DrawShadowedText(FString::Printf(TEXT("%.0f / %.0f"), CurMp, MaxMp), MeterX + MeterW * 0.5f, MpY + 0.5f, ColTextPrimary, 0.72f, true);
	DrawShadowedText(TEXT("+6.0/s"), MeterX + MeterW - 22.0f, MpY + 1.0f, FLinearColor(0.72f, 0.88f, 1.0f), 0.64f, true);

	// RIGHT: 2x3 Relic Inventory Grid (34x34 slots) + Gold [B] SHOP button
	const float InvX = X + 452.0f;
	const float InvY = Y + 12.0f;
	const float InvSize = 34.0f;
	const float InvGap = 6.0f;

	for (int32 i = 0; i < 6; ++i)
	{
		const float Rx = InvX + static_cast<float>(i % 3) * (InvSize + InvGap);
		const float Ry = InvY + static_cast<float>(i / 3) * (InvSize + InvGap);
		const int32 OwnedId = HudData.Items.IsValidIndex(i) ? HudData.Items[i] : 0;
		const bool bOwned = OwnedId >= 1 && OwnedId <= 4;

		DrawBoxWithBorder(Rx, Ry, InvSize, InvSize, FLinearColor(0.03f, 0.05f, 0.10f, 0.95f), bOwned ? ColGoldOuter : ColGoldInner, bOwned ? 1.5f : 1.0f);
		if (bOwned && RelicIconTextures.IsValidIndex(OwnedId - 1))
		{
			DrawTextureQuad(RelicIconTextures[OwnedId - 1].Get(), Rx + 2.0f, Ry + 2.0f, InvSize - 4.0f, InvSize - 4.0f);
		}
		else
		{
			DrawDiamond(FVector2D(Rx + InvSize * 0.5f, Ry + InvSize * 0.5f), 6.0f, 8.0f, FLinearColor(0.32f, 0.36f, 0.46f, 0.35f));
		}
	}

	// Prominent Gold [B] SHOP · XXXg Button
	const float ShopBtnX = InvX;
	const float ShopBtnY = Y + 92.0f;
	const float ShopBtnW = 212.0f;
	const float ShopBtnH = 27.0f;
	ShopToggleRect = FBox2D(FVector2D(ShopBtnX, ShopBtnY), FVector2D(ShopBtnX + ShopBtnW, ShopBtnY + ShopBtnH));

	const bool bShopHighlight = (Pawn && Pawn->IsShopOpen()) || HudData.Gold >= 300;
	const FLinearColor BtnFill = bShopHighlight ? FLinearColor(0.76f, 0.56f, 0.18f, 0.96f) : FLinearColor(0.18f, 0.14f, 0.07f, 0.95f);
	const FLinearColor BtnBorder = bShopHighlight ? ColGoldBright : ColGoldOuter;
	const FLinearColor BtnText = bShopHighlight ? FLinearColor(0.05f, 0.04f, 0.02f, 1.0f) : ColGoldBright;

	DrawBoxWithBorder(ShopBtnX, ShopBtnY, ShopBtnW, ShopBtnH, BtnFill, BtnBorder, 1.6f);
	DrawShadowedText(FString::Printf(TEXT("[B] SHOP  ·  %dg"), HudData.Gold), ShopBtnX + ShopBtnW * 0.5f, ShopBtnY + 6.0f, BtnText, 0.78f, true);
}

void AMobaArenaHud::DrawMinimap(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn)
{
	const float Mx = Canvas->ClipX - MinimapSizePx - MinimapMarginPx;
	const float My = Canvas->ClipY - MinimapSizePx - MinimapMarginPx;
	MinimapRect = FBox2D(FVector2D(Mx, My), FVector2D(Mx + MinimapSizePx, My + MinimapSizePx));

	// Nocturnal terrain base + double-gold frame
	DrawBoxWithBorder(Mx - 3.0f, My - 3.0f, MinimapSizePx + 6.0f, MinimapSizePx + 6.0f, ColObsidianDeep, ColGoldOuter, 2.0f);
	DrawBoxWithBorder(Mx, My, MinimapSizePx, MinimapSizePx, FLinearColor(0.045f, 0.078f, 0.125f, 0.96f), ColGoldInner, 1.0f);

	auto UvToPx = [&](float SimX, float SimZ) -> FVector2D
	{
		const FVector2D Uv = SimToMinimapUv(SimX, SimZ);
		return FVector2D(Mx + Uv.X * MinimapSizePx, My + Uv.Y * MinimapSizePx);
	};

	// Diagonal River: Top-Left (+54, -54) to Bottom-Right (-54, +54)
	const FVector2D RiverA = UvToPx(54.0f, -54.0f);
	const FVector2D RiverB = UvToPx(-54.0f, 54.0f);
	DrawLine(RiverA.X, RiverA.Y, RiverB.X, RiverB.Y, FLinearColor(0.08f, 0.42f, 0.56f, 0.85f), 10.0f);

	// 3 Stone Lanes: Top, Mid, Bot
	const FLinearColor LaneCol(0.24f, 0.28f, 0.34f, 0.88f);
	const FVector2D PBase1 = UvToPx(-50.0f, -50.0f);
	const FVector2D PTop = UvToPx(50.0f, -50.0f);
	const FVector2D PBot = UvToPx(-50.0f, 50.0f);
	const FVector2D PBase2 = UvToPx(50.0f, 50.0f);
	DrawLine(PBase1.X, PBase1.Y, PBase2.X, PBase2.Y, LaneCol, 5.5f);
	DrawLine(PBase1.X, PBase1.Y, PTop.X, PTop.Y, LaneCol, 5.0f);
	DrawLine(PTop.X, PTop.Y, PBase2.X, PBase2.Y, LaneCol, 5.0f);
	DrawLine(PBase1.X, PBase1.Y, PBot.X, PBot.Y, LaneCol, 5.0f);
	DrawLine(PBot.X, PBot.Y, PBase2.X, PBase2.Y, LaneCol, 5.0f);

	// Center bridge diamond
	DrawDiamond(UvToPx(0.0f, 0.0f), 8.0f, 8.0f, FLinearColor(0.32f, 0.38f, 0.46f, 0.90f));

	// Translucent Fog-of-War shroud + soft lit vision circles around allied sources
	DrawRect(FLinearColor(0.01f, 0.02f, 0.05f, 0.44f), Mx + 1.0f, My + 1.0f, MinimapSizePx - 2.0f, MinimapSizePx - 2.0f);
	const float PxPerMeter = MinimapSizePx / MinimapSpanM;
	for (const FVector& Src : GM->GetFriendlyVisionSources())
	{
		const FVector2D Center = UvToPx(Src.X, Src.Y);
		const float RadPx = FMath::Clamp(Src.Z * PxPerMeter, 8.0f, 46.0f);
		DrawFilledCircle(Center, RadPx, FLinearColor(0.20f, 0.52f, 0.68f, 0.16f), 18);
		DrawFilledCircle(Center, RadPx * 0.65f, FLinearColor(0.28f, 0.66f, 0.80f, 0.12f), 16);
	}

	// Base sanctuary glows
	DrawFilledCircle(PBase1, 10.0f, FLinearColor(0.18f, 0.72f, 1.0f, 0.40f), 16);
	DrawFilledCircle(PBase2, 10.0f, FLinearColor(0.98f, 0.28f, 0.22f, 0.40f), 16);

	// Entities: static Towers & Cores ALWAYS shown while alive (even in fog); Heroes & Minions fog-filtered
	const TArray<FPopgunEntity>& Entities = GM->GetLatestEntities();
	for (const FPopgunEntity& E : Entities)
	{
		if (!E.bAlive || E.Hp <= 0.0f)
		{
			continue;
		}

		const EPopgunMobaUnitKind Kind = UPopgunClientComponent::UnpackMobaUnitKind(E.Character);
		const bool bIsStructure = (Kind == EPopgunMobaUnitKind::Tower || Kind == EPopgunMobaUnitKind::Core);
		const bool bVisibleInFog = GM->IsEntityVisibleInFog(E.Id);
		if (!bIsStructure && !bVisibleInFog)
		{
			continue;
		}

		const FVector2D Dot = UvToPx(E.RawServerPositionM.X, E.RawServerPositionM.Z);
		const FLinearColor TeamCol = (E.Team == 1) ? ColAzure : ColCrimson;

		if (Kind == EPopgunMobaUnitKind::Core)
		{
			DrawDiamond(Dot, 7.5f, 7.5f, ColGoldOuter);
			DrawDiamond(Dot, 5.5f, 5.5f, bVisibleInFog ? TeamCol : TeamCol * 0.55f);
		}
		else if (Kind == EPopgunMobaUnitKind::Tower)
		{
			const FLinearColor TCol = bVisibleInFog ? TeamCol : TeamCol * 0.55f;
			DrawBoxWithBorder(Dot.X - 4.0f, Dot.Y - 4.0f, 8.0f, 8.0f, TCol, ColGoldOuter, 1.0f);
		}
		else if (Kind == EPopgunMobaUnitKind::Hero)
		{
			const float R = E.bIsOwn ? 6.5f : 5.5f;
			DrawFilledCircle(Dot, R + 1.5f, E.bIsOwn ? ColGoldBright : ColObsidianDeep, 14);
			DrawFilledCircle(Dot, R, E.bIsOwn ? ColEmerald : TeamCol, 14);
		}
		else
		{
			DrawFilledCircle(Dot, 2.4f, TeamCol, 8);
		}
	}

	// 4-Corner Raycasted White Camera Frustum Trapezoid
	const FVector2D ScreenCorners[4] = {
		FVector2D(0.0f, 0.0f),
		FVector2D(Canvas->ClipX, 0.0f),
		FVector2D(Canvas->ClipX, Canvas->ClipY),
		FVector2D(0.0f, Canvas->ClipY),
	};

	FVector2D MinimapCorners[4];
	bool bFrustumValid = true;
	for (int32 i = 0; i < 4; ++i)
	{
		FVector RayOrigin = FVector::ZeroVector;
		FVector RayDir = FVector::ZeroVector;
		Canvas->Deproject(ScreenCorners[i], RayOrigin, RayDir);
		if (FMath::Abs(RayDir.Z) < 1e-4f)
		{
			bFrustumValid = false;
			break;
		}
		const float T = -RayOrigin.Z / RayDir.Z;
		if (T <= 0.0f || T > 200000.0f)
		{
			bFrustumValid = false;
			break;
		}
		const FVector HitCm = RayOrigin + RayDir * T;
		const PopgunVec3f SimPos = popgun_ue_to_server_pos_m(HitCm.X, HitCm.Y, HitCm.Z);
		const FVector2D Px = UvToPx(SimPos.x, SimPos.z);
		MinimapCorners[i] = FVector2D(
			FMath::Clamp(Px.X, Mx + 2.0f, Mx + MinimapSizePx - 2.0f),
			FMath::Clamp(Px.Y, My + 2.0f, My + MinimapSizePx - 2.0f)
		);
	}

	if (bFrustumValid)
	{
		TArray<FCanvasUVTri> QuadTris;
		const FLinearColor FrustumFill(1.0f, 1.0f, 1.0f, 0.06f);
		QuadTris.Add(MakeColoredTri(MinimapCorners[0], MinimapCorners[1], MinimapCorners[2], FrustumFill));
		QuadTris.Add(MakeColoredTri(MinimapCorners[0], MinimapCorners[2], MinimapCorners[3], FrustumFill));
		FCanvasTriangleItem QuadItem(QuadTris, GWhiteTexture);
		QuadItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(QuadItem);

		const FLinearColor FrustumEdge(1.0f, 1.0f, 1.0f, 0.90f);
		for (int32 i = 0; i < 4; ++i)
		{
			const FVector2D& A = MinimapCorners[i];
			const FVector2D& B = MinimapCorners[(i + 1) % 4];
			DrawLine(A.X, A.Y, B.X, B.Y, FrustumEdge, 1.5f);
		}
	}
	else if (Pawn)
	{
		const FVector FocusCm = Pawn->GetFocusPointCm();
		const PopgunVec3f FocusSim = popgun_ue_to_server_pos_m(FocusCm.X, FocusCm.Y, FocusCm.Z);
		const FVector2D CamCenter = UvToPx(FocusSim.x, FocusSim.z);
		const float HalfW = 24.0f * (Pawn->GetArmLengthCm() / 2600.0f);
		const float HalfH = 15.0f * (Pawn->GetArmLengthCm() / 2600.0f);
		DrawBoxWithBorder(
			FMath::Clamp(CamCenter.X - HalfW, Mx + 2.0f, Mx + MinimapSizePx - HalfW * 2.0f - 2.0f),
			FMath::Clamp(CamCenter.Y - HalfH, My + 2.0f, My + MinimapSizePx - HalfH * 2.0f - 2.0f),
			HalfW * 2.0f, HalfH * 2.0f,
			FLinearColor(1.0f, 1.0f, 1.0f, 0.06f), FLinearColor(1.0f, 1.0f, 1.0f, 0.85f), 1.4f);
	}
}

void AMobaArenaHud::DrawRelicShop(const FPopgunMobaHud& HudData)
{
	const float W = 620.0f;
	const float H = 370.0f;
	const float X = (Canvas->ClipX - W) * 0.5f;
	const float Y = FMath::Max(82.0f, (Canvas->ClipY - H) * 0.5f - 48.0f);
	ShopPanelRect = FBox2D(FVector2D(X, Y), FVector2D(X + W, Y + H));

	DrawOrnatePanel(X, Y, W, H, ColObsidian, ColGoldOuter, ColGoldInner, 14.0f);
	DrawDiamond(FVector2D(X + W * 0.5f, Y), 7.0f, 6.0f, ColGoldBright);

	// Header: Eyebrow + Title + Gold Pill + Close [X]
	DrawShadowedText(TEXT("RIFT OF RUNES  /  [B]"), X + 24.0f, Y + 14.0f, ColGoldOuter, 0.68f, false);
	DrawShadowedText(TEXT("ARCANE RELIC SHOP"), X + 24.0f, Y + 30.0f, ColGoldBright, 1.25f, false);

	const float GoldPillX = X + W - 188.0f;
	const float GoldPillY = Y + 22.0f;
	DrawBoxWithBorder(GoldPillX, GoldPillY, 120.0f, 32.0f, ColObsidianDeep, ColGoldOuter, 1.5f);
	DrawFilledCircle(FVector2D(GoldPillX + 18.0f, GoldPillY + 16.0f), 7.0f, ColGoldBright, 14);
	DrawShadowedText(FString::Printf(TEXT("%dg"), HudData.Gold), GoldPillX + 70.0f, GoldPillY + 7.0f, ColGoldBright, 0.96f, true);

	const float CloseX = X + W - 56.0f;
	const float CloseY = Y + 22.0f;
	ShopCloseRect = FBox2D(FVector2D(CloseX, CloseY), FVector2D(CloseX + 32.0f, CloseY + 32.0f));
	DrawBoxWithBorder(CloseX, CloseY, 32.0f, 32.0f, ColObsidianDeep, ColGoldOuter, 1.4f);
	DrawShadowedText(TEXT("X"), CloseX + 16.0f, CloseY + 7.0f, ColTextPrimary, 0.92f, true);

	// 2x2 Grid of Ornate Relic Cards
	const float CardW = 278.0f;
	const float CardH = 116.0f;
	const float GridX = X + 24.0f;
	const float GridY = Y + 74.0f;

	for (int32 i = 0; i < 4; ++i)
	{
		const FShopItemDesc& Item = ShopItems[i];
		const float Cx = GridX + static_cast<float>(i % 2) * (CardW + 16.0f);
		const float Cy = GridY + static_cast<float>(i / 2) * (CardH + 14.0f);
		ShopItemRects[i] = FBox2D(FVector2D(Cx, Cy), FVector2D(Cx + CardW, Cy + CardH));

		int32 OwnedCount = 0;
		for (int32 OwnedId : HudData.Items)
		{
			if (OwnedId == Item.Id)
			{
				++OwnedCount;
			}
		}

		const bool bCanAfford = HudData.Gold >= Item.Cost;
		const FLinearColor CardFill = bCanAfford ? FLinearColor(0.055f, 0.088f, 0.165f, 0.96f) : FLinearColor(0.035f, 0.048f, 0.088f, 0.92f);
		const FLinearColor CardBorder = bCanAfford ? Item.Accent : FLinearColor(0.24f, 0.28f, 0.36f, 0.85f);
		DrawBoxWithBorder(Cx, Cy, CardW, CardH, CardFill, CardBorder, bCanAfford ? 1.8f : 1.2f);

		// Relic Icon (60x60)
		DrawBoxWithBorder(Cx + 12.0f, Cy + 14.0f, 60.0f, 60.0f, ColObsidianDeep, ColGoldOuter, 1.4f);
		if (RelicIconTextures.IsValidIndex(i))
		{
			DrawTextureQuad(RelicIconTextures[i].Get(), Cx + 14.0f, Cy + 16.0f, 56.0f, 56.0f);
		}

		// Name + Key + Stats + Owned Badge
		DrawShadowedText(FString::Printf(TEXT("[%d] %s"), Item.Id, Item.Name), Cx + 82.0f, Cy + 14.0f, ColTextPrimary, 0.88f, false);
		DrawShadowedText(Item.Stats, Cx + 82.0f, Cy + 38.0f, Item.Accent, 0.78f, false);

		if (OwnedCount > 0)
		{
			DrawShadowedText(FString::Printf(TEXT("Owned ×%d"), OwnedCount), Cx + 82.0f, Cy + 59.0f, ColAzure, 0.72f, false);
		}

		// Buy / Affordability Pill
		const float PillX = Cx + 12.0f;
		const float PillY = Cy + CardH - 30.0f;
		const float PillW = CardW - 24.0f;
		const FLinearColor PillFill = bCanAfford ? FLinearColor(0.76f, 0.56f, 0.18f, 0.95f) : FLinearColor(0.10f, 0.12f, 0.18f, 0.92f);
		const FLinearColor PillBorder = bCanAfford ? ColGoldBright : FLinearColor(0.28f, 0.30f, 0.38f, 0.85f);
		const FLinearColor PillTextCol = bCanAfford ? FLinearColor(0.05f, 0.04f, 0.02f, 1.0f) : ColTextMuted;
		const FString PillLabel = bCanAfford
			? FString::Printf(TEXT("BUY  ·  %dg"), Item.Cost)
			: FString::Printf(TEXT("Need %dg"), Item.Cost - HudData.Gold);

		DrawBoxWithBorder(PillX, PillY, PillW, 22.0f, PillFill, PillBorder, 1.2f);
		DrawShadowedText(PillLabel, PillX + PillW * 0.5f, PillY + 3.0f, PillTextCol, 0.74f, true);
	}

	// Footer strip
	const int32 UsedSlots = FMath::Min(6, HudData.Items.Num());
	DrawShadowedText(
		FString::Printf(TEXT("Relic Inventory: %d / 6 slots used   ·   Press 1–4 or Click Card to Buy   ·   [B / Esc] Close"), UsedSlots),
		X + W * 0.5f, Y + H - 28.0f, ColTextMuted, 0.72f, true);
}

void AMobaArenaHud::DrawBanners(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData)
{
	if (HudData.WinnerTeam != 0)
	{
		// Full-screen dark atmospheric scrim
		DrawRect(FLinearColor(0.01f, 0.015f, 0.035f, 0.62f), 0.0f, 0.0f, Canvas->ClipX, Canvas->ClipY);

		const bool bVictory = (HudData.LocalTeam != 0 && HudData.WinnerTeam == HudData.LocalTeam);
		const bool bAzureWon = (HudData.WinnerTeam == 1);
		const FLinearColor Accent = bVictory ? ColGoldBright : ColCrimson;
		const FLinearColor SubAccent = bAzureWon ? ColAzure : ColCrimson;

		const float W = 540.0f;
		const float H = 264.0f;
		const float X = (Canvas->ClipX - W) * 0.5f;
		const float Y = (Canvas->ClipY - H) * 0.5f - 36.0f;
		const float CenterX = X + W * 0.5f;

		DrawOrnatePanel(X, Y, W, H, ColObsidianDeep, Accent, ColGoldInner, 18.0f);

		// Golden wings behind centerpiece crystal
		TArray<FCanvasUVTri> Wings;
		Wings.Add(MakeColoredTri(FVector2D(CenterX - 18.0f, Y + 48.0f), FVector2D(CenterX - 116.0f, Y + 26.0f), FVector2D(CenterX - 74.0f, Y + 58.0f), ColGoldOuter));
		Wings.Add(MakeColoredTri(FVector2D(CenterX - 18.0f, Y + 54.0f), FVector2D(CenterX - 88.0f, Y + 56.0f), FVector2D(CenterX - 56.0f, Y + 70.0f), ColGoldBright));
		Wings.Add(MakeColoredTri(FVector2D(CenterX + 18.0f, Y + 48.0f), FVector2D(CenterX + 116.0f, Y + 26.0f), FVector2D(CenterX + 74.0f, Y + 58.0f), ColGoldOuter));
		Wings.Add(MakeColoredTri(FVector2D(CenterX + 18.0f, Y + 54.0f), FVector2D(CenterX + 88.0f, Y + 56.0f), FVector2D(CenterX + 56.0f, Y + 70.0f), ColGoldBright));
		FCanvasTriangleItem WingItem(Wings, GWhiteTexture);
		WingItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(WingItem);

		// Glowing crystal centerpiece
		DrawFilledCircle(FVector2D(CenterX, Y + 50.0f), 32.0f, FLinearColor(SubAccent.R, SubAccent.G, SubAccent.B, 0.24f), 20);
		UTexture2D* CrystalTex = bAzureWon ? AzureCrystalTex.Get() : CrimsonCrystalTex.Get();
		DrawTextureQuad(CrystalTex, CenterX - 28.0f, Y + 22.0f, 56.0f, 56.0f);

		// Large shadowed VICTORY / DEFEAT title
		DrawShadowedText(bVictory ? TEXT("VICTORY") : TEXT("DEFEAT"), CenterX, Y + 92.0f, Accent, 2.35f, true);

		// Winning faction subtitle
		const FString FactionSub = bAzureWon ? TEXT("AZURE SANCTUM TRIUMPHS") : TEXT("CRIMSON PACT TRIUMPHS");
		DrawShadowedText(FactionSub, CenterX, Y + 148.0f, SubAccent, 0.96f, true);

		// Match summary row
		const FString Summary = FString::Printf(
			TEXT("Match Time %s   ·   Kills %d - %d   ·   Gold %dg"),
			*FormatClockMmSs(GM->GetMatchElapsedSeconds()),
			HudData.Team1Kills, HudData.Team2Kills, HudData.Gold
		);
		DrawShadowedText(Summary, CenterX, Y + 182.0f, ColTextPrimary, 0.82f, true);

		// Countdown pill
		const int32 RematchSecs = FMath::Max(0, FMath::CeilToInt(HudData.RematchTimerSecs));
		DrawBoxWithBorder(CenterX - 130.0f, Y + 214.0f, 260.0f, 30.0f, ColObsidian, ColGoldOuter, 1.3f);
		DrawShadowedText(FString::Printf(TEXT("Next Battle Begins in %ds"), RematchSecs), CenterX, Y + 221.0f, ColAzure, 0.86f, true);
		return;
	}

	if (HudData.RespawnTimerSecs > 0.1f)
	{
		const float W = 356.0f;
		const float H = 48.0f;
		const float X = (Canvas->ClipX - W) * 0.5f;
		const float Y = 84.0f;
		DrawOrnatePanel(X, Y, W, H, FLinearColor(0.14f, 0.03f, 0.04f, 0.90f), ColCrimson, ColGoldInner, 10.0f);
		DrawShadowedText(
			FString::Printf(TEXT("CHAMPION FALLEN  ·  RESPAWNING IN %.1fs"), HudData.RespawnTimerSecs),
			X + W * 0.5f, Y + 15.0f, FLinearColor(1.0f, 0.84f, 0.78f), 0.86f, true);
	}
}
