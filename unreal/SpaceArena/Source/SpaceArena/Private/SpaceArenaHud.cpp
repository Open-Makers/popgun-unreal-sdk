#include "SpaceArenaHud.h"
#include "CanvasItem.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Fonts/FontMeasure.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/SlateRenderer.h"
#include "GameFramework/PlayerController.h"
#include "ImageUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaVisuals.h"

namespace
{
	constexpr float GravidarRangeCm = 60000.0f; // 600 m arena radar range
	constexpr float CarriersGravidarRangeCm = 250000.0f; // 2500 m carriers radar range
	const FLinearColor GaugeBackingColor(0.012f, 0.020f, 0.038f, 0.90f);
	const FLinearColor TextShadowColor(0.0f, 0.0f, 0.0f, 0.95f);

	struct FHudRect
	{
		float MinX = 0.0f;
		float MinY = 0.0f;
		float MaxX = 0.0f;
		float MaxY = 0.0f;

		bool IsValid() const
		{
			return MaxX > MinX && MaxY > MinY;
		}

		bool Contains(const FVector2D& P) const
		{
			return P.X >= MinX && P.X <= MaxX && P.Y >= MinY && P.Y <= MaxY;
		}

		bool Intersects(const FHudRect& Other) const
		{
			return IsValid() && Other.IsValid()
				&& MinX <= Other.MaxX && MaxX >= Other.MinX
				&& MinY <= Other.MaxY && MaxY >= Other.MinY;
		}
	};

	struct FViperOpticalLayout
	{
		bool bValid = false;
		float ClusterW = 0.0f;
		float LeftX = 0.0f;
		float LeftY = 0.0f;
		float LeftH = 0.0f;
		float RightX = 0.0f;
		float RightY = 0.0f;
		float RightH = 0.0f;
		FHudRect LeftPanel;
		FHudRect RightPanel;
	};

	// Liang-Barsky slab test covering full segments, including crossings with both endpoints outside.
	bool SegmentIntersectsRect(const FVector2D& P0, const FVector2D& P1, const FHudRect& Rect)
	{
		if (!Rect.IsValid())
		{
			return false;
		}

		const float Dx = P1.X - P0.X;
		const float Dy = P1.Y - P0.Y;
		float TMin = 0.0f;
		float TMax = 1.0f;

		auto ClipAxis = [&](float P, float D, float MinB, float MaxB) -> bool
		{
			if (FMath::Abs(D) < 1e-6f)
			{
				return P >= MinB && P <= MaxB;
			}
			float T0 = (MinB - P) / D;
			float T1 = (MaxB - P) / D;
			if (T0 > T1)
			{
				Swap(T0, T1);
			}
			TMin = FMath::Max(TMin, T0);
			TMax = FMath::Min(TMax, T1);
			return TMin <= TMax;
		};

		return ClipAxis(P0.X, Dx, Rect.MinX, Rect.MaxX)
			&& ClipAxis(P0.Y, Dy, Rect.MinY, Rect.MaxY);
	}

	FViperOpticalLayout ComputeViperOpticalLayoutFromAnchors(
		float CanvasW,
		float CanvasH,
		float S,
		const FVector2D& LeftAnchor,
		const FVector2D& RightAnchor,
		float MinTopUnscaled = 62.0f
	)
	{
		FViperOpticalLayout Out;
		if (CanvasW <= 0.0f || CanvasH <= 0.0f || S <= 0.0f)
		{
			return Out;
		}

		const float Cx = CanvasW * 0.5f;
		const float RingRadius = FMath::Clamp(CanvasH * 0.185f, 96.0f, 220.0f);
		const float ClusterW = 198.0f * S;
		const float ClusterH = 166.0f * S;

		const float LeftMaxX = FMath::Max(24.0f * S, Cx - RingRadius - ClusterW - 28.0f * S);
		const float LeftX = FMath::Clamp(LeftAnchor.X - ClusterW * 0.5f, 24.0f * S, LeftMaxX);
		const float LeftY = FMath::Clamp(LeftAnchor.Y - 46.0f * S, MinTopUnscaled * S, CanvasH * 0.34f);

		const float RightMinX = FMath::Min(CanvasW - ClusterW - 24.0f * S, Cx + RingRadius + 28.0f * S);
		const float RightX = FMath::Clamp(RightAnchor.X - ClusterW * 0.5f, RightMinX, CanvasW - ClusterW - 24.0f * S);
		const float RightY = FMath::Clamp(RightAnchor.Y - 46.0f * S, MinTopUnscaled * S, CanvasH * 0.34f);

		const float RailOffset = 10.0f * S;
		const float Pad = 10.0f * S;

		Out.bValid = true;
		Out.ClusterW = ClusterW;
		Out.LeftX = LeftX;
		Out.LeftY = LeftY;
		Out.LeftH = ClusterH;
		Out.RightX = RightX;
		Out.RightY = RightY;
		Out.RightH = ClusterH;
		Out.LeftPanel = FHudRect{
			LeftX - RailOffset - Pad,
			LeftY - Pad,
			LeftX + ClusterW + Pad,
			LeftY + ClusterH + Pad
		};
		Out.RightPanel = FHudRect{
			RightX - Pad,
			RightY - Pad,
			RightX + ClusterW + RailOffset + Pad,
			RightY + ClusterH + Pad
		};
		return Out;
	}

	bool ProjectCameraLocalAnchor(
		const UCanvas* Canvas,
		const FTransform& CamTransform,
		const FVector& LocalCm,
		FVector2D& OutScreen
	)
	{
		if (!Canvas)
		{
			return false;
		}
		const FVector WorldPos = CamTransform.TransformPosition(LocalCm);
		const FVector Proj = Canvas->Project(WorldPos);
		if (Proj.Z <= 0.0f || !FMath::IsFinite(Proj.X) || !FMath::IsFinite(Proj.Y))
		{
			return false;
		}
		OutScreen = FVector2D(Proj.X, Proj.Y);
		return true;
	}

	FViperOpticalLayout ComputeCurrentViperOpticalLayout(const UCanvas* Canvas, const ASpaceArenaPawn* Pawn, float S)
	{
		if (!Canvas || !Pawn || !Pawn->IsCockpitView() || !Pawn->IsUsing3DCockpit())
		{
			return FViperOpticalLayout{};
		}

		const float W = Canvas->SizeX;
		const float H = Canvas->SizeY;
		const FTransform CamTransform = Pawn->GetCameraWorldTransform();

		FVector2D LeftAnchor(W * 0.18f, H * 0.28f);
		ProjectCameraLocalAnchor(Canvas, CamTransform, FVector(166.0f, -64.0f, 36.0f), LeftAnchor);

		FVector2D RightAnchor(W * 0.82f, H * 0.28f);
		ProjectCameraLocalAnchor(Canvas, CamTransform, FVector(166.0f, 64.0f, 36.0f), RightAnchor);

		const float MinTopUnscaled = Pawn->IsCarriersAssault() ? 132.0f : 62.0f;
		return ComputeViperOpticalLayoutFromAnchors(W, H, S, LeftAnchor, RightAnchor, MinTopUnscaled);
	}

	struct FCarrierAssaultHudLayout
	{
		FHudRect TopBannerRect;
		FHudRect AuroraHpBarRect;
		FHudRect BastionHpBarRect;
		float ObjectiveRowY = 0.0f;
		FHudRect ChaseGaugesRect;
		FHudRect GravidarRect;
		FHudRect BottomHintRect;
		FHudRect GhostHoloRect;
	};

	FCarrierAssaultHudLayout ComputeCarrierAssaultHudLayout(
		float SizeX,
		float SizeY,
		float S,
		bool bCockpitView,
		bool bUsing3DCockpit
	)
	{
		FCarrierAssaultHudLayout Out;
		const float HalfW = SizeX * 0.5f;
		const float BarW = 620.0f * S;
		const float BarX = HalfW - BarW * 0.5f;
		const float BarY = 10.0f * S;
		const float BarH = 68.0f * S;

		Out.TopBannerRect = FHudRect{ BarX, BarY, BarX + BarW, BarY + BarH };
		Out.AuroraHpBarRect = FHudRect{ HalfW - 300.0f * S, BarY + 26.0f * S, HalfW - 64.0f * S, BarY + 36.0f * S };
		Out.BastionHpBarRect = FHudRect{ HalfW + 64.0f * S, BarY + 26.0f * S, HalfW + 300.0f * S, BarY + 36.0f * S };
		Out.ObjectiveRowY = BarY + 44.0f * S;

		Out.BottomHintRect = FHudRect{ 0.0f, SizeY - 34.0f * S, SizeX, SizeY };

		const float HoloW = 364.0f * S;
		const float HoloH = 248.0f * S;
		float HoloX = 30.0f * S;
		float HoloMaxY = SizeY - 48.0f * S;
		if (!bCockpitView)
		{
			Out.ChaseGaugesRect = FHudRect{ 24.0f * S, SizeY - 170.0f * S, 314.0f * S, SizeY - 42.0f * S };
			Out.GravidarRect = FHudRect{ SizeX - 270.0f * S, SizeY - 212.0f * S, SizeX - 40.0f * S, SizeY - 64.0f * S };
			HoloX = Out.ChaseGaugesRect.MinX;
			HoloMaxY = Out.ChaseGaugesRect.MinY - 12.0f * S;
		}
		else if (!bUsing3DCockpit)
		{
			HoloMaxY = SizeY * 0.77f - 30.0f * S;
		}

		const float HoloMinY = FMath::Max(Out.TopBannerRect.MaxY + 12.0f * S, HoloMaxY - HoloH);
		Out.GhostHoloRect = FHudRect{ HoloX, HoloMinY, HoloX + HoloW, HoloMaxY };
		return Out;
	}

	FHudRect CarrierEdgeMarkerBox(const FVector2D& Edge, float SizeX, float S)
	{
		const bool bRightAligned = Edge.X > SizeX * 0.5f + 80.0f * S;
		const float MinX = bRightAligned ? (Edge.X - 160.0f * S) : (Edge.X - 40.0f * S);
		const float MaxX = bRightAligned ? (Edge.X + 14.0f * S) : (Edge.X + 120.0f * S);
		return FHudRect{ MinX, Edge.Y - 14.0f * S, MaxX, Edge.Y + 28.0f * S };
	}

