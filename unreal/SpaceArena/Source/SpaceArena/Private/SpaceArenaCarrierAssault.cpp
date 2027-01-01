#include "SpaceArenaCarrierAssault.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PopgunNativeApi.h"
#include "SpaceArenaVisuals.h"
#include "popgun_coords_math.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#endif

namespace SpaceArenaAssault
{
	namespace
	{
		const PopgunClient* GActiveNativeClient = nullptr;
		constexpr float OctScale = 32767.0f;
		const FLinearColor DarkWreck(0.015f, 0.012f, 0.012f);
		const FLinearColor EnginePlasmaCoreColor(0.88f, 0.98f, 1.0f);
		const FLinearColor EnginePlasmaHaloColor(0.08f, 0.36f, 1.0f);
		constexpr float EnginePlasmaBaseIntensity = 8.5f;
		// PlaneMesh normal is +Z; Pitch -90 rotates +Z -> +X so the aperture faces outward along Actor +X.
		const FRotator EngineApertureRot(-90.0f, 0.0f, 0.0f);
		const FVector EngineApertureScale(86.0f, 86.0f, 1.0f);

		// Tunable visual constants for ShieldGen r4 and Turret PD-02.
		constexpr float DeckAnchorDropCm = -300.0f;
		constexpr float ShieldGenVisualScale = 0.35f;
		constexpr float ShieldFieldIntensityScale = 2.0f;
		constexpr float ShieldFieldPlaneZCm = 60.0f;
		constexpr float ShieldBreathPeriodSec = 2.4f;
		constexpr float TurretDoorSlideCm = 1140.0f;
		constexpr float TurretDoorDurationSec = 0.22f;
		constexpr float TurretElevatorDurationSec = 0.40f;
		constexpr float TurretRetractDelaySec = 2.0f;
		constexpr float TurretHeatFadeSec = 0.35f;
		constexpr float TurretElevatorStowedZCm = -700.0f;
		constexpr float TurretElevatorDeployedZCm = 1000.0f;
		constexpr float TurretElevatorDamagedZCm = 200.0f;
		constexpr float TurretElevatorDestroyedZCm = 80.0f;
		constexpr float TurretMinPitchDeg = -10.0f;
		constexpr float TurretMaxPitchDeg = 82.0f;
		constexpr double TurretPivotOffsetCm = 700.0;
		constexpr double TurretBarrelLengthCm = 2000.0;
		constexpr float TurretMuzzleFlashDurationSec = 0.09f;
		constexpr float TurretMuzzleFlashPeakIntensity = 4.5f;

		const FLinearColor TurretHeatColor(1.0f, 0.076f, 0.007f);

		struct FShieldBreathKey
		{
			float TimeSec;
			float Scale;
			float Intensity;
		};

		// Breathing keyframes from shieldgen-r4-buildspec; endpoints dipped to 0 for invisible scale reset.
		constexpr FShieldBreathKey ShieldBreathKeys[] = {
			{ 0.00f, 0.52f, 0.00f },
			{ 0.30f, 0.60f, 0.42f },
			{ 0.75f, 0.74f, 0.64f },
			{ 1.30f, 0.90f, 0.74f },
			{ 1.85f, 1.00f, 0.68f },
			{ 2.20f, 1.06f, 0.24f },
			{ 2.40f, 1.10f, 0.00f },
		};

		float MoveAngleTowardDeg(float CurrentDeg, float TargetDeg, float MaxStepDeg)
		{
			const float Delta = FMath::FindDeltaAngleDegrees(CurrentDeg, TargetDeg);
			if (FMath::Abs(Delta) <= MaxStepDeg)
			{
				return FMath::UnwindDegrees(TargetDeg);
			}
			return FMath::UnwindDegrees(CurrentDeg + FMath::Sign(Delta) * MaxStepDeg);
		}

		float MoveScalarToward(float Current, float Target, float MaxStep)
		{
			const float Delta = Target - Current;
			if (FMath::Abs(Delta) <= MaxStep)
			{
				return Target;
			}
			return Current + FMath::Sign(Delta) * MaxStep;
		}

		void SampleShieldBreath(float CycleTimeSec, float& OutScale, float& OutIntensity)
		{
			const float Wrapped = FMath::Fmod(FMath::Max(0.0f, CycleTimeSec), ShieldBreathPeriodSec);
			constexpr int32 KeyCount = UE_ARRAY_COUNT(ShieldBreathKeys);
			for (int32 Idx = 0; Idx < KeyCount - 1; ++Idx)
			{
				const FShieldBreathKey& K0 = ShieldBreathKeys[Idx];
				const FShieldBreathKey& K1 = ShieldBreathKeys[Idx + 1];
				if (Wrapped <= K1.TimeSec || Idx == KeyCount - 2)
				{
					const float Span = FMath::Max(K1.TimeSec - K0.TimeSec, KINDA_SMALL_NUMBER);
					const float T = FMath::Clamp((Wrapped - K0.TimeSec) / Span, 0.0f, 1.0f);
					const float Smooth = FMath::SmoothStep(0.0f, 1.0f, T);
					OutScale = FMath::Lerp(K0.Scale, K1.Scale, Smooth);
					OutIntensity = FMath::Lerp(K0.Intensity, K1.Intensity, Smooth);
					return;
				}
			}
			OutScale = ShieldBreathKeys[0].Scale;
			OutIntensity = ShieldBreathKeys[0].Intensity;
		}

		FLinearColor ScaleLinearRgb(const FLinearColor& Base, float Factor)
		{
			return FLinearColor(Base.R * Factor, Base.G * Factor, Base.B * Factor, Base.A);
		}

		UMaterialInstanceDynamic* CreateDarkWreckMaterial(UObject* Outer)
		{
			const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
			if (!Outer || !Assets || !Assets->BasicMaterial)
			{
				return nullptr;
			}
			UMaterialInstanceDynamic* Dyn = UMaterialInstanceDynamic::Create(Assets->BasicMaterial, Outer);
			if (Dyn)
			{
				Dyn->SetVectorParameterValue(TEXT("Color"), DarkWreck);
			}
			return Dyn;
		}

		USceneComponent* CreateChildPivot(AActor* Owner, USceneComponent* Parent, const FVector& RelLocCm)
		{
			USceneComponent* Pivot = NewObject<USceneComponent>(Owner);
			Pivot->SetMobility(EComponentMobility::Movable);
			Pivot->SetRelativeLocation(RelLocCm);
			Pivot->SetupAttachment(Parent);
			Pivot->RegisterComponent();
			return Pivot;
		}

		UStaticMeshComponent* AddPart(
			AActor* Owner,
			USceneComponent* Parent,
			UStaticMesh* Mesh,
			const FLinearColor& Color,
			const FVector& Scale,
			const FRotator& Rot = FRotator::ZeroRotator,
			const FVector& Loc = FVector::ZeroVector
		)
		{
			return USpaceArenaVisualAssets::CreateColoredMeshComponent(Owner, Parent, Mesh, Color, Scale, Rot, Loc);
		}

		UStaticMeshComponent* AddGlowPart(
			AActor* Owner,
			USceneComponent* Parent,
			UStaticMesh* Mesh,
			const FLinearColor& Color,
			float Intensity,
			const FVector& Scale,
			const FVector& Loc,
			UMaterialInstanceDynamic** OutMat = nullptr,
			const FRotator& Rot = FRotator::ZeroRotator
		)
		{
			UStaticMeshComponent* Comp = AddPart(Owner, Parent, Mesh, Color, Scale, Rot, Loc);
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateAdditiveGlowMaterial(Comp, Color, Intensity);
			if (Comp && Mat)
			{
				Comp->SetMaterial(0, Mat);
			}
			if (OutMat)
			{
				*OutMat = Mat;
			}
			return Comp;
		}

		UStaticMeshComponent* AddEmissivePart(
			AActor* Owner,
			USceneComponent* Parent,
			UStaticMesh* Mesh,
			const FLinearColor& Color,
			float Glow,
			const FVector& Scale,
			const FRotator& Rot,
			const FVector& Loc,
			UMaterialInstanceDynamic** OutMat = nullptr
		)
		{
			UStaticMeshComponent* Comp = AddPart(Owner, Parent, Mesh, Color, Scale, Rot, Loc);
			UMaterialInstanceDynamic* Mat = USpaceArenaVisualAssets::CreateUnlitEmissiveMaterial(Comp, Color, Glow);
			if (Comp && Mat)
			{
				Comp->SetMaterial(0, Mat);
			}
			if (OutMat)
			{
				*OutMat = Mat;
			}
			return Comp;
		}

		void ApplyWreckMaterialsOnce(FObjectiveVisual& Visual)
		{
			UMaterialInstanceDynamic* Wreck = Visual.WreckMat.Get();
			if (!Wreck)
			{
				if (AActor* Owner = Visual.OwnerActor.Get())
				{
					Wreck = CreateDarkWreckMaterial(Owner);
					Visual.WreckMat.Reset(Wreck);
				}
			}
			if (!Wreck)
			{
				return;
			}
			for (const TWeakObjectPtr<UStaticMeshComponent>& BodyPtr : Visual.Body)
			{
				if (UStaticMeshComponent* Comp = BodyPtr.Get())
				{
					Comp->SetMaterial(0, Wreck);
				}
			}
		}

		void RestoreOriginalMaterials(FObjectiveVisual& Visual)
		{
			const int32 Count = FMath::Min(Visual.Body.Num(), Visual.OriginalBodyMaterials.Num());
			for (int32 Idx = 0; Idx < Count; ++Idx)
			{
				UStaticMeshComponent* Comp = Visual.Body[Idx].Get();
				UMaterialInterface* Orig = Visual.OriginalBodyMaterials[Idx].Get();
				if (Comp && Orig)
				{
					Comp->SetMaterial(0, Orig);
				}
			}
		}
	}

