#include "SpaceArenaHud.h"
#include "CanvasItem.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontMeasure.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "Rendering/SlateRenderer.h"
#include "GameFramework/PlayerController.h"
#include "ImageUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "PopgunClientComponent.h"
#include "PopgunTypes.h"
#include "SpaceArenaAudio.h"
#include "SpaceArenaGameMode.h"
#include "SpaceArenaKeybinds.h"
#include "SpaceArenaPawn.h"
#include "SpaceArenaServerRules.h"
#include "SpaceArenaVisuals.h"

namespace
{
	constexpr float GravidarRangeCm = 60000.0f; // 600 m arena radar range
	constexpr float CarriersGravidarRangeCm = 400000.0f; // 4000 m carriers radar range
	constexpr float ObjectiveMarkerMaxDistCm = 600000.0f; // 6000 m 3D objective marker cutoff
	constexpr float ObjectiveMarkerFullAlphaDistCm = 250000.0f; // 2500 m full-alpha distance
	const FLinearColor GaugeBackingColor(0.012f, 0.020f, 0.038f, 0.90f);
	const FLinearColor TextShadowColor(0.0f, 0.0f, 0.0f, 0.95f);

	struct FHudRect
	{
		float MinX = 0.0f;
		float MinY = 0.0f;
		float MaxX = 0.0f;
		float MaxY = 0.0f;

		FHudRect() = default;
		FHudRect(double InMinX, double InMinY, double InMaxX, double InMaxY)
			: MinX(static_cast<float>(InMinX))
			, MinY(static_cast<float>(InMinY))
			, MaxX(static_cast<float>(InMaxX))
			, MaxY(static_cast<float>(InMaxY))
		{
		}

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

	FString FormatOpticalLockLabel(bool bCarriersAssault, bool bMissileLocked, float LockProgress, float RemainingSecs)
	{
		if (bMissileLocked)
		{
			return bCarriersAssault
				? FString(TEXT("MISSILE LOCK"))
				: FString::Printf(TEXT("MSL LOCK  %.1fS"), RemainingSecs);
		}
		return FString::Printf(TEXT("ACQUIRING  %d%%"), FMath::RoundToInt(FMath::Clamp(LockProgress, 0.0f, 1.0f) * 100.0f));
	}

	constexpr int32 CarrierCutawayOuterCount = 18;
	constexpr int32 CarrierExpectedEngines = 4;
	constexpr int32 CarrierExpectedTurrets = 12;
	constexpr int32 CarrierExpectedShields = 2;

	// Exact hull bounding boxes (metres, carrier local frame: +X = bow, +Z = up)
	// matching HologramBastion.png (880x162) and HologramAurora.png (880x145)
	// rendered orthogonally from -Y -> +Y in Blender 5.3 from SourceAssets/Ships/{bastion,aurora}.glb.
	struct FCarrierHullBoundsM
	{
		double MinX;
		double MaxX;
		double MinZ;
		double MaxZ;
		float SpriteAspect; // Width / Height
	};

	constexpr FCarrierHullBoundsM BastionHullBoundsM{ -1460.000, 1401.700, -123.999, 404.412, 880.0f / 162.0f };
	constexpr FCarrierHullBoundsM AuroraHullBoundsM{ -1380.000, 1401.200, -155.996, 303.493, 880.0f / 145.0f };

	FTransform GetCarrierWorldTransform(bool bBastion)
	{
		const int32 CarrierTeam = bBastion ? 2 : 1;
		return FTransform(
			FRotator(0.0, SpaceArenaAssault::CarrierYawDeg(CarrierTeam), 0.0),
			SpaceArenaAssault::CarrierOriginCm(CarrierTeam)
		);
	}

	float HudObjectiveMarkerAlpha(float DistCm)
	{
		if (DistCm > ObjectiveMarkerMaxDistCm)
		{
			return 0.0f;
		}
		if (DistCm <= ObjectiveMarkerFullAlphaDistCm)
		{
			return 1.0f;
		}
		const float Frac = (DistCm - ObjectiveMarkerFullAlphaDistCm) / (ObjectiveMarkerMaxDistCm - ObjectiveMarkerFullAlphaDistCm);
		return FMath::Lerp(1.0f, 0.25f, FMath::Clamp(Frac, 0.0f, 1.0f));
	}

	struct FHudObjectiveCandidate
	{
		int64 EntityId = 0;
		int32 Kind = 0;
		FVector PositionCm = FVector::ZeroVector;
		float DistCm = 0.0f;
	};

	// Selects current objective for off-screen edge arrow:
	// 1) nearest alive enemy shield generator, 2) exposed enemy core, 3) nearest alive enemy outer subsystem.
	const FHudObjectiveCandidate* HudSelectCurrentObjective(
		const TArray<FHudObjectiveCandidate>& Candidates,
		bool bEnemyCoreUnlocked
	)
	{
		const FHudObjectiveCandidate* BestShield = nullptr;
		const FHudObjectiveCandidate* BestCore = nullptr;
		const FHudObjectiveCandidate* BestOuter = nullptr;

		for (const FHudObjectiveCandidate& Cand : Candidates)
		{
			if (Cand.Kind == SpaceArenaAssault::ShieldGen)
			{
				if (!BestShield || Cand.DistCm < BestShield->DistCm)
				{
					BestShield = &Cand;
				}
			}
			else if (Cand.Kind == SpaceArenaAssault::Core && bEnemyCoreUnlocked)
			{
				if (!BestCore || Cand.DistCm < BestCore->DistCm)
				{
					BestCore = &Cand;
				}
			}
			else if (SpaceArenaAssault::IsOuterSubsystem(Cand.Kind))
			{
				if (!BestOuter || Cand.DistCm < BestOuter->DistCm)
				{
					BestOuter = &Cand;
				}
			}
		}

		if (BestShield)
		{
			return BestShield;
		}
		if (BestCore)
		{
			return BestCore;
		}
		return BestOuter;
	}

	// Projects a subsystem's world position (cm) into normalized [0,1]x[0,1] sprite coordinates
	// where U=0 is stern (left), U=1 is bow (right), V=0 is dorsal top, V=1 is ventral bottom.
	FVector2D ProjectSubsystemToCarrierUv(bool bBastion, const FVector& WorldPosCm)
	{
		const FTransform HullXf = GetCarrierWorldTransform(bBastion);
		const FVector LocalM = HullXf.InverseTransformPosition(WorldPosCm) * 0.01;
		const FCarrierHullBoundsM& B = bBastion ? BastionHullBoundsM : AuroraHullBoundsM;
		const double SpanX = FMath::Max(1.0, B.MaxX - B.MinX);
		const double SpanZ = FMath::Max(1.0, B.MaxZ - B.MinZ);
		const float U = FMath::Clamp(static_cast<float>((LocalM.X - B.MinX) / SpanX), 0.01f, 0.99f);
		const float V = FMath::Clamp(static_cast<float>((B.MaxZ - LocalM.Z) / SpanZ), 0.03f, 0.97f);
		return FVector2D(U, V);
	}

	enum class ECarrierCutawayNodeState : uint8
	{
		Unknown = 0,
		Alive = 1,
		Destroyed = 2,
		Locked = 3,
		Shielded = 4,
	};

	struct FCarrierCutawayNode
	{
		int32 EntityKind = 0;
		FString Name = TEXT("SUBSYSTEM");
		ECarrierCutawayNodeState State = ECarrierCutawayNodeState::Unknown;
		int32 Hp = -1;
		int32 MaxHp = 0;
		int32 HpPct = -1;
		bool bSelected = false;
		bool bExternal = true;
		int64 EntityId = -1;
		FVector2D SpriteUv = FVector2D(0.5f, 0.5f);
	};

	struct FCarrierCutawayState
	{
		TArray<FCarrierCutawayNode> Nodes;
		int32 CoreNodeIndex = -1;
		int32 OuterAliveCount = 0;
		int32 OuterSeenCount = 0;
		int32 EngAlive = 0;
		int32 EngTotal = CarrierExpectedEngines;
		int32 TurAlive = 0;
		int32 TurTotal = CarrierExpectedTurrets;
		int32 ShdAlive = 0;
		int32 ShdTotal = CarrierExpectedShields;
		int32 HullPct = 100;
		int32 ShieldPct = 100;
		bool bShieldsUp = true;
		bool bCoreUnlocked = false;
		int32 SelectedNodeIndex = -1;
		bool bHasSelectedSubsystem = false;
		bool bLockActive = false;
		float LockProgress = 0.0f;
		FString SelectedSummaryText;
		FString FooterText;
	};

	FString FormatCarrierObjectiveText(int32 EnemyShieldGensAlive, int32 EnemyEnginesAlive, bool bEnemyCoreUnlocked)
	{
		if (bEnemyCoreUnlocked)
		{
			return TEXT("OBJECTIVE: CARRIER SHIELDS DOWN — FIRE AT HULL");
		}
		if (EnemyShieldGensAlive > 0)
		{
			const int32 ClampedShd = FMath::Clamp(EnemyShieldGensAlive, 1, CarrierExpectedShields);
			return FString::Printf(
				TEXT("OBJECTIVE: DESTROY SHIELD EMITTERS (%d/%d)"),
				ClampedShd,
				CarrierExpectedShields
			);
		}
		if (EnemyEnginesAlive > 0)
		{
			const int32 ClampedEng = FMath::Clamp(EnemyEnginesAlive, 1, CarrierExpectedEngines);
			return FString::Printf(
				TEXT("OBJECTIVE: DESTROY ENGINES (%d/%d) · CORE LOCKED"),
				ClampedEng,
				CarrierExpectedEngines
			);
		}
		return TEXT("OBJECTIVE: DESTROY SHIELD EMITTERS");
	}

	FCarrierCutawayState BuildCarrierCutawayState(
		bool bBastion,
		const TArray<FDisplayedRemoteShip>& Subsystems,
		int64 SelectedSubsystemId,
		int64 PawnLockedTargetId,
		float PawnLockProgress,
		bool bPawnMissileLocked,
		int32 OrdnanceAmmo,
		bool bCoreUnlockedHint
	)
	{
		using namespace SpaceArenaAssault;

		FCarrierCutawayState Out;

		TArray<const FDisplayedRemoteShip*> Shields;
		TArray<const FDisplayedRemoteShip*> Turrets;
		TArray<const FDisplayedRemoteShip*> Engines;
		const FDisplayedRemoteShip* CoreSub = nullptr;

		for (const FDisplayedRemoteShip& Sub : Subsystems)
		{
			if (Sub.EntityKind == ShieldGen)
			{
				Shields.Add(&Sub);
			}
			else if (Sub.EntityKind == Turret)
			{
				Turrets.Add(&Sub);
			}
			else if (Sub.EntityKind == Engine)
			{
				Engines.Add(&Sub);
			}
			else if (Sub.EntityKind == Core)
			{
				CoreSub = &Sub;
			}
		}

		const FTransform HullXf = GetCarrierWorldTransform(bBastion);
		auto SortByLocalXThenZ = [&HullXf](const FDisplayedRemoteShip& A, const FDisplayedRemoteShip& B)
		{
			const FVector LA = HullXf.InverseTransformPosition(A.PositionCm);
			const FVector LB = HullXf.InverseTransformPosition(B.PositionCm);
			if (!FMath::IsNearlyEqual(LA.X, LB.X, 100.0))
			{
				return LA.X < LB.X;
			}
			if (!FMath::IsNearlyEqual(LA.Z, LB.Z, 100.0))
			{
				return LA.Z > LB.Z;
			}
			return A.EntityId < B.EntityId;
		};
		Shields.Sort(SortByLocalXThenZ);
		Turrets.Sort(SortByLocalXThenZ);
		Engines.Sort(SortByLocalXThenZ);

		float ShieldHpSum = 0.0f;
		float ShieldMaxSum = 0.0f;

		auto AppendExternal = [&](const FDisplayedRemoteShip* Sub, const FString& Label)
		{
			++Out.OuterSeenCount;
			FCarrierCutawayNode Node;
			Node.EntityKind = Sub->EntityKind;
			Node.Name = Label;
			Node.EntityId = Sub->EntityId;
			Node.bExternal = true;
			Node.SpriteUv = ProjectSubsystemToCarrierUv(bBastion, Sub->PositionCm);
			// Separate symmetric ±lateral flank/stern pairs deterministically in side-profile cutaway space.
			const FVector LocalM = HullXf.InverseTransformPosition(Sub->PositionCm) * 0.01;
			if (FMath::Abs(LocalM.Y) > 15.0)
			{
				const float LatOffsetV = (LocalM.Y > 0.0) ? -0.045f : 0.045f;
				Node.SpriteUv.Y = FMath::Clamp(Node.SpriteUv.Y + LatOffsetV, 0.04f, 0.96f);
			}
			for (const FCarrierCutawayNode& Existing : Out.Nodes)
			{
				if (FMath::Abs(Existing.SpriteUv.X - Node.SpriteUv.X) < 0.025f
					&& FMath::Abs(Existing.SpriteUv.Y - Node.SpriteUv.Y) < 0.025f)
				{
					const float Nudge = (Node.SpriteUv.Y <= Existing.SpriteUv.Y) ? -0.035f : 0.035f;
					Node.SpriteUv.Y = FMath::Clamp(Node.SpriteUv.Y + Nudge, 0.04f, 0.96f);
				}
			}
			const float MaxHpVal = (Sub->MaxHp > 0.0f) ? Sub->MaxHp : SpaceArenaAssault::MaxHp(Sub->EntityKind);
			Node.MaxHp = FMath::Max(1, FMath::RoundToInt(MaxHpVal));
			const bool bAlive = Sub->bAlive && Sub->Hp > 0.0f;
			if (bAlive)
			{
				++Out.OuterAliveCount;
				const float HpFrac = (MaxHpVal > 0.0f) ? FMath::Clamp(Sub->Hp / MaxHpVal, 0.0f, 1.0f) : 0.0f;
				Node.State = ECarrierCutawayNodeState::Alive;
				Node.Hp = FMath::Clamp(FMath::RoundToInt(Sub->Hp), 1, Node.MaxHp);
				Node.HpPct = FMath::Clamp(FMath::RoundToInt(HpFrac * 100.0f), 1, 100);
				if (Sub->EntityKind == Engine)
				{
					++Out.EngAlive;
				}
				else if (Sub->EntityKind == Turret)
				{
					++Out.TurAlive;
				}
				else if (Sub->EntityKind == ShieldGen)
				{
					++Out.ShdAlive;
					ShieldHpSum += FMath::Clamp(Sub->Hp, 0.0f, MaxHpVal);
				}
			}
			else
			{
				Node.State = ECarrierCutawayNodeState::Destroyed;
				Node.Hp = 0;
				Node.HpPct = 0;
			}
			if (Sub->EntityKind == ShieldGen)
			{
				ShieldMaxSum += MaxHpVal;
			}
			Out.Nodes.Add(MoveTemp(Node));
		};

		for (int32 i = 0; i < Shields.Num(); ++i)
		{
			AppendExternal(Shields[i], FString::Printf(TEXT("SHIELD GEN %02d"), i + 1));
		}
		for (int32 i = 0; i < Turrets.Num(); ++i)
		{
			AppendExternal(Turrets[i], FString::Printf(TEXT("PLASMA TURRET %02d"), i + 1));
		}
		for (int32 i = 0; i < Engines.Num(); ++i)
		{
			AppendExternal(Engines[i], FString::Printf(TEXT("ENGINE %02d"), i + 1));
		}

		if (Engines.Num() > 0)
		{
			Out.EngTotal = Engines.Num();
		}
		if (Turrets.Num() > 0)
		{
			Out.TurTotal = Turrets.Num();
		}
		if (Shields.Num() > 0)
		{
			Out.ShdTotal = Shields.Num();
		}

		Out.ShieldPct = (ShieldMaxSum > 0.0f)
			? FMath::Clamp(FMath::RoundToInt((ShieldHpSum / ShieldMaxSum) * 100.0f), 0, 100)
			: ((Out.OuterSeenCount > 0) ? 0 : 100);

		const bool bAllCoreGatesSeen = (Shields.Num() >= CarrierExpectedShields) && (Engines.Num() >= CarrierExpectedEngines);
		Out.bShieldsUp = (Out.ShdAlive > 0) || (Shields.Num() < CarrierExpectedShields && !bCoreUnlockedHint);
		Out.bCoreUnlocked = (Out.ShdAlive == 0 && Out.EngAlive == 0)
			&& (bCoreUnlockedHint || bAllCoreGatesSeen);

		if (Out.bShieldsUp)
		{
			for (FCarrierCutawayNode& Node : Out.Nodes)
			{
				if (Node.State == ECarrierCutawayNodeState::Alive
					&& (Node.EntityKind == Turret || Node.EntityKind == Engine))
				{
					Node.State = ECarrierCutawayNodeState::Shielded;
				}
			}
		}

		if (CoreSub)
		{
			FCarrierCutawayNode CoreNode;
			CoreNode.EntityKind = Core;
			CoreNode.Name = TEXT("REACTOR CORE");
			CoreNode.EntityId = CoreSub->EntityId;
			CoreNode.bExternal = false;
			CoreNode.SpriteUv = ProjectSubsystemToCarrierUv(bBastion, CoreSub->PositionCm);
			const float MaxHpVal = (CoreSub->MaxHp > 0.0f) ? CoreSub->MaxHp : SpaceArenaAssault::MaxHp(Core);
			CoreNode.MaxHp = FMath::Max(1, FMath::RoundToInt(MaxHpVal));
			const bool bAlive = CoreSub->bAlive && CoreSub->Hp > 0.0f;
			if (bAlive)
			{
				const float HpFrac = (MaxHpVal > 0.0f) ? FMath::Clamp(CoreSub->Hp / MaxHpVal, 0.0f, 1.0f) : 0.0f;
				CoreNode.State = Out.bCoreUnlocked
					? ECarrierCutawayNodeState::Alive
					: ECarrierCutawayNodeState::Locked;
				CoreNode.Hp = FMath::Clamp(FMath::RoundToInt(CoreSub->Hp), 1, CoreNode.MaxHp);
				CoreNode.HpPct = FMath::Clamp(FMath::RoundToInt(HpFrac * 100.0f), 1, 100);
				Out.HullPct = CoreNode.HpPct;
			}
			else
			{
				CoreNode.State = ECarrierCutawayNodeState::Destroyed;
				CoreNode.Hp = 0;
				CoreNode.HpPct = 0;
				Out.HullPct = 0;
			}
			Out.CoreNodeIndex = Out.Nodes.Add(MoveTemp(CoreNode));
		}

		// Selection pass: only a live, unlocked (or shielded) node matching both SelectedSubsystemId and PawnLockedTargetId may be selected.
		for (int32 Idx = 0; Idx < Out.Nodes.Num(); ++Idx)
		{
			FCarrierCutawayNode& Node = Out.Nodes[Idx];
			if (SelectedSubsystemId >= 0
				&& SelectedSubsystemId == PawnLockedTargetId
				&& Node.EntityId == SelectedSubsystemId
				&& (Node.State == ECarrierCutawayNodeState::Alive || Node.State == ECarrierCutawayNodeState::Shielded))
			{
				Node.bSelected = true;
				Out.SelectedNodeIndex = Idx;
				Out.bHasSelectedSubsystem = true;
				break;
			}
		}

		if (Out.bHasSelectedSubsystem && Out.Nodes.IsValidIndex(Out.SelectedNodeIndex))
		{
			const FCarrierCutawayNode& Sel = Out.Nodes[Out.SelectedNodeIndex];
			if (Sel.State == ECarrierCutawayNodeState::Shielded)
			{
				Out.LockProgress = 0.0f;
				Out.bLockActive = false;
				Out.SelectedSummaryText = FString::Printf(TEXT("%s  SHIELDED (%d/%d HP)"), *Sel.Name, Sel.Hp, Sel.MaxHp);
				Out.FooterText = FString::Printf(TEXT("TARGET: %s · SHIELDED (DESTROY SHIELD EMITTERS)"), *Sel.Name);
			}
			else
			{
				Out.LockProgress = FMath::Clamp(PawnLockProgress, 0.0f, 1.0f);
				Out.bLockActive = bPawnMissileLocked || Out.LockProgress >= 1.0f;
				FString LockStatus;
				if (OrdnanceAmmo <= 0)
				{
					LockStatus = TEXT("NO ORDNANCE");
				}
				else if (Out.bLockActive)
				{
					LockStatus = TEXT("LOCK");
				}
				else if (Out.LockProgress > 0.02f)
				{
					LockStatus = FString::Printf(TEXT("LOCKING %d%%"), FMath::RoundToInt(Out.LockProgress * 100.0f));
				}
				else
				{
					LockStatus = TEXT("NO LOCK");
				}
				const TCHAR* Prefix = Out.bLockActive ? TEXT("LOCK") : TEXT("TARGET");
				Out.SelectedSummaryText = FString::Printf(TEXT("%s  %d/%d HP (%d%%)"), *Sel.Name, Sel.Hp, Sel.MaxHp, Sel.HpPct);
				Out.FooterText = FString::Printf(TEXT("%s: %s %d/%d HP · %s"), Prefix, *Sel.Name, Sel.Hp, Sel.MaxHp, *LockStatus);
			}
		}
		else
		{
			Out.LockProgress = 0.0f;
			Out.bLockActive = false;
			if (Out.bCoreUnlocked)
			{
				if (Out.Nodes.IsValidIndex(Out.CoreNodeIndex) && Out.Nodes[Out.CoreNodeIndex].State == ECarrierCutawayNodeState::Alive)
				{
					const FCarrierCutawayNode& CoreNode = Out.Nodes[Out.CoreNodeIndex];
					Out.SelectedSummaryText = FString::Printf(TEXT("SHIELDS & ENGINES DOWN · CORE %d/%d HP"), CoreNode.Hp, CoreNode.MaxHp);
				}
				else
				{
					Out.SelectedSummaryText = TEXT("SHIELDS & ENGINES DOWN · HULL EXPOSED");
				}
				Out.FooterText = TEXT("CORE UNLOCKED · FIRE AT HULL");
			}
			else if (Out.OuterSeenCount > 0)
			{
				if (Out.bShieldsUp)
				{
					Out.SelectedSummaryText = FString::Printf(TEXT("SHIELD EMITTERS: %d/%d ALIVE · SUBSYSTEMS SHIELDED"), Out.ShdAlive, Out.ShdTotal);
					Out.FooterText = TEXT("DESTROY SHIELD EMITTERS · [R] TARGET CAPITAL");
				}
				else
				{
					Out.SelectedSummaryText = FString::Printf(TEXT("ENGINES: %d/%d ALIVE · CORE LOCKED"), Out.EngAlive, Out.EngTotal);
					Out.FooterText = TEXT("DESTROY ENGINES · CORE LOCKED");
				}
			}
			else
			{
				Out.SelectedSummaryText = TEXT("SCANNING CARRIER SUBSYSTEMS · CORE LOCKED");
				Out.FooterText = TEXT("NO SUBSYSTEM SELECTED · [R] TARGET CAPITAL");
			}
		}
		return Out;
	}

	UTexture2D* LoadCarrierHoloPng(const TCHAR* RelativeUiPath)
	{
		const FString Path = FPaths::ProjectContentDir() / RelativeUiPath;
		TArray<uint8> FileBytes;
		if (!FFileHelper::LoadFileToArray(FileBytes, *Path) || FileBytes.IsEmpty())
		{
			return nullptr;
		}
		UTexture2D* Tex = FImageUtils::ImportBufferAsTexture2D(FileBytes);
		if (Tex)
		{
			Tex->LODGroup = TEXTUREGROUP_UI;
			Tex->AddressX = TA_Clamp;
			Tex->AddressY = TA_Clamp;
			Tex->Filter = TF_Bilinear;
			Tex->SRGB = true;
			Tex->UpdateResource();
		}
		return Tex;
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
		const float DelaySec = ASpaceArenaPawn::GetLocalRespawnDelaySec();
		return FMath::Clamp(DelaySec - RespawnTimer, 0.0f, DelaySec);
	}

	float ComputeDeathFadeAlpha(float RespawnTimer)
	{
		return FMath::Clamp(ComputeRespawnElapsedSec(RespawnTimer) / DeathFadeInSec, 0.0f, 1.0f);
	}

