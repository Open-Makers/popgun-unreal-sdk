#pragma once

#include "CoreMinimal.h"
#include "Engine/Texture.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class UObject;
class UTexture2D;

/**
 * Stateless procedural art, texture, and dynamic material factory shared by
 * the map actor, entity/spell visuals, and HUD.
 *
 * IMPORTANT: Never invoke these functions inside UObject/AActor constructors (CDO).
 * Call only from BeginPlay() or runtime initialization, and keep returned
 * UTexture2D* / UMaterialInstanceDynamic* rooted in UPROPERTY() fields.
 */
struct MOBAARENA_API FMobaArenaArt
{
	// Texture & material helpers
	static UTexture2D* CreateBgraTexture(
		int32 Width,
		int32 Height,
		TArrayView<const FColor> Pixels,
		bool bSrgb = true,
		TextureAddress AddressMode = TA_Clamp
	);

	static UMaterialInstanceDynamic* CreateOpaqueMid(
		UObject* Outer,
		UMaterialInterface* BaseOpaqueMat,
		const FLinearColor& Color
	);

	static UMaterialInstanceDynamic* CreateTranslucentMid(
		UObject* Outer,
		UMaterialInterface* BaseTranslucentMat,
		UTexture2D* Texture,
		const FLinearColor& TintColorAndOpacity
	);

	// World decal & surface procedural textures
	static UTexture2D* CreateSolidWhiteTexture();
	static UTexture2D* CreateRadialGlowTexture(int32 Size = 128);
	static UTexture2D* CreateHollowRingTexture(
		int32 Size = 256,
		float InnerRadius = 0.88f,
		float OuterRadius = 0.97f,
		int32 DashCount = 0,
		float InteriorAlpha = 0.07f,
		bool bCardinalTicks = true
	);
	static UTexture2D* CreateArcaneSealTexture(int32 Size = 256);
	static UTexture2D* CreateCobblestoneTexture(int32 Size = 128);
	static UTexture2D* CreateRiverCurrentTexture(int32 Size = 128);
	static UTexture2D* CreateChevronPathTexture(int32 Size = 128);

	// Procedural RGBA HUD icons
	static UTexture2D* CreateHeroPortraitTexture(int32 Size = 96);
	static UTexture2D* CreateAbilityIconTexture(int32 SlotIndex, int32 Size = 64);
	static UTexture2D* CreateRelicIconTexture(int32 ItemSlot, int32 Size = 64);
	static UTexture2D* CreateCrystalBadgeTexture(bool bAzureTeam, int32 Size = 64);

	// Procedural RGBA menu & UI textures
	static UTexture2D* CreateMenuCrestTexture(int32 Width = 192, int32 Height = 96);
	static UTexture2D* CreateMenuTacticalMapTexture(int32 Size = 390);
	static UTexture2D* CreateVerticalGradientTexture(int32 Width = 32, int32 Height = 64);
};
