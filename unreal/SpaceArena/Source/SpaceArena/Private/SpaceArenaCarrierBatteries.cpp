#include "SpaceArenaCarrierBatteries.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "SpaceArenaVisuals.h"

namespace SpaceArenaCarriers
{
	namespace
	{
		struct FTurretClassParams
		{
			int32 BarrelCount = 2;
			double YawSpeedDegPerSec = 22.0;
			double PitchSpeedDegPerSec = 16.0;
			double MinPitchDeg = -8.0;
			double MaxPitchDeg = 58.0;
			float RecoilCm = 125.0f;
			float RecoilBackSec = 0.065f;
			float RecoilReturnSec = 0.36f;
			float BoreCoolSec = 0.65f;
			float FlashLengthCm = 700.0f;
			float FlashRadiusCm = 300.0f;
			float FlashDurationSec = 0.09f;
			float TracerSpeedCmPerSec = 300000.0f;
			float TracerLengthCm = 6200.0f;
			float TracerWidthCm = 320.0f;
			float ImpactScale = 0.90f;
			double PivotOffsetZCm = 320.0;
			FVector PitchPivotLocalCm = FVector(540.0, 0.0, 340.0);
			double BarrelOffsetYCm[2] = { -240.0, 240.0 };
			double MuzzleXCm = 2360.0;
			FLinearColor TracerColor = FLinearColor(0.32f, 0.85f, 1.0f, 1.0f);
		};

		// Values from files/main-guns-buildspec.md (Kestrel = Aurora, Anvil = Bastion)
		const FTurretClassParams& GetClassParams(bool bBastion)
		{
			static const FTurretClassParams AuroraKestrel = {
				2, 22.0, 16.0, -8.0, 58.0,
				125.0f, 0.065f, 0.36f, 0.65f,
				700.0f, 300.0f, 0.09f,
				300000.0f, 6200.0f, 320.0f, 0.90f,
				320.0, FVector(540.0, 0.0, 340.0), { -240.0, 240.0 }, 2360.0,
				FLinearColor(0.32f, 0.85f, 1.0f, 1.0f)
			};
			// Flank-wall barbette has open downward clearance to depress toward Aurora (~3.3 km below)
			static const FTurretClassParams BastionAnvil = {
				1, 11.0, 8.0, -42.0, 42.0,
				200.0f, 0.095f, 0.62f, 0.95f,
				1200.0f, 600.0f, 0.135f,
				240000.0f, 8200.0f, 480.0f, 1.25f,
				380.0, FVector(780.0, 0.0, 420.0), { 0.0, 0.0 }, 2760.0,
				FLinearColor(1.0f, 0.56f, 0.18f, 1.0f)
			};
			return bBastion ? BastionAnvil : AuroraKestrel;
		}

		uint32 BatteryHash32(uint32 X)
		{
			X ^= X >> 16;
			X *= 0x7feb352du;
			X ^= X >> 15;
			X *= 0x846ca68bu;
			X ^= X >> 16;
			return X;
		}