	// Full once the local timer ran out, while the HUD still waits for the server to confirm the respawn.
	float ComputeRespawnProgress(float RespawnTimer)
	{
		const float DelaySec = ASpaceArenaPawn::GetLocalRespawnDelaySec();
		return (DelaySec > 0.0f) ? (ComputeRespawnElapsedSec(RespawnTimer) / DelaySec) : 1.0f;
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

	const bool bMapReady = Client && Client->IsMapReady();
	const bool bMapError = Client && (Client->HasMapFailed() || (!bMapReady && Pawn->HasMapLoadTimedOut()));
	const FSpaceServerRules& ServerRules = SpaceArenaServerRules::Get();
	if (!bMapReady || !ServerRules.bReady)
	{
		const bool bShowError = !bMapReady ? bMapError : ServerRules.bHasError;
		const float SizeX = Canvas->SizeX;
		const float SizeY = Canvas->SizeY;
		const float BoxW = 540.0f * S;
		const float BoxH = bShowError ? (116.0f * S) : (72.0f * S);
		const float BoxX = (SizeX - BoxW) * 0.5f;
		const float BoxY = (SizeY - BoxH) * 0.5f;
		const FLinearColor BorderCol = bShowError
			? FLinearColor(1.0f, 0.28f, 0.24f, 0.95f)
			: FLinearColor(0.32f, 0.88f, 0.96f, 0.78f);
		DrawRect(FLinearColor(0.02f, 0.04f, 0.07f, 0.86f), BoxX, BoxY, BoxW, BoxH);
		DrawLine(BoxX, BoxY, BoxX + BoxW, BoxY, BorderCol, 2.0f * S);
		DrawLine(BoxX, BoxY + BoxH, BoxX + BoxW, BoxY + BoxH, BorderCol, 2.0f * S);

		FString Title;
		FString Detail;
		if (!bMapReady)
		{
			Title = bMapError ? TEXT("MAP LOAD ERROR") : TEXT("LOADING MAP...");
			if (bMapError)
			{
				const FString Status = Client ? Client->GetMapStatusText() : FString();
				Detail = Status.IsEmpty()
					? TEXT("map not received — server has no FastDL URL")
					: Status;
			}
		}
		else
		{
			Title = ServerRules.bHasError
				? TEXT("SERVER RULES ERROR")
				: TEXT("SYNCING SERVER RULES...");
			if (ServerRules.bHasError)
			{
				Detail = ServerRules.ErrorText.IsEmpty()
					? TEXT("Server rules not received")
					: ServerRules.ErrorText;
			}
		}

		float TitleW = 0.0f;
		float TitleH = 0.0f;
		GetTextSize(Title, TitleW, TitleH, SmallFont, 1.35f * S);
		const float TitleY = bShowError
			? (BoxY + 22.0f * S)
			: (BoxY + (BoxH - TitleH) * 0.5f);
		DrawText(Title, BorderCol, (SizeX - TitleW) * 0.5f, TitleY, SmallFont, 1.35f * S);

		if (bShowError && !Detail.IsEmpty())
		{
			float DetailW = 0.0f;
			float DetailH = 0.0f;
			GetTextSize(Detail, DetailW, DetailH, SmallFont, 1.0f * S);
			DrawText(Detail, FLinearColor(0.95f, 0.90f, 0.90f, 0.95f), (SizeX - DetailW) * 0.5f, BoxY + 66.0f * S, SmallFont, 1.0f * S);
		}

		if (Pawn->IsControlsOverlayVisible())
		{
			DrawControlsOverlay(Pawn, SmallFont);
		}
		else if (Pawn->IsTelemetryVisible())
		{
			DrawTelemetry(Pawn, Client, SmallFont, S);
		}
		return;
	}

	if (Pawn->IsLocalDead())
	{
		DrawDeathScreen(*this, Canvas, S, Pawn->GetRespawnTimer());
		if (Pawn->IsControlsOverlayVisible())
		{
			DrawControlsOverlay(Pawn, SmallFont);
		}
		else if (Pawn->IsTelemetryVisible())
		{
			DrawTelemetry(Pawn, Client, SmallFont, S);
		}
		return;
	}

	// 1. Screen Vignettes
	DrawScreenVignettes(Pawn, S);

	if (Pawn->IsCarriersAssault() && Pawn->IsLandingCinematicActive())
	{
		const float SizeX = Canvas->SizeX;
		const float SizeY = Canvas->SizeY;
		const FString Caption = Pawn->GetDockPhase() == SpaceArenaDock::DockPhaseLanded
			? TEXT("TOUCHDOWN  //  REARMING")
			: TEXT("AUTOLAND  //  DOCKING SEQUENCE");
		float TextW = 0.0f;
		float TextH = 0.0f;
		GetTextSize(Caption, TextW, TextH, SmallFont, 1.1f * S);
		DrawText(Caption, FLinearColor(0.72f, 0.96f, 0.88f, 0.85f), (SizeX - TextW) * 0.5f, SizeY * 0.92f - TextH * 0.5f, SmallFont, 1.1f * S);
		return;
	}

	if (Pawn->IsCarriersAssault())
	{
		if (Pawn->IsCockpitView() && Pawn->IsUsing3DCockpit())
		{
			DrawCockpitOverlay(Pawn, Client, SmallFont, S, true);
		}
		DrawCarrierAssaultFlightHud(Pawn, Client, SmallFont, S);
		DrawFs2SeekerLockIndicator(Pawn, GetOwningPlayerController(), SmallFont, S);
		if (Pawn->IsControlsOverlayVisible())
		{
			DrawControlsOverlay(Pawn, SmallFont);
		}
		else if (Pawn->IsTelemetryVisible())
		{
			DrawTelemetry(Pawn, Client, SmallFont, S);
		}
		return;
	}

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
	DrawKeyHints(Pawn, SmallFont, S, false, false, FVector2D::ZeroVector);
	DrawTopBar(Pawn, Client, SmallFont, S);

	// 6. Status & Warning Banners
	DrawStatusBanners(Pawn, Client, SmallFont, S);

	// 7. F1 Controls Overlay (wins over F3 Telemetry)
	if (Pawn->IsControlsOverlayVisible())
	{
		DrawControlsOverlay(Pawn, SmallFont);
	}
	else if (Pawn->IsTelemetryVisible())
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
		if (!Pawn->TryGetDisplayedRemoteShip(Entity.Id, Disp)
			|| !Disp.bAlive
			|| SpaceArenaAssault::IsSubsystem(Disp.EntityKind)
			|| SpaceArenaAssault::IsProjectile(Disp.EntityKind))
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
					if (Disp.EntityKind == SpaceArenaAssault::Torpedo) { UnitTag = TEXT("MISSILE "); }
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
	float S,
	bool bHoloRadarOnly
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

		const int64 LockedId = Pawn->GetLockedTargetId();
		if (!bHoloRadarOnly)
		{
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

			const float MaxShield = ASpaceArenaPawn::GetMaxShield();
			const float MaxHull = ASpaceArenaPawn::GetMaxHull();
			const float ShieldRatio = (MaxShield > 0.0f) ? FMath::Clamp(Pawn->GetDisplayedPlayerShield() / MaxShield, 0.0f, 1.0f) : 0.0f;
			const float HullRatio = (MaxHull > 0.0f) ? FMath::Clamp(Pawn->GetDisplayedPlayerHp() / MaxHull, 0.0f, 1.0f) : 0.0f;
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
					const FString LockLabel = FormatOpticalLockLabel(
						Pawn->IsCarriersAssault(),
						bMslLocked,
						LockProg,
						Pawn->GetMissileLockRemainingSeconds()
					);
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
		}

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

	const float MaxShield = ASpaceArenaPawn::GetMaxShield();
	const float MaxHull = ASpaceArenaPawn::GetMaxHull();
	const float ShieldRatio = (MaxShield > 0.0f) ? FMath::Clamp(Pawn->GetDisplayedPlayerShield() / MaxShield, 0.0f, 1.0f) : 0.0f;
	const float HullRatio = (MaxHull > 0.0f) ? FMath::Clamp(Pawn->GetDisplayedPlayerHp() / MaxHull, 0.0f, 1.0f) : 0.0f;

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

	// 3. Minimal center crosshair + mouse-aim ring + auto-convergence diamond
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

	// Small high-contrast hollow ring at the mouse-aim point the ship is turning toward
	const float StickRingR = FMath::Clamp(13.0f * S, 11.0f, 22.0f);
	float StickCx = Cx;
	float StickCy = Cy;
	ProjectMouseAimPoint(Pawn, StickCx, StickCy);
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

bool ASpaceArenaHud::ProjectMouseAimPoint(const ASpaceArenaPawn* Pawn, float& OutX, float& OutY) const
{
	if (!Canvas || !Pawn)
	{
		return false;
	}
	const FVector Proj = Canvas->Project(Pawn->GetMouseAimPointWorld());
	if (Proj.Z <= 0.0f || !FMath::IsFinite(Proj.X) || !FMath::IsFinite(Proj.Y))
	{
		return false;
	}
	OutX = Proj.X;
	OutY = Proj.Y;
	return true;
}

void ASpaceArenaHud::DrawChaseGauges(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	const float MaxShield = ASpaceArenaPawn::GetMaxShield();
	const float MaxHull = ASpaceArenaPawn::GetMaxHull();
	const float ShieldRatio = (MaxShield > 0.0f) ? FMath::Clamp(Pawn->GetDisplayedPlayerShield() / MaxShield, 0.0f, 1.0f) : 0.0f;
	const float HullRatio = (MaxHull > 0.0f) ? FMath::Clamp(Pawn->GetDisplayedPlayerHp() / MaxHull, 0.0f, 1.0f) : 0.0f;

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

		const FString MissileLabel = FString::Printf(TEXT("MISSILE %d/%d"), TorpAmmo, TorpMax);
		const float LabelX = PanelX + Pad + static_cast<float>(TorpMax) * (IconW + IconGap) + 4.0f * S;
		DrawGaugeText(MissileLabel, TorpAmmo > 0 ? AmberReady : FLinearColor(0.75f, 0.45f, 0.25f, 0.92f), LabelX, OrdRowY, 0.84f * S);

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

	int32 OnlineShips = 0;
	for (const FPopgunEntity& Entity : Client->GetEntities())
	{
		if (!SpaceArenaAssault::IsProjectile(Entity.Character))
		{
			++OnlineShips;
		}
	}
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
		if (!Pawn->TryGetDisplayedRemoteShip(Entity.Id, Disp)
			|| !Disp.bAlive
			|| SpaceArenaAssault::IsProjectile(Disp.EntityKind))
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
	if (!Pawn->TryGetDisplayedRemoteShip(LockedId, Disp)
		|| !Disp.bAlive
		|| Disp.bIsFriendly
		|| SpaceArenaAssault::IsProjectile(Disp.EntityKind))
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
		const FString LockTag = SpaceArenaAssault::IsSubsystem(Disp.EntityKind) ? TEXT("MISSILE LOCK") : TEXT("LOCK");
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

	const uint8 EnemyTeam = (LocalTeam == 2) ? 1 : 2;
	const bool bEnemyCoreUnlocked = Battle.bCoreUnlocked[EnemyTeam] || Pawn->IsCarrierCoreUnlocked(EnemyTeam);
	const FString Objective = FormatCarrierObjectiveText(Battle.ShieldGenAlive[EnemyTeam], Battle.EngineAlive[EnemyTeam], bEnemyCoreUnlocked);
	const float ObjScale = 0.85f * S;
	float ObjW = 0.0f;
	float ObjH = 0.0f;
	GetTextSize(Objective, ObjW, ObjH, Font, ObjScale);
	const FLinearColor ObjCol = bEnemyCoreUnlocked
		? FLinearColor(1.0f, 0.82f, 0.30f, 0.98f)
		: FLinearColor(0.95f, 0.97f, 1.0f, 0.96f);
	DrawText(Objective, ObjCol, HalfW - ObjW * 0.5f, Layout.ObjectiveRowY, Font, ObjScale);

	// Subsystem markers (hostile) and PROTECT markers (friendly), with edge chevrons when off screen
	APlayerController* PC = GetOwningPlayerController();
	TArray<FDisplayedRemoteShip> Markers;
	Pawn->GatherAssaultMarkers(Markers);
	for (const FDisplayedRemoteShip& Marker : Markers)
	{
		if (!Marker.bAlive || Marker.Hp <= 0.0f)
		{
			continue;
		}
		const bool bSubsystem = IsSubsystem(Marker.EntityKind);
		if (Marker.bIsFriendly && !bSubsystem)
		{
			continue;
		}
		// Never draw a targetable hostile marker or lock indicator on an internal Core while still locked.
		if (!Marker.bIsFriendly && Marker.EntityKind == Core)
		{
			const bool bMarkerCoreUnlocked = (Marker.Team == 1 || Marker.Team == 2)
				? (Battle.bCoreUnlocked[Marker.Team] || Pawn->IsCarrierCoreUnlocked(Marker.Team))
				: false;
			if (!bMarkerCoreUnlocked)
			{
				continue;
			}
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
			Tag = TEXT("MISSILE — INTERCEPT [H]");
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
		else if (Marker.EntityKind == ShieldGen)
		{
			Tag = TEXT("SHIELD GEN");
		}
		else if (Marker.EntityKind == Engine)
		{
			Tag = TEXT("ENGINE");
		}
		else
		{
			Tag = TEXT("TURRET");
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
			const bool bShielded = !Marker.bIsFriendly
				&& (Marker.EntityKind == Turret || Marker.EntityKind == Engine)
				&& Pawn->AreCarrierShieldsUp(Marker.Team);
			const float LockProg = (bSelected && !bShielded) ? Pawn->GetMissileLockProgress() : 0.0f;
			const FLinearColor ShieldCyan(0.24f, 0.88f, 1.0f, 0.95f);
			const FLinearColor MarkerCol = bShielded
				? ShieldCyan
				: (bSelected
					? (LockProg >= 1.0f ? FLinearColor(1.0f, 0.25f, 0.22f, 1.0f) : FLinearColor(1.0f, 0.96f, 0.55f, 1.0f))
					: Col);
			DrawDiamond(Screen.X, Screen.Y, (bSelected ? 14.5f : 9.0f) * S, MarkerCol, (bSelected ? 2.8f : 1.8f) * S);
			if (bSelected)
			{
				DrawDiamond(Screen.X, Screen.Y, 9.5f * S, bShielded ? ShieldCyan : Col, 1.6f * S);
			}
			FString DisplayTag = bShielded ? FString::Printf(TEXT("%s [SHIELDED]"), *Tag) : Tag;
			if (bSelected && !bShielded)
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

	// Floating translucent ghost cross-section hologram: always show the enemy carrier cutaway in Carriers mode
	if (!Battle.bRoundOver)
	{
		FDisplayedRemoteShip HoloTarget;
		HoloTarget.EntityId = -1;
		HoloTarget.Team = EnemyTeam;
		HoloTarget.bIsFriendly = false;
		HoloTarget.bAlive = false;

		FDisplayedRemoteShip LockedSub;
		if (Pawn->GetLockedTargetId() >= 0
			&& Pawn->TryGetDisplayedRemoteShip(Pawn->GetLockedTargetId(), LockedSub)
			&& IsSubsystem(LockedSub.EntityKind)
			&& LockedSub.bAlive
			&& LockedSub.Hp > 0.0f
			&& !LockedSub.bIsFriendly
			&& LockedSub.Team == EnemyTeam
			&& (LockedSub.EntityKind != Core || bEnemyCoreUnlocked))
		{
			HoloTarget = LockedSub;
		}

		DrawCarrierGhostHologram(
			Pawn,
			HoloTarget,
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
			BastionHoloTexture = LoadCarrierHoloPng(TEXT("UI/HologramBastion.png"));
		}
		return BastionHoloTexture;
	}
	if (!bTriedLoadAuroraHolo)
	{
		bTriedLoadAuroraHolo = true;
		AuroraHoloTexture = LoadCarrierHoloPng(TEXT("UI/HologramAurora.png"));
	}
	return AuroraHoloTexture;
}

UFont* ASpaceArenaHud::GetCondensedFont()
{
	if (!bTriedLoadCondensedFont)
	{
		bTriedLoadCondensedFont = true;
		const FString UiDir = FPaths::ProjectContentDir() / TEXT("UI");
		const FString RegPath = UiDir / TEXT("BarlowCondensed-Regular.ttf");
		const FString MedPath = UiDir / TEXT("BarlowCondensed-Medium.ttf");
		const FString SemiPath = UiDir / TEXT("BarlowCondensed-SemiBold.ttf");
		const FString BoldPath = UiDir / TEXT("BarlowCondensed-Bold.ttf");

		IFileManager& Fm = IFileManager::Get();
		if (Fm.FileExists(*RegPath) && Fm.FileExists(*BoldPath))
		{
			UFont* RuntimeFont = NewObject<UFont>(this, NAME_None, RF_Transient);
			if (RuntimeFont)
			{
				RuntimeFont->FontCacheType = EFontCacheType::Runtime;
				RuntimeFont->LegacyFontName = TEXT("Regular");
				FCompositeFont& Comp = RuntimeFont->GetMutableInternalCompositeFont();
				Comp.DefaultTypeface.Fonts.Reset();
				Comp.DefaultTypeface.Fonts.Add(FTypefaceEntry(FName(TEXT("Regular")), RegPath, EFontHinting::Default, EFontLoadingPolicy::LazyLoad));
				Comp.DefaultTypeface.Fonts.Add(FTypefaceEntry(FName(TEXT("Medium")), Fm.FileExists(*MedPath) ? MedPath : RegPath, EFontHinting::Default, EFontLoadingPolicy::LazyLoad));
				Comp.DefaultTypeface.Fonts.Add(FTypefaceEntry(FName(TEXT("SemiBold")), Fm.FileExists(*SemiPath) ? SemiPath : BoldPath, EFontHinting::Default, EFontLoadingPolicy::LazyLoad));
				Comp.DefaultTypeface.Fonts.Add(FTypefaceEntry(FName(TEXT("Bold")), BoldPath, EFontHinting::Default, EFontLoadingPolicy::LazyLoad));
				CondensedFont = RuntimeFont;
			}
		}
		if (!CondensedFont)
		{
			CondensedFont = LoadObject<UFont>(nullptr, TEXT("/Engine/EngineFonts/Roboto.Roboto"));
		}
	}
	return CondensedFont ? CondensedFont.Get() : (GEngine ? GEngine->GetSmallFont() : nullptr);
}

namespace CarrierHudDraw
{
	// Approved mockup palette (hud-r3-flight.png / hud-r3-critical.png)
	const FLinearColor Mint(0.76f, 0.96f, 0.90f, 0.96f);
	const FLinearColor MintBright(0.90f, 1.00f, 0.97f, 1.00f);
	const FLinearColor MintDim(0.48f, 0.76f, 0.70f, 0.78f);
	const FLinearColor MintHair(0.46f, 0.80f, 0.72f, 0.34f);
	const FLinearColor AuroraBlue(0.32f, 0.74f, 1.00f, 1.00f);
	const FLinearColor BastionRed(0.95f, 0.33f, 0.28f, 1.00f);
	const FLinearColor WarnAmber(0.97f, 0.72f, 0.29f, 1.00f);
	const FLinearColor CritRed(0.96f, 0.28f, 0.25f, 1.00f);
	const FLinearColor ShadowCol(0.01f, 0.02f, 0.03f, 0.88f);

	enum class EAlignH : uint8 { Left, Center, Right };

	static float MeasureFontText(UCanvas* Canvas, UFont* Font, const FString& Text, float SizePt, const FName& Typeface, float& OutH)
	{
		if (!Canvas || !Font || Text.IsEmpty())
		{
			OutH = SizePt;
			return 0.0f;
		}
		if (FSlateApplication::IsInitialized() && Font->FontCacheType == EFontCacheType::Runtime)
		{
			const FSlateFontInfo FontInfo(Font, FMath::Max(6, FMath::RoundToInt(SizePt)), Typeface);
			const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
			const FVector2D Sz = Measure->Measure(Text, FontInfo);
			OutH = static_cast<float>(Sz.Y);
			return static_cast<float>(Sz.X);
		}
		float RawW = 0.0f, RawH = 0.0f;
		Canvas->StrLen(Font, Text, RawW, RawH);
		const float Scale = FMath::Max(0.45f, SizePt / 14.0f);
		OutH = RawH * Scale;
		return RawW * Scale;
	}

	static void DrawHudText(
		UCanvas* Canvas,
		UFont* Font,
		const FString& Text,
		float X,
		float Y,
		float SizePt,
		const FName& Typeface,
		const FLinearColor& Color,
		EAlignH Align = EAlignH::Left,
		bool bShadow = true
	)
	{
		if (!Canvas || !Font || Text.IsEmpty())
		{
			return;
		}
		float H = 0.0f;
		const float W = MeasureFontText(Canvas, Font, Text, SizePt, Typeface, H);
		float DrawX = X;
		if (Align == EAlignH::Center)
		{
			DrawX -= W * 0.5f;
		}
		else if (Align == EAlignH::Right)
		{
			DrawX -= W;
		}

		if (FSlateApplication::IsInitialized() && Font->FontCacheType == EFontCacheType::Runtime)
		{
			const FSlateFontInfo FontInfo(Font, FMath::Max(6, FMath::RoundToInt(SizePt)), Typeface);
			FCanvasTextItem Item(FVector2D(DrawX, Y), FText::FromString(Text), FontInfo, Color);
			if (bShadow)
			{
				Item.EnableShadow(ShadowCol, FVector2D(1.0f, 1.2f));
			}
			Canvas->DrawItem(Item);
			return;
		}

		const float Scale = FMath::Max(0.45f, SizePt / 14.0f);
		if (bShadow)
		{
			FCanvasTextItem Sh(FVector2D(DrawX + 1.0f, Y + 1.2f), FText::FromString(Text), Font, ShadowCol);
			Sh.Scale = FVector2D(Scale, Scale);
			Canvas->DrawItem(Sh);
		}
		FCanvasTextItem Item(FVector2D(DrawX, Y), FText::FromString(Text), Font, Color);
		Item.Scale = FVector2D(Scale, Scale);
		Canvas->DrawItem(Item);
	}

	static void DrawArc(
		AHUD& Hud,
		float Cx,
		float Cy,
		float Radius,
		float StartDeg,
		float EndDeg,
		int32 Segs,
		const FLinearColor& Col,
		float Thick
	)
	{
		if (Segs < 2 || Radius <= 0.5f)
		{
			return;
		}
		for (int32 i = 0; i < Segs; ++i)
		{
			const float T0 = static_cast<float>(i) / static_cast<float>(Segs);
			const float T1 = static_cast<float>(i + 1) / static_cast<float>(Segs);
			const float A0 = FMath::DegreesToRadians(FMath::Lerp(StartDeg, EndDeg, T0));
			const float A1 = FMath::DegreesToRadians(FMath::Lerp(StartDeg, EndDeg, T1));
			Hud.DrawLine(
				Cx + FMath::Cos(A0) * Radius,
				Cy + FMath::Sin(A0) * Radius,
				Cx + FMath::Cos(A1) * Radius,
				Cy + FMath::Sin(A1) * Radius,
				Col,
				Thick
			);
		}
	}

	static void DrawLockGlyph(AHUD& Hud, float Cx, float Cy, float Size, const FLinearColor& Col, bool bUnlocked)
	{
		const float BodyW = Size * 0.85f;
		const float BodyH = Size * 0.62f;
		const float BodyX = Cx - BodyW * 0.5f;
		const float BodyY = Cy - BodyH * 0.15f;
		// Padlock body
		Hud.DrawRect(Col, BodyX, BodyY, BodyW, BodyH);
		// Keyhole cutout
		Hud.DrawRect(FLinearColor(0.02f, 0.04f, 0.06f, 0.92f), Cx - Size * 0.08f, BodyY + BodyH * 0.25f, Size * 0.16f, BodyH * 0.45f);
		// Shackle arc
		const float ShackleR = BodyW * 0.30f;
		const float ShackleCx = bUnlocked ? (Cx + ShackleR * 0.55f) : Cx;
		const float ShackleCy = BodyY - Size * 0.05f;
		DrawArc(Hud, ShackleCx, ShackleCy, ShackleR, 180.0f, 360.0f, 10, Col, FMath::Max(1.2f, Size * 0.15f));
	}

	static void DrawFilledDisc(UCanvas* Canvas, float Cx, float Cy, float Radius, const FLinearColor& CenterCol, const FLinearColor& EdgeCol, int32 Segs = 20)
	{
		const FTexture* WhiteTex = (Canvas && Canvas->DefaultTexture && Canvas->DefaultTexture->GetResource())
			? Canvas->DefaultTexture->GetResource()
			: nullptr;
		if (!WhiteTex || Radius <= 0.2f)
		{
			return;
		}
		TArray<FCanvasUVTri> Tris;
		Tris.Reserve(Segs);
		const FVector2D Center(Cx, Cy);
		const float Step = UE_TWO_PI / static_cast<float>(Segs);
		for (int32 i = 0; i < Segs; ++i)
		{
			const float A0 = Step * static_cast<float>(i);
			const float A1 = Step * static_cast<float>(i + 1);
			FCanvasUVTri Tri;
			Tri.V0_Pos = Center;
			Tri.V1_Pos = FVector2D(Cx + FMath::Cos(A0) * Radius, Cy + FMath::Sin(A0) * Radius);
			Tri.V2_Pos = FVector2D(Cx + FMath::Cos(A1) * Radius, Cy + FMath::Sin(A1) * Radius);
			Tri.V0_Color = CenterCol;
			Tri.V1_Color = EdgeCol;
			Tri.V2_Color = EdgeCol;
			Tris.Add(Tri);
		}
		FCanvasTriangleItem Item(Tris, WhiteTex);
		Item.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Item);
	}

	static void DrawFilledDiamond(UCanvas* Canvas, float Cx, float Cy, float Radius, const FLinearColor& Col)
	{
		const FTexture* WhiteTex = (Canvas && Canvas->DefaultTexture && Canvas->DefaultTexture->GetResource())
			? Canvas->DefaultTexture->GetResource()
			: nullptr;
		if (!WhiteTex || Radius <= 0.2f)
		{
			return;
		}
		const FVector2D Top(Cx, Cy - Radius);
		const FVector2D Right(Cx + Radius, Cy);
		const FVector2D Bot(Cx, Cy + Radius);
		const FVector2D Left(Cx - Radius, Cy);
		TArray<FCanvasUVTri> Tris;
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
	}

	static void DrawDiamondOutline(AHUD& Hud, float Cx, float Cy, float R, const FLinearColor& Col, float Thick)
	{
		Hud.DrawLine(Cx, Cy - R, Cx + R, Cy, Col, Thick);
		Hud.DrawLine(Cx + R, Cy, Cx, Cy + R, Col, Thick);
		Hud.DrawLine(Cx, Cy + R, Cx - R, Cy, Col, Thick);
		Hud.DrawLine(Cx - R, Cy, Cx, Cy - R, Col, Thick);
	}

	static void DrawSegmentedBar(
		AHUD& Hud,
		float X,
		float Y,
		float W,
		float H,
		int32 Segments,
		float FillFrac,
		const FLinearColor& FillCol,
		const FLinearColor& EmptyCol,
		float GapPx,
		bool bRightToLeft = false
	)
	{
		const int32 Segs = FMath::Max(1, Segments);
		const float SegW = (W - GapPx * static_cast<float>(Segs - 1)) / static_cast<float>(Segs);
		const float Clamped = FMath::Clamp(FillFrac, 0.0f, 1.0f);
		const int32 LitCount = FMath::Clamp(FMath::RoundToInt(Clamped * static_cast<float>(Segs)), 0, Segs);
		for (int32 i = 0; i < Segs; ++i)
		{
			const int32 LogicalIdx = bRightToLeft ? (Segs - 1 - i) : i;
			const float Sx = X + static_cast<float>(i) * (SegW + GapPx);
			Hud.DrawRect((LogicalIdx < LitCount) ? FillCol : EmptyCol, Sx, Y, SegW, H);
		}
	}

	static void DrawOwnShipIcon(AHUD& Hud, float Cx, float Cy, float Scale, const FLinearColor& Col)
	{
		const float T = FMath::Max(1.5f, 1.9f * Scale);
		// Sleek top-down delta fighter silhouette matching hud-r3-flight.png
		const FVector2D Nose(Cx, Cy - 17.0f * Scale);
		const FVector2D MidL(Cx - 4.5f * Scale, Cy - 3.0f * Scale);
		const FVector2D MidR(Cx + 4.5f * Scale, Cy - 3.0f * Scale);
		const FVector2D WingL(Cx - 13.5f * Scale, Cy + 12.0f * Scale);
		const FVector2D WingR(Cx + 13.5f * Scale, Cy + 12.0f * Scale);
		const FVector2D TailL(Cx - 4.0f * Scale, Cy + 8.5f * Scale);
		const FVector2D TailR(Cx + 4.0f * Scale, Cy + 8.5f * Scale);
		const FVector2D TailC(Cx, Cy + 6.0f * Scale);

		Hud.DrawLine(Nose.X, Nose.Y, MidL.X, MidL.Y, Col, T);
		Hud.DrawLine(MidL.X, MidL.Y, WingL.X, WingL.Y, Col, T);
		Hud.DrawLine(WingL.X, WingL.Y, TailL.X, TailL.Y, Col, T);
		Hud.DrawLine(TailL.X, TailL.Y, TailC.X, TailC.Y, Col, T);
		Hud.DrawLine(TailC.X, TailC.Y, TailR.X, TailR.Y, Col, T);
		Hud.DrawLine(TailR.X, TailR.Y, WingR.X, WingR.Y, Col, T);
		Hud.DrawLine(WingR.X, WingR.Y, MidR.X, MidR.Y, Col, T);
		Hud.DrawLine(MidR.X, MidR.Y, Nose.X, Nose.Y, Col, T);
		// Cockpit canopy spine
		Hud.DrawLine(Cx, Cy - 9.0f * Scale, Cx, Cy + 1.0f * Scale, FLinearColor(Col.R, Col.G, Col.B, 0.72f), T * 0.7f);
	}

	static void DrawMissileIcon(AHUD& Hud, float Cx, float Cy, float R, const FLinearColor& Col)
	{
		const float T = FMath::Max(1.2f, R * 0.14f);
		Hud.DrawLine(Cx, Cy - R * 0.62f, Cx - R * 0.24f, Cy - R * 0.10f, Col, T);
		Hud.DrawLine(Cx, Cy - R * 0.62f, Cx + R * 0.24f, Cy - R * 0.10f, Col, T);
		Hud.DrawLine(Cx - R * 0.24f, Cy - R * 0.10f, Cx - R * 0.24f, Cy + R * 0.44f, Col, T);
		Hud.DrawLine(Cx + R * 0.24f, Cy - R * 0.10f, Cx + R * 0.24f, Cy + R * 0.44f, Col, T);
		Hud.DrawLine(Cx - R * 0.24f, Cy + R * 0.22f, Cx - R * 0.46f, Cy + R * 0.56f, Col, T);
		Hud.DrawLine(Cx + R * 0.24f, Cy + R * 0.22f, Cx + R * 0.46f, Cy + R * 0.56f, Col, T);
		Hud.DrawLine(Cx - R * 0.24f, Cy + R * 0.44f, Cx + R * 0.24f, Cy + R * 0.44f, Col, T);
	}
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
	using namespace CarrierHudDraw;

	UFont* HudFont = GetCondensedFont();
	if (!HudFont)
	{
		HudFont = Font;
	}

	const int32 CarrierTeam = (LockedSubsystem.Team == 1 || LockedSubsystem.Team == 2)
		? static_cast<int32>(LockedSubsystem.Team)
		: ((Pawn->GetLocalTeam() == 2) ? 1 : 2);
	const bool bBastion = (CarrierTeam == 2);
	TArray<FDisplayedRemoteShip> Subsystems;
	Pawn->GatherCarrierSubsystems(CarrierTeam, Subsystems);

	const float HoloX = HoloOrigin.X;
	const float HoloY = HoloOrigin.Y;
	const float HoloW = HoloSize.X;

	const float TimeSec = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
	const float Pulse = 0.72f + 0.28f * FMath::Sin(TimeSec * 5.2f);

	const bool bHostile = (CarrierTeam != Pawn->GetLocalTeam());
	const FLinearColor TeamAccent = bBastion ? BastionRed : AuroraBlue;
	const FLinearColor RuleCol(0.56f, 0.78f, 0.74f, 0.36f);

	const FCarrierAssaultHud& Battle = Pawn->GetAssaultHud();
	const bool bCoreUnlockedHint = (CarrierTeam == 1 || CarrierTeam == 2)
		? (Battle.bCoreUnlocked[CarrierTeam] || Pawn->IsCarrierCoreUnlocked(static_cast<uint8>(CarrierTeam)))
		: false;
	const FCarrierCutawayState Cutaway = BuildCarrierCutawayState(
		bBastion,
		Subsystems,
		LockedSubsystem.EntityId,
		Pawn->GetLockedTargetId(),
		Pawn->GetMissileLockProgress(),
		Pawn->IsMissileLocked(),
		Pawn->GetTorpedoAmmo(),
		bCoreUnlockedHint
	);

	// Subtle backing gradient panel (translucent dark navy so hologram and counts pop cleanly)
	DrawRect(FLinearColor(0.012f, 0.024f, 0.036f, 0.34f), HoloX - 10.0f * S, HoloY - 8.0f * S, HoloW + 20.0f * S, HoloSize.Y + 14.0f * S);

	// Row 1: ◇ BASTION  / HOSTILE CARRIER ————————  9/12 EXT
	const float HeaderY = HoloY;
	DrawDiamondOutline(*this, HoloX + 6.0f * S, HeaderY + 10.0f * S, 5.0f * S, TeamAccent, 1.8f * S);
	const FString ShipName = bBastion ? TEXT("BASTION") : TEXT("AURORA");
	const FString RoleText = bHostile ? TEXT("/ HOSTILE CARRIER") : TEXT("/ FRIENDLY CARRIER");
	const float NamePt = 19.0f * S;
	const float RolePt = 12.5f * S;
	DrawHudText(Canvas, HudFont, ShipName, HoloX + 18.0f * S, HeaderY, NamePt, FName(TEXT("Bold")), TeamAccent);

	float TmpH = 0.0f;
	const float NameW = MeasureFontText(Canvas, HudFont, ShipName, NamePt, FName(TEXT("Bold")), TmpH);
	const float RoleX = HoloX + 28.0f * S + NameW;
	DrawHudText(Canvas, HudFont, RoleText, RoleX, HeaderY + 5.0f * S, RolePt, FName(TEXT("SemiBold")), MintDim);

	const int32 OuterTotal = FMath::Max(CarrierCutawayOuterCount, Cutaway.OuterSeenCount);
	const FString ExtBadge = Cutaway.bCoreUnlocked
		? TEXT("CORE EXPOSED")
		: (Cutaway.OuterSeenCount > 0
			? FString::Printf(TEXT("%d/%d EXT"), Cutaway.OuterAliveCount, OuterTotal)
			: FString::Printf(TEXT("--/%d EXT"), CarrierCutawayOuterCount));
	const FLinearColor BadgeCol = Cutaway.bCoreUnlocked ? WarnAmber : MintBright;
	DrawHudText(Canvas, HudFont, ExtBadge, HoloX + HoloW, HeaderY + 1.0f * S, 17.0f * S, FName(TEXT("Bold")), BadgeCol, EAlignH::Right);

	const float RoleW = MeasureFontText(Canvas, HudFont, RoleText, RolePt, FName(TEXT("SemiBold")), TmpH);
	const float BadgeW = MeasureFontText(Canvas, HudFont, ExtBadge, 17.0f * S, FName(TEXT("Bold")), TmpH);
	const float RuleStartX = RoleX + RoleW + 10.0f * S;
	const float RuleEndX = HoloX + HoloW - BadgeW - 10.0f * S;
	if (RuleStartX < RuleEndX)
	{
		DrawLine(RuleStartX, HeaderY + 11.0f * S, RuleEndX, HeaderY + 11.0f * S, RuleCol, 1.1f * S);
	}

	// Row 2: ENG 4/4    TUR 3/6    SHD 2/2          🔒 CORE LOCKED
	const float StripY = HeaderY + 26.0f * S;
	const float StripPt = 13.5f * S;
	auto DrawCountPair = [&](const TCHAR* Label, int32 Alive, int32 Total, float StartX)
	{
		DrawHudText(Canvas, HudFont, Label, StartX, StripY, StripPt, FName(TEXT("SemiBold")), MintDim);
		const float Lw = MeasureFontText(Canvas, HudFont, Label, StripPt, FName(TEXT("SemiBold")), TmpH);
		const FString ValStr = (Cutaway.OuterSeenCount > 0)
			? FString::Printf(TEXT(" %d/%d"), Alive, Total)
			: FString::Printf(TEXT(" --/%d"), Total);
		DrawHudText(Canvas, HudFont, ValStr, StartX + Lw + 2.0f * S, StripY, StripPt, FName(TEXT("Bold")), (Alive > 0) ? MintBright : MintDim);
	};
	DrawCountPair(TEXT("ENG"), Cutaway.EngAlive, Cutaway.EngTotal, HoloX);
	DrawCountPair(TEXT("TUR"), Cutaway.TurAlive, Cutaway.TurTotal, HoloX + HoloW * 0.21f);
	DrawCountPair(TEXT("SHD"), Cutaway.ShdAlive, Cutaway.ShdTotal, HoloX + HoloW * 0.42f);

	const FString CoreLockLabel = Cutaway.bCoreUnlocked ? TEXT("CORE EXPOSED") : TEXT("CORE LOCKED");
	const FLinearColor CoreLockCol = Cutaway.bCoreUnlocked ? WarnAmber : MintDim;
	const float CoreLblW = MeasureFontText(Canvas, HudFont, CoreLockLabel, 12.5f * S, FName(TEXT("SemiBold")), TmpH);
	DrawHudText(Canvas, HudFont, CoreLockLabel, HoloX + HoloW, StripY + 1.0f * S, 12.5f * S, FName(TEXT("SemiBold")), CoreLockCol, EAlignH::Right);
	DrawLockGlyph(*this, HoloX + HoloW - CoreLblW - 11.0f * S, StripY + 8.0f * S, 9.5f * S, CoreLockCol, Cutaway.bCoreUnlocked);

	// Row 3: Exact side-profile hologram sprite (HologramBastion.png 880x162 / HologramAurora.png 880x145)
	const FCarrierHullBoundsM& HullBounds = bBastion ? BastionHullBoundsM : AuroraHullBoundsM;
	const float SpriteW = HoloW;
	const float SpriteH = SpriteW / HullBounds.SpriteAspect;
	const float SpriteX = HoloX;
	const float SpriteY = StripY + 26.0f * S;

	if (UTexture2D* HoloTex = GetCarrierHoloTexture(bBastion))
	{
		if (HoloTex->GetResource())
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
				FLinearColor(0.84f, 1.0f, 0.94f, 0.96f),
				BLEND_Translucent
			);
		}
	}

	// Live subsystem markers projected from exact carrier local X/Z bounding box (NO hardcoded sprite sockets)
	for (int32 Idx = 0; Idx < Cutaway.Nodes.Num(); ++Idx)
	{
		const FCarrierCutawayNode& Node = Cutaway.Nodes[Idx];
		const float Px = SpriteX + Node.SpriteUv.X * SpriteW;
		const float Py = SpriteY + Node.SpriteUv.Y * SpriteH;
		const bool bIsCore = (Idx == Cutaway.CoreNodeIndex);
		const bool bIsEngine = (Node.EntityKind == Engine);
		const bool bIsShield = (Node.EntityKind == ShieldGen);

		if (Node.State == ECarrierCutawayNodeState::Locked)
		{
			// Core locked: mint diamond with padlock glyph
			const float R = 10.5f * S;
			DrawFilledDiamond(Canvas, Px, Py, R, FLinearColor(0.03f, 0.08f, 0.11f, 0.88f));
			DrawDiamondOutline(*this, Px, Py, R, Mint, 1.6f * S);
			DrawLockGlyph(*this, Px, Py, 8.5f * S, MintBright, false);
		}
		else if (Node.State == ECarrierCutawayNodeState::Destroyed)
		{
			// Destroyed: crossed circle (⊗)
			const float R = 6.2f * S;
			DrawFilledDisc(Canvas, Px, Py, R, FLinearColor(0.03f, 0.05f, 0.07f, 0.88f), FLinearColor(0.03f, 0.05f, 0.07f, 0.88f), 16);
			DrawEllipseOutline(Px, Py, R, R, 16, FLinearColor(0.84f, 0.90f, 0.92f, 0.82f), 1.3f * S);
			const float C = R * 0.56f;
			DrawLine(Px - C, Py - C, Px + C, Py + C, MintBright, 1.4f * S);
			DrawLine(Px + C, Py - C, Px - C, Py + C, MintBright, 1.4f * S);
		}
		else if (Node.State == ECarrierCutawayNodeState::Shielded)
		{
			// Shielded turret/engine while any same-team shield emitter is alive: distinct cyan
			const FLinearColor ShieldCyan(0.20f, 0.88f, 1.0f, 0.92f);
			if (bIsEngine)
			{
				DrawRect(FLinearColor(ShieldCyan.R, ShieldCyan.G, ShieldCyan.B, 0.72f), Px - 5.5f * S, Py - 2.8f * S, 11.0f * S, 5.6f * S);
				DrawRect(MintBright, Px - 1.2f * S, Py - 1.2f * S, 2.4f * S, 2.4f * S);
			}
			else
			{
				const float R = 7.2f * S;
				DrawFilledDiamond(Canvas, Px, Py, R, FLinearColor(ShieldCyan.R, ShieldCyan.G, ShieldCyan.B, 0.24f));
				DrawDiamondOutline(*this, Px, Py, R, ShieldCyan, 1.6f * S);
			}
			if (Node.bSelected)
			{
				const float R = 10.5f * S;
				DrawDiamondOutline(*this, Px, Py, R, ShieldCyan, 1.8f * S);
				DrawLine(Px, Py - R - 2.0f * S, Px, SpriteY - 6.0f * S, FLinearColor(ShieldCyan.R, ShieldCyan.G, ShieldCyan.B, 0.70f), 1.1f * S);
			}
		}
		else if (Node.bSelected)
		{
			// Selected: highlighted bright diamond with outer ring + upward vertical leader tick
			const float R = 10.5f * S;
			DrawFilledDiamond(Canvas, Px, Py, R, FLinearColor(TeamAccent.R, TeamAccent.G, TeamAccent.B, 0.35f + 0.15f * Pulse));
			DrawDiamondOutline(*this, Px, Py, R, MintBright, 2.0f * S);
			DrawDiamondOutline(*this, Px, Py, (R + 3.0f * S) * (0.94f + 0.08f * Pulse), TeamAccent, 1.4f * S);
			DrawRect(MintBright, Px - 2.2f * S, Py - 2.2f * S, 4.4f * S, 4.4f * S);
			DrawLine(Px, Py - R - 2.0f * S, Px, SpriteY - 6.0f * S, FLinearColor(MintBright.R, MintBright.G, MintBright.B, 0.65f), 1.1f * S);
		}
		else if (bIsCore)
		{
			// Core unlocked & alive: pulsing amber/red target diamond
			const float R = (10.5f + 1.5f * Pulse) * S;
			DrawFilledDiamond(Canvas, Px, Py, R, FLinearColor(WarnAmber.R, WarnAmber.G, WarnAmber.B, 0.36f * Pulse));
			DrawDiamondOutline(*this, Px, Py, R, WarnAmber, 1.9f * S);
			DrawRect(WarnAmber, Px - 2.4f * S, Py - 2.4f * S, 4.8f * S, 4.8f * S);
		}
		else if (bIsEngine)
		{
			// Alive aft engine: crisp red rectangular thruster block matching mockup stern
			DrawRect(FLinearColor(TeamAccent.R, TeamAccent.G, TeamAccent.B, 0.88f), Px - 5.5f * S, Py - 2.8f * S, 11.0f * S, 5.6f * S);
			DrawRect(MintBright, Px - 1.2f * S, Py - 1.2f * S, 2.4f * S, 2.4f * S);
		}
		else if (bIsShield)
		{
			// Alive shield generator: red circle with inner square
			const float R = 6.5f * S;
			DrawFilledDisc(Canvas, Px, Py, R, FLinearColor(TeamAccent.R, TeamAccent.G, TeamAccent.B, 0.28f), FLinearColor(TeamAccent.R, TeamAccent.G, TeamAccent.B, 0.10f), 16);
			DrawEllipseOutline(Px, Py, R, R, 16, TeamAccent, 1.6f * S);
			DrawRect(TeamAccent, Px - 2.2f * S, Py - 2.2f * S, 4.4f * S, 4.4f * S);
		}
		else
		{
			// Alive turret: red diamond with inner dot
			const float R = 7.2f * S;
			DrawFilledDiamond(Canvas, Px, Py, R, FLinearColor(TeamAccent.R, TeamAccent.G, TeamAccent.B, 0.26f));
			DrawDiamondOutline(*this, Px, Py, R, TeamAccent, 1.6f * S);
			DrawRect(TeamAccent, Px - 1.8f * S, Py - 1.8f * S, 3.6f * S, 3.6f * S);
		}
	}

	// Row 4: HULL 100% [10-seg bar]      SHIELD 74% [10-seg bar]
	const float FooterY = SpriteY + SpriteH + 22.0f * S;
	const float FootPt = 13.0f * S;
	const FLinearColor BarEmpty(0.45f, 0.56f, 0.58f, 0.34f);

	DrawHudText(Canvas, HudFont, TEXT("HULL"), HoloX, FooterY, FootPt, FName(TEXT("SemiBold")), MintDim);
	DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d%%"), Cutaway.HullPct), HoloX + 38.0f * S, FooterY, FootPt, FName(TEXT("Bold")), MintBright);
	DrawSegmentedBar(*this, HoloX + 82.0f * S, FooterY + 4.5f * S, HoloW * 0.27f, 6.0f * S, 10, Cutaway.HullPct / 100.0f, TeamAccent, BarEmpty, 2.2f * S);

	const float ShdColX = HoloX + HoloW * 0.53f;
	DrawHudText(Canvas, HudFont, TEXT("SHIELD"), ShdColX, FooterY, FootPt, FName(TEXT("SemiBold")), MintDim);
	DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d%%"), Cutaway.ShieldPct), ShdColX + 48.0f * S, FooterY, FootPt, FName(TEXT("Bold")), MintBright);
	DrawSegmentedBar(*this, ShdColX + 88.0f * S, FooterY + 4.5f * S, HoloW - (ShdColX - HoloX) - 88.0f * S, 6.0f * S, 10, Cutaway.ShieldPct / 100.0f, TeamAccent, BarEmpty, 2.2f * S);
}

namespace
{
	struct FHudControlsOverlayLayout
	{
		float Scale = 1.0f;
		float RowH = 38.0f;
		float SectionHeaderH = 30.0f;
		float PadX = 36.0f;
		float PadY = 26.0f;
		FHudRect PanelRect;
		FHudRect HeaderRect;
		FHudRect FooterRect;
		FHudRect Columns[3];
		int32 ColumnRowCounts[3] = { 0, 0, 0 };
		int32 TotalRows = 0;
	};

	FHudControlsOverlayLayout HudComputeControlsOverlayLayout(float ViewportW, float ViewportH)
	{
		FHudControlsOverlayLayout Out;
		const float SafeW = FMath::Max(ViewportW, 320.0f);
		const float SafeH = FMath::Max(ViewportH, 240.0f);
		const float LayoutS = FMath::Clamp(SafeH / 1080.0f, 0.70f, 1.80f);
		Out.Scale = LayoutS;

		for (const SpaceArenaKeybinds::FBinding& Entry : SpaceArenaKeybinds::Bindings)
		{
			const int32 CatIdx = static_cast<int32>(Entry.Category);
			if (CatIdx >= 0 && CatIdx < 3)
			{
				++Out.ColumnRowCounts[CatIdx];
				++Out.TotalRows;
			}
		}

		const int32 MaxRows = FMath::Max(1, FMath::Max3(Out.ColumnRowCounts[0], Out.ColumnRowCounts[1], Out.ColumnRowCounts[2]));
		const float MarginX = FMath::Max(20.0f, SafeW * 0.04f);
		const float MarginY = FMath::Max(20.0f, SafeH * 0.05f);
		const float MaxPanelW = FMath::Max(280.0f, SafeW - MarginX * 2.0f);
		const float MaxPanelH = FMath::Max(200.0f, SafeH - MarginY * 2.0f);

		const float PanelW = FMath::Min(MaxPanelW, 1460.0f * LayoutS);
		Out.PadX = FMath::Min(36.0f * LayoutS, PanelW * 0.04f);
		Out.PadY = FMath::Min(26.0f * LayoutS, MaxPanelH * 0.045f);
		const float ColGap = FMath::Min(30.0f * LayoutS, PanelW * 0.03f);
		const float HeaderH = 74.0f * LayoutS;
		const float FooterH = 44.0f * LayoutS;
		Out.SectionHeaderH = 30.0f * LayoutS;

		const float AvailRowsH = FMath::Max(100.0f, MaxPanelH - Out.PadY * 2.0f - HeaderH - FooterH - Out.SectionHeaderH);
		Out.RowH = FMath::Min(38.0f * LayoutS, AvailRowsH / static_cast<float>(MaxRows));

		const float PanelH = FMath::Min(MaxPanelH, Out.PadY * 2.0f + HeaderH + Out.SectionHeaderH + Out.RowH * static_cast<float>(MaxRows) + FooterH);
		const float PanelX = (SafeW - PanelW) * 0.5f;
		const float PanelY = (SafeH - PanelH) * 0.5f;

		Out.PanelRect = FHudRect(PanelX, PanelY, PanelX + PanelW, PanelY + PanelH);
		Out.HeaderRect = FHudRect(PanelX + Out.PadX, PanelY + Out.PadY, PanelX + PanelW - Out.PadX, PanelY + Out.PadY + HeaderH);
		Out.FooterRect = FHudRect(PanelX + Out.PadX, PanelY + PanelH - Out.PadY - FooterH, PanelX + PanelW - Out.PadX, PanelY + PanelH - Out.PadY);

		const float InnerW = PanelW - Out.PadX * 2.0f;
		const float ColW = (InnerW - ColGap * 2.0f) / 3.0f;
		const float BodyTopY = Out.HeaderRect.MaxY;
		const float BodyBottomY = Out.FooterRect.MinY;

		for (int32 ColIdx = 0; ColIdx < 3; ++ColIdx)
		{
			const float ColX = PanelX + Out.PadX + static_cast<float>(ColIdx) * (ColW + ColGap);
			Out.Columns[ColIdx] = FHudRect(ColX, BodyTopY, ColX + ColW, BodyBottomY);
		}

		return Out;
	}

	FLinearColor HudWithAlpha(const FLinearColor& InColor, float AlphaMul)
	{
		return FLinearColor(InColor.R, InColor.G, InColor.B, InColor.A * AlphaMul);
	}

	void HudDrawOutline(AHUD& Hud, float X, float Y, float W, float H, const FLinearColor& Color, float Thickness)
	{
		Hud.DrawLine(X, Y, X + W, Y, Color, Thickness);
		Hud.DrawLine(X + W, Y, X + W, Y + H, Color, Thickness);
		Hud.DrawLine(X + W, Y + H, X, Y + H, Color, Thickness);
		Hud.DrawLine(X, Y + H, X, Y, Color, Thickness);
	}

	float HudMeasureKeyCapWidth(UCanvas* InCanvas, UFont* InFont, const FString& KeyText, float FontPt, float PadX)
	{
		float DummyH = 0.0f;
		const float TextW = CarrierHudDraw::MeasureFontText(InCanvas, InFont, KeyText, FontPt, FName(TEXT("Bold")), DummyH);
		return FMath::Max(FontPt * 1.55f, TextW + PadX * 2.0f);
	}

	void HudDrawKeyCap(
		AHUD& Hud,
		UCanvas* InCanvas,
		UFont* InFont,
		float X,
		float Y,
		float CapW,
		float CapH,
		const FString& KeyText,
		float FontPt,
		float Alpha
	)
	{
		const FLinearColor CapBg(0.022f, 0.056f, 0.074f, 0.90f * Alpha);
		const FLinearColor CapBorder(0.46f, 0.86f, 0.80f, 0.82f * Alpha);
		const FLinearColor CapText = HudWithAlpha(CarrierHudDraw::MintBright, Alpha);

		Hud.DrawRect(CapBg, X, Y, CapW, CapH);
		HudDrawOutline(Hud, X, Y, CapW, CapH, CapBorder, 1.25f);

		float TextH = 0.0f;
		CarrierHudDraw::MeasureFontText(InCanvas, InFont, KeyText, FontPt, FName(TEXT("Bold")), TextH);
		const float TextY = Y + (CapH - TextH) * 0.5f;
		CarrierHudDraw::DrawHudText(InCanvas, InFont, KeyText, X + CapW * 0.5f, TextY, FontPt, FName(TEXT("Bold")), CapText, CarrierHudDraw::EAlignH::Center, false);
	}

	struct FHudKeyHintItem
	{
		TArray<FString> Keys;
		FString Label;
	};

	float HudMeasureHintStripWidth(
		UCanvas* InCanvas,
		UFont* InFont,
		const TArray<FHudKeyHintItem>& Items,
		float FontPt,
		float KeyPadX,
		float KeyGap,
		float KeyToLabelGap,
		float ItemGap,
		float StripPadX
	)
	{
		float TotalW = StripPadX * 2.0f;
		for (int32 Idx = 0; Idx < Items.Num(); ++Idx)
		{
			if (Idx > 0)
			{
				TotalW += ItemGap;
			}
			for (int32 KeyIdx = 0; KeyIdx < Items[Idx].Keys.Num(); ++KeyIdx)
			{
				if (KeyIdx > 0)
				{
					TotalW += KeyGap;
				}
				TotalW += HudMeasureKeyCapWidth(InCanvas, InFont, Items[Idx].Keys[KeyIdx], FontPt, KeyPadX);
			}
			if (!Items[Idx].Label.IsEmpty())
			{
				float DummyH = 0.0f;
				const float LabelW = CarrierHudDraw::MeasureFontText(InCanvas, InFont, Items[Idx].Label, FontPt, FName(TEXT("SemiBold")), DummyH);
				TotalW += KeyToLabelGap + LabelW;
			}
		}
		return TotalW;
	}

	void HudDrawHintStrip(
		AHUD& Hud,
		UCanvas* InCanvas,
		UFont* InFont,
		float X,
		float Y,
		float StripW,
		float StripH,
		const TArray<FHudKeyHintItem>& Items,
		float FontPt,
		float KeyPadX,
		float KeyGap,
		float KeyToLabelGap,
		float ItemGap,
		float StripPadX,
		float Alpha,
		bool bLeftAccentBar = false,
		const FLinearColor& AccentColor = CarrierHudDraw::Mint
	)
	{
		const FLinearColor StripBg(0.012f, 0.025f, 0.040f, 0.74f * Alpha);
		const FLinearColor StripBorder(0.38f, 0.72f, 0.68f, 0.34f * Alpha);
		const FLinearColor LabelCol = HudWithAlpha(AccentColor.Equals(CarrierHudDraw::Mint) ? CarrierHudDraw::MintBright : AccentColor, 0.92f * Alpha);

		Hud.DrawRect(StripBg, X, Y, StripW, StripH);
		HudDrawOutline(Hud, X, Y, StripW, StripH, StripBorder, 1.0f);
		if (bLeftAccentBar)
		{
			Hud.DrawRect(HudWithAlpha(AccentColor, Alpha), X, Y, 2.5f, StripH);
		}

		const float CapH = StripH - 6.0f;
		const float CapY = Y + 3.0f;
		float CursorX = X + StripPadX;

		for (int32 Idx = 0; Idx < Items.Num(); ++Idx)
		{
			if (Idx > 0)
			{
				CursorX += ItemGap;
			}
			for (int32 KeyIdx = 0; KeyIdx < Items[Idx].Keys.Num(); ++KeyIdx)
			{
				if (KeyIdx > 0)
				{
					CursorX += KeyGap;
				}
				const float CapW = HudMeasureKeyCapWidth(InCanvas, InFont, Items[Idx].Keys[KeyIdx], FontPt, KeyPadX);
				HudDrawKeyCap(Hud, InCanvas, InFont, CursorX, CapY, CapW, CapH, Items[Idx].Keys[KeyIdx], FontPt, Alpha);
				CursorX += CapW;
			}
			if (!Items[Idx].Label.IsEmpty())
			{
				CursorX += KeyToLabelGap;
				float LabelH = 0.0f;
				const float LabelW = CarrierHudDraw::MeasureFontText(InCanvas, InFont, Items[Idx].Label, FontPt, FName(TEXT("SemiBold")), LabelH);
				const float LabelY = Y + (StripH - LabelH) * 0.5f;
				CarrierHudDraw::DrawHudText(InCanvas, InFont, Items[Idx].Label, CursorX, LabelY, FontPt, FName(TEXT("SemiBold")), LabelCol, CarrierHudDraw::EAlignH::Left, true);
				CursorX += LabelW;
			}
		}
	}
}

namespace
{
	bool HudTryGetLockedTarget(const ASpaceArenaPawn* Pawn, FDisplayedRemoteShip& OutTarget)
	{
		const int64 LockedId = Pawn->GetLockedTargetId();
		return LockedId >= 0
			&& Pawn->TryGetDisplayedRemoteShip(LockedId, OutTarget)
			&& OutTarget.bAlive
			&& OutTarget.Hp > 0.0f;
	}

	bool HudIsSubsystemTargetLocked(const ASpaceArenaPawn* Pawn)
	{
		FDisplayedRemoteShip Target;
		return HudTryGetLockedTarget(Pawn, Target) && SpaceArenaAssault::IsSubsystem(Target.EntityKind);
	}
}

void ASpaceArenaHud::DrawKeyHints(
	const ASpaceArenaPawn* Pawn,
	UFont* Font,
	float S,
	bool bCarrierAssault,
	bool bCriticalRingWarning,
	const FVector2D& HoloOrigin
)
{
	if (!Pawn || !Canvas)
	{
		return;
	}

	UFont* HudFont = GetCondensedFont();
	if (!HudFont)
	{
		HudFont = Font;
	}
	if (!HudFont)
	{
		return;
	}

	const float W = Canvas->SizeX;
	const float H = Canvas->SizeY;
	const float Cx = W * 0.5f;
	const float Cy = H * 0.5f;

	const float FontPt = FMath::Max(9.0f, 11.5f * S);
	const float KeyPadX = 6.0f * S;
	const float KeyGap = 4.0f * S;
	const float KeyToLabelGap = 6.5f * S;
	const float ItemGap = 14.0f * S;
	const float StripPadX = 8.0f * S;
	const float StripH = 26.0f * S;

	auto DrawStrip = [&](const TArray<FHudKeyHintItem>& Items, float X, float Y, float Alpha, bool bAccent, const FLinearColor& Accent)
	{
		const float StripW = HudMeasureHintStripWidth(Canvas, HudFont, Items, FontPt, KeyPadX, KeyGap, KeyToLabelGap, ItemGap, StripPadX);
		HudDrawHintStrip(*this, Canvas, HudFont, X, Y, StripW, StripH, Items, FontPt, KeyPadX, KeyGap, KeyToLabelGap, ItemGap, StripPadX, Alpha, bAccent, Accent);
	};
	auto MeasureStrip = [&](const TArray<FHudKeyHintItem>& Items)
	{
		return HudMeasureHintStripWidth(Canvas, HudFont, Items, FontPt, KeyPadX, KeyGap, KeyToLabelGap, ItemGap, StripPadX);
	};

	// Persistent legend: the essentials stay on screen so nobody has to memorize the bindings.
	{
		const TArray<FHudKeyHintItem> Legend = {
			{ { FString(TEXT("W/S")) }, FString(TEXT("THROTTLE")) },
			{ { FString(TEXT("A/D")) }, FString(TEXT("STRAFE")) },
			{ { FString(TEXT("Q/E")) }, FString(TEXT("ROLL")) },
			{ { FString(TEXT("SHIFT")) }, FString(TEXT("BOOST")) },
			{ { FString(TEXT("LMB")) }, FString(TEXT("GUNS")) },
			{ { FString(TEXT("RMB")) }, FString(TEXT("MISSILE")) },
			{ { FString(TEXT("H")) }, FString(TEXT("NEAREST TARGET")) },
			{ { FString(TEXT("F1")) }, FString(TEXT("ALL CONTROLS")) },
		};
		const float LegendW = MeasureStrip(Legend);
		DrawStrip(Legend, FMath::Max(8.0f * S, Cx - LegendW * 0.5f), H - StripH - 10.0f * S, 0.9f, true, CarrierHudDraw::Mint);
	}

	if (Pawn->IsLocalDead() || (!bCarrierAssault && Pawn->IsOutOfBounds()))
	{
		return;
	}

	const float WingHintY = Cy + 104.0f * S;
	FDisplayedRemoteShip Target;
	const bool bHasTarget = HudTryGetLockedTarget(Pawn, Target);
	const bool bSubsystemTarget = bHasTarget && SpaceArenaAssault::IsSubsystem(Target.EntityKind);

	// Left wing (speed block): match speed while chasing a craft.
	if (bHasTarget && !bSubsystemTarget && !Pawn->IsMatchingTargetSpeed() && !Pawn->IsAutoMatchSpeed())
	{
		const TArray<FHudKeyHintItem> Items = { { { FString(TEXT("M")) }, FString(TEXT("MATCH SPEED")) } };
		DrawStrip(Items, FMath::Max(16.0f * S, Cx - 262.0f * S - MeasureStrip(Items)), WingHintY, 1.0f, true, CarrierHudDraw::Mint);
	}

	// Right wing (weapons block): fire cue once locked, target pickers when nothing is selected.
	if (Pawn->IsMissileLocked())
	{
		const bool bTorpWing = bCarrierAssault && Pawn->GetSelectedSecondary() == ESecondary::Torpedo;
		const TArray<FHudKeyHintItem> Items = { { { FString(TEXT("RMB")) }, FString(bTorpWing ? TEXT("FIRE TORPEDO") : TEXT("FIRE MISSILE")) } };
		DrawStrip(Items, FMath::Min(W - MeasureStrip(Items) - 16.0f * S, Cx + 262.0f * S), WingHintY, 1.0f, true, CarrierHudDraw::WarnAmber);
	}
	else if (!bHasTarget)
	{
		const TArray<FHudKeyHintItem> Items = {
			{ { FString(TEXT("H")) }, FString(TEXT("NEAREST HOSTILE")) },
			{ { FString(TEXT("Y")) }, FString(TEXT("TARGET IN RETICLE")) },
		};
		DrawStrip(Items, FMath::Min(W - MeasureStrip(Items) - 16.0f * S, Cx + 262.0f * S), WingHintY, 1.0f, false, CarrierHudDraw::Mint);
	}

	if (!bCarrierAssault)
	{
		return;
	}

	if (Pawn->GetMissileWarningTimer() > 0.01f)
	{
		const TArray<FHudKeyHintItem> Items = { { { FString(TEXT("B")) }, FString(TEXT("TARGET THREAT")) } };
		DrawStrip(Items, Cx - MeasureStrip(Items) * 0.5f, Cy - 318.0f * S, 1.0f, true, CarrierHudDraw::WarnAmber);
	}

	float ShieldQuads[4] = {};
	const bool bShieldsDamaged = Pawn->GetOwnShieldQuads(ShieldQuads)
		&& FMath::Min(FMath::Min(ShieldQuads[0], ShieldQuads[1]), FMath::Min(ShieldQuads[2], ShieldQuads[3])) < 0.7f;
	if (bShieldsDamaged)
	{
		const TArray<FHudKeyHintItem> Items = {
			{ { FString(TEXT("ARROWS")) }, FString(TEXT("SHIELDS")) },
			{ { FString(TEXT("BACKSPACE")) }, FString(TEXT("EQUALIZE")) },
		};
		// Drop below the SHIELD DOWN / HULL CRITICAL lines instead of covering them.
		const float ShieldHintY = Cy + 258.0f * S + (bCriticalRingWarning ? 48.0f * S : 0.0f);
		DrawStrip(Items, Cx - MeasureStrip(Items) * 0.5f, ShieldHintY, 1.0f, false, CarrierHudDraw::Mint);
	}

	// Above the enemy carrier schematic (space reserved by SchematicHintPad).
	if (bSubsystemTarget)
	{
		const TArray<FHudKeyHintItem> Items = { { { FString(TEXT("R")) }, FString(TEXT("NEXT SUBSYSTEM")) } };
		const float StripW = MeasureStrip(Items);
		const float SubHintX = FMath::Clamp(HoloOrigin.X, 16.0f * S, W - StripW - 16.0f * S);
		const float SubHintY = FMath::Max(16.0f * S, HoloOrigin.Y - StripH - 8.0f * S);
		DrawStrip(Items, SubHintX, SubHintY, 1.0f, false, CarrierHudDraw::Mint);
	}
}

void ASpaceArenaHud::DrawControlsOverlay(const ASpaceArenaPawn* Pawn, UFont* Font)
{
	using namespace CarrierHudDraw;

	if (!Pawn || !Canvas)
	{
		return;
	}

	UFont* HudFont = GetCondensedFont();
	if (!HudFont)
	{
		HudFont = Font;
	}
	if (!HudFont)
	{
		return;
	}

	const float W = Canvas->SizeX;
	const float H = Canvas->SizeY;
	const FHudControlsOverlayLayout Layout = HudComputeControlsOverlayLayout(W, H);
	const float LS = Layout.Scale;

	// Full-screen dim backdrop.
	DrawRect(FLinearColor(0.008f, 0.015f, 0.025f, 0.80f), 0.0f, 0.0f, W, H);

	const float PanelW = Layout.PanelRect.MaxX - Layout.PanelRect.MinX;
	const float PanelH = Layout.PanelRect.MaxY - Layout.PanelRect.MinY;
	DrawRect(FLinearColor(0.016f, 0.032f, 0.048f, 0.96f), Layout.PanelRect.MinX, Layout.PanelRect.MinY, PanelW, PanelH);
	HudDrawOutline(*this, Layout.PanelRect.MinX, Layout.PanelRect.MinY, PanelW, PanelH, FLinearColor(0.32f, 0.64f, 0.60f, 0.58f), 1.5f);

	// Corner L-brackets matching the tactical console style.
	const float BracketLen = 16.0f * LS;
	DrawLine(Layout.PanelRect.MinX, Layout.PanelRect.MinY, Layout.PanelRect.MinX + BracketLen, Layout.PanelRect.MinY, MintBright, 2.2f);
	DrawLine(Layout.PanelRect.MinX, Layout.PanelRect.MinY, Layout.PanelRect.MinX, Layout.PanelRect.MinY + BracketLen, MintBright, 2.2f);
	DrawLine(Layout.PanelRect.MaxX - BracketLen, Layout.PanelRect.MaxY, Layout.PanelRect.MaxX, Layout.PanelRect.MaxY, MintBright, 2.2f);
	DrawLine(Layout.PanelRect.MaxX, Layout.PanelRect.MaxY - BracketLen, Layout.PanelRect.MaxX, Layout.PanelRect.MaxY, MintBright, 2.2f);

	// Header.
	const FString ModeEyebrow = Pawn->IsCarriersAssault() ? TEXT("/// CARRIER ASSAULT") : TEXT("/// SPACE ARENA");
	DrawHudText(Canvas, HudFont, ModeEyebrow, Layout.HeaderRect.MinX, Layout.HeaderRect.MinY, 11.5f * LS, FName(TEXT("SemiBold")), Mint);
	DrawHudText(Canvas, HudFont, TEXT("CONTROLS / KEYBINDS"), Layout.HeaderRect.MinX, Layout.HeaderRect.MinY + 18.0f * LS, 26.0f * LS, FName(TEXT("Bold")), MintBright);
	DrawHudText(Canvas, HudFont, TEXT("MATCH IN PROGRESS"), Layout.HeaderRect.MaxX, Layout.HeaderRect.MinY + 24.0f * LS, 12.5f * LS, FName(TEXT("Bold")), WarnAmber, EAlignH::Right);
	DrawLine(Layout.HeaderRect.MinX, Layout.HeaderRect.MaxY - 6.0f * LS, Layout.HeaderRect.MaxX, Layout.HeaderRect.MaxY - 6.0f * LS, MintHair, 1.2f);

	// Three columns grouped by SpaceArenaKeybinds::ECategory.
	const float SecTitlePt = 13.5f * LS;
	const float ActionPt = FMath::Max(9.5f, 12.5f * LS);
	const float KeyPt = FMath::Max(8.5f, 11.0f * LS);
	const float KeyPadX = 6.5f * LS;
	const float CapH = FMath::Min(Layout.RowH - 8.0f * LS, 23.0f * LS);
	const FLinearColor ActionCol(0.88f, 0.95f, 0.96f, 0.95f);
	const FLinearColor RowRuleCol(0.32f, 0.58f, 0.56f, 0.20f);

	for (int32 ColIdx = 0; ColIdx < 3; ++ColIdx)
	{
		const SpaceArenaKeybinds::ECategory Cat = static_cast<SpaceArenaKeybinds::ECategory>(ColIdx);
		const FHudRect& ColRect = Layout.Columns[ColIdx];

		const FString SecTitle(SpaceArenaKeybinds::CategoryTitle(Cat));
		float TitleH = 0.0f;
		const float TitleW = MeasureFontText(Canvas, HudFont, SecTitle, SecTitlePt, FName(TEXT("Bold")), TitleH);
		const float TitleY = ColRect.MinY + (Layout.SectionHeaderH - TitleH) * 0.5f;
		DrawHudText(Canvas, HudFont, SecTitle, ColRect.MinX, TitleY, SecTitlePt, FName(TEXT("Bold")), Mint);

		const float RuleStartX = ColRect.MinX + TitleW + 10.0f * LS;
		if (RuleStartX < ColRect.MaxX)
		{
			DrawLine(RuleStartX, ColRect.MinY + Layout.SectionHeaderH * 0.5f, ColRect.MaxX, ColRect.MinY + Layout.SectionHeaderH * 0.5f, MintHair, 1.0f);
		}

		int32 RowIdx = 0;
		for (const SpaceArenaKeybinds::FBinding& Binding : SpaceArenaKeybinds::Bindings)
		{
			if (Binding.Category != Cat)
			{
				continue;
			}

			const float RowTop = ColRect.MinY + Layout.SectionHeaderH + static_cast<float>(RowIdx) * Layout.RowH;
			const FString ActionStr(SpaceArenaKeybinds::ActionForMode(Binding, Pawn->IsCarriersAssault()));
			const FString KeysStr(Binding.Keys);

			float ActionH = 0.0f;
			MeasureFontText(Canvas, HudFont, ActionStr, ActionPt, FName(TEXT("SemiBold")), ActionH);
			DrawHudText(Canvas, HudFont, ActionStr, ColRect.MinX, RowTop + (Layout.RowH - ActionH) * 0.5f, ActionPt, FName(TEXT("SemiBold")), ActionCol);

			const float CapW = HudMeasureKeyCapWidth(Canvas, HudFont, KeysStr, KeyPt, KeyPadX);
			const float CapX = FMath::Max(ColRect.MinX, ColRect.MaxX - CapW);
			const float CapY = RowTop + (Layout.RowH - CapH) * 0.5f;
			HudDrawKeyCap(*this, Canvas, HudFont, CapX, CapY, CapW, CapH, KeysStr, KeyPt, 1.0f);

			DrawLine(ColRect.MinX, RowTop + Layout.RowH - 1.0f, ColRect.MaxX, RowTop + Layout.RowH - 1.0f, RowRuleCol, 1.0f);
			++RowIdx;
		}
	}

	// Footer.
	DrawLine(Layout.FooterRect.MinX, Layout.FooterRect.MinY + 4.0f * LS, Layout.FooterRect.MaxX, Layout.FooterRect.MinY + 4.0f * LS, MintHair, 1.2f);
	const FString FooterText(TEXT("READ-ONLY REFERENCE · F1 CLOSE CONTROLS"));
	float FooterH = 0.0f;
	MeasureFontText(Canvas, HudFont, FooterText, 12.0f * LS, FName(TEXT("SemiBold")), FooterH);
	const float FooterCx = (Layout.FooterRect.MinX + Layout.FooterRect.MaxX) * 0.5f;
	const float FooterTextY = Layout.FooterRect.MinY + 6.0f * LS + (Layout.FooterRect.MaxY - (Layout.FooterRect.MinY + 6.0f * LS) - FooterH) * 0.5f;
	DrawHudText(Canvas, HudFont, FooterText, FooterCx, FooterTextY, 12.0f * LS, FName(TEXT("SemiBold")), MintDim, EAlignH::Center);
}

void FSpaceArenaObjectiveToastTracker::Reset()
{
	AliveBaseline.Reset();
	for (int32 TeamIdx = 0; TeamIdx < 3; ++TeamIdx)
	{
		bCoreExposedBaselineSeen[TeamIdx] = false;
		bCoreExposedBaseline[TeamIdx] = false;
	}
	bWasRoundFrozen = false;
	ActiveToasts.Reset();
}

void FSpaceArenaObjectiveToastTracker::Update(
	const TArray<FSpaceArenaObjectiveSnapshot>& Snapshots,
	int32 LocalTeam,
	bool bRoundFrozen,
	const bool bCoreUnlockedHint[3],
	float TimeSec
)
{
	// Prune expired or time-rewound toasts.
	for (int32 Idx = ActiveToasts.Num() - 1; Idx >= 0; --Idx)
	{
		const float Age = TimeSec - ActiveToasts[Idx].CreatedTimeSec;
		if (Age < 0.0f || Age >= ToastDurationSec)
		{
			ActiveToasts.RemoveAt(Idx);
		}
	}

	if (bRoundFrozen)
	{
		AliveBaseline.Reset();
		for (int32 TeamIdx = 0; TeamIdx < 3; ++TeamIdx)
		{
			bCoreExposedBaselineSeen[TeamIdx] = false;
			bCoreExposedBaseline[TeamIdx] = false;
		}
		ActiveToasts.Reset();
		bWasRoundFrozen = true;
		return;
	}

	if (bWasRoundFrozen)
	{
		bWasRoundFrozen = false;
	}

	// Detect round reset via any tracked subsystem returning false -> true.
	bool bRoundResetDetected = false;
	for (const FSpaceArenaObjectiveSnapshot& Snap : Snapshots)
	{
		if (!SpaceArenaAssault::IsSubsystem(Snap.Kind) || (Snap.Team != 1 && Snap.Team != 2))
		{
			continue;
		}
		if (const bool* PrevAlive = AliveBaseline.Find(Snap.EntityId))
		{
			if (!(*PrevAlive) && Snap.bAlive)
			{
				bRoundResetDetected = true;
				break;
			}
		}
	}

	int32 ShieldGenCount[3] = { 0, 0, 0 };
	int32 ShieldGenAlive[3] = { 0, 0, 0 };
	int32 EngineCount[3] = { 0, 0, 0 };
	int32 EngineAlive[3] = { 0, 0, 0 };
	for (const FSpaceArenaObjectiveSnapshot& Snap : Snapshots)
	{
		if (Snap.Team != 1 && Snap.Team != 2)
		{
			continue;
		}
		if (Snap.Kind == SpaceArenaAssault::ShieldGen)
		{
			ShieldGenCount[Snap.Team] += 1;
			if (Snap.bAlive)
			{
				ShieldGenAlive[Snap.Team] += 1;
			}
		}
		else if (Snap.Kind == SpaceArenaAssault::Engine)
		{
			EngineCount[Snap.Team] += 1;
			if (Snap.bAlive)
			{
				EngineAlive[Snap.Team] += 1;
			}
		}
	}

	auto IsCoreExposedNow = [&](int32 TeamIdx)
	{
		const bool bAllGatesSeen = ShieldGenCount[TeamIdx] >= CarrierExpectedShields && EngineCount[TeamIdx] >= CarrierExpectedEngines;
		return (bAllGatesSeen && ShieldGenAlive[TeamIdx] == 0 && EngineAlive[TeamIdx] == 0) || bCoreUnlockedHint[TeamIdx];
	};
	auto HasCoreGateBaseline = [&](int32 TeamIdx)
	{
		const bool bAllGatesSeen = ShieldGenCount[TeamIdx] >= CarrierExpectedShields && EngineCount[TeamIdx] >= CarrierExpectedEngines;
		return ShieldGenAlive[TeamIdx] > 0 || EngineAlive[TeamIdx] > 0 || bAllGatesSeen || bCoreUnlockedHint[TeamIdx];
	};

	if (bRoundResetDetected)
	{
		AliveBaseline.Reset();
		ActiveToasts.Reset();
		for (int32 TeamIdx = 0; TeamIdx < 3; ++TeamIdx)
		{
			bCoreExposedBaselineSeen[TeamIdx] = false;
			bCoreExposedBaseline[TeamIdx] = false;
		}
		for (const FSpaceArenaObjectiveSnapshot& Snap : Snapshots)
		{
			if (SpaceArenaAssault::IsSubsystem(Snap.Kind) && (Snap.Team == 1 || Snap.Team == 2))
			{
				AliveBaseline.Add(Snap.EntityId, Snap.bAlive);
			}
		}
		for (int32 TeamIdx = 1; TeamIdx <= 2; ++TeamIdx)
		{
			if (HasCoreGateBaseline(TeamIdx))
			{
				bCoreExposedBaselineSeen[TeamIdx] = true;
				bCoreExposedBaseline[TeamIdx] = IsCoreExposedNow(TeamIdx);
			}
		}
		return;
	}

	auto PushToast = [&](FString&& Text, int32 TeamId)
	{
		FSpaceArenaObjectiveToast Toast;
		Toast.Text = MoveTemp(Text);
		Toast.Team = TeamId;
		Toast.bOwnLoss = (TeamId == LocalTeam);
		Toast.CreatedTimeSec = TimeSec;
		ActiveToasts.Add(MoveTemp(Toast));
		while (ActiveToasts.Num() > MaxActiveToasts)
		{
			ActiveToasts.RemoveAt(0);
		}
	};

	for (const FSpaceArenaObjectiveSnapshot& Snap : Snapshots)
	{
		if (!SpaceArenaAssault::IsSubsystem(Snap.Kind) || (Snap.Team != 1 && Snap.Team != 2))
		{
			continue;
		}

		bool* PrevAlive = AliveBaseline.Find(Snap.EntityId);
		if (!PrevAlive)
		{
			AliveBaseline.Add(Snap.EntityId, Snap.bAlive);
			continue;
		}

		if (*PrevAlive && !Snap.bAlive)
		{
			*PrevAlive = false;
			const TCHAR* TeamName = (Snap.Team == 1) ? TEXT("AURORA") : TEXT("BASTION");
			switch (Snap.Kind)
			{
			case SpaceArenaAssault::ShieldGen:
				PushToast(FString::Printf(TEXT("%s SHIELD GENERATOR DESTROYED"), TeamName), Snap.Team);
				break;
			case SpaceArenaAssault::Turret:
				PushToast(FString(TEXT("TURRET DESTROYED")), Snap.Team);
				break;
			case SpaceArenaAssault::Engine:
				PushToast(FString(TEXT("ENGINE DESTROYED")), Snap.Team);
				break;
			case SpaceArenaAssault::Core:
				PushToast(FString::Printf(TEXT("%s CORE DESTROYED"), TeamName), Snap.Team);
				break;
			default:
				break;
			}
		}
		else
		{
			*PrevAlive = Snap.bAlive;
		}
	}

	for (int32 TeamIdx = 1; TeamIdx <= 2; ++TeamIdx)
	{
		const bool bNowExposed = IsCoreExposedNow(TeamIdx);
		if (!bCoreExposedBaselineSeen[TeamIdx])
		{
			if (HasCoreGateBaseline(TeamIdx))
			{
				bCoreExposedBaselineSeen[TeamIdx] = true;
				bCoreExposedBaseline[TeamIdx] = bNowExposed;
			}
		}
		else if (!bCoreExposedBaseline[TeamIdx] && bNowExposed)
		{
			bCoreExposedBaseline[TeamIdx] = true;
			const TCHAR* TeamName = (TeamIdx == 1) ? TEXT("AURORA") : TEXT("BASTION");
			PushToast(FString::Printf(TEXT("%s CORE EXPOSED"), TeamName), TeamIdx);
		}
	}
}

void ASpaceArenaHud::DrawCarrierAssaultFlightHud(
	const ASpaceArenaPawn* Pawn,
	const UPopgunClientComponent* Client,
	UFont* Font,
	float S
)
{
	using namespace SpaceArenaAssault;
	using namespace CarrierHudDraw;

	if (!Pawn || !Client || !Canvas)
	{
		return;
	}

	UFont* HudFont = GetCondensedFont();
	if (!HudFont)
	{
		HudFont = Font;
	}

	const float W = Canvas->SizeX;
	const float H = Canvas->SizeY;
	const float Cx = W * 0.5f;
	const float Cy = H * 0.5f;
	const float TimeSec = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
	const float Pulse = 0.65f + 0.35f * FMath::Sin(TimeSec * 6.5f);

	const FCarrierAssaultHud& Battle = Pawn->GetAssaultHud();
	const int32 LocalTeam = Pawn->GetLocalTeam();
	const int32 EnemyTeam = (LocalTeam == 2) ? 1 : 2;

	// Gather raw subsystem lists for both carriers (never fixed 9 slots, never hardcoded 8).
	TArray<FDisplayedRemoteShip> AuroraSubs;
	TArray<FDisplayedRemoteShip> BastionSubs;
	Pawn->GatherCarrierSubsystems(1, AuroraSubs);
	Pawn->GatherCarrierSubsystems(2, BastionSubs);

	const bool bAuroraCoreUnlocked = Battle.bCoreUnlocked[1] || Pawn->IsCarrierCoreUnlocked(1);
	const bool bBastionCoreUnlocked = Battle.bCoreUnlocked[2] || Pawn->IsCarrierCoreUnlocked(2);
	const FCarrierCutawayState AuroraState = BuildCarrierCutawayState(false, AuroraSubs, -1, -1, 0.0f, false, 0, bAuroraCoreUnlocked);
	const FCarrierCutawayState BastionState = BuildCarrierCutawayState(true, BastionSubs, -1, -1, 0.0f, false, 0, bBastionCoreUnlocked);
	const bool bAnyCoreExposed = AuroraState.bCoreUnlocked || BastionState.bCoreUnlocked;
	const bool bEnemyCoreUnlocked = (EnemyTeam == 2) ? BastionState.bCoreUnlocked : AuroraState.bCoreUnlocked;

	// Fixed HUD reserve rectangles so the target callout label NEVER overlaps them.
	const FHudRect TopBarRect{ Cx - 410.0f * S, 8.0f * S, Cx + 410.0f * S, bAnyCoreExposed ? 108.0f * S : 96.0f * S };
	const float RightStackX = Cx + 230.0f * S;
	const float RightStackY = Cy - 90.0f * S;
	const FHudRect WeaponsStackRect{ RightStackX - 16.0f * S, RightStackY - 14.0f * S, RightStackX + 238.0f * S, RightStackY + 186.0f * S };
	const float HoloW = 438.0f * S;
	const float HoloH = 212.0f * S;
	const float HoloX = W - HoloW - 56.0f * S;
	const float HoloY = H - HoloH - 42.0f * S;
	// Reserve vertical space above the schematic while the [R] NEXT SUBSYSTEM hint is visible.
	const float SchematicHintPad = HudIsSubsystemTargetLocked(Pawn) ? (40.0f * S) : 0.0f;
	const FHudRect SchematicRect{ HoloX - 14.0f * S, HoloY - 12.0f * S - SchematicHintPad, HoloX + HoloW + 14.0f * S, HoloY + HoloH + 12.0f * S };

	// -------------------------------------------------------------------------
	// 1. 3D WORLD BRACKETS (Enemy Fighters + Locked Subsystem Reticle + Target Callout)
	// -------------------------------------------------------------------------
	const FTransform CamTransform = Pawn->GetCameraWorldTransform();
	const FVector CamLoc = CamTransform.GetLocation();
	const FVector CamFwd = CamTransform.GetUnitAxis(EAxis::X);
	const int64 LockedId = Pawn->GetLockedTargetId();
	const float LaserSpeedCm = Pawn->GetEffectiveLaserSpeedCm();

	FDisplayedRemoteShip LockedSubForHolo;
	LockedSubForHolo.Team = EnemyTeam;
	LockedSubForHolo.bIsFriendly = false;
	bool bHasLockedTargetForCallout = false;
	FDisplayedRemoteShip LockedTargetDisp;
	FVector2D LockedTargetScreen = FVector2D::ZeroVector;
	FString LockedTargetName;
	bool bLockedTargetSeen = false;
	FVector LockedTargetWorldPos = FVector::ZeroVector;
	FString LockedTargetArrowName;

	auto ResolveSubsystemLabel = [&](const FDisplayedRemoteShip& Sub) -> FString
	{
		const FCarrierCutawayState& CarrierSt = (Sub.Team == 2) ? BastionState : AuroraState;
		for (const FCarrierCutawayNode& N : CarrierSt.Nodes)
		{
			if (N.EntityId == Sub.EntityId)
			{
				return N.Name;
			}
		}
		switch (Sub.EntityKind)
		{
		case SpaceArenaAssault::ShieldGen: return TEXT("SHIELD GEN");
		case SpaceArenaAssault::Turret:    return TEXT("PLASMA TURRET");
		case SpaceArenaAssault::Engine:    return TEXT("ENGINE");
		case SpaceArenaAssault::Core:      return TEXT("REACTOR CORE");
		default:                           return TEXT("SUBSYSTEM");
		}
	};

	const TArray<FPopgunEntity> Entities = Client->GetEntities();
	TArray<FSpaceArenaObjectiveSnapshot> ObjectiveSnapshots;
	ObjectiveSnapshots.Reserve(26);
	TArray<FHudObjectiveCandidate> ObjectiveCandidates;
	ObjectiveCandidates.Reserve(13);
	const FLinearColor EnemyTeamCol = (EnemyTeam == 2) ? BastionRed : AuroraBlue;

	for (const FPopgunEntity& Entity : Entities)
	{
		if (IsSubsystem(Entity.Character))
		{
			FSpaceArenaObjectiveSnapshot Snap;
			Snap.EntityId = Entity.Id;
			Snap.Kind = Entity.Character;
			Snap.Team = Entity.Team;
			Snap.bAlive = Entity.bAlive; // Server alive only (F7).
			ObjectiveSnapshots.Add(Snap);
		}

		if (Entity.bIsOwn)
		{
			continue;
		}
		FDisplayedRemoteShip Disp;
		if (!Pawn->TryGetDisplayedRemoteShip(Entity.Id, Disp) || !Disp.bAlive || IsProjectile(Disp.EntityKind))
		{
			continue;
		}

		const FVector ToTarget = Disp.PositionCm - CamLoc;
		const float DistCm = ToTarget.Size();
		const float DistKm = DistCm / 100000.0f;
		const bool bInFront = FVector::DotProduct(CamFwd, ToTarget) > 0.0f;
		const bool bIsLocked = (Entity.Id == LockedId && !Disp.bIsFriendly);

		if (IsSubsystem(Disp.EntityKind) && !Disp.bIsFriendly && Disp.Team == EnemyTeam && Disp.Hp > 0.0f)
		{
			if (IsOuterSubsystem(Disp.EntityKind) || (Disp.EntityKind == Core && bEnemyCoreUnlocked))
			{
				FHudObjectiveCandidate Cand;
				Cand.EntityId = Disp.EntityId;
				Cand.Kind = Disp.EntityKind;
				Cand.PositionCm = Disp.PositionCm;
				Cand.DistCm = DistCm;
				ObjectiveCandidates.Add(Cand);
			}
		}

		if (bIsLocked)
		{
			bLockedTargetSeen = true;
			LockedTargetWorldPos = Disp.PositionCm;
			LockedTargetArrowName = IsSubsystem(Disp.EntityKind) ? ResolveSubsystemLabel(Disp) : Pawn->GetRemoteShipDisplayName(Entity.Id).ToUpper();
		}

		if (bIsLocked && IsSubsystem(Disp.EntityKind) && Disp.Team == EnemyTeam)
		{
			if (Disp.EntityKind != Core || bEnemyCoreUnlocked)
			{
				LockedSubForHolo = Disp;
			}
		}

		if (!bInFront)
		{
			continue;
		}

		const FVector Proj = Canvas->Project(Disp.PositionCm);
		const float Margin = 34.0f * S;
		if (Proj.X < Margin || Proj.X > W - Margin || Proj.Y < Margin || Proj.Y > H - Margin)
		{
			continue;
		}

		if (IsSubsystem(Disp.EntityKind))
		{
			if (bIsLocked)
			{
				// Locked subsystem world reticle: broken outer red circle + diamond + center dot + top chevron
				const float R = 24.0f * S;
				DrawArc(*this, Proj.X, Proj.Y, R, 15.0f, 75.0f, 10, CritRed, 1.8f * S);
				DrawArc(*this, Proj.X, Proj.Y, R, 105.0f, 165.0f, 10, CritRed, 1.8f * S);
				DrawArc(*this, Proj.X, Proj.Y, R, 195.0f, 255.0f, 10, CritRed, 1.8f * S);
				DrawArc(*this, Proj.X, Proj.Y, R, 285.0f, 345.0f, 10, CritRed, 1.8f * S);
				DrawDiamondOutline(*this, Proj.X, Proj.Y, 13.0f * S, MintBright, 1.7f * S);
				DrawRect(CritRed, Proj.X - 2.2f * S, Proj.Y - 2.2f * S, 4.4f * S, 4.4f * S);
				// Small top chevron
				DrawLine(Proj.X - 5.0f * S, Proj.Y - R - 7.0f * S, Proj.X, Proj.Y - R - 2.0f * S, CritRed, 1.6f * S);
				DrawLine(Proj.X + 5.0f * S, Proj.Y - R - 7.0f * S, Proj.X, Proj.Y - R - 2.0f * S, CritRed, 1.6f * S);

				bHasLockedTargetForCallout = true;
				LockedTargetDisp = Disp;
				LockedTargetScreen = FVector2D(Proj.X, Proj.Y);
				LockedTargetName = ResolveSubsystemLabel(Disp);
			}
			else if (!Disp.bIsFriendly && Disp.Team == EnemyTeam && Disp.Hp > 0.0f)
			{
				const bool bShowMarker = IsOuterSubsystem(Disp.EntityKind) || (Disp.EntityKind == Core && bEnemyCoreUnlocked);
				const float ObjAlpha = bShowMarker ? HudObjectiveMarkerAlpha(DistCm) : 0.0f;
				if (ObjAlpha > 0.01f)
				{
					if (Disp.EntityKind == ShieldGen)
					{
						const float ObjRad = 9.5f * S;
						const FLinearColor ObjCol(WarnAmber.R, WarnAmber.G, WarnAmber.B, ObjAlpha * 0.92f);
						DrawDiamondOutline(*this, Proj.X, Proj.Y, ObjRad, ObjCol, 1.7f * S);
						DrawRect(FLinearColor(MintBright.R, MintBright.G, MintBright.B, ObjAlpha * 0.85f), Proj.X - 1.8f * S, Proj.Y - 1.8f * S, 3.6f * S, 3.6f * S);
					}
					else if (Disp.EntityKind == Core)
					{
						const float ObjRad = 10.5f * S;
						const FLinearColor ObjCol(CritRed.R, CritRed.G, CritRed.B, ObjAlpha * Pulse);
						DrawDiamondOutline(*this, Proj.X, Proj.Y, ObjRad, ObjCol, 1.9f * S);
						DrawDiamondOutline(*this, Proj.X, Proj.Y, ObjRad * 0.52f, FLinearColor(WarnAmber.R, WarnAmber.G, WarnAmber.B, ObjAlpha * 0.9f), 1.3f * S);
					}
					else
					{
						const bool bSubShielded = (Disp.EntityKind == Turret || Disp.EntityKind == Engine) && Pawn->AreCarrierShieldsUp(Disp.Team);
						const float ObjRad = 5.5f * S;
						const FLinearColor ObjCol = bSubShielded
							? FLinearColor(0.24f, 0.88f, 1.0f, ObjAlpha * 0.82f)
							: FLinearColor(EnemyTeamCol.R, EnemyTeamCol.G, EnemyTeamCol.B, ObjAlpha * 0.72f);
						DrawDiamondOutline(*this, Proj.X, Proj.Y, ObjRad, ObjCol, 1.25f * S);
					}
				}
			}
			continue;
		}

		// Friendly ship: subtle small blue chevron only
		if (Disp.bIsFriendly)
		{
			const float Cr = 6.0f * S;
			DrawLine(Proj.X - Cr, Proj.Y - Cr * 0.6f, Proj.X, Proj.Y + Cr * 0.6f, FLinearColor(AuroraBlue.R, AuroraBlue.G, AuroraBlue.B, 0.72f), 1.4f * S);
			DrawLine(Proj.X + Cr, Proj.Y - Cr * 0.6f, Proj.X, Proj.Y + Cr * 0.6f, FLinearColor(AuroraBlue.R, AuroraBlue.G, AuroraBlue.B, 0.72f), 1.4f * S);
			continue;
		}

		// Enemy fighter bracket: red corner brackets + top chevron + distance below
		const float HalfBox = FMath::Clamp((3400.0f / FMath::Max(DistCm * 0.01f, 55.0f)) * S, 18.0f * S, 38.0f * S);
		const float Corner = HalfBox * 0.36f;
		const float Thick = (bIsLocked ? 2.1f : 1.5f) * S;
		const FLinearColor BracketCol = bIsLocked ? CritRed : FLinearColor(CritRed.R, CritRed.G, CritRed.B, 0.85f);

		// Top-left
		DrawLine(Proj.X - HalfBox, Proj.Y - HalfBox, Proj.X - HalfBox + Corner, Proj.Y - HalfBox, BracketCol, Thick);
		DrawLine(Proj.X - HalfBox, Proj.Y - HalfBox, Proj.X - HalfBox, Proj.Y - HalfBox + Corner, BracketCol, Thick);
		// Top-right
		DrawLine(Proj.X + HalfBox, Proj.Y - HalfBox, Proj.X + HalfBox - Corner, Proj.Y - HalfBox, BracketCol, Thick);
		DrawLine(Proj.X + HalfBox, Proj.Y - HalfBox, Proj.X + HalfBox, Proj.Y - HalfBox + Corner, BracketCol, Thick);
		// Bottom-left
		DrawLine(Proj.X - HalfBox, Proj.Y + HalfBox, Proj.X - HalfBox + Corner, Proj.Y + HalfBox, BracketCol, Thick);
		DrawLine(Proj.X - HalfBox, Proj.Y + HalfBox, Proj.X - HalfBox, Proj.Y + HalfBox - Corner, BracketCol, Thick);
		// Bottom-right
		DrawLine(Proj.X + HalfBox, Proj.Y + HalfBox, Proj.X + HalfBox - Corner, Proj.Y + HalfBox, BracketCol, Thick);
		DrawLine(Proj.X + HalfBox, Proj.Y + HalfBox, Proj.X + HalfBox, Proj.Y + HalfBox - Corner, BracketCol, Thick);

		// Top downward chevron
		DrawLine(Proj.X - 4.5f * S, Proj.Y - HalfBox - 7.0f * S, Proj.X, Proj.Y - HalfBox - 2.5f * S, BracketCol, 1.5f * S);
		DrawLine(Proj.X + 4.5f * S, Proj.Y - HalfBox - 7.0f * S, Proj.X, Proj.Y - HalfBox - 2.5f * S, BracketCol, 1.5f * S);

		// Distance readout below bracket
		const FString DistStr = (DistKm >= 0.95f)
			? FString::Printf(TEXT("%.1f KM"), DistKm)
			: FString::Printf(TEXT("%d M"), FMath::RoundToInt(DistCm * 0.01f));
		DrawHudText(Canvas, HudFont, DistStr, Proj.X, Proj.Y + HalfBox + 4.0f * S, 12.0f * S, FName(TEXT("SemiBold")), BracketCol, EAlignH::Center);

		// Ballistic lead pip with dotted connector for locked enemy fighter
		if (bIsLocked && LaserSpeedCm > 100.0f)
		{
			const float Tof = FMath::Clamp(DistCm / LaserSpeedCm, 0.0f, 3.0f);
			const FVector LeadWorld = Disp.PositionCm + Disp.VelocityCm * Tof;
			if (FVector::DotProduct(CamFwd, LeadWorld - CamLoc) > 0.0f)
			{
				const FVector LeadProj = Canvas->Project(LeadWorld);
				if (LeadProj.X >= Margin && LeadProj.X <= W - Margin && LeadProj.Y >= Margin && LeadProj.Y <= H - Margin)
				{
					// Dotted connector line
					const FVector2D StartP(Proj.X, Proj.Y);
					const FVector2D EndP(LeadProj.X, LeadProj.Y);
					const int32 Dots = FMath::Clamp(FMath::RoundToInt(FVector2D::Distance(StartP, EndP) / (10.0f * S)), 3, 18);
					for (int32 d = 1; d < Dots; ++d)
					{
						const FVector2D P = FMath::Lerp(StartP, EndP, static_cast<float>(d) / static_cast<float>(Dots));
						DrawRect(FLinearColor(MintBright.R, MintBright.G, MintBright.B, 0.65f), P.X - 1.0f * S, P.Y - 1.0f * S, 2.0f * S, 2.0f * S);
					}
					DrawEllipseOutline(LeadProj.X, LeadProj.Y, 9.5f * S, 9.5f * S, 20, MintBright, 1.5f * S);
					DrawRect(MintBright, LeadProj.X - 1.8f * S, LeadProj.Y - 1.8f * S, 3.6f * S, 3.6f * S);
				}
			}
			bHasLockedTargetForCallout = true;
			LockedTargetDisp = Disp;
			LockedTargetScreen = FVector2D(Proj.X, Proj.Y);
			LockedTargetName = Pawn->GetRemoteShipDisplayName(Entity.Id).ToUpper();
		}
	}

	// Target callout label with thin angled leader line (guaranteed never to overlap weapons stack / schematic / top bar)
	if (bHasLockedTargetForCallout)
	{
		const float CalloutW = 166.0f * S;
		const float CalloutH = 44.0f * S;
		const FVector2D Offsets[4] = {
			FVector2D(58.0f * S, -74.0f * S),   // up-right (mockup default)
			FVector2D(-58.0f * S - CalloutW, -74.0f * S), // up-left
			FVector2D(58.0f * S, 34.0f * S),    // down-right
			FVector2D(-58.0f * S - CalloutW, 34.0f * S),  // down-left
		};

		FVector2D LabelPos = LockedTargetScreen + Offsets[0];
		for (int32 i = 0; i < 4; ++i)
		{
			FVector2D Cand = LockedTargetScreen + Offsets[i];
			Cand.X = FMath::Clamp(Cand.X, 24.0f * S, W - CalloutW - 24.0f * S);
			Cand.Y = FMath::Clamp(Cand.Y, TopBarRect.MaxY + 10.0f * S, H - CalloutH - 24.0f * S);
			const FHudRect CandRect{ Cand.X, Cand.Y, Cand.X + CalloutW, Cand.Y + CalloutH };
			if (!CandRect.Intersects(WeaponsStackRect) && !CandRect.Intersects(SchematicRect) && !CandRect.Intersects(TopBarRect))
			{
				LabelPos = Cand;
				break;
			}
		}

		const float DistKm = FVector::Distance(LockedTargetDisp.PositionCm, CamLoc) / 100000.0f;
		const float MaxHpVal = (LockedTargetDisp.MaxHp > 0.0f) ? LockedTargetDisp.MaxHp : SpaceArenaAssault::MaxHp(LockedTargetDisp.EntityKind);
		const float HpFrac = (MaxHpVal > 0.0f) ? FMath::Clamp(LockedTargetDisp.Hp / MaxHpVal, 0.0f, 1.0f) : 0.0f;
		const int32 HpPct = FMath::Clamp(FMath::RoundToInt(HpFrac * 100.0f), 0, 100);

		// Thin angled leader line from target reticle to callout underline
		const float UnderlineY = LabelPos.Y + 34.0f * S;
		const float AnchorX = (LabelPos.X >= LockedTargetScreen.X) ? LabelPos.X : (LabelPos.X + CalloutW);
		DrawLine(LockedTargetScreen.X + (LabelPos.X >= LockedTargetScreen.X ? 18.0f * S : -18.0f * S), LockedTargetScreen.Y - 12.0f * S, AnchorX, UnderlineY, FLinearColor(MintBright.R, MintBright.G, MintBright.B, 0.65f), 1.1f * S);
		DrawLine(LabelPos.X, UnderlineY, LabelPos.X + CalloutW, UnderlineY, FLinearColor(MintBright.R, MintBright.G, MintBright.B, 0.65f), 1.1f * S);

		const bool bTargetShielded = IsSubsystem(LockedTargetDisp.EntityKind)
			&& !LockedTargetDisp.bIsFriendly
			&& Pawn->IsSubsystemImmune(LockedTargetDisp.EntityKind, LockedTargetDisp.Team);
		const FLinearColor ShieldCyan(0.24f, 0.88f, 1.0f, 0.96f);
		DrawHudText(Canvas, HudFont, LockedTargetName, LabelPos.X + 2.0f * S, LabelPos.Y, 15.5f * S, FName(TEXT("Bold")), bTargetShielded ? ShieldCyan : MintBright);
		const FString DistText = (DistKm >= 0.95f)
			? FString::Printf(TEXT("%.1f KM"), DistKm)
			: FString::Printf(TEXT("%d M"), FMath::RoundToInt(DistKm * 1000.0f));
		DrawHudText(Canvas, HudFont, DistText, LabelPos.X + 2.0f * S, LabelPos.Y + 18.0f * S, 12.5f * S, FName(TEXT("SemiBold")), Mint);
		const FString RightStatus = bTargetShielded
			? ((LockedTargetDisp.EntityKind == Core) ? TEXT("LOCKED") : TEXT("SHIELDED"))
			: FString::Printf(TEXT("%d%%"), HpPct);
		DrawHudText(Canvas, HudFont, RightStatus, LabelPos.X + CalloutW - 2.0f * S, LabelPos.Y + 18.0f * S, 13.0f * S, FName(TEXT("Bold")), bTargetShielded ? ShieldCyan : MintBright, EAlignH::Right);
		DrawSegmentedBar(*this, LabelPos.X + 2.0f * S, UnderlineY + 3.5f * S, CalloutW - 4.0f * S, 4.5f * S, 12, HpFrac, bTargetShielded ? ShieldCyan : CritRed, FLinearColor(0.35f, 0.45f, 0.48f, 0.35f), 2.0f * S);
	}

	// Off-screen edge arrows: the locked target (red) and the current objective (nearest enemy shield gen,
	// exposed core, or fallback outer subsystem).
	auto DrawOffscreenArrow = [&](const FVector& WorldPos, const FLinearColor& Col, const FString& Label, float Size)
	{
		const FVector Delta = WorldPos - CamLoc;
		const bool bInFront = FVector::DotProduct(CamFwd, Delta) > 0.0f;
		const FVector Proj = bInFront ? Canvas->Project(WorldPos) : FVector::ZeroVector;
		const float EdgePad = 42.0f * S;
		if (bInFront && Proj.X >= EdgePad && Proj.X <= W - EdgePad && Proj.Y >= EdgePad && Proj.Y <= H - EdgePad)
		{
			return;
		}
		const FVector Local = CamTransform.InverseTransformVectorNoScale(Delta);
		FVector2D Dir(static_cast<float>(Local.Y), static_cast<float>(-Local.Z));
		if (!Dir.Normalize())
		{
			Dir = FVector2D(0.0f, -1.0f);
		}

		const float SafeMinX = 48.0f * S;
		const float SafeMaxX = W - 48.0f * S;
		const float SafeMinY = (bAnyCoreExposed ? 122.0f : 110.0f) * S;
		const float SafeMaxY = H - 64.0f * S;
		float RayT = TNumericLimits<float>::Max();
		if (Dir.X > 1e-4f)       { RayT = FMath::Min(RayT, (SafeMaxX - Cx) / Dir.X); }
		else if (Dir.X < -1e-4f) { RayT = FMath::Min(RayT, (SafeMinX - Cx) / Dir.X); }
		if (Dir.Y > 1e-4f)       { RayT = FMath::Min(RayT, (SafeMaxY - Cy) / Dir.Y); }
		else if (Dir.Y < -1e-4f) { RayT = FMath::Min(RayT, (SafeMinY - Cy) / Dir.Y); }

		const FVector2D Edge(
			FMath::Clamp(Cx + Dir.X * FMath::Max(0.0f, RayT), SafeMinX, SafeMaxX),
			FMath::Clamp(Cy + Dir.Y * FMath::Max(0.0f, RayT), SafeMinY, SafeMaxY)
		);
		const FVector2D Perp(-Dir.Y, Dir.X);
		const float ArrowLen = 12.0f * S * Size;
		const float ArrowWing = 7.0f * S * Size;
		const FVector2D ArrowTip = Edge + Dir * (ArrowLen * 0.5f);
		const FVector2D ArrowLeft = Edge - Dir * (ArrowLen * 0.5f) + Perp * ArrowWing;
		const FVector2D ArrowRight = Edge - Dir * (ArrowLen * 0.5f) - Perp * ArrowWing;
		DrawLine(ArrowLeft.X, ArrowLeft.Y, ArrowTip.X, ArrowTip.Y, Col, 2.2f * S * Size);
		DrawLine(ArrowRight.X, ArrowRight.Y, ArrowTip.X, ArrowTip.Y, Col, 2.2f * S * Size);
		DrawDiamondOutline(*this, Edge.X - Dir.X * 10.0f * S * Size, Edge.Y - Dir.Y * 10.0f * S * Size, 4.5f * S * Size, Col, 1.4f * S);

		const FVector2D LblPos = Edge - Dir * 28.0f * S * Size;
		const float LblX = FMath::Clamp(LblPos.X, 72.0f * S, W - 72.0f * S);
		const float LblY = FMath::Clamp(LblPos.Y - 7.0f * S, SafeMinY, SafeMaxY - 14.0f * S);
		DrawHudText(Canvas, HudFont, Label, LblX, LblY, 11.0f * S, FName(TEXT("SemiBold")), Col, EAlignH::Center);
	};

	if (bLockedTargetSeen && !bHasLockedTargetForCallout)
	{
		const float LockedDistKm = FVector::Distance(LockedTargetWorldPos, CamLoc) / 100000.0f;
		DrawOffscreenArrow(LockedTargetWorldPos, CritRed, FString::Printf(TEXT("%s %.1f KM"), *LockedTargetArrowName, LockedDistKm), 1.4f);
	}

	if (!Battle.bRoundOver)
	{
		const FHudObjectiveCandidate* CurrentObj = HudSelectCurrentObjective(ObjectiveCandidates, bEnemyCoreUnlocked);
		if (CurrentObj && !(bLockedTargetSeen && CurrentObj->EntityId == LockedId))
		{
			const TCHAR* ObjTag = (CurrentObj->Kind == Core)
				? TEXT("CORE")
				: ((CurrentObj->Kind == ShieldGen) ? TEXT("SHIELD GEN") : TEXT("OBJECTIVE"));
			DrawOffscreenArrow(
				CurrentObj->PositionCm,
				(CurrentObj->Kind == Core) ? CritRed : WarnAmber,
				FString::Printf(TEXT("%s %.1f KM"), ObjTag, CurrentObj->DistCm / 100000.0f),
				1.0f);
		}
	}

	// Update server-alive objective event toasts (F7 baseline/reset/freeze rules).
	{
		const bool CoreHints[3] = { false, AuroraState.bCoreUnlocked, BastionState.bCoreUnlocked };
		ObjectiveToasts.Update(ObjectiveSnapshots, LocalTeam, Battle.bRoundOver, CoreHints, TimeSec);
	}

	// -------------------------------------------------------------------------
	// 2. TOP BAR (AURORA blue | score | 07:42 ASSAULT | score | BASTION red)
	// -------------------------------------------------------------------------
	{
		const float TopY = 16.0f * S;
		const int32 RemSec = FMath::Max(0, FMath::FloorToInt(Battle.RemainingSecs));
		const FString TimerStr = FString::Printf(TEXT("%02d:%02d"), RemSec / 60, RemSec % 60);
		DrawHudText(Canvas, HudFont, TimerStr, Cx, TopY - 2.0f * S, 34.0f * S, FName(TEXT("Bold")), MintBright, EAlignH::Center);
		DrawHudText(Canvas, HudFont, TEXT("ASSAULT"), Cx, TopY + 50.0f * S, 12.0f * S, FName(TEXT("SemiBold")), MintDim, EAlignH::Center);

		// Left team: AURORA (team 1, blue)
		const int32 AuroraAlive = (AuroraState.OuterSeenCount > 0) ? AuroraState.OuterAliveCount : CarrierCutawayOuterCount;
		const int32 AuroraTotal = FMath::Max(CarrierCutawayOuterCount, AuroraState.OuterSeenCount);
		const int32 BastionAlive = (BastionState.OuterSeenCount > 0) ? BastionState.OuterAliveCount : CarrierCutawayOuterCount;
		const int32 BastionTotal = FMath::Max(CarrierCutawayOuterCount, BastionState.OuterSeenCount);

		const float SideInnerGap = 66.0f * S;
		const float TeamBarW = 286.0f * S;
		const float LeftBarR = Cx - SideInnerGap;
		const float LeftBarL = LeftBarR - TeamBarW;
		const float RightBarL = Cx + SideInnerGap;
		const float RightBarR = RightBarL + TeamBarW;

		// Subtle team gradient strips + angled outer bevel lines matching mockup
		DrawRect(FLinearColor(AuroraBlue.R, AuroraBlue.G, AuroraBlue.B, 0.14f), LeftBarL + 10.0f * S, TopY + 4.0f * S, TeamBarW - 10.0f * S, 22.0f * S);
		DrawLine(LeftBarL, TopY + 6.0f * S, LeftBarL + 12.0f * S, TopY + 26.0f * S, AuroraBlue, 1.8f * S);
		DrawLine(LeftBarL + 12.0f * S, TopY + 26.0f * S, LeftBarR, TopY + 26.0f * S, AuroraBlue, 1.8f * S);

		DrawRect(FLinearColor(BastionRed.R, BastionRed.G, BastionRed.B, 0.14f), RightBarL, TopY + 4.0f * S, TeamBarW - 10.0f * S, 22.0f * S);
		DrawLine(RightBarL, TopY + 26.0f * S, RightBarR - 12.0f * S, TopY + 26.0f * S, BastionRed, 1.8f * S);
		DrawLine(RightBarR - 12.0f * S, TopY + 26.0f * S, RightBarR, TopY + 6.0f * S, BastionRed, 1.8f * S);

		// Team names + scores (kills/external count)
		DrawHudText(Canvas, HudFont, TEXT("AURORA"), LeftBarL + TeamBarW * 0.44f, TopY + 2.0f * S, 18.0f * S, FName(TEXT("Bold")), AuroraBlue, EAlignH::Center);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d"), AuroraAlive), LeftBarR - 8.0f * S, TopY - 2.0f * S, 24.0f * S, FName(TEXT("Bold")), MintBright, EAlignH::Right);

		DrawHudText(Canvas, HudFont, TEXT("BASTION"), RightBarL + TeamBarW * 0.56f, TopY + 2.0f * S, 18.0f * S, FName(TEXT("Bold")), BastionRed, EAlignH::Center);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d"), BastionAlive), RightBarL + 8.0f * S, TopY - 2.0f * S, 24.0f * S, FName(TEXT("Bold")), MintBright, EAlignH::Left);

		// 12-segment EXT bars
		const float SegY = TopY + 32.0f * S;
		const float SegWTotal = 196.0f * S;
		const FLinearColor SegEmpty(0.45f, 0.58f, 0.62f, 0.28f);
		DrawSegmentedBar(*this, LeftBarR - SegWTotal - 28.0f * S, SegY, SegWTotal, 6.0f * S, AuroraTotal, static_cast<float>(AuroraAlive) / static_cast<float>(AuroraTotal), AuroraBlue, SegEmpty, 3.0f * S);
		DrawSegmentedBar(*this, RightBarL + 28.0f * S, SegY, SegWTotal, 6.0f * S, BastionTotal, static_cast<float>(BastionAlive) / static_cast<float>(BastionTotal), BastionRed, SegEmpty, 3.0f * S);

		// Row 3: CORE LOCKED + lock icon + x/12 EXT
		const float MetaY = SegY + 12.0f * S;
		const FString AuroraCoreTxt = AuroraState.bCoreUnlocked ? TEXT("CORE EXPOSED") : TEXT("CORE LOCKED");
		const FString AuroraExtTxt = FString::Printf(TEXT("%d/%d EXT"), AuroraAlive, AuroraTotal);
		DrawHudText(Canvas, HudFont, AuroraCoreTxt, LeftBarR - 122.0f * S, MetaY, 12.0f * S, FName(TEXT("SemiBold")), AuroraState.bCoreUnlocked ? WarnAmber : MintDim, EAlignH::Right);
		DrawLockGlyph(*this, LeftBarR - 110.0f * S, MetaY + 7.5f * S, 9.0f * S, AuroraState.bCoreUnlocked ? WarnAmber : MintDim, AuroraState.bCoreUnlocked);
		DrawHudText(Canvas, HudFont, AuroraExtTxt, LeftBarR - 28.0f * S, MetaY, 12.5f * S, FName(TEXT("Bold")), MintBright, EAlignH::Right);

		const FString BastionCoreTxt = BastionState.bCoreUnlocked ? TEXT("CORE EXPOSED") : TEXT("CORE LOCKED");
		const FString BastionExtTxt = FString::Printf(TEXT("%d/%d EXT"), BastionAlive, BastionTotal);
		DrawHudText(Canvas, HudFont, BastionExtTxt, RightBarL + 28.0f * S, MetaY, 12.5f * S, FName(TEXT("Bold")), MintBright, EAlignH::Left);
		DrawLockGlyph(*this, RightBarL + 110.0f * S, MetaY + 7.5f * S, 9.0f * S, BastionState.bCoreUnlocked ? WarnAmber : MintDim, BastionState.bCoreUnlocked);
		DrawHudText(Canvas, HudFont, BastionCoreTxt, RightBarL + 122.0f * S, MetaY, 12.0f * S, FName(TEXT("SemiBold")), BastionState.bCoreUnlocked ? WarnAmber : MintDim, EAlignH::Left);

		// Row 4: Core HP% small bars for both carriers once either core is exposed.
		if (bAnyCoreExposed)
		{
			const float CoreRowY = MetaY + 18.0f * S;
			const float CoreBarW = 128.0f * S;
			const float CoreBarH = 4.5f * S;
			const int32 AuroraCorePct = FMath::Clamp(AuroraState.HullPct, 0, 100);
			const int32 BastionCorePct = FMath::Clamp(BastionState.HullPct, 0, 100);
			const FLinearColor AuroraCoreCol = AuroraState.bCoreUnlocked
				? ((AuroraCorePct <= 35) ? CritRed : WarnAmber)
				: AuroraBlue;
			const FLinearColor BastionCoreCol = BastionState.bCoreUnlocked
				? ((BastionCorePct <= 35) ? CritRed : WarnAmber)
				: BastionRed;

			DrawHudText(
				Canvas, HudFont, FString::Printf(TEXT("CORE %d%%"), AuroraCorePct),
				LeftBarR - 28.0f * S, CoreRowY, 11.0f * S, FName(TEXT("SemiBold")), AuroraCoreCol, EAlignH::Right
			);
			DrawSegmentedBar(
				*this, LeftBarR - 92.0f * S - CoreBarW, CoreRowY + 4.5f * S, CoreBarW, CoreBarH,
				10, static_cast<float>(AuroraCorePct) * 0.01f, AuroraCoreCol, SegEmpty, 2.0f * S
			);

			DrawHudText(
				Canvas, HudFont, FString::Printf(TEXT("CORE %d%%"), BastionCorePct),
				RightBarL + 28.0f * S, CoreRowY, 11.0f * S, FName(TEXT("SemiBold")), BastionCoreCol, EAlignH::Left
			);
			DrawSegmentedBar(
				*this, RightBarL + 92.0f * S, CoreRowY + 4.5f * S, CoreBarW, CoreBarH,
				10, static_cast<float>(BastionCorePct) * 0.01f, BastionCoreCol, SegEmpty, 2.0f * S
			);
		}

		// Objective event toasts (top-center under score bar, max 3 stacked, ~3 s fade).
		if (!Battle.bRoundOver && ObjectiveToasts.ActiveToasts.Num() > 0)
		{
			const float ToastBaseY = TopBarRect.MaxY + 6.0f * S;
			const float ToastH = 22.0f * S;
			const float ToastGap = 4.0f * S;
			const float ToastFontPt = 12.0f * S;
			for (int32 ToastIdx = 0; ToastIdx < ObjectiveToasts.ActiveToasts.Num(); ++ToastIdx)
			{
				const FSpaceArenaObjectiveToast& Toast = ObjectiveToasts.ActiveToasts[ToastIdx];
				const float ToastAge = FMath::Max(0.0f, TimeSec - Toast.CreatedTimeSec);
				const float FadeStart = FSpaceArenaObjectiveToastTracker::ToastDurationSec - 0.8f;
				const float ToastAlpha = (ToastAge <= FadeStart)
					? 1.0f
					: FMath::Clamp((FSpaceArenaObjectiveToastTracker::ToastDurationSec - ToastAge) / 0.8f, 0.0f, 1.0f);
				if (ToastAlpha <= 0.01f)
				{
					continue;
				}

				float ToastTextH = 0.0f;
				const float ToastTextW = MeasureFontText(Canvas, HudFont, Toast.Text, ToastFontPt, FName(TEXT("SemiBold")), ToastTextH);
				const float ToastBoxW = ToastTextW + 24.0f * S;
				const float ToastBoxX = Cx - ToastBoxW * 0.5f;
				const float ToastBoxY = ToastBaseY + static_cast<float>(ToastIdx) * (ToastH + ToastGap);

				const FLinearColor TeamAccent = (Toast.Team == 2) ? BastionRed : AuroraBlue;
				const FLinearColor TextCol = Toast.bOwnLoss
					? FLinearColor(WarnAmber.R, WarnAmber.G, WarnAmber.B, ToastAlpha)
					: FLinearColor(MintBright.R, MintBright.G, MintBright.B, ToastAlpha);
				const FLinearColor AccentCol(TeamAccent.R, TeamAccent.G, TeamAccent.B, ToastAlpha);

				DrawRect(FLinearColor(0.012f, 0.026f, 0.036f, 0.78f * ToastAlpha), ToastBoxX, ToastBoxY, ToastBoxW, ToastH);
				DrawRect(AccentCol, ToastBoxX, ToastBoxY, 3.0f * S, ToastH);
				DrawHudText(
					Canvas, HudFont, Toast.Text,
					Cx + 1.5f * S, ToastBoxY + (ToastH - ToastTextH) * 0.5f - 0.5f * S,
					ToastFontPt, FName(TEXT("SemiBold")), TextCol, EAlignH::Center
				);
			}
		}
	}

	// -------------------------------------------------------------------------
	// 3. FS2-STYLE CENTER RETICLE (Outer arcs + ticks, inner broken circle + pip + chevrons)
	// -------------------------------------------------------------------------
	{
		const float OuterR = 160.0f * S;
		const float InnerArcR = 154.0f * S;
		// Left and right outer curved arcs with subtle double-ring feel
		DrawArc(*this, Cx, Cy, OuterR, -44.0f, 44.0f, 36, Mint, 2.0f * S);
		DrawArc(*this, Cx, Cy, InnerArcR, -40.0f, 40.0f, 32, MintHair, 1.1f * S);
		DrawArc(*this, Cx, Cy, OuterR, 136.0f, 224.0f, 36, Mint, 2.0f * S);
		DrawArc(*this, Cx, Cy, InnerArcR, 140.0f, 220.0f, 32, MintHair, 1.1f * S);

		// Radial tick marks along both outer arcs
		for (int32 i = -4; i <= 4; ++i)
		{
			const float DegR = static_cast<float>(i) * 9.5f;
			const float DegL = 180.0f + DegR;
			const float TickLen = (i == 0 || i == -4 || i == 4) ? 10.0f * S : 5.5f * S;
			const float TickThick = (i == 0) ? 1.8f * S : 1.1f * S;
			for (const float Deg : { DegR, DegL })
			{
				const float Rad = FMath::DegreesToRadians(Deg);
				const float C = FMath::Cos(Rad);
				const float Sn = FMath::Sin(Rad);
				DrawLine(Cx + C * OuterR, Cy + Sn * OuterR, Cx + C * (OuterR + TickLen), Cy + Sn * (OuterR + TickLen), Mint, TickThick);
			}
		}

		// Inner broken reticle ring (4 arcs) + center pip + top/bottom vertical ticks + inward left/right chevrons
		const float InR = 34.0f * S;
		DrawArc(*this, Cx, Cy, InR, 20.0f, 70.0f, 12, Mint, 1.7f * S);
		DrawArc(*this, Cx, Cy, InR, 110.0f, 160.0f, 12, Mint, 1.7f * S);
		DrawArc(*this, Cx, Cy, InR, 200.0f, 250.0f, 12, Mint, 1.7f * S);
		DrawArc(*this, Cx, Cy, InR, 290.0f, 340.0f, 12, Mint, 1.7f * S);

		// Top/bottom vertical ticks
		DrawLine(Cx, Cy - InR - 18.0f * S, Cx, Cy - InR - 6.0f * S, Mint, 1.5f * S);
		DrawLine(Cx, Cy + InR + 6.0f * S, Cx, Cy + InR + 18.0f * S, Mint, 1.5f * S);
		// Left & right inward pointing directional chevrons
		DrawLine(Cx - 118.0f * S, Cy, Cx - InR - 16.0f * S, Cy, MintDim, 1.3f * S);
		DrawLine(Cx - InR - 16.0f * S, Cy, Cx - InR - 23.0f * S, Cy - 4.0f * S, MintBright, 1.6f * S);
		DrawLine(Cx - InR - 16.0f * S, Cy, Cx - InR - 23.0f * S, Cy + 4.0f * S, MintBright, 1.6f * S);

		DrawLine(Cx + 118.0f * S, Cy, Cx + InR + 16.0f * S, Cy, MintDim, 1.3f * S);
		DrawLine(Cx + InR + 16.0f * S, Cy, Cx + InR + 23.0f * S, Cy - 4.0f * S, MintBright, 1.6f * S);
		DrawLine(Cx + InR + 16.0f * S, Cy, Cx + InR + 23.0f * S, Cy + 4.0f * S, MintBright, 1.6f * S);

		// Center precision pip
		DrawRect(MintBright, Cx - 2.0f * S, Cy - 2.0f * S, 4.0f * S, 4.0f * S);

		// Mouse-aim point the ship is turning toward (drains back onto the nose as the turn completes)
		float StickX = Cx;
		float StickY = Cy;
		if (Pawn->GetVirtualSteerStick().SizeSquared() > 0.0004f && ProjectMouseAimPoint(Pawn, StickX, StickY))
		{
			DrawLine(Cx, Cy, StickX, StickY, FLinearColor(Mint.R, Mint.G, Mint.B, 0.35f), 1.2f * S);
			DrawEllipseOutline(StickX, StickY, 7.0f * S, 7.0f * S, 20, MintBright, 1.6f * S);
		}

		// Hitmarker flash
		const float HitA = Pawn->GetHitmarkerAlpha();
		if (HitA > 0.02f)
		{
			const FLinearColor HitCol(MintBright.R, MintBright.G, MintBright.B, FMath::Clamp(HitA, 0.0f, 1.0f));
			const float G0 = 8.0f * S;
			const float G1 = 17.0f * S;
			DrawLine(Cx - G1, Cy - G1, Cx - G0, Cy - G0, HitCol, 2.0f * S);
			DrawLine(Cx + G1, Cy - G1, Cx + G0, Cy - G0, HitCol, 2.0f * S);
			DrawLine(Cx - G1, Cy + G1, Cx - G0, Cy + G0, HitCol, 2.0f * S);
			DrawLine(Cx + G1, Cy + G1, Cx + G0, Cy + G0, HitCol, 2.0f * S);
		}

		// Subtle fading hit-confirmation text near reticle
		const float HitFbAlpha = Pawn->GetHitFeedbackAlpha();
		const FString& HitFbLabel = Pawn->GetHitFeedbackLabel();
		if (HitFbAlpha > 0.02f && !HitFbLabel.IsEmpty())
		{
			FLinearColor HitFbCol = MintBright;
			switch (Pawn->GetHitFeedbackKind())
			{
			case SpaceArenaAssault::EHitFeedback::Shield:
				HitFbCol = AuroraBlue;
				break;
			case SpaceArenaAssault::EHitFeedback::Subsystem:
				HitFbCol = WarnAmber;
				break;
			case SpaceArenaAssault::EHitFeedback::DeflectedArmor:
				HitFbCol = MintDim;
				break;
			default:
				break;
			}
			HitFbCol.A = FMath::Clamp(HitFbAlpha, 0.0f, 1.0f) * 0.85f;
			DrawHudText(
				Canvas, HudFont, HitFbLabel,
				Cx, Cy + 64.0f * S, 12.0f * S, FName(TEXT("SemiBold")), HitFbCol, EAlignH::Center
			);
		}
	}

	// -------------------------------------------------------------------------
	// 4. OWN-SHIP STATUS RING UNDER RETICLE + 4 SHIELD QUADRANT ARCS + SHIELD/HULL WINGS
	// -------------------------------------------------------------------------
	const float RingCy = Cy + 162.0f * S;
	const float RingR = 44.0f * S;
	const float MaxShield = ASpaceArenaPawn::GetMaxShield();
	const float MaxHull = ASpaceArenaPawn::GetMaxHull();
	const float ShieldPct = (MaxShield > 0.0f) ? FMath::Clamp((Pawn->GetDisplayedPlayerShield() / MaxShield) * 100.0f, 0.0f, 100.0f) : 0.0f;
	const float HullPct = (MaxHull > 0.0f) ? FMath::Clamp((Pawn->GetDisplayedPlayerHp() / MaxHull) * 100.0f, 0.0f, 100.0f) : 0.0f;
	const bool bHullCrit = (HullPct <= 35.0f);

	float Quads[4] = { ShieldPct * 0.01f, ShieldPct * 0.01f, ShieldPct * 0.01f, ShieldPct * 0.01f };
	Pawn->GetOwnShieldQuads(Quads);
	const bool bFrontDown = (Quads[0] <= 0.01f);
	const bool bRearDown = (Quads[1] <= 0.01f);
	const bool bPortDown = (Quads[2] <= 0.01f);
	const bool bStbdDown = (Quads[3] <= 0.01f);

	{
		// Subtle dark disc backing behind own-ship icon
		DrawFilledDisc(Canvas, Cx, RingCy, RingR + 5.0f * S, FLinearColor(0.012f, 0.026f, 0.036f, 0.62f), FLinearColor(0.012f, 0.026f, 0.036f, 0.10f), 28);
		DrawEllipseOutline(Cx, RingCy, RingR - 9.0f * S, RingR - 9.0f * S, 28, MintHair, 1.1f * S);

		// 4 Shield quadrant arcs: 0=Front (top), 1=Rear (bottom), 2=Left (port), 3=Right (stbd)
		struct FQuadArcSpec { float StartDeg; float EndDeg; float Frac; };
		const FQuadArcSpec Specs[4] = {
			{ -128.0f, -52.0f, Quads[0] }, // Front (top)
			{   52.0f, 128.0f, Quads[1] }, // Rear (bottom)
			{  142.0f, 218.0f, Quads[2] }, // Left (port)
			{  -38.0f,  38.0f, Quads[3] }, // Right (stbd)
		};
		for (int32 q = 0; q < 4; ++q)
		{
			const float Frac = FMath::Clamp(Specs[q].Frac, 0.0f, 1.0f);
			if (Frac <= 0.01f)
			{
				// Depleted quadrant: dashed red warning arc matching hud-r3-critical.png
				const float Mid = 0.5f * (Specs[q].StartDeg + Specs[q].EndDeg);
				const FLinearColor RedPulse(CritRed.R, CritRed.G, CritRed.B, 0.55f + 0.45f * Pulse);
				DrawArc(*this, Cx, RingCy, RingR, Specs[q].StartDeg, Mid - 10.0f, 6, RedPulse, 3.2f * S);
				DrawArc(*this, Cx, RingCy, RingR, Mid - 4.0f, Mid + 4.0f, 4, RedPulse, 3.2f * S);
				DrawArc(*this, Cx, RingCy, RingR, Mid + 10.0f, Specs[q].EndDeg, 6, RedPulse, 3.2f * S);
			}
			else
			{
				DrawArc(*this, Cx, RingCy, RingR, Specs[q].StartDeg, Specs[q].EndDeg, 16, FLinearColor(0.30f, 0.52f, 0.50f, 0.28f), 4.0f * S);
				const FLinearColor QCol = (Frac < 0.30f) ? WarnAmber : Mint;
				const float HalfSpan = 0.5f * (Specs[q].EndDeg - Specs[q].StartDeg) * Frac;
				const float Mid = 0.5f * (Specs[q].StartDeg + Specs[q].EndDeg);
				DrawArc(*this, Cx, RingCy, RingR, Mid - HalfSpan, Mid + HalfSpan, 14, QCol, 4.4f * S);
			}
		}

		// Crisp own-ship silhouette inside ring
		DrawOwnShipIcon(*this, Cx, RingCy + 1.0f * S, S, MintBright);

		// Angled wings left (SHIELD) and right (HULL)
		const float WingY = RingCy - 46.0f * S;
		const float WingInX = 56.0f * S;
		const float WingKneeX = 112.0f * S;
		const float WingOutX = 248.0f * S;
		const float BarW = 112.0f * S;

		// Left wing: SHIELD
		const FLinearColor ShdWingCol = (ShieldPct <= 15.0f) ? CritRed : ((ShieldPct <= 45.0f || bFrontDown) ? Mint : Mint);
		DrawLine(Cx - WingInX, RingCy - 10.0f * S, Cx - WingKneeX, WingY, ShdWingCol, 1.8f * S);
		DrawLine(Cx - WingKneeX, WingY, Cx - WingOutX, WingY, MintDim, 1.4f * S);
		DrawLine(Cx - WingOutX, WingY, Cx - WingOutX - 10.0f * S, WingY - 9.0f * S, MintDim, 1.3f * S);
		const FString ShieldValueStr = FString::Printf(TEXT("%d%%"), FMath::RoundToInt(ShieldPct));
		float ValueH = 0.0f;
		const float ShieldValueW = MeasureFontText(Canvas, HudFont, ShieldValueStr, 24.0f * S, FName(TEXT("Bold")), ValueH);
		DrawHudText(Canvas, HudFont, TEXT("SHIELD"), Cx - WingKneeX - 4.0f * S - ShieldValueW - 8.0f * S, WingY - 26.0f * S, 13.5f * S, FName(TEXT("SemiBold")), MintDim, EAlignH::Right);
		DrawHudText(Canvas, HudFont, ShieldValueStr, Cx - WingKneeX - 4.0f * S, WingY - 34.0f * S, 24.0f * S, FName(TEXT("Bold")), MintBright, EAlignH::Right);
		DrawRect(FLinearColor(0.32f, 0.50f, 0.50f, 0.30f), Cx - WingKneeX - BarW, WingY + 7.0f * S, BarW, 4.5f * S);
		const float ShdFillW = BarW * (ShieldPct * 0.01f);
		DrawRect(Mint, Cx - WingKneeX - ShdFillW, WingY + 7.0f * S, ShdFillW, 4.5f * S);

		// Right wing: HULL
		const FLinearColor HullWingCol = bHullCrit ? CritRed : Mint;
		DrawLine(Cx + WingInX, RingCy - 10.0f * S, Cx + WingKneeX, WingY, HullWingCol, 1.8f * S);
		DrawLine(Cx + WingKneeX, WingY, Cx + WingOutX, WingY, bHullCrit ? CritRed : MintDim, 1.4f * S);
		DrawLine(Cx + WingOutX, WingY, Cx + WingOutX + 10.0f * S, WingY - 9.0f * S, bHullCrit ? CritRed : MintDim, 1.3f * S);
		DrawHudText(Canvas, HudFont, TEXT("HULL"), Cx + WingKneeX + 4.0f * S, WingY - 26.0f * S, 13.5f * S, FName(TEXT("SemiBold")), bHullCrit ? CritRed : MintDim);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d%%"), FMath::RoundToInt(HullPct)), Cx + WingOutX - 4.0f * S, WingY - 34.0f * S, 24.0f * S, FName(TEXT("Bold")), bHullCrit ? CritRed : MintBright, EAlignH::Right);
		DrawRect(FLinearColor(0.32f, 0.50f, 0.50f, 0.30f), Cx + WingKneeX, WingY + 7.0f * S, BarW, 4.5f * S);
		DrawRect(HullWingCol, Cx + WingKneeX, WingY + 7.0f * S, BarW * (HullPct * 0.01f), 4.5f * S);
	}

	// -------------------------------------------------------------------------
	// 5. CRITICAL WARNING BANNERS (hud-r3-critical.png)
	// -------------------------------------------------------------------------
	bool bHasCriticalRingWarning = false;
	{
		// Above reticle: >  INCOMING TORPEDO LOCK  <
		FString TopWarnText;
		if (Pawn->GetMissileWarningTimer() > 0.01f)
		{
			TopWarnText = Pawn->GetMissileWarningText().IsEmpty() ? TEXT("INCOMING TORPEDO LOCK") : Pawn->GetMissileWarningText().ToUpper();
		}
		else if (Pawn->GetFlakWarningAlpha() > 0.05f)
		{
			TopWarnText = TEXT("AA FLAK — DESTROY TURRETS");
		}
		else if (Pawn->IsOutOfBounds())
		{
			TopWarnText = TEXT("LEAVING COMBAT ZONE — RETURN TO ARENA");
		}

		if (!TopWarnText.IsEmpty())
		{
			const float WarnY = Cy - 355.0f * S;
			const FLinearColor WarnCol(1.0f, 0.38f, 0.30f, 0.70f + 0.30f * Pulse);
			float TmpH = 0.0f;
			const float Tw = MeasureFontText(Canvas, HudFont, TopWarnText, 24.0f * S, FName(TEXT("Bold")), TmpH);
			DrawHudText(Canvas, HudFont, TopWarnText, Cx, WarnY, 24.0f * S, FName(TEXT("Bold")), WarnCol, EAlignH::Center);
			// Flanking chevrons >   <
			const float ChevX = Tw * 0.5f + 26.0f * S;
			const float ChevY = WarnY + 13.0f * S;
			DrawLine(Cx - ChevX - 7.0f * S, ChevY - 8.0f * S, Cx - ChevX, ChevY, WarnCol, 2.2f * S);
			DrawLine(Cx - ChevX - 7.0f * S, ChevY + 8.0f * S, Cx - ChevX, ChevY, WarnCol, 2.2f * S);
			DrawLine(Cx + ChevX + 7.0f * S, ChevY - 8.0f * S, Cx + ChevX, ChevY, WarnCol, 2.2f * S);
			DrawLine(Cx + ChevX + 7.0f * S, ChevY + 8.0f * S, Cx + ChevX, ChevY, WarnCol, 2.2f * S);
		}

		// Below own-ship ring: FRONT SHIELD DOWN (amber) + HULL CRITICAL (red)
		float BelowY = RingCy + RingR + 28.0f * S;
		FString ShieldDownStr;
		if (ShieldPct <= 0.5f)
		{
			ShieldDownStr = TEXT("SHIELDS DOWN");
		}
		else if (bFrontDown)
		{
			ShieldDownStr = TEXT("FRONT SHIELD DOWN");
		}
		else if (bRearDown)
		{
			ShieldDownStr = TEXT("REAR SHIELD DOWN");
		}
		else if (bPortDown)
		{
			ShieldDownStr = TEXT("PORT SHIELD DOWN");
		}
		else if (bStbdDown)
		{
			ShieldDownStr = TEXT("STBD SHIELD DOWN");
		}

		if (!ShieldDownStr.IsEmpty())
		{
			bHasCriticalRingWarning = true;
			DrawHudText(Canvas, HudFont, ShieldDownStr, Cx, BelowY, 17.0f * S, FName(TEXT("Bold")), WarnAmber, EAlignH::Center);
			BelowY += 24.0f * S;
		}
		if (bHullCrit)
		{
			bHasCriticalRingWarning = true;
			const FLinearColor CritCol(CritRed.R, CritRed.G, CritRed.B, 0.70f + 0.30f * Pulse);
			DrawHudText(Canvas, HudFont, TEXT("HULL CRITICAL"), Cx, BelowY, 22.0f * S, FName(TEXT("Bold")), CritCol, EAlignH::Center);
		}
	}

	// -------------------------------------------------------------------------
	// 6. LEFT FLIGHT CLUSTER (Big speed M/S + vertical throttle ladder + BOOST % + ASSIST ON/OFF)
	// -------------------------------------------------------------------------
	{
		const float LadderX = Cx - 262.0f * S;
		const float LadderTopY = Cy - 104.0f * S;
		const float LadderH = 178.0f * S;
		const float Throttle = FMath::Clamp(Pawn->GetEffectiveThrottle(), 0.0f, 1.0f);
		const int32 SpeedMps = FMath::RoundToInt(Pawn->GetLocalVelocityCm().Size() * 0.01f);

		// Vertical throttle ladder ticks + turn sweet-spot band (50-70% of cruise speed)
		const int32 NumTicks = 22;
		const float FilledTopY = LadderTopY + LadderH * (1.0f - Throttle);
		const float SweetBottomY = LadderTopY + LadderH * (1.0f - 0.50f);
		const float SweetTopY = LadderTopY + LadderH * (1.0f - 0.70f);
		const float CruiseMaxMps = SpaceArenaServerRules::Get().MaxSpeedMps;
		const float SpeedFrac = (CruiseMaxMps > 0.0f)
			? ((Pawn->GetLocalVelocityCm().Size() * 0.01f) / CruiseMaxMps)
			: 0.0f;
		const bool bInSweetSpot = !Pawn->IsBoosting() && SpeedFrac >= 0.50f && SpeedFrac <= 0.70f;
		const FLinearColor SweetBandCol = bInSweetSpot
			? FLinearColor(0.24f, 0.96f, 0.56f, 0.42f)
			: FLinearColor(0.24f, 0.90f, 0.52f, 0.18f);
		const FLinearColor SweetAccentCol = bInSweetSpot
			? FLinearColor(0.34f, 1.0f, 0.64f, 0.98f)
			: FLinearColor(0.26f, 0.88f, 0.54f, 0.65f);
		DrawRect(SweetBandCol, LadderX - 3.0f * S, SweetTopY, 15.0f * S, SweetBottomY - SweetTopY);
		DrawLine(LadderX - 3.0f * S, SweetTopY, LadderX + 12.0f * S, SweetTopY, SweetAccentCol, 1.2f * S);
		DrawLine(LadderX - 3.0f * S, SweetBottomY, LadderX + 12.0f * S, SweetBottomY, SweetAccentCol, 1.2f * S);

		const FLinearColor BarFillCol = bInSweetSpot ? SweetAccentCol : Mint;
		const FLinearColor CaretCol = bInSweetSpot ? SweetAccentCol : MintBright;
		DrawLine(LadderX, LadderTopY, LadderX, LadderTopY + LadderH, MintHair, 1.4f * S);
		DrawLine(LadderX, FilledTopY, LadderX, LadderTopY + LadderH, BarFillCol, 3.0f * S);
		for (int32 i = 0; i <= NumTicks; ++i)
		{
			const float T = static_cast<float>(i) / static_cast<float>(NumTicks);
			const float Ty = LadderTopY + LadderH * (1.0f - T);
			const bool bMajor = (i % 5 == 0);
			const float Tw = bMajor ? 10.0f * S : 5.5f * S;
			const FLinearColor TickCol = (T <= Throttle + 0.01f)
				? BarFillCol
				: ((T >= 0.49f && T <= 0.71f) ? SweetAccentCol : MintHair);
			DrawLine(LadderX + 2.0f * S, Ty, LadderX + 2.0f * S + Tw, Ty, TickCol, bMajor ? 1.5f * S : 1.0f * S);
		}

		// Right-pointing caret at current throttle
		const float CaretX = LadderX - 10.0f * S;
		DrawLine(CaretX, FilledTopY - 4.5f * S, CaretX + 6.5f * S, FilledTopY, CaretCol, 1.8f * S);
		DrawLine(CaretX, FilledTopY + 4.5f * S, CaretX + 6.5f * S, FilledTopY, CaretCol, 1.8f * S);
		DrawLine(CaretX, FilledTopY - 4.5f * S, CaretX, FilledTopY + 4.5f * S, CaretCol, 1.6f * S);

		// Big speed readout + M/S
		const float TextRightX = LadderX - 22.0f * S;
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d"), SpeedMps), TextRightX, LadderTopY + 8.0f * S, 37.0f * S, FName(TEXT("Bold")), MintBright, EAlignH::Right);
		DrawHudText(Canvas, HudFont, TEXT("M/S"), TextRightX, LadderTopY + 62.0f * S, 13.0f * S, FName(TEXT("SemiBold")), MintDim, EAlignH::Right);

		// BOOST % + 8-segment horizontal bar
		const float BoostY = LadderTopY + 104.0f * S;
		const bool bBoosting = Pawn->IsBoosting();
		const float BoostFrac = bBoosting ? 0.60f : 1.0f;
		const int32 BoostPct = FMath::RoundToInt(BoostFrac * 100.0f);
		DrawHudText(Canvas, HudFont, TEXT("BOOST"), TextRightX - 84.0f * S, BoostY, 12.5f * S, FName(TEXT("SemiBold")), MintDim);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d%%"), BoostPct), TextRightX, BoostY, 13.0f * S, FName(TEXT("Bold")), bBoosting ? WarnAmber : MintBright, EAlignH::Right);
		DrawSegmentedBar(*this, TextRightX - 84.0f * S, BoostY + 19.0f * S, 84.0f * S, 5.5f * S, 8, BoostFrac, bBoosting ? WarnAmber : Mint, FLinearColor(0.32f, 0.50f, 0.50f, 0.28f), 2.5f * S);

		// ASSIST ON / MATCH SPD
		FString AssistStr = Pawn->IsMatchingTargetSpeed() ? TEXT("MATCH SPD") : TEXT("ASSIST ON");
		if (Pawn->IsAutoMatchSpeed())
		{
			AssistStr += TEXT(" · AUTO");
		}
		DrawHudText(Canvas, HudFont, AssistStr, TextRightX, BoostY + 42.0f * S, 13.5f * S, FName(TEXT("Bold")), MintBright, EAlignH::Right);
		const float TargetSpdMps = Pawn->GetTargetSpeedMps();
		if (TargetSpdMps >= 0.0f)
		{
			DrawHudText(Canvas, HudFont, FString::Printf(TEXT("TGT %d M/S"), FMath::RoundToInt(TargetSpdMps)), TextRightX, BoostY + 62.0f * S, 12.5f * S, FName(TEXT("SemiBold")), MintDim, EAlignH::Right);
		}
	}

	// -------------------------------------------------------------------------
	// 7. RIGHT WEAPONS STACK (LASER + BALLISTIC, AF MISSILE n/Max, TORPEDO n/Max)
	// -------------------------------------------------------------------------
	{
		const float Wx = RightStackX;
		const float Wy = RightStackY;
		const float StackW = 204.0f * S;

		// Row 1: /// LASER + BALLISTIC + heat/ready bar
		for (int32 s = 0; s < 3; ++s)
		{
			const float Sx = Wx + static_cast<float>(s) * 7.5f * S;
			DrawLine(Sx, Wy + 14.0f * S, Sx + 5.5f * S, Wy + 3.0f * S, Mint, 2.0f * S);
		}
		DrawHudText(Canvas, HudFont, TEXT("LASER + BALLISTIC"), Wx + 38.0f * S, Wy, 14.5f * S, FName(TEXT("Bold")), MintBright);
		const float HeatFrac = FMath::Clamp(0.28f + Pawn->GetWeaponFlashAlpha() * 0.72f, 0.0f, 1.0f);
		DrawSegmentedBar(*this, Wx + 38.0f * S, Wy + 21.0f * S, StackW - 38.0f * S, 4.0f * S, 12, HeatFrac, (HeatFrac > 0.80f) ? WarnAmber : Mint, FLinearColor(0.32f, 0.50f, 0.50f, 0.28f), 2.2f * S);

		const bool bMslSelected = (Pawn->GetSelectedSecondary() == ESecondary::Missile);
		const bool bTorpSelected = !bMslSelected;
		const FLinearColor BankDim(0.42f, 0.62f, 0.62f, 0.45f);
		const FLinearColor BankDimTrack(0.24f, 0.38f, 0.38f, 0.22f);

		// Row 2: AF MISSILE n/MaxMissiles + NO LOCK / LOCK
		const float MslY = Wy + 56.0f * S;
		const int32 MslAmmo = Pawn->GetMissileAmmo();
		const int32 MslMax = FMath::Max(1, Pawn->GetMaxMissiles());
		const bool bMslLocked = bMslSelected && Pawn->IsMissileLocked();
		const float MslLockProg = bMslSelected ? Pawn->GetMissileLockProgress() : 0.0f;
		const FLinearColor MslRingCol = !bMslSelected
			? BankDim
			: (bMslLocked ? CritRed : ((MslLockProg > 0.02f) ? WarnAmber : Mint));
		const FLinearColor MslLabelCol = bMslSelected ? MintBright : BankDim;
		const FLinearColor MslAmmoCol = (MslAmmo <= 0) ? CritRed : (bMslSelected ? MintBright : BankDim);

		if (bMslSelected)
		{
			DrawLine(Wx - 4.0f * S, MslY + 1.0f * S, Wx - 4.0f * S, MslY + 31.0f * S, MintBright, 2.5f * S);
		}
		DrawEllipseOutline(Wx + 15.0f * S, MslY + 15.0f * S, 16.0f * S, 16.0f * S, 24, MslRingCol, 1.6f * S);
		DrawMissileIcon(*this, Wx + 15.0f * S, MslY + 15.0f * S, 14.0f * S, MslLabelCol);
		DrawHudText(Canvas, HudFont, bMslSelected ? TEXT("> AF MISSILE") : TEXT("AF MISSILE"), Wx + 42.0f * S, MslY - 1.0f * S, 15.5f * S, FName(TEXT("Bold")), MslLabelCol);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d/%d"), MslAmmo, MslMax), Wx + StackW, MslY - 3.0f * S, 18.5f * S, FName(TEXT("Bold")), MslAmmoCol, EAlignH::Right);

		const FString MslStateStr = !bMslSelected
			? TEXT("STANDBY")
			: (bMslLocked
				? TEXT("LOCK")
				: ((MslLockProg > 0.02f) ? FString::Printf(TEXT("LOCKING %d%%"), FMath::RoundToInt(MslLockProg * 100.0f)) : TEXT("NO LOCK")));
		const FLinearColor MslStateCol = !bMslSelected
			? BankDim
			: (bMslLocked ? CritRed : ((MslLockProg > 0.02f) ? WarnAmber : MintDim));
		DrawHudText(Canvas, HudFont, MslStateStr, Wx + 42.0f * S, MslY + 19.0f * S, 12.0f * S, FName(TEXT("SemiBold")), MslStateCol);

		// Row 3: TORPEDO n/MaxTorpedoes + cooldown seconds + segmented bar
		const float TorpY = MslY + 58.0f * S;
		const int32 TorpAmmo = Pawn->GetTorpedoAmmo();
		const int32 TorpMax = FMath::Max(1, Pawn->GetMaxTorpedoes());
		const float TorpCdSec = FMath::Max(0.0f, Pawn->GetTorpedoReloadRemainingSec());
		const float TorpCdProg = FMath::Clamp(Pawn->GetTorpedoCooldownProgress(), 0.0f, 1.0f);
		const bool bTorpReady = (TorpAmmo > 0 && TorpCdSec <= 0.05f);
		const FLinearColor TorpLabelCol = bTorpSelected ? MintBright : BankDim;
		const FLinearColor TorpAmmoCol = (TorpAmmo <= 0) ? CritRed : (bTorpSelected ? MintBright : BankDim);
		const FLinearColor TorpArcCol = !bTorpSelected ? BankDim : (bTorpReady ? Mint : WarnAmber);

		if (bTorpSelected)
		{
			DrawLine(Wx - 4.0f * S, TorpY + 1.0f * S, Wx - 4.0f * S, TorpY + 31.0f * S, MintBright, 2.5f * S);
		}
		DrawEllipseOutline(Wx + 15.0f * S, TorpY + 15.0f * S, 16.0f * S, 16.0f * S, 24, bTorpSelected ? MintHair : BankDimTrack, 1.4f * S);
		DrawArc(*this, Wx + 15.0f * S, TorpY + 15.0f * S, 16.0f * S, -90.0f, -90.0f + 360.0f * TorpCdProg, 22, TorpArcCol, 2.0f * S);
		DrawMissileIcon(*this, Wx + 15.0f * S, TorpY + 15.0f * S, 13.0f * S, (bTorpSelected && bTorpReady) ? MintBright : BankDim);

		DrawHudText(Canvas, HudFont, bTorpSelected ? TEXT("> TORPEDO") : TEXT("TORPEDO"), Wx + 42.0f * S, TorpY - 1.0f * S, 15.5f * S, FName(TEXT("Bold")), TorpLabelCol);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("%d/%d"), TorpAmmo, TorpMax), Wx + StackW, TorpY - 3.0f * S, 18.5f * S, FName(TEXT("Bold")), TorpAmmoCol, EAlignH::Right);

		const FString TorpCdStr = (TorpCdSec > 0.05f)
			? FString::Printf(TEXT("%.1f S"), TorpCdSec)
			: ((TorpAmmo > 0) ? (bTorpSelected ? TEXT("READY") : TEXT("STANDBY")) : TEXT("EMPTY"));
		const FLinearColor TorpCdCol = !bTorpSelected ? BankDim : ((TorpCdSec > 0.05f) ? Mint : MintDim);
		DrawHudText(Canvas, HudFont, TorpCdStr, Wx + 42.0f * S, TorpY + 19.0f * S, 12.0f * S, FName(TEXT("SemiBold")), TorpCdCol);
		DrawSegmentedBar(*this, Wx + 90.0f * S, TorpY + 28.0f * S, StackW - 90.0f * S, 5.0f * S, 8, TorpCdProg, TorpArcCol, bTorpSelected ? FLinearColor(0.32f, 0.50f, 0.50f, 0.28f) : BankDimTrack, 2.5f * S);

		DrawHudText(Canvas, HudFont, TEXT("WHEEL  SECONDARY"), Wx + 42.0f * S, TorpY + 46.0f * S, 11.5f * S, FName(TEXT("SemiBold")), MintDim);
	}

