#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "MobaArenaCli.h"
#include "PopgunTypes.h"
#include "MobaArenaGameMode.generated.h"

class AMobaArenaMapActor;
class AMobaUnitActor;
class SMobaArenaMenu;
class SWidget;
class UMaterialInterface;
class UPopgunClientComponent;
class UStaticMesh;

UCLASS()
class MOBAARENA_API AMobaArenaGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	AMobaArenaGameMode();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	UPopgunClientComponent* GetPopgunClient() const { return PopgunClient; }
	const TArray<FPopgunEntity>& GetLatestEntities() const { return LatestEntities; }
	const TArray<FVector>& GetFriendlyVisionSources() const { return FriendlyVisionSources; }
	float GetMatchElapsedSeconds() const { return MatchElapsedSeconds; }
	bool GetMobaHudData(FPopgunMobaHud& OutHud) const;
	bool GetLocalHeroPositionCm(FVector& OutPosCm) const;
	bool IsEntityVisibleInFog(int64 EntityId) const;

	void OpenMenu();
	void CloseMenu();
	void ToggleMenu();
	bool IsMenuOpen() const { return bMenuOpen; }
	bool IsConnectedToMatch() const;
	bool IsConnectingToServer() const;
	TSharedPtr<SWidget> GetMenuWidget() const;
	uint64 GetLastEscapeHandledFrame() const { return LastEscapeHandledFrame; }
	void HandleMenuEscape();
	void CancelConnection();
	void QuitToDesktop();

	void ConnectToServer(const FString& ServerAddress, const FString& PlayerName, int32 BotCount);
	void DisconnectFromServer();

	void SpawnMoveClickVfx(const FVector& TargetWorldCm);
	void SpawnAttackMoveVfx(const FVector& TargetWorldCm);
	void SpawnAbilityCastVfx(int32 AbilitySlot, const FVector& TargetWorldCm);

private:
	void SetFormattedConnectionError(const FString& Endpoint, const FString& RawStatus);
	void WipeUnitActors();
	void ReconcileEntities(float DeltaSeconds);
	void ComputeFogOfWar(const TArray<FPopgunEntity>& Entities, int32 LocalTeam);
	void UpdateTowerAggroBeams(const TArray<FPopgunEntity>& Entities, float DeltaSeconds);
	void TickScreenshotCapture(float DeltaSeconds);

	UPROPERTY()
	TObjectPtr<UPopgunClientComponent> PopgunClient;

	UPROPERTY()
	TObjectPtr<AMobaArenaMapActor> MapActor;

	UPROPERTY()
	TMap<int64, TObjectPtr<AMobaUnitActor>> UnitActors;

	// Cooker-rooted shared assets so UAT always cooks them via GlobalDefaultGameMode
	UPROPERTY()
	TObjectPtr<UStaticMesh> CookedPlaneMesh;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> CookedTranslucentMaterial;

	TArray<FPopgunEntity> LatestEntities;
	TArray<FVector> FriendlyVisionSources; // X=SimX, Y=SimZ, Z=RadiusM
	TSet<int64> VisibleEntityIds;
	FPopgunMobaHud LatestHud;
	bool bHasLatestHud = false;

	FMobaArenaLaunchConfig LaunchConfig;
	int32 LastMatchEpoch = -1;
	float MatchElapsedSeconds = 0.0f;
	bool bWasConnected = false;
	bool bBotsConfiguredForSession = false;
	int32 DesiredBotCount = 5;
	float TowerBeamCooldown = 0.0f;

	TSharedPtr<SMobaArenaMenu> MenuWidget;
	TSharedPtr<SWidget> MenuViewportContainer;
	bool bMenuOpen = false;
	bool bPendingConnect = false;
	double ConnectStartedAtSeconds = 0.0;
	FString ConnectionErrorTitle;
	FString ConnectionErrorDetail;
	uint64 LastEscapeHandledFrame = 0;

	// Automated screenshot verification state
	bool bScreenshotPending = false;
	bool bScreenshotRequested = false;
	float ScreenshotCountdown = 0.0f;
	float PostScreenshotExitCountdown = 0.0f;
};
