#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "PopgunTypes.h"
#include "MobaArenaHud.generated.h"

class AMobaArenaGameMode;
class AMobaArenaPawn;

UCLASS()
class MOBAARENA_API AMobaArenaHud : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;

	bool TryMinimapScreenToWorldCm(const FVector2D& ScreenPos, FVector2D& OutUv, FVector& OutWorldCm) const;
	bool TryMinimapScreenToWorldCm(const FVector2D& ScreenPos, FVector& OutWorldCm) const;
	bool TryShopScreenToItemId(const FVector2D& ScreenPos, int32& OutItemId) const;

private:
	void DrawTopScorebar(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData, const FPopgunNetStats& NetStats);
	void DrawOverheadUnitBars(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData);
	void DrawChampionActionBar(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn, const FPopgunMobaHud& HudData);
	void DrawMinimap(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn);
	void DrawRelicShop(const FPopgunMobaHud& HudData);
	void DrawBanners(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData);

	void DrawBoxWithBorder(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& Border, float BorderPx = 1.5f);
	void DrawCenteredText(const FString& Text, float CenterX, float Y, const FLinearColor& Color, float Scale = 1.0f);

	mutable FBox2D MinimapRect = FBox2D(ForceInit);
	mutable FBox2D ShopItemRects[4];
};