	// -------------------------------------------------------------------------
	// 8. BOTTOM-RIGHT TARGET-CARRIER SCHEMATIC PANEL & CONTEXTUAL KEY HINTS
	// -------------------------------------------------------------------------
	DrawCarrierGhostHologram(Pawn, LockedSubForHolo, FVector2D(HoloX, HoloY), FVector2D(HoloW, HoloH), HudFont, S);
	if (!Battle.bRoundOver)
	{
		DrawKeyHints(Pawn, HudFont, S, true, bHasCriticalRingWarning, FVector2D(HoloX, HoloY));

		if (!Pawn->IsLocalDead())
		{
			const uint8 DockPhase = Pawn->GetDockPhase();
			const bool bShowLandPrompt = (DockPhase == SpaceArenaDock::DockPhaseNone) && Pawn->CanRequestDock();
			if (DockPhase != SpaceArenaDock::DockPhaseNone || bShowLandPrompt)
			{
				const float DockFontPt = 11.5f * S;
				const float DockKeyPadX = 6.0f * S;
				const float DockKeyGap = 4.0f * S;
				const float DockKeyToLabelGap = 6.5f * S;
				const float DockItemGap = 14.0f * S;
				const float DockStripPadX = 10.0f * S;
				const float DockStripH = 28.0f * S;
				const float DockStripY = H - DockStripH - 58.0f * S;

				if (DockPhase == SpaceArenaDock::DockPhaseLanded)
				{
					DrawHudText(
						Canvas, HudFont, TEXT("REARMING"),
						Cx, DockStripY - 22.0f * S, 13.0f * S, FName(TEXT("SemiBold")), MintBright, EAlignH::Center
					);
					TArray<FHudKeyHintItem> LaunchItems;
					LaunchItems.Add(FHudKeyHintItem{ { FString(TEXT("L")), FString(TEXT("THROTTLE")) }, FString(TEXT("LAUNCH")) });
					const float DockStripW = HudMeasureHintStripWidth(
						Canvas, HudFont, LaunchItems, DockFontPt, DockKeyPadX, DockKeyGap, DockKeyToLabelGap, DockItemGap, DockStripPadX
					);
					HudDrawHintStrip(
						*this, Canvas, HudFont, Cx - DockStripW * 0.5f, DockStripY, DockStripW, DockStripH,
						LaunchItems, DockFontPt, DockKeyPadX, DockKeyGap, DockKeyToLabelGap, DockItemGap, DockStripPadX, 1.0f, true
					);
				}
				else if (DockPhase == SpaceArenaDock::DockPhaseApproach)
				{
					const FString ApproachLabel = Pawn->IsExteriorDockApproach()
						? FString(TEXT("APPROACH"))
						: FString(TEXT("LANDING…"));
					DrawHudText(
						Canvas, HudFont, ApproachLabel,
						Cx, DockStripY - 22.0f * S, 13.0f * S, FName(TEXT("SemiBold")), MintBright, EAlignH::Center
					);
					TArray<FHudKeyHintItem> AbortItems;
					AbortItems.Add(FHudKeyHintItem{ { FString(TEXT("L")) }, FString(TEXT("ABORT")) });
					const float DockStripW = HudMeasureHintStripWidth(
						Canvas, HudFont, AbortItems, DockFontPt, DockKeyPadX, DockKeyGap, DockKeyToLabelGap, DockItemGap, DockStripPadX
					);
					HudDrawHintStrip(
						*this, Canvas, HudFont, Cx - DockStripW * 0.5f, DockStripY, DockStripW, DockStripH,
						AbortItems, DockFontPt, DockKeyPadX, DockKeyGap, DockKeyToLabelGap, DockItemGap, DockStripPadX, 1.0f, true
					);
				}
				else if (bShowLandPrompt)
				{
					TArray<FHudKeyHintItem> LandItems;
					LandItems.Add(FHudKeyHintItem{ { FString(TEXT("L")) }, FString(TEXT("LAND")) });
					const float DockStripW = HudMeasureHintStripWidth(
						Canvas, HudFont, LandItems, DockFontPt, DockKeyPadX, DockKeyGap, DockKeyToLabelGap, DockItemGap, DockStripPadX
					);
					HudDrawHintStrip(
						*this, Canvas, HudFont, Cx - DockStripW * 0.5f, DockStripY, DockStripW, DockStripH,
						LandItems, DockFontPt, DockKeyPadX, DockKeyGap, DockKeyToLabelGap, DockItemGap, DockStripPadX, 1.0f, true
					);
				}
			}
		}
	}