	FFs2SeekerTriangle ComputeFs2SeekerTriangle(
		const FVector2D& OriginScreen,
		const FVector2D& TargetScreen,
		float LockProgress,
		bool bLocked,
		float TimeSec,
		float Scale
	)
	{
		FFs2SeekerTriangle Out;
		if (!bLocked && LockProgress <= 0.01f)
		{
			return Out;
		}

		Out.bVisible = true;
		Out.bLocked = bLocked;

		if (!bLocked)
		{
			const float Clamped = FMath::Clamp(LockProgress, 0.0f, 1.0f);
			const float Alpha = FMath::InterpEaseOut(0.0f, 1.0f, Clamped, 1.8f);
			const FVector2D Wobble = (1.0f - Alpha) * 18.0f * Scale
				* FVector2D(FMath::Cos(TimeSec * 7.5f), FMath::Sin(TimeSec * 9.3f));
			Out.Center = FMath::Lerp(OriginScreen, TargetScreen, Alpha) + Wobble;
			Out.RadiusPx = FMath::Lerp(28.0f * Scale, 19.0f * Scale, Alpha);
			Out.AngleRad = -HALF_PI + (1.0f - Alpha) * TimeSec * 5.2f;
		}
		else
		{
			Out.Center = TargetScreen;
			Out.AngleRad = -HALF_PI;
			Out.RadiusPx = 19.0f * Scale * (1.0f + 0.07f * FMath::Sin(TimeSec * 16.0f));
		}

		constexpr float StepRad = 2.0f * PI / 3.0f;
		for (int32 K = 0; K < 3; ++K)
		{
			const float Theta = Out.AngleRad + static_cast<float>(K) * StepRad;
			Out.Vertices[K] = Out.Center + Out.RadiusPx * FVector2D(FMath::Cos(Theta), FMath::Sin(Theta));
		}

		if (bLocked)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				const FVector2D Mid = 0.5f * (Out.Vertices[K] + Out.Vertices[(K + 1) % 3]);
				const FVector2D OutDir = (Mid - Out.Center).GetSafeNormal();
				Out.TickStarts[K] = Mid;
				Out.TickEnds[K] = Mid + OutDir * (6.5f * Scale);
			}
		}

		return Out;
	}

	FVector2D EncodeAimOctahedral(const FVector& DirUe)
	{
		const PopgunVec3f S = popgun_ue_to_server_dir(DirUe.X, DirUe.Y, DirUe.Z);
		const float Norm = FMath::Abs(S.x) + FMath::Abs(S.y) + FMath::Abs(S.z);
		if (!(Norm > 1e-9f))
		{
			return FVector2D(1.0 / OctScale, 0.0);
		}
		float U = S.x / Norm;
		float V = S.y / Norm;
		if (S.z < 0.0f)
		{
			const float FoldU = (1.0f - FMath::Abs(V)) * (U < 0.0f ? -1.0f : 1.0f);
			const float FoldV = (1.0f - FMath::Abs(U)) * (V < 0.0f ? -1.0f : 1.0f);
			U = FoldU;
			V = FoldV;
		}
		if (FMath::RoundToFloat(U * OctScale) == 0.0f && FMath::RoundToFloat(V * OctScale) == 0.0f)
		{
			return FVector2D(1.0 / OctScale, 0.0);
		}
		return FVector2D(U, V);
	}

	FVector TurretAimDirFromEntityRotation(const FRotator& EntityRotation)
	{
		const double YawRad = FMath::DegreesToRadians(static_cast<double>(EntityRotation.Yaw));
		const double PitchRad = FMath::DegreesToRadians(static_cast<double>(EntityRotation.Pitch));
		const double CosP = FMath::Cos(PitchRad);
		return FVector(-FMath::Sin(YawRad) * CosP, FMath::Cos(YawRad) * CosP, FMath::Sin(PitchRad)).GetSafeNormal();
	}

	FVector TurretMuzzleCm(const FVector& AnchorCm, const FVector& MountNormalUe, const FVector& AimDirUe)
	{
		const FVector Normal = MountNormalUe.GetSafeNormal();
		const FVector Aim = AimDirUe.GetSafeNormal();
		return AnchorCm + Normal * TurretPivotOffsetCm + Aim * TurretBarrelLengthCm;
	}

	void SetActiveNativeClient(const PopgunClient* Client)
	{
		GActiveNativeClient = Client;
	}

	const PopgunClient* GetActiveNativeClient()
	{
		return GActiveNativeClient;
	}

	bool TryGetCarrierPose(int32 Team, FVector& OutOriginCm, double& OutYawDeg)
	{
		const PopgunClient* Client = GActiveNativeClient;
		if (!Client || (Team != 1 && Team != 2))
		{
			return false;
		}
		const popgun_space_carrier_pose_fn Fn = FPopgunNativeApi::Get().space_carrier_pose;
		if (!Fn)
		{
			return false;
		}
		float OriginSrv[3] = { 0.0f, 0.0f, 0.0f };
		float YawRad = 0.0f;
		if (Fn(Client, static_cast<uint8>(Team), OriginSrv, &YawRad) != 1u)
		{
			return false;
		}
		const PopgunVec3d UePos = popgun_server_to_ue_pos_cm(OriginSrv[0], OriginSrv[1], OriginSrv[2]);
		OutOriginCm = FVector(UePos.x, UePos.y, UePos.z);
		OutYawDeg = FMath::RadiansToDegrees(static_cast<double>(YawRad));
		return true;
	}

	FVector CarrierOriginCm(int32 Team)
	{
		FVector OriginCm = FVector::ZeroVector;
		double YawDeg = 0.0;
		TryGetCarrierPose(Team, OriginCm, YawDeg);
		return OriginCm;
	}

	double CarrierOriginZCm(int32 Team)
	{
		return CarrierOriginCm(Team).Z;
	}

	double CarrierYawDeg(int32 Team)
	{
		FVector OriginCm = FVector::ZeroVector;
		double YawDeg = 0.0;
		TryGetCarrierPose(Team, OriginCm, YawDeg);
		return YawDeg;
	}

	float ArenaRadiusCm()
	{
		const PopgunClient* Client = GActiveNativeClient;
		if (!Client)
		{
			return 0.0f;
		}
		const popgun_space_arena_radius_fn Fn = FPopgunNativeApi::Get().space_arena_radius;
		if (!Fn)
		{
			return 0.0f;
		}
		float RadiusM = 0.0f;
		if (Fn(Client, &RadiusM) != 1u)
		{
			return 0.0f;
		}
		return RadiusM * 100.0f;
	}

#if WITH_DEV_AUTOMATION_TESTS
	FScopedTestMapClient::FScopedTestMapClient()
	{
		Previous = GActiveNativeClient;
		FPopgunNativeApi& Api = FPopgunNativeApi::Get();
		if (!Api.IsLoaded() || !Api.client_create || !Api.client_set_map_bytes)
		{
			return;
		}
		Client = Api.CreateClient();
		if (!Client)
		{
			return;
		}
		const FString MapPath = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(FPaths::ProjectDir(), TEXT("../../maps/carriers.toml"))
		);
		TArray<uint8> Bytes;
		if (FFileHelper::LoadFileToArray(Bytes, *MapPath) && Bytes.Num() > 0)
		{
			const uint8 Rc = Api.client_set_map_bytes(Client, Bytes.GetData(), static_cast<size_t>(Bytes.Num()));
			bMapLoaded = (Rc == 0u);
		}
		GActiveNativeClient = Client;
	}

	FScopedTestMapClient::~FScopedTestMapClient()
	{
		GActiveNativeClient = Previous;
		if (Client)
		{
			FPopgunNativeApi::Get().DestroyClient(Client);
			Client = nullptr;
		}
	}
