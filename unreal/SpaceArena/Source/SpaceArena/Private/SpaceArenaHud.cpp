#include "SpaceArenaHud.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

namespace
{
	constexpr float GravidarRangeCm = 60000.0f; // 600 m radar range
	const FLinearColor GaugeBackingColor(0.012f, 0.020f, 0.038f, 0.90f);
	const FLinearColor TextShadowColor(0.0f, 0.0f, 0.0f, 0.95f);
}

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

	if (!Pawn || !Client || !SmallFont)
	{
		return;
	}

	const float S = FMath::Clamp(Canvas->SizeY / 1080.0f, 0.75f, 2.4f);

	if (Pawn->IsMenuVisible())
	{
		if (Pawn->IsTelemetryVisible())
		{
			DrawTelemetry(Pawn, Client, SmallFont, S);
		}
		return;
	}

	// 1. Screen Vignettes
	DrawScreenVignettes(Pawn, S);

	// 2. 3D World Target Brackets, Ballistic Lead Pip & Missile Lock Reticle
	DrawTargetBracketsAndLeadPip(Pawn, Client, SmallFont, S);

	// 3. 1st-Person Cockpit Canopy & Instrument Console (when in cockpit view)
	if (Pawn->IsCockpitView())
	{
		DrawCockpitOverlay(Pawn, Client, SmallFont, S);
	}

	// 4. Center Tactical Ring, Radar Pips & Crosshair
	DrawCenterReticle(Pawn, GetOwningPlayerController(), Client);

	// 5. Flight Gauges (Chase mode) & Top-Center Tactical Bar
	if (!Pawn->IsCockpitView())
	{
		DrawChaseGauges(Pawn, Client, SmallFont, S);
		const float RadarCx = Canvas->SizeX - 155.0f * S;
		const float RadarCy = Canvas->SizeY - 120.0f * S;
		DrawGravidar(Pawn, Client, SmallFont, RadarCx, RadarCy, S);
	}
	DrawTopBar(Pawn, Client, SmallFont, S);

	// 6. Status & Warning Banners
	DrawStatusBanners(Pawn, Client, SmallFont, S);

	// 7. F3 Telemetry Overlay
	if (Pawn->IsTelemetryVisible())
	{
		DrawTelemetry(Pawn, Client, SmallFont, S);
	}
}

void ASpaceArenaHud::DrawDiamond(float Cx, float Cy, float Radius, const FLinearColor& Color, float Thickness)
{
	DrawLine(Cx, Cy - Radius, Cx + Radius, Cy, Color, Thickness);
	DrawLine(Cx + Radius, Cy, Cx, Cy + Radius, Color, Thickness);
	DrawLine(Cx, Cy + Radius, Cx - Radius, Cy, Color, Thickness);
	DrawLine(Cx - Radius, Cy, Cx, Cy - Radius, Color, Thickness);
}

void ASpaceArenaHud::DrawBoxOutline(float X, float Y, float W, float H, const FLinearColor& Color, float Thickness)
{
	DrawLine(X, Y, X + W, Y, Color, Thickness);
	DrawLine(X + W, Y, X + W, Y + H, Color, Thickness);
	DrawLine(X + W, Y + H, X, Y + H, Color, Thickness);
	DrawLine(X, Y + H, X, Y, Color, Thickness);
}

void ASpaceArenaHud::DrawProgressBar(
	float X, float Y, float W, float H, float Ratio,
	const FLinearColor& Fill, const FLinearColor& Bg, const FLinearColor& Border, float S
)
{
	const float Clamped = FMath::Clamp(Ratio, 0.0f, 1.0f);
	DrawRect(Bg, X, Y, W, H);
	if (Clamped > 0.001f)
	{
		const float FillW = W * Clamped;
		const FLinearColor DeepFill(Fill.R * 0.52f, Fill.G * 0.52f, Fill.B * 0.52f, 0.72f);
		DrawRect(DeepFill, X, Y, FillW, H);

		const float CapW = FMath::Min(2.0f * S, FillW);
		const FLinearColor CapColor(Fill.R, Fill.G, Fill.B, 0.98f);
		DrawRect(CapColor, X + FillW - CapW, Y, CapW, H);
	}
	DrawBoxOutline(X, Y, W, H, Border, FMath::Max(1.0f, 1.2f * S));
}

void ASpaceArenaHud::DrawEllipseOutline(
	float Cx, float Cy, float Rx, float Ry, int32 Segments,
	const FLinearColor& Color, float Thickness
)
{
	const float Step = (2.0f * PI) / static_cast<float>(Segments);
	float PrevX = Cx + Rx;
	float PrevY = Cy;
	for (int32 i = 1; i <= Segments; ++i)
	{
		const float A = Step * static_cast<float>(i);
		const float Nx = Cx + FMath::Cos(A) * Rx;
		const float Ny = Cy + FMath::Sin(A) * Ry;
		DrawLine(PrevX, PrevY, Nx, Ny, Color, Thickness);
		PrevX = Nx;
		PrevY = Ny;
	}
}

void ASpaceArenaHud::DrawScreenVignettes(const ASpaceArenaPawn* Pawn, float S)
{
	const float W = Canvas->SizeX;
	const float H = Canvas->SizeY;
	const float Edge = 28.0f * S;

	// Shield hit cyan flash
	const float Shd = Pawn->GetShieldFlashAlpha();
	if (Shd > 0.01f)
	{
		const FLinearColor C(0.18f, 0.86f, 1.0f, Shd * 0.34f);
		DrawRect(C, 0.0f, 0.0f, W, Edge);
		DrawRect(C, 0.0f, H - Edge, W, Edge);
		DrawRect(C, 0.0f, Edge, Edge, H - Edge * 2.0f);
		DrawRect(C, W - Edge, Edge, Edge, H - Edge * 2.0f);
	}

	// Hull hit crimson flash
	const float Dmg = Pawn->GetDamageFlashAlpha();
	if (Dmg > 0.01f)
	{
		const FLinearColor C(1.0f, 0.14f, 0.14f, Dmg * 0.42f);
		const float Thick = 34.0f * S;
		DrawRect(C, 0.0f, 0.0f, W, Thick);
		DrawRect(C, 0.0f, H - Thick, W, Thick);
		DrawRect(C, 0.0f, Thick, Thick, H - Thick * 2.0f);
		DrawRect(C, W - Thick, Thick, Thick, H - Thick * 2.0f);
	}

	// Repair beacon emerald tint
	const float Heal = Pawn->GetBeaconHealFlashAlpha();
	if (Heal > 0.01f)
	{
		const FLinearColor C(0.16f, 1.0f, 0.56f, Heal * 0.24f);
		DrawRect(C, 0.0f, 0.0f, W, 18.0f * S);
		DrawRect(C, 0.0f, H - 18.0f * S, W, 18.0f * S);
	}

	// Speed lines during Afterburner Boost or Gate Overdrive
	const bool bFast = Pawn->IsBoosting() || Pawn->GetOverdriveTimer() > 0.0f;
	if (bFast)
	{
		const float Cx = W * 0.5f;
		const float Cy = H * 0.5f;
		const FLinearColor LineCol = (Pawn->GetOverdriveTimer() > 0.0f)
			? FLinearColor(1.0f, 0.85f, 0.25f, 0.36f)
			: FLinearColor(0.24f, 0.90f, 1.0f, 0.26f);
		const float Time = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
		for (int32 i = 0; i < 16; ++i)
		{
			const float Angle = (static_cast<float>(i) / 16.0f) * 2.0f * PI + FMath::Sin(Time * 3.0f + i) * 0.04f;
			const float InnerR = (380.0f + FMath::Fmod(Time * 420.0f + i * 73.0f, 120.0f)) * S;
			const float OuterR = InnerR + 140.0f * S;
			DrawLine(
				Cx + FMath::Cos(Angle) * InnerR, Cy + FMath::Sin(Angle) * InnerR * 0.65f,
				Cx + FMath::Cos(Angle) * OuterR, Cy + FMath::Sin(Angle) * OuterR * 0.65f,
				LineCol, 1.5f * S
			);
		}
	}
}

