#include "SpaceArenaHud.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaPawn.h"

void ASpaceArenaHud::DrawHUD()
{
	Super::DrawHUD();

	if (!Canvas || !GEngine)
	{
		return;
	}

	UFont* SmallFont = GEngine->GetSmallFont();
	const ASpaceArenaPawn* Pawn = Cast<ASpaceArenaPawn>(GetOwningPawn());
	const UPopgunClientComponent* Client = Pawn ? Pawn->GetPopgunClient() : nullptr;

	DrawCrosshair();
	if (Pawn && Client && SmallFont)
	{
		DrawTopLeftPanel(Pawn, Client, SmallFont);
		DrawVitals(Client, SmallFont);
		if (Pawn->IsTelemetryVisible())
		{
			DrawTelemetry(Client, SmallFont);
		}
	}
}

void ASpaceArenaHud::DrawTopLeftPanel(const ASpaceArenaPawn* Pawn, const UPopgunClientComponent* Client, UFont* Font)
{
	DrawRect(FLinearColor(0.02f, 0.04f, 0.08f, 0.72f), 16.0f, 16.0f, 640.0f, 102.0f);

	const FString Line1 = FString::Printf(
		TEXT("Server: %s | %s"),
		*Pawn->GetServerAddress(),
		*Client->GetStatusText()
	);
	const FString Line2 = FString::Printf(
		TEXT("Pilot: %lld | [B] Bots: %d | [V] Cam: %s | [Tab] Mouse: %s"),
		Client->GetLocalPlayerId(),
		Client->GetBotCount(),
		Pawn->IsCockpitCamera() ? TEXT("Cockpit") : TEXT("Chase"),
		Pawn->IsMouseCaptured() ? TEXT("Locked") : TEXT("Free")
	);
	const FString Line3 = TEXT("WASD+Space/Ctrl Thrust | Mouse+Q/E Rotate | Shift Boost | Alt Drift");
	const FString Line4 = TEXT("LMB/F Laser | RMB/G Missile | V Cam | Enter Reconnect | Tab Mouse | F3 Net");

	DrawText(Line1, FLinearColor(0.85f, 0.96f, 1.0f), 28.0f, 24.0f, Font, 1.1f);
	DrawText(Line2, FLinearColor(0.75f, 0.88f, 0.98f), 28.0f, 46.0f, Font, 1.05f);
	DrawText(Line3, FLinearColor(0.65f, 0.74f, 0.84f), 28.0f, 70.0f, Font, 1.0f);
	DrawText(Line4, FLinearColor(0.65f, 0.74f, 0.84f), 28.0f, 90.0f, Font, 1.0f);
}

void ASpaceArenaHud::DrawCrosshair()
{
	const float CenterX = Canvas->SizeX * 0.5f;
	const float CenterY = Canvas->SizeY * 0.5f;
	const float Gap = 6.0f;
	const float Arm = 14.0f;
	const FLinearColor Color(0.20f, 0.95f, 1.0f, 0.90f);

	DrawLine(CenterX - Gap - Arm, CenterY, CenterX - Gap, CenterY, Color, 1.5f);
	DrawLine(CenterX + Gap, CenterY, CenterX + Gap + Arm, CenterY, Color, 1.5f);
	DrawLine(CenterX, CenterY - Gap - Arm, CenterX, CenterY - Gap, Color, 1.5f);
	DrawLine(CenterX, CenterY + Gap, CenterX, CenterY + Gap + Arm, Color, 1.5f);
}