#endif

	FRotator LaunchRotation(int32 Team)
	{
		return FRotator(0.0f, static_cast<float>(CarrierYawDeg(Team) - 90.0), 0.0f);
	}

	float HitRadiusCm(int32 Kind)
	{
		const FSpaceServerRules& Rules = SpaceArenaServerRules::Get();
		switch (Kind)
		{
		case ShieldGen: return Rules.ShieldGenHitRadiusCm;
		case Turret: return Rules.TurretHitRadiusCm;
		case Engine: return Rules.EngineHitRadiusCm;
		case Core: return Rules.CoreHitRadiusCm;
		case Torpedo: return Rules.TorpedoHitRadiusCm;
		default: return 460.0f;
		}
	}

	float MaxHp(int32 Kind)
	{
		const FSpaceServerRules& Rules = SpaceArenaServerRules::Get();
		switch (Kind)
		{
		case ShieldGen: return Rules.ShieldGenMaxHp;
		case Turret: return Rules.TurretMaxHp;
		case Engine: return Rules.EngineMaxHp;
		case Core: return Rules.CoreMaxHp;
		case Torpedo: return Rules.TorpedoMaxHp;
		default: return Rules.MaxHull;
		}
	}

	FVector SubsystemMountNormalUe(int32 Kind, int32 Team, const FVector& PosCm)
	{
		const PopgunClient* Client = GActiveNativeClient;
		if (Client && !PosCm.ContainsNaN())
		{
			if (const popgun_space_subsystem_mount_normal_fn Fn = FPopgunNativeApi::Get().space_subsystem_mount_normal)
			{
				const PopgunVec3f SrvPos = popgun_ue_to_server_pos_m(PosCm.X, PosCm.Y, PosCm.Z);
				float SrvNormal[3] = { 0.0f, 0.0f, 0.0f };
				if (Fn(Client, SrvPos.x, SrvPos.y, SrvPos.z, SrvNormal) == 1u)
				{
					const PopgunVec3d UeDir = popgun_server_to_ue_dir(SrvNormal[0], SrvNormal[1], SrvNormal[2]);
					const FVector Dir(UeDir.x, UeDir.y, UeDir.z);
					if (!Dir.ContainsNaN())
					{
						const FVector Unit = Dir.GetSafeNormal();
						if (!Unit.IsNearlyZero())
						{
							return Unit;
						}
					}
				}
			}
		}

		if (Kind == ShieldGen)
		{
			return ShieldGenOutwardNormal(Team, PosCm);
		}
		if (Kind == Turret)
		{
			return TurretOutwardNormal(Team, PosCm.Z);
		}
		if (Kind == Engine)
		{
			return -FRotator(0.0, CarrierYawDeg(Team), 0.0).RotateVector(FVector::ForwardVector);
		}
		return FVector::UpVector;
	}

	int64 SelectHighestPriorityThreat(const TArray<FThreatCandidate>& Candidates, const FVector& LocalPosCm)
	{
		auto Priority = [](int32 Kind) { return Kind == Torpedo ? 2 : (Kind == Bomber ? 1 : 0); };
		int64 BestId = -1;
		int32 BestPriority = -1;
		double BestDistSq = DBL_MAX;
		for (const FThreatCandidate& C : Candidates)
		{
			if (C.bFriendly || !C.bAlive || (C.Kind != Fighter && C.Kind != Bomber && C.Kind != Torpedo))
			{
				continue;
			}
			const int32 P = Priority(C.Kind);
			const double DistSq = FVector::DistSquared(C.PosCm, LocalPosCm);
			if (P > BestPriority || (P == BestPriority && DistSq < BestDistSq))
			{
				BestId = C.Id;
				BestPriority = P;
				BestDistSq = DistSq;
			}
		}
		return BestId;
	}

	bool IsInResupplyZone(int32 Team, const FVector& PosCm)
	{
		const PopgunClient* Client = GActiveNativeClient;
		if (!Client || PosCm.ContainsNaN() || (Team != 1 && Team != 2))
		{
			return false;
		}
		const popgun_space_is_in_resupply_zone_fn Fn = FPopgunNativeApi::Get().space_is_in_resupply_zone;
		if (!Fn)
		{
			return false;
		}
		const PopgunVec3f SrvPos = popgun_ue_to_server_pos_m(PosCm.X, PosCm.Y, PosCm.Z);
		return Fn(Client, static_cast<uint8>(Team), SrvPos.x, SrvPos.y, SrvPos.z) == 1u;
	}

	EHitFeedback ClassifyHit(int32 Kind, bool bHasShield)
	{
		switch (Kind)
		{
		case HullSurface: return EHitFeedback::DeflectedArmor;
		case Core:
		case ShieldGen:
		case Turret:
		case Engine: return EHitFeedback::Subsystem;
		case Torpedo: return EHitFeedback::Hull;
		default: return bHasShield ? EHitFeedback::Shield : EHitFeedback::Hull;
		}
	}

	void StepTurretState(
		FTurretAnimState& State,
		float Dt,
		bool bHasTarget,
		float DesiredYawDeg,
		float DesiredPitchDeg,
		float HpFraction,
		bool bAlive
	)
	{
		const float SafeDt = FMath::Clamp(Dt, 0.0f, 0.25f);
		State.HeatFlash = FMath::Max(0.0f, State.HeatFlash - SafeDt / TurretHeatFadeSec);

		const float ElevSpan = TurretElevatorDeployedZCm - TurretElevatorStowedZCm;
		if (!bAlive)
		{
			State.ElevatorRise = (TurretElevatorDestroyedZCm - TurretElevatorStowedZCm) / ElevSpan;
			State.DoorOpen = 0.0f;
			State.PitchDeg = -8.0f;
			State.HeatFlash = 0.0f;
			return;
		}
		if (HpFraction < 0.5f)
		{
			State.ElevatorRise = (TurretElevatorDamagedZCm - TurretElevatorStowedZCm) / ElevSpan;
			State.DoorOpen = 1.0f;
			State.PitchDeg = 3.0f;
			return;
		}

		const float MaxStepDeg = SpaceArenaServerRules::Get().TurretSlewDegPerSec * SafeDt;
		if (bHasTarget)
		{
			State.TimeSinceTargetSec = 0.0f;
			float RemainingDt = SafeDt;
			if (State.DoorOpen < 1.0f)
			{
				const float NeedSec = (1.0f - State.DoorOpen) * TurretDoorDurationSec;
				const float UsedSec = FMath::Min(RemainingDt, NeedSec);
				State.DoorOpen = FMath::Clamp(State.DoorOpen + UsedSec / TurretDoorDurationSec, 0.0f, 1.0f);
				RemainingDt -= UsedSec;
			}
			if (State.DoorOpen >= 1.0f && RemainingDt > 0.0f && State.ElevatorRise < 1.0f)
			{
				State.ElevatorRise = FMath::Clamp(State.ElevatorRise + RemainingDt / TurretElevatorDurationSec, 0.0f, 1.0f);
			}
			if (State.ElevatorRise >= 0.85f)
			{
				const float ClampedPitch = FMath::Clamp(DesiredPitchDeg, TurretMinPitchDeg, TurretMaxPitchDeg);
				State.YawDeg = MoveAngleTowardDeg(State.YawDeg, DesiredYawDeg, MaxStepDeg);
				State.PitchDeg = MoveScalarToward(State.PitchDeg, ClampedPitch, MaxStepDeg);
			}
			return;
		}

		State.TimeSinceTargetSec = FMath::Min(State.TimeSinceTargetSec + SafeDt, 1000.0f);
		if (State.TimeSinceTargetSec < TurretRetractDelaySec)
		{
			return;
		}

		const bool bCentered = FMath::Abs(FMath::UnwindDegrees(State.YawDeg)) <= 0.5f
			&& FMath::Abs(State.PitchDeg) <= 0.5f;
		if (!bCentered)
		{
			State.YawDeg = MoveAngleTowardDeg(State.YawDeg, 0.0f, MaxStepDeg);
			State.PitchDeg = MoveScalarToward(State.PitchDeg, 0.0f, MaxStepDeg);
			return;
		}

		State.YawDeg = 0.0f;
		State.PitchDeg = 0.0f;
		if (State.ElevatorRise > 0.0f)
		{
			State.ElevatorRise = FMath::Clamp(State.ElevatorRise - SafeDt / TurretElevatorDurationSec, 0.0f, 1.0f);
		}
		else if (State.DoorOpen > 0.0f)
		{
			State.DoorOpen = FMath::Clamp(State.DoorOpen - SafeDt / TurretDoorDurationSec, 0.0f, 1.0f);
		}
	}

	void NotifyObjectiveShot(FObjectiveVisual& Visual, const FVector& BoltDirWorld, float TimeSec)
	{
		Visual.LastShotSec = TimeSec;
		Visual.LastTargetSec = TimeSec;
		const FVector NormDir = BoltDirWorld.GetSafeNormal();
		if (!NormDir.IsNearlyZero())
		{
			Visual.LastShotDirWorld = NormDir;
		}
		Visual.TurretState.TimeSinceTargetSec = 0.0f;
		Visual.TurretState.HeatFlash = 1.0f;
		if (USceneComponent* Flash = Visual.TurretMuzzleFlash.Get())
		{
			Flash->SetVisibility(true, true);
		}
		if (UMaterialInstanceDynamic* FlashMat = Visual.TurretMuzzleFlashMat.Get())
		{
			FlashMat->SetScalarParameterValue(TEXT("Intensity"), TurretMuzzleFlashPeakIntensity);
		}
	}

	AActor* SpawnObjectiveActor(
		UWorld* World,
		int32 Kind,
		bool bFriendly,
		int32 Team,
		int64 EntityId,
		const FVector& PosCm,
		FObjectiveVisual& OutVisual
	)
	{
		OutVisual = FObjectiveVisual{};
		const USpaceArenaVisualAssets* Assets = GetDefault<USpaceArenaVisualAssets>();
		if (!World || !Assets || PosCm.ContainsNaN())
		{
			return nullptr;
		}
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), PosCm, FRotator::ZeroRotator, Params);
		if (!Actor)
		{
			return nullptr;
		}
		OutVisual.OwnerActor = Actor;
		OutVisual.VisualSeed = static_cast<uint32>(EntityId & 0xFFFFFFFFLL);
		OutVisual.PhaseOffsetSec = static_cast<float>(FMath::Abs(EntityId) % 3) * 0.8f;

		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->SetMobility(EComponentMobility::Movable);
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocation(PosCm);
		OutVisual.MountNormalUe = SubsystemMountNormalUe(Kind, Team, PosCm);

		if (Kind == Turret)
		{
			const FVector CarrierFwd = FRotator(0.0, CarrierYawDeg(Team), 0.0).RotateVector(FVector::ForwardVector);
			// Stern turrets have mount normal ~= -CarrierFwd; pick UpVector as X hint to avoid a degenerate basis.
			const FVector RefX = (FMath::Abs(FVector::DotProduct(OutVisual.MountNormalUe, CarrierFwd)) > 0.9f)
				? FVector::UpVector
				: CarrierFwd;
			Actor->SetActorRotation(FRotationMatrix::MakeFromZX(OutVisual.MountNormalUe, RefX).Rotator());
		}
		else if (Kind == ShieldGen)
		{
			const FVector CarrierFwd = FRotator(0.0, CarrierYawDeg(Team), 0.0).RotateVector(FVector::ForwardVector);
			Actor->SetActorRotation(FRotationMatrix::MakeFromXZ(CarrierFwd, OutVisual.MountNormalUe).Rotator());
		}

		const bool bBastion = (Team == 2);
		(void)bFriendly;
		auto Track = [&OutVisual](UStaticMeshComponent* Comp)
		{
			if (!Comp)
			{
				return;
			}
			OutVisual.Body.Add(Comp);
			OutVisual.OriginalBodyMaterials.Add(TStrongObjectPtr<UMaterialInterface>(Comp->GetMaterial(0)));
		};

		if (Kind == Torpedo)
		{
			// Kestrel-07 guided missile profile oriented along +X flight axis (caller aligns Actor +X to velocity).
			const FLinearColor SilverBody(0.84f, 0.87f, 0.91f);
			const FLinearColor DarkSlate(0.06f, 0.08f, 0.11f);
			const FLinearColor OrangeBand(1.0f, 0.52f, 0.06f);
			const FLinearColor SeekerCyan(0.18f, 0.95f, 1.0f);
			const FLinearColor ThrusterCore(0.88f, 0.98f, 1.0f);
			const FLinearColor TrailCyan(0.10f, 0.78f, 1.0f);
			const FRotator FwdAxis(-90.0f, 0.0f, 0.0f);
			const FRotator AftAxis(90.0f, 0.0f, 0.0f);

			// Main slender white-silver cylindrical body + mid-body panel seam
			Track(AddPart(Actor, Root, Assets->CylinderMesh, SilverBody, FVector(1.36f, 1.36f, 3.60f), FwdAxis, FVector(60.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, DarkSlate, FVector(1.38f, 1.38f, 0.08f), FwdAxis, FVector(-30.0f, 0.0f, 0.0f)));

			// Dark aft fin-mount housing, aft orange band, and tapered nozzle bell
			Track(AddPart(Actor, Root, Assets->CylinderMesh, DarkSlate, FVector(1.38f, 1.38f, 2.70f), FwdAxis, FVector(-295.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, OrangeBand, FVector(1.40f, 1.40f, 0.40f), FwdAxis, FVector(-140.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, DarkSlate, FVector(1.06f, 1.06f, 0.70f), FwdAxis, FVector(-465.0f, 0.0f, 0.0f)));

			// Forward dark collar, orange band, silver sensor collar, and cyan seeker windows
			Track(AddPart(Actor, Root, Assets->CylinderMesh, DarkSlate, FVector(1.38f, 1.38f, 0.42f), FwdAxis, FVector(261.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, OrangeBand, FVector(1.40f, 1.40f, 0.36f), FwdAxis, FVector(300.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, DarkSlate, FVector(1.37f, 1.37f, 0.22f), FwdAxis, FVector(329.0f, 0.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CylinderMesh, SilverBody, FVector(1.30f, 1.30f, 0.75f), FwdAxis, FVector(377.5f, 0.0f, 0.0f)));
			AddEmissivePart(Actor, Root, Assets->CubeMesh, SeekerCyan, 3.8f, FVector(0.34f, 1.34f, 0.14f), FRotator::ZeroRotator, FVector(375.0f, 0.0f, 0.0f));
			AddEmissivePart(Actor, Root, Assets->CubeMesh, SeekerCyan, 3.8f, FVector(0.34f, 0.14f, 1.34f), FRotator::ZeroRotator, FVector(375.0f, 0.0f, 0.0f));

			// Dark tapered seeker nose cone + glowing cyan tip
			Track(AddPart(Actor, Root, Assets->ConeMesh, DarkSlate, FVector(1.30f, 1.30f, 1.75f), FwdAxis, FVector(502.5f, 0.0f, 0.0f)));
			AddEmissivePart(Actor, Root, Assets->CylinderMesh, SeekerCyan, 4.5f, FVector(0.24f, 0.24f, 0.32f), FwdAxis, FVector(582.0f, 0.0f, 0.0f));

			// Cruciform swept-back dark fins (+Z, -Z, +Y, -Y) with orange tip accents
			Track(AddPart(Actor, Root, Assets->CubeMesh, DarkSlate, FVector(1.35f, 0.14f, 1.90f), FRotator(42.0f, 0.0f, 0.0f), FVector(-328.0f, 0.0f, 138.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, OrangeBand, FVector(0.95f, 0.16f, 0.22f), FRotator::ZeroRotator, FVector(-398.0f, 0.0f, 208.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, DarkSlate, FVector(1.35f, 0.14f, 1.90f), FRotator(-42.0f, 0.0f, 0.0f), FVector(-328.0f, 0.0f, -138.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, OrangeBand, FVector(0.95f, 0.16f, 0.22f), FRotator::ZeroRotator, FVector(-398.0f, 0.0f, -208.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, DarkSlate, FVector(1.35f, 1.90f, 0.14f), FRotator(0.0f, 42.0f, 0.0f), FVector(-328.0f, 138.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, OrangeBand, FVector(0.95f, 0.22f, 0.16f), FRotator::ZeroRotator, FVector(-398.0f, 208.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, DarkSlate, FVector(1.35f, 1.90f, 0.14f), FRotator(0.0f, -42.0f, 0.0f), FVector(-328.0f, -138.0f, 0.0f)));
			Track(AddPart(Actor, Root, Assets->CubeMesh, OrangeBand, FVector(0.95f, 0.22f, 0.16f), FRotator::ZeroRotator, FVector(-398.0f, -208.0f, 0.0f)));

			// Cyan-white thruster nozzle glow + tapered aft exhaust plume & trail
			AddEmissivePart(Actor, Root, Assets->CylinderMesh, SeekerCyan, 4.0f, FVector(1.12f, 1.12f, 0.14f), FwdAxis, FVector(-502.0f, 0.0f, 0.0f));
			AddEmissivePart(Actor, Root, Assets->SphereMesh, ThrusterCore, 5.5f, FVector(0.32f, 0.84f, 0.84f), FRotator::ZeroRotator, FVector(-506.0f, 0.0f, 0.0f));
			AddGlowPart(Actor, Root, Assets->ConeMesh, ThrusterCore, 4.5f, FVector(0.78f, 0.78f, 5.20f), FVector(-760.0f, 0.0f, 0.0f), nullptr, AftAxis);
			OutVisual.Reactor = AddGlowPart(Actor, Root, Assets->ConeMesh, TrailCyan, 3.2f, FVector(1.18f, 1.18f, 9.60f), FVector(-980.0f, 0.0f, 0.0f), nullptr, AftAxis);
			Actor->SetActorScale3D(FVector(0.45f));
			return Actor;
		}

		if (Kind == ShieldGen)
		{
			// ShieldGen r4 recessed flank module: 23 lit cubes + 1 additive field-wash plane under DeckMount,
			// scaled to ShieldGenVisualScale (0.35) and oriented with local +Z along the horizontal flank normal.
			USceneComponent* DeckMount = CreateChildPivot(Actor, Root, FVector(0.0f, 0.0f, DeckAnchorDropCm));
			DeckMount->SetRelativeScale3D(FVector(ShieldGenVisualScale));
			const FLinearColor ColHBase = bBastion ? FLinearColor(0.063f, 0.089f, 0.133f) : FLinearColor(0.254f, 0.283f, 0.323f);
			const FLinearColor ColD(0.009f, 0.014f, 0.022f);
			const FLinearColor ColS(0.040f, 0.054f, 0.082f);
			const FLinearColor ColV(0.015f, 0.020f, 0.030f);
			const FLinearColor ColP(0.584f, 0.246f, 0.034f);
			const FLinearColor FieldCore = bBastion ? FLinearColor(1.0f, 0.216f, 0.014f) : FLinearColor(0.012f, 0.361f, 1.0f);
			const FLinearColor FieldHalo = ScaleLinearRgb(FieldCore, 0.35f);

			auto HullTone = [&ColHBase, EntityId](int32 PartIndex)
			{
				const uint32 Hash = (static_cast<uint32>(PartIndex) * 2654435761u) ^ static_cast<uint32>(EntityId * 40503);
				const float Norm = static_cast<float>(Hash % 1001u) / 1000.0f;
				const float Factor = 0.92f + 0.16f * Norm;
				return ScaleLinearRgb(ColHBase, Factor);
			};

			// 1..3 Base armour plinths & seam trench
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, HullTone(1), FVector(78.0f, 44.0f, 1.6f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, 80.0f)));
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColD, FVector(79.0f, 45.0f, 0.30f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, 165.0f)));
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, HullTone(3), FVector(68.0f, 36.0f, 1.8f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, 250.0f)));

			// 4..6 Main stepped housing, seam, upper armour plate
			UStaticMeshComponent* MainHousing = AddPart(Actor, DeckMount, Assets->CubeMesh, HullTone(4), FVector(50.0f, 26.0f, 3.6f), FRotator::ZeroRotator, FVector(-500.0f, 0.0f, 520.0f));
			Track(MainHousing);
			OutVisual.ShieldMainHousing = MainHousing;
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColD, FVector(51.0f, 27.0f, 0.30f), FRotator::ZeroRotator, FVector(-500.0f, 0.0f, 705.0f)));
			UStaticMeshComponent* UpperPlate = AddPart(Actor, DeckMount, Assets->CubeMesh, HullTone(6), FVector(34.0f, 18.0f, 2.0f), FRotator::ZeroRotator, FVector(-1000.0f, 0.0f, 800.0f));
			Track(UpperPlate);
			OutVisual.ShieldUpperPlate = UpperPlate;

			// 7..9 Forward low access deck, service hatch, recessed hatch border
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, HullTone(7), FVector(22.0f, 18.0f, 2.2f), FRotator::ZeroRotator, FVector(2200.0f, 0.0f, 450.0f)));
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColS, FVector(12.0f, 10.0f, 0.40f), FRotator::ZeroRotator, FVector(2400.0f, 0.0f, 580.0f)));
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColD, FVector(13.0f, 11.0f, 0.15f), FRotator::ZeroRotator, FVector(2400.0f, 0.0f, 560.0f)));

			// 10..12 Painted hazard stripes (Yaw -23 deg)
			const FRotator HazardRot(0.0f, -23.0f, 0.0f);
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColP, FVector(4.2f, 0.90f, 0.10f), HazardRot, FVector(1720.0f, -750.0f, 345.0f)));
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColP, FVector(4.2f, 0.90f, 0.10f), HazardRot, FVector(1940.0f, -750.0f, 345.0f)));
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColP, FVector(4.2f, 0.90f, 0.10f), HazardRot, FVector(2160.0f, -750.0f, 345.0f)));

			// 13..15 Three rooftop sensor / field-bus masts
			const FVector MastLocs[3] = {
				FVector(-2100.0f, -550.0f, 1030.0f),
				FVector(-2100.0f, 0.0f, 1030.0f),
				FVector(-2100.0f, 550.0f, 1030.0f),
			};
			for (int32 MastIdx = 0; MastIdx < 3; ++MastIdx)
			{
				UStaticMeshComponent* Mast = AddPart(Actor, DeckMount, Assets->CubeMesh, ColS, FVector(0.90f, 0.90f, 2.6f), FRotator::ZeroRotator, MastLocs[MastIdx]);
				Track(Mast);
				OutVisual.ShieldMasts[MastIdx] = Mast;
			}

			// 16..23 Side louver vents (4 per side, Y = +-1350 cm)
			const float VentXs[4] = { -1700.0f, -900.0f, -100.0f, 700.0f };
			for (int32 SideIdx = 0; SideIdx < 2; ++SideIdx)
			{
				const float SideY = (SideIdx == 0) ? 1350.0f : -1350.0f;
				for (int32 VentIdx = 0; VentIdx < 4; ++VentIdx)
				{
					Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColV, FVector(5.0f, 1.4f, 1.8f), FRotator::ZeroRotator, FVector(VentXs[VentIdx], SideY, 500.0f)));
				}
			}

			// Field wash plane at Z +0.6 m above housing base (null-safe if material asset is unavailable).
			if (Assets->PlaneMesh)
			{
				if (UMaterialInstanceDynamic* WashMat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(
						Actor, FieldCore, FieldHalo, 0.0f))
				{
					UStaticMeshComponent* Wash = NewObject<UStaticMeshComponent>(Actor);
					Wash->SetMobility(EComponentMobility::Movable);
					Wash->bDisallowNanite = true;
					Wash->SetStaticMesh(Assets->PlaneMesh);
					Wash->SetCollisionEnabled(ECollisionEnabled::NoCollision);
					Wash->SetCastShadow(false);
					Wash->SetRelativeLocation(FVector(0.0f, 0.0f, ShieldFieldPlaneZCm));
					Wash->SetRelativeRotation(FRotator::ZeroRotator);
					Wash->SetRelativeScale3D(FVector(128.0f * 0.52f, 80.0f * 0.52f, 1.0f));
					Wash->SetMaterial(0, WashMat);
					Wash->SetupAttachment(DeckMount);
					Wash->RegisterComponent();
					OutVisual.Reactor = Wash;
					OutVisual.ReactorMat = WashMat;
				}
			}

			OutVisual.WreckMat.Reset(CreateDarkWreckMaterial(Actor));
		}
		else if (Kind == Turret)
		{
			// PD-02 retractable rail pod: 16 parts + hierarchy pivots under DeckMount.
			USceneComponent* DeckMount = CreateChildPivot(Actor, Root, FVector(0.0f, 0.0f, DeckAnchorDropCm));
			const FLinearColor ColA = bBastion ? FLinearColor(0.063f, 0.089f, 0.133f) : FLinearColor(0.254f, 0.283f, 0.323f);
			const FLinearColor ColS = bBastion ? FLinearColor(0.034f, 0.054f, 0.087f) : FLinearColor(0.098f, 0.130f, 0.178f);
			const FLinearColor ColD(0.019f, 0.032f, 0.053f);
			const FLinearColor ColB(0.006f, 0.010f, 0.016f);
			const FLinearColor ColM = bBastion ? FLinearColor(0.147f, 0.178f, 0.227f) : FLinearColor(0.451f, 0.485f, 0.497f);
			const FLinearColor ColE = bBastion ? FLinearColor(1.0f, 0.216f, 0.013f) : FLinearColor(0.017f, 0.659f, 1.0f);
			OutVisual.TeamIndicatorColor = ColE;

			// 1. Recessed well insert
			Track(AddPart(Actor, DeckMount, Assets->CubeMesh, ColB, FVector(38.0f, 22.0f, 0.08f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, 4.0f)));
			// 2..3 Sliding bay doors (animated directly, no extra pivot components)
			UStaticMeshComponent* DoorPos = AddPart(Actor, DeckMount, Assets->CubeMesh, ColA, FVector(37.7f, 10.8f, 0.64f), FRotator::ZeroRotator, FVector(0.0f, 555.0f, -21.6f));
			UStaticMeshComponent* DoorNeg = AddPart(Actor, DeckMount, Assets->CubeMesh, ColA, FVector(37.7f, 10.8f, 0.64f), FRotator::ZeroRotator, FVector(0.0f, -555.0f, -21.6f));
			Track(DoorPos);
			Track(DoorNeg);
			OutVisual.TurretDoorPos = DoorPos;
			OutVisual.TurretDoorNeg = DoorNeg;
			// 4. Hatch status strip
			UMaterialInstanceDynamic* HatchMat = nullptr;
			AddEmissivePart(Actor, DeckMount, Assets->CubeMesh, ColE, 1.2f, FVector(14.0f, 0.17f, 0.04f), FRotator::ZeroRotator, FVector(-200.0f, 43.0f, 12.5f), &HatchMat);
			OutVisual.TurretHatchMat = HatchMat;

			// Elevator -> Yaw -> Pitch pivot hierarchy (stowed at Z -700 cm; deployed at Z +1000 cm => +700 cm / 7 m above anchor)
			USceneComponent* ElevPivot = CreateChildPivot(Actor, DeckMount, FVector(0.0f, 0.0f, TurretElevatorStowedZCm));
			OutVisual.TurretElevatorPivot = ElevPivot;
			// 5. Elevator column
			Track(AddPart(Actor, ElevPivot, Assets->CylinderMesh, ColD, FVector(8.0f, 8.0f, 20.0f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, -1300.0f)));

			USceneComponent* YawPivot = CreateChildPivot(Actor, ElevPivot, FVector::ZeroVector);
			OutVisual.TurretYawPivot = YawPivot;
			// 6. Slewing bearing
			Track(AddPart(Actor, YawPivot, Assets->CylinderMesh, ColB, FVector(12.5f, 12.5f, 2.2f), FRotator::ZeroRotator, FVector(0.0f, 0.0f, -400.0f)));

			USceneComponent* PitchPivot = CreateChildPivot(Actor, YawPivot, FVector::ZeroVector);
			OutVisual.TurretPitchPivot = PitchPivot;
			// 7. Pod core
			Track(AddPart(Actor, PitchPivot, Assets->CubeMesh, ColD, FVector(17.0f, 9.2f, 6.0f), FRotator::ZeroRotator, FVector(-35.0f, 0.0f, -25.0f)));
			// 8..9 Swept side armour (+Y and -Y)
			UStaticMeshComponent* SidePos = AddPart(Actor, PitchPivot, Assets->CubeMesh, ColA, FVector(15.7f, 3.5f, 6.1f), FRotator(9.0f, -13.0f, 38.0f), FVector(-45.0f, 570.0f, 0.0f));
			UStaticMeshComponent* SideNeg = AddPart(Actor, PitchPivot, Assets->CubeMesh, ColA, FVector(15.7f, 3.5f, 6.1f), FRotator(9.0f, 13.0f, -38.0f), FVector(-45.0f, -570.0f, 0.0f));
			Track(SidePos);
			Track(SideNeg);
			OutVisual.TurretSideArmourPos = SidePos;
			OutVisual.TurretSideArmourNeg = SideNeg;
			// 10. Roof fairing
			UStaticMeshComponent* RoofFairing = AddPart(Actor, PitchPivot, Assets->CubeMesh, ColS, FVector(13.0f, 8.5f, 1.3f), FRotator(3.0f, 0.0f, 0.0f), FVector(-160.0f, 0.0f, 320.0f));
			Track(RoofFairing);
			OutVisual.TurretRoofFairing = RoofFairing;
			// 11. Sensor eye
			UMaterialInstanceDynamic* SensorMat = nullptr;
			OutVisual.TurretSensorEye = AddEmissivePart(Actor, PitchPivot, Assets->CubeMesh, ColE, 1.2f, FVector(0.45f, 3.65f, 0.48f), FRotator::ZeroRotator, FVector(823.0f, 0.0f, 214.0f), &SensorMat);
			OutVisual.TurretSensorMat = SensorMat;
			// 12..13 Accelerator rails (+Y and -Y); front tips sit at X = +2000 cm (20 m from pivot) to match server muzzle
			Track(AddPart(Actor, PitchPivot, Assets->CubeMesh, ColB, FVector(15.6f, 1.68f, 2.15f), FRotator::ZeroRotator, FVector(1220.0f, 232.0f, -20.0f)));
			Track(AddPart(Actor, PitchPivot, Assets->CubeMesh, ColB, FVector(15.6f, 1.68f, 2.15f), FRotator::ZeroRotator, FVector(1220.0f, -232.0f, -20.0f)));
			// 14..15 Rail reinforcement (+Y and -Y)
			Track(AddPart(Actor, PitchPivot, Assets->CubeMesh, ColM, FVector(12.0f, 1.85f, 0.78f), FRotator(-2.6f, 0.0f, 0.0f), FVector(1260.0f, 232.0f, 104.0f)));
			Track(AddPart(Actor, PitchPivot, Assets->CubeMesh, ColM, FVector(12.0f, 1.85f, 0.78f), FRotator(-2.6f, 0.0f, 0.0f), FVector(1260.0f, -232.0f, 104.0f)));
			// 16. Accelerator channel (heats E -> H on fire)
			UMaterialInstanceDynamic* ChannelMat = nullptr;
			OutVisual.TurretAccelChannel = AddEmissivePart(Actor, PitchPivot, Assets->CubeMesh, ColE, 1.2f, FVector(5.4f, 0.22f, 1.18f), FRotator::ZeroRotator, FVector(1725.0f, 146.0f, -6.0f), &ChannelMat);
			OutVisual.TurretChannelMat = ChannelMat;

			// 17. Crossed-plane additive muzzle flash at X = +2000 cm (avoids sphere-blob silhouette)
			if (Assets->PlaneMesh)
			{
				const FLinearColor FlashCore = FMath::Lerp(ColE, FLinearColor::White, 0.75f);
				if (UMaterialInstanceDynamic* FlashMat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(Actor, FlashCore, ColE, 0.0f))
				{
					USceneComponent* FlashPivot = CreateChildPivot(Actor, PitchPivot, FVector(static_cast<float>(TurretBarrelLengthCm), 0.0f, 0.0f));
					auto AddFlashBlade = [&](const FRotator& BladeRot)
					{
						UStaticMeshComponent* Blade = NewObject<UStaticMeshComponent>(Actor);
						Blade->SetMobility(EComponentMobility::Movable);
						Blade->bDisallowNanite = true;
						Blade->SetStaticMesh(Assets->PlaneMesh);
						Blade->SetCollisionEnabled(ECollisionEnabled::NoCollision);
						Blade->SetCastShadow(false);
						Blade->SetRelativeLocation(FVector(260.0f, 0.0f, 0.0f));
						Blade->SetRelativeRotation(BladeRot);
						Blade->SetRelativeScale3D(FVector(9.0f, 4.2f, 1.0f));
						Blade->SetMaterial(0, FlashMat);
						Blade->SetupAttachment(FlashPivot);
						Blade->RegisterComponent();
					};
					AddFlashBlade(FRotator::ZeroRotator);
					AddFlashBlade(FRotator(0.0f, 0.0f, 90.0f));
					FlashPivot->SetVisibility(false, true);
					OutVisual.TurretMuzzleFlash = FlashPivot;
					OutVisual.TurretMuzzleFlashMat = FlashMat;
				}
			}

			OutVisual.WreckMat.Reset(CreateDarkWreckMaterial(Actor));
		}
		else if (Kind == Engine)
		{
			if (Assets->PlaneMesh)
			{
				if (UMaterialInstanceDynamic* GlowMat = USpaceArenaVisualAssets::CreateViperPlasmaGlowMaterial(
						Actor, EnginePlasmaCoreColor, EnginePlasmaHaloColor, EnginePlasmaBaseIntensity))
				{
					UStaticMeshComponent* Aperture = NewObject<UStaticMeshComponent>(Actor);
					Aperture->SetMobility(EComponentMobility::Movable);
					Aperture->bDisallowNanite = true;
					Aperture->SetStaticMesh(Assets->PlaneMesh);
					Aperture->SetCollisionEnabled(ECollisionEnabled::NoCollision);
					Aperture->SetCastShadow(false);
					Aperture->SetRelativeLocation(FVector::ZeroVector);
					Aperture->SetRelativeRotation(EngineApertureRot);
					Aperture->SetRelativeScale3D(EngineApertureScale);
					Aperture->SetMaterial(0, GlowMat);
					Aperture->SetupAttachment(Root);
					Aperture->RegisterComponent();
					OutVisual.Reactor = Aperture;
					OutVisual.ReactorMat = GlowMat;
				}
			}
			OutVisual.WreckMat.Reset(CreateDarkWreckMaterial(Actor));
		}
		else if (Kind == Core)
		{
			// Internal core at hull center: keep actor root only with no exposed mesh.
		}
		return Actor;
	}

	void UpdateObjectiveVisual(
		FObjectiveVisual& Visual,
		int32 Kind,
		float HpFraction,
		bool bAlive,
		float TimeSec,
		float Dt,
		const FVector* EngagedAimDirUe
	)
	{
		if (Kind == ShieldGen)
		{
			if (!bAlive)
			{
				if (!Visual.bWreck)
				{
					Visual.bWreck = true;
					ApplyWreckMaterialsOnce(Visual);
					if (UStaticMeshComponent* MainHousing = Visual.ShieldMainHousing.Get())
					{
						MainHousing->SetRelativeRotation(FRotator(10.0f, 0.0f, 0.0f));
					}
					if (UStaticMeshComponent* UpperPlate = Visual.ShieldUpperPlate.Get())
					{
						UpperPlate->SetRelativeRotation(FRotator(-18.0f, 0.0f, 0.0f));
					}
					for (int32 MastIdx = 0; MastIdx < 3; ++MastIdx)
					{
						if (UStaticMeshComponent* Mast = Visual.ShieldMasts[MastIdx].Get())
						{
							Mast->SetVisibility(false);
						}
					}
				}
				if (UStaticMeshComponent* Wash = Visual.Reactor.Get())
				{
					Wash->SetVisibility(false);
				}
				if (UMaterialInstanceDynamic* WashMat = Visual.ReactorMat.Get())
				{
					WashMat->SetScalarParameterValue(TEXT("Intensity"), 0.0f);
				}
				return;
			}

			if (Visual.bWreck)
			{
				Visual.bWreck = false;
				RestoreOriginalMaterials(Visual);
				if (UStaticMeshComponent* MainHousing = Visual.ShieldMainHousing.Get())
				{
					MainHousing->SetRelativeRotation(FRotator::ZeroRotator);
				}
				if (UStaticMeshComponent* UpperPlate = Visual.ShieldUpperPlate.Get())
				{
					UpperPlate->SetRelativeRotation(FRotator::ZeroRotator);
				}
				for (int32 MastIdx = 0; MastIdx < 3; ++MastIdx)
				{
					if (UStaticMeshComponent* Mast = Visual.ShieldMasts[MastIdx].Get())
					{
						Mast->SetVisibility(true);
					}
				}
			}

			float ScaleFactor = 0.52f;
			float Intensity = 0.0f;
			SampleShieldBreath(TimeSec + Visual.PhaseOffsetSec, ScaleFactor, Intensity);
			if (HpFraction < 0.5f)
			{
				ScaleFactor *= (0.58f / 1.10f);
				Intensity *= 0.5f;
				// Deterministic 80-180 ms dropouts (~130 ms slots).
				const uint32 Slot = static_cast<uint32>(FMath::FloorToInt(FMath::Max(0.0f, TimeSec) / 0.13f));
				const uint32 Hash = (Slot * 2654435761u) ^ (Visual.VisualSeed * 40503u);
				if ((Hash % 5u) == 0u)
				{
					Intensity = 0.0f;
				}
			}
			if (UStaticMeshComponent* Wash = Visual.Reactor.Get())
			{
				Wash->SetVisibility(true);
				Wash->SetRelativeScale3D(FVector(128.0f * ScaleFactor, 80.0f * ScaleFactor, 1.0f));
			}
			if (UMaterialInstanceDynamic* WashMat = Visual.ReactorMat.Get())
			{
				WashMat->SetScalarParameterValue(TEXT("Intensity"), Intensity * ShieldFieldIntensityScale);
			}
			return;
		}

		if (Kind == Turret)
		{
			if (!bAlive)
			{
				if (!Visual.bWreck)
				{
					Visual.bWreck = true;
					ApplyWreckMaterialsOnce(Visual);
					if (UStaticMeshComponent* DoorPos = Visual.TurretDoorPos.Get())
					{
						DoorPos->SetRelativeLocation(FVector(0.0f, 555.0f + 0.35f * TurretDoorSlideCm, -21.6f));
						DoorPos->SetRelativeRotation(FRotator(0.0f, 0.0f, 17.0f));
					}
					if (UStaticMeshComponent* DoorNeg = Visual.TurretDoorNeg.Get())
					{
						DoorNeg->SetRelativeLocation(FVector(0.0f, -555.0f - 0.35f * TurretDoorSlideCm, -21.6f));
						DoorNeg->SetRelativeRotation(FRotator(0.0f, 0.0f, -17.0f));
					}
					if (UStaticMeshComponent* SidePos = Visual.TurretSideArmourPos.Get())
					{
						SidePos->SetRelativeRotation(FRotator(9.0f, -13.0f, 42.0f));
					}
					if (UStaticMeshComponent* SideNeg = Visual.TurretSideArmourNeg.Get())
					{
						SideNeg->SetRelativeRotation(FRotator(9.0f, 13.0f, -42.0f));
					}
					if (UStaticMeshComponent* Roof = Visual.TurretRoofFairing.Get())
					{
						Roof->SetRelativeLocation(FVector(-160.0f, 0.0f, 600.0f));
						Roof->SetRelativeRotation(FRotator(25.0f, 0.0f, 0.0f));
					}
					if (UStaticMeshComponent* Sensor = Visual.TurretSensorEye.Get())
					{
						Sensor->SetVisibility(false);
					}
					if (UStaticMeshComponent* Channel = Visual.TurretAccelChannel.Get())
					{
						Channel->SetVisibility(false);
					}
					if (UMaterialInstanceDynamic* HatchMat = Visual.TurretHatchMat.Get())
					{
						HatchMat->SetScalarParameterValue(TEXT("Glow"), 0.0f);
					}
				}
				StepTurretState(Visual.TurretState, Dt, false, 0.0f, 0.0f, 0.0f, false);
				if (USceneComponent* Elev = Visual.TurretElevatorPivot.Get())
				{
					Elev->SetRelativeLocation(FVector(0.0f, 0.0f, TurretElevatorDestroyedZCm));
				}
				if (USceneComponent* Pitch = Visual.TurretPitchPivot.Get())
				{
					Pitch->SetRelativeRotation(FRotator(-8.0f, 0.0f, 0.0f));
				}
				if (USceneComponent* Flash = Visual.TurretMuzzleFlash.Get())
				{
					Flash->SetVisibility(false, true);
				}
				if (UMaterialInstanceDynamic* FlashMat = Visual.TurretMuzzleFlashMat.Get())
				{
					FlashMat->SetScalarParameterValue(TEXT("Intensity"), 0.0f);
				}
				return;
			}

			if (Visual.bWreck)
			{
				Visual.bWreck = false;
				RestoreOriginalMaterials(Visual);
				if (UStaticMeshComponent* DoorPos = Visual.TurretDoorPos.Get())
				{
					DoorPos->SetRelativeRotation(FRotator::ZeroRotator);
				}
				if (UStaticMeshComponent* DoorNeg = Visual.TurretDoorNeg.Get())
				{
					DoorNeg->SetRelativeRotation(FRotator::ZeroRotator);
				}
				if (UStaticMeshComponent* SidePos = Visual.TurretSideArmourPos.Get())
				{
					SidePos->SetRelativeRotation(FRotator(9.0f, -13.0f, 38.0f));
				}
				if (UStaticMeshComponent* SideNeg = Visual.TurretSideArmourNeg.Get())
				{
					SideNeg->SetRelativeRotation(FRotator(9.0f, 13.0f, -38.0f));
				}
				if (UStaticMeshComponent* Roof = Visual.TurretRoofFairing.Get())
				{
					Roof->SetRelativeLocation(FVector(-160.0f, 0.0f, 320.0f));
					Roof->SetRelativeRotation(FRotator(3.0f, 0.0f, 0.0f));
				}
				if (UStaticMeshComponent* Sensor = Visual.TurretSensorEye.Get())
				{
					Sensor->SetVisibility(true);
				}
				if (UStaticMeshComponent* Channel = Visual.TurretAccelChannel.Get())
				{
					Channel->SetVisibility(true);
				}
				Visual.TurretState = FTurretAnimState{};
				Visual.LastTargetSec = -100.0f;
				Visual.LastShotSec = -100.0f;
			}

			const bool bHasReplicatedAim = (EngagedAimDirUe != nullptr) && !EngagedAimDirUe->IsNearlyZero();
			const bool bRecentShot = (TimeSec - Visual.LastShotSec) <= TurretRetractDelaySec
				&& !Visual.LastShotDirWorld.IsNearlyZero();
			const bool bHasTarget = bHasReplicatedAim || bRecentShot;
			if (bHasReplicatedAim)
			{
				Visual.LastTargetSec = TimeSec;
			}

			float DesiredYawDeg = Visual.TurretState.YawDeg;
			float DesiredPitchDeg = Visual.TurretState.PitchDeg;
			if (bHasTarget)
			{
				if (AActor* Owner = Visual.OwnerActor.Get())
				{
					const FVector AimWorldDir = bHasReplicatedAim
						? EngagedAimDirUe->GetSafeNormal()
						: Visual.LastShotDirWorld;
					if (!AimWorldDir.IsNearlyZero())
					{
						const FVector LocalDir = Owner->GetActorQuat().UnrotateVector(AimWorldDir).GetSafeNormal();
						const FRotator LocalAim = LocalDir.Rotation();
						DesiredYawDeg = FMath::UnwindDegrees(LocalAim.Yaw);
						DesiredPitchDeg = FMath::Clamp(LocalAim.Pitch, TurretMinPitchDeg, TurretMaxPitchDeg);
					}
				}
			}

			StepTurretState(Visual.TurretState, Dt, bHasTarget, DesiredYawDeg, DesiredPitchDeg, HpFraction, true);

			const float DoorSmooth = FMath::SmoothStep(0.0f, 1.0f, Visual.TurretState.DoorOpen);
			const float ElevSmooth = FMath::SmoothStep(0.0f, 1.0f, Visual.TurretState.ElevatorRise);
			const float ElevZCm = FMath::Lerp(TurretElevatorStowedZCm, TurretElevatorDeployedZCm, ElevSmooth);
			const float DoorOffsetCm = DoorSmooth * TurretDoorSlideCm;

			if (UStaticMeshComponent* DoorPos = Visual.TurretDoorPos.Get())
			{
				DoorPos->SetRelativeLocation(FVector(0.0f, 555.0f + DoorOffsetCm, -21.6f));
			}
			if (UStaticMeshComponent* DoorNeg = Visual.TurretDoorNeg.Get())
			{
				DoorNeg->SetRelativeLocation(FVector(0.0f, -555.0f - DoorOffsetCm, -21.6f));
			}
			if (USceneComponent* Elev = Visual.TurretElevatorPivot.Get())
			{
				Elev->SetRelativeLocation(FVector(0.0f, 0.0f, ElevZCm));
			}
			if (USceneComponent* Yaw = Visual.TurretYawPivot.Get())
			{
				Yaw->SetRelativeRotation(FRotator(0.0f, Visual.TurretState.YawDeg, 0.0f));
			}
			if (USceneComponent* Pitch = Visual.TurretPitchPivot.Get())
			{
				Pitch->SetRelativeRotation(FRotator(Visual.TurretState.PitchDeg, 0.0f, 0.0f));
			}
			if (USceneComponent* Flash = Visual.TurretMuzzleFlash.Get())
			{
				const float ShotAge = TimeSec - Visual.LastShotSec;
				const bool bFlashActive = ShotAge >= 0.0f && ShotAge < TurretMuzzleFlashDurationSec;
				Flash->SetVisibility(bFlashActive, true);
				if (UMaterialInstanceDynamic* FlashMat = Visual.TurretMuzzleFlashMat.Get())
				{
					const float Fade = bFlashActive ? (1.0f - ShotAge / TurretMuzzleFlashDurationSec) : 0.0f;
					FlashMat->SetScalarParameterValue(TEXT("Intensity"), TurretMuzzleFlashPeakIntensity * Fade * Fade);
				}
			}

			const bool bDamaged = (HpFraction < 0.5f);
			if (UMaterialInstanceDynamic* HatchMat = Visual.TurretHatchMat.Get())
			{
				HatchMat->SetVectorParameterValue(TEXT("Color"), Visual.TeamIndicatorColor);
				HatchMat->SetScalarParameterValue(TEXT("Glow"), bDamaged ? 0.4f : 1.2f);
			}
			if (UMaterialInstanceDynamic* SensorMat = Visual.TurretSensorMat.Get())
			{
				float SensorGlow = 1.2f;
				if (bDamaged)
				{
					const uint32 FlickSlot = static_cast<uint32>(FMath::FloorToInt(FMath::Max(0.0f, TimeSec) / 0.09f));
					const uint32 FlickHash = (FlickSlot * 2654435761u) ^ (Visual.VisualSeed * 40503u);
					SensorGlow = ((FlickHash % 4u) == 0u) ? 0.1f : 0.8f;
				}
				SensorMat->SetVectorParameterValue(TEXT("Color"), Visual.TeamIndicatorColor);
				SensorMat->SetScalarParameterValue(TEXT("Glow"), SensorGlow);
			}
			if (UMaterialInstanceDynamic* ChannelMat = Visual.TurretChannelMat.Get())
			{
				const float Heat = FMath::Clamp(Visual.TurretState.HeatFlash, 0.0f, 1.0f);
				const FLinearColor ChannelColor = FMath::Lerp(Visual.TeamIndicatorColor, TurretHeatColor, Heat);
				const float ChannelGlow = FMath::Lerp(1.2f, 2.4f, Heat);
				ChannelMat->SetVectorParameterValue(TEXT("Color"), ChannelColor);
				ChannelMat->SetScalarParameterValue(TEXT("Glow"), ChannelGlow);
			}
			return;
		}

		// Engine, Core, Torpedo (preserve existing behaviour + revive material restoration)
		if (!bAlive)
		{
			if (!Visual.bWreck)
			{
				Visual.bWreck = true;
				ApplyWreckMaterialsOnce(Visual);
			}
			if (UStaticMeshComponent* Reactor = Visual.Reactor.Get())
			{
				Reactor->SetVisibility(false);
			}
			if (UMaterialInstanceDynamic* Mat = Visual.ReactorMat.Get())
			{
				Mat->SetScalarParameterValue(TEXT("Intensity"), 0.0f);
			}
			return;
		}
		if (Visual.bWreck)
		{
			Visual.bWreck = false;
			RestoreOriginalMaterials(Visual);
		}
		if (Kind == Engine)
		{
			if (UStaticMeshComponent* Reactor = Visual.Reactor.Get())
			{
				Reactor->SetVisibility(true);
			}
			if (UMaterialInstanceDynamic* Mat = Visual.ReactorMat.Get())
			{
				const float Pulse = EnginePlasmaBaseIntensity + 1.0f * FMath::Sin(TimeSec * 4.5f);
				Mat->SetScalarParameterValue(TEXT("Intensity"), Pulse);
			}
		}
	}
}

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	bool DecodeOct(const FVector2D& Oct, FVector& OutServerDir)
	{
		float U = Oct.X;
		float V = Oct.Y;
		const float Z = 1.0f - FMath::Abs(U) - FMath::Abs(V);
		if (Z < 0.0f)
		{
			const float FoldU = (1.0f - FMath::Abs(V)) * (U < 0.0f ? -1.0f : 1.0f);
			const float FoldV = (1.0f - FMath::Abs(U)) * (V < 0.0f ? -1.0f : 1.0f);
			U = FoldU;
			V = FoldV;
		}
		OutServerDir = FVector(U, V, Z).GetSafeNormal();
		return !OutServerDir.IsNearlyZero();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierAimEncodingTest,
	"SpaceArena.CarrierAssault.OctahedralAimEncoding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierAimEncodingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	// UE (x, y, z) maps to server (y, z, -x): UE +Y is server +X, UE +Z is server +Y.
	TestTrue(TEXT("UE +Y encodes to (1, 0)"), EncodeAimOctahedral(FVector(0, 1, 0)).Equals(FVector2D(1, 0), 1e-5));
	TestTrue(TEXT("UE +Z encodes to (0, 1)"), EncodeAimOctahedral(FVector(0, 0, 1)).Equals(FVector2D(0, 1), 1e-5));
	TestTrue(TEXT("UE +X (server -Z) folds to (1, 1)"), EncodeAimOctahedral(FVector(1, 0, 0)).Equals(FVector2D(1, 1), 1e-5));
	const FVector2D Zero = EncodeAimOctahedral(FVector::ZeroVector);
	TestTrue(TEXT("Zero direction never encodes (0, 0)"), FMath::RoundToFloat(Zero.X * 32767.0) != 0.0f);

	const FVector Dirs[] = { FVector(1, 0.3, -0.2), FVector(-1, 0.1, 0.5), FVector(0.2, -1, -0.4), FVector(-0.3, -0.2, -1), FVector(0.001, 0.0, 0.0) };
	for (const FVector& Raw : Dirs)
	{
		const FVector Dir = Raw.GetSafeNormal();
		FVector Server;
		const FVector2D Oct = EncodeAimOctahedral(Dir);
		TestTrue(TEXT("Components stay in [-1, 1]"), FMath::Abs(Oct.X) <= 1.0 && FMath::Abs(Oct.Y) <= 1.0);
		TestTrue(TEXT("Decodes"), DecodeOct(Oct, Server));
		const PopgunVec3f Expected = popgun_ue_to_server_dir(Dir.X, Dir.Y, Dir.Z);
		TestTrue(TEXT("Round-trips to the server direction"), Server.Equals(FVector(Expected.x, Expected.y, Expected.z), 1e-3));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierLaunchThreatTest,
	"SpaceArena.CarrierAssault.LaunchRotationAndThreatPriority",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierLaunchThreatTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;
	const FScopedTestMapClient MapScope;
	TestTrue(TEXT("Carriers map loaded via FFI"), MapScope.bMapLoaded);

	TestTrue(TEXT("Team 1 launches along -Y (yaw -90)"), FMath::IsNearlyEqual(LaunchRotation(1).Yaw, -90.0f)
		&& LaunchRotation(1).Vector().Equals(FVector(0.0, -1.0, 0.0), 1e-4));
	TestTrue(TEXT("Team 2 launch yaw"), FMath::IsNearlyEqual(LaunchRotation(2).Yaw, -162.0f));

	TArray<FThreatCandidate> Threats = {
		{ 1, Fighter, false, true, FVector(1000, 0, 0) },
		{ 2, Bomber, false, true, FVector(9000, 0, 0) },
		{ 3, Bomber, false, true, FVector(5000, 0, 0) },
		{ 4, Torpedo, true, true, FVector(100, 0, 0) },
		{ 5, Torpedo, false, false, FVector(100, 0, 0) },
		{ 6, Core, false, true, FVector(100, 0, 0) },
		{ 8, Engine, false, true, FVector(100, 0, 0) },
	};
	TestEqual(TEXT("Nearest bomber beats fighters; friendly, dead and structures ignored"), SelectHighestPriorityThreat(Threats, FVector::ZeroVector), static_cast<int64>(3));
	Threats.Add({ 7, Torpedo, false, true, FVector(60000, 0, 0) });
	TestEqual(TEXT("Hostile torpedo outranks bombers"), SelectHighestPriorityThreat(Threats, FVector::ZeroVector), static_cast<int64>(7));
	Threats.Empty();
	TestEqual(TEXT("No threats"), SelectHighestPriorityThreat(Threats, FVector::ZeroVector), static_cast<int64>(-1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaCarrierStageGateFeedbackTest,
	"SpaceArena.CarrierAssault.StageGateAndHitFeedback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaCarrierStageGateFeedbackTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
	const FScopedTestMapClient MapScope;
	TestTrue(TEXT("Carriers map loaded via FFI"), MapScope.bMapLoaded);

	TestTrue(TEXT("ShieldGen max HP is 600"), FMath::IsNearlyEqual(MaxHp(ShieldGen), 600.0f));
	TestTrue(TEXT("Turret max HP is 350"), FMath::IsNearlyEqual(MaxHp(Turret), 350.0f));
	TestTrue(TEXT("Engine max HP is 500"), FMath::IsNearlyEqual(MaxHp(Engine), 500.0f));
	TestTrue(TEXT("Engine hit radius is 32 m"), FMath::IsNearlyEqual(HitRadiusCm(Engine), 3200.0f));
	TestTrue(TEXT("Core max HP is 2800"), FMath::IsNearlyEqual(MaxHp(Core), 2800.0f));
	TestTrue(TEXT("Torpedo max HP is 30"), FMath::IsNearlyEqual(MaxHp(Torpedo), 30.0f));
	TestTrue(TEXT("Fighter max HP is 100"), FMath::IsNearlyEqual(MaxHp(Fighter), 100.0f));

	TestTrue(TEXT("Hull always deflects armor"), ClassifyHit(HullSurface, false) == EHitFeedback::DeflectedArmor);
	TestTrue(TEXT("Core is always a subsystem hit"), ClassifyHit(Core, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("ShieldGen is a subsystem hit"), ClassifyHit(ShieldGen, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("Turret is a subsystem hit"), ClassifyHit(Turret, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("Engine is a subsystem hit"), ClassifyHit(Engine, false) == EHitFeedback::Subsystem);
	TestTrue(TEXT("Engine is a subsystem hit even with shield flag"), ClassifyHit(Engine, true) == EHitFeedback::Subsystem);
	TestTrue(TEXT("Fighter with shield"), ClassifyHit(Fighter, true) == EHitFeedback::Shield);
	TestTrue(TEXT("Fighter hull"), ClassifyHit(Bomber, false) == EHitFeedback::Hull);
	TestTrue(TEXT("Arena radius read from loaded map"), FMath::IsNearlyEqual(ArenaRadiusCm(), 800000.0f, 1.0f));
	TestTrue(TEXT("Aurora pose read from loaded map"), CarrierOriginCm(1).Equals(FVector(-355500.0, -20000.0, -162000.0), 1.0));
	TestTrue(TEXT("Bastion pose read from loaded map"), CarrierOriginCm(2).Equals(FVector(372500.0, 36000.0, 165000.0), 1.0));
	TestTrue(TEXT("Bastion yaw read from loaded map"), FMath::IsNearlyEqual(CarrierYawDeg(2), -72.0, 1e-2));
	// Without server GameConfig attached, popgun_space_is_in_resupply_zone returns POPGUN_SPACE_NO_MAP (2) -> false.
	TestFalse(TEXT("Resupply check fails closed without server config"), IsInResupplyZone(1, CarrierOriginCm(1)));
	TestTrue(TEXT("Torpedo hit is hull feedback"), ClassifyHit(Torpedo, false) == EHitFeedback::Hull);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaFs2SeekerTriangleTest,
	"SpaceArena.CarrierAssault.Fs2SeekerTriangle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaFs2SeekerTriangleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	const FVector2D Origin(960.0f, 540.0f);
	const FVector2D Target(1300.0f, 380.0f);
	const float Scale = 1.0f;

	const FFs2SeekerTriangle Hidden = ComputeFs2SeekerTriangle(Origin, Target, 0.0f, false, 1.0f, Scale);
	TestFalse(TEXT("Hidden when LockProgress=0 and not locked"), Hidden.bVisible);

	const FFs2SeekerTriangle Start = ComputeFs2SeekerTriangle(Origin, Target, 0.02f, false, 0.0f, Scale);
	TestTrue(TEXT("Visible at LockProgress=0.02"), Start.bVisible);
	TestFalse(TEXT("Not locked at LockProgress=0.02"), Start.bLocked);
	TestTrue(TEXT("Starts near OriginScreen within weave radius"), FVector2D::Distance(Start.Center, Origin) < 40.0f);

	const FFs2SeekerTriangle Early = ComputeFs2SeekerTriangle(Origin, Target, 0.05f, false, 1.0f, Scale);
	const FFs2SeekerTriangle MidA = ComputeFs2SeekerTriangle(Origin, Target, 0.5f, false, 1.0f, Scale);
	const FFs2SeekerTriangle MidB = ComputeFs2SeekerTriangle(Origin, Target, 0.5f, false, 2.0f, Scale);
	TestTrue(TEXT("Spins while acquiring"), !FMath::IsNearlyEqual(MidA.AngleRad, MidB.AngleRad, 1e-3f));
	TestTrue(TEXT("Moves closer to TargetScreen as LockProgress grows"),
		FVector2D::Distance(MidA.Center, Target) < FVector2D::Distance(Early.Center, Target));

	const FFs2SeekerTriangle Locked = ComputeFs2SeekerTriangle(Origin, Target, 1.0f, true, 1.25f, Scale);
	TestTrue(TEXT("Visible when locked"), Locked.bVisible);
	TestTrue(TEXT("Locked flag set"), Locked.bLocked);
	TestTrue(TEXT("Centered on TargetScreen when locked"), Locked.Center.Equals(Target, KINDA_SMALL_NUMBER));
	TestTrue(TEXT("Apex straight up (-HALF_PI) when locked"), FMath::IsNearlyEqual(Locked.AngleRad, -HALF_PI, KINDA_SMALL_NUMBER));

	const float Edge0 = FVector2D::Distance(Locked.Vertices[0], Locked.Vertices[1]);
	const float Edge1 = FVector2D::Distance(Locked.Vertices[1], Locked.Vertices[2]);
	const float Edge2 = FVector2D::Distance(Locked.Vertices[2], Locked.Vertices[0]);
	TestTrue(TEXT("Equilateral edge 0 == edge 1"), FMath::IsNearlyEqual(Edge0, Edge1, 1e-2f));
	TestTrue(TEXT("Equilateral edge 1 == edge 2"), FMath::IsNearlyEqual(Edge1, Edge2, 1e-2f));

	for (int32 K = 0; K < 3; ++K)
	{
		const FVector2D TickVec = Locked.TickEnds[K] - Locked.TickStarts[K];
		TestTrue(TEXT("Outward tick length ~6.5*Scale"), FMath::IsNearlyEqual(TickVec.Size(), 6.5f * Scale, 1e-2f));
		const FVector2D FromCenter = Locked.TickStarts[K] - Locked.Center;
		TestTrue(TEXT("Outward tick points away from Center"), FVector2D::DotProduct(TickVec.GetSafeNormal(), FromCenter.GetSafeNormal()) > 0.99f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaTargetFilterAndFlakTest,
	"SpaceArena.CarrierAssault.TargetFilterAndFlak",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaTargetFilterAndFlakTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;
	const FScopedTestMapClient MapScope;
	TestTrue(TEXT("Carriers map loaded via FFI"), MapScope.bMapLoaded);

	// Target filter separation: enemy units vs capital ship subsystems (Engine is subsystem, Torpedo is not)
	TestTrue(TEXT("IsSubsystem accepts Engine"), IsSubsystem(Engine));
	TestTrue(TEXT("IsOuterSubsystem accepts Engine"), IsOuterSubsystem(Engine));
	TestFalse(TEXT("IsSubsystem rejects Torpedo"), IsSubsystem(Torpedo));
	TestFalse(TEXT("IsOuterSubsystem rejects Core"), IsOuterSubsystem(Core));
	TestTrue(TEXT("IsSubsystem accepts Core"), IsSubsystem(Core));

	TestTrue(TEXT("ShipsOnly accepts Fighter"), MatchesTargetFilter(Fighter, ETargetFilter::ShipsOnly));
	TestTrue(TEXT("ShipsOnly accepts Bomber"), MatchesTargetFilter(Bomber, ETargetFilter::ShipsOnly));
	TestTrue(TEXT("ShipsOnly accepts Torpedo"), MatchesTargetFilter(Torpedo, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects ShieldGen"), MatchesTargetFilter(ShieldGen, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects Turret"), MatchesTargetFilter(Turret, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects Engine"), MatchesTargetFilter(Engine, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("ShipsOnly rejects Core"), MatchesTargetFilter(Core, ETargetFilter::ShipsOnly));

	TestFalse(TEXT("SubsystemsOnly rejects Fighter"), MatchesTargetFilter(Fighter, ETargetFilter::SubsystemsOnly));
	TestFalse(TEXT("SubsystemsOnly rejects Bomber"), MatchesTargetFilter(Bomber, ETargetFilter::SubsystemsOnly));
	TestFalse(TEXT("SubsystemsOnly rejects Torpedo"), MatchesTargetFilter(Torpedo, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts ShieldGen"), MatchesTargetFilter(ShieldGen, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts Turret"), MatchesTargetFilter(Turret, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts Engine"), MatchesTargetFilter(Engine, ETargetFilter::SubsystemsOnly));
	TestTrue(TEXT("SubsystemsOnly accepts Core"), MatchesTargetFilter(Core, ETargetFilter::SubsystemsOnly));

	// Plasma projectiles are excluded from all target filters
	TestTrue(TEXT("IsProjectile accepts Plasma"), IsProjectile(Plasma));
	TestFalse(TEXT("IsProjectile rejects Torpedo"), IsProjectile(Torpedo));
	TestFalse(TEXT("All filter rejects Plasma"), MatchesTargetFilter(Plasma, ETargetFilter::All));
	TestFalse(TEXT("ShipsOnly rejects Plasma"), MatchesTargetFilter(Plasma, ETargetFilter::ShipsOnly));
	TestFalse(TEXT("SubsystemsOnly rejects Plasma"), MatchesTargetFilter(Plasma, ETargetFilter::SubsystemsOnly));

	// Ventral turret detection relative to carrier origin Z
	TestTrue(TEXT("Aurora turret below origin is ventral"), IsVentralTurret(Turret, 1, CarrierOriginZCm(1) - 10000.0));
	TestFalse(TEXT("Aurora turret above origin is dorsal"), IsVentralTurret(Turret, 1, CarrierOriginZCm(1) + 10000.0));
	TestTrue(TEXT("Bastion turret below origin is ventral"), IsVentralTurret(Turret, 2, CarrierOriginZCm(2) - 10000.0));
	TestFalse(TEXT("Bastion turret above origin is dorsal"), IsVentralTurret(Turret, 2, CarrierOriginZCm(2) + 10000.0));

	// Server-to-UE turret aim rotation decoding & muzzle geometry (F3/C4/F8)
	const FVector ServerDirs[] = {
		FVector(1.0, 0.0, 0.0),
		FVector(0.0, 0.0, 1.0),
		FVector(0.6, 0.5, -0.6244998).GetSafeNormal(),
		FVector(-0.4, -0.7, 0.591608).GetSafeNormal(),
	};
	for (const FVector& ServerDir : ServerDirs)
	{
		const float YawRad = FMath::Atan2(static_cast<float>(ServerDir.Z), static_cast<float>(ServerDir.X));
		const float PitchRad = FMath::Asin(FMath::Clamp(static_cast<float>(ServerDir.Y), -1.0f, 1.0f));
		const PopgunEulerDeg RotDeg = popgun_server_angles_to_ue_deg(YawRad, PitchRad);
		const FRotator PluginRot(RotDeg.pitch_deg, RotDeg.yaw_deg, RotDeg.roll_deg);
		const FVector DecodedUe = TurretAimDirFromEntityRotation(PluginRot);
		const PopgunVec3d ExpectedRaw = popgun_server_to_ue_dir(
			static_cast<float>(ServerDir.X),
			static_cast<float>(ServerDir.Y),
			static_cast<float>(ServerDir.Z)
		);
		const FVector ExpectedUe(ExpectedRaw.x, ExpectedRaw.y, ExpectedRaw.z);
		TestTrue(TEXT("TurretAimDirFromEntityRotation matches server-to-UE dir"), DecodedUe.Equals(ExpectedUe, 1e-3));
	}
	const FVector AnchorCm(1000.0, -2000.0, 3000.0);
	const FVector MuzzleCm = TurretMuzzleCm(AnchorCm, FVector::UpVector, FVector::ForwardVector);
	TestTrue(TEXT("TurretMuzzleCm places pivot at +7 m normal and muzzle at +20 m aim"),
		MuzzleCm.Equals(FVector(3000.0, -2000.0, 3700.0), 1e-2));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaEngineAndCoreVisualsTest,
	"SpaceArena.CarrierAssault.EngineAndCoreVisuals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaEngineAndCoreVisualsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;

	// PlaneMesh normal (+Z) must point along actor local +X (outward aft direction set by caller).
	const FVector OutwardNormal = EngineApertureRot.Quaternion().RotateVector(FVector(0.0f, 0.0f, 1.0f));
	TestTrue(TEXT("Engine aperture plane normal points outward along +X"),
		OutwardNormal.Equals(FVector(1.0f, 0.0f, 0.0f), 1e-3f));

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Transient test world created"), TestWorld))
	{
		return false;
	}

	// Core keeps actor root only with no exposed mesh components.
	FObjectiveVisual CoreVis;
	AActor* CoreActor = SpawnObjectiveActor(TestWorld, Core, false, 1, 1, FVector::ZeroVector, CoreVis);
	TestNotNull(TEXT("Core actor spawned"), CoreActor);
	if (CoreActor)
	{
		TestNotNull(TEXT("Core keeps root component"), CoreActor->GetRootComponent());
		TArray<UStaticMeshComponent*> CoreMeshes;
		CoreActor->GetComponents<UStaticMeshComponent>(CoreMeshes);
		TestEqual(TEXT("Core has no exposed static mesh components"), CoreMeshes.Num(), 0);
	}
	TestTrue(TEXT("Core visual has no body parts"), CoreVis.Body.IsEmpty());
	TestFalse(TEXT("Core visual has no reactor mesh"), CoreVis.Reactor.IsValid());
	TestFalse(TEXT("Core visual has no shutter mesh"), CoreVis.Shutter.IsValid());

	// Engines extinguish individually when dead while sibling engines stay lit.
	FObjectiveVisual EngineAVis;
	FObjectiveVisual EngineBVis;
	AActor* EngineA = SpawnObjectiveActor(TestWorld, Engine, false, 1, 2, FVector(-146300.0, -7000.0, 6200.0), EngineAVis);
	AActor* EngineB = SpawnObjectiveActor(TestWorld, Engine, false, 1, 3, FVector(-146300.0, 7000.0, 6200.0), EngineBVis);
	TestNotNull(TEXT("Engine A actor spawned"), EngineA);
	TestNotNull(TEXT("Engine B actor spawned"), EngineB);

	UpdateObjectiveVisual(EngineAVis, Engine, 0.0f, false, 1.0f, 0.05f);
	UpdateObjectiveVisual(EngineBVis, Engine, 1.0f, true, 1.0f, 0.05f);
	TestTrue(TEXT("Dead Engine A enters wreck state"), EngineAVis.bWreck);
	TestFalse(TEXT("Alive Engine B stays active"), EngineBVis.bWreck);
	if (UStaticMeshComponent* ReactorA = EngineAVis.Reactor.Get())
	{
		const FVector CompNormal = ReactorA->GetRelativeRotation().Quaternion().RotateVector(FVector(0.0f, 0.0f, 1.0f));
		TestTrue(TEXT("Spawned engine aperture faces +X"), CompNormal.Equals(FVector(1.0f, 0.0f, 0.0f), 1e-3f));
		TestFalse(TEXT("Dead Engine A aperture is extinguished"), ReactorA->IsVisible());
	}
	if (UStaticMeshComponent* ReactorB = EngineBVis.Reactor.Get())
	{
		TestTrue(TEXT("Alive sibling Engine B aperture stays lit"), ReactorB->IsVisible());
	}

	// Reviving Engine A (round reset) restores its plasma glow.
	UpdateObjectiveVisual(EngineAVis, Engine, 1.0f, true, 2.0f, 0.05f);
	TestFalse(TEXT("Revived Engine A clears wreck state"), EngineAVis.bWreck);
	if (UStaticMeshComponent* ReactorA = EngineAVis.Reactor.Get())
	{
		TestTrue(TEXT("Revived Engine A aperture relights"), ReactorA->IsVisible());
	}

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaSubsystemVisualsTest,
	"SpaceArena.CarrierAssault.SubsystemVisuals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaSubsystemVisualsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace SpaceArenaAssault;
	const SpaceArenaServerRules::FScopedTestOverride RulesScope(SpaceArenaServerRules::MakeTestCarriersRules());
	const FScopedTestMapClient MapScope;
	TestTrue(TEXT("Carriers map loaded via FFI"), MapScope.bMapLoaded);

	// 1. Pure turret state machine: deploy within 0.8 s, slew, retract yaw/pitch -> 0 before elevator lowers, damaged no cycling.
	{
		FTurretAnimState State;
		constexpr float Dt = 0.05f;
		for (int32 Step = 0; Step < 16; ++Step)
		{
			StepTurretState(State, Dt, true, 45.0f, 30.0f, 1.0f, true);
		}
		TestTrue(TEXT("Turret doors reach fully open within 0.8 s"), FMath::IsNearlyEqual(State.DoorOpen, 1.0f, 1e-3f));
		TestTrue(TEXT("Turret elevator reaches fully deployed within 0.8 s"), FMath::IsNearlyEqual(State.ElevatorRise, 1.0f, 1e-3f));

		// Slew away from 0 toward (45, 30).
		for (int32 Step = 0; Step < 30; ++Step)
		{
			StepTurretState(State, Dt, true, 45.0f, 30.0f, 1.0f, true);
		}
		TestTrue(TEXT("Turret yaw slews toward target"), FMath::Abs(State.YawDeg - 45.0f) < 1.0f);
		TestTrue(TEXT("Turret pitch slews toward target"), FMath::Abs(State.PitchDeg - 30.0f) < 1.0f);

		// Target lost: hold for 2 s, then yaw/pitch must return to ~0 BEFORE elevator starts lowering.
		bool bElevatorLoweredEarly = false;
		bool bSawRecenterPhase = false;
		for (int32 Step = 0; Step < 120; ++Step)
		{
			StepTurretState(State, Dt, false, 0.0f, 0.0f, 1.0f, true);
			if (State.TimeSinceTargetSec >= 2.0f && (FMath::Abs(State.YawDeg) > 1.0f || FMath::Abs(State.PitchDeg) > 1.0f))
			{
				bSawRecenterPhase = true;
				if (State.ElevatorRise < 1.0f - 1e-4f)
				{
					bElevatorLoweredEarly = true;
				}
			}
		}
		TestTrue(TEXT("Turret passed through recentering phase before retracting"), bSawRecenterPhase);
		TestFalse(TEXT("Turret elevator waits until yaw/pitch return to ~0"), bElevatorLoweredEarly);
		TestTrue(TEXT("Turret elevator retracts fully"), FMath::IsNearlyEqual(State.ElevatorRise, 0.0f, 1e-3f));
		TestTrue(TEXT("Turret doors close fully"), FMath::IsNearlyEqual(State.DoorOpen, 0.0f, 1e-3f));

		// Damaged (<50% HP): jammed at Z=+200 cm, pitch +3 deg, never cycles.
		const float ExpectedDamagedRise = (200.0f - (-700.0f)) / (1000.0f - (-700.0f));
		for (int32 Step = 0; Step < 20; ++Step)
		{
			StepTurretState(State, Dt, (Step % 2) == 0, 60.0f, 40.0f, 0.35f, true);
			TestTrue(TEXT("Damaged turret stays jammed at Z=+200 cm"), FMath::IsNearlyEqual(State.ElevatorRise, ExpectedDamagedRise, 1e-3f));
			TestTrue(TEXT("Damaged turret pitch stays jammed at +3 deg"), FMath::IsNearlyEqual(State.PitchDeg, 3.0f, 1e-3f));
		}
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Transient test world created"), TestWorld))
	{
		return false;
	}

	// 2. Spawned turret root location, team-2 yaw (-72), ventral up vector (-Z).
	const FVector DorsalPos = CarrierOriginCm(2) + FVector(0.0, 0.0, 10500.0);
	FObjectiveVisual DorsalVis;
	AActor* DorsalTurret = SpawnObjectiveActor(TestWorld, Turret, false, 2, 101, DorsalPos, DorsalVis);
	TestNotNull(TEXT("Dorsal Team-2 turret spawned"), DorsalTurret);
	if (DorsalTurret)
	{
		TestTrue(TEXT("Dorsal turret root stays at PosCm"), DorsalTurret->GetActorLocation().Equals(DorsalPos, 1e-2));
		TestTrue(TEXT("Team-2 turret yaw is -72 deg"), FMath::IsNearlyEqual(DorsalTurret->GetActorRotation().Yaw, -72.0, 1e-2));
		TestTrue(TEXT("Dorsal turret up vector is +Z"), DorsalTurret->GetActorUpVector().Equals(FVector::UpVector, 1e-3));
	}

	const FVector VentralPos = CarrierOriginCm(2) + FVector(0.0, 0.0, -9500.0);
	FObjectiveVisual VentralVis;
	AActor* VentralTurret = SpawnObjectiveActor(TestWorld, Turret, false, 2, 102, VentralPos, VentralVis);
	TestNotNull(TEXT("Ventral Team-2 turret spawned"), VentralTurret);
	if (VentralTurret)
	{
		TestTrue(TEXT("Ventral turret root stays at PosCm"), VentralTurret->GetActorLocation().Equals(VentralPos, 1e-2));
		TestTrue(TEXT("Ventral turret up vector is -Z"), VentralTurret->GetActorUpVector().Equals(-FVector::UpVector, 1e-3));
	}

	// 3. Wreck -> revive restores original materials (pointer equality) & transforms; no material growth over 100 ticks.
	if (DorsalTurret)
	{
		TArray<UMaterialInterface*> InitialMats;
		for (const TWeakObjectPtr<UStaticMeshComponent>& CompPtr : DorsalVis.Body)
		{
			UStaticMeshComponent* Comp = CompPtr.Get();
			InitialMats.Add(Comp ? Comp->GetMaterial(0) : nullptr);
		}
		const FTransform InitialRoofXf = DorsalVis.TurretRoofFairing.IsValid()
			? DorsalVis.TurretRoofFairing->GetRelativeTransform()
			: FTransform::Identity;

		const FVector EngagedAimDir = FVector(12000.0, 8000.0, 9000.0).GetSafeNormal();
		for (int32 TickIdx = 0; TickIdx < 100; ++TickIdx)
		{
			UpdateObjectiveVisual(DorsalVis, Turret, 1.0f, true, static_cast<float>(TickIdx) * 0.05f, 0.05f, &EngagedAimDir);
		}
		TestEqual(TEXT("No body material array growth after 100 ticks"), DorsalVis.OriginalBodyMaterials.Num(), InitialMats.Num());
		for (int32 Idx = 0; Idx < InitialMats.Num(); ++Idx)
		{
			UStaticMeshComponent* Comp = DorsalVis.Body[Idx].Get();
			TestEqual(TEXT("Alive turret keeps exact original material pointer"), Comp ? Comp->GetMaterial(0) : nullptr, InitialMats[Idx]);
		}
		NotifyObjectiveShot(DorsalVis, EngagedAimDir, 5.0f);
		if (USceneComponent* Flash = DorsalVis.TurretMuzzleFlash.Get())
		{
			TestTrue(TEXT("NotifyObjectiveShot shows turret muzzle flash"), Flash->IsVisible());
			UpdateObjectiveVisual(DorsalVis, Turret, 1.0f, true, 5.2f, 0.05f, &EngagedAimDir);
			TestFalse(TEXT("Turret muzzle flash hides after duration"), Flash->IsVisible());
		}

		// Destroy -> wreck
		UpdateObjectiveVisual(DorsalVis, Turret, 0.0f, false, 6.0f, 0.05f);
		TestTrue(TEXT("Destroyed turret enters wreck state"), DorsalVis.bWreck);

		// Revive -> restore
		UpdateObjectiveVisual(DorsalVis, Turret, 1.0f, true, 7.0f, 0.05f);
		TestFalse(TEXT("Revived turret clears wreck state"), DorsalVis.bWreck);
		for (int32 Idx = 0; Idx < InitialMats.Num(); ++Idx)
		{
			UStaticMeshComponent* Comp = DorsalVis.Body[Idx].Get();
			TestEqual(TEXT("Revived turret restores exact original material pointer"), Comp ? Comp->GetMaterial(0) : nullptr, InitialMats[Idx]);
		}
		if (UStaticMeshComponent* Roof = DorsalVis.TurretRoofFairing.Get())
		{
			TestTrue(TEXT("Revived turret restores roof fairing transform"), Roof->GetRelativeTransform().Equals(InitialRoofXf, 1e-2));
		}
	}

	// 4. ShieldGen: 23 lit parts, 0.35 flank scale, horizontal outward normal, breathing Reactor scale, wreck/revive.
	const FVector ShieldPos = CarrierOriginCm(1) + FVector(21500.0, 28000.0, -1800.0);
	FObjectiveVisual ShieldVis;
	AActor* ShieldActor = SpawnObjectiveActor(TestWorld, ShieldGen, true, 1, 201, ShieldPos, ShieldVis);
	TestNotNull(TEXT("ShieldGen actor spawned"), ShieldActor);
	TestEqual(TEXT("ShieldGen has 23 lit housing parts"), ShieldVis.Body.Num(), 23);
	if (ShieldActor)
	{
		TestTrue(TEXT("ShieldGen root stays at PosCm"), ShieldActor->GetActorLocation().Equals(ShieldPos, 1e-2));
		const FVector ExpectedNormal = ShieldGenOutwardNormal(1, ShieldPos);
		TestTrue(TEXT("ShieldGen +Z follows horizontal starboard flank normal"), ShieldActor->GetActorUpVector().Equals(ExpectedNormal, 1e-3));
		TestTrue(TEXT("ShieldGen outward normal is horizontal"), FMath::IsNearlyZero(ShieldActor->GetActorUpVector().Z, 1e-3));
	}
	if (UStaticMeshComponent* MainHousing = ShieldVis.ShieldMainHousing.Get())
	{
		const USceneComponent* Mount = MainHousing->GetAttachParent();
		TestNotNull(TEXT("ShieldGen housing attached to DeckMount"), Mount);
		if (Mount)
		{
			TestTrue(TEXT("ShieldGen DeckMount scaled to 0.35"), Mount->GetRelativeScale3D().Equals(FVector(ShieldGenVisualScale), 1e-3));
		}
	}
	// Port-side Bastion ShieldGen faces opposite lateral normal.
	const FVector BastionPortPos = CarrierOriginCm(2) + FRotator(0.0, CarrierYawDeg(2), 0.0).RotateVector(FVector(-28000.0, -25000.0, 1500.0));
	FObjectiveVisual BastionShieldVis;
	AActor* BastionShieldActor = SpawnObjectiveActor(TestWorld, ShieldGen, false, 2, 202, BastionPortPos, BastionShieldVis);
	if (BastionShieldActor)
	{
		const FVector ExpectedPortNormal = ShieldGenOutwardNormal(2, BastionPortPos);
		TestTrue(TEXT("Bastion port ShieldGen +Z follows horizontal port flank normal"), BastionShieldActor->GetActorUpVector().Equals(ExpectedPortNormal, 1e-3));
	}
	UpdateObjectiveVisual(ShieldVis, ShieldGen, 1.0f, true, 0.05f, 0.05f);
	const FVector ScaleEarly = ShieldVis.Reactor.IsValid() ? ShieldVis.Reactor->GetRelativeScale3D() : FVector::ZeroVector;
	UpdateObjectiveVisual(ShieldVis, ShieldGen, 1.0f, true, 1.25f, 0.05f);
	const FVector ScaleLater = ShieldVis.Reactor.IsValid() ? ShieldVis.Reactor->GetRelativeScale3D() : FVector::ZeroVector;
	if (ShieldVis.Reactor.IsValid())
	{
		TestFalse(TEXT("ShieldGen Reactor scale animates over time"), ScaleEarly.Equals(ScaleLater, 1e-2));
	}
	UpdateObjectiveVisual(ShieldVis, ShieldGen, 0.0f, false, 2.0f, 0.05f);
	TestTrue(TEXT("Destroyed ShieldGen enters wreck state"), ShieldVis.bWreck);
	if (ShieldVis.Reactor.IsValid())
	{
		TestFalse(TEXT("Destroyed ShieldGen hides Reactor field wash"), ShieldVis.Reactor->IsVisible());
	}
	UpdateObjectiveVisual(ShieldVis, ShieldGen, 1.0f, true, 3.0f, 0.05f);
	TestFalse(TEXT("Revived ShieldGen clears wreck state"), ShieldVis.bWreck);
	if (ShieldVis.Reactor.IsValid())
	{
		TestTrue(TEXT("Revived ShieldGen restores Reactor field wash"), ShieldVis.Reactor->IsVisible());
	}

	TestWorld->DestroyWorld(false);
	return true;
}

#endif