		float BatteryHashUnit(uint32 Seed)
		{
			return static_cast<float>(BatteryHash32(Seed) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
		}

		FLinearColor HexColor(uint8 R, uint8 G, uint8 B)
		{
			return FLinearColor::FromSRGBColor(FColor(R, G, B, 255));
		}

		struct FTurretPalette
		{
			UMaterialInstanceDynamic* Armor = nullptr;
			UMaterialInstanceDynamic* Steel = nullptr;
			UMaterialInstanceDynamic* Dark = nullptr;
			UMaterialInstanceDynamic* Machined = nullptr;
			UMaterialInstanceDynamic* Accent = nullptr;
		};

		FTurretPalette CreateTurretPalette(AActor* Owner, const USpaceArenaVisualAssets* Assets, bool bBastion)
		{
			FTurretPalette Pal;
			if (!Assets)
			{
				return Pal;
			}
			const FLinearColor EmissiveNone = FLinearColor::Black;
			if (!bBastion)
			{
				Pal.Armor = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x62, 0x6E, 0x7C), 0.65f, 0.46f, EmissiveNone, 0.0f);
				Pal.Steel = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x46, 0x4C, 0x54), 0.85f, 0.38f, EmissiveNone, 0.0f);
				Pal.Dark = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x22, 0x25, 0x2A), 0.75f, 0.52f, EmissiveNone, 0.0f);
				Pal.Machined = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x86, 0x91, 0x9E), 0.90f, 0.24f, EmissiveNone, 0.0f);
				Pal.Accent = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x4B, 0xD8, 0xFF), 0.20f, 0.25f, HexColor(0x4B, 0xD8, 0xFF), 12.0f);
			}
			else
			{
				Pal.Armor = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x33, 0x37, 0x3D), 0.72f, 0.48f, EmissiveNone, 0.0f);
				Pal.Steel = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x4A, 0x4F, 0x57), 0.85f, 0.36f, EmissiveNone, 0.0f);
				Pal.Dark = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x1A, 0x1D, 0x21), 0.75f, 0.54f, EmissiveNone, 0.0f);
				Pal.Machined = Assets->CreateTurretPbrMaterial(Owner, HexColor(0x7A, 0x80, 0x89), 0.92f, 0.22f, EmissiveNone, 0.0f);
				Pal.Accent = Assets->CreateTurretPbrMaterial(Owner, HexColor(0xFF, 0x6E, 0x24), 0.20f, 0.25f, HexColor(0xFF, 0x6E, 0x24), 12.0f);
			}
			return Pal;
		}

		// /Engine/BasicShapes/Cube and Cylinder are 100 cm; metres map directly to scale
		UStaticMeshComponent* AddTurretPart(
			AActor* Owner,
			USceneComponent* Parent,
			UStaticMesh* Mesh,
			UMaterialInterface* Mat,
			const FVector& PosM,
			const FVector& ScaleM,
			const FRotator& Rot = FRotator::ZeroRotator
		)
		{
			if (!Owner || !Parent || !Mesh)
			{
				return nullptr;
			}
			UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Owner);
			Comp->SetStaticMesh(Mesh);
			if (Mat)
			{
				Comp->SetMaterial(0, Mat);
			}
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Comp->SetCastShadow(false);
			Comp->SetupAttachment(Parent);
			Comp->SetRelativeLocation(PosM * 100.0);
			Comp->SetRelativeRotation(Rot);
			Comp->SetRelativeScale3D(ScaleM);
			Comp->RegisterComponent();
			return Comp;
		}

		USceneComponent* AddSceneNode(AActor* Owner, USceneComponent* Parent, const FVector& PosCm, const FRotator& Rot = FRotator::ZeroRotator)
		{
			USceneComponent* Comp = NewObject<USceneComponent>(Owner);
			Comp->SetupAttachment(Parent);
			Comp->SetRelativeLocation(PosCm);
			Comp->SetRelativeRotation(Rot);
			Comp->RegisterComponent();
			return Comp;
		}

		FQuat MakeBaseLocalQuat(const FCarrierTurretMountSpec& Spec)
		{
			const FVector Up = Spec.MountNormalLocal.GetSafeNormal();
			const FVector FwdHint = FMath::Abs(FVector::DotProduct(Up, FVector::ForwardVector)) < 0.95
				? FVector::ForwardVector
				: FVector::UpVector;
			return FRotationMatrix::MakeFromZX(Up, FwdHint).ToQuat();
		}

		FQuat MakeTurretNeutralLocalQuat(const FCarrierTurretMountSpec& Spec)
		{
			return FRotationMatrix::MakeFromZX(
				Spec.TurretUpLocal.GetSafeNormal(),
				Spec.TurretForwardLocal.GetSafeNormal()
			).ToQuat();
		}

		// Turret neutral frame in carrier-local space, centered at the yaw pivot above the barbette
		FTransform MakeTurretFrameLocalXf(const FCarrierTurretMountSpec& Spec)
		{
			const FTurretClassParams& P = GetClassParams(Spec.bBastion);
			const FVector PivotPosLocal = Spec.MountPosLocalCm + Spec.MountNormalLocal.GetSafeNormal() * P.PivotOffsetZCm;
			return FTransform(MakeTurretNeutralLocalQuat(Spec), PivotPosLocal);
		}

		float EvalRecoilOffsetCm(float AgeSec, const FTurretClassParams& P)
		{
			if (AgeSec < 0.0f)
			{
				return 0.0f;
			}
			if (AgeSec <= P.RecoilBackSec)
			{
				const float Alpha = P.RecoilBackSec > 0.0f ? (AgeSec / P.RecoilBackSec) : 1.0f;
				return -P.RecoilCm * FMath::Clamp(Alpha, 0.0f, 1.0f);
			}
			const float RetAge = AgeSec - P.RecoilBackSec;
			if (RetAge < P.RecoilReturnSec)
			{
				const float Alpha = RetAge / P.RecoilReturnSec;
				const float Smooth = 1.0f - FMath::Square(1.0f - Alpha);
				return -P.RecoilCm * (1.0f - Smooth);
			}
			return 0.0f;
		}

		double StepAngleToward(double CurrentDeg, double TargetDeg, double MaxStepDeg)
		{
			const double Delta = FMath::FindDeltaAngleDegrees(CurrentDeg, TargetDeg);
			if (FMath::Abs(Delta) <= MaxStepDeg)
			{
				return FMath::UnwindDegrees(TargetDeg);
			}
			return FMath::UnwindDegrees(CurrentDeg + FMath::Sign(Delta) * MaxStepDeg);
		}

		void SyncTurretComponents(const FCarrierTurretState& Turret)
		{
			const FTurretClassParams& P = GetClassParams(Turret.Spec.bBastion);
			if (USceneComponent* Yaw = Turret.YawPivot.Get())
			{
				Yaw->SetRelativeRotation(FRotator(0.0, Turret.YawDeg, 0.0));
			}
			if (USceneComponent* Pitch = Turret.PitchPivot.Get())
			{
				Pitch->SetRelativeRotation(FRotator(Turret.PitchDeg, 0.0, 0.0));
			}
			for (int32 Barrel = 0; Barrel < Turret.BarrelCount; ++Barrel)
			{
				if (USceneComponent* Sled = Turret.RecoilSled[Barrel].Get())
				{
					const float RecoilCm = EvalRecoilOffsetCm(Turret.BarrelRecoilAgeSec[Barrel], P);
					Sled->SetRelativeLocation(FVector(RecoilCm, P.BarrelOffsetYCm[Barrel], 0.0));
				}
				if (UMaterialInstanceDynamic* Bore = Turret.BoreMat[Barrel].Get())
				{
					Bore->SetScalarParameterValue(TEXT("EmissiveStrength"), Turret.BarrelHeat[Barrel] * 18.0f);
				}
			}
		}

		FVector ApplyDispersion(const FVector& AimDir, uint32 Seed, double MaxHalfAngleDeg)
		{
			const double AzimuthRad = static_cast<double>(BatteryHashUnit(Seed ^ 0x51a7u)) * (2.0 * PI);
			const double AngleRad = FMath::DegreesToRadians(
				static_cast<double>(BatteryHashUnit(Seed ^ 0x9e37u)) * MaxHalfAngleDeg
			);
			const FVector UpRef = FMath::Abs(AimDir.Z) < 0.9 ? FVector::UpVector : FVector::RightVector;
			const FVector BasisU = FVector::CrossProduct(UpRef, AimDir).GetSafeNormal();
			const FVector BasisV = FVector::CrossProduct(AimDir, BasisU).GetSafeNormal();
			const FVector Perp = BasisU * FMath::Cos(AzimuthRad) + BasisV * FMath::Sin(AzimuthRad);
			return (AimDir * FMath::Cos(AngleRad) + Perp * FMath::Sin(AngleRad)).GetSafeNormal();
		}
	}

	const TArray<FCarrierTurretMountSpec>& GetCarrierTurretMountSpecs()
	{
		// Cross-referenced with CARRIER_BATTERY_STRIP_BOXES in scripts/prepare_space_arena_assets.py
		static const TArray<FCarrierTurretMountSpec> Specs = {
			// Aurora — 4 Kestrel twin turrets (dorsal/sponson +Z up, neutral forward +Y toward Bastion)
			{ false, FVector(876.0, 271.6, -11.8) * 100.0, FVector(0.0, 0.0, 1.0), FVector(0.0, 1.0, 0.0), FVector(0.0, 0.0, 1.0), 7.6, 0.4, 0, 0.30, 0.10, 11u },
			{ false, FVector(500.0, 141.4, 48.8) * 100.0, FVector(0.0, 0.0, 1.0), FVector(0.0, 1.0, 0.0), FVector(0.0, 0.0, 1.0), 7.6, 0.4, 1, 0.30, 0.10, 11u },
			{ false, FVector(-204.0, 285.2, -29.8) * 100.0, FVector(0.0, 0.0, 1.0), FVector(0.0, 1.0, 0.0), FVector(0.0, 0.0, 1.0), 7.6, 4.2, 0, 0.30, 0.10, 23u },
			{ false, FVector(-700.0, 107.5, 65.5) * 100.0, FVector(0.0, 0.0, 1.0), FVector(0.0, 1.0, 0.0), FVector(0.0, 0.0, 1.0), 7.6, 4.2, 1, 0.30, 0.10, 23u },
			// Bastion — 3 Anvil heavy single turrets (vertical -Y flank wall; base +Z along -Y, barrels neutral -Y toward Aurora)
			{ true, FVector(-390.0, -155.1, 3.0) * 100.0, FVector(0.0, -1.0, 0.0), FVector(0.0, -1.0, 0.0), FVector(0.0, 0.0, 1.0), 6.2, 2.1, 0, 0.35, 0.0, 37u },
			{ true, FVector(-335.0, -154.3, 3.0) * 100.0, FVector(0.0, -1.0, 0.0), FVector(0.0, -1.0, 0.0), FVector(0.0, 0.0, 1.0), 6.2, 2.1, 1, 0.35, 0.0, 37u },
			{ true, FVector(-280.0, -153.4, 3.0) * 100.0, FVector(0.0, -1.0, 0.0), FVector(0.0, -1.0, 0.0), FVector(0.0, 0.0, 1.0), 6.2, 2.1, 2, 0.35, 0.0, 37u },
		};
		return Specs;
	}

	void InitCarrierBatteries(TArray<FCarrierTurretState>& OutTurrets)
	{
		OutTurrets.Reset();
		for (const FCarrierTurretMountSpec& Spec : GetCarrierTurretMountSpecs())
		{
			FCarrierTurretState State;
			State.Spec = Spec;
			State.BarrelCount = GetClassParams(Spec.bBastion).BarrelCount;
			OutTurrets.Add(State);
		}
	}

	void ResetCarrierBatteries(TArray<FCarrierTurretState>& Turrets)
	{
		for (FCarrierTurretState& Turret : Turrets)
		{
			Turret.YawDeg = 0.0;
			Turret.PitchDeg = 0.0;
			Turret.ActiveCycle = -1;
			Turret.BarrelsFiredMask = 0;
			Turret.BarrelRecoilAgeSec[0] = -1.0f;
			Turret.BarrelRecoilAgeSec[1] = -1.0f;
			Turret.BarrelHeat[0] = 0.0f;
			Turret.BarrelHeat[1] = 0.0f;
			Turret.LastSimSec = -1.0;
			SyncTurretComponents(Turret);
		}
	}

	void SpawnCarrierBatteryVisuals(
		AActor* AuroraActor,
		AActor* BastionActor,
		const USpaceArenaVisualAssets* Assets,
		TArray<FCarrierTurretState>& Turrets
	)
	{
		if (!Assets || !Assets->CubeMesh || !Assets->CylinderMesh)
		{
			return;
		}
		const FTurretPalette AuroraPal = CreateTurretPalette(AuroraActor, Assets, false);
		const FTurretPalette BastionPal = CreateTurretPalette(BastionActor, Assets, true);
		const FRotator CylAlongX = FRotationMatrix::MakeFromZ(FVector::ForwardVector).Rotator();
		const FLinearColor HeatedBoreBase = HexColor(0x1C, 0x1E, 0x22);
		const FLinearColor HeatedBoreEmissive = HexColor(0xFF, 0x52, 0x16);

		for (FCarrierTurretState& Turret : Turrets)
		{
			AActor* Owner = Turret.Spec.bBastion ? BastionActor : AuroraActor;
			if (!Owner || !Owner->GetRootComponent())
			{
				continue;
			}
			const FTurretPalette& Pal = Turret.Spec.bBastion ? BastionPal : AuroraPal;
			const FTurretClassParams& P = GetClassParams(Turret.Spec.bBastion);
			USceneComponent* Root = Owner->GetRootComponent();

			const FQuat BaseQuat = MakeBaseLocalQuat(Turret.Spec);
			USceneComponent* Base = AddSceneNode(Owner, Root, Turret.Spec.MountPosLocalCm, BaseQuat.Rotator());
			Turret.BaseComp = Base;

			if (!Turret.Spec.bBastion)
			{
				// Kestrel (Aurora) barbette collar, slew ring, and 4 bolt lugs
				AddTurretPart(Owner, Base, Assets->CylinderMesh, Pal.Dark, FVector(0.0, 0.0, 1.3), FVector(18.0, 18.0, 2.6));
				AddTurretPart(Owner, Base, Assets->CylinderMesh, Pal.Machined, FVector(0.0, 0.0, 2.8), FVector(15.8, 15.8, 0.8));
				for (double Sx : { -5.6, 5.6 })
				{
					for (double Sy : { -5.6, 5.6 })
					{
						AddTurretPart(Owner, Base, Assets->CubeMesh, Pal.Steel, FVector(Sx, Sy, 2.4), FVector(2.2, 1.6, 1.2));
					}
				}
			}
			else
			{
				// Anvil (Bastion) wall barbette collar (+Z along outward -Y hull normal), slew ring, and 6 bolt lugs
				AddTurretPart(Owner, Base, Assets->CylinderMesh, Pal.Dark, FVector(0.0, 0.0, 1.7), FVector(24.0, 24.0, 3.4));
				AddTurretPart(Owner, Base, Assets->CylinderMesh, Pal.Machined, FVector(0.0, 0.0, 3.5), FVector(20.6, 20.6, 1.0));
				for (int32 LugIdx = 0; LugIdx < 6; ++LugIdx)
				{
					const double Ang = static_cast<double>(LugIdx) * (PI / 3.0);
					AddTurretPart(
						Owner, Base, Assets->CubeMesh, Pal.Steel,
						FVector(FMath::Cos(Ang) * 10.6, FMath::Sin(Ang) * 10.6, 3.0),
						FVector(2.6, 2.0, 1.6),
						FRotator(0.0, FMath::RadiansToDegrees(Ang), 0.0)
					);
				}
			}

			// Neutral turret frame keeps +X aimed toward the enemy flank and +Z dorsal up
			const FQuat FrameRelQuat = BaseQuat.Inverse() * MakeTurretNeutralLocalQuat(Turret.Spec);
			USceneComponent* TurretFrame = AddSceneNode(Owner, Base, FVector(0.0, 0.0, P.PivotOffsetZCm), FrameRelQuat.Rotator());
			USceneComponent* YawPivot = AddSceneNode(Owner, TurretFrame, FVector::ZeroVector);
			Turret.YawPivot = YawPivot;

			if (!Turret.Spec.bBastion)
			{
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Armor, FVector(-0.8, 0.0, 2.8), FVector(12.5, 12.0, 5.2));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Armor, FVector(5.4, 0.0, 3.0), FVector(5.2, 11.4, 1.2), FRotator(-24.0, 0.0, 0.0));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Dark, FVector(-7.8, 0.0, 2.4), FVector(4.8, 9.6, 3.8));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(-0.8, -6.3, 2.6), FVector(10.0, 1.0, 3.8));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(-0.8, 6.3, 2.6), FVector(10.0, 1.0, 3.8));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(5.6, -4.8, 3.2), FVector(3.4, 0.8, 3.2));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(5.6, 4.8, 3.2), FVector(3.4, 0.8, 3.2));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Dark, FVector(-1.6, 0.0, 6.0), FVector(3.2, 3.6, 1.4));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Accent, FVector(0.1, 0.0, 6.0), FVector(0.4, 2.6, 0.5));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Accent, FVector(-0.6, -6.85, 3.8), FVector(6.0, 0.25, 0.5));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Accent, FVector(-0.6, 6.85, 3.8), FVector(6.0, 0.25, 0.5));
			}
			else
			{
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Armor, FVector(-1.2, 0.0, 3.6), FVector(17.5, 15.0, 7.6));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Armor, FVector(7.4, 0.0, 3.8), FVector(6.8, 14.0, 1.6), FRotator(-24.0, 0.0, 0.0));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Dark, FVector(-11.0, 0.0, 3.2), FVector(6.8, 12.4, 5.8));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(-1.2, -7.8, 3.4), FVector(14.5, 1.4, 5.4));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(-1.2, 7.8, 3.4), FVector(14.5, 1.4, 5.4));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(8.2, -4.8, 4.0), FVector(4.8, 1.3, 4.6));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Steel, FVector(8.2, 4.8, 4.0), FVector(4.8, 1.3, 4.6));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Dark, FVector(-2.0, 0.0, 8.2), FVector(4.4, 5.0, 1.9));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Accent, FVector(0.3, 0.0, 8.2), FVector(0.5, 3.6, 0.7));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Accent, FVector(-1.0, -8.55, 5.2), FVector(8.8, 0.35, 0.7));
				AddTurretPart(Owner, YawPivot, Assets->CubeMesh, Pal.Accent, FVector(-1.0, 8.55, 5.2), FVector(8.8, 0.35, 0.7));
			}

			USceneComponent* PitchPivot = AddSceneNode(Owner, YawPivot, P.PitchPivotLocalCm);
			Turret.PitchPivot = PitchPivot;

			if (!Turret.Spec.bBastion)
			{
				AddTurretPart(Owner, PitchPivot, Assets->CubeMesh, Pal.Steel, FVector::ZeroVector, FVector(3.2, 8.8, 3.2));
			}
			else
			{
				AddTurretPart(Owner, PitchPivot, Assets->CubeMesh, Pal.Steel, FVector::ZeroVector, FVector(4.6, 8.6, 4.6));
			}

			for (int32 Barrel = 0; Barrel < Turret.BarrelCount; ++Barrel)
			{
				USceneComponent* Sled = AddSceneNode(Owner, PitchPivot, FVector(0.0, P.BarrelOffsetYCm[Barrel], 0.0));
				Turret.RecoilSled[Barrel] = Sled;

				UMaterialInstanceDynamic* BoreMat = Assets->CreateTurretPbrMaterial(
					Owner, HeatedBoreBase, 0.80f, 0.45f, HeatedBoreEmissive, 0.0f
				);
				Turret.BoreMat[Barrel] = BoreMat;

				if (!Turret.Spec.bBastion)
				{
					AddTurretPart(Owner, Sled, Assets->CubeMesh, Pal.Dark, FVector(-0.8, 0.0, 0.0), FVector(4.0, 2.2, 2.4));
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Steel, FVector(6.5, 0.0, 0.0), FVector(1.65, 1.65, 12.0), CylAlongX);
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Machined, FVector(16.5, 0.0, 0.0), FVector(1.10, 1.10, 11.0), CylAlongX);
					for (double RibX : { 3.2, 6.8, 10.4 })
					{
						AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Dark, FVector(RibX, 0.0, 0.0), FVector(1.95, 1.95, 0.45), CylAlongX);
					}
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Dark, FVector(22.2, 0.0, 0.0), FVector(1.85, 1.85, 2.4), CylAlongX);
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, BoreMat, FVector(22.8, 0.0, 0.0), FVector(0.82, 0.82, 1.6), CylAlongX);
				}
				else
				{
					AddTurretPart(Owner, Sled, Assets->CubeMesh, Pal.Dark, FVector(-1.2, 0.0, 0.0), FVector(6.0, 4.2, 4.0));
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Steel, FVector(7.8, 0.0, 0.0), FVector(3.4, 3.4, 13.5), CylAlongX);
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Machined, FVector(19.0, 0.0, 0.0), FVector(2.2, 2.2, 12.5), CylAlongX);
					for (double RibX : { 4.2, 8.4, 12.6 })
					{
						AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Dark, FVector(RibX, 0.0, 0.0), FVector(4.0, 4.0, 0.7), CylAlongX);
					}
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, Pal.Dark, FVector(25.6, 0.0, 0.0), FVector(3.9, 3.9, 3.6), CylAlongX);
					AddTurretPart(Owner, Sled, Assets->CylinderMesh, BoreMat, FVector(26.4, 0.0, 0.0), FVector(1.75, 1.75, 2.4), CylAlongX);
				}

				Turret.MuzzleSocket[Barrel] = AddSceneNode(Owner, Sled, FVector(P.MuzzleXCm, 0.0, 0.0));
			}

			SyncTurretComponents(Turret);
		}
	}

	FTransform ComputeTurretMuzzleWorldTransform(
		const FCarrierTurretState& Turret,
		const FTransform& CarrierXf,
		int32 BarrelIndex
	)
	{
		const FTurretClassParams& P = GetClassParams(Turret.Spec.bBastion);
		const int32 ClampedBarrel = FMath::Clamp(BarrelIndex, 0, FMath::Max(0, Turret.BarrelCount - 1));
		const float RecoilCm = EvalRecoilOffsetCm(Turret.BarrelRecoilAgeSec[ClampedBarrel], P);

		const FTransform FrameWorldXf = MakeTurretFrameLocalXf(Turret.Spec) * CarrierXf;
		const FTransform YawWorldXf = FTransform(FRotator(0.0, Turret.YawDeg, 0.0)) * FrameWorldXf;
		const FTransform PitchWorldXf = FTransform(FRotator(Turret.PitchDeg, 0.0, 0.0), P.PitchPivotLocalCm) * YawWorldXf;
		const FTransform MuzzleLocalXf(FVector(P.MuzzleXCm + RecoilCm, P.BarrelOffsetYCm[ClampedBarrel], 0.0));
		return MuzzleLocalXf * PitchWorldXf;
	}

	void StepCarrierBatteries(
		TArray<FCarrierTurretState>& Turrets,
		const FTransform& AuroraXf,
		const FTransform& BastionXf,
		double SimNowSec,
		const FCrossfireGate& Gate,
		FFlankTargetFn FlankTargetFn,
		TArray<FCarrierShot>& OutShots
	)
	{
		OutShots.Reset();
		if (Turrets.IsEmpty())
		{
			return;
		}

		// Rewind detection: match reset or server restart resets turret state cleanly
		if (Turrets[0].LastSimSec >= 0.0 && SimNowSec < Turrets[0].LastSimSec)
		{
			ResetCarrierBatteries(Turrets);
			for (FCarrierTurretState& Turret : Turrets)
			{
				Turret.LastSimSec = SimNowSec;
			}
			return;
		}

		// Clamp catch-up dt after hitches so batteries slew smoothly and never dump a burst
		constexpr double MaxCatchupDtSec = 0.1;
		const double Dt = (Turrets[0].LastSimSec < 0.0)
			? 0.0
			: FMath::Clamp(SimNowSec - Turrets[0].LastSimSec, 0.0, MaxCatchupDtSec);

		for (FCarrierTurretState& Turret : Turrets)
		{
			Turret.LastSimSec = SimNowSec;
			const FTurretClassParams& P = GetClassParams(Turret.Spec.bBastion);

			for (int32 Barrel = 0; Barrel < Turret.BarrelCount; ++Barrel)
			{
				if (Turret.BarrelRecoilAgeSec[Barrel] >= 0.0f)
				{
					Turret.BarrelRecoilAgeSec[Barrel] += static_cast<float>(Dt);
					if (Turret.BarrelRecoilAgeSec[Barrel] >= P.RecoilBackSec + P.RecoilReturnSec)
					{
						Turret.BarrelRecoilAgeSec[Barrel] = -1.0f;
					}
				}
				if (Turret.BarrelHeat[Barrel] > 0.0f && P.BoreCoolSec > 0.0f)
				{
					Turret.BarrelHeat[Barrel] = FMath::Max(0.0f, Turret.BarrelHeat[Barrel] - static_cast<float>(Dt) / P.BoreCoolSec);
				}
			}

			if (Gate.bRoundFrozen || Gate.bMatchOver)
			{
				SyncTurretComponents(Turret);
				continue;
			}

			const int32 ShooterTeam = Turret.Spec.bBastion ? 2 : 1;
			const int32 TargetTeam = Turret.Spec.bBastion ? 1 : 2;
			if (!Gate.bCoreAlive[ShooterTeam])
			{
				SyncTurretComponents(Turret);
				continue;
			}

			const int32 Cycle = FMath::FloorToInt((SimNowSec - Turret.Spec.Phase) / Turret.Spec.Period);
			if (Cycle < 0)
			{
				SyncTurretComponents(Turret);
				continue;
			}

			const FTransform& OwnXf = Turret.Spec.bBastion ? BastionXf : AuroraXf;
			const FTransform& EnemyXf = Turret.Spec.bBastion ? AuroraXf : BastionXf;

			// One aim point per cycle + group, pulled in to +/-120 cm on shields so hits sit on the shell
			if (Cycle != Turret.ActiveCycle)
			{
				const bool bTargetIsBastion = !Turret.Spec.bBastion;
				const uint32 AimSeed = static_cast<uint32>(Cycle) * 199u
					+ static_cast<uint32>(Turret.Spec.GroupIndex) * 53u
					+ Turret.Spec.Salt;
				FVector TargetLocal = FlankTargetFn(bTargetIsBastion, AimSeed);
				const bool bShieldHit = Gate.bShieldsUp[TargetTeam];
				if (bShieldHit)
				{
					TargetLocal.Y += bTargetIsBastion ? -120.0 : 120.0;
				}
				Turret.ActiveCycle = Cycle;
				Turret.BarrelsFiredMask = 0;
				Turret.TargetWorldCm = EnemyXf.TransformPosition(TargetLocal);
				Turret.TargetNormalWorld = EnemyXf.TransformVectorNoScale(
					bTargetIsBastion ? FVector(0.0, -1.0, 0.0) : FVector(0.0, 1.0, 0.0)
				).GetSafeNormal();
				Turret.bTargetShieldHit = bShieldHit;
			}

			// Compute desired yaw/pitch in turret neutral frame from the pitch pivot toward the aim point
			const FTransform FrameWorldXf = MakeTurretFrameLocalXf(Turret.Spec) * OwnXf;
			const FVector PivotWorldCm = FrameWorldXf.TransformPosition(FVector(0.0, 0.0, P.PitchPivotLocalCm.Z));
			const FVector ToTargetWorld = (Turret.TargetWorldCm - PivotWorldCm).GetSafeNormal();
			const FVector ToTargetLocal = FrameWorldXf.InverseTransformVectorNoScale(ToTargetWorld).GetSafeNormal();

			const double DesiredYawDeg = FMath::RadiansToDegrees(FMath::Atan2(ToTargetLocal.Y, ToTargetLocal.X));
			const double Horiz = FMath::Sqrt(ToTargetLocal.X * ToTargetLocal.X + ToTargetLocal.Y * ToTargetLocal.Y);
			const double DesiredPitchDeg = FMath::Clamp(
				FMath::RadiansToDegrees(FMath::Atan2(ToTargetLocal.Z, Horiz)),
				P.MinPitchDeg,
				P.MaxPitchDeg
			);

			Turret.YawDeg = StepAngleToward(Turret.YawDeg, DesiredYawDeg, P.YawSpeedDegPerSec * Dt);
			Turret.PitchDeg = StepAngleToward(Turret.PitchDeg, DesiredPitchDeg, P.PitchSpeedDegPerSec * Dt);

			// Alignment gate: fire only when barrel direction is within 0.5 deg of target
			const FVector CurrentDirLocal = FRotator(Turret.PitchDeg, Turret.YawDeg, 0.0).RotateVector(FVector::ForwardVector);
			const double ErrDeg = FMath::RadiansToDegrees(
				FMath::Acos(FMath::Clamp(FVector::DotProduct(CurrentDirLocal, ToTargetLocal), -1.0, 1.0))
			);

			const double CycleStart = Turret.Spec.Phase + static_cast<double>(Cycle) * Turret.Spec.Period;
			const double GroupFireSec = CycleStart + static_cast<double>(Turret.Spec.GroupIndex) * Turret.Spec.GroupStagger;

			if (ErrDeg <= 0.5 && SimNowSec >= GroupFireSec)
			{
				for (int32 Barrel = 0; Barrel < Turret.BarrelCount; ++Barrel)
				{
					const uint8 Bit = static_cast<uint8>(1u << Barrel);
					if ((Turret.BarrelsFiredMask & Bit) != 0)
					{
						continue;
					}
					const double BarrelFireSec = GroupFireSec + static_cast<double>(Barrel) * Turret.Spec.BarrelStagger;
					if (SimNowSec < BarrelFireSec)
					{
						continue;
					}
					Turret.BarrelsFiredMask |= Bit;

					const uint32 ShotSeed = static_cast<uint32>(Cycle) * 199u
						+ static_cast<uint32>(Turret.Spec.GroupIndex) * 53u
						+ static_cast<uint32>(Barrel) * 17u
						+ Turret.Spec.Salt;

					if (Gate.TurretTotal[ShooterTeam] > 0)
					{
						const int32 Alive = FMath::Clamp(Gate.TurretAlive[ShooterTeam], 0, Gate.TurretTotal[ShooterTeam]);
						if (Alive == 0)
						{
							continue;
						}
						if (Alive < Gate.TurretTotal[ShooterTeam])
						{
							const float Roll = BatteryHashUnit(ShotSeed ^ 0x41c64e6du);
							const float KeepFrac = static_cast<float>(Alive) / static_cast<float>(Gate.TurretTotal[ShooterTeam]);
							if (Roll >= KeepFrac)
							{
								continue;
							}
						}
					}

					// Trigger recoil and bore heat right on fire
					Turret.BarrelRecoilAgeSec[Barrel] = 0.0f;
					Turret.BarrelHeat[Barrel] = 1.0f;

					const FTransform MuzzleXf = Turret.MuzzleSocket[Barrel].IsValid()
						? Turret.MuzzleSocket[Barrel]->GetComponentTransform()
						: ComputeTurretMuzzleWorldTransform(Turret, OwnXf, Barrel);
					const FVector MuzzlePos = MuzzleXf.GetLocation();
					const FVector ToTargetFromMuzzle = Turret.TargetWorldCm - MuzzlePos;
					const double DistCm = FMath::Max(1000.0, ToTargetFromMuzzle.Size());
					// Dispersion <= 0.3 deg applied after alignment from the real muzzle
					const FVector DispersedDir = ApplyDispersion(ToTargetFromMuzzle / DistCm, ShotSeed, 0.3);

					FCarrierShot Shot;
					Shot.FireSec = SimNowSec;
					Shot.Start = MuzzlePos;
					Shot.End = MuzzlePos + DispersedDir * DistCm;
					Shot.TargetNormal = Turret.TargetNormalWorld;
					Shot.FlightSec = FMath::Clamp(static_cast<float>(DistCm / P.TracerSpeedCmPerSec), 1.4f, 4.0f);
					Shot.Color = P.TracerColor;
					Shot.TracerLengthCm = P.TracerLengthCm;
					Shot.TracerWidthCm = P.TracerWidthCm;
					Shot.FlashLengthCm = P.FlashLengthCm;
					Shot.FlashRadiusCm = P.FlashRadiusCm;
					Shot.FlashDurationSec = P.FlashDurationSec;
					Shot.ImpactScale = P.ImpactScale;
					Shot.ImpactSeed = ShotSeed;
					Shot.bBastion = Turret.Spec.bBastion;
					Shot.bShieldHit = Turret.bTargetShieldHit;
					Shot.MuzzleSocket = Turret.MuzzleSocket[Barrel];
					OutShots.Add(Shot);
				}
			}

			SyncTurretComponents(Turret);
		}
	}
}