void ASpaceArenaHud::DrawTargetBracketsAndLeadPip(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	APlayerController* PC = GetOwningPlayerController();
	if (!PC)
	{
		return;
	}

	FVector CamLoc;
	FRotator CamRot;
	PC->GetPlayerViewPoint(CamLoc, CamRot);
	const FRotationMatrix CamMat(CamRot);
	const FVector CamForward = CamMat.GetUnitAxis(EAxis::X);
	const FVector CamRight = CamMat.GetUnitAxis(EAxis::Y);
	const FVector CamUp = CamMat.GetUnitAxis(EAxis::Z);

	const float HalfW = Canvas->SizeX * 0.5f;
	const float HalfH = Canvas->SizeY * 0.5f;
	const float Margin = 48.0f * S;
	const int64 LockedId = Pawn->GetLockedTargetId();
	const float Time = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
	bool bAnySnappedToLead = false;
	int64 SnappedTargetId = -1;
	Pawn->GetAimConvergenceWorld(nullptr, &bAnySnappedToLead, &SnappedTargetId);

	const TArray<FPopgunEntity> Entities = Client->GetEntities();
	for (const FPopgunEntity& Entity : Entities)
	{
		if (Entity.bIsOwn)
		{
			continue;
		}

		FDisplayedRemoteShip Disp;
		if (!Pawn->TryGetDisplayedRemoteShip(Entity.Id, Disp) || !Disp.bAlive)
		{
			continue;
		}

		const bool bFriendly = Disp.bIsFriendly;
		const bool bIsTarget = (Entity.Id == LockedId && !bFriendly);
		const float LockProg = bIsTarget ? Pawn->GetMissileLockProgress() : 0.0f;
		const bool bHasLock = (bIsTarget && LockProg >= 1.0f);
		const FVector ToTarget = Disp.PositionCm - CamLoc;
		const float DistCm = ToTarget.Size();
		const float DistM = DistCm * 0.01f;
		const float ForwardDot = FVector::DotProduct(CamForward, ToTarget);

		const FLinearColor TargetAmber(1.0f, 0.84f, 0.22f, 0.96f);
		const FLinearColor LockRed(1.0f, 0.20f, 0.18f, 0.98f);
		const FLinearColor MatchCyan(0.20f, 0.95f, 0.68f, 0.96f);
		const FLinearColor TargetAccent = bHasLock ? LockRed : TargetAmber;
		const FLinearColor Color = bFriendly
			? FLinearColor(0.22f, 0.96f, 0.58f, 0.92f)
			: (bIsTarget ? TargetAccent : FLinearColor(1.0f, 0.44f, 0.24f, 0.85f));

		bool bOnScreen = false;
		FVector Projected = FVector::ZeroVector;
		if (ForwardDot > 0.0f)
		{
			Projected = Canvas->Project(Disp.PositionCm);
			bOnScreen = Projected.X >= Margin && Projected.X <= Canvas->SizeX - Margin
				&& Projected.Y >= Margin && Projected.Y <= Canvas->SizeY - Margin;
		}

		if (bOnScreen)
		{
			const float HalfBox = FMath::Clamp((3400.0f / FMath::Max(DistM, 55.0f)) * S, 16.0f * S, 40.0f * S);
			const float Corner = HalfBox * 0.42f;
			const float X = Projected.X;
			const float Y = Projected.Y;
			const float Thick = (bIsTarget ? 2.2f : 1.5f) * S;

			// 4-corner tactical bracket
			DrawLine(X - HalfBox, Y - HalfBox, X - HalfBox + Corner, Y - HalfBox, Color, Thick);
			DrawLine(X - HalfBox, Y - HalfBox, X - HalfBox, Y - HalfBox + Corner, Color, Thick);
			DrawLine(X + HalfBox, Y - HalfBox, X + HalfBox - Corner, Y - HalfBox, Color, Thick);
			DrawLine(X + HalfBox, Y - HalfBox, X + HalfBox, Y - HalfBox + Corner, Color, Thick);
			DrawLine(X - HalfBox, Y + HalfBox, X - HalfBox + Corner, Y + HalfBox, Color, Thick);
			DrawLine(X - HalfBox, Y + HalfBox, X - HalfBox, Y + HalfBox - Corner, Color, Thick);
			DrawLine(X + HalfBox, Y + HalfBox, X + HalfBox - Corner, Y + HalfBox, Color, Thick);
			DrawLine(X + HalfBox, Y + HalfBox, X + HalfBox, Y + HalfBox - Corner, Color, Thick);

			// Outer second corner bracket on selected hostile so it stands out unmistakably
			if (bIsTarget)
			{
				const float PulseScale = bHasLock ? (1.0f + FMath::Sin(Time * 14.0f) * 0.08f) : 1.0f;
				const float OuterHalf = (HalfBox + 5.0f * S) * PulseScale;
				const float OuterCorner = OuterHalf * 0.36f;
				const float OuterThick = 2.4f * S;
				DrawLine(X - OuterHalf, Y - OuterHalf, X - OuterHalf + OuterCorner, Y - OuterHalf, TargetAccent, OuterThick);
				DrawLine(X - OuterHalf, Y - OuterHalf, X - OuterHalf, Y - OuterHalf + OuterCorner, TargetAccent, OuterThick);
				DrawLine(X + OuterHalf, Y - OuterHalf, X + OuterHalf - OuterCorner, Y - OuterHalf, TargetAccent, OuterThick);
				DrawLine(X + OuterHalf, Y - OuterHalf, X + OuterHalf, Y - OuterHalf + OuterCorner, TargetAccent, OuterThick);
				DrawLine(X - OuterHalf, Y + OuterHalf, X - OuterHalf + OuterCorner, Y + OuterHalf, TargetAccent, OuterThick);
				DrawLine(X - OuterHalf, Y + OuterHalf, X - OuterHalf, Y + OuterHalf - OuterCorner, TargetAccent, OuterThick);
				DrawLine(X + OuterHalf, Y + OuterHalf, X + OuterHalf - OuterCorner, Y + OuterHalf, TargetAccent, OuterThick);
				DrawLine(X + OuterHalf, Y + OuterHalf, X + OuterHalf, Y + OuterHalf - OuterCorner, TargetAccent, OuterThick);
			}

			// Shield + Hull mini-bars above bracket
			const float MiniW = HalfBox * 2.0f;
			const float BarH = 4.0f * S;
			const float HpRatio = FMath::Clamp(Disp.Hp / 100.0f, 0.0f, 1.0f);
			const float ShRatio = FMath::Clamp(Disp.Shield / 100.0f, 0.0f, 1.0f);
			DrawRect(GaugeBackingColor, X - HalfBox, Y - HalfBox - 13.0f * S, MiniW, BarH);
			DrawRect(FLinearColor(0.20f, 0.84f, 1.0f, 0.95f), X - HalfBox, Y - HalfBox - 13.0f * S, MiniW * ShRatio, BarH);
			DrawRect(GaugeBackingColor, X - HalfBox, Y - HalfBox - 7.5f * S, MiniW, BarH);
			DrawRect(Color, X - HalfBox, Y - HalfBox - 7.5f * S, MiniW * HpRatio, BarH);

			// Selected target callout above mini-bars + speed/match below bracket
			if (bIsTarget)
			{
				const FString TargetLabel = FString::Printf(TEXT("[TGT] %s  %.0fm"), *Pawn->GetRemoteShipDisplayName(Entity.Id), DistM);
				DrawText(TargetLabel, TextShadowColor, X - HalfBox + 1.0f, Y - HalfBox - 29.0f * S + 1.0f, Font, 0.90f * S);
				DrawText(TargetLabel, TargetAccent, X - HalfBox, Y - HalfBox - 29.0f * S, Font, 0.90f * S);

				const float TargetSpdMps = Disp.VelocityCm.ContainsNaN() ? 0.0f : (Disp.VelocityCm.Size() * 0.01f);
				const bool bMatched = Pawn->IsMatchingTargetSpeed();
				const FString SpdLabel = bMatched
					? FString::Printf(TEXT("%.0f m/s [MATCH]"), TargetSpdMps)
					: FString::Printf(TEXT("%.0f m/s"), TargetSpdMps);
				const FLinearColor SpdCol = bMatched ? MatchCyan : TargetAccent;
				DrawText(SpdLabel, TextShadowColor, X - HalfBox + 1.0f, Y + HalfBox + 7.0f * S + 1.0f, Font, 0.88f * S);
				DrawText(SpdLabel, SpdCol, X - HalfBox, Y + HalfBox + 7.0f * S, Font, 0.88f * S);
			}
			else
			{
				const FString Label = FString::Printf(TEXT("%.0fm"), DistM);
				DrawText(Label, TextShadowColor, X - HalfBox + 1.0f, Y + HalfBox + 4.0f * S + 1.0f, Font, 0.90f * S);
				DrawText(Label, Color, X - HalfBox, Y + HalfBox + 4.0f * S, Font, 0.90f * S);
			}

			// Unified Ballistic Lead Pip + Missile Lock Diamond on selected or magnet-snapped hostile
			const bool bSnappedToThisShip = (bAnySnappedToLead && Entity.Id == SnappedTargetId && !bFriendly);
			if (bIsTarget || bSnappedToThisShip)
			{
				const bool bSnappedToLead = bSnappedToThisShip;
				const FVector LeadWorld = Pawn->ComputeTargetLeadPosition(Disp.PositionCm, Disp.VelocityCm);
				if (!LeadWorld.ContainsNaN() && FVector::DotProduct(CamForward, LeadWorld - CamLoc) > 100.0f)
				{
					const FVector LeadProj = Canvas->Project(LeadWorld);
					const FLinearColor PipOutline(0.0f, 0.0f, 0.0f, 0.92f);
					const FLinearColor PipColor = bSnappedToLead
						? FLinearColor(0.55f, 1.0f, 0.30f, 1.0f)
						: FLinearColor(0.32f, 1.0f, 0.42f, 0.98f);
					const FLinearColor PipAmber = bSnappedToLead
						? FLinearColor(1.0f, 0.94f, 0.32f, 1.0f)
						: FLinearColor(1.0f, 0.82f, 0.24f, 0.96f);

					// Subtle leader line from target box to lead pip
					const FVector2D Start2D(X, Y);
					const FVector2D End2D(LeadProj.X, LeadProj.Y);
					const float SegDist = FVector2D::Distance(Start2D, End2D);
					if (SegDist > 12.0f * S)
					{
						DrawLine(Start2D.X, Start2D.Y, End2D.X, End2D.Y, FLinearColor(0.32f, 1.0f, 0.42f, 0.34f), 1.3f * S);
					}

					// High-contrast dark backing outline + crisp open ring & crosshair ticks
					const float PipR = (bSnappedToLead ? 13.0f : 10.0f) * S;
					const float TickIn = PipR + 2.0f * S;
					const float TickOut = PipR + 6.0f * S;
					DrawEllipseOutline(LeadProj.X, LeadProj.Y, PipR, PipR, 20, PipOutline, (bSnappedToLead ? 4.8f : 4.2f) * S);
					DrawEllipseOutline(LeadProj.X, LeadProj.Y, PipR, PipR, 20, PipColor, (bSnappedToLead ? 2.6f : 2.0f) * S);
					DrawLine(LeadProj.X - TickOut, LeadProj.Y, LeadProj.X - TickIn, LeadProj.Y, PipAmber, 1.8f * S);
					DrawLine(LeadProj.X + TickIn, LeadProj.Y, LeadProj.X + TickOut, LeadProj.Y, PipAmber, 1.8f * S);
					DrawLine(LeadProj.X, LeadProj.Y - TickOut, LeadProj.X, LeadProj.Y - TickIn, PipAmber, 1.8f * S);
					DrawLine(LeadProj.X, LeadProj.Y + TickIn, LeadProj.X, LeadProj.Y + TickOut, PipAmber, 1.8f * S);
					const float DotHalf = (bSnappedToLead ? 2.6f : 1.5f) * S;
					DrawRect(PipOutline, LeadProj.X - (DotHalf + 1.0f * S), LeadProj.Y - (DotHalf + 1.0f * S), (DotHalf + 1.0f * S) * 2.0f, (DotHalf + 1.0f * S) * 2.0f);
					DrawRect(PipAmber, LeadProj.X - DotHalf, LeadProj.Y - DotHalf, DotHalf * 2.0f, DotHalf * 2.0f);
				}

				// Missile lock diamond
				if (LockProg > 0.02f)
				{
					if (bHasLock)
					{
						const float Pulse = 1.0f + FMath::Sin(Time * 14.0f) * 0.10f;
						DrawDiamond(X, Y, (HalfBox + 11.0f * S) * Pulse, LockRed, 2.4f * S);
						DrawDiamond(X, Y, (HalfBox + 17.0f * S) * Pulse, FLinearColor(1.0f, 0.40f, 0.20f, 0.85f), 1.6f * S);
						DrawText(TEXT("MISSILE LOCK"), LockRed, X - 44.0f * S, Y - HalfBox - 46.0f * S, Font, 0.95f * S);
					}
					else
					{
						const float LockR = FMath::Lerp(HalfBox + 38.0f * S, HalfBox + 11.0f * S, LockProg);
						const FLinearColor LockOrange(1.0f, 0.68f, 0.16f, 0.92f);
						DrawDiamond(X, Y, LockR, LockOrange, 2.0f * S);
						DrawText(
							FString::Printf(TEXT("LOCK %.0f%%"), LockProg * 100.0f),
							LockOrange, X - 30.0f * S, Y - HalfBox - 46.0f * S, Font, 0.85f * S
						);
					}
				}
			}
		}
		else if (!bFriendly)
		{
			// Off-screen hostile directional chevron clamped to screen border
			FVector2D Dir2D(
				FVector::DotProduct(ToTarget, CamRight),
				-FVector::DotProduct(ToTarget, CamUp)
			);
			if (Dir2D.SizeSquared() < 1e-4f)
			{
				Dir2D = FVector2D(0.0f, -1.0f);
			}
			Dir2D.Normalize();

			const float MaxX = HalfW - Margin;
			const float MaxY = HalfH - Margin;
			const float ScaleX = (FMath::Abs(Dir2D.X) > 1e-4f) ? (MaxX / FMath::Abs(Dir2D.X)) : 1e9f;
			const float ScaleY = (FMath::Abs(Dir2D.Y) > 1e-4f) ? (MaxY / FMath::Abs(Dir2D.Y)) : 1e9f;
			const float EdgeT = FMath::Min(ScaleX, ScaleY);

			const FVector2D EdgePos(HalfW + Dir2D.X * EdgeT, HalfH + Dir2D.Y * EdgeT);
			const FVector2D Perp(-Dir2D.Y, Dir2D.X);
			const FVector2D Tip = EdgePos + Dir2D * (12.0f * S);
			const FVector2D Left = EdgePos - Dir2D * (7.0f * S) + Perp * (8.0f * S);
			const FVector2D Right = EdgePos - Dir2D * (7.0f * S) - Perp * (8.0f * S);

			const FLinearColor ChevronCol = bIsTarget ? TargetAccent : Color;
			DrawLine(Tip.X, Tip.Y, Left.X, Left.Y, ChevronCol, (bIsTarget ? 2.6f : 2.2f) * S);
			DrawLine(Tip.X, Tip.Y, Right.X, Right.Y, ChevronCol, (bIsTarget ? 2.6f : 2.2f) * S);
			DrawLine(Left.X, Left.Y, Right.X, Right.Y, ChevronCol, 1.6f * S);

			if (bIsTarget)
			{
				if (bHasLock)
				{
					const float Pulse = 1.0f + FMath::Sin(Time * 14.0f) * 0.10f;
					DrawDiamond(EdgePos.X, EdgePos.Y, 15.0f * S * Pulse, LockRed, 2.2f * S);
				}
				else
				{
					DrawDiamond(EdgePos.X, EdgePos.Y, 13.0f * S, FLinearColor(1.0f, 0.84f, 0.22f, 0.94f), 2.0f * S);
				}

				const FString EdgeLabel = bHasLock
					? FString::Printf(TEXT("[LOCK] %s %.0fm"), *Pawn->GetRemoteShipDisplayName(Entity.Id), DistM)
					: FString::Printf(TEXT("[TGT] %s %.0fm"), *Pawn->GetRemoteShipDisplayName(Entity.Id), DistM);
				float TextW = 0.0f;
				float TextH = 0.0f;
				Canvas->StrLen(Font, EdgeLabel, TextW, TextH);
				const float LabelScale = 0.85f * S;
				const float ScaledW = TextW * LabelScale;
				const float ScaledH = TextH * LabelScale;
				const float TextX = FMath::Clamp(EdgePos.X - ScaledW * 0.5f, 14.0f * S, Canvas->SizeX - ScaledW - 14.0f * S);
				const float TextY = FMath::Clamp(EdgePos.Y + 14.0f * S, 14.0f * S, Canvas->SizeY - ScaledH - 14.0f * S);
				const FLinearColor LabelCol = bHasLock ? LockRed : FLinearColor(1.0f, 0.84f, 0.22f, 0.94f);
				DrawText(EdgeLabel, TextShadowColor, TextX + 1.0f, TextY + 1.0f, Font, LabelScale);
				DrawText(EdgeLabel, LabelCol, TextX, TextY, Font, LabelScale);
			}
			else
			{
				DrawText(FString::Printf(TEXT("%.0fm"), DistM), Color, EdgePos.X - 18.0f * S, EdgePos.Y + 11.0f * S, Font, 0.85f * S);
			}
		}
	}
}

