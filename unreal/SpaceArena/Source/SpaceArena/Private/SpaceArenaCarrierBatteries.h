#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"

class AActor;
class UMaterialInstanceDynamic;
class USceneComponent;
class UStaticMeshComponent;
class USpaceArenaVisualAssets;

namespace SpaceArenaCarriers
{
	struct FCrossfireGate
	{
		bool bRoundFrozen = false;
		bool bMatchOver = false;
		bool bCoreAlive[3] = { true, true, true };
		bool bShieldsUp[3] = { true, true, true };
		int32 TurretAlive[3] = { 0, 0, 0 };
		int32 TurretTotal[3] = { 0, 0, 0 };
	};

	struct FCarrierShot
	{
		double FireSec = 0.0;
		float FlightSec = 2.5f;
		FVector Start = FVector::ZeroVector;
		FVector End = FVector::ZeroVector;
		FVector TargetNormal = FVector::UpVector;
		FLinearColor Color = FLinearColor::White;
		float TracerLengthCm = 6000.0f;
		float TracerWidthCm = 320.0f;
		float FlashLengthCm = 700.0f;
		float FlashRadiusCm = 300.0f;
		float FlashDurationSec = 0.09f;
		float ImpactScale = 1.0f;
		uint32 ImpactSeed = 0;
		bool bBastion = false;
		bool bShieldHit = true;
		TWeakObjectPtr<USceneComponent> MuzzleSocket;
	};

	struct FCarrierTurretMountSpec
	{
		bool bBastion = false;
		// Carrier-local UE cm; cross-referenced with CARRIER_BATTERY_STRIP_BOXES in scripts/prepare_space_arena_assets.py
		FVector MountPosLocalCm = FVector::ZeroVector;
		FVector MountNormalLocal = FVector::UpVector;
		FVector TurretForwardLocal = FVector::ForwardVector;
		FVector TurretUpLocal = FVector::UpVector;
		double Period = 7.6;
		double Phase = 0.4;
		int32 GroupIndex = 0;
		double GroupStagger = 0.30;
		double BarrelStagger = 0.10;
		uint32 Salt = 11u;
	};

	struct FCarrierTurretState
	{
		FCarrierTurretMountSpec Spec;
		int32 BarrelCount = 2;

		// Live kinematic and firing state driven by SimNowSec
		double YawDeg = 0.0;
		double PitchDeg = 0.0;
		int32 ActiveCycle = -1;
		uint8 BarrelsFiredMask = 0;
		FVector TargetWorldCm = FVector::ZeroVector;
		FVector TargetNormalWorld = FVector::UpVector;
		bool bTargetShieldHit = true;
		float BarrelRecoilAgeSec[2] = { -1.0f, -1.0f };
		float BarrelHeat[2] = { 0.0f, 0.0f };
		double LastSimSec = -1.0;

		// Optional UE components (null in headless unit tests)
		TWeakObjectPtr<USceneComponent> BaseComp;
		TWeakObjectPtr<USceneComponent> YawPivot;
		TWeakObjectPtr<USceneComponent> PitchPivot;
		TWeakObjectPtr<USceneComponent> RecoilSled[2];
		TWeakObjectPtr<USceneComponent> MuzzleSocket[2];
		TWeakObjectPtr<UMaterialInstanceDynamic> BoreMat[2];
	};

	// Deterministic carrier flank target point (Aurora +Y, Bastion -Y) in carrier-local UE cm
	using FFlankTargetFn = TFunctionRef<FVector(bool /*bTargetIsBastion*/, uint32 /*Seed*/)>;

	const TArray<FCarrierTurretMountSpec>& GetCarrierTurretMountSpecs();

	void InitCarrierBatteries(TArray<FCarrierTurretState>& OutTurrets);
	void ResetCarrierBatteries(TArray<FCarrierTurretState>& Turrets);

	// Spawns procedural Kestrel (Aurora) and Anvil (Bastion) turret meshes attached to each carrier actor
	void SpawnCarrierBatteryVisuals(
		AActor* AuroraActor,
		AActor* BastionActor,
		const USpaceArenaVisualAssets* Assets,
		TArray<FCarrierTurretState>& Turrets
	);

	// Advances slew, recoil, bore cooling, and alignment-gated firing for all carrier batteries
	void StepCarrierBatteries(
		TArray<FCarrierTurretState>& Turrets,
		const FTransform& AuroraXf,
		const FTransform& BastionXf,
		double SimNowSec,
		const FCrossfireGate& Gate,
		FFlankTargetFn FlankTargetFn,
		TArray<FCarrierShot>& OutShots
	);

	// Helper for deterministic tests: returns current analytic muzzle transform in world space
	FTransform ComputeTurretMuzzleWorldTransform(
		const FCarrierTurretState& Turret,
		const FTransform& CarrierXf,
		int32 BarrelIndex
	);
}