	// -------------------------------------------------------------------------
	// 9. ROUND-OVER / VICTORY OVERLAY (when match ends)
	// -------------------------------------------------------------------------
	if (Battle.bRoundOver)
	{
		const bool bWon = (Battle.WinnerTeam == LocalTeam);
		const FString Banner = bWon ? TEXT("VICTORY — ENEMY CARRIER DESTROYED") : TEXT("DEFEAT — FRIENDLY CARRIER LOST");
		const FLinearColor BannerCol = bWon ? AuroraBlue : CritRed;
		DrawRect(FLinearColor(0.01f, 0.02f, 0.03f, 0.72f), Cx - 320.0f * S, Cy - 52.0f * S, 640.0f * S, 104.0f * S);
		DrawHudText(Canvas, HudFont, Banner, Cx, Cy - 28.0f * S, 28.0f * S, FName(TEXT("Bold")), BannerCol, EAlignH::Center);
		DrawHudText(Canvas, HudFont, FString::Printf(TEXT("NEXT SORTIE IN %ds"), FMath::Max(0, FMath::CeilToInt(Battle.NextSortieSecs))), Cx, Cy + 12.0f * S, 16.0f * S, FName(TEXT("SemiBold")), MintDim, EAlignH::Center);
	}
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
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
	const float Delay = ASpaceArenaPawn::GetLocalRespawnDelaySec();