void ASpaceArenaHud::DrawCockpitOverlay(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const float W = Canvas->SizeX;
	const float H = Canvas->SizeY;
	const FVector2D Sway = Pawn->GetCockpitSwayPx() * S;

	const FLinearColor StrutDark(0.05f, 0.08f, 0.14f, 0.94f);
	const FLinearColor StrutTrim(0.18f, 0.86f, 1.0f, 0.55f);
	const FLinearColor DashBg(0.03f, 0.06f, 0.11f, 0.92f);
	const FLinearColor MfdBg(0.02f, 0.05f, 0.10f, 0.90f);
	const FLinearColor MfdBorder(0.18f, 0.84f, 1.0f, 0.65f);

	const float DashTopY = H * 0.77f + Sway.Y;

	// Left & Right Canopy A-Pillar Struts sloping from top corners down to dashboard
	const float TopLeftX = W * 0.10f + Sway.X * 0.6f;
	const float BotLeftX = W * 0.02f + Sway.X;
	const float TopRightX = W * 0.90f + Sway.X * 0.6f;
	const float BotRightX = W * 0.98f + Sway.X;

	DrawLine(TopLeftX, 0.0f, BotLeftX, DashTopY, StrutDark, 26.0f * S);
	DrawLine(TopLeftX + 13.0f * S, 0.0f, BotLeftX + 13.0f * S, DashTopY, StrutTrim, 2.0f * S);

	DrawLine(TopRightX, 0.0f, BotRightX, DashTopY, StrutDark, 26.0f * S);
	DrawLine(TopRightX - 13.0f * S, 0.0f, BotRightX - 13.0f * S, DashTopY, StrutTrim, 2.0f * S);

	// Top canopy crossbar with subtle reflection arc
	DrawRect(StrutDark, 0.0f, 0.0f, W, 12.0f * S);
	DrawLine(TopLeftX, 12.0f * S, TopRightX, 12.0f * S, FLinearColor(0.20f, 0.88f, 1.0f, 0.22f), 1.5f * S);

	// Lower Dashboard Hull Deck
	DrawRect(DashBg, 0.0f, DashTopY, W, H - DashTopY);
	DrawLine(0.0f, DashTopY, W, DashTopY, StrutTrim, 2.2f * S);

	const float ShieldRatio = FMath::Clamp(Pawn->GetDisplayedPlayerShield() / 100.0f, 0.0f, 1.0f);
	const float HullRatio = FMath::Clamp(Pawn->GetDisplayedPlayerHp() / 100.0f, 0.0f, 1.0f);

	auto DrawGaugeText = [&](const FString& Str, const FLinearColor& Col, float Tx, float Ty, float Scale)
	{
		DrawText(Str, TextShadowColor, Tx + 1.0f, Ty + 1.0f, Font, Scale);
		DrawText(Str, Col, Tx, Ty, Font, Scale);
	};

	// Left MFD Panel: THROTTLE / BOOST / SPEED MATCH / TARGET
	const float MfdW = 310.0f * S;
	const float MfdH = H - DashTopY - 26.0f * S;
	const float LeftMfdX = W * 0.5f - 490.0f * S + Sway.X;
	const float MfdY = DashTopY + 14.0f * S;
	DrawRect(MfdBg, LeftMfdX, MfdY, MfdW, MfdH);
	DrawBoxOutline(LeftMfdX, MfdY, MfdW, MfdH, MfdBorder, 1.5f * S);

	const float Pad = 14.0f * S;
	const float BarW = MfdW - Pad * 2.0f;
	const float BarH = 14.0f * S;
	const float SpeedMs = Pawn->GetLocalVelocityCm().Size() * 0.01f;
	const bool bMatchingSpeed = Pawn->IsMatchingTargetSpeed();
	const int64 LockedId = Pawn->GetLockedTargetId();
	const float TargetSpdMps = Pawn->GetTargetSpeedMps();

	DrawGaugeText(TEXT("PROPULSION / TARGET"), FLinearColor(0.32f, 0.90f, 1.0f), LeftMfdX + Pad, MfdY + 8.0f * S, 0.92f * S);
	DrawProgressBar(
		LeftMfdX + Pad, MfdY + 32.0f * S, BarW, BarH,
		FMath::Abs(Pawn->GetEffectiveThrottle()),
		Pawn->IsBoosting()
			? FLinearColor(1.0f, 0.42f, 0.82f)
			: (bMatchingSpeed ? FLinearColor(0.20f, 0.95f, 0.68f, 0.96f) : FLinearColor(0.20f, 0.90f, 1.0f)),
		GaugeBackingColor, MfdBorder, S
	);
	DrawGaugeText(
		FString::Printf(
			TEXT("THR %.0f%% | SPD %.0f m/s%s%s"),
			Pawn->GetEffectiveThrottle() * 100.0f,
			SpeedMs,
			Pawn->IsBoosting() ? TEXT(" [AB]") : TEXT(""),
			bMatchingSpeed ? TEXT(" [MATCH]") : TEXT("")
		),
		FLinearColor::White, LeftMfdX + Pad, MfdY + 50.0f * S, 0.84f * S
	);

	float StatusFill = 0.0f;
	FLinearColor StatusColor(0.56f, 0.68f, 0.78f, 0.86f);
	FString StatusText = TEXT("TARGET [T]  NONE - PRESS [T]");
	if (bMatchingSpeed)
	{
		StatusFill = 1.0f;
		StatusColor = FLinearColor(0.20f, 0.95f, 0.68f, 0.96f);
		StatusText = FString::Printf(TEXT("SPEED MATCH [M] ON (%.0f m/s) [W/S]"), FMath::Max(0.0f, TargetSpdMps));
	}
	else if (LockedId >= 0)
	{
		StatusFill = 0.55f;
		StatusColor = FLinearColor(1.0f, 0.84f, 0.22f, 0.95f);
		StatusText = FString::Printf(TEXT("TARGET [T] %s (%.0f m/s) [M] MATCH"), *Pawn->GetRemoteShipDisplayName(LockedId), FMath::Max(0.0f, TargetSpdMps));
	}
	DrawProgressBar(
		LeftMfdX + Pad, MfdY + 78.0f * S, BarW, BarH,
		StatusFill, StatusColor,
		GaugeBackingColor, MfdBorder, S
	);
	DrawGaugeText(StatusText, StatusColor, LeftMfdX + Pad, MfdY + 96.0f * S, 0.80f * S);

	// Center Console Housing framing 3D Holographic Gravidar
	const float CenterW = 310.0f * S;
	const float CenterX = W * 0.5f - CenterW * 0.5f + Sway.X;
	DrawRect(MfdBg, CenterX, MfdY, CenterW, MfdH);
	DrawBoxOutline(CenterX, MfdY, CenterW, MfdH, MfdBorder, 1.5f * S);
	DrawGravidar(Pawn, Client, Font, W * 0.5f + Sway.X, MfdY + MfdH * 0.54f, S * 0.92f);

	// Right MFD Panel: SHIELD / HULL / MISSILES x4 / LOCK STATUS
	const float RightMfdX = W * 0.5f + 180.0f * S + Sway.X;
	DrawRect(MfdBg, RightMfdX, MfdY, MfdW, MfdH);
	DrawBoxOutline(RightMfdX, MfdY, MfdW, MfdH, MfdBorder, 1.5f * S);

	DrawGaugeText(TEXT("DEFENSE / ORDNANCE"), FLinearColor(0.32f, 0.90f, 1.0f), RightMfdX + Pad, MfdY + 8.0f * S, 0.92f * S);
	DrawProgressBar(
		RightMfdX + Pad, MfdY + 32.0f * S, BarW, BarH, ShieldRatio,
		FLinearColor(0.18f, 0.82f, 1.0f), GaugeBackingColor, MfdBorder, S
	);
	DrawGaugeText(FString::Printf(TEXT("SHLD %.0f%%"), ShieldRatio * 100.0f), FLinearColor::White, RightMfdX + Pad + 6.0f * S, MfdY + 31.0f * S, 0.82f * S);

	const FLinearColor HullCol = HullRatio > 0.5f
		? FLinearColor(0.22f, 0.92f, 0.54f)
		: (HullRatio > 0.25f ? FLinearColor(1.0f, 0.72f, 0.16f) : FLinearColor(1.0f, 0.22f, 0.22f));
	DrawProgressBar(
		RightMfdX + Pad, MfdY + 54.0f * S, BarW, BarH, HullRatio,
		HullCol, GaugeBackingColor, MfdBorder, S
	);
	DrawGaugeText(FString::Printf(TEXT("HULL %.0f%%"), HullRatio * 100.0f), FLinearColor::White, RightMfdX + Pad + 6.0f * S, MfdY + 53.0f * S, 0.82f * S);

	// 4 Missile Tubes
	const int32 Ammo = Pawn->GetMissileAmmo();
	const int32 MaxAmmo = Pawn->GetMaxMissiles();
	const float TubeGap = 6.0f * S;
	const float TubeW = (BarW - TubeGap * static_cast<float>(MaxAmmo - 1)) / static_cast<float>(FMath::Max(1, MaxAmmo));
	const float TubeY = MfdY + 80.0f * S;
	for (int32 i = 0; i < MaxAmmo; ++i)
	{
		const float Tx = RightMfdX + Pad + static_cast<float>(i) * (TubeW + TubeGap);
		const bool bReady = (i < Ammo);
		const float FillRatio = bReady ? 1.0f : ((i == Ammo) ? Pawn->GetMissileRegenProgress() : 0.0f);
		const FLinearColor TubeCol = bReady ? FLinearColor(1.0f, 0.62f, 0.16f) : FLinearColor(0.55f, 0.36f, 0.14f, 0.75f);
		DrawProgressBar(Tx, TubeY, TubeW, 12.0f * S, FillRatio, TubeCol, GaugeBackingColor, MfdBorder, S);
	}
	const FString LockStr = Pawn->IsMissileLocked()
		? TEXT("MISSILE LOCK READY [RMB]")
		: (Pawn->GetMissileLockProgress() > 0.05f ? TEXT("ACQUIRING LOCK...") : FString::Printf(TEXT("MISSILES %d/%d"), Ammo, MaxAmmo));
	DrawText(
		LockStr,
		Pawn->IsMissileLocked() ? FLinearColor(1.0f, 0.25f, 0.20f) : FLinearColor(0.95f, 0.80f, 0.45f),
		RightMfdX + Pad, TubeY + 18.0f * S, Font, 0.86f * S
	);
}

