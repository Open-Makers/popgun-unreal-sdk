#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "SpaceArenaHud.generated.h"

class APlayerController;
class ASpaceArenaPawn;
class UFont;
class UPopgunClientComponent;
class UTexture2D;
struct FDisplayedRemoteShip;

UCLASS()
class SPACEARENA_API ASpaceArenaHud : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;

private:
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> BastionHoloTexture;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> AuroraHoloTexture;

	UPROPERTY(Transient)
	TObjectPtr<UFont> CondensedFont;

	bool bTriedLoadBastionHolo = false;
	bool bTriedLoadAuroraHolo = false;
	bool bTriedLoadCondensedFont = false;

	UTexture2D* GetCarrierHoloTexture(bool bBastion);
	UFont* GetCondensedFont();

	void DrawScreenVignettes(const ASpaceArenaPawn* Pawn, float S);
	void DrawTargetBracketsAndLeadPip(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);
	void DrawFs2SeekerLockIndicator(const ASpaceArenaPawn* Pawn, APlayerController* PC, UFont* Font, float S);
	void DrawCockpitOverlay(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);
	void DrawCenterReticle(const ASpaceArenaPawn* Pawn, APlayerController* PC, const UPopgunClientComponent* Client);
	void DrawChaseGauges(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);
	void DrawControlsStrip(const ASpaceArenaPawn* Pawn, UFont* Font, float S);
	void DrawTopBar(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);
	void DrawGravidar(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float CenterX, float CenterY, float S);
	void DrawCarrierAssaultHud(const ASpaceArenaPawn* Pawn, UFont* Font, float S);
	void DrawCarrierAssaultFlightHud(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);
	void DrawCarrierGhostHologram(const ASpaceArenaPawn* Pawn, const FDisplayedRemoteShip& LockedSubsystem, const FVector2D& HoloOrigin, const FVector2D& HoloSize, UFont* Font, float S);
	void DrawStatusBanners(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);
	void DrawTelemetry(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font, float S);

	void DrawDiamond(float Cx, float Cy, float Radius, const FLinearColor& Color, float Thickness);
	void DrawBoxOutline(float X, float Y, float W, float H, const FLinearColor& Color, float Thickness);
	void DrawProgressBar(float X, float Y, float W, float H, float Ratio, const FLinearColor& Fill, const FLinearColor& Bg, const FLinearColor& Border, float S);
	void DrawEllipseOutline(float Cx, float Cy, float Rx, float Ry, int32 Segments, const FLinearColor& Color, float Thickness);
};
