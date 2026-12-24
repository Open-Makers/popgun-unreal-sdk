#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "SpaceArenaHud.generated.h"

class ASpaceArenaPawn;
class UFont;
class UPopgunClientComponent;

UCLASS()
class SPACEARENA_API ASpaceArenaHud : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;

private:
	void DrawTopLeftPanel(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font);
	void DrawCrosshair();
	void DrawVitals(const UPopgunClientComponent* Client, UFont* Font);
	void DrawTelemetry(const UPopgunClientComponent* Client, UFont* Font);
};