void ASpaceArenaHud::DrawCenterReticle(
	const ASpaceArenaPawn* Pawn,
	APlayerController* PC,
	const UPopgunClientComponent* Client
)
{
	(void)Client;
	if (!PC)
	{
		return;
	}

	FVector ViewLoc;
	FRotator ViewRot;
	PC->GetPlayerViewPoint(ViewLoc, ViewRot);
	const FQuat ViewQuat = ViewRot.Quaternion();
	const FVector CamFwd = ViewQuat.GetForwardVector();
	const FVector CamRight = ViewQuat.GetRightVector();
	const FVector CamUp = ViewQuat.GetUpVector();

	const float Cx = Canvas->SizeX * 0.5f;
	const float Cy = Canvas->SizeY * 0.5f;
	const float RingRadius = FMath::Clamp(Canvas->SizeY * 0.185f, 96.0f, 220.0f);

	// 1. Subtle central tactical ring + 4 cardinal hair ticks
	DrawEllipseOutline(Cx, Cy, RingRadius, RingRadius, 48, FLinearColor(0.70f, 0.88f, 1.0f, 0.16f), 1.1f);
	const FLinearColor CardinalCol(0.70f, 0.88f, 1.0f, 0.22f);
	DrawLine(Cx, Cy - RingRadius, Cx, Cy - RingRadius - 4.0f, CardinalCol, 1.1f);
	DrawLine(Cx, Cy + RingRadius, Cx, Cy + RingRadius + 4.0f, CardinalCol, 1.1f);
	DrawLine(Cx - RingRadius, Cy, Cx - RingRadius - 4.0f, Cy, CardinalCol, 1.1f);
	DrawLine(Cx + RingRadius, Cy, Cx + RingRadius + 4.0f, Cy, CardinalCol, 1.1f);

	// 2. Perimeter directional contact pips for off-ring / rear contacts
	TArray<FSpaceArenaRadarContact> Contacts;
	Pawn->GatherRadarContacts(Contacts);
	for (const FSpaceArenaRadarContact& Contact : Contacts)
	{
		const FVector Delta = Contact.WorldLocation - ViewLoc;
		if (Delta.SizeSquared() < 100.0f)
		{
			continue;
		}

		const float Rx = FVector::DotProduct(Delta, CamRight);
		const float Ry = -FVector::DotProduct(Delta, CamUp);
		const float Rz = FVector::DotProduct(Delta, CamFwd);

		if (Rz > 0.0f)
		{
			const FVector Proj = Canvas->Project(Contact.WorldLocation);
			if (FVector2D::Distance(FVector2D(Proj.X, Proj.Y), FVector2D(Cx, Cy)) < RingRadius * 0.92f)
			{
				continue;
			}
		}

		const float DirLen = FMath::Sqrt(Rx * Rx + Ry * Ry);
		const float Ux = (DirLen > 1e-3f) ? (Rx / DirLen) : 0.0f;
		const float Uy = (DirLen > 1e-3f) ? (Ry / DirLen) : -1.0f;
		const float Px = Cx + Ux * RingRadius;
		const float Py = Cy + Uy * RingRadius;

		if (Contact.bIsLocked && !Contact.bIsFriendly)
		{
			const FLinearColor LockCol(1.0f, 0.62f, 0.16f, 0.95f);
			const float Tx = -Uy;
			const float Ty = Ux;
			const float TipX = Px + Ux * 6.5f;
			const float TipY = Py + Uy * 6.5f;
			const float BaseX = Px - Ux * 1.0f;
			const float BaseY = Py - Uy * 1.0f;
			DrawLine(BaseX + Tx * 4.5f, BaseY + Ty * 4.5f, TipX, TipY, LockCol, 1.8f);
			DrawLine(BaseX - Tx * 4.5f, BaseY - Ty * 4.5f, TipX, TipY, LockCol, 1.8f);
			DrawLine(BaseX + Tx * 4.5f, BaseY + Ty * 4.5f, BaseX - Tx * 4.5f, BaseY - Ty * 4.5f, LockCol, 1.4f);
		}
		else if (!Contact.bIsFriendly)
		{
			DrawLine(Px, Py, Px + Ux * 5.0f, Py + Uy * 5.0f, FLinearColor(1.0f, 0.32f, 0.26f, 0.78f), 1.8f);
		}
		else
		{
			DrawLine(Px, Py, Px + Ux * 4.0f, Py + Uy * 4.0f, FLinearColor(0.28f, 0.92f, 0.68f, 0.60f), 1.5f);
		}
	}

	// 3. Minimal center crosshair + deflecting virtual-stick ring + auto-convergence diamond
	const float S = FMath::Clamp(Canvas->SizeY / 1080.0f, 0.75f, 2.4f);
	bool bSnappedToLead = false;
	const FVector ConvWorld = Pawn->GetAimConvergenceWorld(nullptr, &bSnappedToLead);
	FVector2D ConvScreen(Cx, Cy);
	if (!ConvWorld.ContainsNaN() && FVector::DotProduct(CamFwd, ConvWorld - ViewLoc) > 100.0f)
	{
		const FVector Proj = Canvas->Project(ConvWorld);
		ConvScreen = FVector2D(Proj.X, Proj.Y);
	}

	const FLinearColor ReticleCol = bSnappedToLead
		? FLinearColor(0.30f, 1.0f, 0.62f, 0.92f)
		: FLinearColor(0.82f, 0.95f, 1.0f, 0.78f);
	constexpr float Gap = 5.5f;
	constexpr float Len = 5.0f;
	DrawRect(ReticleCol, Cx - 1.0f, Cy - 1.0f, 2.0f, 2.0f);
	DrawLine(Cx - Gap - Len, Cy, Cx - Gap, Cy, ReticleCol, 1.3f);
	DrawLine(Cx + Gap, Cy, Cx + Gap + Len, Cy, ReticleCol, 1.3f);
	DrawLine(Cx, Cy - Gap - Len, Cx, Cy - Gap, ReticleCol, 1.3f);
	DrawLine(Cx, Cy + Gap, Cx, Cy + Gap + Len, ReticleCol, 1.3f);

	// Small high-contrast hollow deflecting ring driven by the same virtual stick vector as steering
	const FVector2D Stick = Pawn->GetVirtualSteerStick();
	const float StickRingR = FMath::Clamp(13.0f * S, 11.0f, 22.0f);
	const float MaxStickTravel = FMath::Max(0.0f, RingRadius - StickRingR - 4.0f * S);
	const float StickCx = Cx + static_cast<float>(Stick.X) * MaxStickTravel;
	const float StickCy = Cy - static_cast<float>(Stick.Y) * MaxStickTravel;
	DrawEllipseOutline(StickCx, StickCy, StickRingR, StickRingR, 28, FLinearColor(0.02f, 0.04f, 0.08f, 0.85f), 4.2f * S);
	DrawEllipseOutline(StickCx, StickCy, StickRingR, StickRingR, 28, FLinearColor(0.90f, 0.98f, 1.0f, 0.95f), 2.0f * S);

	if (bSnappedToLead || FVector2D::Distance(ConvScreen, FVector2D(Cx, Cy)) > 4.5f)
	{
		const float DiamondR = bSnappedToLead ? 7.5f : 5.5f;
		const FLinearColor ConvCol = bSnappedToLead
			? FLinearColor(0.30f, 1.0f, 0.62f, 0.95f)
			: FLinearColor(1.0f, 0.78f, 0.36f, 0.85f);
		DrawDiamond(ConvScreen.X, ConvScreen.Y, DiamondR, ConvCol, 1.6f);
	}

	// 4. Hitmarker X flash anchored at gun convergence point
	const float HitA = Pawn->GetHitmarkerAlpha();
	if (HitA > 0.02f)
	{
		const FLinearColor HitCol(1.0f, 0.35f, 0.18f, HitA);
		const float HIn = 7.0f * S;
		const float HOut = 19.0f * S;
		DrawLine(ConvScreen.X - HOut, ConvScreen.Y - HOut, ConvScreen.X - HIn, ConvScreen.Y - HIn, HitCol, 2.4f * S);
		DrawLine(ConvScreen.X + HOut, ConvScreen.Y - HOut, ConvScreen.X + HIn, ConvScreen.Y - HIn, HitCol, 2.4f * S);
		DrawLine(ConvScreen.X - HOut, ConvScreen.Y + HOut, ConvScreen.X - HIn, ConvScreen.Y + HIn, HitCol, 2.4f * S);
		DrawLine(ConvScreen.X + HOut, ConvScreen.Y + HOut, ConvScreen.X + HIn, ConvScreen.Y + HIn, HitCol, 2.4f * S);
	}
}

