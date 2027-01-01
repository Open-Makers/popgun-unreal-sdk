#include "SpaceArenaServerRules.h"

#include "PopgunClientComponent.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace
{
	constexpr double MetersToCm = 100.0;
	constexpr double RadToDeg = 180.0 / PI;

	FSpaceServerRules GActiveServerRules;

	using FConfigReaderFn = TFunctionRef<uint8(const ANSICHAR*, double&)>;

	void FailRules(FSpaceServerRules& Rules, const FString& Reason)
	{
		Rules.bReady = false;
		Rules.bHasError = true;
		Rules.ErrorText = Reason;
		UE_LOG(LogTemp, Error, TEXT("SpaceArena: %s"), *Reason);
	}

	bool ReadRequiredF64(
		FConfigReaderFn Reader,
		const ANSICHAR* Key,
		double& OutValue,
		FString& OutError,
		bool bRequirePositive = true
	)
	{
		double Val = 0.0;
		const uint8 Status = Reader(Key, Val);
		if (Status != 0u)
		{
			OutError = FString::Printf(TEXT("Server rules key '%hs' failed (code %u)"), Key, static_cast<uint32>(Status));
			return false;
		}
		if (!FMath::IsFinite(Val) || (bRequirePositive && Val <= 0.0))
		{
			OutError = FString::Printf(TEXT("Server rules key '%hs' has invalid value %.4f"), Key, Val);
			return false;
		}
		OutValue = Val;
		return true;
	}

	bool LoadAllKeys(FConfigReaderFn Reader, FSpaceServerRules& OutRules, FString& OutError)
	{
		double BoostMultiplier = 0.0;
		double LaserRangeM = 0.0;
		double MaxHull = 0.0;
		double MaxShield = 0.0;
		double MaxSpeedMps = 0.0;
		double MissileCooldown = 0.0;
		double MissileLockRangeM = 0.0;
		double MissileSpeedMps = 0.0;
		double MissileTtl = 0.0;
		double RespawnSecs = 0.0;

		double MatchSecs = 0.0;
		double MissileAmmo = 0.0;
		double ResupplyRangeM = 0.0;
		double RoundResetSecs = 0.0;

		double FlakRangeM = 0.0;
		double FlakSlewRadS = 0.0;

		double TorpedoCooldown = 0.0;
		double TorpedoHitRadiusM = 0.0;
		double TorpedoHp = 0.0;
		double TorpedoLockCos = 0.0;
		double TorpedoLockRangeM = 0.0;
		double TorpedoMaxAmmo = 0.0;

		double ShieldGenHp = 0.0;
		double ShieldGenHitRadiusM = 0.0;
		double TurretHp = 0.0;
		double TurretHitRadiusM = 0.0;
		double EngineHp = 0.0;
		double EngineHitRadiusM = 0.0;
		double CoreHp = 0.0;
		double CoreHitRadiusM = 0.0;

		if (!ReadRequiredF64(Reader, "boost_multiplier", BoostMultiplier, OutError)
			|| !ReadRequiredF64(Reader, "laser_range", LaserRangeM, OutError)
			|| !ReadRequiredF64(Reader, "max_hull", MaxHull, OutError)
			|| !ReadRequiredF64(Reader, "max_shield", MaxShield, OutError)
			|| !ReadRequiredF64(Reader, "max_speed", MaxSpeedMps, OutError)
			|| !ReadRequiredF64(Reader, "missile_cooldown", MissileCooldown, OutError)
			|| !ReadRequiredF64(Reader, "missile_lock_range", MissileLockRangeM, OutError)
			|| !ReadRequiredF64(Reader, "missile_speed", MissileSpeedMps, OutError)
			|| !ReadRequiredF64(Reader, "missile_ttl", MissileTtl, OutError)
			|| !ReadRequiredF64(Reader, "respawn_secs", RespawnSecs, OutError, /*bRequirePositive=*/false)
			|| !ReadRequiredF64(Reader, "assault.match_secs", MatchSecs, OutError)
			|| !ReadRequiredF64(Reader, "assault.missile_ammo", MissileAmmo, OutError, /*bRequirePositive=*/false)
			|| !ReadRequiredF64(Reader, "assault.resupply_range", ResupplyRangeM, OutError, /*bRequirePositive=*/false)
			|| !ReadRequiredF64(Reader, "assault.round_reset_secs", RoundResetSecs, OutError, /*bRequirePositive=*/false)
			|| !ReadRequiredF64(Reader, "assault.flak.range", FlakRangeM, OutError)
			|| !ReadRequiredF64(Reader, "assault.flak.slew_rad_s", FlakSlewRadS, OutError)
			|| !ReadRequiredF64(Reader, "assault.torpedo.cooldown", TorpedoCooldown, OutError)
			|| !ReadRequiredF64(Reader, "assault.torpedo.hit_radius", TorpedoHitRadiusM, OutError)
			|| !ReadRequiredF64(Reader, "assault.torpedo.hp", TorpedoHp, OutError)
			|| !ReadRequiredF64(Reader, "assault.torpedo.lock_cos", TorpedoLockCos, OutError, /*bRequirePositive=*/false)
			|| !ReadRequiredF64(Reader, "assault.torpedo.lock_range", TorpedoLockRangeM, OutError)
			|| !ReadRequiredF64(Reader, "assault.torpedo.max_ammo", TorpedoMaxAmmo, OutError, /*bRequirePositive=*/false)
			|| !ReadRequiredF64(Reader, "assault.subsystems.shield_gen.hp", ShieldGenHp, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.shield_gen.hit_radius", ShieldGenHitRadiusM, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.turret.hp", TurretHp, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.turret.hit_radius", TurretHitRadiusM, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.engine.hp", EngineHp, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.engine.hit_radius", EngineHitRadiusM, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.core.hp", CoreHp, OutError)
			|| !ReadRequiredF64(Reader, "assault.subsystems.core.hit_radius", CoreHitRadiusM, OutError))
		{
			return false;
		}

		if (TorpedoLockCos < -1.0 || TorpedoLockCos > 1.0)
		{
			OutError = FString::Printf(TEXT("Server rules key 'assault.torpedo.lock_cos' out of range %.4f"), TorpedoLockCos);
			return false;
		}

		OutRules.BoostMultiplier = static_cast<float>(BoostMultiplier);
		OutRules.LaserRangeCm = static_cast<float>(LaserRangeM * MetersToCm);
		OutRules.MaxHull = static_cast<float>(MaxHull);
		OutRules.MaxShield = static_cast<float>(MaxShield);
		OutRules.MaxSpeedMps = static_cast<float>(MaxSpeedMps);
		OutRules.MaxSpeedCm = static_cast<float>(MaxSpeedMps * MetersToCm);
		OutRules.MissileCooldownSec = static_cast<float>(MissileCooldown);
		OutRules.MissileLockRangeCm = static_cast<float>(MissileLockRangeM * MetersToCm);
		OutRules.MissileSpeedCm = static_cast<float>(MissileSpeedMps * MetersToCm);
		OutRules.MissileLifetimeSec = static_cast<float>(MissileTtl);
		OutRules.RespawnSecs = static_cast<float>(RespawnSecs);

		OutRules.MatchSecs = static_cast<float>(MatchSecs);
		OutRules.MaxMissiles = FMath::RoundToInt(MissileAmmo);
		OutRules.ResupplyRangeCm = static_cast<float>(ResupplyRangeM * MetersToCm);
		OutRules.RoundResetSecs = static_cast<float>(RoundResetSecs);

		OutRules.FlakRangeCm = static_cast<float>(FlakRangeM * MetersToCm);
		OutRules.TurretSlewDegPerSec = static_cast<float>(FlakSlewRadS * RadToDeg);

		OutRules.TorpedoCooldownSec = static_cast<float>(TorpedoCooldown);
		OutRules.TorpedoHitRadiusCm = static_cast<float>(TorpedoHitRadiusM * MetersToCm);
		OutRules.TorpedoMaxHp = static_cast<float>(TorpedoHp);
		OutRules.TorpedoLockCos = static_cast<float>(TorpedoLockCos);
		OutRules.TorpedoLockRangeCm = static_cast<float>(TorpedoLockRangeM * MetersToCm);
		OutRules.MaxTorpedoes = FMath::RoundToInt(TorpedoMaxAmmo);

		OutRules.ShieldGenMaxHp = static_cast<float>(ShieldGenHp);
		OutRules.ShieldGenHitRadiusCm = static_cast<float>(ShieldGenHitRadiusM * MetersToCm);
		OutRules.TurretMaxHp = static_cast<float>(TurretHp);
		OutRules.TurretHitRadiusCm = static_cast<float>(TurretHitRadiusM * MetersToCm);
		OutRules.EngineMaxHp = static_cast<float>(EngineHp);
		OutRules.EngineHitRadiusCm = static_cast<float>(EngineHitRadiusM * MetersToCm);
		OutRules.CoreMaxHp = static_cast<float>(CoreHp);
		OutRules.CoreHitRadiusCm = static_cast<float>(CoreHitRadiusM * MetersToCm);

		OutRules.bReady = true;
		OutRules.bHasError = false;
		OutRules.ErrorText.Empty();
		return true;
	}

	void StepPoll(FSpaceServerRules& Rules, FConfigReaderFn Reader, float DeltaSeconds, bool bConnected)
	{
		if (!bConnected || Rules.bReady || Rules.bHasError)
		{
			return;
		}

		double Probe = 0.0;
		const uint8 ProbeStatus = Reader("max_speed", Probe);
		if (ProbeStatus == 1u)
		{
			const float SafeDt = (FMath::IsFinite(DeltaSeconds) && DeltaSeconds > 0.0f) ? DeltaSeconds : 0.0f;
			Rules.WaitElapsedSec += SafeDt;
			if (Rules.WaitElapsedSec >= FSpaceServerRules::ConfigTimeoutSec)
			{
				FailRules(Rules, TEXT("Server rules not received"));
			}
			return;
		}

		if (ProbeStatus != 0u)
		{
			FailRules(Rules, FString::Printf(TEXT("Server rules key 'max_speed' failed (code %u)"), static_cast<uint32>(ProbeStatus)));
			return;
		}

		FSpaceServerRules Parsed;
		Parsed.WaitElapsedSec = Rules.WaitElapsedSec;
		FString Error;
		if (!LoadAllKeys(Reader, Parsed, Error))
		{
			FailRules(Rules, Error);
			return;
		}

		Rules = Parsed;
		UE_LOG(
			LogTemp,
			Log,
			TEXT("SpaceArena: loaded server rules (max_speed=%.1fm/s, match_secs=%.0fs, missiles=%d, torpedoes=%d)"),
			Rules.MaxSpeedMps,
			Rules.MatchSecs,
			Rules.MaxMissiles,
			Rules.MaxTorpedoes
		);
	}
}

