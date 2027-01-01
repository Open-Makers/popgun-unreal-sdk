#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "PopgunTypes.h"
#include "PopgunClientComponent.generated.h"

struct PopgunClient;
class IHttpRequest;

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FPopgunConnectionEvent);

UCLASS(ClassGroup = (Networking), meta = (BlueprintSpawnableComponent))
class POPGUNSDK_API UPopgunClientComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UPopgunClientComponent();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PopGun")
	FString ServerAddress = TEXT("127.0.0.1:7777");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PopGun")
	FString RulesName = TEXT("space");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PopGun")
	FString PlayerName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PopGun")
	bool bAutoConnect = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PopGun", meta = (ClampMin = "1", ClampMax = "65535"))
	int32 MaxEntities = 1024;

	UPROPERTY(BlueprintAssignable, Category = "PopGun")
	FPopgunConnectionEvent OnConnected;

	UPROPERTY(BlueprintAssignable, Category = "PopGun")
	FPopgunConnectionEvent OnDisconnected;

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	bool Connect(const FString& Address);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	bool ConnectConfigured();

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void Disconnect();

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	bool SetRules(const FString& InRulesName);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	bool SetPlayerDisplayName(const FString& InPlayerName);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetSpaceMoveWorld(FVector WorldMoveDirection);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetRawMoveOverride3D(float MoveX, float MoveY, float MoveZ);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void ClearMoveInput();

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetAimInput(FVector2D Aim);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void ClearAimInput();

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetFireInput(bool bPressed);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetBoostInput(bool bPressed);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetDriftInput(bool bPressed);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetMissileInput(bool bPressed);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void SetFpsInput(
		float MoveForward,
		float MoveRight,
		FRotator ViewRotation,
		bool bFire,
		bool bJump,
		bool bSprint,
		int32 Weapon = 0,
		int32 Character = 0
	);

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void ClearFpsInput();

	UFUNCTION(BlueprintCallable, Category = "PopGun|Space")
	void SetSpaceShieldCommand(uint8 Cmd);

	UFUNCTION(BlueprintCallable, Category = "PopGun|Space")
	void SetSpaceRoll(float RollRad);

	UFUNCTION(BlueprintCallable, Category = "PopGun|Space")
	void SetSpaceMissileTarget(int32 OwnerId);

	UFUNCTION(BlueprintCallable, Category = "PopGun|Space")
	void SetSpaceNose(FVector2D Oct);

	UFUNCTION(BlueprintCallable, Category = "Popgun|MOBA")
	bool SendMobaMoveTo(FVector TargetWorldCm);

	UFUNCTION(BlueprintCallable, Category = "Popgun|MOBA")
	bool SendMobaCastAbility(int32 AbilitySlot, FVector TargetWorldCm);

	UFUNCTION(BlueprintCallable, Category = "Popgun|MOBA")
	bool SendMobaBuyItem(int32 ItemId);

	UFUNCTION(BlueprintCallable, Category = "Popgun|MOBA")
	bool GetMobaHud(FPopgunMobaHud& OutHud) const;

	UFUNCTION(BlueprintPure, Category = "Popgun|MOBA")
	static EPopgunMobaUnitKind UnpackMobaUnitKind(int32 CharacterByte)
	{
		return static_cast<EPopgunMobaUnitKind>(CharacterByte & 0x03);
	}

	UFUNCTION(BlueprintPure, Category = "Popgun|MOBA")
	static int32 UnpackMobaUnitLevel(int32 CharacterByte)
	{
		return (CharacterByte >> 2) & 0x3F;
	}

	UFUNCTION(BlueprintCallable, Category = "PopGun")
	void ConfigureBots(int32 Count, EPopgunBotDifficulty Difficulty);

	UFUNCTION(BlueprintPure, Category = "PopGun")
	int32 GetBotCount() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	bool IsConnected() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	bool IsConnecting() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	int64 GetLocalPlayerId() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	int64 GetSnapshotTick() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	FString GetStatusText() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	FString GetMapName() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	int64 GetMapHash() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	int32 GetMapEpoch() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	bool IsMapReady() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	FString GetMapStatusText() const;

	bool HasMapFailed() const { return MapLoadState == EMapLoadState::Failed; }
	PopgunClient* GetNativeClient() const { return Client; }

	UFUNCTION(BlueprintPure, Category = "PopGun")
	TArray<FPopgunEntity> GetEntities() const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	bool TryGetLocalEntity(FPopgunEntity& OutEntity) const;

	UFUNCTION(BlueprintPure, Category = "PopGun")
	FPopgunNetStats GetNetStats() const;

	// Native FFI config & Space ammo accessors (0 = ok, 1 = not ready yet, 2 = missing key, 3 = wrong type, 4 = bad arg).
	uint8 GetConfigF64(const ANSICHAR* DottedKey, double& OutValue) const;
	uint8 GetSpaceAmmo(uint8& OutMissiles, uint8& OutTorpedoes) const;

protected:
	virtual void BeginPlay() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	enum class EMapLoadState : uint8
	{
		Idle,
		Downloading,
		Ready,
		Failed,
	};

	void RefreshSnapshotCache();
	void PollMapFile();
	void StartMapDownload(const FString& Url, const FString& Sha256, uint32 AnnouncedSize);
	void ResetMapState();

	PopgunClient* Client = nullptr;
	bool bWasConnected = false;
	TArray<FPopgunEntity> CachedEntities;
	FPopgunNetStats CachedNetStats;

	EMapLoadState MapLoadState = EMapLoadState::Idle;
	FString MapStatusText;
	FString ActiveMapUrl;
	FString ActiveMapSha256;
	uint32 ActiveMapSize = 0;
	int64 LastMapHash = 0;
	int32 LastMapEpoch = 0;
	uint64 MapRequestGeneration = 0;
	TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> PendingMapRequest;
};