void ASpaceArenaHud::DrawChaseGauges(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const float ShieldRatio = FMath::Clamp(Pawn->GetDisplayedPlayerShield() / 100.0f, 0.0f, 1.0f);
	const float HullRatio = FMath::Clamp(Pawn->GetDisplayedPlayerHp() / 100.0f, 0.0f, 1.0f);

	auto DrawGaugeText = [&](const FString& Str, const FLinearColor& Col, float Tx, float Ty, float Scale)
	{
		DrawText(Str, TextShadowColor, Tx + 1.0f, Ty + 1.0f, Font, Scale);
		DrawText(Str, Col, Tx, Ty, Font, Scale);
	};

	const float PanelW = 290.0f * S;
	const float PanelH = 128.0f * S;
	const float PanelX = 24.0f * S;
	const float PanelY = Canvas->SizeY - PanelH - 42.0f * S;
	const FLinearColor Bg(0.03f, 0.05f, 0.11f, 0.84f);
	const FLinearColor Border(0.18f, 0.88f, 1.0f, 0.65f);

	DrawRect(Bg, PanelX, PanelY, PanelW, PanelH);
	DrawBoxOutline(PanelX, PanelY, PanelW, PanelH, Border, 1.4f * S);

	const float Pad = 14.0f * S;
	const float BarW = PanelW - Pad * 2.0f;
	const float BarH = 14.0f * S;

	// SHLD
	DrawProgressBar(PanelX + Pad, PanelY + 12.0f * S, BarW, BarH, ShieldRatio, FLinearColor(0.18f, 0.80f, 1.0f), GaugeBackingColor, Border, S);
	DrawGaugeText(FString::Printf(TEXT("SHLD  %.0f%%"), ShieldRatio * 100.0f), FLinearColor::White, PanelX + Pad + 6.0f * S, PanelY + 11.0f * S, 0.86f * S);

	// HULL
	const FLinearColor HullCol = HullRatio > 0.5f
		? FLinearColor(0.22f, 0.90f, 0.52f)
		: (HullRatio > 0.25f ? FLinearColor(0.98f, 0.72f, 0.16f) : FLinearColor(0.98f, 0.24f, 0.22f));
	DrawProgressBar(PanelX + Pad, PanelY + 34.0f * S, BarW, BarH, HullRatio, HullCol, GaugeBackingColor, Border, S);
	DrawGaugeText(FString::Printf(TEXT("HULL  %.0f%%"), HullRatio * 100.0f), FLinearColor::White, PanelX + Pad + 6.0f * S, PanelY + 33.0f * S, 0.86f * S);

	// THROTTLE + SPEED
	const float SpeedMs = Pawn->GetLocalVelocityCm().Size() * 0.01f;
	const bool bMatchingSpeed = Pawn->IsMatchingTargetSpeed();
	const int64 LockedId = Pawn->GetLockedTargetId();
	const float TargetSpdMps = Pawn->GetTargetSpeedMps();
	const FLinearColor ThrCol = Pawn->IsBoosting()
		? FLinearColor(1.0f, 0.35f, 0.78f)
		: (bMatchingSpeed ? FLinearColor(0.20f, 0.95f, 0.68f, 0.96f) : FLinearColor(0.24f, 0.92f, 1.0f));
	DrawProgressBar(PanelX + Pad, PanelY + 56.0f * S, BarW, BarH, FMath::Abs(Pawn->GetEffectiveThrottle()), ThrCol, GaugeBackingColor, Border, S);
	DrawGaugeText(
		FString::Printf(
			TEXT("THR %.0f%% | %.0f m/s%s%s"),
			Pawn->GetEffectiveThrottle() * 100.0f,
			SpeedMs,
			Pawn->IsBoosting() ? TEXT(" [BOOST]") : TEXT(""),
			bMatchingSpeed ? TEXT(" [MATCH]") : TEXT("")
		),
		FLinearColor::White, PanelX + Pad + 6.0f * S, PanelY + 55.0f * S, 0.80f * S
	);

	// SPEED MATCH [M] / TARGET [T]
	float MatchFill = 0.0f;
	FLinearColor MatchCol(0.56f, 0.68f, 0.78f, 0.86f);
	FString MatchText = TEXT("TARGET [T]  NONE - PRESS [T]");
	if (bMatchingSpeed)
	{
		MatchFill = 1.0f;
		MatchCol = FLinearColor(0.20f, 0.95f, 0.68f, 0.96f);
		MatchText = FString::Printf(TEXT("MATCH [M] ON (%.0f m/s) [W/S]"), FMath::Max(0.0f, TargetSpdMps));
	}
	else if (LockedId >= 0)
	{
		MatchFill = 0.55f;
		MatchCol = FLinearColor(1.0f, 0.84f, 0.22f, 0.95f);
		MatchText = FString::Printf(TEXT("TGT [T] %s (%.0f m/s) [M] MATCH"), *Pawn->GetRemoteShipDisplayName(LockedId), FMath::Max(0.0f, TargetSpdMps));
	}
	DrawProgressBar(PanelX + Pad, PanelY + 78.0f * S, BarW, BarH, MatchFill, MatchCol, GaugeBackingColor, Border, S);
	DrawGaugeText(MatchText, FLinearColor::White, PanelX + Pad + 6.0f * S, PanelY + 77.0f * S, 0.78f * S);

	// 4 MISSILE RACK TUBES
	const int32 Ammo = Pawn->GetMissileAmmo();
	const int32 MaxAmmo = Pawn->GetMaxMissiles();
	const float Gap = 5.0f * S;
	const float TubeW = (BarW - Gap * static_cast<float>(MaxAmmo - 1)) / static_cast<float>(FMath::Max(1, MaxAmmo));
	for (int32 i = 0; i < MaxAmmo; ++i)
	{
		const float Tx = PanelX + Pad + static_cast<float>(i) * (TubeW + Gap);
		const bool bReady = (i < Ammo);
		const float Ratio = bReady ? 1.0f : ((i == Ammo) ? Pawn->GetMissileRegenProgress() : 0.0f);
		DrawProgressBar(Tx, PanelY + 102.0f * S, TubeW, 12.0f * S, Ratio, bReady ? FLinearColor(1.0f, 0.62f, 0.16f) : FLinearColor(0.55f, 0.34f, 0.12f), GaugeBackingColor, Border, S);
	}

	// Bottom controls strip
	const bool bInvertY = Pawn->IsMouseYInverted();
	const FString Hint = bInvertY
		? TEXT("W/S Throttle | A/D Roll | T Target | M Match Speed | Shift Boost | LMB Lasers | RMB Missile | [I] Invert Y: ON | V View | Esc Menu")
		: TEXT("W/S Throttle | A/D Roll | T Target | M Match Speed | Shift Boost | LMB Lasers | RMB Missile | [I] Invert Y | V View | Esc Menu");
	const float HintW = FMath::Min(980.0f * S, Canvas->SizeX - 40.0f * S);
	const float HintH = 22.0f * S;
	const float HintX = (Canvas->SizeX - HintW) * 0.5f;
	const float HintY = Canvas->SizeY - HintH - 10.0f * S;
	DrawRect(FLinearColor(0.02f, 0.04f, 0.09f, 0.78f), HintX, HintY, HintW, HintH);
	DrawGaugeText(
		Hint,
		bInvertY ? FLinearColor(1.0f, 0.88f, 0.55f) : FLinearColor(0.78f, 0.88f, 0.96f),
		HintX + 16.0f * S, HintY + 4.0f * S, 0.86f * S
	);
}