namespace SpaceArenaServerRules
{
	const FSpaceServerRules& Get()
	{
		return GActiveServerRules;
	}

	void Reset()
	{
		GActiveServerRules = FSpaceServerRules{};
	}

	void PollFromClient(const UPopgunClientComponent* Client, float DeltaSeconds, bool bConnected)
	{
		if (!Client || !bConnected)
		{
			return;
		}
		StepPoll(
			GActiveServerRules,
			[Client](const ANSICHAR* Key, double& OutVal) -> uint8
			{
				return Client->GetConfigF64(Key, OutVal);
			},
			DeltaSeconds,
			bConnected
		);
	}

#if WITH_DEV_AUTOMATION_TESTS
	FSpaceServerRules MakeTestCarriersRules()
	{
		FSpaceServerRules R;
		R.bReady = true;
		R.BoostMultiplier = 205.0f / 130.0f;
		R.LaserRangeCm = 80000.0f;
		R.MaxHull = 100.0f;
		R.MaxShield = 100.0f;
		R.MaxSpeedMps = 130.0f;
		R.MaxSpeedCm = 13000.0f;
		R.MissileCooldownSec = 1.5f;
		R.MissileLockRangeCm = 70000.0f;
		R.MissileSpeedCm = 32000.0f;
		R.MissileLifetimeSec = 6.0f;
		R.RespawnSecs = 4.0f;

		R.MatchSecs = 540.0f;
		R.MaxMissiles = 8;
		R.ResupplyRangeCm = 18000.0f;
		R.RoundResetSecs = 8.0f;

		R.FlakRangeCm = 96000.0f;
		R.TurretSlewDegPerSec = static_cast<float>(1.8 * RadToDeg);

		R.TorpedoCooldownSec = 4.0f;
		R.TorpedoHitRadiusCm = 800.0f;
		R.TorpedoMaxHp = 30.0f;
		R.TorpedoLockCos = 0.8f;
		R.TorpedoLockRangeCm = 90000.0f;
		R.MaxTorpedoes = 6;

		R.ShieldGenMaxHp = 600.0f;
		R.ShieldGenHitRadiusCm = 3500.0f;
		R.TurretMaxHp = 350.0f;
		R.TurretHitRadiusCm = 2800.0f;
		R.EngineMaxHp = 500.0f;
		R.EngineHitRadiusCm = 3200.0f;
		R.CoreMaxHp = 2800.0f;
		R.CoreHitRadiusCm = 4500.0f;
		return R;
	}