	FVector2D ClampCarrierEdgeMarker(
		const FVector2D& InDir,
		float SizeX,
		float SizeY,
		float S,
		const FCarrierAssaultHudLayout& Layout
	)
	{
		const float HalfW = SizeX * 0.5f;
		const float HalfH = SizeY * 0.5f;
		const float SafeMinX = 56.0f * S;
		const float SafeMaxX = FMath::Max(SafeMinX, SizeX - 56.0f * S);
		const float SafeMinY = 130.0f * S;
		const float SafeMaxY = FMath::Max(SafeMinY, SizeY - 72.0f * S);

		FVector2D Dir = InDir.GetSafeNormal();
		if (Dir.IsNearlyZero())
		{
			Dir = FVector2D(0.0f, 1.0f);
		}

		float T = TNumericLimits<float>::Max();
		if (Dir.X > 1e-4f)
		{
			T = FMath::Min(T, (SafeMaxX - HalfW) / Dir.X);
		}
		else if (Dir.X < -1e-4f)
		{
			T = FMath::Min(T, (SafeMinX - HalfW) / Dir.X);
		}
		if (Dir.Y > 1e-4f)
		{
			T = FMath::Min(T, (SafeMaxY - HalfH) / Dir.Y);
		}
		else if (Dir.Y < -1e-4f)
		{
			T = FMath::Min(T, (SafeMinY - HalfH) / Dir.Y);
		}

		FVector2D Edge = FVector2D(HalfW, HalfH) + Dir * FMath::Max(0.0f, T);
		Edge.X = FMath::Clamp(Edge.X, SafeMinX, SafeMaxX);
		Edge.Y = FMath::Clamp(Edge.Y, SafeMinY, SafeMaxY);

		const FHudRect Panels[] = { Layout.ChaseGaugesRect, Layout.GravidarRect };
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			for (const FHudRect& Panel : Panels)
			{
				if (Panel.IsValid() && CarrierEdgeMarkerBox(Edge, SizeX, S).Intersects(Panel))
				{
					Edge.Y = FMath::Max(SafeMinY, FMath::Min(Edge.Y, Panel.MinY - 32.0f * S));
				}
			}
		}
		return Edge;
	}

	bool RectOverlapsViperPanels(const FHudRect& Rect, const FViperOpticalLayout& Layout)
	{
		return Layout.bValid && (Rect.Intersects(Layout.LeftPanel) || Rect.Intersects(Layout.RightPanel));
	}

	bool SegmentOverlapsViperPanels(const FVector2D& A, const FVector2D& B, const FViperOpticalLayout& Layout)
	{
		return Layout.bValid && (SegmentIntersectsRect(A, B, Layout.LeftPanel) || SegmentIntersectsRect(A, B, Layout.RightPanel));
	}

	// Returns a screen-clamped label origin that avoids both Viper optical panels, or sets bOutVisible=false if no nearby slot is clear.
	FVector2D ResolveLabelAvoidance(
		const FVector2D& PreferredPos,
		float LabelW,
		float LabelH,
		const FHudRect& AnchorRect,
		const FViperOpticalLayout& Layout,
		float CanvasW,
		float CanvasH,
		float Margin,
		bool& bOutVisible
	)
	{
		auto MakeClampedRect = [&](const FVector2D& Pos, FVector2D& OutClamped) -> FHudRect
		{
			OutClamped.X = FMath::Clamp(Pos.X, Margin, FMath::Max(Margin, CanvasW - LabelW - Margin));
			OutClamped.Y = FMath::Clamp(Pos.Y, Margin, FMath::Max(Margin, CanvasH - LabelH - Margin));
			return FHudRect{ OutClamped.X, OutClamped.Y, OutClamped.X + LabelW, OutClamped.Y + LabelH };
		};

		FVector2D Candidate;
		if (!Layout.bValid)
		{
			MakeClampedRect(PreferredPos, Candidate);
			bOutVisible = true;
			return Candidate;
		}

		const FHudRect PrefRect = MakeClampedRect(PreferredPos, Candidate);
		if (!RectOverlapsViperPanels(PrefRect, Layout))
		{
			bOutVisible = true;
			return Candidate;
		}

		const float Gap = 6.0f;
		const FVector2D Candidates[] = {
			FVector2D(AnchorRect.MinX, AnchorRect.MinY - LabelH - Gap),
			FVector2D(AnchorRect.MinX, AnchorRect.MaxY + Gap),
			FVector2D(AnchorRect.MaxX + Gap, AnchorRect.MinY),
			FVector2D(AnchorRect.MinX - LabelW - Gap, AnchorRect.MinY)
		};

		for (const FVector2D& Raw : Candidates)
		{
			const FHudRect CandRect = MakeClampedRect(Raw, Candidate);
			if (!RectOverlapsViperPanels(CandRect, Layout))
			{
				bOutVisible = true;
				return Candidate;
			}
		}

		bOutVisible = false;
		return PreferredPos;
	}

	constexpr float DeathFadeInSec = 0.18f;
	constexpr float DeathDimAlpha = 0.60f;
	constexpr float DeathTitleHeightPx = 58.0f;
	constexpr float DeathSubtitleHeightPx = 24.0f;
	constexpr float DeathLineWidthPx = 324.0f;
	constexpr float AlertHeightPx = 22.0f;
	constexpr float AlertPitchPx = 36.0f;
	constexpr float MissileAlertFadeOutSec = 0.30f;
	constexpr float OverdriveFadeOutSec = 0.40f;

	const FLinearColor AlertIceWhite(0.90f, 0.97f, 1.0f);
	const FLinearColor IceCyan(0.62f, 0.95f, 1.0f);
	const FLinearColor CoolCyan(0.30f, 0.86f, 1.0f);
	const FLinearColor AlertAmber(1.0f, 0.76f, 0.28f);
	const FLinearColor AlertWarning(1.0f, 0.52f, 0.26f);

	struct FHudAlert
	{
		FString Text;
		FLinearColor Color;
		float Alpha = 1.0f;
	};

	struct FAlertStack
	{
		int32 VisibleCount = 0;
		float FirstY = 0.0f;
	};

	struct FDeathLayout
	{
		float TitleY = 0.0f;
		float SubtitleY = 0.0f;
		float LineY = 0.0f;
		float LineW = 0.0f;
		float LineThickness = 0.0f;
	};

	float ComputeRespawnElapsedSec(float RespawnTimer)
	{
		return FMath::Clamp(ASpaceArenaPawn::LocalRespawnDelaySec - RespawnTimer, 0.0f, ASpaceArenaPawn::LocalRespawnDelaySec);
	}

	float ComputeDeathFadeAlpha(float RespawnTimer)
	{
		return FMath::Clamp(ComputeRespawnElapsedSec(RespawnTimer) / DeathFadeInSec, 0.0f, 1.0f);
	}

	// Full once the local timer ran out, while the HUD still waits for the server to confirm the respawn.
	float ComputeRespawnProgress(float RespawnTimer)
	{
		return ComputeRespawnElapsedSec(RespawnTimer) / ASpaceArenaPawn::LocalRespawnDelaySec;
	}

	FString FormatRespawnLabel(float RespawnTimer)
	{
		if (RespawnTimer <= 0.0f)
		{
			return TEXT("RESPAWNING");
		}
		const float ShownSec = FMath::Max(0.1f, FMath::CeilToFloat(RespawnTimer * 10.0f) / 10.0f);
		return FString::Printf(TEXT("RESPAWN IN %.1fs"), ShownSec);
	}

	FDeathLayout ComputeDeathLayout(float CanvasW, float CanvasH, float S, float TitleH, float SubtitleH)
	{
		const float TitleGap = 14.0f * S;
		const float LineGap = 18.0f * S;
		FDeathLayout Out;
		Out.LineThickness = FMath::Max(1.0f, FMath::RoundToFloat(2.0f * S));
		Out.LineW = FMath::Min(DeathLineWidthPx * S, CanvasW * 0.8f);
		const float GroupH = TitleH + TitleGap + SubtitleH + LineGap + Out.LineThickness;
		Out.TitleY = FMath::RoundToFloat(CanvasH * 0.48f - GroupH * 0.5f);
		Out.SubtitleY = Out.TitleY + TitleH + TitleGap;
		Out.LineY = Out.SubtitleY + SubtitleH + LineGap;
		return Out;
	}

	// Active alerts stack downward from Top; lowest-priority ones are dropped unless the last one's full box ends above Bottom.
	FAlertStack ComputeAlertStack(float Top, float Bottom, float Height, float Pitch, int32 Count)
	{
		FAlertStack Out;
		Out.FirstY = Top;
		if (Count <= 0 || Pitch <= 0.0f || Bottom - Top < Height)
		{
			return Out;
		}
		Out.VisibleCount = FMath::Min(FMath::FloorToInt((Bottom - Top - Height) / Pitch) + 1, Count);
		return Out;
	}

	float ComputeAlertMaxWidth(float CanvasW, const FViperOpticalLayout& Optical, float S)
	{
		float MaxW = CanvasW * 0.8f;
		if (Optical.bValid)
		{
			const float Cx = CanvasW * 0.5f;
			const float HalfFree = FMath::Min(Cx - Optical.LeftPanel.MaxX, Optical.RightPanel.MinX - Cx);
			MaxW = FMath::Min(MaxW, FMath::Max(120.0f * S, 2.0f * HalfFree - 16.0f * S));
		}
		return MaxW;
	}

	float ComputeAlertCorridorBottom(float CanvasH)
	{
		const float RingRadius = FMath::Clamp(CanvasH * 0.185f, 96.0f, 220.0f);
		return CanvasH * 0.5f - RingRadius - 12.0f;
	}

	// Clear of the top bar and the target marker labels above the reticle ring.
	float ComputeAlertCorridorTop(float S)
	{
		return 120.0f * S;
	}

	void DrawCenteredShadowedText(AHUD& Hud, UCanvas* Canvas, UFont* Font, const FString& Str, float CenterX, float Y, float Scale, const FLinearColor& Color, float ShadowPx)
	{
		float W = 0.0f;
		float H = 0.0f;
		Canvas->StrLen(Font, Str, W, H);
		const float X = FMath::RoundToFloat(CenterX - W * Scale * 0.5f);
		Y = FMath::RoundToFloat(Y);
		Hud.DrawText(Str, FLinearColor(0.0f, 0.0f, 0.0f, 0.85f * Color.A), X + ShadowPx, Y + ShadowPx, Font, Scale);
		Hud.DrawText(Str, Color, X, Y, Font, Scale);
	}

	// Plain engine-font path so critical text stays visible when the runtime Roboto or Slate is unavailable.
	float DrawFallbackCenteredText(UCanvas* Canvas, const FString& Str, bool bBold, float HeightPx, float MaxWidth, float CenterX, float Y, const FLinearColor& Color)
	{
		UFont* Font = (bBold || HeightPx >= 28.0f) ? GEngine->GetLargeFont() : GEngine->GetSmallFont();
		if (Font == nullptr)
		{
			return 0.0f;
		}
		float W = 0.0f;
		float H = 0.0f;
		Canvas->StrLen(Font, Str, W, H);
		if (W <= 0.0f || H <= 0.0f)
		{
			return 0.0f;
		}
		float Scale = HeightPx / H;
		if (W * Scale > MaxWidth)
		{
			Scale = MaxWidth / W;
		}
		const float Width = W * Scale;
		FCanvasTextItem Item(FVector2D(FMath::RoundToFloat(CenterX - Width * 0.5f), FMath::RoundToFloat(Y)), FText::FromString(Str), Font, Color);
		Item.Scale = FVector2D(Scale, Scale);
		Item.EnableShadow(FLinearColor(0.0f, 0.0f, 0.0f, 0.85f * Color.A), FVector2D(1.0f, 1.0f));
		Canvas->DrawItem(Item);
		return Width;
	}

	// Draws one whole tracked string centered on CenterX with a dark outline; shrinks it to fit MaxWidth. Returns the drawn width.
	float DrawTrackedCenteredText(UCanvas* Canvas, const FString& Str, bool bBold, float HeightPx, float TrackingEm, float MaxWidth, float CenterX, float Y, const FLinearColor& Color)
	{
		// Canvas text only renders UFont-backed Slate fonts; the engine's runtime Roboto is loaded once (a failed load is not retried per frame).
		static TWeakObjectPtr<UFont> RuntimeFont;
		static bool bRuntimeFontLoadAttempted = false;
		if (!RuntimeFont.IsValid() && !bRuntimeFontLoadAttempted)
		{
			bRuntimeFontLoadAttempted = true;
			RuntimeFont = LoadObject<UFont>(nullptr, TEXT("/Engine/EngineFonts/Roboto.Roboto"));
		}
		if (!RuntimeFont.IsValid() || !FSlateApplication::IsInitialized() || FSlateApplication::Get().GetRenderer() == nullptr)
		{
			return DrawFallbackCenteredText(Canvas, Str, bBold, HeightPx, MaxWidth, CenterX, Y, Color);
		}
		const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		FSlateFontInfo Font(RuntimeFont.Get(), FMath::Max(6, FMath::RoundToInt(HeightPx * 0.75f)), bBold ? "Bold" : "Regular");
		// FCanvasTextItem ignores FSlateFontInfo::LetterSpacing, so tracking goes through HorizSpacingAdjust (pixels, added after every glyph).
		const auto MeasureTracked = [&](float& OutTrackingPx)
		{
			OutTrackingPx = Font.Size * (96.0f / 72.0f) * TrackingEm;
			return Measure->Measure(Str, Font).X + OutTrackingPx * (Str.Len() - 1);
		};
		float TrackingPx = 0.0f;
		float Width = MeasureTracked(TrackingPx);
		if (Width > MaxWidth && Width > 0.0f)
		{
			Font.Size = FMath::Max(6, FMath::FloorToInt(Font.Size * MaxWidth / Width));
			Width = MeasureTracked(TrackingPx);
		}

		FCanvasTextItem Item(FVector2D(FMath::RoundToFloat(CenterX - Width * 0.5f), FMath::RoundToFloat(Y)), FText::FromString(Str), Font, Color);
		Item.bCentreX = false;
		Item.bCentreY = false;
		Item.HorizSpacingAdjust = TrackingPx;
		Item.bOutlined = true;
		Item.OutlineColor = FLinearColor(0.0f, 0.0f, 0.0f, 0.85f * Color.A);
		Canvas->DrawItem(Item);
		return Width;
	}

	// Cinematic death card: dim over the live scene, tracked title, countdown and a thin progress line.
	void DrawDeathScreen(AHUD& Hud, UCanvas* Canvas, float S, float RespawnTimer)
	{
		const float W = Canvas->SizeX;
		const float H = Canvas->SizeY;
		const float Fade = ComputeDeathFadeAlpha(RespawnTimer);
		Hud.DrawRect(FLinearColor(0.012f, 0.030f, 0.070f, DeathDimAlpha * Fade), 0.0f, 0.0f, W, H);

		const FDeathLayout Layout = ComputeDeathLayout(W, H, S, DeathTitleHeightPx * S, DeathSubtitleHeightPx * S);
		const float Cx = W * 0.5f;
		DrawTrackedCenteredText(Canvas, TEXT("SHIP DESTROYED"), true, DeathTitleHeightPx * S, 0.16f, W * 0.9f, Cx, Layout.TitleY, FLinearColor(AlertIceWhite.R, AlertIceWhite.G, AlertIceWhite.B, Fade));
		DrawTrackedCenteredText(Canvas, FormatRespawnLabel(RespawnTimer), false, DeathSubtitleHeightPx * S, 0.14f, W * 0.9f, Cx, Layout.SubtitleY, FLinearColor(IceCyan.R, IceCyan.G, IceCyan.B, 0.92f * Fade));

		const float LineX = FMath::RoundToFloat(Cx - Layout.LineW * 0.5f);
		const float Progress = ComputeRespawnProgress(RespawnTimer);
		Hud.DrawRect(FLinearColor(CoolCyan.R, CoolCyan.G, CoolCyan.B, 0.18f * Fade), LineX, Layout.LineY, Layout.LineW, Layout.LineThickness);
		Hud.DrawRect(FLinearColor(CoolCyan.R, CoolCyan.G, CoolCyan.B, 0.95f * Fade), LineX, Layout.LineY, Layout.LineW * Progress, Layout.LineThickness);
	}

	void DrawAlertStack(AHUD& Hud, UCanvas* Canvas, float S, const FViperOpticalLayout& Optical, const TArray<FHudAlert>& Alerts)
	{
		const float Pitch = AlertPitchPx * S;
		const FAlertStack Stack = ComputeAlertStack(ComputeAlertCorridorTop(S), ComputeAlertCorridorBottom(Canvas->SizeY), AlertHeightPx * S, Pitch, Alerts.Num());
		const float MaxW = ComputeAlertMaxWidth(Canvas->SizeX, Optical, S);
		const float Cx = Canvas->SizeX * 0.5f;

		for (int32 i = 0; i < Stack.VisibleCount; ++i)
		{
			const FHudAlert& Alert = Alerts[i];
			const float Y = Stack.FirstY + Pitch * i;
			const FLinearColor Col(Alert.Color.R, Alert.Color.G, Alert.Color.B, Alert.Alpha);
			const float TextW = DrawTrackedCenteredText(Canvas, Alert.Text, true, AlertHeightPx * S, 0.06f, MaxW, Cx, Y, Col);
			const float DetailW = FMath::Min(TextW, 160.0f * S) * 0.6f;
			Hud.DrawRect(FLinearColor(Col.R, Col.G, Col.B, 0.45f * Alert.Alpha), FMath::RoundToFloat(Cx - DetailW * 0.5f), FMath::RoundToFloat(Y + AlertHeightPx * S + 4.0f * S), DetailW, FMath::Max(1.0f, FMath::RoundToFloat(S)));
		}
	}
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

	if (Pawn->IsLocalDead())
	{
		DrawDeathScreen(*this, Canvas, S, Pawn->GetRespawnTimer());
		if (Pawn->IsTelemetryVisible())
		{
			DrawTelemetry(Pawn, Client, SmallFont, S);
		}
		return;
	}

	// 1. Screen Vignettes
	DrawScreenVignettes(Pawn, S);

	// 2. 3D World Target Brackets, Ballistic Lead Pip & FS2 Flying Seeker Lock Triangle
	DrawTargetBracketsAndLeadPip(Pawn, Client, SmallFont, S);
	DrawFs2SeekerLockIndicator(Pawn, GetOwningPlayerController(), SmallFont, S);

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
	DrawControlsStrip(Pawn, SmallFont, S);
	if (Pawn->IsCarriersAssault())
	{
		DrawCarrierAssaultHud(Pawn, SmallFont, S);
	}
	else
	{
		DrawTopBar(Pawn, Client, SmallFont, S);
	}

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

	// Directional damage indicator arc around center crosshair (tracks live attacker even behind ship)
	const float IndAlpha = Pawn->GetDamageIndicatorAlpha();
	const float FlakWarn = Pawn->GetFlakWarningAlpha();
	FVector SrcPosCm = FVector::ZeroVector;
	if (IndAlpha > 0.02f && Pawn->TryGetLastDamageSourcePos(SrcPosCm))
	{
		FVector CamLoc = Pawn->GetActorLocation();
		FRotator CamRot = Pawn->GetActorRotation();
		if (const APlayerController* PC = GetOwningPlayerController())
		{
			PC->GetPlayerViewPoint(CamLoc, CamRot);
		}
		const FVector ToSrc = (SrcPosCm - CamLoc).GetSafeNormal();
		const FRotationMatrix CamMat(CamRot);
		const float RightDot = FVector::DotProduct(ToSrc, CamMat.GetScaledAxis(EAxis::Y));
		const float UpDot = FVector::DotProduct(ToSrc, CamMat.GetScaledAxis(EAxis::Z));
		const float FwdDot = FVector::DotProduct(ToSrc, CamMat.GetScaledAxis(EAxis::X));
		FVector2D Dir2D(RightDot, -UpDot);
		if (Dir2D.SizeSquared() < 1e-4f)
		{
			Dir2D = FwdDot < 0.0f ? FVector2D(0.0f, 1.0f) : FVector2D(0.0f, -1.0f);
		}
		else
		{
			Dir2D.Normalize();
		}
		const float Cx = W * 0.5f;
		const float Cy = H * 0.5f;
		const float BaseAngle = FMath::Atan2(Dir2D.Y, Dir2D.X);
		const float R = 132.0f * S;
		const float HalfSpan = 0.42f;
		const FLinearColor ArcCol = (FlakWarn > 0.05f)
			? FLinearColor(1.0f, 0.56f, 0.14f, IndAlpha * 0.92f)
			: FLinearColor(1.0f, 0.18f, 0.18f, IndAlpha * 0.92f);
		constexpr int32 Segs = 8;
		for (int32 i = 0; i < Segs; ++i)
		{
			const float A0 = BaseAngle - HalfSpan + (2.0f * HalfSpan) * (static_cast<float>(i) / Segs);
			const float A1 = BaseAngle - HalfSpan + (2.0f * HalfSpan) * (static_cast<float>(i + 1) / Segs);
			DrawLine(Cx + FMath::Cos(A0) * R, Cy + FMath::Sin(A0) * R,
				Cx + FMath::Cos(A1) * R, Cy + FMath::Sin(A1) * R, ArcCol, 4.0f * S);
		}
		// Outward chevron tip pointing directly toward the attacker
		const FVector2D Tip(Cx + Dir2D.X * (R + 14.0f * S), Cy + Dir2D.Y * (R + 14.0f * S));
		const FVector2D Perp(-Dir2D.Y, Dir2D.X);
		const FVector2D Base(Cx + Dir2D.X * (R + 2.0f * S), Cy + Dir2D.Y * (R + 2.0f * S));
		DrawLine(Tip.X, Tip.Y, Base.X + Perp.X * 9.0f * S, Base.Y + Perp.Y * 9.0f * S, ArcCol, 3.0f * S);
		DrawLine(Tip.X, Tip.Y, Base.X - Perp.X * 9.0f * S, Base.Y - Perp.Y * 9.0f * S, ArcCol, 3.0f * S);
	}

	// Explicit AA FLAK callout so attacking Bastion's stern/deck immediately explains incoming hits
	if (FlakWarn > 0.02f)
	{
		UFont* WarnFont = GEngine ? GEngine->GetSmallFont() : nullptr;
		if (WarnFont)
		{
			const FString WarnText = TEXT("AA FLAK — DESTROY TURRETS");
			float TW = 0.0f;
			float TH = 0.0f;
			GetTextSize(WarnText, TW, TH, WarnFont, 1.05f * S);
			const float WX = W * 0.5f - TW * 0.5f;
			const float WY = H * 0.5f - 178.0f * S;
			DrawRect(FLinearColor(0.18f, 0.04f, 0.01f, FlakWarn * 0.72f), WX - 10.0f * S, WY - 4.0f * S, TW + 20.0f * S, TH + 8.0f * S);
			DrawText(WarnText, FLinearColor(1.0f, 0.62f, 0.16f, FlakWarn), WX, WY, WarnFont, 1.05f * S);
		}
	}

	// Speed lines during Afterburner Boost or Gate Overdrive
	const bool bFast = Pawn->IsBoosting() || Pawn->GetOverdriveTimer() > 0.0f;
	if (bFast)
	{
		const FViperOpticalLayout Optical = ComputeCurrentViperOpticalLayout(Canvas, Pawn, S);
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
			const FVector2D P0(Cx + FMath::Cos(Angle) * InnerR, Cy + FMath::Sin(Angle) * InnerR * 0.65f);
			const FVector2D P1(Cx + FMath::Cos(Angle) * OuterR, Cy + FMath::Sin(Angle) * OuterR * 0.65f);
			if (SegmentOverlapsViperPanels(P0, P1, Optical))
			{
				continue;
			}
			DrawLine(P0.X, P0.Y, P1.X, P1.Y, LineCol, 1.5f * S);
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
	const FViperOpticalLayout Optical = ComputeCurrentViperOpticalLayout(Canvas, Pawn, S);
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
		if (!Pawn->TryGetDisplayedRemoteShip(Entity.Id, Disp) || !Disp.bAlive || SpaceArenaAssault::IsSubsystem(Disp.EntityKind))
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
			const FHudRect BracketRect{ X - HalfBox, Y - HalfBox, X + HalfBox, Y + HalfBox };
			const FHudRect BarsRect{ X - HalfBox, Y - HalfBox - 13.0f * S, X + HalfBox, Y - HalfBox - 3.5f * S };
			const bool bBracketHitsPanel = RectOverlapsViperPanels(BracketRect, Optical);
			const bool bBarsHitPanel = RectOverlapsViperPanels(BarsRect, Optical);

			// Suppress noncritical target brackets when they collide with Viper 3D optical panels;
			// always preserve the selected target's primary bracket so real targets stay trackable.
			if (bIsTarget || !bBracketHitsPanel)
			{
				const FLinearColor BracketCol = (bIsTarget && bBracketHitsPanel)
					? FLinearColor(Color.R, Color.G, Color.B, Color.A * 0.65f)
					: Color;
				DrawLine(X - HalfBox, Y - HalfBox, X - HalfBox + Corner, Y - HalfBox, BracketCol, Thick);
				DrawLine(X - HalfBox, Y - HalfBox, X - HalfBox, Y - HalfBox + Corner, BracketCol, Thick);
				DrawLine(X + HalfBox, Y - HalfBox, X + HalfBox - Corner, Y - HalfBox, BracketCol, Thick);
				DrawLine(X + HalfBox, Y - HalfBox, X + HalfBox, Y - HalfBox + Corner, BracketCol, Thick);
				DrawLine(X - HalfBox, Y + HalfBox, X - HalfBox + Corner, Y + HalfBox, BracketCol, Thick);
				DrawLine(X - HalfBox, Y + HalfBox, X - HalfBox, Y + HalfBox - Corner, BracketCol, Thick);
				DrawLine(X + HalfBox, Y + HalfBox, X + HalfBox - Corner, Y + HalfBox, BracketCol, Thick);
				DrawLine(X + HalfBox, Y + HalfBox, X + HalfBox, Y + HalfBox - Corner, BracketCol, Thick);
			}

			// Outer second corner bracket on selected hostile (suppressed locally when overlapping a panel)
			if (bIsTarget && !bBracketHitsPanel)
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

			// Shield + Hull mini-bars above bracket (suppressed locally if colliding with optical panels)
			if (!bBarsHitPanel && (bIsTarget || !bBracketHitsPanel))
			{
				const float MiniW = HalfBox * 2.0f;
				const float BarH = 4.0f * S;
				const float HpRatio = FMath::Clamp(Disp.Hp / FMath::Max(Disp.MaxHp, 1.0f), 0.0f, 1.0f);
				if (Disp.MaxShield > 0.5f)
				{
					const float ShRatio = FMath::Clamp(Disp.Shield / FMath::Max(Disp.MaxShield, 1.0f), 0.0f, 1.0f);
					DrawRect(GaugeBackingColor, X - HalfBox, Y - HalfBox - 13.0f * S, MiniW, BarH);
					DrawRect(FLinearColor(0.20f, 0.84f, 1.0f, 0.95f), X - HalfBox, Y - HalfBox - 13.0f * S, MiniW * ShRatio, BarH);
				}
				DrawRect(GaugeBackingColor, X - HalfBox, Y - HalfBox - 7.5f * S, MiniW, BarH);
				DrawRect(Color, X - HalfBox, Y - HalfBox - 7.5f * S, MiniW * HpRatio, BarH);
			}

			// Selected target callout above mini-bars + speed/match below bracket.
			// On Viper 3D cockpit these fields are already shown in the left optical HUD cluster,
			// so suppress the redundant on-screen text to prevent collisions with DEFENSE/PROPULSION.
			const bool bUsing3DCockpit = Pawn->IsUsing3DCockpit();
			if (bIsTarget)
			{
				if (!bUsing3DCockpit)
				{
					const FString TargetLabel = FString::Printf(TEXT("[TGT] %s  %.0fm"), *Pawn->GetRemoteShipDisplayName(Entity.Id), DistM);
					DrawCenteredShadowedText(*this, Canvas, Font, TargetLabel, X, Y - HalfBox - 29.0f * S, 0.90f * S, TargetAccent, 1.0f);

					const float TargetSpdMps = Disp.VelocityCm.ContainsNaN() ? 0.0f : (Disp.VelocityCm.Size() * 0.01f);
					const bool bMatched = Pawn->IsMatchingTargetSpeed();
					const FString SpdLabel = bMatched
						? FString::Printf(TEXT("%.0f m/s [MATCH]"), TargetSpdMps)
						: FString::Printf(TEXT("%.0f m/s"), TargetSpdMps);
					const FLinearColor SpdCol = bMatched ? MatchCyan : TargetAccent;
					DrawCenteredShadowedText(*this, Canvas, Font, SpdLabel, X, Y + HalfBox + 7.0f * S, 0.88f * S, SpdCol, 1.0f);
				}
			}
			else if (!bBracketHitsPanel)
			{
				const TCHAR* UnitTag = TEXT("");
				if (!bFriendly && Pawn->IsCarriersAssault())
				{
					if (Disp.EntityKind == SpaceArenaAssault::Torpedo) { UnitTag = TEXT("TORP "); }
					else if (Disp.EntityKind == SpaceArenaAssault::Bomber) { UnitTag = TEXT("BOMB "); }
					else { UnitTag = TEXT("FTR "); }
				}
				const FString Label = FString::Printf(TEXT("%s%.0fm"), UnitTag, DistM);
				const float LabelScale = 0.90f * S;
				float TextW = 0.0f;
				float TextH = 0.0f;
				Canvas->StrLen(Font, Label, TextW, TextH);
				bool bLabelVisible = true;
				const FVector2D LabelPos = ResolveLabelAvoidance(
					FVector2D(X - HalfBox, Y + HalfBox + 4.0f * S),
					TextW * LabelScale,
					TextH * LabelScale,
					BracketRect,
					Optical,
					Canvas->SizeX,
					Canvas->SizeY,
					10.0f * S,
					bLabelVisible
				);
				if (bLabelVisible)
				{
					DrawText(Label, TextShadowColor, LabelPos.X + 1.0f, LabelPos.Y + 1.0f, Font, LabelScale);
					DrawText(Label, Color, LabelPos.X, LabelPos.Y, Font, LabelScale);
				}
			}

			// Unified Ballistic Lead Pip + Missile Lock Diamond on selected or magnet-snapped hostile.
			// Carriers mode uses instant hitscan lasers, so skip the lead pip there to avoid teaching players to miss.
			const bool bSnappedToThisShip = (bAnySnappedToLead && Entity.Id == SnappedTargetId && !bFriendly);
			if (bIsTarget || bSnappedToThisShip)
			{
				if (!Pawn->IsCarriersAssault())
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

						// Subtle leader line from target box to lead pip (skip if crossing an optical panel)
						const FVector2D Start2D(X, Y);
						const FVector2D End2D(LeadProj.X, LeadProj.Y);
						const float SegDist = FVector2D::Distance(Start2D, End2D);
						if (SegDist > 12.0f * S && !SegmentOverlapsViperPanels(Start2D, End2D, Optical))
						{
							DrawLine(Start2D.X, Start2D.Y, End2D.X, End2D.Y, FLinearColor(0.14f, 0.44f, 0.20f, 0.34f), 1.2f * S);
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
				}

				// Missile lock diamond
				if (LockProg > 0.02f)
				{
					if (bHasLock)
					{
						const float Pulse = 1.0f + FMath::Sin(Time * 14.0f) * 0.10f;
						DrawDiamond(X, Y, (HalfBox + 11.0f * S) * Pulse, LockRed, 2.4f * S);
						DrawDiamond(X, Y, (HalfBox + 17.0f * S) * Pulse, FLinearColor(1.0f, 0.40f, 0.20f, 0.85f), 1.6f * S);
						if (!bUsing3DCockpit)
						{
							DrawCenteredShadowedText(*this, Canvas, Font, TEXT("MISSILE LOCK"), X, Y - HalfBox - 46.0f * S, 0.95f * S, LockRed, 1.0f);
						}
					}
					else
					{
						const float LockR = FMath::Lerp(HalfBox + 38.0f * S, HalfBox + 11.0f * S, LockProg);
						const FLinearColor LockOrange(1.0f, 0.68f, 0.16f, 0.92f);
						DrawDiamond(X, Y, LockR, LockOrange, 2.0f * S);
						if (!bUsing3DCockpit)
						{
							DrawCenteredShadowedText(
								*this, Canvas, Font, FString::Printf(TEXT("LOCK %.0f%%"), LockProg * 100.0f),
								X, Y - HalfBox - 46.0f * S, 0.85f * S, LockOrange, 1.0f
							);
						}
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
			const FHudRect ChevronRect{ EdgePos.X - 14.0f * S, EdgePos.Y - 14.0f * S, EdgePos.X + 14.0f * S, EdgePos.Y + 14.0f * S };
			const bool bChevronHitsPanel = RectOverlapsViperPanels(ChevronRect, Optical);
			if (!bIsTarget && bChevronHitsPanel)
			{
				continue;
			}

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
				bool bLabelVisible = true;
				const FVector2D LabelPos = ResolveLabelAvoidance(
					FVector2D(EdgePos.X - ScaledW * 0.5f, EdgePos.Y + 14.0f * S),
					ScaledW,
					ScaledH,
					ChevronRect,
					Optical,
					Canvas->SizeX,
					Canvas->SizeY,
					14.0f * S,
					bLabelVisible
				);
				if (bLabelVisible)
				{
					const FLinearColor LabelCol = bHasLock ? LockRed : FLinearColor(1.0f, 0.84f, 0.22f, 0.94f);
					DrawText(EdgeLabel, TextShadowColor, LabelPos.X + 1.0f, LabelPos.Y + 1.0f, Font, LabelScale);
					DrawText(EdgeLabel, LabelCol, LabelPos.X, LabelPos.Y, Font, LabelScale);
				}
			}
			else
			{
				const FString EdgeDist = FString::Printf(TEXT("%.0fm"), DistM);
				const float LabelScale = 0.85f * S;
				float TextW = 0.0f;
				float TextH = 0.0f;
				Canvas->StrLen(Font, EdgeDist, TextW, TextH);
				bool bLabelVisible = true;
				const FVector2D LabelPos = ResolveLabelAvoidance(
					FVector2D(EdgePos.X - 18.0f * S, EdgePos.Y + 11.0f * S),
					TextW * LabelScale,
					TextH * LabelScale,
					ChevronRect,
					Optical,
					Canvas->SizeX,
					Canvas->SizeY,
					12.0f * S,
					bLabelVisible
				);
				if (bLabelVisible)
				{
					DrawText(EdgeDist, TextShadowColor, LabelPos.X + 1.0f, LabelPos.Y + 1.0f, Font, LabelScale);
					DrawText(EdgeDist, Color, LabelPos.X, LabelPos.Y, Font, LabelScale);
				}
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

	if (Pawn->IsUsing3DCockpit())
	{
		const FTransform CamTransform = Pawn->GetCameraWorldTransform();
		const auto ProjectAnchor = [&](const FVector& LocalCm, FVector2D& OutScreen) -> bool
		{
			const FVector WorldPos = CamTransform.TransformPosition(LocalCm);
			const FVector Proj = Canvas->Project(WorldPos);
			if (Proj.Z <= 0.0f || !FMath::IsFinite(Proj.X) || !FMath::IsFinite(Proj.Y))
			{
				return false;
			}
			OutScreen = FVector2D(Proj.X, Proj.Y);
			return true;
		};

		const FTexture* WhiteTex = (Canvas->DefaultTexture && Canvas->DefaultTexture->GetResource())
			? Canvas->DefaultTexture->GetResource()
			: nullptr;

		static TArray<FCanvasUVTri> BatchTris;
		BatchTris.Reset();

		auto PushTri = [&](const FVector2D& P0, const FLinearColor& C0,
			const FVector2D& P1, const FLinearColor& C1,
			const FVector2D& P2, const FLinearColor& C2)
		{
			FCanvasUVTri& Tri = BatchTris.AddDefaulted_GetRef();
			Tri.V0_Pos = P0; Tri.V0_UV = FVector2D::ZeroVector; Tri.V0_Color = C0;
			Tri.V1_Pos = P1; Tri.V1_UV = FVector2D::ZeroVector; Tri.V1_Color = C1;
			Tri.V2_Pos = P2; Tri.V2_UV = FVector2D::ZeroVector; Tri.V2_Color = C2;
		};

		auto PushQuad = [&](const FVector2D& A, const FLinearColor& Ca,
			const FVector2D& B, const FLinearColor& Cb,
			const FVector2D& C, const FLinearColor& Cc,
			const FVector2D& D, const FLinearColor& Cd)
		{
			PushTri(A, Ca, B, Cb, C, Cc);
			PushTri(A, Ca, C, Cc, D, Cd);
		};

		auto PushLineQuad = [&](const FVector2D& A, const FVector2D& B, float HalfW,
			const FLinearColor& ColA, const FLinearColor& ColB)
		{
			const FVector2D Dir = B - A;
			const float Len = Dir.Size();
			if (Len < 0.05f)
			{
				return;
			}
			const FVector2D N(-Dir.Y / Len * HalfW, Dir.X / Len * HalfW);
			PushQuad(A - N, ColA, B - N, ColB, B + N, ColB, A + N, ColA);
		};

		auto PushDiamondFilled = [&](const FVector2D& Center, float R, const FLinearColor& CenterCol, const FLinearColor& EdgeCol)
		{
			const FVector2D Top(Center.X, Center.Y - R);
			const FVector2D Right(Center.X + R, Center.Y);
			const FVector2D Bot(Center.X, Center.Y + R);
			const FVector2D Left(Center.X - R, Center.Y);
			PushTri(Center, CenterCol, Top, EdgeCol, Right, EdgeCol);
			PushTri(Center, CenterCol, Right, EdgeCol, Bot, EdgeCol);
			PushTri(Center, CenterCol, Bot, EdgeCol, Left, EdgeCol);
			PushTri(Center, CenterCol, Left, EdgeCol, Top, EdgeCol);
		};

		auto FlushBatchTris = [&]()
		{
			if (WhiteTex && BatchTris.Num() > 0)
			{
				FCanvasTriangleItem TriItem(BatchTris, WhiteTex);
				TriItem.BlendMode = SE_BLEND_Translucent;
				Canvas->DrawItem(TriItem);
			}
			BatchTris.Reset();
		};

		const FLinearColor HaloDark(0.01f, 0.025f, 0.055f, 0.86f);
		const FLinearColor HaloSoft(0.01f, 0.025f, 0.055f, 0.62f);

		// Subtle 4-way dark optical halo + drop shadow for sun-glare legibility (no opaque cards)
		const auto DrawOpticalText = [&](const FString& Str, const FLinearColor& Col, float Tx, float Ty, float Scale)
		{
			const float HaloOff = FMath::Max(1.0f, 1.05f * S);
			DrawText(Str, HaloDark, Tx - HaloOff, Ty, Font, Scale);
			DrawText(Str, HaloDark, Tx + HaloOff, Ty, Font, Scale);
			DrawText(Str, HaloDark, Tx, Ty - HaloOff, Font, Scale);
			DrawText(Str, HaloDark, Tx, Ty + HaloOff, Font, Scale);
			DrawText(Str, HaloSoft, Tx + 1.4f * S, Ty + 1.6f * S, Font, Scale);
			DrawText(Str, Col, Tx, Ty, Font, Scale);
		};

		const auto PushUnderstrokedLine = [&](const FVector2D& A, const FVector2D& B, float HalfW,
			const FLinearColor& ColA, const FLinearColor& ColB)
		{
			const FLinearColor UnderA(0.01f, 0.025f, 0.055f, ColA.A * 0.78f);
			const FLinearColor UnderB(0.01f, 0.025f, 0.055f, ColB.A * 0.78f);
			PushLineQuad(A, B, HalfW + 1.15f * S, UnderA, UnderB);
			PushLineQuad(A, B, HalfW, ColA, ColB);
		};

		// Sleek graduated optical gauge (subtle dark understroke halo, major/minor ticks, translucent fill + luminous tip)
		const auto DrawGraduatedGauge = [&](float X, float Y, float BarW, float BarH, float Ratio, int32 MajorTicks, const FLinearColor& FillCol)
		{
			const float Clamped = FMath::Clamp(Ratio, 0.0f, 1.0f);
			const float FillW = BarW * Clamped;
			const float Rim = 1.25f * S;
			const FLinearColor TrackHalo(0.01f, 0.025f, 0.055f, 0.76f);
			const FLinearColor TrackBg(0.02f, 0.06f, 0.12f, 0.72f);
			const FLinearColor TickCol(0.66f, 0.94f, 1.0f, 0.88f);
			PushQuad(
				FVector2D(X - Rim, Y - Rim), TrackHalo,
				FVector2D(X + BarW + Rim, Y - Rim), TrackHalo,
				FVector2D(X + BarW + Rim, Y + BarH + Rim), TrackHalo,
				FVector2D(X - Rim, Y + BarH + Rim), TrackHalo
			);
			PushQuad(
				FVector2D(X, Y), TrackBg,
				FVector2D(X + BarW, Y), TrackBg,
				FVector2D(X + BarW, Y + BarH), TrackBg,
				FVector2D(X, Y + BarH), TrackBg
			);
			if (FillW > 1.0f)
			{
				const FLinearColor LeftCol(FillCol.R * 0.65f, FillCol.G * 0.78f, FillCol.B * 0.94f, 0.88f);
				const FLinearColor RightCol(FillCol.R, FillCol.G, FillCol.B, 1.0f);
				PushQuad(
					FVector2D(X, Y), LeftCol,
					FVector2D(X + FillW, Y), RightCol,
					FVector2D(X + FillW, Y + BarH), RightCol,
					FVector2D(X, Y + BarH), LeftCol
				);
				// Crisp luminous cursor tip with dark understroke
				const FLinearColor TipCol(1.0f, 1.0f, 1.0f, 1.0f);
				PushUnderstrokedLine(
					FVector2D(X + FillW, Y - 1.5f * S),
					FVector2D(X + FillW, Y + BarH + 1.5f * S),
					0.95f * S, TipCol, TipCol
				);
			}
			// Bottom hairline rule + graduated ticks with dark understroke
			PushUnderstrokedLine(
				FVector2D(X, Y + BarH + 2.0f * S),
				FVector2D(X + BarW, Y + BarH + 2.0f * S),
				0.65f * S, TickCol, TickCol
			);
			const int32 TotalTicks = FMath::Max(MajorTicks, 2) * 2;
			for (int32 i = 0; i <= TotalTicks; ++i)
			{
				const float Tx = X + BarW * (static_cast<float>(i) / static_cast<float>(TotalTicks));
				const bool bMajor = (i % 2 == 0);
				const float TickLen = (bMajor ? 4.5f : 2.5f) * S;
				PushUnderstrokedLine(
					FVector2D(Tx, Y + BarH + 2.0f * S),
					FVector2D(Tx, Y + BarH + 2.0f * S + TickLen),
					(bMajor ? 0.72f : 0.50f) * S, TickCol, TickCol
				);
			}
		};

		const float Cx = W * 0.5f;
		const float Cy = H * 0.5f;
		const float RingRadius = FMath::Clamp(H * 0.185f, 96.0f, 220.0f);
		const FLinearColor IceWhite(0.94f, 0.99f, 1.0f, 1.0f);
		const FLinearColor CyanBright(0.50f, 0.92f, 1.0f, 0.98f);
		const FLinearColor CyanLabel(0.68f, 0.93f, 1.0f, 0.95f);
		const FLinearColor CyanHairline(0.42f, 0.86f, 1.0f, 0.68f);
		const FLinearColor CyanDim(0.46f, 0.82f, 0.98f, 0.68f);
		const FLinearColor AmberBright(1.0f, 0.76f, 0.26f, 1.0f);
		const FLinearColor EmeraldBright(0.32f, 0.96f, 0.68f, 0.98f);

		// Subtle optical collimator brackets framing the mouse steering ring
		FVector2D ReticleAnchor(Cx, Cy);
		if (ProjectAnchor(FVector(175.0f, 0.0f, 1.5f), ReticleAnchor))
		{
			const float HalfSpan = RingRadius + 26.0f * S;
			const float TickH = 22.0f * S;
			const float BracketW = 8.0f * S;
			const float HalfThick = 0.65f * S;
			for (int32 Side = -1; Side <= 1; Side += 2)
			{
				const float XEdge = ReticleAnchor.X + static_cast<float>(Side) * HalfSpan;
				const float XIn = XEdge - static_cast<float>(Side) * BracketW;
				PushLineQuad(FVector2D(XEdge, ReticleAnchor.Y - TickH), FVector2D(XEdge, ReticleAnchor.Y + TickH), HalfThick, CyanDim, CyanDim);
				PushLineQuad(FVector2D(XEdge, ReticleAnchor.Y - TickH), FVector2D(XIn, ReticleAnchor.Y - TickH), HalfThick, CyanHairline, CyanDim);
				PushLineQuad(FVector2D(XEdge, ReticleAnchor.Y + TickH), FVector2D(XIn, ReticleAnchor.Y + TickH), HalfThick, CyanHairline, CyanDim);
				PushLineQuad(FVector2D(XEdge, ReticleAnchor.Y), FVector2D(XEdge - static_cast<float>(Side) * 4.5f * S, ReticleAnchor.Y), HalfThick, CyanHairline, CyanDim);
			}
		}

		// =====================================================================
		// SHARED CURRENT-FRAME OPTICAL CLUSTER BOUNDS (Left + Right)
		// =====================================================================
		const FViperOpticalLayout Optical = ComputeCurrentViperOpticalLayout(Canvas, Pawn, S);
		const float ClusterW = Optical.ClusterW;
		const float LeftX = Optical.LeftX;
		const float LeftY = Optical.LeftY;
		const float LeftClusterH = Optical.LeftH;

		// Chamfered translucent optical guide rail with dark understroke (no card background)
		const float RailX = LeftX - 10.0f * S;
		const float Chamfer = 7.0f * S;
		PushUnderstrokedLine(FVector2D(RailX + Chamfer, LeftY), FVector2D(LeftX + 64.0f * S, LeftY), 0.70f * S, CyanHairline, CyanDim);
		PushUnderstrokedLine(FVector2D(RailX, LeftY + Chamfer), FVector2D(RailX + Chamfer, LeftY), 0.70f * S, CyanHairline, CyanHairline);
		PushUnderstrokedLine(FVector2D(RailX, LeftY + Chamfer), FVector2D(RailX, LeftY + LeftClusterH - Chamfer), 0.70f * S, CyanHairline, CyanDim);
		PushUnderstrokedLine(FVector2D(RailX, LeftY + LeftClusterH - Chamfer), FVector2D(RailX + Chamfer, LeftY + LeftClusterH), 0.70f * S, CyanDim, CyanDim);
		PushUnderstrokedLine(FVector2D(RailX + Chamfer, LeftY + LeftClusterH), FVector2D(LeftX + 42.0f * S, LeftY + LeftClusterH), 0.70f * S, CyanDim, FLinearColor(0.24f, 0.66f, 0.92f, 0.0f));

		const float SpeedMs = Pawn->GetLocalVelocityCm().Size() * 0.01f;
		const bool bMatchingSpeed = Pawn->IsMatchingTargetSpeed();
		const int32 ThrPct = FMath::RoundToInt(Pawn->GetEffectiveThrottle() * 100.0f);
		const FLinearColor ThrColor = Pawn->IsBoosting()
			? FLinearColor(1.0f, 0.46f, 0.84f, 0.96f)
			: (bMatchingSpeed ? EmeraldBright : CyanBright);

		DrawGraduatedGauge(LeftX, LeftY + 46.0f * S, ClusterW, 5.5f * S, FMath::Abs(Pawn->GetEffectiveThrottle()), 4, ThrColor);

		// Divider between Propulsion and Target telemetry
		const float TgtY = LeftY + 72.0f * S;
		PushUnderstrokedLine(FVector2D(LeftX, TgtY - 6.0f * S), FVector2D(LeftX + ClusterW * 0.78f, TgtY - 6.0f * S), 0.58f * S, CyanHairline, FLinearColor(0.24f, 0.66f, 0.92f, 0.0f));

		const int64 LockedId = Pawn->GetLockedTargetId();
		FDisplayedRemoteShip LockedDisp;
		const bool bHasLockedShip = (LockedId >= 0 && Pawn->TryGetDisplayedRemoteShip(LockedId, LockedDisp) && LockedDisp.bAlive);
		const float LockProg = Pawn->GetMissileLockProgress();
		const bool bMslLocked = Pawn->IsMissileLocked();
		if (bHasLockedShip && !LockedDisp.bIsFriendly && (LockProg > 0.01f || bMslLocked))
		{
			DrawGraduatedGauge(LeftX, TgtY + 80.0f * S, ClusterW, 5.0f * S, bMslLocked ? 1.0f : LockProg, 4, AmberBright);
		}

		// =====================================================================
		// RIGHT OPTICAL AVIONICS CLUSTER (Viper Silhouette + Shield Arc + Ordnance)
		// =====================================================================
		const float RightX = Optical.RightX;
		const float RightY = Optical.RightY;
		const float RightClusterH = Optical.RightH;
		const float RightEdgeX = RightX + ClusterW + 10.0f * S;

		// Chamfered right optical guide rail with dark understroke
		PushUnderstrokedLine(FVector2D(RightEdgeX - 64.0f * S, RightY), FVector2D(RightEdgeX - Chamfer, RightY), 0.70f * S, CyanDim, CyanHairline);
		PushUnderstrokedLine(FVector2D(RightEdgeX - Chamfer, RightY), FVector2D(RightEdgeX, RightY + Chamfer), 0.70f * S, CyanHairline, CyanHairline);
		PushUnderstrokedLine(FVector2D(RightEdgeX, RightY + Chamfer), FVector2D(RightEdgeX, RightY + RightClusterH - Chamfer), 0.70f * S, CyanHairline, CyanDim);
		PushUnderstrokedLine(FVector2D(RightEdgeX, RightY + RightClusterH - Chamfer), FVector2D(RightEdgeX - Chamfer, RightY + RightClusterH), 0.70f * S, CyanDim, CyanDim);
		PushUnderstrokedLine(FVector2D(RightEdgeX - Chamfer, RightY + RightClusterH), FVector2D(RightEdgeX - 42.0f * S, RightY + RightClusterH), 0.70f * S, CyanDim, FLinearColor(0.24f, 0.66f, 0.92f, 0.0f));

		const float ShieldRatio = FMath::Clamp(Pawn->GetDisplayedPlayerShield() / 100.0f, 0.0f, 1.0f);
		const float HullRatio = FMath::Clamp(Pawn->GetDisplayedPlayerHp() / 100.0f, 0.0f, 1.0f);
		const FLinearColor ShieldCol = (ShieldRatio > 0.35f)
			? CyanBright
			: ((ShieldRatio > 0.15f) ? AmberBright : FLinearColor(1.0f, 0.28f, 0.24f, 0.96f));
		const FLinearColor HullCol = (HullRatio > 0.5f)
			? EmeraldBright
			: ((HullRatio > 0.25f) ? AmberBright : FLinearColor(1.0f, 0.28f, 0.24f, 0.98f));

		// Compact original Viper silhouette + functional curved shield arc (left side of right cluster)
		const float ShipIconCx = RightX + 34.0f * S;
		const float ShipIconCy = RightY + 56.0f * S;
		const float ArcOuterR = 30.0f * S;
		const float ArcInnerR = 25.5f * S;
		{
			constexpr int32 ArcSegs = 28;
			const float StartAng = -145.0f * (PI / 180.0f);
			const float SweepAng = 290.0f * (PI / 180.0f);
			const FLinearColor ArcHaloCol(0.01f, 0.025f, 0.055f, 0.74f);
			for (int32 i = 0; i < ArcSegs; ++i)
			{
				const float T0 = static_cast<float>(i) / static_cast<float>(ArcSegs);
				const float T1 = static_cast<float>(i + 1) / static_cast<float>(ArcSegs);
				const float A0 = StartAng + SweepAng * T0;
				const float A1 = StartAng + SweepAng * T1;
				const bool bLit = ((T0 + T1) * 0.5f <= ShieldRatio);
				const FLinearColor SegCol = bLit
					? FLinearColor(ShieldCol.R, ShieldCol.G, ShieldCol.B, 0.96f)
					: FLinearColor(0.02f, 0.08f, 0.16f, 0.62f);
				// Subtle dark ring halo behind arc segments for readability over sun
				const float HInR = ArcInnerR - 1.3f * S;
				const float HOutR = ArcOuterR + 1.3f * S;
				PushQuad(
					FVector2D(ShipIconCx + FMath::Sin(A0) * HInR, ShipIconCy - FMath::Cos(A0) * HInR), ArcHaloCol,
					FVector2D(ShipIconCx + FMath::Sin(A0) * HOutR, ShipIconCy - FMath::Cos(A0) * HOutR), ArcHaloCol,
					FVector2D(ShipIconCx + FMath::Sin(A1) * HOutR, ShipIconCy - FMath::Cos(A1) * HOutR), ArcHaloCol,
					FVector2D(ShipIconCx + FMath::Sin(A1) * HInR, ShipIconCy - FMath::Cos(A1) * HInR), ArcHaloCol
				);
				const FVector2D In0(ShipIconCx + FMath::Sin(A0) * ArcInnerR, ShipIconCy - FMath::Cos(A0) * ArcInnerR);
				const FVector2D Out0(ShipIconCx + FMath::Sin(A0) * ArcOuterR, ShipIconCy - FMath::Cos(A0) * ArcOuterR);
				const FVector2D Out1(ShipIconCx + FMath::Sin(A1) * ArcOuterR, ShipIconCy - FMath::Cos(A1) * ArcOuterR);
				const FVector2D In1(ShipIconCx + FMath::Sin(A1) * ArcInnerR, ShipIconCy - FMath::Cos(A1) * ArcInnerR);
				PushQuad(In0, SegCol, Out0, SegCol, Out1, SegCol, In1, SegCol);
			}
			// 5 subtle graduation ticks around shield arc (0/25/50/75/100%)
			for (int32 t = 0; t <= 4; ++t)
			{
				const float Ang = StartAng + SweepAng * (static_cast<float>(t) * 0.25f);
				const FVector2D P0(ShipIconCx + FMath::Sin(Ang) * (ArcOuterR + 1.0f * S), ShipIconCy - FMath::Cos(Ang) * (ArcOuterR + 1.0f * S));
				const FVector2D P1(ShipIconCx + FMath::Sin(Ang) * (ArcOuterR + 4.5f * S), ShipIconCy - FMath::Cos(Ang) * (ArcOuterR + 4.5f * S));
				PushUnderstrokedLine(P0, P1, 0.58f * S, CyanHairline, CyanDim);
			}

			// Original top-down Viper silhouette with subtle dark backing silhouette for sun contrast
			const float Sc = 1.0f * S;
			const float HaloSc = 1.08f * S;
			const FLinearColor ShipHalo(0.01f, 0.025f, 0.055f, 0.72f);
			const FLinearColor HullFill(HullCol.R * 0.62f, HullCol.G * 0.84f, HullCol.B * 0.90f, 0.82f);
			const FLinearColor HullCore(HullCol.R * 0.92f, HullCol.G * 0.98f, HullCol.B, 0.96f);
			// Dark halo silhouette pass
			{
				const FVector2D HNose(ShipIconCx, ShipIconCy - 17.5f * HaloSc);
				const FVector2D HMidL(ShipIconCx - 4.2f * HaloSc, ShipIconCy - 3.0f * HaloSc);
				const FVector2D HMidR(ShipIconCx + 4.2f * HaloSc, ShipIconCy - 3.0f * HaloSc);
				const FVector2D HTailL(ShipIconCx - 5.2f * HaloSc, ShipIconCy + 13.0f * HaloSc);
				const FVector2D HTailR(ShipIconCx + 5.2f * HaloSc, ShipIconCy + 13.0f * HaloSc);
				const FVector2D HTailC(ShipIconCx, ShipIconCy + 10.0f * HaloSc);
				const FVector2D HWingTipL(ShipIconCx - 16.5f * HaloSc, ShipIconCy + 9.5f * HaloSc);
				const FVector2D HWingRearL(ShipIconCx - 13.5f * HaloSc, ShipIconCy + 13.5f * HaloSc);
				const FVector2D HWingTipR(ShipIconCx + 16.5f * HaloSc, ShipIconCy + 9.5f * HaloSc);
				const FVector2D HWingRearR(ShipIconCx + 13.5f * HaloSc, ShipIconCy + 13.5f * HaloSc);
				PushTri(HNose, ShipHalo, HMidL, ShipHalo, HMidR, ShipHalo);
				PushQuad(HMidL, ShipHalo, HMidR, ShipHalo, HTailR, ShipHalo, HTailL, ShipHalo);
				PushTri(HTailL, ShipHalo, HTailR, ShipHalo, HTailC, ShipHalo);
				PushQuad(HMidL, ShipHalo, HWingTipL, ShipHalo, HWingRearL, ShipHalo, HTailL, ShipHalo);
				PushQuad(HMidR, ShipHalo, HTailR, ShipHalo, HWingRearR, ShipHalo, HWingTipR, ShipHalo);
			}
			const FVector2D Nose(ShipIconCx, ShipIconCy - 17.5f * Sc);
			const FVector2D MidL(ShipIconCx - 4.2f * Sc, ShipIconCy - 3.0f * Sc);
			const FVector2D MidR(ShipIconCx + 4.2f * Sc, ShipIconCy - 3.0f * Sc);
			const FVector2D TailL(ShipIconCx - 5.2f * Sc, ShipIconCy + 13.0f * Sc);
			const FVector2D TailR(ShipIconCx + 5.2f * Sc, ShipIconCy + 13.0f * Sc);
			const FVector2D TailC(ShipIconCx, ShipIconCy + 10.0f * Sc);
			// Fuselage
			PushTri(Nose, HullCore, MidL, HullFill, MidR, HullFill);
			PushQuad(MidL, HullFill, MidR, HullFill, TailR, HullFill, TailL, HullFill);
			PushTri(TailL, HullFill, TailR, HullFill, TailC, HullCore);
			// Swept outer wings
			const FVector2D WingTipL(ShipIconCx - 16.5f * Sc, ShipIconCy + 9.5f * Sc);
			const FVector2D WingRearL(ShipIconCx - 13.5f * Sc, ShipIconCy + 13.5f * Sc);
			const FVector2D WingTipR(ShipIconCx + 16.5f * Sc, ShipIconCy + 9.5f * Sc);
			const FVector2D WingRearR(ShipIconCx + 13.5f * Sc, ShipIconCy + 13.5f * Sc);
			PushQuad(MidL, HullFill, WingTipL, HullFill, WingRearL, HullCore, TailL, HullFill);
			PushQuad(MidR, HullFill, TailR, HullFill, WingRearR, HullCore, WingTipR, HullFill);
			// Canopy highlight
			PushTri(
				FVector2D(ShipIconCx, ShipIconCy - 8.5f * Sc), IceWhite,
				FVector2D(ShipIconCx - 2.0f * Sc, ShipIconCy - 1.0f * Sc), CyanBright,
				FVector2D(ShipIconCx + 2.0f * Sc, ShipIconCy - 1.0f * Sc), CyanBright
			);
		}

		// Compact graduated Shield & Hull bars to the right of the Viper silhouette
		const float DefBarX = RightX + 74.0f * S;
		const float DefBarW = ClusterW - 74.0f * S;
		DrawGraduatedGauge(DefBarX, RightY + 42.0f * S, DefBarW, 4.8f * S, ShieldRatio, 4, ShieldCol);
		DrawGraduatedGauge(DefBarX, RightY + 80.0f * S, DefBarW, 4.8f * S, HullRatio, 4, HullCol);

		// Ordnance divider + sleek translucent missile tube cells with dark understroke
		const float OrdY = RightY + 106.0f * S;
		PushUnderstrokedLine(FVector2D(RightX + ClusterW * 0.22f, OrdY - 6.0f * S), FVector2D(RightX + ClusterW, OrdY - 6.0f * S), 0.58f * S, FLinearColor(0.24f, 0.66f, 0.92f, 0.0f), CyanHairline);

		const int32 MslAmmo = Pawn->GetMissileAmmo();
		const int32 MaxMsl = FMath::Max(Pawn->GetMaxMissiles(), 1);
		const float CellGap = 6.0f * S;
		const float CellW = (ClusterW - CellGap * static_cast<float>(MaxMsl - 1)) / static_cast<float>(MaxMsl);
		const float CellY = OrdY + 22.0f * S;
		const float CellH = 6.5f * S;
		const float CellRim = 1.25f * S;
		const FLinearColor CellHalo(0.01f, 0.025f, 0.055f, 0.78f);
		for (int32 i = 0; i < MaxMsl; ++i)
		{
			const float Mx = RightX + static_cast<float>(i) * (CellW + CellGap);
			const FLinearColor CellBg(0.02f, 0.06f, 0.12f, 0.70f);
			PushQuad(
				FVector2D(Mx - CellRim, CellY - CellRim), CellHalo,
				FVector2D(Mx + CellW + CellRim, CellY - CellRim), CellHalo,
				FVector2D(Mx + CellW + CellRim, CellY + CellH + CellRim), CellHalo,
				FVector2D(Mx - CellRim, CellY + CellH + CellRim), CellHalo
			);
			PushQuad(
				FVector2D(Mx, CellY), CellBg,
				FVector2D(Mx + CellW, CellY), CellBg,
				FVector2D(Mx + CellW, CellY + CellH), CellBg,
				FVector2D(Mx, CellY + CellH), CellBg
			);
			if (i < MslAmmo)
			{
				const FLinearColor MslL(0.95f, 0.56f, 0.16f, 0.92f);
				const FLinearColor MslR(1.0f, 0.82f, 0.34f, 1.0f);
				PushQuad(
					FVector2D(Mx, CellY), MslL,
					FVector2D(Mx + CellW, CellY), MslR,
					FVector2D(Mx + CellW, CellY + CellH), MslR,
					FVector2D(Mx, CellY + CellH), MslL
				);
			}
			else if (i == MslAmmo)
			{
				const float RegenW = CellW * FMath::Clamp(Pawn->GetMissileRegenProgress(), 0.0f, 1.0f);
				if (RegenW > 1.0f)
				{
					const FLinearColor RegenCol(1.0f, 0.72f, 0.24f, 0.70f);
					PushQuad(
						FVector2D(Mx, CellY), RegenCol,
						FVector2D(Mx + RegenW, CellY), RegenCol,
						FVector2D(Mx + RegenW, CellY + CellH), RegenCol,
						FVector2D(Mx, CellY + CellH), RegenCol
					);
				}
			}
			const FLinearColor RimCol = (i < MslAmmo)
				? FLinearColor(1.0f, 0.80f, 0.34f, 0.78f)
				: FLinearColor(0.42f, 0.82f, 1.0f, 0.52f);
			PushUnderstrokedLine(FVector2D(Mx, CellY + CellH + 1.5f * S), FVector2D(Mx + CellW, CellY + CellH + 1.5f * S), 0.55f * S, RimCol, RimCol);
		}

		// Flush side avionics + collimator translucent triangles before drawing crisp text
		FlushBatchTris();

		// Left cluster text (deliberate hierarchy: micro-header, bold primary speed, concise target telemetry)
		DrawOpticalText(TEXT("PROPULSION"), CyanLabel, LeftX, LeftY + 4.0f * S, 0.74f * S);
		DrawOpticalText(
			FString::Printf(TEXT("%d M/S"), FMath::RoundToInt(SpeedMs)),
			IceWhite, LeftX, LeftY + 18.0f * S, 1.08f * S
		);
		const FString ThrState = FString::Printf(
			TEXT("THR %d%%%s"),
			ThrPct,
			Pawn->IsBoosting() ? TEXT("  AB") : (bMatchingSpeed ? TEXT("  MATCH") : TEXT(""))
		);
		DrawOpticalText(ThrState, ThrColor, LeftX + 94.0f * S, LeftY + 23.0f * S, 0.84f * S);

		DrawOpticalText(TEXT("TARGET  [T]"), CyanLabel, LeftX, TgtY, 0.74f * S);
		if (bHasLockedShip)
		{
			const float DistM = FVector::Distance(Pawn->GetActorLocation(), LockedDisp.PositionCm) * 0.01f;
			const float TargetSpdMps = Pawn->GetTargetSpeedMps();
			const FLinearColor TgtCol = LockedDisp.bIsFriendly ? EmeraldBright : AmberBright;
			const FString TgtName = Pawn->GetRemoteShipDisplayName(LockedId);
			DrawOpticalText(TgtName, TgtCol, LeftX, TgtY + 17.0f * S, 0.90f * S);
			DrawOpticalText(
				FString::Printf(TEXT("%.0fM"), DistM),
				IceWhite, LeftX + 136.0f * S, TgtY + 17.0f * S, 0.92f * S
			);
			const FString MatchStr = bMatchingSpeed
				? FString::Printf(TEXT("RV %d M/S  [M] LOCKED"), FMath::RoundToInt(TargetSpdMps))
				: FString::Printf(TEXT("SPD %d M/S  [M] MATCH"), FMath::RoundToInt(TargetSpdMps));
			DrawOpticalText(MatchStr, bMatchingSpeed ? EmeraldBright : CyanLabel, LeftX, TgtY + 38.0f * S, 0.78f * S);

			if (!LockedDisp.bIsFriendly && (LockProg > 0.01f || bMslLocked))
			{
				const FString LockLabel = bMslLocked
					? FString::Printf(TEXT("MSL LOCK  %.1fS"), Pawn->GetMissileLockRemainingSeconds())
					: FString::Printf(TEXT("ACQUIRING  %d%%"), FMath::RoundToInt(LockProg * 100.0f));
				DrawOpticalText(LockLabel, bMslLocked ? AmberBright : FLinearColor(1.0f, 0.84f, 0.36f, 0.94f), LeftX, TgtY + 59.0f * S, 0.80f * S);
			}
			else
			{
				DrawOpticalText(TEXT("TRACKING"), CyanDim, LeftX, TgtY + 59.0f * S, 0.76f * S);
			}
		}
		else
		{
			DrawOpticalText(TEXT("NO TARGET"), FLinearColor(0.62f, 0.80f, 0.90f, 0.76f), LeftX, TgtY + 19.0f * S, 0.88f * S);
			DrawOpticalText(TEXT("[T] ACQUIRE   [M] MATCH"), CyanDim, LeftX, TgtY + 40.0f * S, 0.76f * S);
		}

		// Right cluster text
		DrawOpticalText(TEXT("SHIP STATUS"), CyanLabel, RightX, RightY + 4.0f * S, 0.74f * S);
		DrawOpticalText(TEXT("SHLD"), CyanLabel, DefBarX, RightY + 23.0f * S, 0.76f * S);
		DrawOpticalText(
			FString::Printf(TEXT("%3d%%"), FMath::RoundToInt(ShieldRatio * 100.0f)),
			ShieldCol, DefBarX + 46.0f * S, RightY + 21.0f * S, 0.92f * S
		);
		DrawOpticalText(TEXT("HULL"), CyanLabel, DefBarX, RightY + 61.0f * S, 0.76f * S);
		DrawOpticalText(
			FString::Printf(TEXT("%3d%%"), FMath::RoundToInt(HullRatio * 100.0f)),
			HullCol, DefBarX + 46.0f * S, RightY + 59.0f * S, 0.92f * S
		);

		DrawOpticalText(TEXT("ORDNANCE"), CyanLabel, RightX, OrdY, 0.74f * S);
		DrawOpticalText(
			FString::Printf(TEXT("MSL %d/%d"), MslAmmo, MaxMsl),
			MslAmmo > 0 ? AmberBright : FLinearColor(1.0f, 0.36f, 0.28f, 0.94f),
			RightX + 132.0f * S, OrdY - 1.0f * S, 0.84f * S
		);
		const FString OrdStatus = bMslLocked
			? TEXT("[RMB] FIRE HOMING")
			: (MslAmmo > 0 ? TEXT("LMB LASER  |  RMB MSL") : TEXT("REARMING TUBES..."));
		DrawOpticalText(OrdStatus, bMslLocked ? AmberBright : CyanLabel, RightX, CellY + 14.0f * S, 0.76f * S);

		// =====================================================================
		// SMOOTH TRANSLUCENT COBALT-BLUE 3D HOLOGRAPHIC SPHERE RADAR
		// =====================================================================
		FVector2D ProjectorAnchor(Cx, H * 0.91f);
		ProjectAnchor(FVector(90.0f, 0.0f, -38.5f), ProjectorAnchor);

		FVector2D SphereAnchorScreen(Cx, H * 0.82f);
		ProjectAnchor(FVector(90.0f, 0.0f, -25.0f), SphereAnchorScreen);
		FVector2D SphereEdgeScreen(Cx + 96.0f * S, SphereAnchorScreen.Y);
		ProjectAnchor(FVector(90.0f, 10.2f, -25.0f), SphereEdgeScreen);

		constexpr float TiltRad = 24.0f * (PI / 180.0f);
		const float CosTilt = FMath::Cos(TiltRad);
		const float SinTilt = FMath::Sin(TiltRad);
		constexpr float PerspDist = 4.2f;
		const float LimbRatio = PerspDist / FMath::Sqrt(PerspDist * PerspDist - 1.0f);

		const float TopClearanceY = Cy + RingRadius + 10.0f * S;
		const float BottomLabelReserve = 19.0f * S;
		const float BottomClearanceY = H - BottomLabelReserve;
		const float AvailBandH = FMath::Max(72.0f * S, BottomClearanceY - TopClearanceY);
		const float MaxFitR = FMath::Max(34.0f * S, (AvailBandH - 6.0f * S) / (2.0f * LimbRatio));
		const float ProjectedR = FMath::Abs(SphereEdgeScreen.X - SphereAnchorScreen.X);
		const float SphereR = FMath::Clamp(ProjectedR, 44.0f * S, FMath::Min(MaxFitR, 108.0f * S));
		const float LimbR = SphereR * LimbRatio;

		const float SphereCx = FMath::Clamp(SphereAnchorScreen.X, LimbR + 18.0f * S, W - LimbR - 18.0f * S);
		const float MinSphereCy = TopClearanceY + LimbR + 2.0f * S;
		const float MaxSphereCy = BottomClearanceY - LimbR;
		const float IdealSphereCy = FMath::Min(SphereAnchorScreen.Y, ProjectorAnchor.Y - LimbR * 0.80f);
		const float SphereCy = (MinSphereCy <= MaxSphereCy)
			? FMath::Clamp(IdealSphereCy, MinSphereCy, MaxSphereCy)
			: MaxSphereCy;

		// Project 3D unit-sphere coordinates (Nx=+Right, Ny=+Forward, Nz=+Up) with tilted view + perspective
		auto ProjectSpherePt = [&](float Nx, float Ny, float Nz, FVector2D& OutPt, float& OutDepthY)
		{
			const float Vy = Ny * CosTilt - Nz * SinTilt;
			const float Vz = Ny * SinTilt + Nz * CosTilt;
			const float Persp = PerspDist / FMath::Max(1.0f, PerspDist + Vy);
			OutPt.X = SphereCx + Nx * SphereR * Persp;
			OutPt.Y = SphereCy - Vz * SphereR * Persp;
			OutDepthY = Vy;
		};

		// Precompute static sphere polar shading mesh & dashed equator segments once (zero per-frame trig/heap churn)
		struct FHoloSphereCache
		{
			enum
			{
				Segs = 64,
				Rings = 8, // 0..6 interior+limb (r <= 1.0), 7 outer luminous halo (r = 1.11)
				EqDashes = 44
			};

			float CosA[Segs];
			float SinA[Segs];
			float RingR[Rings];
			FLinearColor RingCol[Rings][Segs];
			FLinearColor CenterCol;

			FVector EqDashA[EqDashes];
			FVector EqDashB[EqDashes];
		};

		static const FHoloSphereCache HoloCache = []()
		{
			FHoloSphereCache Cache;
			const float Radii[FHoloSphereCache::Rings] = { 0.22f, 0.44f, 0.64f, 0.80f, 0.91f, 0.975f, 1.00f, 1.11f };
			for (int32 r = 0; r < FHoloSphereCache::Rings; ++r)
			{
				Cache.RingR[r] = Radii[r];
			}

			// Key light from upper-left front, giving rich dimensional glass shading
			const FVector KeyDir = FVector(-0.38f, 0.54f, 0.75f).GetSafeNormal();
			const FVector HalfDir = (KeyDir + FVector(0.0f, 0.0f, 1.0f)).GetSafeNormal();

			auto EvalSphereVertexColor = [&](float U, float V, float Rad) -> FLinearColor
			{
				if (Rad > 1.0001f)
				{
					// Soft outer luminous bloom falloff to zero alpha (no hard outline)
					return FLinearColor(0.18f, 0.62f, 1.0f, 0.0f);
				}
				const float R2 = FMath::Min(Rad * Rad, 1.0f);
				const float Nz = FMath::Sqrt(FMath::Max(0.0f, 1.0f - R2));
				const FVector N(U, V, Nz);

				// Fresnel rim glow (stronger near spherical limb, transparent in interior)
				const float Fresnel = FMath::Pow(1.0f - Nz, 2.05f);
				// Directional diffuse + soft glossy glass highlight
				const float NdotL = FMath::Max(0.0f, FVector::DotProduct(N, KeyDir));
				const float Spec = FMath::Pow(FMath::Max(0.0f, FVector::DotProduct(N, HalfDir)), 7.0f);
				// Soft lower projector uplight entering from bottom emitter well (V < 0)
				const float LowerLight = FMath::Pow(FMath::Max(0.0f, -V), 1.45f) * (0.35f + 0.65f * (1.0f - Nz * 0.55f));

				// Deep translucent cobalt-blue base transitioning to luminous ice-cobalt at rim & uplight
				const float Cr = 0.04f + 0.13f * Fresnel + 0.18f * Spec + 0.11f * LowerLight;
				const float Cg = 0.20f + 0.42f * Fresnel + 0.26f * Spec + 0.34f * LowerLight + 0.06f * NdotL;
				const float Cb = 0.64f + 0.36f * Fresnel + 0.22f * Spec + 0.32f * LowerLight + 0.10f * NdotL;
				const float Alpha = FMath::Clamp(
					0.19f + 0.38f * Fresnel + 0.11f * Spec + 0.22f * LowerLight,
					0.16f, 0.68f
				);
				return FLinearColor(FMath::Min(Cr, 1.0f), FMath::Min(Cg, 1.0f), FMath::Min(Cb, 1.0f), Alpha);
			};

			Cache.CenterCol = EvalSphereVertexColor(0.0f, 0.0f, 0.0f);
			for (int32 s = 0; s < FHoloSphereCache::Segs; ++s)
			{
				const float Ang = (static_cast<float>(s) / static_cast<float>(FHoloSphereCache::Segs)) * 2.0f * PI;
				const float C = FMath::Cos(Ang);
				const float Sn = FMath::Sin(Ang);
				Cache.CosA[s] = C;
				Cache.SinA[s] = Sn;
				for (int32 r = 0; r < FHoloSphereCache::Rings; ++r)
				{
					const float Rad = Cache.RingR[r];
					// Screen-up V is +Sn (screen Y = Cy - V*R)
					Cache.RingCol[r][s] = EvalSphereVertexColor(C * Rad, Sn * Rad, Rad);
				}
			}

			// Precompute 44 warm amber equatorial dashes (each dash spans ~58% of its pitch)
			for (int32 d = 0; d < FHoloSphereCache::EqDashes; ++d)
			{
				const float Step = (2.0f * PI) / static_cast<float>(FHoloSphereCache::EqDashes);
				const float Phi0 = static_cast<float>(d) * Step;
				const float Phi1 = Phi0 + Step * 0.56f;
				Cache.EqDashA[d] = FVector(FMath::Sin(Phi0), FMath::Cos(Phi0), 0.0f);
				Cache.EqDashB[d] = FVector(FMath::Sin(Phi1), FMath::Cos(Phi1), 0.0f);
			}
			return Cache;
		}();

		// 1. Soft lower projector light plume rising from emitter well into the lower sphere (no hard rays)
		{
			const float EmitterY = FMath::Clamp(ProjectorAnchor.Y, SphereCy + LimbR * 0.72f, H - 2.0f);
			const float BaseHalfW = LimbR * 0.54f;
			const float TopHalfW = LimbR * 0.86f;
			const float TopY = SphereCy + LimbR * 0.18f;
			const FLinearColor PlumeCenterBot(0.24f, 0.76f, 1.0f, 0.34f);
			const FLinearColor PlumeCenterTop(0.14f, 0.56f, 1.0f, 0.0f);
			const FLinearColor PlumeEdge(0.10f, 0.46f, 0.96f, 0.0f);

			const FVector2D BotC(SphereCx, EmitterY);
			const FVector2D BotL(SphereCx - BaseHalfW, EmitterY);
			const FVector2D BotR(SphereCx + BaseHalfW, EmitterY);
			const FVector2D TopC(SphereCx, TopY);
			const FVector2D TopL(SphereCx - TopHalfW, TopY);
			const FVector2D TopR(SphereCx + TopHalfW, TopY);
			PushQuad(BotL, PlumeEdge, BotC, PlumeCenterBot, TopC, PlumeCenterTop, TopL, PlumeEdge);
			PushQuad(BotC, PlumeCenterBot, BotR, PlumeEdge, TopR, PlumeEdge, TopC, PlumeCenterTop);
		}

		// 2. Smooth translucent cobalt-blue floating glass sphere (non-overlapping polar triangle strips)
		{
			const FVector2D CenterPt(SphereCx, SphereCy);
			// Inner fan (center -> ring 0)
			const float R0 = LimbR * HoloCache.RingR[0];
			for (int32 s = 0; s < FHoloSphereCache::Segs; ++s)
			{
				const int32 sn = (s + 1) % FHoloSphereCache::Segs;
				const FVector2D P0(SphereCx + HoloCache.CosA[s] * R0, SphereCy - HoloCache.SinA[s] * R0);
				const FVector2D P1(SphereCx + HoloCache.CosA[sn] * R0, SphereCy - HoloCache.SinA[sn] * R0);
				PushTri(CenterPt, HoloCache.CenterCol, P0, HoloCache.RingCol[0][s], P1, HoloCache.RingCol[0][sn]);
			}
			// Concentric non-overlapping rings (0..6 interior/limb, 6..7 soft outer glow skirt)
			for (int32 r = 0; r < FHoloSphereCache::Rings - 1; ++r)
			{
				const float Ra = LimbR * HoloCache.RingR[r];
				const float Rb = LimbR * HoloCache.RingR[r + 1];
				for (int32 s = 0; s < FHoloSphereCache::Segs; ++s)
				{
					const int32 sn = (s + 1) % FHoloSphereCache::Segs;
					const FVector2D A0(SphereCx + HoloCache.CosA[s] * Ra, SphereCy - HoloCache.SinA[s] * Ra);
					const FVector2D A1(SphereCx + HoloCache.CosA[sn] * Ra, SphereCy - HoloCache.SinA[sn] * Ra);
					const FVector2D B1(SphereCx + HoloCache.CosA[sn] * Rb, SphereCy - HoloCache.SinA[sn] * Rb);
					const FVector2D B0(SphereCx + HoloCache.CosA[s] * Rb, SphereCy - HoloCache.SinA[s] * Rb);
					PushQuad(
						A0, HoloCache.RingCol[r][s],
						A1, HoloCache.RingCol[r][sn],
						B1, HoloCache.RingCol[r + 1][sn],
						B0, HoloCache.RingCol[r + 1][s]
					);
				}
			}
		}

		// 3. Warm amber dashed equator helper (Pass 0 = receding far half, Pass 1 = near half)
		auto PushAmberEquatorPass = [&](int32 Pass)
		{
			for (int32 d = 0; d < FHoloSphereCache::EqDashes; ++d)
			{
				FVector2D Pa, Pb;
				float Da = 0.0f, Db = 0.0f;
				ProjectSpherePt(HoloCache.EqDashA[d].X, HoloCache.EqDashA[d].Y, 0.0f, Pa, Da);
				ProjectSpherePt(HoloCache.EqDashB[d].X, HoloCache.EqDashB[d].Y, 0.0f, Pb, Db);
				const float MidD = 0.5f * (Da + Db);
				const bool bIsNear = (MidD <= 0.0f);
				if ((Pass == 0 && bIsNear) || (Pass == 1 && !bIsNear))
				{
					continue;
				}
				const float T = FMath::Clamp(0.5f - MidD * 0.5f, 0.0f, 1.0f);
				const FLinearColor DashCol(
					FMath::Lerp(0.72f, 1.0f, T),
					FMath::Lerp(0.36f, 0.64f, T),
					FMath::Lerp(0.12f, 0.22f, T),
					FMath::Lerp(0.30f, 0.94f, T)
				);
				const float HalfW = FMath::Lerp(0.85f, 1.35f, T) * S;
				if (bIsNear)
				{
					const FLinearColor GlowCol(1.0f, 0.56f, 0.16f, 0.22f * T);
					PushLineQuad(Pa, Pb, HalfW * 2.1f, GlowCol, GlowCol);
				}
				PushLineQuad(Pa, Pb, HalfW, DashCol, DashCol);
			}
		};

		// Back-half warm amber dashed equator behind interior contacts
		PushAmberEquatorPass(0);

		// 4. Compact original own-ship Viper glyph at projected sphere origin (0, 0, 0)
		{
			FVector2D OriginPt;
			float DummyD = 0.0f;
			ProjectSpherePt(0.0f, 0.0f, 0.0f, OriginPt, DummyD);
			const float Sc = 1.0f * S;
			const FLinearColor HaloCol(0.32f, 0.88f, 1.0f, 0.26f);
			PushDiamondFilled(OriginPt, 9.5f * Sc, HaloCol, FLinearColor(0.20f, 0.72f, 1.0f, 0.0f));

			const FLinearColor OwnHull(0.78f, 0.96f, 1.0f, 0.96f);
			const FLinearColor OwnWing(0.42f, 0.86f, 1.0f, 0.88f);
			const FVector2D Nose(OriginPt.X, OriginPt.Y - 6.8f * Sc);
			const FVector2D WingL(OriginPt.X - 6.2f * Sc, OriginPt.Y + 4.0f * Sc);
			const FVector2D WingR(OriginPt.X + 6.2f * Sc, OriginPt.Y + 4.0f * Sc);
			const FVector2D Tail(OriginPt.X, OriginPt.Y + 2.2f * Sc);
			PushTri(Nose, OwnHull, WingL, OwnWing, Tail, OwnHull);
			PushTri(Nose, OwnHull, Tail, OwnHull, WingR, OwnWing);
			PushDiamondFilled(FVector2D(OriginPt.X, OriginPt.Y + 3.2f * Sc), 2.1f * Sc, AmberBright, FLinearColor(1.0f, 0.52f, 0.14f, 0.0f));
		}

		// 5. Collect all real 3D contacts (stations, gates, beacons, remote ships) in ship-relative XYZ clamped at 600 m
		struct FSphereContact
		{
			FVector2D BlipPt;
			FVector2D FootPt;
			float DepthY = 0.0f;
			FLinearColor Color;
			float SizePx = 4.0f;
			bool bLocked = false;
		};

		static TArray<FSphereContact> Contacts;
		Contacts.Reset();
		const FVector LocalPos = Pawn->GetActorLocation();
		const FQuat InvShipQuat = Pawn->GetShipQuat().Inverse();
		const float SphereRangeCm = Pawn->IsCarriersAssault() ? CarriersGravidarRangeCm : GravidarRangeCm;

		auto AddSphereContact = [&](const FVector& WorldPos, const FLinearColor& Col, float SizePx, bool bLocked)
		{
			const FVector Rel = InvShipQuat.RotateVector(WorldPos - LocalPos);
			float Nx = Rel.Y / SphereRangeCm; // +Right
			float Ny = Rel.X / SphereRangeCm; // +Forward
			float Nz = Rel.Z / SphereRangeCm; // +Up
			const float Len = FMath::Sqrt(Nx * Nx + Ny * Ny + Nz * Nz);
			if (Len > 1.0f)
			{
				Nx /= Len;
				Ny /= Len;
				Nz /= Len;
			}
			FSphereContact& C = Contacts.AddDefaulted_GetRef();
			ProjectSpherePt(Nx, Ny, Nz, C.BlipPt, C.DepthY);
			float FootDepth = 0.0f;
			ProjectSpherePt(Nx, Ny, 0.0f, C.FootPt, FootDepth);
			C.Color = Col;
			C.SizePx = SizePx;
			C.bLocked = bLocked;
		};

		const ASpaceArenaGameMode* GameMode = GetWorld() ? Cast<ASpaceArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
		const bool bCarriers = GameMode && GameMode->IsCarriersLayout();
		if (GameMode && !bCarriers)
		{
			for (const FVector& GateLoc : GameMode->GetGateLocationsCm())
			{
				AddSphereContact(GateLoc, FLinearColor(0.32f, 0.90f, 1.0f, 0.90f), 4.2f * S, false);
			}
			for (const FVector& BeaconLoc : GameMode->GetBeaconLocationsCm())
			{
				AddSphereContact(BeaconLoc, FLinearColor(0.96f, 0.76f, 0.24f, 0.90f), 3.8f * S, false);
			}
		}

		if (bCarriers)
		{
			const TArray<FVector> CarrierBlips = GameMode->GetCarrierBlipLocationsCm();
			if (CarrierBlips.Num() == 2)
			{
				AddSphereContact(CarrierBlips[0], FLinearColor(0.34f, 0.76f, 1.0f, 0.94f), 5.2f * S, false);
				AddSphereContact(CarrierBlips[1], FLinearColor(1.0f, 0.48f, 0.22f, 0.94f), 5.2f * S, false);
			}
		}
		else
		{
			// Vanguard & Syndicate stations
			AddSphereContact(USpaceArenaVisualAssets::ServerPosToUe(FVector(-320.0f, 20.0f, 0.0f)), FLinearColor(0.34f, 0.76f, 1.0f, 0.94f), 5.2f * S, false);
			AddSphereContact(USpaceArenaVisualAssets::ServerPosToUe(FVector(320.0f, -20.0f, 0.0f)), FLinearColor(1.0f, 0.48f, 0.22f, 0.94f), 5.2f * S, false);
		}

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
			const bool bLocked = (!Disp.bIsFriendly && Entity.Id == LockedId);
			const FLinearColor Col = bLocked
				? FLinearColor(1.0f, 0.84f, 0.22f, 1.0f)
				: (Disp.bIsFriendly ? FLinearColor(0.26f, 0.96f, 0.56f, 0.96f) : FLinearColor(1.0f, 0.30f, 0.24f, 0.98f));
			AddSphereContact(Disp.PositionCm, Col, (bLocked ? 5.8f : 4.6f) * S, bLocked);
		}

		// Sort far-to-near so nearer 3D contacts cleanly overdraw receding ones
		Contacts.Sort([](const FSphereContact& A, const FSphereContact& B)
		{
			return A.DepthY > B.DepthY;
		});

		for (const FSphereContact& C : Contacts)
		{
			const float Depth01 = FMath::Clamp(0.5f - C.DepthY * 0.5f, 0.0f, 1.0f);
			const float Alpha = C.bLocked ? FMath::Lerp(0.84f, 1.0f, Depth01) : FMath::Lerp(0.52f, 0.98f, Depth01);
			const FLinearColor CoreCol(C.Color.R, C.Color.G, C.Color.B, Alpha);
			const FLinearColor HaloCol(C.Color.R, C.Color.G, C.Color.B, Alpha * 0.38f);
			const FLinearColor ZeroCol(C.Color.R, C.Color.G, C.Color.B, 0.0f);
			const FLinearColor StalkCol(C.Color.R, C.Color.G, C.Color.B, Alpha * 0.52f);

			// Elevation stalk from equatorial foot to 3D contact position
			if (FVector2D::DistSquared(C.FootPt, C.BlipPt) > 2.25f)
			{
				PushLineQuad(C.FootPt, C.BlipPt, 0.65f * S, StalkCol, CoreCol);
				PushDiamondFilled(C.FootPt, 2.0f * S, StalkCol, ZeroCol);
			}

			// Luminous contact halo + crisp core diamond glyph
			const float R = C.SizePx * FMath::Lerp(0.82f, 1.15f, Depth01);
			PushDiamondFilled(C.BlipPt, R * 1.95f, HaloCol, ZeroCol);
			PushDiamondFilled(C.BlipPt, R * 0.88f, IceWhite, CoreCol);

			// Selected target: crisp luminous amber outer diamond bracket
			if (C.bLocked)
			{
				const float DR = R + 4.2f * S;
				const FLinearColor SelCol(1.0f, 0.88f, 0.28f, 0.98f);
				const FVector2D Top(C.BlipPt.X, C.BlipPt.Y - DR);
				const FVector2D Right(C.BlipPt.X + DR, C.BlipPt.Y);
				const FVector2D Bot(C.BlipPt.X, C.BlipPt.Y + DR);
				const FVector2D Left(C.BlipPt.X - DR, C.BlipPt.Y);
				const float Thick = 0.85f * S;
				PushLineQuad(Top, Right, Thick, SelCol, SelCol);
				PushLineQuad(Right, Bot, Thick, SelCol, SelCol);
				PushLineQuad(Bot, Left, Thick, SelCol, SelCol);
				PushLineQuad(Left, Top, Thick, SelCol, SelCol);
			}
		}

		// 6. Front-half warm amber dashed equator wrapping over the near hemisphere
		PushAmberEquatorPass(1);

		// Flush entire translucent 3D holographic sphere + equator + contacts in one batched draw
		FlushBatchTris();

		// Minimal range caption anchored cleanly below the sphere
		return;
	}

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

	auto DrawRightAlignedText = [&](const FString& Str, const FLinearColor& Col, float RightX, float Ty, float Scale)
	{
		float TW = 0.0f;
		float TH = 0.0f;
		GetTextSize(Str, TW, TH, Font, Scale);
		DrawGaugeText(Str, Col, RightX - TW, Ty, Scale);
	};

	auto DrawSegmentedBar = [&](float Bx, float By, float Bw, float Bh, float Ratio, int32 NumSegs, const FLinearColor& FillCol)
	{
		const float SegGap = 2.0f * S;
		const float SegW = (Bw - SegGap * static_cast<float>(NumSegs - 1)) / static_cast<float>(NumSegs);
		const int32 LitSegs = FMath::Clamp(FMath::RoundToInt(Ratio * static_cast<float>(NumSegs)), 0, NumSegs);
		const FLinearColor EmptyCol(0.08f, 0.14f, 0.22f, 0.78f);
		for (int32 i = 0; i < NumSegs; ++i)
		{
			const float Sx = Bx + static_cast<float>(i) * (SegW + SegGap);
			DrawRect(i < LitSegs ? FillCol : EmptyCol, Sx, By, SegW, Bh);
		}
	};

	const float PanelW = 290.0f * S;
	const float PanelH = 128.0f * S;
	const float PanelX = 24.0f * S;
	const float PanelY = Canvas->SizeY - PanelH - 42.0f * S;
	const FLinearColor Bg(0.02f, 0.04f, 0.09f, 0.86f);
	const FLinearColor Border(0.18f, 0.88f, 1.0f, 0.65f);
	const FLinearColor LabelCol(0.68f, 0.88f, 0.96f, 0.95f);

	DrawRect(Bg, PanelX, PanelY, PanelW, PanelH);
	DrawBoxOutline(PanelX, PanelY, PanelW, PanelH, Border, 1.4f * S);

	const float Pad = 12.0f * S;
	const float InnerRightX = PanelX + PanelW - Pad;
	const float SegX = PanelX + Pad + 44.0f * S;
	const float SegH = 11.0f * S;

	// SHLD
	const float ShldRowY = PanelY + 12.0f * S;
	DrawGaugeText(TEXT("SHLD"), LabelCol, PanelX + Pad, ShldRowY - 1.0f * S, 0.82f * S);
	DrawSegmentedBar(SegX, ShldRowY + 1.0f * S, 152.0f * S, SegH, ShieldRatio, 14, FLinearColor(0.20f, 0.86f, 1.0f, 0.96f));
	DrawRightAlignedText(FString::Printf(TEXT("%.0f%%"), ShieldRatio * 100.0f), FLinearColor::White, InnerRightX, ShldRowY - 1.0f * S, 0.84f * S);

	// HULL
	const float HullRowY = PanelY + 34.0f * S;
	const FLinearColor HullCol = HullRatio > 0.5f
		? FLinearColor(0.24f, 0.92f, 0.54f, 0.96f)
		: (HullRatio > 0.25f ? FLinearColor(0.98f, 0.72f, 0.16f, 0.96f) : FLinearColor(0.98f, 0.24f, 0.22f, 0.96f));
	DrawGaugeText(TEXT("HULL"), LabelCol, PanelX + Pad, HullRowY - 1.0f * S, 0.82f * S);
	DrawSegmentedBar(SegX, HullRowY + 1.0f * S, 152.0f * S, SegH, HullRatio, 14, HullCol);
	DrawRightAlignedText(FString::Printf(TEXT("%.0f%%"), HullRatio * 100.0f), FLinearColor::White, InnerRightX, HullRowY - 1.0f * S, 0.84f * S);

	// THROTTLE + SPEED
	const float ThrRowY = PanelY + 56.0f * S;
	const float SpeedMs = Pawn->GetLocalVelocityCm().Size() * 0.01f;
	const bool bMatchingSpeed = Pawn->IsMatchingTargetSpeed();
	const int64 LockedId = Pawn->GetLockedTargetId();
	const float TargetSpdMps = Pawn->GetTargetSpeedMps();
	const FLinearColor ThrCol = Pawn->IsBoosting()
		? FLinearColor(1.0f, 0.35f, 0.78f, 0.96f)
		: (bMatchingSpeed ? FLinearColor(0.20f, 0.95f, 0.68f, 0.96f) : FLinearColor(0.24f, 0.92f, 1.0f, 0.96f));
	DrawGaugeText(TEXT("THR"), LabelCol, PanelX + Pad, ThrRowY - 1.0f * S, 0.82f * S);
	DrawSegmentedBar(SegX, ThrRowY + 1.0f * S, 118.0f * S, SegH, FMath::Abs(Pawn->GetEffectiveThrottle()), 11, ThrCol);
	DrawRightAlignedText(
		FString::Printf(TEXT("%.0f%% | %.0f m/s"), Pawn->GetEffectiveThrottle() * 100.0f, SpeedMs),
		FLinearColor::White, InnerRightX, ThrRowY - 1.0f * S, 0.78f * S
	);

	// TARGET / SPEED MATCH LINE
	const float TgtRowY = PanelY + 78.0f * S;
	DrawRect(FLinearColor(0.18f, 0.88f, 1.0f, 0.22f), PanelX + Pad, TgtRowY - 3.0f * S, PanelW - Pad * 2.0f, 1.0f);
	FLinearColor MatchCol(0.62f, 0.74f, 0.84f, 0.90f);
	FString MatchText = TEXT("TARGET [T]  NONE");
	if (bMatchingSpeed)
	{
		MatchCol = FLinearColor(0.22f, 0.96f, 0.68f, 0.98f);
		MatchText = FString::Printf(TEXT("MATCH [M] ON · %.0f m/s"), FMath::Max(0.0f, TargetSpdMps));
	}
	else if (LockedId >= 0)
	{
		MatchCol = FLinearColor(1.0f, 0.84f, 0.26f, 0.98f);
		MatchText = FString::Printf(TEXT("TGT [T] %s · %.0f m/s"), *Pawn->GetRemoteShipDisplayName(LockedId), FMath::Max(0.0f, TargetSpdMps));
	}
	DrawGaugeText(MatchText, MatchCol, PanelX + Pad, TgtRowY + 1.0f * S, 0.78f * S);

	// BOTTOM ORDNANCE ROW: Torpedo status in Carriers mode, 4 missile rack tubes in Arena mode
	const float OrdRowY = PanelY + 101.0f * S;
	const float BarW = PanelW - Pad * 2.0f;
	if (Pawn->IsCarriersAssault())
	{
		const int32 TorpAmmo = Pawn->GetTorpedoAmmo();
		const int32 TorpMax = FMath::Max(1, Pawn->GetMaxTorpedoes());
		const float ReloadRem = Pawn->GetTorpedoReloadRemainingSec();
		const float ReloadProg = Pawn->GetTorpedoCooldownProgress();
		const float ResupplyFlash = Pawn->GetResupplyFlashAlpha();
		const FLinearColor AmberReady(1.0f, 0.68f, 0.16f, 0.98f);
		const FLinearColor AmberDim(0.42f, 0.26f, 0.09f, 0.75f);

		// Pointed amber warhead icons
		const float IconW = 24.0f * S;
		const float IconH = 12.0f * S;
		const float IconGap = 8.0f * S;
		const float TipLen = 6.0f * S;
		for (int32 i = 0; i < TorpMax; ++i)
		{
			const float Ix = PanelX + Pad + static_cast<float>(i) * (IconW + IconGap);
			const float Iy = OrdRowY + 2.0f * S;
			const bool bReady = (i < TorpAmmo);
			const float BodyW = IconW - TipLen;
			DrawRect(FLinearColor(0.06f, 0.08f, 0.13f, 0.90f), Ix, Iy, BodyW, IconH);
			if (bReady)
			{
				DrawRect(AmberReady, Ix + 1.0f * S, Iy + 1.0f * S, BodyW - 1.0f * S, IconH - 2.0f * S);
			}
			else if (i == TorpAmmo && ReloadProg > 0.01f)
			{
				DrawRect(FLinearColor(0.85f, 0.50f, 0.12f, 0.85f), Ix + 1.0f * S, Iy + 1.0f * S, (BodyW - 1.0f * S) * FMath::Clamp(ReloadProg, 0.0f, 1.0f), IconH - 2.0f * S);
			}
			const FLinearColor OutlineCol = bReady ? AmberReady : AmberDim;
			const float MidY = Iy + IconH * 0.5f;
			DrawLine(Ix, Iy, Ix + BodyW, Iy, OutlineCol, 1.4f * S);
			DrawLine(Ix, Iy + IconH, Ix + BodyW, Iy + IconH, OutlineCol, 1.4f * S);
			DrawLine(Ix, Iy, Ix, Iy + IconH, OutlineCol, 1.4f * S);
			DrawLine(Ix + BodyW, Iy, Ix + IconW, MidY, OutlineCol, 1.6f * S);
			DrawLine(Ix + BodyW, Iy + IconH, Ix + IconW, MidY, OutlineCol, 1.6f * S);
			if (bReady)
			{
				DrawLine(Ix + BodyW, MidY, Ix + IconW - 1.5f * S, MidY, AmberReady, 3.0f * S);
			}
		}

		const FString TorpLabel = FString::Printf(TEXT("TORP %d/%d"), TorpAmmo, TorpMax);
		const float LabelX = PanelX + Pad + static_cast<float>(TorpMax) * (IconW + IconGap) + 4.0f * S;
		DrawGaugeText(TorpLabel, TorpAmmo > 0 ? AmberReady : FLinearColor(0.75f, 0.45f, 0.25f, 0.92f), LabelX, OrdRowY, 0.84f * S);

		if (ResupplyFlash > 0.02f)
		{
			DrawRightAlignedText(TEXT("RESUPPLIED"), FLinearColor(0.24f, 1.0f, 0.62f, 0.98f), InnerRightX, OrdRowY + 1.0f * S, 0.76f * S);
		}
		else if (TorpAmmo < TorpMax && ReloadRem > 0.05f)
		{
			DrawRightAlignedText(FString::Printf(TEXT("RELOAD %.0fs"), ReloadRem), FLinearColor(0.95f, 0.78f, 0.36f, 0.92f), InnerRightX, OrdRowY + 1.0f * S, 0.76f * S);
		}
		else if (TorpAmmo < TorpMax)
		{
			DrawRightAlignedText(TEXT("RESUPPLY"), FLinearColor(1.0f, 0.72f, 0.26f, 0.92f), InnerRightX, OrdRowY + 1.0f * S, 0.76f * S);
		}
	}
	else
	{
		const int32 Ammo = Pawn->GetMissileAmmo();
		const int32 MaxAmmo = Pawn->GetMaxMissiles();
		const float Gap = 5.0f * S;
		const float TubeW = (BarW - Gap * static_cast<float>(MaxAmmo - 1)) / static_cast<float>(FMath::Max(1, MaxAmmo));
		for (int32 i = 0; i < MaxAmmo; ++i)
		{
			const float Tx = PanelX + Pad + static_cast<float>(i) * (TubeW + Gap);
			const bool bReady = (i < Ammo);
			const float Ratio = bReady ? 1.0f : ((i == Ammo) ? Pawn->GetMissileRegenProgress() : 0.0f);
			DrawProgressBar(Tx, OrdRowY + 1.0f * S, TubeW, 12.0f * S, Ratio, bReady ? FLinearColor(1.0f, 0.62f, 0.16f) : FLinearColor(0.55f, 0.34f, 0.12f), GaugeBackingColor, Border, S);
		}
	}
}

void ASpaceArenaHud::DrawControlsStrip(const ASpaceArenaPawn* Pawn, UFont* Font, float S)
{
	struct FControlPair
	{
		FString Key;
		FString Action;
		bool bAmber = false;
	};

	TArray<FControlPair> Pairs;
	if (Pawn->IsCarriersAssault())
	{
		Pairs = {
			{ TEXT("LMB"), TEXT("Laser"), false },
			{ TEXT("RMB"), TEXT("Missile/Torp"), false },
			{ TEXT("W/S"), TEXT("Throttle"), false },
			{ TEXT("Shift"), TEXT("Boost"), false },
			{ TEXT("T"), TEXT("Ship"), false },
			{ TEXT("R"), TEXT("Capital"), false },
			{ TEXT("Y"), TEXT("Reticle"), false },
			{ TEXT("H"), TEXT("Threat"), false },
			{ TEXT("M"), TEXT("Match"), false },
			{ TEXT("V"), TEXT("View"), false },
			{ TEXT("Esc"), TEXT("Menu"), false },
		};
	}
	else
	{
		Pairs = {
			{ TEXT("LMB"), TEXT("Laser"), false },
			{ TEXT("RMB"), TEXT("Missile"), false },
			{ TEXT("W/S"), TEXT("Throttle"), false },
			{ TEXT("Shift"), TEXT("Boost"), false },
			{ TEXT("T"), TEXT("Target"), false },
			{ TEXT("Y"), TEXT("Reticle"), false },
			{ TEXT("M"), TEXT("Match"), false },
			{ TEXT("V"), TEXT("View"), false },
			{ TEXT("Esc"), TEXT("Menu"), false },
		};
	}
	if (Pawn->IsMouseYInverted())
	{
		Pairs.Add({ TEXT("I"), TEXT("Invert Y: ON"), true });
	}

	const float BarH = 34.0f * S;
	const float BarY = Canvas->SizeY - BarH;
	DrawRect(FLinearColor(0.015f, 0.025f, 0.055f, 0.88f), 0.0f, BarY, Canvas->SizeX, BarH);
	DrawRect(FLinearColor(0.24f, 0.42f, 0.56f, 0.35f), 0.0f, BarY, Canvas->SizeX, FMath::Max(1.0f, S));

	const FLinearColor KeyCyan(0.32f, 0.90f, 1.0f, 1.0f);
	const FLinearColor ActionWhite(0.95f, 0.97f, 1.0f, 1.0f);
	const FLinearColor SepCol(0.45f, 0.56f, 0.68f, 0.55f);
	const FLinearColor InvertAmber(1.0f, 0.78f, 0.28f, 1.0f);

	const FString SpaceStr = TEXT(" ");
	const FString SepStr = TEXT("  |  ");
	const float BaseScale = 0.88f * S;

	auto MeasureTotalWidth = [&](float Scale, float& OutMaxH) -> float
	{
		float TotalW = 0.0f;
		OutMaxH = 0.0f;
		float SW = 0.0f, SH = 0.0f;
		GetTextSize(SpaceStr, SW, SH, Font, Scale);
		float SepW = 0.0f, SepH = 0.0f;
		GetTextSize(SepStr, SepW, SepH, Font, Scale);
		OutMaxH = FMath::Max(SH, SepH);
		for (int32 i = 0; i < Pairs.Num(); ++i)
		{
			if (i > 0)
			{
				TotalW += SepW;
			}
			float KW = 0.0f, KH = 0.0f;
			float AW = 0.0f, AH = 0.0f;
			GetTextSize(Pairs[i].Key, KW, KH, Font, Scale);
			GetTextSize(Pairs[i].Action, AW, AH, Font, Scale);
			TotalW += KW + SW + AW;
			OutMaxH = FMath::Max(OutMaxH, FMath::Max(KH, AH));
		}
		return TotalW;
	};

	float TextH = 0.0f;
	float TotalW = MeasureTotalWidth(BaseScale, TextH);
	const float MaxAvailW = FMath::Max(100.0f, Canvas->SizeX - 24.0f * S);
	float Scale = BaseScale;
	if (TotalW > MaxAvailW && TotalW > 1.0f)
	{
		Scale = BaseScale * (MaxAvailW / TotalW);
		TotalW = MeasureTotalWidth(Scale, TextH);
	}

	float CursorX = (Canvas->SizeX - TotalW) * 0.5f;
	const float TextY = BarY + (BarH - TextH) * 0.5f;
	float SW = 0.0f, SH = 0.0f;
	GetTextSize(SpaceStr, SW, SH, Font, Scale);
	float SepW = 0.0f, SepH = 0.0f;
	GetTextSize(SepStr, SepW, SepH, Font, Scale);

	for (int32 i = 0; i < Pairs.Num(); ++i)
	{
		if (i > 0)
		{
			DrawText(SepStr, SepCol, CursorX, TextY, Font, Scale);
			CursorX += SepW;
		}
		const FLinearColor KCol = Pairs[i].bAmber ? InvertAmber : KeyCyan;
		const FLinearColor ACol = Pairs[i].bAmber ? InvertAmber : ActionWhite;
		float KW = 0.0f, KH = 0.0f;
		float AW = 0.0f, AH = 0.0f;
		GetTextSize(Pairs[i].Key, KW, KH, Font, Scale);
		GetTextSize(Pairs[i].Action, AW, AH, Font, Scale);
		DrawText(Pairs[i].Key, KCol, CursorX, TextY, Font, Scale);
		CursorX += KW + SW;
		DrawText(Pairs[i].Action, ACol, CursorX, TextY, Font, Scale);
		CursorX += AW;
	}
}

void ASpaceArenaHud::DrawTopBar(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const bool bInvertY = Pawn->IsMouseYInverted();
	const bool bOptical3D = Pawn->IsUsing3DCockpit();
	const float BarW = (bInvertY ? 780.0f : 680.0f) * S;
	const float BarH = 30.0f * S;
	const float BarX = (Canvas->SizeX - BarW) * 0.5f;
	const float BarY = 14.0f * S;

	if (!bOptical3D)
	{
		DrawRect(FLinearColor(0.03f, 0.05f, 0.11f, 0.80f), BarX, BarY, BarW, BarH);
		DrawLine(BarX, BarY + BarH, BarX + BarW, BarY + BarH, FLinearColor(0.18f, 0.86f, 0.98f, 0.65f), FMath::Max(1.0f, 1.5f * S));
	}
	else
	{
		DrawLine(BarX + 24.0f * S, BarY + BarH - 2.0f * S, BarX + BarW - 24.0f * S, BarY + BarH - 2.0f * S, FLinearColor(0.26f, 0.92f, 1.0f, 0.42f), FMath::Max(1.0f, 1.2f * S));
	}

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
	if (bOptical3D)
	{
		DrawText(Info, FLinearColor(0.0f, 0.0f, 0.0f, 0.85f), BarX + 29.0f * S, BarY + 8.0f * S, Font, 0.98f * S);
	}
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
	const float ElevSpan = 36.0f * S;
	const FLinearColor RingCol(0.18f, 0.88f, 1.0f, 0.45f);
	const FLinearColor DimRing(0.18f, 0.86f, 1.0f, 0.22f);

	// Elliptical tilted disc rings (250m & 500m) + axes + forward FOV V-lines
	DrawEllipseOutline(CenterX, CenterY, Rx, Ry, 40, RingCol, 1.5f * S);
	DrawEllipseOutline(CenterX, CenterY, Rx * 0.62f, Ry * 0.62f, 28, DimRing, 1.1f * S);
	DrawLine(CenterX - Rx, CenterY, CenterX + Rx, CenterY, DimRing, 1.0f * S);
	DrawLine(CenterX, CenterY - Ry, CenterX, CenterY + Ry, DimRing, 1.0f * S);
	DrawLine(CenterX, CenterY, CenterX - Rx * 0.45f, CenterY - Ry * 0.90f, FLinearColor(0.24f, 0.95f, 1.0f, 0.42f), 1.3f * S);
	DrawLine(CenterX, CenterY, CenterX + Rx * 0.45f, CenterY - Ry * 0.90f, FLinearColor(0.24f, 0.95f, 1.0f, 0.42f), 1.3f * S);
	// Center player chevron
	DrawLine(CenterX, CenterY - 5.0f * S, CenterX - 4.5f * S, CenterY + 3.5f * S, FLinearColor(0.95f, 0.98f, 1.0f, 0.98f), 1.8f * S);
	DrawLine(CenterX, CenterY - 5.0f * S, CenterX + 4.5f * S, CenterY + 3.5f * S, FLinearColor(0.95f, 0.98f, 1.0f, 0.98f), 1.8f * S);

	const FVector LocalPos = Pawn->GetActorLocation();
	const FQuat InvShipQuat = Pawn->GetShipQuat().Inverse();
	const float RangeCm = Pawn->IsCarriersAssault() ? CarriersGravidarRangeCm : GravidarRangeCm;

	auto PlotBlip = [&](const FVector& WorldPos, const FLinearColor& Color, float SizePx, bool bLocked)
	{
		const FVector RelLocal = InvShipQuat.RotateVector(WorldPos - LocalPos);
		// UE ship local: +X forward (screen -Y), +Y right (screen +X), +Z up (elevation stalk -Y)
		FVector2D Planar(RelLocal.Y / RangeCm, -RelLocal.X / RangeCm);
		const float PlanarLen = Planar.Size();
		if (PlanarLen > 1.0f)
		{
			Planar /= PlanarLen;
		}
		const float BaseX = CenterX + Planar.X * Rx;
		const float BaseY = CenterY + Planar.Y * Ry;
		const float ElevPx = FMath::Clamp(RelLocal.Z / (RangeCm * 0.55f), -1.0f, 1.0f) * ElevSpan;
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

	// Plot stations, gates, and repair beacons from GameMode; carriers map shows the two hulls instead
	const ASpaceArenaGameMode* RadarMode = GetWorld() ? Cast<ASpaceArenaGameMode>(GetWorld()->GetAuthGameMode()) : nullptr;
	if (RadarMode && RadarMode->IsCarriersLayout())
	{
		const TArray<FVector> CarrierBlips = RadarMode->GetCarrierBlipLocationsCm();
		if (CarrierBlips.Num() == 2)
		{
			PlotBlip(CarrierBlips[0], FLinearColor(0.20f, 0.88f, 1.0f, 0.95f), 5.5f * S, false);
			PlotBlip(CarrierBlips[1], FLinearColor(1.0f, 0.45f, 0.16f, 0.95f), 5.5f * S, false);
		}
	}
	else
	{
		if (RadarMode)
		{
			for (const FVector& GateLoc : RadarMode->GetGateLocationsCm())
			{
				PlotBlip(GateLoc, FLinearColor(0.28f, 0.64f, 1.0f, 0.90f), 4.0f * S, false);
			}
			for (const FVector& BeaconLoc : RadarMode->GetBeaconLocationsCm())
			{
				PlotBlip(BeaconLoc, FLinearColor(0.18f, 1.0f, 0.56f, 0.90f), 4.0f * S, false);
			}
		}
		// Vanguard & Syndicate stations
		PlotBlip(USpaceArenaVisualAssets::ServerPosToUe(FVector(-320.0, 20.0, 0.0)), FLinearColor(0.20f, 0.88f, 1.0f, 0.95f), 5.5f * S, false);
		PlotBlip(USpaceArenaVisualAssets::ServerPosToUe(FVector(320.0, -20.0, 0.0)), FLinearColor(1.0f, 0.45f, 0.16f, 0.95f), 5.5f * S, false);
	}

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
}

void ASpaceArenaHud::DrawFs2SeekerLockIndicator(const ASpaceArenaPawn* Pawn, APlayerController* PC, UFont* Font, float S)
{
	if (!Pawn || !PC || !Canvas)
	{
		return;
	}

	const int64 LockedId = Pawn->GetLockedTargetId();
	const float LockProg = Pawn->GetMissileLockProgress();
	const bool bLocked = Pawn->IsMissileLocked();
	if (LockedId < 0 || (!bLocked && LockProg <= 0.01f))
	{
		return;
	}

	FDisplayedRemoteShip Disp;
	if (!Pawn->TryGetDisplayedRemoteShip(LockedId, Disp) || !Disp.bAlive || Disp.bIsFriendly)
	{
		return;
	}

	const FTransform CamTransform = Pawn->GetCameraWorldTransform();
	const FVector CamLoc = CamTransform.GetLocation();
	const FVector CamFwd = CamTransform.GetUnitAxis(EAxis::X);
	const FVector ToTarget = Disp.PositionCm - CamLoc;
	if (ToTarget.IsNearlyZero() || FVector::DotProduct(CamFwd, ToTarget.GetSafeNormal()) <= 0.05f)
	{
		return;
	}

	FVector2D TargetScreen;
	if (!PC->ProjectWorldLocationToScreen(Disp.PositionCm, TargetScreen, false)
		|| !FMath::IsFinite(TargetScreen.X) || !FMath::IsFinite(TargetScreen.Y))
	{
		return;
	}

	FVector2D OriginScreen(Canvas->SizeX * 0.5f, Canvas->SizeY * 0.5f);
	const FVector ConvWorld = Pawn->GetAimConvergenceWorld();
	const FVector ToConv = ConvWorld - CamLoc;
	FVector2D ConvScreen;
	if (!ToConv.IsNearlyZero()
		&& FVector::DotProduct(CamFwd, ToConv.GetSafeNormal()) > 0.05f
		&& PC->ProjectWorldLocationToScreen(ConvWorld, ConvScreen, false)
		&& FMath::IsFinite(ConvScreen.X) && FMath::IsFinite(ConvScreen.Y)
		&& ConvScreen.X >= 0.0f && ConvScreen.X <= Canvas->SizeX
		&& ConvScreen.Y >= 0.0f && ConvScreen.Y <= Canvas->SizeY)
	{
		OriginScreen = ConvScreen;
	}

	const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
	const SpaceArenaAssault::FFs2SeekerTriangle Tri = SpaceArenaAssault::ComputeFs2SeekerTriangle(
		OriginScreen, TargetScreen, LockProg, bLocked, Now, S);
	if (!Tri.bVisible)
	{
		return;
	}

	const FLinearColor Color = Tri.bLocked
		? FLinearColor(1.0f, 0.20f, 0.18f, 0.98f)
		: FLinearColor(1.0f, 0.74f, 0.16f, 0.96f);
	const float EdgeThick = (Tri.bLocked ? 2.5f : 2.0f) * S;

	for (int32 K = 0; K < 3; ++K)
	{
		const FVector2D& A = Tri.Vertices[K];
		const FVector2D& B = Tri.Vertices[(K + 1) % 3];
		DrawLine(A.X, A.Y, B.X, B.Y, Color, EdgeThick);
	}

	if (Tri.bLocked)
	{
		const float TickThick = 2.2f * S;
		for (int32 K = 0; K < 3; ++K)
		{
			DrawLine(Tri.TickStarts[K].X, Tri.TickStarts[K].Y, Tri.TickEnds[K].X, Tri.TickEnds[K].Y, Color, TickThick);
		}
		const FString LockTag = SpaceArenaAssault::IsSubsystem(Disp.EntityKind) ? TEXT("TORP LOCK") : TEXT("LOCK");
		DrawCenteredShadowedText(*this, Canvas, Font, LockTag, Tri.Center.X, Tri.Center.Y + Tri.RadiusPx + 9.0f * S, 0.85f * S, Color, 1.0f);
	}
}

void ASpaceArenaHud::DrawCarrierAssaultHud(const ASpaceArenaPawn* Pawn, UFont* Font, float S)
{
	using namespace SpaceArenaAssault;
	const FCarrierAssaultHud& Battle = Pawn->GetAssaultHud();
	const int32 LocalTeam = Pawn->GetLocalTeam();
	const FLinearColor AuroraCol(0.34f, 0.76f, 1.0f);
	const FLinearColor BastionCol(1.0f, 0.48f, 0.22f);
	const FLinearColor Ink(0.88f, 0.96f, 1.0f);
	const float HalfW = Canvas->SizeX * 0.5f;
	const float HalfH = Canvas->SizeY * 0.5f;
	const FCarrierAssaultHudLayout Layout = ComputeCarrierAssaultHudLayout(
		Canvas->SizeX, Canvas->SizeY, S, Pawn->IsCockpitView(), Pawn->IsUsing3DCockpit());

	// Top Carrier Assault banner: AURORA 84%   06:42   78% BASTION + Core HP bars + centered white objective
	const float BarX = Layout.TopBannerRect.MinX;
	const float BarY = Layout.TopBannerRect.MinY;
	const float BarW = Layout.TopBannerRect.MaxX - Layout.TopBannerRect.MinX;
	const float BarH = Layout.TopBannerRect.MaxY - Layout.TopBannerRect.MinY;
	DrawRect(FLinearColor(0.02f, 0.04f, 0.09f, 0.78f), BarX, BarY, BarW, BarH);
	for (int32 Team = 1; Team <= 2; ++Team)
	{
		const bool bLeft = Team == 1;
		const FLinearColor Col = bLeft ? AuroraCol : BastionCol;
		const FHudRect& HpRect = bLeft ? Layout.AuroraHpBarRect : Layout.BastionHpBarRect;
		const int32 CorePct = FMath::Clamp(FMath::RoundToInt(Battle.CoreHp[Team] * 100.0f), 0, 100);
		const FString PctText = FString::Printf(TEXT("%d%%"), CorePct);
		const FString TeamName = bLeft ? TEXT("AURORA") : TEXT("BASTION");
		const float HeaderScale = 0.96f * S;
		const float HeaderY = BarY + 6.0f * S;
		float PctW = 0.0f, PctH = 0.0f;
		GetTextSize(PctText, PctW, PctH, Font, HeaderScale);

		if (bLeft)
		{
			DrawText(TeamName, Col, HpRect.MinX, HeaderY, Font, HeaderScale);
			DrawText(PctText, FLinearColor::White, HpRect.MaxX - PctW, HeaderY, Font, HeaderScale);
		}
		else
		{
			float NameW = 0.0f, NameH = 0.0f;
			GetTextSize(TeamName, NameW, NameH, Font, HeaderScale);
			DrawText(PctText, FLinearColor::White, HpRect.MinX, HeaderY, Font, HeaderScale);
			DrawText(TeamName, Col, HpRect.MaxX - NameW, HeaderY, Font, HeaderScale);
		}

		DrawProgressBar(HpRect.MinX, HpRect.MinY, HpRect.MaxX - HpRect.MinX, HpRect.MaxY - HpRect.MinY,
			Battle.CoreHp[Team], Col, FLinearColor(0.05f, 0.06f, 0.1f, 0.9f), Col, S);
	}
	const int32 Secs = FMath::Max(0, FMath::CeilToInt(Battle.RemainingSecs));
	const FString TimerText = FString::Printf(TEXT("%02d:%02d"), Secs / 60, Secs % 60);
	const float TimerScale = 1.22f * S;
	float TimerW = 0.0f, TimerH = 0.0f;
	GetTextSize(TimerText, TimerW, TimerH, Font, TimerScale);
	DrawText(TimerText, FLinearColor::White, HalfW - TimerW * 0.5f, BarY + 4.0f * S, Font, TimerScale);

	const FString Objective = TEXT("OBJECTIVE: DESTROY ENEMY CARRIER CORE — ANY TARGET ORDER");
	const float ObjScale = 0.85f * S;
	float ObjW = 0.0f;
	float ObjH = 0.0f;
	GetTextSize(Objective, ObjW, ObjH, Font, ObjScale);
	DrawText(Objective, FLinearColor(0.95f, 0.97f, 1.0f, 0.96f), HalfW - ObjW * 0.5f, Layout.ObjectiveRowY, Font, ObjScale);

	// Subsystem markers (hostile) and PROTECT markers (friendly), with edge chevrons when off screen
	APlayerController* PC = GetOwningPlayerController();
	TArray<FDisplayedRemoteShip> Markers;
	Pawn->GatherAssaultMarkers(Markers);
	for (const FDisplayedRemoteShip& Marker : Markers)
	{
		const bool bSubsystem = IsSubsystem(Marker.EntityKind);
		if (Marker.bIsFriendly && !bSubsystem)
		{
			continue;
		}
		FString Tag;
		FLinearColor Col = FLinearColor(1.0f, 0.82f, 0.30f);
		if (Marker.bIsFriendly)
		{
			Tag = Marker.EntityKind == Core ? TEXT("PROTECT CORE") : TEXT("PROTECT SUBSYSTEM");
			Col = FLinearColor(0.30f, 1.0f, 0.62f);
		}
		else if (Marker.EntityKind == Torpedo)
		{
			Tag = TEXT("TORPEDO — INTERCEPT [H]");
			Col = FLinearColor(1.0f, 0.25f, 0.25f);
		}
		else if (Marker.EntityKind == Bomber)
		{
			Tag = TEXT("BOMBER");
			Col = FLinearColor(1.0f, 0.45f, 0.25f);
		}
		else if (Marker.EntityKind == Core)
		{
			Tag = TEXT("CARRIER CORE");
		}
		else
		{
			Tag = Marker.EntityKind == ShieldGen ? TEXT("SHIELD GEN") : TEXT("TURRET");
		}

		FVector2D Screen;
		const bool bProjected = PC && PC->ProjectWorldLocationToScreen(Marker.PositionCm, Screen, false);
		const float Margin = 40.0f * S;
		const bool bOnScreen = bProjected && Screen.X > Margin && Screen.X < Canvas->SizeX - Margin
			&& Screen.Y > Margin && Screen.Y < Canvas->SizeY - Margin;
		if (bOnScreen)
		{
			if (!bSubsystem)
			{
				// Enemy bombers/torpedoes on screen already have square unit brackets + lead pips in DrawTargetBracketsAndLeadPip;
				// diamonds are reserved strictly for capital ship subsystems so ship targets and capital targets never blur together.
				continue;
			}
			const bool bSelected = Marker.EntityId == Pawn->GetLockedTargetId();
			const float LockProg = bSelected ? Pawn->GetMissileLockProgress() : 0.0f;
			const FLinearColor MarkerCol = bSelected
				? (LockProg >= 1.0f ? FLinearColor(1.0f, 0.25f, 0.22f, 1.0f) : FLinearColor(1.0f, 0.96f, 0.55f, 1.0f))
				: Col;
			DrawDiamond(Screen.X, Screen.Y, (bSelected ? 14.5f : 9.0f) * S, MarkerCol, (bSelected ? 2.8f : 1.8f) * S);
			if (bSelected)
			{
				DrawDiamond(Screen.X, Screen.Y, 9.5f * S, Col, 1.6f * S);
			}
			FString DisplayTag = Tag;
			if (bSelected)
			{
				const bool bSeekerLocked = !Marker.bIsFriendly && (Pawn->IsMissileLocked() || LockProg >= 1.0f);
				if (!bSeekerLocked)
				{
					DisplayTag = (LockProg > 0.02f)
						? FString::Printf(TEXT("%s [LOCK %d%%]"), *Tag, FMath::RoundToInt(LockProg * 100.0f))
						: FString::Printf(TEXT("%s [LOCKED]"), *Tag);
				}
			}
			DrawText(DisplayTag, MarkerCol, Screen.X + (bSelected ? 19.0f : 14.0f) * S, Screen.Y - 7.0f * S, Font, (bSelected ? 0.95f : 0.85f) * S);
			if (Marker.MaxHp > 0.0f)
			{
				DrawProgressBar(Screen.X - 24.0f * S, Screen.Y + (bSelected ? 17.0f : 12.0f) * S, 48.0f * S, 4.0f * S, Marker.Hp / Marker.MaxHp, MarkerCol, FLinearColor(0.05f, 0.05f, 0.08f, 0.8f), MarkerCol, S);
			}
		}
		else if (!Marker.bIsFriendly)
		{
			// Behind the camera the projection flips, so the chevron points away from the mirrored position
			FVector2D Dir = bProjected ? (Screen - FVector2D(HalfW, HalfH)) : FVector2D(0.0f, 1.0f);
			Dir = Dir.GetSafeNormal();
			if (Dir.IsNearlyZero())
			{
				Dir = FVector2D(0.0f, 1.0f);
			}
			const FVector2D Edge = ClampCarrierEdgeMarker(Dir, Canvas->SizeX, Canvas->SizeY, S, Layout);
			const FVector2D Side(-Dir.Y, Dir.X);
			const FVector2D Tip = Edge + Dir * 10.0f * S;
			const FVector2D Left = Edge - Dir * 8.0f * S + Side * 9.0f * S;
			const FVector2D Right = Edge - Dir * 8.0f * S - Side * 9.0f * S;
			DrawLine(Tip.X, Tip.Y, Left.X, Left.Y, Col, 2.0f * S);
			DrawLine(Tip.X, Tip.Y, Right.X, Right.Y, Col, 2.0f * S);
			const float TagScale = 0.75f * S;
			float TagX = Edge.X - 30.0f * S;
			if (Edge.X > HalfW + 80.0f * S)
			{
				float TagW = 0.0f;
				float TagH = 0.0f;
				Canvas->TextSize(Font, Tag, TagW, TagH);
				TagX = Edge.X - TagW * TagScale - 14.0f * S;
			}
			DrawText(Tag, Col, TagX, Edge.Y + 12.0f * S, Font, TagScale);
		}
	}

	// Hit feedback label under the crosshair
	if (Pawn->GetHitFeedbackAlpha() > 0.02f)
	{
		FLinearColor Col(1.0f, 0.35f, 0.18f);
		switch (Pawn->GetHitFeedbackKind())
		{
		case EHitFeedback::Shield: Col = FLinearColor(0.25f, 0.8f, 1.0f); break;
		case EHitFeedback::Subsystem: Col = FLinearColor(1.0f, 0.82f, 0.30f); break;
		case EHitFeedback::DeflectedArmor: Col = FLinearColor(0.7f, 0.7f, 0.72f); break;
		default: break;
		}
		Col.A = Pawn->GetHitFeedbackAlpha();
		DrawText(Pawn->GetHitFeedbackLabel(), Col, HalfW - 90.0f * S, HalfH + 70.0f * S, Font, 1.0f * S);
	}

	if (Pawn->GetShieldsDownBannerTimer() > 0.0f)
	{
		const float Alpha = FMath::Clamp(Pawn->GetShieldsDownBannerTimer(), 0.0f, 1.0f);
		DrawText(Pawn->GetShieldsDownBannerText(), FLinearColor(1.0f, 0.82f, 0.30f, Alpha), HalfW - 190.0f * S, Canvas->SizeY * 0.26f, Font, 1.5f * S);
	}

	if (Battle.bRoundOver)
	{
		const bool bDraw = Battle.WinnerTeam == 0;
		const bool bWon = Battle.WinnerTeam == LocalTeam;
		const FLinearColor Col = bDraw ? FLinearColor(0.9f, 0.9f, 0.9f) : (bWon ? FLinearColor(0.30f, 1.0f, 0.62f) : FLinearColor(1.0f, 0.3f, 0.3f));
		DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.55f), 0.0f, HalfH - 80.0f * S, Canvas->SizeX, 160.0f * S);
		DrawText(bDraw ? TEXT("DRAW") : (bWon ? TEXT("VICTORY") : TEXT("DEFEAT")), Col, HalfW - 90.0f * S, HalfH - 55.0f * S, Font, 3.2f * S);
		DrawText(FString::Printf(TEXT("NEXT SORTIE IN %d"), FMath::CeilToInt(Battle.NextSortieSecs)), Ink, HalfW - 80.0f * S, HalfH + 30.0f * S, Font, 1.3f * S);
	}

	// Floating translucent ghost cross-section hologram when targeting a capital ship subsystem
	FDisplayedRemoteShip LockedSub;
	if (!Battle.bRoundOver && Pawn->GetLockedTargetId() >= 0
		&& Pawn->TryGetDisplayedRemoteShip(Pawn->GetLockedTargetId(), LockedSub)
		&& IsSubsystem(LockedSub.EntityKind))
	{
		DrawCarrierGhostHologram(
			Pawn,
			LockedSub,
			FVector2D(Layout.GhostHoloRect.MinX, Layout.GhostHoloRect.MinY),
			FVector2D(Layout.GhostHoloRect.MaxX - Layout.GhostHoloRect.MinX, Layout.GhostHoloRect.MaxY - Layout.GhostHoloRect.MinY),
			Font,
			S
		);
	}
}

UTexture2D* ASpaceArenaHud::GetCarrierHoloTexture(bool bBastion)
{
	if (bBastion)
	{
		if (!bTriedLoadBastionHolo)
		{
			bTriedLoadBastionHolo = true;
			const FString Path = FPaths::ProjectContentDir() / TEXT("UI/HologramBastion.png");
			BastionHoloTexture = FImageUtils::ImportFileAsTexture2D(Path);
		}
		return BastionHoloTexture;
	}
	if (!bTriedLoadAuroraHolo)
	{
		bTriedLoadAuroraHolo = true;
		const FString Path = FPaths::ProjectContentDir() / TEXT("UI/HologramAurora.png");
		AuroraHoloTexture = FImageUtils::ImportFileAsTexture2D(Path);
	}
	return AuroraHoloTexture;
}

void ASpaceArenaHud::DrawCarrierGhostHologram(
	const ASpaceArenaPawn* Pawn,
	const FDisplayedRemoteShip& LockedSubsystem,
	const FVector2D& HoloOrigin,
	const FVector2D& HoloSize,
	UFont* Font,
	float S
)
{
	using namespace SpaceArenaAssault;

	const int32 CarrierTeam = LockedSubsystem.Team;
	const bool bBastion = (CarrierTeam == 2);
	TArray<FDisplayedRemoteShip> Subsystems;
	Pawn->GatherCarrierSubsystems(CarrierTeam, Subsystems);
	if (Subsystems.Num() == 0)
	{
		return;
	}

	const float HoloX = HoloOrigin.X;
	const float HoloY = HoloOrigin.Y;
	const float HoloW = HoloSize.X;

	const float TimeSec = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
	const float Pulse = 0.72f + 0.28f * FMath::Sin(TimeSec * 5.2f);
	const FTexture* WhiteTex = (Canvas->DefaultTexture && Canvas->DefaultTexture->GetResource())
		? Canvas->DefaultTexture->GetResource()
		: nullptr;

	auto DrawOpticalLabel = [&](const FString& Text, const FLinearColor& Col, float X, float Y, float Scale)
	{
		const FLinearColor Shadow(0.01f, 0.02f, 0.05f, 0.85f);
		DrawText(Text, Shadow, X + 1.2f, Y + 1.2f, Font, Scale);
		DrawText(Text, Shadow, X - 0.8f, Y + 0.8f, Font, Scale);
		DrawText(Text, Col, X, Y, Font, Scale);
	};

	auto DrawFilledDisc = [&](float Cx, float Cy, float Radius, const FLinearColor& CenterCol, const FLinearColor& EdgeCol, int32 Segs = 24)
	{
		if (!WhiteTex || Radius <= 0.1f)
		{
			return;
		}
		TArray<FCanvasUVTri> Tris;
		Tris.Reserve(Segs);
		const FVector2D Center(Cx, Cy);
		const float Step = (2.0f * PI) / static_cast<float>(Segs);
		for (int32 i = 0; i < Segs; ++i)
		{
			const float A0 = Step * static_cast<float>(i);
			const float A1 = Step * static_cast<float>(i + 1);
			FCanvasUVTri Tri;
			Tri.V0_Pos = Center;
			Tri.V1_Pos = FVector2D(Cx + FMath::Cos(A0) * Radius, Cy + FMath::Sin(A0) * Radius);
			Tri.V2_Pos = FVector2D(Cx + FMath::Cos(A1) * Radius, Cy + FMath::Sin(A1) * Radius);
			Tri.V0_UV = FVector2D(0.5f, 0.5f);
			Tri.V1_UV = FVector2D(0.5f, 0.5f);
			Tri.V2_UV = FVector2D(0.5f, 0.5f);
			Tri.V0_Color = CenterCol;
			Tri.V1_Color = EdgeCol;
			Tri.V2_Color = EdgeCol;
			Tris.Add(Tri);
		}
		FCanvasTriangleItem Item(Tris, WhiteTex);
		Item.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Item);
	};

	auto DrawFilledDiamond = [&](float Cx, float Cy, float Radius, const FLinearColor& Col)
	{
		if (!WhiteTex || Radius <= 0.1f)
		{
			return;
		}
		const FVector2D Top(Cx, Cy - Radius);
		const FVector2D Right(Cx + Radius, Cy);
		const FVector2D Bot(Cx, Cy + Radius);
		const FVector2D Left(Cx - Radius, Cy);
		TArray<FCanvasUVTri> Tris;
		Tris.Reserve(2);
		FCanvasUVTri T0, T1;
		T0.V0_Pos = Top; T0.V1_Pos = Right; T0.V2_Pos = Bot;
		T0.V0_Color = T0.V1_Color = T0.V2_Color = Col;
		T1.V0_Pos = Top; T1.V1_Pos = Bot; T1.V2_Pos = Left;
		T1.V0_Color = T1.V1_Color = T1.V2_Color = Col;
		Tris.Add(T0);
		Tris.Add(T1);
		FCanvasTriangleItem Item(Tris, WhiteTex);
		Item.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Item);
	};

	const bool bHostile = !LockedSubsystem.bIsFriendly;
	const FLinearColor AccentCol = bHostile
		? FLinearColor(1.0f, 0.44f, 0.32f, 0.98f)
		: FLinearColor(0.38f, 0.88f, 1.0f, 0.98f);
	const FLinearColor RuleCol(0.46f, 0.72f, 0.84f, 0.42f);
	const FLinearColor InkWhite(0.96f, 0.98f, 1.0f, 0.98f);

	// Header: ◆ BASTION  / HOSTILE CARRIER ————————
	const float HeaderY = HoloY;
	DrawFilledDiamond(HoloX + 7.0f * S, HeaderY + 8.5f * S, 5.2f * S, AccentCol);
	const FString ShipName = bBastion ? TEXT("BASTION") : TEXT("AURORA");
	const FString RoleText = bHostile ? TEXT("  / HOSTILE CARRIER") : TEXT("  / FRIENDLY CARRIER");
	const float NameScale = 1.02f * S;
	const float RoleScale = 0.78f * S;
	DrawOpticalLabel(ShipName, InkWhite, HoloX + 18.0f * S, HeaderY, NameScale);

	float NameW = 0.0f, NameH = 0.0f, RoleW = 0.0f, RoleH = 0.0f;
	Canvas->StrLen(Font, ShipName, NameW, NameH);
	Canvas->StrLen(Font, RoleText, RoleW, RoleH);
	const float RoleX = HoloX + 18.0f * S + NameW * NameScale;
	DrawOpticalLabel(RoleText, AccentCol, RoleX, HeaderY + 3.0f * S, RoleScale);

	const float RuleStartX = RoleX + RoleW * RoleScale + 8.0f * S;
	if (RuleStartX < HoloX + HoloW - 8.0f * S)
	{
		DrawLine(RuleStartX, HeaderY + 9.0f * S, HoloX + HoloW, HeaderY + 9.0f * S, RuleCol, 1.1f * S);
	}

	// Translucent ghost cross-section sprite (880x280 aspect ratio) with vertical callout breathing room
	const float TopCalloutY = HoloY + 26.0f * S;
	const float TopLineY = TopCalloutY + 17.0f * S;
	const float SpriteW = HoloW;
	const float SpriteH = SpriteW * (280.0f / 880.0f);
	const float SpriteX = HoloX;
	const float SpriteY = TopLineY + 22.0f * S;
	const float BotLineY = SpriteY + SpriteH + 18.0f * S;
	const float BotCalloutY = BotLineY + 5.0f * S;

	if (UTexture2D* HoloTex = GetCarrierHoloTexture(bBastion))
	{
		DrawTexture(
			HoloTex,
			SpriteX,
			SpriteY,
			SpriteW,
			SpriteH,
			0.0f,
			0.0f,
			1.0f,
			1.0f,
			FLinearColor(1.0f, 1.0f, 1.0f, 0.96f),
			BLEND_Translucent
		);
	}

	// Exact anatomical socket UVs per hull matching the 880x280 cutaway sprites (stern left, bow right).
	// Bastion (team 2): turrets aft (-420), core mid (-100), shield fore (+600).
	// Aurora  (team 1): shield aft (-520), turrets mid-aft (-230), core fore (+350).
	auto Socket = [&](float U, float V) -> FVector2D
	{
		return FVector2D(SpriteX + U * SpriteW, SpriteY + V * SpriteH);
	};
	const FVector2D PosPortTurret = bBastion
		? Socket(245.0f / 880.0f, 79.0f / 280.0f)
		: Socket(415.0f / 880.0f, 82.0f / 280.0f);
	const FVector2D PosStbdTurret = bBastion
		? Socket(265.0f / 880.0f, 224.0f / 280.0f)
		: Socket(415.0f / 880.0f, 220.0f / 280.0f);
	const FVector2D PosCore = bBastion
		? Socket(460.0f / 880.0f, 148.0f / 280.0f)
		: Socket(640.0f / 880.0f, 148.0f / 280.0f);
	const FVector2D PosShield = bBastion
		? Socket(752.0f / 880.0f, 148.0f / 280.0f)
		: Socket(290.0f / 880.0f, 148.0f / 280.0f);

	// Classify PORT (-Y local) vs STBD (+Y local) turrets geometrically via each hull's right vector.
	const FVector HullRightDir = bBastion
		? FVector(0.9510565, 0.309017, 0.0)
		: FVector(0.0, 1.0, 0.0);
	int64 PortTurretId = -1;
	{
		TArray<const FDisplayedRemoteShip*> Turrets;
		const FDisplayedRemoteShip* CenterRef = nullptr;
		for (const FDisplayedRemoteShip& Sub : Subsystems)
		{
			if (Sub.EntityKind == ShieldGen || Sub.EntityKind == Core)
			{
				CenterRef = &Sub;
			}
			else
			{
				Turrets.Add(&Sub);
			}
		}
		if (Turrets.Num() >= 2)
		{
			const double Dot0 = FVector::DotProduct(Turrets[0]->PositionCm, HullRightDir);
			const double Dot1 = FVector::DotProduct(Turrets[1]->PositionCm, HullRightDir);
			PortTurretId = (Dot0 <= Dot1) ? Turrets[0]->EntityId : Turrets[1]->EntityId;
		}
		else if (Turrets.Num() == 1)
		{
			const bool bIsPort = !CenterRef
				|| FVector::DotProduct(Turrets[0]->PositionCm - CenterRef->PositionCm, HullRightDir) <= 0.0;
			if (bIsPort)
			{
				PortTurretId = Turrets[0]->EntityId;
			}
		}
	}

	FString LockedName = TEXT("SUBSYSTEM");
	int32 LockedHpPct = 0;

	for (const FDisplayedRemoteShip& Sub : Subsystems)
	{
		FVector2D NodePos = PosCore;
		FString Name;
		bool bTop = true;
		bool bLeft = true;

		if (Sub.EntityKind == ShieldGen)
		{
			NodePos = PosShield;
			Name = TEXT("SHIELD GEN");
			bTop = true;
			bLeft = !bBastion;
		}
		else if (Sub.EntityKind == Core)
		{
			NodePos = PosCore;
			Name = TEXT("REACTOR CORE");
			bTop = false;
			bLeft = false;
		}
		else if (Sub.EntityId == PortTurretId)
		{
			NodePos = PosPortTurret;
			Name = TEXT("PORT TURRET");
			bTop = true;
			bLeft = bBastion;
		}
		else
		{
			NodePos = PosStbdTurret;
			Name = TEXT("STBD TURRET");
			bTop = false;
			bLeft = true;
		}

		const bool bAlive = Sub.bAlive && Sub.Hp > 0.0f;
		const float HpFrac = (Sub.MaxHp > 0.0f && bAlive) ? FMath::Clamp(Sub.Hp / Sub.MaxHp, 0.0f, 1.0f) : 0.0f;
		const int32 HpPct = FMath::RoundToInt(HpFrac * 100.0f);
		const bool bLocked = (Sub.EntityId == LockedSubsystem.EntityId);
		if (bLocked)
		{
			LockedName = Name;
			LockedHpPct = HpPct;
		}

		const FLinearColor DeadTextCol(0.76f, 0.86f, 0.94f, 0.86f);
		const FLinearColor DeadLineCol(0.68f, 0.80f, 0.90f, 0.52f);
		const FLinearColor AliveCol(1.0f, 0.56f, 0.24f, 0.98f);
		const FLinearColor LockCol(1.0f, 0.84f, 0.30f, 1.0f);
		const FLinearColor LabelCol = !bAlive ? DeadTextCol : (bLocked ? LockCol : AliveCol);
		const FLinearColor LeaderCol = !bAlive
			? DeadLineCol
			: FLinearColor(LabelCol.R, LabelCol.G, LabelCol.B, 0.82f);

		const FString LabelText = bAlive
			? FString::Printf(TEXT("%s %d%%"), *Name, HpPct)
			: FString::Printf(TEXT("%s 0%%"), *Name);
		const float LabelScale = 0.82f * S;
		float LabelW = 0.0f, LabelH = 0.0f;
		Canvas->StrLen(Font, LabelText, LabelW, LabelH);
		const float ScaledLabelW = LabelW * LabelScale;

		const float LabelX = bLeft ? HoloX : (HoloX + HoloW - ScaledLabelW);
		const float LabelY = bTop ? TopCalloutY : BotCalloutY;
		// Top callouts underline below text; bottom callouts overline above text so leaders never cross text
		const float BarY = bTop ? TopLineY : BotLineY;
		float AnchorX = LabelX + ScaledLabelW * 0.5f;
		if (Sub.EntityKind == ShieldGen)
		{
			AnchorX = FMath::Clamp(NodePos.X, LabelX + 6.0f * S, LabelX + ScaledLabelW - 6.0f * S);
		}
		else if (Sub.EntityKind == Core)
		{
			AnchorX = LabelX + ScaledLabelW * 0.22f;
		}
		else if (bTop)
		{
			AnchorX = LabelX + ScaledLabelW * 0.62f;
		}
		else
		{
			AnchorX = LabelX + ScaledLabelW * 0.62f;
		}

		// Clean horizontal bar + angled leader to anatomical socket
		DrawLine(LabelX, BarY, LabelX + ScaledLabelW, BarY, LeaderCol, 1.25f * S);
		DrawLine(AnchorX, BarY, NodePos.X, NodePos.Y, LeaderCol, 1.25f * S);
		DrawOpticalLabel(LabelText, LabelCol, LabelX, LabelY, LabelScale);

		// Live glowing subsystem node right over the cutaway socket
		if (!bAlive)
		{
			const FLinearColor DeadDisc(0.04f, 0.07f, 0.11f, 0.90f);
			DrawFilledDisc(NodePos.X, NodePos.Y, 6.8f * S, DeadDisc, DeadDisc, 20);
			DrawEllipseOutline(NodePos.X, NodePos.Y, 6.8f * S, 6.8f * S, 20, FLinearColor(0.76f, 0.86f, 0.94f, 0.82f), 1.3f * S);
			DrawLine(NodePos.X - 3.3f * S, NodePos.Y - 3.3f * S, NodePos.X + 3.3f * S, NodePos.Y + 3.3f * S, InkWhite, 1.5f * S);
			DrawLine(NodePos.X + 3.3f * S, NodePos.Y - 3.3f * S, NodePos.X - 3.3f * S, NodePos.Y + 3.3f * S, InkWhite, 1.5f * S);
		}
		else if (bLocked)
		{
			// Fiery glowing core orb + golden pulsing target lock ring & diamond
			const float HaloR = (19.0f + 3.0f * Pulse) * S;
			DrawFilledDisc(NodePos.X, NodePos.Y, HaloR, FLinearColor(1.0f, 0.56f, 0.12f, 0.48f * Pulse), FLinearColor(1.0f, 0.35f, 0.05f, 0.0f), 28);
			DrawFilledDisc(NodePos.X, NodePos.Y, 10.5f * S, FLinearColor(1.0f, 0.90f, 0.48f, 0.98f), FLinearColor(0.95f, 0.32f, 0.08f, 0.94f), 24);
			DrawFilledDisc(NodePos.X, NodePos.Y, 4.5f * S, FLinearColor(1.0f, 0.99f, 0.90f, 1.0f), FLinearColor(1.0f, 0.82f, 0.34f, 0.92f), 16);
			DrawEllipseOutline(NodePos.X, NodePos.Y, 12.2f * S, 12.2f * S, 24, FLinearColor(1.0f, 0.86f, 0.34f, 0.88f), 1.6f * S);
			DrawDiamond(NodePos.X, NodePos.Y, (15.5f + 1.5f * Pulse) * S, LockCol, 2.0f * S);
		}
		else
		{
			// Solid glowing orange subsystem orb
			DrawFilledDisc(NodePos.X, NodePos.Y, 11.5f * S, FLinearColor(1.0f, 0.48f, 0.12f, 0.40f), FLinearColor(1.0f, 0.32f, 0.05f, 0.0f), 20);
			DrawFilledDisc(NodePos.X, NodePos.Y, 6.0f * S, FLinearColor(1.0f, 0.86f, 0.45f, 0.98f), FLinearColor(0.95f, 0.36f, 0.08f, 0.94f), 18);
			DrawEllipseOutline(NodePos.X, NodePos.Y, 6.4f * S, 6.4f * S, 18, FLinearColor(1.0f, 0.78f, 0.36f, 0.85f), 1.2f * S);
		}
	}

	// Footer: centered golden lock & torpedo readiness below bottom callouts
	const float LockProg = Pawn->GetMissileLockProgress();
	FString LockStatus;
	FLinearColor FooterCol(1.0f, 0.84f, 0.32f, 0.98f);
	if (Pawn->GetTorpedoAmmo() <= 0)
	{
		LockStatus = TEXT("NO TORPEDOES");
		FooterCol = FLinearColor(1.0f, 0.45f, 0.28f, 0.98f);
	}
	else if (LockProg >= 1.0f)
	{
		LockStatus = TEXT("TORPEDO READY");
		FooterCol = FLinearColor(1.0f, 0.86f, 0.34f, 1.0f);
	}
	else if (LockProg > 0.02f)
	{
		LockStatus = FString::Printf(TEXT("LOCKING %d%%"), FMath::RoundToInt(LockProg * 100.0f));
	}
	else
	{
		LockStatus = TEXT("AIM TO LOCK");
	}
	const FString Footer = FString::Printf(TEXT("LOCK: %s %d%% · %s"), *LockedName, LockedHpPct, *LockStatus);
	float FooterW = 0.0f, FooterH = 0.0f;
	Canvas->StrLen(Font, Footer, FooterW, FooterH);
	const float FooterScale = 0.84f * S;
	const float FooterX = HoloX + FMath::Max(0.0f, (HoloW - FooterW * FooterScale) * 0.5f);
	const float FooterY = BotCalloutY + 22.0f * S;
	DrawOpticalLabel(Footer, FooterCol, FooterX, FooterY, FooterScale);
}