void ASpaceArenaHud::DrawTopBar(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const bool bInvertY = Pawn->IsMouseYInverted();
	const float BarW = (bInvertY ? 780.0f : 680.0f) * S;
	const float BarH = 30.0f * S;
	const float BarX = (Canvas->SizeX - BarW) * 0.5f;
	const float BarY = 14.0f * S;

	DrawRect(FLinearColor(0.03f, 0.05f, 0.11f, 0.80f), BarX, BarY, BarW, BarH);
	DrawLine(BarX, BarY + BarH, BarX + BarW, BarY + BarH, FLinearColor(0.18f, 0.86f, 0.98f, 0.65f), 1.5f * S);

	const FLinearColor DotColor = Client->IsConnected()
		? FLinearColor(0.25f, 0.95f, 0.65f)
		: (Client->IsConnecting() ? FLinearColor(1.0f, 0.80f, 0.25f) : FLinearColor(0.95f, 0.30f, 0.30f));
	DrawRect(DotColor, BarX + 10.0f * S, BarY + 10.0f * S, 10.0f * S, 10.0f * S);

	const int32 OnlineShips = Client->GetEntities().Num();
	const FString Info = FString::Printf(
		TEXT("K/D %d-%d  |  SHIPS %d  |  BOTS %d  |  [V] %s%s  |  [F3] NET  |  [ESC] MENU"),
		Pawn->GetKills(),
		Pawn->GetDeaths(),
		OnlineShips,
		Client->GetBotCount(),
		Pawn->IsCockpitView() ? TEXT("COCKPIT") : TEXT("CHASE"),
		bInvertY ? TEXT("  |  [I] INV-Y") : TEXT("")
	);
	DrawText(Info, FLinearColor(0.88f, 0.96f, 1.0f), BarX + 28.0f * S, BarY + 7.0f * S, Font, 0.98f * S);
}

