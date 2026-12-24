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