	FScopedTestOverride::FScopedTestOverride(const FSpaceServerRules& Override)
		: Previous(GActiveServerRules)
	{
		GActiveServerRules = Override;
	}

	FScopedTestOverride::~FScopedTestOverride()
	{
		GActiveServerRules = Previous;
	}
#endif
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpaceArenaServerRulesTest,
	"SpaceArena.ServerRules.MissingKeyAndTimeout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
)

bool FSpaceArenaServerRulesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;

	// 1. Timeout after 5s when config has not arrived (status 1)
	{
		AddExpectedError(TEXT("Server rules not received"), EAutomationExpectedErrorFlags::Contains, 1);
		FSpaceServerRules Rules;
		auto PendingReader = [](const ANSICHAR*, double&) -> uint8 { return 1u; };
		StepPoll(Rules, PendingReader, 4.9f, true);
		TestFalse(TEXT("Not ready before timeout"), Rules.bReady);
		TestFalse(TEXT("No error before 5s"), Rules.bHasError);
		StepPoll(Rules, PendingReader, 0.2f, true);
		TestFalse(TEXT("Still not ready on timeout"), Rules.bReady);
		TestTrue(TEXT("Error flagged after 5s"), Rules.bHasError);
		TestTrue(TEXT("Error text populated"), !Rules.ErrorText.IsEmpty());
	}

	// 2. Missing required key produces error and never falls back to defaults
	{
		AddExpectedError(TEXT("Server rules key 'assault.torpedo.max_ammo' failed"), EAutomationExpectedErrorFlags::Contains, 1);
		FSpaceServerRules Rules;
		auto MissingKeyReader = [](const ANSICHAR* Key, double& OutVal) -> uint8
		{
			if (FCStringAnsi::Strcmp(Key, "assault.torpedo.max_ammo") == 0)
			{
				return 2u;
			}
			OutVal = 1.0;
			return 0u;
		};
		StepPoll(Rules, MissingKeyReader, 0.016f, true);
		TestFalse(TEXT("Not ready when a required key is missing"), Rules.bReady);
		TestTrue(TEXT("Missing key sets error"), Rules.bHasError);
		TestEqual(TEXT("No fallback value written on error"), Rules.MaxTorpedoes, 0);
	}

	// 3. Zero-allowed keys load cleanly without clamping ammo to 1
	{
		FSpaceServerRules Rules;
		auto ZeroAllowedReader = [](const ANSICHAR* Key, double& OutVal) -> uint8
		{
			const bool bZeroAllowed =
				FCStringAnsi::Strcmp(Key, "respawn_secs") == 0 ||
				FCStringAnsi::Strcmp(Key, "assault.missile_ammo") == 0 ||
				FCStringAnsi::Strcmp(Key, "assault.resupply_range") == 0 ||
				FCStringAnsi::Strcmp(Key, "assault.round_reset_secs") == 0 ||
				FCStringAnsi::Strcmp(Key, "assault.torpedo.max_ammo") == 0;
			OutVal = bZeroAllowed ? 0.0 : 1.0;
			return 0u;
		};
		StepPoll(Rules, ZeroAllowedReader, 0.016f, true);
		TestTrue(TEXT("Zero-allowed keys load cleanly"), Rules.bReady);
		TestFalse(TEXT("Zero-allowed keys set no error"), Rules.bHasError);
		TestEqual(TEXT("Zero missile ammo preserved"), Rules.MaxMissiles, 0);
		TestEqual(TEXT("Zero torpedo ammo preserved"), Rules.MaxTorpedoes, 0);
	}

	return true;
}
#endif
