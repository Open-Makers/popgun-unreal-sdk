#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "PopgunTypes.h"
#include "MobaArenaHud.generated.h"

class AMobaArenaGameMode;
class AMobaArenaPawn;
class UFont;
class UTexture2D;

UCLASS()
class MOBAARENA_API AMobaArenaHud : public AHUD
{
	GENERATED_BODY()

public:
	AMobaArenaHud();

	virtual void DrawHUD() override;

	bool TryMinimapScreenToWorldCm(const FVector2D& ScreenPos, FVector2D& OutUv, FVector& OutWorldCm) const;
	bool TryMinimapScreenToWorldCm(const FVector2D& ScreenPos, FVector& OutWorldCm) const;
	bool TryShopScreenToItemId(const FVector2D& ScreenPos, int32& OutItemId) const;
	bool TryHitAbilitySlot(const FVector2D& ScreenPos, int32& OutSlotIndex) const;
	bool IsShopToggleHit(const FVector2D& ScreenPos) const;
	bool IsShopCloseHit(const FVector2D& ScreenPos) const;
	bool IsCameraLockPillHit(const FVector2D& ScreenPos) const;
	bool IsMenuPillHit(const FVector2D& ScreenPos) const;
	bool IsPointOverInteractiveHud(const FVector2D& ScreenPos) const;

private:
	void EnsureHudResources();
	UFont* GetHudFont() const;

	void DrawTopScorebar(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn, const FPopgunMobaHud& HudData, const FPopgunNetStats& NetStats);
	void DrawOverheadUnitBars(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData);
	void DrawChampionActionBar(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn, const FPopgunMobaHud& HudData);
	void DrawMinimap(const AMobaArenaGameMode* GM, const AMobaArenaPawn* Pawn);
	void DrawRelicShop(const FPopgunMobaHud& HudData);
	void DrawBanners(const AMobaArenaGameMode* GM, const FPopgunMobaHud& HudData);

	void DrawBoxWithBorder(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& Border, float BorderPx = 1.5f);
	void DrawOrnatePanel(float X, float Y, float W, float H, const FLinearColor& Fill, const FLinearColor& OuterGold, const FLinearColor& InnerTrim, float ChamferPx = 10.0f);
	void DrawTextureQuad(UTexture2D* Tex, float X, float Y, float W, float H, const FLinearColor& Tint = FLinearColor::White);
	void DrawShadowedText(const FString& Text, float X, float Y, const FLinearColor& Color, float Scale = 1.0f, bool bCenterX = false);
	void DrawFilledCircle(const FVector2D& Center, float Radius, const FLinearColor& Color, int32 Segments = 20);
	void DrawDiamond(const FVector2D& Center, float HalfW, float HalfH, const FLinearColor& Color);
	void DrawRadialCooldownOverlay(float X, float Y, float W, float H, float Fraction);

	UPROPERTY()
	TObjectPtr<UFont> HudFont;

	UPROPERTY()
	TObjectPtr<UTexture2D> HeroPortraitTex;

	UPROPERTY()
	TArray<TObjectPtr<UTexture2D>> AbilityIconTextures;

	UPROPERTY()
	TArray<TObjectPtr<UTexture2D>> RelicIconTextures;

	UPROPERTY()
	TObjectPtr<UTexture2D> AzureCrystalTex;

	UPROPERTY()
	TObjectPtr<UTexture2D> CrimsonCrystalTex;

	bool bHudResourcesInitialized = false;

	mutable FBox2D MinimapRect = FBox2D(ForceInit);
	mutable FBox2D ShopItemRects[4];
	mutable FBox2D AbilitySlotRects[4];
	mutable FBox2D ShopToggleRect = FBox2D(ForceInit);
	mutable FBox2D ShopCloseRect = FBox2D(ForceInit);
	mutable FBox2D CameraLockPillRect = FBox2D(ForceInit);
	mutable FBox2D MenuPillRect = FBox2D(ForceInit);
	mutable FBox2D ActionBarRect = FBox2D(ForceInit);
	mutable FBox2D ShopPanelRect = FBox2D(ForceInit);
};
