#include "MobaArenaHud.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "GameFramework/PlayerController.h"
#include "MobaArenaGameMode.h"
#include "MobaArenaMapActor.h"
#include "MobaArenaPawn.h"
#include "MobaArenaVisuals.h"
#include "PopgunClientComponent.h"
#include "popgun_coords_math.h"

namespace
{
	constexpr float MinimapSizePx = 230.0f;
	constexpr float MinimapMarginPx = 18.0f;

	struct FShopItemDesc
	{
		int32 Id;
		const TCHAR* Name;
		int32 Cost;
		const TCHAR* Stats;
		FLinearColor Accent;
	};

	const FShopItemDesc ShopItems[4] = {
		{ 1, TEXT("Iron Blade"),    350, TEXT("+20 AD"),          FLinearColor(0.95f, 0.55f, 0.25f) },
		{ 2, TEXT("Swift Boots"),   300, TEXT("+50 HP  +1.2 SPD"), FLinearColor(0.30f, 0.88f, 0.65f) },
		{ 3, TEXT("Sapphire Tome"), 400, TEXT("+150 MP  15% CDR"), FLinearColor(0.28f, 0.68f, 1.0f) },
		{ 4, TEXT("Aegis Bulwark"), 450, TEXT("+220 HP  +10 AD"),  FLinearColor(0.95f, 0.80f, 0.28f) },
	};

	struct FAbilityHudDesc
	{
		const TCHAR* Key;
		const TCHAR* Name;
		const TCHAR* ManaText;
		FLinearColor Color;
	};

	const FAbilityHudDesc AbilityHudDescs[4] = {
		{ TEXT("Q"), TEXT("Arcane Bolt"),   TEXT("45 MP"),  FLinearColor(0.22f, 0.84f, 1.0f) },
		{ TEXT("W"), TEXT("Shockwave"),     TEXT("80 MP"),  FLinearColor(0.96f, 0.78f, 0.22f) },
		{ TEXT("E"), TEXT("Phase Step"),    TEXT("60 MP"),  FLinearColor(0.70f, 0.38f, 1.0f) },
		{ TEXT("R"), TEXT("Astral Meteor"), TEXT("120 MP"), FLinearColor(1.0f,  0.34f, 0.18f) },
	};

	FVector2D SimToMinimapUv(float SimX, float SimZ)
	{
		const float U = FMath::Clamp((SimZ + 55.0f) / 110.0f, 0.0f, 1.0f);
		const float V = FMath::Clamp(1.0f - (SimX + 55.0f) / 110.0f, 0.0f, 1.0f);
		return FVector2D(U, V);
	}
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