void ASpaceArenaHud::DrawGravidar(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float CenterX,
	float CenterY,
	float S
)
{
	const float Rx = 115.0f * S;
	const float Ry = 56.0f * S;
	const FLinearColor RingCol(0.18f, 0.86f, 1.0f, 0.45f);
	const FLinearColor DimRing(0.18f, 0.86f, 1.0f, 0.22f);

	// Elliptical tilted disc rings (250m & 500m) + axes + forward FOV V-lines
	DrawEllipseOutline(CenterX, CenterY, Rx, Ry, 36, RingCol, 1.6f * S);
	DrawEllipseOutline(CenterX, CenterY, Rx * 0.55f, Ry * 0.55f, 24, DimRing, 1.1f * S);
	DrawLine(CenterX - Rx, CenterY, CenterX + Rx, CenterY, DimRing, 1.0f * S);
	DrawLine(CenterX, CenterY - Ry, CenterX, CenterY + Ry, DimRing, 1.0f * S);
	DrawLine(CenterX, CenterY, CenterX - Rx * 0.45f, CenterY - Ry * 0.90f, FLinearColor(0.24f, 0.95f, 1.0f, 0.42f), 1.3f * S);
	DrawLine(CenterX, CenterY, CenterX + Rx * 0.45f, CenterY - Ry * 0.90f, FLinearColor(0.24f, 0.95f, 1.0f, 0.42f), 1.3f * S);
	DrawRect(FLinearColor(0.28f, 0.96f, 1.0f), CenterX - 2.5f * S, CenterY - 2.5f * S, 5.0f * S, 5.0f * S);

	const FVector LocalPos = Pawn->GetActorLocation();
	const FQuat InvShipQuat = Pawn->GetShipQuat().Inverse();

	auto PlotBlip = [&](const FVector& WorldPos, const FLinearColor& Color, float SizePx, bool bLocked)
	{
		const FVector RelLocal = InvShipQuat.RotateVector(WorldPos - LocalPos);
		// UE ship local: +X forward (screen -Y), +Y right (screen +X), +Z up (elevation stalk -Y)
		FVector2D Planar(RelLocal.Y / GravidarRangeCm, -RelLocal.X / GravidarRangeCm);
		const float PlanarLen = Planar.Size();
		if (PlanarLen > 1.0f)
		{
			Planar /= PlanarLen;
		}
		const float BaseX = CenterX + Planar.X * Rx;
		const float BaseY = CenterY + Planar.Y * Ry;
		const float ElevPx = FMath::Clamp(RelLocal.Z / (GravidarRangeCm * 0.55f), -1.0f, 1.0f) * (36.0f * S);
		const float BlipY = BaseY - ElevPx;

		// Vertical elevation stalk connecting disc plane to blip
		DrawLine(BaseX, BaseY, BaseX, BlipY, FLinearColor(Color.R, Color.G, Color.B, 0.65f), 1.2f * S);
		DrawRect(FLinearColor(Color.R, Color.G, Color.B, 0.50f), BaseX - 1.5f * S, BaseY - 1.0f * S, 3.0f * S, 2.0f * S);
		DrawRect(Color, BaseX - SizePx * 0.5f, BlipY - SizePx * 0.5f, SizePx, SizePx);
		if (bLocked)
		{
			DrawDiamond(BaseX, BlipY, SizePx + 3.0f * S, FLinearColor(1.0f, 0.85f, 0.25f, 0.95f), 1.4f * S);
		}
	};

	// Plot stations, gates, and repair beacons from GameMode
	if (const ASpaceArenaGameMode* GameMode = GetWorld() ? Cast<ASpaceArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr)
	{
		for (const FVector& GateLoc : GameMode->GetGateLocationsCm())
		{
			PlotBlip(GateLoc, FLinearColor(0.28f, 0.64f, 1.0f, 0.90f), 4.0f * S, false);
		}
		for (const FVector& BeaconLoc : GameMode->GetBeaconLocationsCm())
		{
			PlotBlip(BeaconLoc, FLinearColor(0.18f, 1.0f, 0.56f, 0.90f), 4.0f * S, false);
		}
	}
	// Vanguard & Syndicate stations
	PlotBlip(USpaceArenaVisualAssets::ServerPosToUe(FVector(-320.0, 20.0, 0.0)), FLinearColor(0.20f, 0.88f, 1.0f, 0.95f), 5.5f * S, false);
	PlotBlip(USpaceArenaVisualAssets::ServerPosToUe(FVector(320.0, -20.0, 0.0)), FLinearColor(1.0f, 0.45f, 0.16f, 0.95f), 5.5f * S, false);

	// Plot remote ships
	const int64 LockedId = Pawn->GetLockedTargetId();
	for (const FPopgunEntity& Entity : Client->GetEntities())
	{
		if (Entity.bIsOwn)
		{
			continue;
		}
		FDisplayedRemoteShip Disp;
		if (!Pawn->TryGetDisplayedRemoteShip(Entity.Id, Disp) || !Disp.bAlive)
		{
			continue;
		}
		const FLinearColor Col = Disp.bIsFriendly
			? FLinearColor(0.22f, 1.0f, 0.56f, 0.95f)
			: FLinearColor(1.0f, 0.24f, 0.24f, 0.98f);
		PlotBlip(Disp.PositionCm, Col, 5.0f * S, Entity.Id == LockedId);
	}

	DrawText(TEXT("GRAVIDAR 600M"), FLinearColor(0.45f, 0.86f, 0.98f, 0.80f), CenterX - 44.0f * S, CenterY + Ry + 4.0f * S, Font, 0.78f * S);
}

