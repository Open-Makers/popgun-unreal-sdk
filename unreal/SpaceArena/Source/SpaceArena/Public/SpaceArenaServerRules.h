#pragma once

#include "CoreMinimal.h"

class UPopgunClientComponent;

// Server-authoritative gameplay rules populated once per connection from Control::GameConfig.
// Missing or invalid keys set bHasError without falling back to hardcoded constants.
struct SPACEARENA_API FSpaceServerRules
{
	bool bReady = false;
	bool bHasError = false;
	FString ErrorText;
	float WaitElapsedSec = 0.0f;

	// Core space flight, weapons, vitals (lengths/speeds converted m -> UE cm)
	float BoostMultiplier = 0.0f;
	float LaserRangeCm = 0.0f;
	float MaxHull = 0.0f;
	float MaxShield = 0.0f;
	float MaxSpeedMps = 0.0f;
	float MaxSpeedCm = 0.0f;
	float MissileCooldownSec = 0.0f;
	float MissileLockRangeCm = 0.0f;
	float MissileSpeedCm = 0.0f;
	float MissileLifetimeSec = 0.0f;
	float RespawnSecs = 0.0f;

	// Carrier Assault rules
	float MatchSecs = 0.0f;
	int32 MaxMissiles = 0;
	float ResupplyRangeCm = 0.0f;
	float RoundResetSecs = 0.0f;

	// Flak turrets
	float FlakRangeCm = 0.0f;
	float TurretSlewDegPerSec = 0.0f;

	// Torpedoes
	float TorpedoCooldownSec = 0.0f;
	float TorpedoHitRadiusCm = 0.0f;
	float TorpedoMaxHp = 0.0f;
	float TorpedoLockCos = 0.0f;
	float TorpedoLockRangeCm = 0.0f;
	int32 MaxTorpedoes = 0;

	// Carrier subsystems
	float ShieldGenMaxHp = 0.0f;
	float ShieldGenHitRadiusCm = 0.0f;
	float TurretMaxHp = 0.0f;
	float TurretHitRadiusCm = 0.0f;
	float EngineMaxHp = 0.0f;
	float EngineHitRadiusCm = 0.0f;
	float CoreMaxHp = 0.0f;
	float CoreHitRadiusCm = 0.0f;

	static constexpr float ConfigTimeoutSec = 5.0f;
};

namespace SpaceArenaServerRules
{
	SPACEARENA_API const FSpaceServerRules& Get();
	SPACEARENA_API void Reset();
	SPACEARENA_API void PollFromClient(const UPopgunClientComponent* Client, float DeltaSeconds, bool bConnected);

#if WITH_DEV_AUTOMATION_TESTS
	SPACEARENA_API FSpaceServerRules MakeTestCarriersRules();

	struct SPACEARENA_API FScopedTestOverride
	{
		FSpaceServerRules Previous;
		explicit FScopedTestOverride(const FSpaceServerRules& Override);
		~FScopedTestOverride();
	};
#endif
}