void ASpaceArenaHud::DrawVitals(const UPopgunClientComponent* Client, UFont* Font)
{
	FPopgunEntity LocalEntity;
	if (!Client->TryGetLocalEntity(LocalEntity))
	{
		return;
	}

	const float BarWidth = 260.0f;
	const float BarHeight = 14.0f;
	const float PanelWidth = BarWidth + 24.0f;
	const float PanelHeight = 68.0f;
	const float PanelX = (Canvas->SizeX - PanelWidth) * 0.5f;
	const float PanelY = Canvas->SizeY - PanelHeight - 24.0f;

	DrawRect(FLinearColor(0.02f, 0.04f, 0.08f, 0.72f), PanelX, PanelY, PanelWidth, PanelHeight);

	const float HullRatio = FMath::Clamp(LocalEntity.Hp / 100.0f, 0.0f, 1.0f);
	const float ShieldRatio = FMath::Clamp(LocalEntity.Shield / 100.0f, 0.0f, 1.0f);

	const FLinearColor HullColor = HullRatio > 0.5f
		? FLinearColor(0.20f, 0.85f, 0.45f)
		: (HullRatio > 0.25f ? FLinearColor(0.95f, 0.70f, 0.15f) : FLinearColor(0.95f, 0.25f, 0.20f));

	const float BarX = PanelX + 12.0f;
	DrawRect(FLinearColor(0.12f, 0.16f, 0.22f, 0.90f), BarX, PanelY + 12.0f, BarWidth, BarHeight);
	DrawRect(HullColor, BarX, PanelY + 12.0f, BarWidth * HullRatio, BarHeight);
	DrawText(
		FString::Printf(TEXT("HULL %.0f"), LocalEntity.Hp),
		FLinearColor::White,
		BarX + 6.0f,
		PanelY + 11.0f,
		Font,
		0.95f
	);

	DrawRect(FLinearColor(0.12f, 0.16f, 0.22f, 0.90f), BarX, PanelY + 38.0f, BarWidth, BarHeight);
	DrawRect(FLinearColor(0.15f, 0.75f, 1.0f), BarX, PanelY + 38.0f, BarWidth * ShieldRatio, BarHeight);
	DrawText(
		FString::Printf(TEXT("SHIELD %.0f"), LocalEntity.Shield),
		FLinearColor::White,
		BarX + 6.0f,
		PanelY + 37.0f,
		Font,
		0.95f
	);
}

void ASpaceArenaHud::DrawTelemetry(const UPopgunClientComponent* Client, UFont* Font)
{
	const FPopgunNetStats Stats = Client->GetNetStats();
	const TArray<FPopgunEntity> Entities = Client->GetEntities();

	const float PanelWidth = 260.0f;
	const float PanelHeight = 152.0f;
	const float PanelX = Canvas->SizeX - PanelWidth - 16.0f;
	const float PanelY = 16.0f;

	DrawRect(FLinearColor(0.02f, 0.04f, 0.08f, 0.76f), PanelX, PanelY, PanelWidth, PanelHeight);

	const FLinearColor LabelColor(0.80f, 0.92f, 1.0f);
	DrawText(FString::Printf(TEXT("RTT: %.1f ms"), Stats.RttMs), LabelColor, PanelX + 12.0f, PanelY + 10.0f, Font, 1.0f);
	DrawText(FString::Printf(TEXT("Loss: %.2f%%"), Stats.PacketLoss * 100.0), LabelColor, PanelX + 12.0f, PanelY + 30.0f, Font, 1.0f);
	DrawText(FString::Printf(TEXT("Rx/Tx: %.1f / %.1f kbps"), Stats.RxKbps, Stats.TxKbps), LabelColor, PanelX + 12.0f, PanelY + 50.0f, Font, 1.0f);
	DrawText(FString::Printf(TEXT("Snap/In: %.1f / %.1f Hz"), Stats.SnapshotHz, Stats.InputHz), LabelColor, PanelX + 12.0f, PanelY + 70.0f, Font, 1.0f);
	DrawText(FString::Printf(TEXT("Server Tick: %d Hz"), Stats.ServerTickHz), LabelColor, PanelX + 12.0f, PanelY + 90.0f, Font, 1.0f);
	DrawText(FString::Printf(TEXT("Tick: %lld"), Stats.SnapshotTick), LabelColor, PanelX + 12.0f, PanelY + 110.0f, Font, 1.0f);
	DrawText(FString::Printf(TEXT("Entities: %d"), Entities.Num()), LabelColor, PanelX + 12.0f, PanelY + 130.0f, Font, 1.0f);
}