	// Respawn countdown: normalized over the shared delay, never shows 0.0s, full bar while awaiting the server
	TestEqual(TEXT("Fresh death label"), FormatRespawnLabel(Delay), FString(TEXT("RESPAWN IN 4.0s")));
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaHudCarrierCutawayAndLabelsTest,
	"SpaceArena.Hud.CarrierCutawayAndLabels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FSpaceArenaHudCarrierCutawayAndLabelsTest::RunTest(const FString&)
{
	using namespace SpaceArenaAssault;

	auto MakeSub = [](int64 Id, int32 Kind, bool bAlive, float Hp, float MaxHp, const FVector& PosCm)
	{
		FDisplayedRemoteShip Sub;
		Sub.EntityId = Id;
		Sub.EntityKind = Kind;
		Sub.bAlive = bAlive;
		Sub.Hp = Hp;
		Sub.MaxHp = MaxHp;
		Sub.PositionCm = PosCm;
		return Sub;
	};

	// 1. Empty subsystems: 0 nodes, no selection, no false lock
	{
		const TArray<FDisplayedRemoteShip> EmptySubs;
		const FCarrierCutawayState State = BuildCarrierCutawayState(true, EmptySubs, -1, 999, 1.0f, true, 6, false);
		TestEqual(TEXT("Empty cutaway has 0 nodes"), State.Nodes.Num(), 0);
		TestEqual(TEXT("Empty cutaway CoreNodeIndex is -1"), State.CoreNodeIndex, -1);
		TestEqual(TEXT("Empty cutaway TurTotal defaults to 12"), State.TurTotal, 12);
		TestEqual(TEXT("Empty cutaway EngTotal defaults to 4"), State.EngTotal, 4);
		TestEqual(TEXT("Empty cutaway ShdTotal defaults to 2"), State.ShdTotal, 2);
		TestTrue(TEXT("Empty cutaway defaults shields up (fail-closed)"), State.bShieldsUp);
		TestFalse(TEXT("Core stays locked on empty cutaway"), State.bCoreUnlocked);
		TestFalse(TEXT("No false selection on empty cutaway"), State.bHasSelectedSubsystem);
		TestFalse(TEXT("No false lock on empty cutaway"), State.bLockActive);
		TestFalse(TEXT("Footer does not use ANY TARGET ORDER wording"), State.FooterText.Contains(TEXT("ANY TARGET ORDER")));
	}

	// 2. Aurora (team 1): 2 ShieldGen, 12 Turrets (4 deck + 2 ventral + 4 flank + 2 stern), 4 Engines, 1 locked Core -> 18 outer
	{
		const FTransform AuroraXf(FRotator(0.0, SpaceArenaAssault::CarrierYawDeg(1), 0.0), SpaceArenaAssault::CarrierOriginCm(1));
		auto AuroraPos = [&](double Xm, double Ym, double Zm)
		{
			return AuroraXf.TransformPosition(FVector(Xm * 100.0, Ym * 100.0, Zm * 100.0));
		};

		TArray<FDisplayedRemoteShip> Subs;
		Subs.Add(MakeSub(101, ShieldGen, true,  420.0f, 600.0f, AuroraPos(-520.0,    5.0,  110.0)));
		Subs.Add(MakeSub(102, ShieldGen, true,  600.0f, 600.0f, AuroraPos( 350.0,    5.0,  110.0)));
		Subs.Add(MakeSub(103, Turret,    false,   0.0f, 350.0f, AuroraPos(-300.0,  -65.0,  150.0))); // dorsal dead
		Subs.Add(MakeSub(104, Turret,    true,  350.0f, 350.0f, AuroraPos(-300.0,   65.0,  150.0))); // dorsal alive
		Subs.Add(MakeSub(110, Turret,    true,  350.0f, 350.0f, AuroraPos( 120.0,  -60.0,  140.0))); // dorsal alive
		Subs.Add(MakeSub(111, Turret,    true,  350.0f, 350.0f, AuroraPos( 120.0,   60.0,  140.0))); // dorsal alive
		Subs.Add(MakeSub(112, Turret,    true,  350.0f, 350.0f, AuroraPos(-100.0,  -55.0, -110.0))); // ventral alive
		Subs.Add(MakeSub(113, Turret,    false,   0.0f, 350.0f, AuroraPos( 200.0,   55.0, -110.0))); // ventral dead
		Subs.Add(MakeSub(114, Turret,    true,  350.0f, 350.0f, AuroraPos(-200.0, -180.0,   20.0))); // flank -Y
		Subs.Add(MakeSub(115, Turret,    true,  350.0f, 350.0f, AuroraPos(-200.0,  180.0,   20.0))); // flank +Y
		Subs.Add(MakeSub(116, Turret,    true,  350.0f, 350.0f, AuroraPos( 220.0, -175.0,   20.0))); // flank -Y
		Subs.Add(MakeSub(117, Turret,    true,  350.0f, 350.0f, AuroraPos( 220.0,  175.0,   20.0))); // flank +Y
		Subs.Add(MakeSub(118, Turret,    true,  350.0f, 350.0f, AuroraPos(-1320.0, -90.0,   50.0))); // stern -Y
		Subs.Add(MakeSub(119, Turret,    true,  350.0f, 350.0f, AuroraPos(-1320.0,  90.0,   50.0))); // stern +Y
		Subs.Add(MakeSub(105, Engine,    true,  500.0f, 500.0f, AuroraPos(-1350.0, -170.0,   30.0)));
		Subs.Add(MakeSub(106, Engine,    true,  350.0f, 500.0f, AuroraPos(-1350.0,  -60.0,   30.0)));
		Subs.Add(MakeSub(107, Engine,    false,   0.0f, 500.0f, AuroraPos(-1350.0,   60.0,  -30.0)));
		Subs.Add(MakeSub(108, Engine,    true,  500.0f, 500.0f, AuroraPos(-1350.0,  170.0,  -30.0)));
		Subs.Add(MakeSub(109, Core,      true, 2800.0f, 2800.0f, AuroraPos(0.0, 0.0, 0.0)));

		const FCarrierCutawayState FighterLocked = BuildCarrierCutawayState(false, Subs, -1, 555, 1.0f, true, 6, false);
		TestEqual(TEXT("Aurora OuterSeenCount == 18"), FighterLocked.OuterSeenCount, 18);
		TestEqual(TEXT("Aurora OuterAliveCount == 15"), FighterLocked.OuterAliveCount, 15);
		TestEqual(TEXT("Aurora TurTotal == 12"), FighterLocked.TurTotal, 12);
		TestEqual(TEXT("Aurora TurAlive == 10"), FighterLocked.TurAlive, 10);
		TestEqual(TEXT("Aurora EngTotal == 4"), FighterLocked.EngTotal, 4);
		TestEqual(TEXT("Aurora EngAlive == 3"), FighterLocked.EngAlive, 3);
		TestEqual(TEXT("Aurora ShdTotal == 2"), FighterLocked.ShdTotal, 2);
		TestEqual(TEXT("Aurora ShdAlive == 2"), FighterLocked.ShdAlive, 2);
		TestTrue(TEXT("Shields up while ShieldGens alive"), FighterLocked.bShieldsUp);
		TestFalse(TEXT("Core stays locked while shields and engines alive"), FighterLocked.bCoreUnlocked);
		TestTrue(TEXT("CoreNodeIndex valid"), FighterLocked.CoreNodeIndex >= 0);
		TestEqual(TEXT("Core is Locked"), static_cast<uint8>(FighterLocked.Nodes[FighterLocked.CoreNodeIndex].State), static_cast<uint8>(ECarrierCutawayNodeState::Locked));
		TestFalse(TEXT("Fighter lock never selects cutaway node"), FighterLocked.bHasSelectedSubsystem);

		// Verify local-frame bbox UV projection, SHIELDED state, and ±lateral separation for flank pairs
		float DorsalV = 1.0f, VentralV = 0.0f, EngineU = 1.0f;
		FVector2D FlankNegUv = FVector2D::ZeroVector, FlankPosUv = FVector2D::ZeroVector;
		ECarrierCutawayNodeState Turret104State = ECarrierCutawayNodeState::Unknown;
		ECarrierCutawayNodeState Shield101State = ECarrierCutawayNodeState::Unknown;
		for (const FCarrierCutawayNode& N : FighterLocked.Nodes)
		{
			if (N.EntityId == 101) Shield101State = N.State;
			if (N.EntityId == 104) { DorsalV = N.SpriteUv.Y; Turret104State = N.State; }
			if (N.EntityId == 112) VentralV = N.SpriteUv.Y;
			if (N.EntityId == 114) FlankNegUv = N.SpriteUv;
			if (N.EntityId == 115) FlankPosUv = N.SpriteUv;
			if (N.EntityId == 105) EngineU = N.SpriteUv.X;
		}
		TestEqual(TEXT("ShieldGen stays Alive while shields up"), static_cast<uint8>(Shield101State), static_cast<uint8>(ECarrierCutawayNodeState::Alive));
		TestEqual(TEXT("Turret is Shielded while ShieldGen alive"), static_cast<uint8>(Turret104State), static_cast<uint8>(ECarrierCutawayNodeState::Shielded));
		TestTrue(TEXT("Dorsal turret projects above ventral turret (smaller V)"), DorsalV < VentralV);
		TestTrue(TEXT("Stern engine projects near left edge (U < 0.10)"), EngineU < 0.10f);
		TestTrue(TEXT("Flank ±Y turret pair is separated in cutaway UV"), FMath::Abs(FlankNegUv.Y - FlankPosUv.Y) >= 0.05f);

		// Selecting shielded Engine 106 shows SHIELDED + individual HP 350/500
		const FCarrierCutawayState EngSelected = BuildCarrierCutawayState(false, Subs, 106, 106, 1.0f, true, 6, false);
		TestTrue(TEXT("Shielded Engine selected"), EngSelected.bHasSelectedSubsystem);
		TestTrue(TEXT("SelectedSummaryText includes SHIELDED"), EngSelected.SelectedSummaryText.Contains(TEXT("SHIELDED")));
		TestTrue(TEXT("SelectedSummaryText includes 350/500 HP"), EngSelected.SelectedSummaryText.Contains(TEXT("350/500 HP")));

		// Selecting dead subsystem 103 or locked Core 109 never marks selected
		const FCarrierCutawayState DeadSelected = BuildCarrierCutawayState(false, Subs, 103, 103, 1.0f, true, 6, false);
		TestFalse(TEXT("Dead subsystem is not selected"), DeadSelected.bHasSelectedSubsystem);
		const FCarrierCutawayState LockedCoreSelected = BuildCarrierCutawayState(false, Subs, 109, 109, 1.0f, true, 6, false);
		TestFalse(TEXT("Locked Core cannot be selected"), LockedCoreSelected.bHasSelectedSubsystem);
	}

	// 3. Bastion (team 2): all ShieldGens + Engines dead while turrets remain alive -> Core unlocks (turrets optional)
	{
		const FTransform BastionXf(FRotator(0.0, SpaceArenaAssault::CarrierYawDeg(2), 0.0), SpaceArenaAssault::CarrierOriginCm(2));
		auto BastionPos = [&](double Xm, double Ym, double Zm)
		{
			return BastionXf.TransformPosition(FVector(Xm * 100.0, Ym * 100.0, Zm * 100.0));
		};

		TArray<FDisplayedRemoteShip> Subs;
		Subs.Add(MakeSub(201, ShieldGen, false, 0.0f, 600.0f, BastionPos(-100.0,   3.0,  200.0)));
		Subs.Add(MakeSub(202, ShieldGen, false, 0.0f, 600.0f, BastionPos( 600.0,   7.0,  200.0)));
		Subs.Add(MakeSub(203, Turret,    true, 350.0f, 350.0f, BastionPos(-420.0, -70.0,  240.0)));
		Subs.Add(MakeSub(204, Turret,    true, 350.0f, 350.0f, BastionPos(-420.0,  70.0,  240.0)));
		Subs.Add(MakeSub(205, Engine,    false, 0.0f, 500.0f, BastionPos(-1420.0, -70.0,  62.0)));
		Subs.Add(MakeSub(206, Engine,    false, 0.0f, 500.0f, BastionPos(-1420.0, -70.0, -18.0)));
		Subs.Add(MakeSub(207, Engine,    false, 0.0f, 500.0f, BastionPos(-1420.0,  70.0,  62.0)));
		Subs.Add(MakeSub(208, Engine,    false, 0.0f, 500.0f, BastionPos(-1420.0,  70.0, -18.0)));
		Subs.Add(MakeSub(209, Core,      true, 2100.0f, 2800.0f, BastionPos(0.0, 0.0, 100.0)));

		const FCarrierCutawayState UnlockedIdle = BuildCarrierCutawayState(true, Subs, -1, -1, 0.0f, false, 6, false);
		TestFalse(TEXT("Shields down when all ShieldGens dead"), UnlockedIdle.bShieldsUp);
		TestTrue(TEXT("Bastion Core unlocks once gens+engines dead even with turrets alive"), UnlockedIdle.bCoreUnlocked);
		TestEqual(TEXT("Bastion Core state Alive"), static_cast<uint8>(UnlockedIdle.Nodes[UnlockedIdle.CoreNodeIndex].State), static_cast<uint8>(ECarrierCutawayNodeState::Alive));
		TestEqual(TEXT("Bastion Core HP 2100"), UnlockedIdle.Nodes[UnlockedIdle.CoreNodeIndex].Hp, 2100);
		TestTrue(TEXT("Unlocked unselected footer says FIRE AT HULL"), UnlockedIdle.FooterText.Contains(TEXT("FIRE AT HULL")));

		const FCarrierCutawayState CoreSelected = BuildCarrierCutawayState(true, Subs, 209, 209, 1.0f, true, 6, false);
		TestTrue(TEXT("Unlocked Core can be selected"), CoreSelected.bHasSelectedSubsystem);
		TestTrue(TEXT("Core selection shows 2100/2800 HP"), CoreSelected.SelectedSummaryText.Contains(TEXT("2100/2800 HP")));
	}

	// 4. Objective text progression: Shield Emitters -> Engines -> Core Unlocked
	{
		const FString PreRep = FormatCarrierObjectiveText(0, 0, false);
		TestFalse(TEXT("Pre-replication objective never prematurely says FIRE AT HULL"), PreRep.Contains(TEXT("FIRE AT HULL")));
		TestTrue(TEXT("Pre-replication objective prompts SHIELD EMITTERS"), PreRep.Contains(TEXT("SHIELD EMITTERS")));

		const FString ShieldStage = FormatCarrierObjectiveText(2, 4, false);
		TestTrue(TEXT("Shield stage says DESTROY SHIELD EMITTERS"), ShieldStage.Contains(TEXT("DESTROY SHIELD EMITTERS")));

		const FString EngineStage = FormatCarrierObjectiveText(0, 3, false);
		TestTrue(TEXT("Engine stage says DESTROY ENGINES"), EngineStage.Contains(TEXT("DESTROY ENGINES")));
		TestTrue(TEXT("Engine stage says CORE LOCKED"), EngineStage.Contains(TEXT("CORE LOCKED")));

		const FString Unlocked = FormatCarrierObjectiveText(0, 0, true);
		TestTrue(TEXT("Unlocked objective says FIRE AT HULL"), Unlocked.Contains(TEXT("FIRE AT HULL")));
	}

	// 5. Projectile filter contract (Plasma=7 is non-targetable projectile; Torpedo=5 remains interceptable)
	{
		TestTrue(TEXT("Plasma is projectile"), IsProjectile(EKind::Plasma));
		TestFalse(TEXT("Torpedo is not a non-targetable plasma projectile"), IsProjectile(EKind::Torpedo));
		TestFalse(TEXT("Fighter is not projectile"), IsProjectile(EKind::Fighter));
		TestFalse(TEXT("Turret is not projectile"), IsProjectile(EKind::Turret));
	}

	// 6. Optical lock label: no countdown for Carriers held lock; other modes preserve countdown
	{
		const FString CarriersLock = FormatOpticalLockLabel(true, true, 1.0f, 2.4f);
		TestEqual(TEXT("Carriers held lock has no countdown"), CarriersLock, FString(TEXT("MISSILE LOCK")));
		const FString ArenaLock = FormatOpticalLockLabel(false, true, 1.0f, 2.4f);
		TestEqual(TEXT("Non-Carriers held lock preserves countdown"), ArenaLock, FString(TEXT("MSL LOCK  2.4S")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FControlsOverlayLayoutTest,
	"SpaceArena.Hud.ControlsOverlayLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

bool FControlsOverlayLayoutTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const int32 ExpectedTotalRows = static_cast<int32>(UE_ARRAY_COUNT(SpaceArenaKeybinds::Bindings));

	const FVector2D Viewports[] = {
		FVector2D(1280.0f, 720.0f),
		FVector2D(1920.0f, 1080.0f),
		FVector2D(3440.0f, 1440.0f),
	};

	for (const FVector2D& Vp : Viewports)
	{
		const float VpW = static_cast<float>(Vp.X);
		const float VpH = static_cast<float>(Vp.Y);
		const FHudControlsOverlayLayout Layout = HudComputeControlsOverlayLayout(VpW, VpH);
		const FString Tag = FString::Printf(TEXT("%dx%d"), FMath::RoundToInt(VpW), FMath::RoundToInt(VpH));

		TestTrue(FString::Printf(TEXT("[%s] PanelRect valid"), *Tag), Layout.PanelRect.IsValid());
		TestTrue(FString::Printf(TEXT("[%s] Panel inside viewport X"), *Tag), Layout.PanelRect.MinX >= 0.0f && Layout.PanelRect.MaxX <= VpW);
		TestTrue(FString::Printf(TEXT("[%s] Panel inside viewport Y"), *Tag), Layout.PanelRect.MinY >= 0.0f && Layout.PanelRect.MaxY <= VpH);

		TestEqual(FString::Printf(TEXT("[%s] TotalRows == Bindings count"), *Tag), Layout.TotalRows, ExpectedTotalRows);
		TestEqual(
			FString::Printf(TEXT("[%s] Sum of column row counts == TotalRows"), *Tag),
			Layout.ColumnRowCounts[0] + Layout.ColumnRowCounts[1] + Layout.ColumnRowCounts[2],
			ExpectedTotalRows);

		for (int32 ColA = 0; ColA < 3; ++ColA)
		{
			const FHudRect& RectA = Layout.Columns[ColA];
			TestTrue(FString::Printf(TEXT("[%s] Column %d valid"), *Tag, ColA), RectA.IsValid());
			TestTrue(FString::Printf(TEXT("[%s] Column %d inside viewport"), *Tag, ColA),
				RectA.MinX >= 0.0f && RectA.MaxX <= VpW && RectA.MinY >= 0.0f && RectA.MaxY <= VpH);
			TestTrue(FString::Printf(TEXT("[%s] Column %d inside panel"), *Tag, ColA),
				RectA.MinX >= Layout.PanelRect.MinX && RectA.MaxX <= Layout.PanelRect.MaxX &&
				RectA.MinY >= Layout.PanelRect.MinY && RectA.MaxY <= Layout.PanelRect.MaxY);

			const float NeededH = Layout.SectionHeaderH + static_cast<float>(Layout.ColumnRowCounts[ColA]) * Layout.RowH;
			TestTrue(FString::Printf(TEXT("[%s] Column %d rows fit vertically"), *Tag, ColA),
				NeededH <= (RectA.MaxY - RectA.MinY) + 0.5f);

			for (int32 ColB = ColA + 1; ColB < 3; ++ColB)
			{
				TestFalse(
					FString::Printf(TEXT("[%s] Column %d and %d do not overlap"), *Tag, ColA, ColB),
					RectA.Intersects(Layout.Columns[ColB]));
			}
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaHudObjectiveToastsAndMarkersTest,
	"SpaceArena.Hud.ObjectiveToastsAndMarkers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpaceArenaHudObjectiveToastsAndMarkersTest::RunTest(const FString& Parameters)
{
	using namespace SpaceArenaAssault;

	auto MakeSnap = [](int64 Id, int32 Kind, int32 Team, bool bAlive) -> FSpaceArenaObjectiveSnapshot
	{
		FSpaceArenaObjectiveSnapshot S;
		S.EntityId = Id;
		S.Kind = Kind;
		S.Team = Team;
		S.bAlive = bAlive;
		return S;
	};

	const bool NoHints[3] = { false, false, false };

	// 1. First sight records baseline without emitting any toasts (including already-dead entities).
	FSpaceArenaObjectiveToastTracker Tracker;
	TArray<FSpaceArenaObjectiveSnapshot> Snaps;
	Snaps.Add(MakeSnap(1, ShieldGen, 2, true));
	Snaps.Add(MakeSnap(2, ShieldGen, 2, false)); // already dead on join
	for (int32 i = 0; i < 6; ++i) { Snaps.Add(MakeSnap(10 + i, Turret, 2, i == 0)); }
	for (int32 i = 0; i < 4; ++i) { Snaps.Add(MakeSnap(20 + i, Engine, 2, i == 0)); }
	Snaps.Add(MakeSnap(30, Core, 2, true));
	Snaps.Add(MakeSnap(40, ShieldGen, 1, true));

	Tracker.Update(Snaps, 1, false, NoHints, 10.0f);
	TestEqual(TEXT("First sight emits zero toasts"), Tracker.ActiveToasts.Num(), 0);

	// 2. Enemy ShieldGen, Turret, Engine transitions -> exact text, bOwnLoss == false; last outer -> CORE EXPOSED.
	Snaps[0].bAlive = false; // Bastion ShieldGen
	Tracker.Update(Snaps, 1, false, NoHints, 11.0f);
	TestEqual(TEXT("1 toast after ShieldGen loss"), Tracker.ActiveToasts.Num(), 1);
	TestEqual(TEXT("ShieldGen toast text"), Tracker.ActiveToasts[0].Text, FString(TEXT("BASTION SHIELD GENERATOR DESTROYED")));
	TestFalse(TEXT("Enemy loss is not own loss"), Tracker.ActiveToasts[0].bOwnLoss);

	Snaps[2].bAlive = false; // Bastion Turret
	Snaps[8].bAlive = false; // Bastion Engine (last alive outer -> exposes core)
	Tracker.Update(Snaps, 1, false, NoHints, 11.5f);
	TestEqual(TEXT("Max 3 toasts stacked"), Tracker.ActiveToasts.Num(), 3);
	TestEqual(TEXT("Turret toast text"), Tracker.ActiveToasts[0].Text, FString(TEXT("TURRET DESTROYED")));
	TestEqual(TEXT("Engine toast text"), Tracker.ActiveToasts[1].Text, FString(TEXT("ENGINE DESTROYED")));
	TestEqual(TEXT("Core exposed toast text"), Tracker.ActiveToasts[2].Text, FString(TEXT("BASTION CORE EXPOSED")));

	// 3. Own subsystem loss sets bOwnLoss == true (amber tone).
	Snaps[13].bAlive = false; // Aurora ShieldGen (LocalTeam == 1)
	Tracker.Update(Snaps, 1, false, NoHints, 12.0f);
	TestEqual(TEXT("Own ShieldGen loss text"), Tracker.ActiveToasts.Last().Text, FString(TEXT("AURORA SHIELD GENERATOR DESTROYED")));
	TestTrue(TEXT("Own loss flagged"), Tracker.ActiveToasts.Last().bOwnLoss);

	// 4. Core destroyed toast and 3s expiry.
	Snaps[12].bAlive = false; // Bastion Core
	Tracker.Update(Snaps, 1, false, NoHints, 12.5f);
	TestEqual(TEXT("Core destroyed toast text"), Tracker.ActiveToasts.Last().Text, FString(TEXT("BASTION CORE DESTROYED")));
	Tracker.Update(Snaps, 1, false, NoHints, 16.0f);
	TestEqual(TEXT("Toasts expire after 3s"), Tracker.ActiveToasts.Num(), 0);

	// 5. Round reset (false -> true) re-baselines without toasting; round frozen suppresses toasts.
	for (FSpaceArenaObjectiveSnapshot& S : Snaps) { S.bAlive = true; }
	Tracker.Update(Snaps, 1, false, NoHints, 17.0f);
	TestEqual(TEXT("Round reset false->true emits zero toasts"), Tracker.ActiveToasts.Num(), 0);

	Snaps[0].bAlive = false;
	Tracker.Update(Snaps, 1, true, NoHints, 18.0f); // frozen
	TestEqual(TEXT("Round frozen suppresses toasts"), Tracker.ActiveToasts.Num(), 0);

	Tracker.Update(Snaps, 1, false, NoHints, 19.0f); // unfreeze -> re-baseline with Snaps[0] already dead
	TestEqual(TEXT("First frame after freeze re-baselines without toasting"), Tracker.ActiveToasts.Num(), 0);

	// 6. Objective marker distance fade and current objective priority.
	TestEqual(TEXT("Marker alpha <= 2.5km is 1.0"), HudObjectiveMarkerAlpha(200000.0f), 1.0f);
	TestTrue(TEXT("Marker alpha at 4.25km is faded"), HudObjectiveMarkerAlpha(425000.0f) > 0.25f && HudObjectiveMarkerAlpha(425000.0f) < 1.0f);
	TestEqual(TEXT("Marker alpha > 6km is hidden"), HudObjectiveMarkerAlpha(650000.0f), 0.0f);

	TArray<FHudObjectiveCandidate> Cands;
	Cands.Add(FHudObjectiveCandidate{ 1, Turret, FVector::ZeroVector, 100000.0f });
	Cands.Add(FHudObjectiveCandidate{ 2, ShieldGen, FVector::ZeroVector, 300000.0f });
	Cands.Add(FHudObjectiveCandidate{ 3, ShieldGen, FVector::ZeroVector, 150000.0f });
	Cands.Add(FHudObjectiveCandidate{ 4, Core, FVector::ZeroVector, 50000.0f });

	const FHudObjectiveCandidate* Pick1 = HudSelectCurrentObjective(Cands, true);
	TestTrue(TEXT("Nearest ShieldGen prioritized over Core/Turret"), Pick1 != nullptr && Pick1->EntityId == 3);

	Cands.RemoveAll([](const FHudObjectiveCandidate& C) { return C.Kind == ShieldGen; });
	const FHudObjectiveCandidate* Pick2 = HudSelectCurrentObjective(Cands, true);
	TestTrue(TEXT("Exposed Core chosen when no ShieldGen alive"), Pick2 != nullptr && Pick2->EntityId == 4);

	const FHudObjectiveCandidate* Pick3 = HudSelectCurrentObjective(Cands, false);
	TestTrue(TEXT("Locked Core skipped in favor of outer subsystem"), Pick3 != nullptr && Pick3->EntityId == 1);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
