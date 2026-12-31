#pragma once

#include "CoreMinimal.h"
#include "PopgunTypes.generated.h"

UENUM(BlueprintType)
enum class EPopgunBotDifficulty : uint8
{
	Easy = 0,
	Medium = 1,
	Hard = 2
};

UENUM(BlueprintType)
enum class EPopgunMobaUnitKind : uint8
{
	Hero = 0,
	Minion = 1,
	Tower = 2,
	Core = 3
};

USTRUCT(BlueprintType)
struct POPGUNSDK_API FPopgunEntity
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int64 Id = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	FVector PositionCm = FVector::ZeroVector;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	FVector RawServerPositionM = FVector::ZeroVector;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	FRotator Rotation = FRotator::ZeroRotator;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	float Hp = 0.0f;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	float Shield = 0.0f;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int64 Owner = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int32 Team = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	bool bAlive = false;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	bool bIsOwn = false;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	bool bIsBot = false;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int32 ShotSeq = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int32 Weapon = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int32 Character = 0;

	UPROPERTY(BlueprintReadOnly, Category = "PopGun")
	uint8 Aux = 0;
};

USTRUCT(BlueprintType)
struct POPGUNSDK_API FPopgunNetStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	double RttMs = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	double PacketLoss = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	double RxKbps = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	double TxKbps = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	double SnapshotHz = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	double InputHz = 0.0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int64 SnapshotTick = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int32 ServerTickHz = 0;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	bool bConnected = false;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	bool bConnecting = false;
};

USTRUCT(BlueprintType)
struct POPGUNSDK_API FPopgunObstacle
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	FVector PositionCm = FVector::ZeroVector;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	float RadiusCm = 0.0f;

	UPROPERTY(BlueprintReadWrite, Category = "PopGun")
	int32 Kind = 0;
};

USTRUCT(BlueprintType)
struct POPGUNSDK_API FPopgunMobaHud
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Gold = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Xp = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Level = 1;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float MaxHp = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float MaxMana = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 AttackDamage = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float MoveSpeed = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float CooldownQ = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float CooldownW = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float CooldownE = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float CooldownR = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	TArray<int32> Items;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 StatusFlags = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float RespawnTimerSecs = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 LocalTeam = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Team1Kills = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Team2Kills = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Team1CoreHpPct = 100;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 Team2CoreHpPct = 100;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 WaveNumber = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float WaveTimerSecs = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 WinnerTeam = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	float RematchTimerSecs = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Popgun|MOBA")
	int32 MatchEpoch = 0;
};