void ASpaceArenaHud::DrawStatusBanners(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const float CenterX = Canvas->SizeX * 0.5f;

	if (Pawn->IsLocalDead())
	{
		const float W = 380.0f * S;
		const float H = 44.0f * S;
		const float Y = Canvas->SizeY * 0.34f;
		DrawRect(FLinearColor(0.38f, 0.04f, 0.06f, 0.90f), CenterX - W * 0.5f, Y, W, H);
		DrawBoxOutline(CenterX - W * 0.5f, Y, W, H, FLinearColor(1.0f, 0.30f, 0.28f), 1.6f * S);
		DrawText(
			FString::Printf(TEXT("HULL DESTROYED  —  RESPAWN IN %.1fs"), Pawn->GetRespawnTimer()),
			FLinearColor(1.0f, 0.82f, 0.82f), CenterX - W * 0.5f + 36.0f * S, Y + 12.0f * S, Font, 1.10f * S
		);
	}
	else if (Pawn->IsOutOfBounds())
	{
		const float W = 440.0f * S;
		const float H = 36.0f * S;
		const float Y = 58.0f * S;
		DrawRect(FLinearColor(0.38f, 0.20f, 0.02f, 0.88f), CenterX - W * 0.5f, Y, W, H);
		DrawText(TEXT("WARNING: LEAVING ARENA BOUNDARY — TURN BACK"), FLinearColor(1.0f, 0.86f, 0.35f), CenterX - W * 0.5f + 26.0f * S, Y + 9.0f * S, Font, 1.00f * S);
	}

	if (Pawn->GetOverdriveTimer() > 0.0f)
	{
		const float W = 280.0f * S;
		const float H = 28.0f * S;
		const float Y = 102.0f * S;
		DrawRect(FLinearColor(0.06f, 0.20f, 0.34f, 0.84f), CenterX - W * 0.5f, Y, W, H);
		DrawText(
			FString::Printf(TEXT("GATE OVERDRIVE  %.1fs"), Pawn->GetOverdriveTimer()),
			FLinearColor(1.0f, 0.90f, 0.32f), CenterX - W * 0.5f + 56.0f * S, Y + 6.0f * S, Font, 0.95f * S
		);
	}

	if (Pawn->GetMissileWarningTimer() > 0.0f)
	{
		const float W = 240.0f * S;
		const float H = 28.0f * S;
		const float Y = Canvas->SizeY * 0.62f;
		DrawRect(FLinearColor(0.34f, 0.10f, 0.04f, 0.85f), CenterX - W * 0.5f, Y, W, H);
		DrawText(Pawn->GetMissileWarningText(), FLinearColor(1.0f, 0.72f, 0.28f), CenterX - W * 0.5f + 46.0f * S, Y + 6.0f * S, Font, 0.95f * S);
	}
}

void ASpaceArenaHud::DrawTelemetry(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const FPopgunNetStats Stats = Client->GetNetStats();
	const TArray<FPopgunEntity> Entities = Client->GetEntities();
	const float Dt = FMath::Max(GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.016f, 0.0001f);
	const float Fps = 1.0f / Dt;
	const float FrameMs = Dt * 1000.0f;

	FPopgunEntity LocalEntity;
	const bool bHasLocal = Client->TryGetLocalEntity(LocalEntity);
	const FVector PosM = bHasLocal ? LocalEntity.RawServerPositionM : (Pawn->GetActorLocation() * 0.01f);
	const float SpeedMs = Pawn->GetLocalVelocityCm().Size() * 0.01f;

	const FSpaceShipArchetype Archetype = USpaceArenaVisualAssets::GetShipArchetype(static_cast<uint8>(Pawn->GetShipClass()));
	FString TrackTitle = TEXT("N/A");
	if (const USpaceArenaAudioSubsystem* Audio = USpaceArenaAudioSubsystem::Get(GetWorld()))
	{
		TrackTitle = Audio->GetTrackTitle(Audio->GetCurrentTrackIndex());
	}

	const float PanelW = 360.0f * S;
	const float PanelH = 236.0f * S;
	const float PanelX = 24.0f * S;
	const float PanelY = 72.0f * S;

	DrawRect(FLinearColor(0.03f, 0.05f, 0.11f, 0.84f), PanelX, PanelY, PanelW, PanelH);
	DrawBoxOutline(PanelX, PanelY, PanelW, PanelH, FLinearColor(0.18f, 0.88f, 1.0f, 0.65f), 1.4f * S);

	const FLinearColor LabelColor(0.82f, 0.94f, 1.0f);
	const float LineH = 20.0f * S;
	float Y = PanelY + 10.0f * S;
	const float X = PanelX + 12.0f * S;
	const float Ts = 0.92f * S;

	DrawText(FString::Printf(TEXT("FPS: %.0f  (%.1f ms)"), Fps, FrameMs), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Server Tick: %lld (%d Hz)"), Stats.SnapshotTick, Stats.ServerTickHz), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Snap / In: %.1f / %.1f Hz"), Stats.SnapshotHz, Stats.InputHz), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Entities: %d  (Bots: %d)"), Entities.Num(), Client->GetBotCount()), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Ping: %.1f ms  |  Loss: %.2f%%"), Stats.RttMs, Stats.PacketLoss * 100.0), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Rx / Tx: %.1f / %.1f kbps"), Stats.RxKbps, Stats.TxKbps), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Pos (m): %.1f, %.1f, %.1f"), PosM.X, PosM.Y, PosM.Z), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Speed: %.1f m/s"), SpeedMs), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Ship: %s"), *Archetype.DisplayName), LabelColor, X, Y, Font, Ts); Y += LineH;
	DrawText(FString::Printf(TEXT("Audio: %s"), *TrackTitle), FLinearColor(0.56f, 0.88f, 1.0f), X, Y, Font, Ts); Y += LineH;
	const FVector2D LastMouse = Pawn->GetLastConsumedMouseDelta();
	DrawText(
		FString::Printf(
			TEXT("Mouse: cap=%d ev=%llu last=(%.3f, %.3f) sens=%.2f invY=%d"),
			Pawn->IsMouseCaptured() ? 1 : 0,
			static_cast<unsigned long long>(Pawn->GetMacMouseEventCount()),
			LastMouse.X,
			LastMouse.Y,
			Pawn->GetMouseSensitivity(),
			Pawn->IsMouseYInverted() ? 1 : 0
		),
		LabelColor, X, Y, Font, Ts
	);
}