void ASpaceArenaHud::DrawStatusBanners(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	(void)Client;
	TArray<FHudAlert> Alerts;

	if (Pawn->IsOutOfBounds())
	{
		Alerts.Add(FHudAlert{ TEXT("RETURN TO ARENA"), AlertWarning, 1.0f });
	}
	if (Pawn->GetMissileWarningTimer() > 0.0f)
	{
		const float Fade = FMath::Clamp(Pawn->GetMissileWarningTimer() / MissileAlertFadeOutSec, 0.0f, 1.0f);
		Alerts.Add(FHudAlert{ Pawn->GetMissileWarningText(), AlertAmber, Fade });
	}
	if (Pawn->GetOverdriveTimer() > 0.0f)
	{
		const float Fade = FMath::Clamp(Pawn->GetOverdriveTimer() / OverdriveFadeOutSec, 0.0f, 1.0f);
		Alerts.Add(FHudAlert{ FString::Printf(TEXT("GATE OVERDRIVE  %.1fs"), Pawn->GetOverdriveTimer()), IceCyan, Fade });
	}

	DrawAlertStack(*this, Canvas, S, ComputeCurrentViperOpticalLayout(Canvas, Pawn, S), Alerts);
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

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaHudSegmentRectClippingTest,
	"SpaceArena.Hud.SegmentRectClipping",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaHudSegmentRectClippingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FHudRect Panel{ 100.0f, 200.0f, 300.0f, 380.0f };

	// Both endpoints outside, diagonal crossing straight through the panel (boost streak case)
	TestTrue(TEXT("Diagonal crossing with both endpoints outside intersects"),
		SegmentIntersectsRect(FVector2D(20.0f, 150.0f), FVector2D(380.0f, 430.0f), Panel));
	TestTrue(TEXT("Horizontal crossing with both endpoints outside intersects"),
		SegmentIntersectsRect(FVector2D(10.0f, 290.0f), FVector2D(500.0f, 290.0f), Panel));
	TestTrue(TEXT("Vertical crossing with both endpoints outside intersects"),
		SegmentIntersectsRect(FVector2D(200.0f, 50.0f), FVector2D(200.0f, 500.0f), Panel));

	// Endpoints inside / partial overlap
	TestTrue(TEXT("Segment wholly inside rect intersects"),
		SegmentIntersectsRect(FVector2D(120.0f, 220.0f), FVector2D(260.0f, 340.0f), Panel));
	TestTrue(TEXT("Segment starting inside and exiting intersects"),
		SegmentIntersectsRect(FVector2D(200.0f, 290.0f), FVector2D(450.0f, 290.0f), Panel));
	TestTrue(TEXT("Grazing segment on panel edge intersects"),
		SegmentIntersectsRect(FVector2D(100.0f, 150.0f), FVector2D(100.0f, 420.0f), Panel));
	TestTrue(TEXT("Zero-length point inside panel intersects"),
		SegmentIntersectsRect(FVector2D(150.0f, 250.0f), FVector2D(150.0f, 250.0f), Panel));

	// Non-intersecting cases (miss corner, parallel outside, zero-length outside)
	TestFalse(TEXT("Diagonal missing top-left corner does not intersect"),
		SegmentIntersectsRect(FVector2D(20.0f, 220.0f), FVector2D(120.0f, 120.0f), Panel));
	TestFalse(TEXT("Segment wholly above panel does not intersect"),
		SegmentIntersectsRect(FVector2D(50.0f, 190.0f), FVector2D(350.0f, 190.0f), Panel));
	TestFalse(TEXT("Zero-length point outside panel does not intersect"),
		SegmentIntersectsRect(FVector2D(99.0f, 250.0f), FVector2D(99.0f, 250.0f), Panel));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaHudViperPanelBoundsTest,
	"SpaceArena.Hud.ViperOpticalPanelBoundsAndAvoidance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaHudViperPanelBoundsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;

	// Verify 1080p, 720p, and 16:10 (1440x900) shared optical panel bounds stay on-screen and clear of center ring
	const FVector2D Viewports[] = {
		FVector2D(1920.0f, 1080.0f),
		FVector2D(1280.0f, 720.0f),
		FVector2D(1440.0f, 900.0f)
	};
	for (const FVector2D& Vp : Viewports)
	{
		const float S = FMath::Clamp(Vp.Y / 1080.0f, 0.75f, 2.4f);
		const FViperOpticalLayout Layout = ComputeViperOpticalLayoutFromAnchors(
			Vp.X, Vp.Y, S,
			FVector2D(Vp.X * 0.18f, Vp.Y * 0.28f),
			FVector2D(Vp.X * 0.82f, Vp.Y * 0.28f)
		);
		TestTrue(TEXT("Layout valid"), Layout.bValid);
		TestTrue(TEXT("Left panel inside viewport"), Layout.LeftPanel.MinX >= 0.0f && Layout.LeftPanel.MaxY <= Vp.Y);
		TestTrue(TEXT("Right panel inside viewport"), Layout.RightPanel.MaxX <= Vp.X && Layout.RightPanel.MaxY <= Vp.Y);
		TestFalse(TEXT("Left and right panels do not overlap"), Layout.LeftPanel.Intersects(Layout.RightPanel));
		const float Cx = Vp.X * 0.5f;
		const float RingR = FMath::Clamp(Vp.Y * 0.185f, 96.0f, 220.0f);
		TestTrue(TEXT("Left cluster stays left of steering ring"), Layout.LeftX + Layout.ClusterW < Cx - RingR);
		TestTrue(TEXT("Right cluster stays right of steering ring"), Layout.RightX > Cx + RingR);
	}

	// Extreme projected anchors still clamp cleanly without colliding with center ring
	{
		const float W = 1920.0f;
		const float H = 1080.0f;
		const float S = 1.0f;
		const FViperOpticalLayout Clamped = ComputeViperOpticalLayoutFromAnchors(
			W, H, S,
			FVector2D(900.0f, -200.0f),
			FVector2D(1020.0f, 900.0f)
		);
		TestTrue(TEXT("Clamped layout valid"), Clamped.bValid);
		TestFalse(TEXT("Clamped panels do not overlap"), Clamped.LeftPanel.Intersects(Clamped.RightPanel));
		TestTrue(TEXT("Clamped left Y >= 62"), Clamped.LeftY >= 62.0f);
		TestTrue(TEXT("Clamped right Y <= 0.34*H"), Clamped.RightY <= H * 0.34f + 0.01f);
	}

	// Label avoidance: colliding preferred position offsets cleanly outside the panel
	{
		const float W = 1920.0f;
		const float H = 1080.0f;
		const FViperOpticalLayout Layout = ComputeViperOpticalLayoutFromAnchors(
			W, H, 1.0f,
			FVector2D(W * 0.18f, H * 0.28f),
			FVector2D(W * 0.82f, H * 0.28f)
		);
		const FHudRect AnchorJustAbove{ Layout.RightPanel.MinX + 20.0f, Layout.RightPanel.MinY - 40.0f, Layout.RightPanel.MinX + 60.0f, Layout.RightPanel.MinY - 2.0f };
		bool bVisible = false;
		const FVector2D Resolved = ResolveLabelAvoidance(
			FVector2D(Layout.RightPanel.MinX + 20.0f, Layout.RightPanel.MinY + 6.0f),
			60.0f, 16.0f,
			AnchorJustAbove, Layout, W, H, 10.0f, bVisible
		);
		TestTrue(TEXT("Offset label remains visible when clear slot exists"), bVisible);
		const FHudRect ResolvedRect{ Resolved.X, Resolved.Y, Resolved.X + 60.0f, Resolved.Y + 16.0f };
		TestFalse(TEXT("Offset label does not overlap either panel"), RectOverlapsViperPanels(ResolvedRect, Layout));

		// Label anchored deep inside the panel with no clear nearby candidate is suppressed
		const FHudRect DeepInside{ Layout.RightPanel.MinX + 60.0f, Layout.RightPanel.MinY + 60.0f, Layout.RightPanel.MaxX - 60.0f, Layout.RightPanel.MaxY - 60.0f };
		bool bDeepVisible = true;
		ResolveLabelAvoidance(
			FVector2D(DeepInside.MinX, DeepInside.MinY),
			80.0f, 20.0f,
			DeepInside, Layout, W, H, 10.0f, bDeepVisible
		);
		TestFalse(TEXT("Label trapped deep inside panel is suppressed"), bDeepVisible);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaHudDeathAndAlertLayoutTest,
	"SpaceArena.Hud.DeathScreenAndAlertLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaHudDeathAndAlertLayoutTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const float Delay = ASpaceArenaPawn::LocalRespawnDelaySec;

	// Respawn countdown: normalized over the shared delay, never shows 0.0s, full bar while awaiting the server
	TestEqual(TEXT("Fresh death label"), FormatRespawnLabel(Delay), FString(TEXT("RESPAWN IN 3.5s")));
	TestEqual(TEXT("Sub-tenth remainder rounds up"), FormatRespawnLabel(0.04f), FString(TEXT("RESPAWN IN 0.1s")));
	TestEqual(TEXT("Expired timer waits for server"), FormatRespawnLabel(0.0f), FString(TEXT("RESPAWNING")));
	TestEqual(TEXT("Progress starts empty"), ComputeRespawnProgress(Delay), 0.0f);
	TestEqual(TEXT("Progress is full when timer expired"), ComputeRespawnProgress(0.0f), 1.0f);
	TestEqual(TEXT("Fade starts transparent"), ComputeDeathFadeAlpha(Delay), 0.0f);
	TestEqual(TEXT("Fade completes after 180ms"), ComputeDeathFadeAlpha(Delay - 0.2f), 1.0f);

	const FVector2D Viewports[] = { FVector2D(1920.0f, 1080.0f), FVector2D(1280.0f, 720.0f), FVector2D(1440.0f, 900.0f) };
	for (const FVector2D& Vp : Viewports)
	{
		const float S = FMath::Clamp(Vp.Y / 1080.0f, 0.75f, 2.4f);

		const FDeathLayout Death = ComputeDeathLayout(Vp.X, Vp.Y, S, 58.0f * S, 24.0f * S);
		TestTrue(TEXT("Death group stays centered near 48%"), FMath::Abs((Death.TitleY + Death.LineY) * 0.5f - Vp.Y * 0.48f) < Vp.Y * 0.1f);
		TestTrue(TEXT("Death progress line is 324px at scale"), FMath::IsNearlyEqual(Death.LineW, 324.0f * S, 0.5f));

		// Three simultaneous alerts must fit, with the last box clear of the steering ring
		const float Top = ComputeAlertCorridorTop(S);
		const float Bottom = ComputeAlertCorridorBottom(Vp.Y);
		const float Height = AlertHeightPx * S;
		const float Pitch = AlertPitchPx * S;
		const FAlertStack Stack = ComputeAlertStack(Top, Bottom, Height, Pitch, 3);
		TestEqual(TEXT("All three alerts fit"), Stack.VisibleCount, 3);
		TestTrue(TEXT("Stack ends above the reticle ring"), Top + Pitch * (Stack.VisibleCount - 1) + Height <= Bottom);
		TestTrue(TEXT("Stack starts below the target marker labels"), Top >= 100.0f * S);

		const FViperOpticalLayout Optical = ComputeViperOpticalLayoutFromAnchors(
			Vp.X, Vp.Y, S, FVector2D(Vp.X * 0.18f, Vp.Y * 0.28f), FVector2D(Vp.X * 0.82f, Vp.Y * 0.28f));
		TestTrue(TEXT("Alert width fits between optical panels"),
			ComputeAlertMaxWidth(Vp.X, Optical, S) <= Optical.RightPanel.MinX - Optical.LeftPanel.MaxX);
	}

	const FAlertStack Clipped = ComputeAlertStack(100.0f, 150.0f, 22.0f, 36.0f, 3);
	TestEqual(TEXT("Cramped corridor drops lowest priority alerts"), Clipped.VisibleCount, 1);
	TestEqual(TEXT("No alerts yields empty stack"), ComputeAlertStack(100.0f, 400.0f, 22.0f, 36.0f, 0).VisibleCount, 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaHudCarrierAssaultLayoutNoOverlapTest,
	"SpaceArena.Hud.CarrierAssaultLayoutNoOverlap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FSpaceArenaHudCarrierAssaultLayoutNoOverlapTest::RunTest(const FString& Parameters)
{
	const FVector2D Viewports[] = {
		FVector2D(1920.0f, 1080.0f),
		FVector2D(2560.0f, 1440.0f),
		FVector2D(1280.0f, 720.0f)
	};
	struct FViewMode { bool bCockpit; bool b3D; const TCHAR* Name; };
	const FViewMode Modes[] = {
		{ false, false, TEXT("Chase") },
		{ true,  true,  TEXT("3DCockpit") },
		{ true,  false, TEXT("2DCockpit") }
	};

	for (const FVector2D& Vp : Viewports)
	{
		const float S = FMath::Max(0.75f, Vp.Y / 1080.0f);
		const FHudRect Dash2D{ 0.0f, Vp.Y * 0.77f - 18.0f * S, Vp.X, Vp.Y };
		const FViperOpticalLayout Viper = ComputeViperOpticalLayoutFromAnchors(
			Vp.X, Vp.Y, S, FVector2D(Vp.X * 0.18f, Vp.Y * 0.10f), FVector2D(Vp.X * 0.82f, Vp.Y * 0.10f), 132.0f);

		for (const FViewMode& Mode : Modes)
		{
			const FCarrierAssaultHudLayout L = ComputeCarrierAssaultHudLayout(Vp.X, Vp.Y, S, Mode.bCockpit, Mode.b3D);

			TestTrue(TEXT("Objective row strictly below Aurora & Bastion HP bars"),
				L.ObjectiveRowY > L.AuroraHpBarRect.MaxY && L.ObjectiveRowY > L.BastionHpBarRect.MaxY);
			TestFalse(TEXT("Ghost hologram never overlaps top banner"), L.GhostHoloRect.Intersects(L.TopBannerRect));
			TestFalse(TEXT("Ghost hologram never overlaps bottom hint bar"), L.GhostHoloRect.Intersects(L.BottomHintRect));
			if (!Mode.bCockpit)
			{
				TestFalse(TEXT("Chase gauges never overlap top banner"), L.ChaseGaugesRect.Intersects(L.TopBannerRect));
				TestFalse(TEXT("Chase gauges never overlap bottom hint bar"), L.ChaseGaugesRect.Intersects(L.BottomHintRect));
				TestFalse(TEXT("Gravidar never overlaps bottom hint bar"), L.GravidarRect.Intersects(L.BottomHintRect));
				TestFalse(TEXT("Chase ghost hologram never overlaps chase gauges"), L.GhostHoloRect.Intersects(L.ChaseGaugesRect));
				TestFalse(TEXT("Chase ghost hologram never overlaps gravidar"), L.GhostHoloRect.Intersects(L.GravidarRect));
			}
			else if (Mode.b3D)
			{
				TestFalse(TEXT("Top banner never overlaps 3D Viper left optical panel"), L.TopBannerRect.Intersects(Viper.LeftPanel));
				TestFalse(TEXT("Top banner never overlaps 3D Viper right optical panel"), L.TopBannerRect.Intersects(Viper.RightPanel));
			}
			else
			{
				TestFalse(TEXT("2D cockpit ghost hologram never overlaps 2D dash"), L.GhostHoloRect.Intersects(Dash2D));
			}

			for (int32 Step = 0; Step < 16; ++Step)
			{
				const float Angle = (UE_TWO_PI * Step) / 16.0f;
				const FVector2D Dir(FMath::Cos(Angle), FMath::Sin(Angle));
				const FVector2D Edge = ClampCarrierEdgeMarker(Dir, Vp.X, Vp.Y, S, L);
				const FHudRect Box = CarrierEdgeMarkerBox(Edge, Vp.X, S);

				TestFalse(TEXT("Edge marker never overlaps top banner"), Box.Intersects(L.TopBannerRect));
				TestFalse(TEXT("Edge marker never overlaps bottom hint bar"), Box.Intersects(L.BottomHintRect));
				if (L.ChaseGaugesRect.IsValid())
				{
					TestFalse(TEXT("Edge marker never overlaps chase gauges"), Box.Intersects(L.ChaseGaugesRect));
				}
				if (L.GravidarRect.IsValid())
				{
					TestFalse(TEXT("Edge marker never overlaps gravidar"), Box.Intersects(L.GravidarRect));
				}
			}
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