	const float SimZ = U * 110.0f - 55.0f;
	const float SimX = (1.0f - V) * 110.0f - 55.0f;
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

void AMobaArenaHud::DrawBoxWithBorder(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& Border, float BorderPx)
{
	DrawRect(Fill, X, Y, W, H);
	DrawRect(Border, X, Y, W, BorderPx);
	DrawRect(Border, X, Y + H - BorderPx, W, BorderPx);
	DrawRect(Border, X, Y, BorderPx, H);
	DrawRect(Border, X + W - BorderPx, Y, BorderPx, H);
}

void AMobaArenaHud::DrawCenteredText(const FString& Text, float CenterX, float Y, const FLinearColor& Color, float Scale)
{
	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (!Font || !Canvas)
	{
		return;
	}
	float TextW = 0.0f;
	float TextH = 0.0f;
	GetTextSize(Text, TextW, TextH, Font, Scale);
	DrawText(Text, Color, CenterX - TextW * 0.5f, Y, Font, Scale, false);
}

void AMobaArenaHud::DrawHUD()
{
	Super::DrawHUD();

	if (!Canvas || Canvas->ClipX < 100.0f || Canvas->ClipY < 100.0f)
	{
		return;
	}

	const AMobaArenaGameMode* GM = GetWorld() ? Cast<AMobaArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	const AMobaArenaPawn* Pawn = GetOwningPlayerController() ? Cast<AMobaArenaPawn>(GetOwningPlayerController()->GetPawn()) : nullptr;
	if (!GM)
	{
		return;
	}

	FPopgunMobaHud HudData;
	GM->GetMobaHudData(HudData);
	const FPopgunNetStats NetStats = GM->GetPopgunClient() ? GM->GetPopgunClient()->GetNetStats() : FPopgunNetStats();

	DrawOverheadUnitBars(GM, HudData);
	DrawTopScorebar(GM, HudData, NetStats);
	DrawChampionActionBar(GM, Pawn, HudData);
	DrawMinimap(GM, Pawn);
	if (Pawn && Pawn->IsShopOpen() && !GM->IsMenuOpen())
	{
		DrawRelicShop(HudData);
	}
	DrawBanners(GM, HudData);
}

void AMobaArenaHud::DrawTopScorebar(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData, const FPopgunNetStats& NetStats)
{
	const float W = 540.0f;
	const float H = 54.0f;
	const float X = (Canvas->ClipX - W) * 0.5f;
	const float Y = 12.0f;

	DrawBoxWithBorder(X, Y, W, H, FLinearColor(0.04f, 0.06f, 0.11f, 0.88f), FLinearColor(0.75f, 0.60f, 0.25f, 0.90f), 1.5f);

	// Azure Sanctum vs Crimson Pact
	const FString AzureText = FString::Printf(TEXT("AZURE  %d  (Core %d%%)"), HudData.Team1Kills, HudData.Team1CoreHpPct);
	const FString CrimsonText = FString::Printf(TEXT("(Core %d%%)  %d  CRIMSON"), HudData.Team2CoreHpPct, HudData.Team2Kills);
	DrawCenteredText(AzureText, X + 130.0f, Y + 9.0f, FLinearColor(0.32f, 0.82f, 1.0f), 1.15f);
	DrawCenteredText(CrimsonText, X + W - 130.0f, Y + 9.0f, FLinearColor(1.0f, 0.42f, 0.36f), 1.15f);

	// Center wave / timer
	const FString WaveText = FString::Printf(TEXT("WAVE %d  |  %ds"), HudData.WaveNumber, FMath::CeilToInt(HudData.WaveTimerSecs));
	DrawCenteredText(WaveText, X + W * 0.5f, Y + 9.0f, FLinearColor(0.95f, 0.84f, 0.48f), 1.05f);

	// Bottom sub-row: Gold, Level, AD, Ping
	const FString SubInfo = FString::Printf(
		TEXT("LV %d   |   %d GOLD   |   AD %d   |   PING %.0fms   |   %s"),
		HudData.Level,
		HudData.Gold,
		HudData.AttackDamage,
		NetStats.RttMs,
		NetStats.bConnected ? TEXT("LIVE") : TEXT("OFFLINE")
	);
	DrawCenteredText(SubInfo, X + W * 0.5f, Y + 32.0f, FLinearColor(0.76f, 0.82f, 0.92f), 0.95f);
}

void AMobaArenaHud::DrawOverheadUnitBars(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData)
{
	const TArray<FPopgunEntity>& Entities = GM->GetLatestEntities();
	for (const FPopgunEntity& E : Entities)
	{
		if (!E.bAlive || E.Hp <= 0.0f)
		{
			continue;
		}
		if (!GM->IsEntityVisibleInFog(E.Id))
		{
			continue;
		}

		const EPopgunMobaUnitKind Kind = UPopgunClientComponent::UnpackMobaUnitKind(E.Character);
		const int32 Level = FMath::Max(1, UPopgunClientComponent::UnpackMobaUnitLevel(E.Character));

		float HeadZ = 240.0f;
		float BarW = 78.0f;
		float BarH = 8.0f;
		float MaxHp = 600.0f;

		if (Kind == EPopgunMobaUnitKind::Hero)
		{
			HeadZ = 285.0f;
			BarW = 86.0f;
			BarH = 9.0f;
			MaxHp = (E.bIsOwn && HudData.MaxHp > 1.0f) ? HudData.MaxHp : (600.0f + static_cast<float>(Level - 1) * 90.0f);
		}
		else if (Kind == EPopgunMobaUnitKind::Minion)
		{
			HeadZ = 165.0f;
			BarW = 46.0f;
			BarH = 5.0f;
			MaxHp = (E.Shield > 1.0f) ? E.Shield : 260.0f;
		}
		else if (Kind == EPopgunMobaUnitKind::Tower)
		{
			HeadZ = 485.0f;
			BarW = 104.0f;
			BarH = 10.0f;
			MaxHp = (E.Shield > 1.0f) ? E.Shield : 1800.0f;
		}
		else if (Kind == EPopgunMobaUnitKind::Core)
		{
			HeadZ = 470.0f;
			BarW = 128.0f;
			BarH = 12.0f;
			MaxHp = (E.Shield > 1.0f) ? E.Shield : 3000.0f;
		}

		const FVector ScreenPos = Canvas->Project(E.PositionCm + FVector(0.0f, 0.0f, HeadZ));
		if (ScreenPos.Z <= 0.0f || ScreenPos.X < -60.0f || ScreenPos.X > Canvas->ClipX + 60.0f || ScreenPos.Y < -40.0f || ScreenPos.Y > Canvas->ClipY + 40.0f)
		{
			continue;
		}

		const float HpFrac = FMath::Clamp(E.Hp / FMath::Max(1.0f, MaxHp), 0.0f, 1.0f);
		const float Bx = ScreenPos.X - BarW * 0.5f;
		const float By = ScreenPos.Y;

		FLinearColor FillColor = (E.Team == 1)
			? FLinearColor(0.18f, 0.68f, 1.0f)
			: FLinearColor(0.95f, 0.24f, 0.22f);
		if (E.bIsOwn)
		{
			FillColor = FLinearColor(0.20f, 0.90f, 0.42f);
		}

		DrawRect(FLinearColor(0.03f, 0.04f, 0.08f, 0.85f), Bx - 1.5f, By - 1.5f, BarW + 3.0f, BarH + 3.0f);
		DrawRect(FillColor, Bx, By, BarW * HpFrac, BarH);

		if (Kind == EPopgunMobaUnitKind::Hero)
		{
			// Mana strip below HP
			const float MaxMp = (E.bIsOwn && HudData.MaxMana > 1.0f) ? HudData.MaxMana : 350.0f;
			const float MpFrac = FMath::Clamp(E.Shield / FMath::Max(1.0f, MaxMp), 0.0f, 1.0f);
			DrawRect(FLinearColor(0.03f, 0.04f, 0.08f, 0.85f), Bx - 1.5f, By + BarH + 1.5f, BarW + 3.0f, 5.0f);
			DrawRect(FLinearColor(0.22f, 0.58f, 1.0f), Bx, By + BarH + 2.5f, BarW * MpFrac, 3.5f);

			// Level badge to left of bar
			DrawBoxWithBorder(Bx - 22.0f, By - 2.0f, 19.0f, 17.0f, FLinearColor(0.06f, 0.08f, 0.14f, 0.92f), FLinearColor(0.85f, 0.70f, 0.28f), 1.0f);
			DrawCenteredText(FString::FromInt(Level), Bx - 12.5f, By, FLinearColor(1.0f, 0.92f, 0.55f), 0.85f);

			// CC tag
			if ((E.Weapon & 1) != 0)
			{
				DrawCenteredText(TEXT("STUNNED"), ScreenPos.X, By - 16.0f, FLinearColor(1.0f, 0.88f, 0.20f), 0.9f);
			}
			else if ((E.Weapon & 2) != 0)
			{
				DrawCenteredText(TEXT("SLOWED"), ScreenPos.X, By - 16.0f, FLinearColor(0.50f, 0.88f, 1.0f), 0.85f);
			}
		}
	}
}

void AMobaArenaHud::DrawChampionActionBar(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn, const FPopgunMobaHud& HudData)
{
	const float BarW = 614.0f;
	const float BarH = 114.0f;
	const float X = (Canvas->ClipX - BarW) * 0.5f;
	const float Y = Canvas->ClipY - BarH - 14.0f;

	DrawBoxWithBorder(X, Y, BarW, BarH, FLinearColor(0.04f, 0.06f, 0.11f, 0.90f), FLinearColor(0.75f, 0.60f, 0.25f, 0.90f), 1.5f);

	// Local entity HP & Mana
	FPopgunEntity LocalEnt;
	const bool bHasLocal = GM->GetPopgunClient() && GM->GetPopgunClient()->TryGetLocalEntity(LocalEnt);
	const float CurHp = bHasLocal ? FMath::Max(0.0f, LocalEnt.Hp) : 0.0f;
	const float CurMp = bHasLocal ? FMath::Max(0.0f, LocalEnt.Shield) : 0.0f;
	const float MaxHp = FMath::Max(1.0f, HudData.MaxHp > 1.0f ? HudData.MaxHp : 600.0f);
	const float MaxMp = FMath::Max(1.0f, HudData.MaxMana > 1.0f ? HudData.MaxMana : 350.0f);

	// Level emblem on left
	DrawBoxWithBorder(X + 12.0f, Y + 14.0f, 52.0f, 52.0f, FLinearColor(0.08f, 0.11f, 0.18f, 1.0f), FLinearColor(0.92f, 0.76f, 0.30f), 2.0f);
	DrawCenteredText(TEXT("LV"), X + 38.0f, Y + 20.0f, FLinearColor(0.75f, 0.80f, 0.90f), 0.85f);
	DrawCenteredText(FString::FromInt(HudData.Level), X + 38.0f, Y + 36.0f, FLinearColor(1.0f, 0.90f, 0.45f), 1.35f);

	// 4 Ability cards (Q/W/E/R)
	const float Cooldowns[4] = { HudData.CooldownQ, HudData.CooldownW, HudData.CooldownE, HudData.CooldownR };
	const int32 ArmedSlot = Pawn ? Pawn->GetArmedAbilitySlot() : INDEX_NONE;

	for (int32 i = 0; i < 4; ++i)
	{
		const float SlotX = X + 78.0f + static_cast<float>(i) * 84.0f;
		const float SlotY = Y + 10.0f;
		const float SlotW = 76.0f;
		const float SlotH = 60.0f;
		const bool bOnCd = Cooldowns[i] > 0.05f;
		const bool bArmed = (ArmedSlot == i);

		const FLinearColor BorderCol = bArmed
			? FLinearColor(1.0f, 0.92f, 0.35f)
			: (bOnCd ? FLinearColor(0.30f, 0.32f, 0.38f) : AbilityHudDescs[i].Color);
		const FLinearColor FillCol = bOnCd
			? FLinearColor(0.05f, 0.06f, 0.09f, 0.95f)
			: FLinearColor(0.09f, 0.12f, 0.20f, 0.95f);

		DrawBoxWithBorder(SlotX, SlotY, SlotW, SlotH, FillCol, BorderCol, bArmed ? 2.5f : 1.5f);
		DrawText(AbilityHudDescs[i].Key, AbilityHudDescs[i].Color, SlotX + 6.0f, SlotY + 4.0f, GEngine->GetSmallFont(), 1.15f);
		DrawCenteredText(AbilityHudDescs[i].Name, SlotX + SlotW * 0.5f, SlotY + 25.0f, FLinearColor(0.90f, 0.94f, 1.0f), 0.78f);

		if (bOnCd)
		{
			DrawCenteredText(FString::Printf(TEXT("%.1fs"), Cooldowns[i]), SlotX + SlotW * 0.5f, SlotY + 41.0f, FLinearColor(1.0f, 0.52f, 0.36f), 0.95f);
		}
		else
		{
			DrawCenteredText(AbilityHudDescs[i].ManaText, SlotX + SlotW * 0.5f, SlotY + 42.0f, FLinearColor(0.55f, 0.78f, 1.0f), 0.78f);
		}
	}

	// Relic items (6 slots) + Shop button on right
	const float ItemsX = X + 420.0f;
	for (int32 i = 0; i < 6; ++i)
	{
		const float Ix = ItemsX + static_cast<float>(i % 3) * 34.0f;
		const float Iy = Y + 10.0f + static_cast<float>(i / 3) * 31.0f;
		const int32 OwnedId = HudData.Items.IsValidIndex(i) ? HudData.Items[i] : 0;
		const FLinearColor Fill = OwnedId > 0 ? FLinearColor(0.18f, 0.24f, 0.36f, 1.0f) : FLinearColor(0.06f, 0.08f, 0.12f, 0.95f);
		const FLinearColor Border = OwnedId > 0 ? FLinearColor(0.92f, 0.75f, 0.30f) : FLinearColor(0.28f, 0.30f, 0.36f);
		DrawBoxWithBorder(Ix, Iy, 30.0f, 27.0f, Fill, Border, 1.0f);
		if (OwnedId >= 1 && OwnedId <= 4)
		{
			DrawCenteredText(FString::Printf(TEXT("R%d"), OwnedId), Ix + 15.0f, Iy + 7.0f, ShopItems[OwnedId - 1].Accent, 0.85f);
		}
	}

	DrawBoxWithBorder(X + 528.0f, Y + 10.0f, 74.0f, 58.0f, FLinearColor(0.14f, 0.11f, 0.06f, 0.95f), FLinearColor(0.92f, 0.74f, 0.26f), 1.5f);
	DrawCenteredText(TEXT("B: SHOP"), X + 565.0f, Y + 20.0f, FLinearColor(1.0f, 0.86f, 0.40f), 0.90f);
	DrawCenteredText(FString::Printf(TEXT("%dg"), HudData.Gold), X + 565.0f, Y + 40.0f, FLinearColor(1.0f, 0.92f, 0.55f), 0.95f);

	// HP & Mana bars across bottom of panel
	const float MeterX = X + 14.0f;
	const float MeterW = BarW - 28.0f;
	const float HpY = Y + 77.0f;
	const float MpY = Y + 94.0f;

	DrawRect(FLinearColor(0.08f, 0.10f, 0.14f, 0.95f), MeterX, HpY, MeterW, 14.0f);
	DrawRect(FLinearColor(0.14f, 0.76f, 0.34f, 1.0f), MeterX, HpY, MeterW * FMath::Clamp(CurHp / MaxHp, 0.0f, 1.0f), 14.0f);
	DrawCenteredText(FString::Printf(TEXT("%.0f / %.0f HP"), CurHp, MaxHp), MeterX + MeterW * 0.5f, HpY + 1.0f, FLinearColor::White, 0.85f);

	DrawRect(FLinearColor(0.08f, 0.10f, 0.14f, 0.95f), MeterX, MpY, MeterW, 12.0f);
	DrawRect(FLinearColor(0.18f, 0.52f, 0.96f, 1.0f), MeterX, MpY, MeterW * FMath::Clamp(CurMp / MaxMp, 0.0f, 1.0f), 12.0f);
	DrawCenteredText(FString::Printf(TEXT("%.0f / %.0f MP"), CurMp, MaxMp), MeterX + MeterW * 0.5f, MpY, FLinearColor::White, 0.80f);
}

void AMobaArenaHud::DrawMinimap(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn)
{
	const float Mx = Canvas->ClipX - MinimapSizePx - MinimapMarginPx;
	const float My = Canvas->ClipY - MinimapSizePx - MinimapMarginPx;
	MinimapRect = FBox2D(FVector2D(Mx, My), FVector2D(Mx + MinimapSizePx, My + MinimapSizePx));

	// Terrain background & gold frame
	DrawBoxWithBorder(Mx, My, MinimapSizePx, MinimapSizePx, FLinearColor(0.07f, 0.15f, 0.10f, 0.94f), FLinearColor(0.78f, 0.62f, 0.26f, 0.95f), 2.0f);

	auto UvToPx = [&](float SimX, float SimZ) -> FVector2D
	{
		const FVector2D Uv = SimToMinimapUv(SimX, SimZ);
		return FVector2D(Mx + Uv.X * MinimapSizePx, My + Uv.Y * MinimapSizePx);
	};

	// Diagonal River: Top-Left (+52, -52) to Bottom-Right (-52, +52)
	const FVector2D RiverA = UvToPx(52.0f, -52.0f);
	const FVector2D RiverB = UvToPx(-52.0f, 52.0f);
	DrawLine(RiverA.X, RiverA.Y, RiverB.X, RiverB.Y, FLinearColor(0.14f, 0.56f, 0.72f, 0.75f), 8.0f);

	// 3 Lanes
	const FLinearColor LaneCol(0.38f, 0.36f, 0.30f, 0.80f);
	const FVector2D PBase1 = UvToPx(-48.0f, -48.0f);
	const FVector2D PTop = UvToPx(48.0f, -48.0f);
	const FVector2D PBot = UvToPx(-48.0f, 48.0f);
	const FVector2D PBase2 = UvToPx(48.0f, 48.0f);
	DrawLine(PBase1.X, PBase1.Y, PBase2.X, PBase2.Y, LaneCol, 5.0f);
	DrawLine(PBase1.X, PBase1.Y, PTop.X, PTop.Y, LaneCol, 5.0f);
	DrawLine(PTop.X, PTop.Y, PBase2.X, PBase2.Y, LaneCol, 5.0f);
	DrawLine(PBase1.X, PBase1.Y, PBot.X, PBot.Y, LaneCol, 5.0f);
	DrawLine(PBot.X, PBot.Y, PBase2.X, PBase2.Y, LaneCol, 5.0f);

	// Base sanctuary markers
	DrawRect(FLinearColor(0.18f, 0.65f, 1.0f, 0.55f), PBase1.X - 8.0f, PBase1.Y - 8.0f, 16.0f, 16.0f);
	DrawRect(FLinearColor(1.0f, 0.25f, 0.20f, 0.55f), PBase2.X - 8.0f, PBase2.Y - 8.0f, 16.0f, 16.0f);

	// Units filtered by Fog of War
	const TArray<FPopgunEntity>& Entities = GM->GetLatestEntities();
	for (const FPopgunEntity& E : Entities)
	{
		if (!E.bAlive || E.Hp <= 0.0f)
		{
			continue;
		}
		if (!GM->IsEntityVisibleInFog(E.Id))
		{
			continue;
		}

		const FVector2D Dot = UvToPx(E.RawServerPositionM.X, E.RawServerPositionM.Z);
		const EPopgunMobaUnitKind Kind = UPopgunClientComponent::UnpackMobaUnitKind(E.Character);

		FLinearColor Col = (E.Team == 1) ? FLinearColor(0.26f, 0.80f, 1.0f) : FLinearColor(1.0f, 0.30f, 0.26f);
		float R = 3.0f;
		if (E.bIsOwn)
		{
			Col = FLinearColor(1.0f, 0.92f, 0.28f);
			R = 5.5f;
		}
		else if (Kind == EPopgunMobaUnitKind::Hero)
		{
			R = 4.5f;
		}
		else if (Kind == EPopgunMobaUnitKind::Tower)
		{
			R = 4.0f;
		}
		else if (Kind == EPopgunMobaUnitKind::Core)
		{
			R = 6.0f;
		}

		DrawRect(Col, Dot.X - R, Dot.Y - R, R * 2.0f, R * 2.0f);
	}

	// White camera viewport indicator box on minimap
	if (Pawn)
	{
		const FVector FocusCm = Pawn->GetFocusPointCm();
		const PopgunVec3f FocusSim = popgun_ue_to_server_pos_m(FocusCm.X, FocusCm.Y, FocusCm.Z);
		const FVector2D CamCenter = UvToPx(FocusSim.x, FocusSim.z);
		const float HalfW = 24.0f * (Pawn->GetArmLengthCm() / 2600.0f);
		const float HalfH = 15.0f * (Pawn->GetArmLengthCm() / 2600.0f);
		DrawBoxWithBorder(
			FMath::Clamp(CamCenter.X - HalfW, Mx + 2.0f, Mx + MinimapSizePx - HalfW * 2.0f - 2.0f),
			FMath::Clamp(CamCenter.Y - HalfH, My + 2.0f, My + MinimapSizePx - HalfH * 2.0f - 2.0f),
			HalfW * 2.0f,
			HalfH * 2.0f,
			FLinearColor(1.0f, 1.0f, 1.0f, 0.06f),
			FLinearColor(1.0f, 1.0f, 1.0f, 0.85f),
			1.2f
		);
	}
}

void AMobaArenaHud::DrawRelicShop(const FPopgunMobaHud& HudData)
{
	const float W = 500.0f;
	const float H = 250.0f;
	const float X = (Canvas->ClipX - W) * 0.5f;
	const float Y = (Canvas->ClipY - H) * 0.5f - 30.0f;

	DrawBoxWithBorder(X, Y, W, H, FLinearColor(0.04f, 0.06f, 0.12f, 0.94f), FLinearColor(0.90f, 0.72f, 0.28f), 2.0f);
	DrawCenteredText(FString::Printf(TEXT("ARCANE RELIC SHOP   —   %d GOLD   (Press 1-4 or Click, B/Esc Close)"), HudData.Gold), X + W * 0.5f, Y + 14.0f, FLinearColor(1.0f, 0.88f, 0.42f), 1.0f);

	for (int32 i = 0; i < 4; ++i)
	{
		const FShopItemDesc& Item = ShopItems[i];
		const float CardW = 224.0f;
		const float CardH = 86.0f;
		const float Cx = X + 18.0f + static_cast<float>(i % 2) * (CardW + 16.0f);
		const float Cy = Y + 48.0f + static_cast<float>(i / 2) * (CardH + 14.0f);
		ShopItemRects[i] = FBox2D(FVector2D(Cx, Cy), FVector2D(Cx + CardW, Cy + CardH));

		const bool bCanAfford = HudData.Gold >= Item.Cost;
		const FLinearColor Fill = bCanAfford ? FLinearColor(0.10f, 0.14f, 0.22f, 0.96f) : FLinearColor(0.06f, 0.07f, 0.10f, 0.92f);
		const FLinearColor Border = bCanAfford ? Item.Accent : FLinearColor(0.28f, 0.30f, 0.35f);

		DrawBoxWithBorder(Cx, Cy, CardW, CardH, Fill, Border, 1.5f);
		DrawText(FString::Printf(TEXT("[%d] %s"), Item.Id, Item.Name), Item.Accent, Cx + 12.0f, Cy + 12.0f, GEngine->GetSmallFont(), 1.1f);
		DrawText(Item.Stats, FLinearColor(0.86f, 0.90f, 0.96f), Cx + 12.0f, Cy + 38.0f, GEngine->GetSmallFont(), 0.95f);
		DrawText(FString::Printf(TEXT("%d GOLD"), Item.Cost), bCanAfford ? FLinearColor(1.0f, 0.88f, 0.36f) : FLinearColor(0.85f, 0.32f, 0.30f), Cx + 12.0f, Cy + 60.0f, GEngine->GetSmallFont(), 0.95f);
	}
}

void AMobaArenaHud::DrawBanners(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData)
{
	if (HudData.WinnerTeam != 0)
	{
		const bool bVictory = (HudData.LocalTeam != 0 && HudData.WinnerTeam == HudData.LocalTeam);
		const float W = 480.0f;
		const float H = 96.0f;
		const float X = (Canvas->ClipX - W) * 0.5f;
		const float Y = 110.0f;
		const FLinearColor Accent = bVictory ? FLinearColor(0.26f, 0.90f, 0.55f) : FLinearColor(1.0f, 0.32f, 0.28f);

		DrawBoxWithBorder(X, Y, W, H, FLinearColor(0.04f, 0.05f, 0.10f, 0.92f), Accent, 2.5f);
		DrawCenteredText(bVictory ? TEXT("VICTORY!") : TEXT("DEFEAT"), X + W * 0.5f, Y + 16.0f, Accent, 2.0f);
		DrawCenteredText(
			FString::Printf(TEXT("Next match starting in %.0fs..."), FMath::Max(0.0f, HudData.RematchTimerSecs)),
			X + W * 0.5f,
			Y + 62.0f,
			FLinearColor(0.88f, 0.92f, 0.98f),
			1.05f
		);
		return;
	}

	if (HudData.RespawnTimerSecs > 0.1f)
	{
		const float W = 340.0f;
		const float H = 56.0f;
		const float X = (Canvas->ClipX - W) * 0.5f;
		const float Y = 92.0f;
		DrawBoxWithBorder(X, Y, W, H, FLinearColor(0.14f, 0.04f, 0.05f, 0.88f), FLinearColor(1.0f, 0.34f, 0.28f), 1.5f);
		DrawCenteredText(
			FString::Printf(TEXT("CHAMPION FALLEN — RESPAWNING IN %.1fs"), HudData.RespawnTimerSecs),
			X + W * 0.5f,
			Y + 19.0f,
			FLinearColor(1.0f, 0.82f, 0.78f),
			1.05f
		);
	}
}
