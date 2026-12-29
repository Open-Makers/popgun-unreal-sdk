#include "MobaArenaGameMode.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformMisc.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "MobaArenaHud.h"
#include "MobaArenaMapActor.h"
#include "MobaArenaMenu.h"
#include "MobaArenaModule.h"
#include "MobaArenaPawn.h"
#include "MobaArenaVisuals.h"
#include "PopgunClientComponent.h"
#include "UObject/ConstructorHelpers.h"
#include "UnrealClient.h"
#include "Widgets/SWeakWidget.h"

namespace
{
	constexpr int32 MobaFlagTowerAggro = 8;

	float GetVisionRadiusMeters(EPopgunMobaUnitKind Kind)
	{
		switch (Kind)
		{
		case EPopgunMobaUnitKind::Hero:   return 18.0f;
		case EPopgunMobaUnitKind::Tower:  return 16.0f;
		case EPopgunMobaUnitKind::Minion: return 10.0f;
		case EPopgunMobaUnitKind::Core:   return 18.0f;
		default:                          return 10.0f;
		}
	}

	FLinearColor GetAbilityColor(int32 Slot)
	{
		switch (Slot)
		{
		case 0: return FLinearColor(0.24f, 0.85f, 1.0f);
		case 1: return FLinearColor(0.96f, 0.78f, 0.22f);
		case 2: return FLinearColor(0.68f, 0.36f, 1.0f);
		case 3: return FLinearColor(1.0f,  0.34f, 0.18f);
		default: return FLinearColor::White;
		}
	}

	float GetAbilityRadiusCm(int32 Slot)
	{
		switch (Slot)
		{
		case 0: return 350.0f;
		case 1: return 500.0f;
		case 2: return 160.0f;
		case 3: return 650.0f;
		default: return 220.0f;
		}
	}
}

AMobaArenaGameMode::AMobaArenaGameMode()
{
	PrimaryActorTick.bCanEverTick = true;

	DefaultPawnClass = AMobaArenaPawn::StaticClass();
	HUDClass = AMobaArenaHud::StaticClass();

	PopgunClient = CreateDefaultSubobject<UPopgunClientComponent>(TEXT("PopgunClient"));
	PopgunClient->RulesName = TEXT("moba");
	PopgunClient->bAutoConnect = false;

	static ConstructorHelpers::FObjectFinder<UStaticMesh> PlaneFinder(TEXT("/Engine/BasicShapes/Plane.Plane"));
	if (PlaneFinder.Succeeded())
	{
		CookedPlaneMesh = PlaneFinder.Object;
	}

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> TranslucentFinder(
		TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));
	if (TranslucentFinder.Succeeded())
	{
		CookedTranslucentMaterial = TranslucentFinder.Object;
	}
}

void AMobaArenaGameMode::BeginPlay()
{
	Super::BeginPlay();

	LaunchConfig = ParseMobaArenaCommandLine(FCommandLine::Get());
	DesiredBotCount = LaunchConfig.InitialBots;

	if (UWorld* World = GetWorld())
	{
		FActorSpawnParameters SpawnParams;
		SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		MapActor = World->SpawnActor<AMobaArenaMapActor>(AMobaArenaMapActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
	}

	if (!LaunchConfig.ScreenshotPath.IsEmpty())
	{
		bScreenshotPending = true;
		ScreenshotCountdown = LaunchConfig.ScreenshotDelaySec;
	}

	if (LaunchConfig.bAutoConnect)
	{
		ConnectToServer(LaunchConfig.ServerAddress, LaunchConfig.PlayerName, LaunchConfig.InitialBots);
	}
	else
	{
		OpenMenu();
	}
}

void AMobaArenaGameMode::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	CloseMenu();
	WipeUnitActors();
	Super::EndPlay(EndPlayReason);
}

bool AMobaArenaGameMode::IsConnectedToMatch() const
{
	return PopgunClient && PopgunClient->IsConnected();
}

bool AMobaArenaGameMode::IsConnectingToServer() const
{
	return bPendingConnect || (PopgunClient && PopgunClient->IsConnecting());
}

TSharedPtr<SWidget> AMobaArenaGameMode::GetMenuWidget() const
{
	return MenuWidget;
}

void AMobaArenaGameMode::SetFormattedConnectionError(const FString& Endpoint, const FString& RawStatus)
{
	if (RawStatus.StartsWith(TEXT("rejected: RulesMismatch")))
	{
		ConnectionErrorTitle = TEXT("Server Mode Mismatch (Not MOBA)");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Server %s rejected the connection because it is running a different PopGun game mode, not 'moba'. Switch the server's mode to MOBA or connect to a MOBA endpoint."),
			*Endpoint);
	}
	else if (RawStatus.StartsWith(TEXT("rejected: CoreVersionMismatch")))
	{
		ConnectionErrorTitle = TEXT("Protocol Version Mismatch");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Server %s uses an incompatible PopGun protocol version. Update the client or server so versions match."),
			*Endpoint);
	}
	else if (RawStatus.StartsWith(TEXT("rejected: ServerFull")))
	{
		ConnectionErrorTitle = TEXT("Server Full");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Server %s has no free player slots available right now."),
			*Endpoint);
	}
	else if (RawStatus.StartsWith(TEXT("rejected: Unauthorized")) || RawStatus.StartsWith(TEXT("rejected: SessionExpired")))
	{
		ConnectionErrorTitle = TEXT("Authorization Rejected");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Server %s rejected the session (%s). Request a fresh join ticket or check server auth settings."),
			*Endpoint,
			*RawStatus);
	}
	else if (RawStatus.StartsWith(TEXT("rejected:")))
	{
		ConnectionErrorTitle = TEXT("Connection Rejected");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Server %s rejected the handshake (%s)."),
			*Endpoint,
			*RawStatus);
	}
	else if (RawStatus == TEXT("connection timed out"))
	{
		ConnectionErrorTitle = TEXT("Connection Timed Out");
		ConnectionErrorDetail = FString::Printf(
			TEXT("No response from %s. Verify the host:port and ensure a PopGun MOBA server is running and reachable."),
			*Endpoint);
	}
	else if (RawStatus.StartsWith(TEXT("net error:")) || RawStatus.StartsWith(TEXT("error:")))
	{
		ConnectionErrorTitle = TEXT("Network Error");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Could not connect to %s (%s)."),
			*Endpoint,
			*RawStatus);
	}
	else
	{
		ConnectionErrorTitle = TEXT("Connection Failed");
		ConnectionErrorDetail = FString::Printf(
			TEXT("Could not establish a MOBA session with %s (%s)."),
			*Endpoint,
			RawStatus.IsEmpty() ? TEXT("no response") : *RawStatus);
	}
}

void AMobaArenaGameMode::OpenMenu()
{
	if (bMenuOpen || !GEngine || !GEngine->GameViewport)
	{
		return;
	}

	const TWeakObjectPtr<const AMobaArenaGameMode> WeakThis(this);
	SAssignNew(MenuWidget, SMobaArenaMenu)
		.InitialServerAddress(LaunchConfig.ServerAddress)
		.InitialPlayerName(LaunchConfig.PlayerName)
		.InitialBotCount(DesiredBotCount)
		.IsConnected_Lambda([WeakThis]() -> bool
		{
			return WeakThis.IsValid() && WeakThis->IsConnectedToMatch();
		})
		.IsConnecting_Lambda([WeakThis]() -> bool
		{
			return WeakThis.IsValid() && WeakThis->IsConnectingToServer();
		})
		.StatusText_Lambda([WeakThis]() -> FString
		{
			if (!WeakThis.IsValid())
			{
				return TEXT("Ready to connect");
			}
			if (WeakThis->IsConnectingToServer())
			{
				return FString::Printf(
					TEXT("Connecting to %s... (%.0fs)"),
					*WeakThis->LaunchConfig.ServerAddress,
					FMath::Max(0.0, FPlatformTime::Seconds() - WeakThis->ConnectStartedAtSeconds));
			}
			if (WeakThis->IsConnectedToMatch())
			{
				const long long PlayerId = static_cast<long long>(
					WeakThis->PopgunClient ? WeakThis->PopgunClient->GetLocalPlayerId() : 0);
				return FString::Printf(
					TEXT("Connected to %s  \u00B7  Player #%lld"),
					*WeakThis->LaunchConfig.ServerAddress,
					PlayerId);
			}
			if (!WeakThis->ConnectionErrorTitle.IsEmpty())
			{
				return TEXT("Connection failed — check endpoint or server mode");
			}
			return TEXT("Ready to connect");
		})
		.ErrorTitle_Lambda([WeakThis]() -> FString
		{
			return WeakThis.IsValid() ? WeakThis->ConnectionErrorTitle : FString();
		})
		.ErrorDetail_Lambda([WeakThis]() -> FString
		{
			return WeakThis.IsValid() ? WeakThis->ConnectionErrorDetail : FString();
		})
		.OnConnect_UObject(this, &AMobaArenaGameMode::ConnectToServer)
		.OnCancelConnect_UObject(this, &AMobaArenaGameMode::CancelConnection)
		.OnEscape_UObject(this, &AMobaArenaGameMode::HandleMenuEscape)
		.OnResume_UObject(this, &AMobaArenaGameMode::CloseMenu)
		.OnDisconnect_UObject(this, &AMobaArenaGameMode::DisconnectFromServer)
		.OnQuit_UObject(this, &AMobaArenaGameMode::QuitToDesktop);

	MenuViewportContainer = SNew(SWeakWidget).PossiblyNullContent(MenuWidget.ToSharedRef());
	GEngine->GameViewport->AddViewportWidgetContent(MenuViewportContainer.ToSharedRef(), 100);
	bMenuOpen = true;

	if (FSlateApplication::IsInitialized() && MenuWidget.IsValid())
	{
		FSlateApplication::Get().SetKeyboardFocus(MenuWidget, EFocusCause::SetDirectly);
	}
}

void AMobaArenaGameMode::CloseMenu()
{
	if (!bMenuOpen)
	{
		return;
	}

	if (GEngine && GEngine->GameViewport && MenuViewportContainer.IsValid())
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(MenuViewportContainer.ToSharedRef());
	}
	MenuViewportContainer.Reset();
	MenuWidget.Reset();
	bMenuOpen = false;

	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().SetAllUserFocusToGameViewport();
	}
}

void AMobaArenaGameMode::ToggleMenu()
{
	if (bMenuOpen)
	{
		if (IsConnectedToMatch())
		{
			CloseMenu();
		}
	}
	else
	{
		OpenMenu();
	}
}

void AMobaArenaGameMode::HandleMenuEscape()
{
	LastEscapeHandledFrame = GFrameCounter;
	if (IsConnectingToServer())
	{
		CancelConnection();
	}
	else if (bMenuOpen)
	{
		if (IsConnectedToMatch())
		{
			CloseMenu();
		}
	}
	else
	{
		OpenMenu();
	}
}

void AMobaArenaGameMode::CancelConnection()
{
	bPendingConnect = false;
	if (PopgunClient)
	{
		PopgunClient->Disconnect();
	}
	ConnectionErrorTitle.Empty();
	ConnectionErrorDetail.Empty();
	if (!bMenuOpen)
	{
		OpenMenu();
	}
}

void AMobaArenaGameMode::QuitToDesktop()
{
	bPendingConnect = false;
	bWasConnected = false;
	if (PopgunClient)
	{
		PopgunClient->Disconnect();
	}
	CloseMenu();

	if (GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->SetMouseLockMode(EMouseLockMode::DoNotLock);
		GEngine->GameViewport->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
	}
	if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
	{
		PC->bShowMouseCursor = true;
	}

	FPlatformMisc::RequestExit(false, TEXT("MobaArena.QuitToDesktop"));
}

void AMobaArenaGameMode::ConnectToServer(const FString& ServerAddress, const FString& PlayerName, int32 BotCount)
{
	if (!PopgunClient)
	{
		return;
	}

	const FString TrimmedAddress = ServerAddress.TrimStartAndEnd();
	FString TrimmedName = PlayerName.TrimStartAndEnd();
	if (TrimmedName.IsEmpty())
	{
		TrimmedName = TEXT("Archmage");
	}

	auto IsValidEndpoint = [](const FString& Addr) -> bool
	{
		int32 ColonIndex = INDEX_NONE;
		if (Addr.IsEmpty() || !Addr.FindLastChar(TEXT(':'), ColonIndex))
		{
			return false;
		}
		const FString Host = Addr.Left(ColonIndex).TrimStartAndEnd();
		const FString PortStr = Addr.Mid(ColonIndex + 1).TrimStartAndEnd();
		if (Host.IsEmpty() || PortStr.IsEmpty() || PortStr.Len() > 5)
		{
			return false;
		}
		for (const TCHAR Ch : PortStr)
		{
			if (!FChar::IsDigit(Ch))
			{
				return false;
			}
		}
		const int32 Port = FCString::Atoi(*PortStr);
		return Port >= 1 && Port <= 65535;
	};

	if (!IsValidEndpoint(TrimmedAddress))
	{
		bPendingConnect = false;
		ConnectionErrorTitle = TEXT("Invalid Server Endpoint");
		ConnectionErrorDetail = TEXT("Enter a valid host:port address (for example 127.0.0.1:7777).");
		if (!bMenuOpen)
		{
			OpenMenu();
		}
		return;
	}

	LaunchConfig.ServerAddress = TrimmedAddress;
	LaunchConfig.bHasServerAddressArg = true;
	LaunchConfig.PlayerName = TrimmedName;
	DesiredBotCount = FMath::Clamp(BotCount, 0, 9);
	LaunchConfig.InitialBots = DesiredBotCount;

	// Reset previous session tracking before reconnecting so an intentional reconnect
	// from an in-match menu never triggers a false "Connection Lost" error.
	bWasConnected = false;
	bBotsConfiguredForSession = false;
	LastMatchEpoch = -1;
	MatchElapsedSeconds = 0.0f;
	bHasLatestHud = false;
	LatestEntities.Reset();
	FriendlyVisionSources.Reset();
	VisibleEntityIds.Reset();
	WipeUnitActors();

	ConnectionErrorTitle.Empty();
	ConnectionErrorDetail.Empty();
	bPendingConnect = true;
	ConnectStartedAtSeconds = FPlatformTime::Seconds();

	PopgunClient->SetRules(TEXT("moba"));
	PopgunClient->SetPlayerDisplayName(LaunchConfig.PlayerName);

	const bool bStarted = PopgunClient->Connect(LaunchConfig.ServerAddress);
	if (!bStarted)
	{
		bPendingConnect = false;
		SetFormattedConnectionError(LaunchConfig.ServerAddress, PopgunClient->GetStatusText());
		if (!bMenuOpen)
		{
			OpenMenu();
		}
		return;
	}

	UE_LOG(LogMobaArena, Log, TEXT("Connecting to MOBA server %s as %s (bots=%d)"), *LaunchConfig.ServerAddress, *LaunchConfig.PlayerName, DesiredBotCount);
}

void AMobaArenaGameMode::DisconnectFromServer()
{
	bPendingConnect = false;
	bWasConnected = false;
	bBotsConfiguredForSession = false;
	LastMatchEpoch = -1;
	MatchElapsedSeconds = 0.0f;
	bHasLatestHud = false;
	ConnectionErrorTitle.Empty();
	ConnectionErrorDetail.Empty();

	if (PopgunClient)
	{
		PopgunClient->Disconnect();
	}
	WipeUnitActors();

	if (!bMenuOpen)
	{
		OpenMenu();
	}
}

void AMobaArenaGameMode::WipeUnitActors()
{
	for (auto& Pair : UnitActors)
	{
		if (AMobaUnitActor* Actor = Pair.Value.Get())
		{
			Actor->Destroy();
		}
	}
	UnitActors.Empty();
	LatestEntities.Empty();
	FriendlyVisionSources.Empty();
	VisibleEntityIds.Empty();
	if (MapActor)
	{
		const TArray<FMobaVisionCircle> EmptyCircles;
		MapActor->UpdateGroundFogOfWar(EmptyCircles, false);
	}
}

bool AMobaArenaGameMode::GetMobaHudData(FPopgunMobaHud& OutHud) const
{
	if (bHasLatestHud)
	{
		OutHud = LatestHud;
		return true;
	}
	return false;
}

bool AMobaArenaGameMode::GetLocalHeroPositionCm(FVector& OutPosCm) const
{
	for (const FPopgunEntity& E : LatestEntities)
	{
		if (E.bIsOwn)
		{
			OutPosCm = E.PositionCm;
			return true;
		}
	}
	return false;
}

bool AMobaArenaGameMode::IsEntityVisibleInFog(int64 EntityId) const
{
	return VisibleEntityIds.Contains(EntityId);
}

void AMobaArenaGameMode::SpawnMoveClickVfx(const FVector& TargetWorldCm)
{
	if (UWorld* World = GetWorld())
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		if (AMobaVfxActor* Vfx = World->SpawnActor<AMobaVfxActor>(AMobaVfxActor::StaticClass(), TargetWorldCm, FRotator::ZeroRotator, Params))
		{
			Vfx->InitClickRing(TargetWorldCm, FLinearColor(0.24f, 0.95f, 0.45f));
		}
	}
}

void AMobaArenaGameMode::SpawnAttackMoveVfx(const FVector& TargetWorldCm)
{
	if (UWorld* World = GetWorld())
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		if (AMobaVfxActor* Vfx = World->SpawnActor<AMobaVfxActor>(AMobaVfxActor::StaticClass(), TargetWorldCm, FRotator::ZeroRotator, Params))
		{
			Vfx->InitClickRing(TargetWorldCm, FLinearColor(1.0f, 0.26f, 0.18f));
		}
	}
}

void AMobaArenaGameMode::SpawnAbilityCastVfx(int32 AbilitySlot, const FVector& TargetWorldCm)
{
	if (UWorld* World = GetWorld())
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		if (AMobaVfxActor* Vfx = World->SpawnActor<AMobaVfxActor>(AMobaVfxActor::StaticClass(), TargetWorldCm, FRotator::ZeroRotator, Params))
		{
			Vfx->InitSpellBurst(TargetWorldCm, GetAbilityRadiusCm(AbilitySlot), GetAbilityColor(AbilitySlot), 0.55f);
		}
	}
}

void AMobaArenaGameMode::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!PopgunClient)
	{
		return;
	}

	const bool bConnected = PopgunClient->IsConnected();
	const bool bConnecting = PopgunClient->IsConnecting();

	if (bPendingConnect)
	{
		if (bConnected)
		{
			bPendingConnect = false;
			ConnectionErrorTitle.Empty();
			ConnectionErrorDetail.Empty();
			if (bMenuOpen)
			{
				CloseMenu();
			}
		}
		else if (!bConnecting)
		{
			bPendingConnect = false;
			SetFormattedConnectionError(LaunchConfig.ServerAddress, PopgunClient->GetStatusText());
			if (!bMenuOpen)
			{
				OpenMenu();
			}
		}
		else if ((FPlatformTime::Seconds() - ConnectStartedAtSeconds) >= 8.0)
		{
			bPendingConnect = false;
			PopgunClient->Disconnect();
			ConnectionErrorTitle = TEXT("Connection Timed Out");
			ConnectionErrorDetail = FString::Printf(
				TEXT("Could not reach %s within 8 seconds. Check the host:port and ensure a PopGun MOBA server is running."),
				*LaunchConfig.ServerAddress);
			if (!bMenuOpen)
			{
				OpenMenu();
			}
		}
	}

	if (bConnected && !bWasConnected)
	{
		bWasConnected = true;
		MatchElapsedSeconds = 0.0f;
		if (!bBotsConfiguredForSession)
		{
			PopgunClient->ConfigureBots(DesiredBotCount, EPopgunBotDifficulty::Medium);
			bBotsConfiguredForSession = true;
		}
	}
	else if (!bConnected && bWasConnected)
	{
		bWasConnected = false;
		bBotsConfiguredForSession = false;
		LastMatchEpoch = -1;
		MatchElapsedSeconds = 0.0f;
		bHasLatestHud = false;
		LatestEntities.Reset();
		FriendlyVisionSources.Reset();
		VisibleEntityIds.Reset();
		WipeUnitActors();
		ConnectionErrorTitle = TEXT("Connection Lost");
		const FString Raw = PopgunClient->GetStatusText();
		ConnectionErrorDetail = FString::Printf(
			TEXT("Disconnected from %s (%s)."),
			*LaunchConfig.ServerAddress,
			Raw.IsEmpty() ? TEXT("session closed") : *Raw);
		if (!bMenuOpen)
		{
			OpenMenu();
		}
	}

	if (bConnected)
	{
		bHasLatestHud = PopgunClient->GetMobaHud(LatestHud);
		if (bHasLatestHud && LastMatchEpoch >= 0 && LatestHud.MatchEpoch != LastMatchEpoch)
		{
			MatchElapsedSeconds = 0.0f;
			WipeUnitActors();
		}
		if (bHasLatestHud)
		{
			LastMatchEpoch = LatestHud.MatchEpoch;
		}
		if (!bHasLatestHud || LatestHud.WinnerTeam == 0)
		{
			MatchElapsedSeconds += DeltaSeconds;
		}
		ReconcileEntities(DeltaSeconds);
	}

	TickScreenshotCapture(DeltaSeconds);
}

void AMobaArenaGameMode::ReconcileEntities(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World || !PopgunClient)
	{
		return;
	}

	LatestEntities = PopgunClient->GetEntities();

	int32 LocalTeam = (bHasLatestHud && LatestHud.LocalTeam != 0) ? LatestHud.LocalTeam : 1;
	for (const FPopgunEntity& E : LatestEntities)
	{
		if (E.bIsOwn && E.Team != 0)
		{
			LocalTeam = E.Team;
			break;
		}
	}

	ComputeFogOfWar(LatestEntities, LocalTeam);

	TSet<int64> SeenIds;
	SeenIds.Reserve(LatestEntities.Num());

	for (const FPopgunEntity& E : LatestEntities)
	{
		SeenIds.Add(E.Id);
		const EPopgunMobaUnitKind Kind = UPopgunClientComponent::UnpackMobaUnitKind(E.Character);
		const bool bVisibleInFog = VisibleEntityIds.Contains(E.Id);
		const bool bIsStructure = (Kind == EPopgunMobaUnitKind::Tower || Kind == EPopgunMobaUnitKind::Core);

		AMobaUnitActor* Unit = nullptr;
		bool bNewActor = false;
		if (TObjectPtr<AMobaUnitActor>* Found = UnitActors.Find(E.Id))
		{
			Unit = Found->Get();
		}

		if (!Unit)
		{
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			Unit = World->SpawnActor<AMobaUnitActor>(AMobaUnitActor::StaticClass(), E.PositionCm, FRotator::ZeroRotator, Params);
			if (Unit)
			{
				Unit->Configure(static_cast<int32>(Kind), E.Team, E.bIsOwn);
				UnitActors.Add(E.Id, Unit);
				bNewActor = true;
			}
		}

		if (!Unit)
		{
			continue;
		}

		const uint32 PrevShotSeq = Unit->GetLastShotSeq();
		Unit->ApplySnapshot(E, E.PositionCm, bNewActor);

		// Fog-of-war visibility & structure dimming
		if (E.Team == LocalTeam)
		{
			Unit->SetActorHiddenInGame(false);
			Unit->SetFogDimmed(false);
		}
		else if (bIsStructure)
		{
			Unit->SetActorHiddenInGame(false);
			Unit->SetFogDimmed(!bVisibleInFog);
		}
		else
		{
			Unit->SetActorHiddenInGame(!bVisibleInFog);
			Unit->SetFogDimmed(false);
		}

		// Trigger pulse + spell burst VFX when ShotSeq advances on a visible unit
		const uint32 CurShotSeq = static_cast<uint32>(FMath::Max(0, E.ShotSeq));
		if (!bNewActor && CurShotSeq != PrevShotSeq && bVisibleInFog && E.bAlive)
		{
			const FLinearColor PulseCol = (E.Team == 1)
				? FLinearColor(0.28f, 0.88f, 1.0f)
				: FLinearColor(1.0f, 0.42f, 0.20f);
			Unit->TriggerActionPulse(PulseCol);

			if (Kind == EPopgunMobaUnitKind::Hero)
			{
				FActorSpawnParameters VfxParams;
				VfxParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
				if (AMobaVfxActor* Burst = World->SpawnActor<AMobaVfxActor>(AMobaVfxActor::StaticClass(), E.PositionCm, FRotator::ZeroRotator, VfxParams))
				{
					Burst->InitSpellBurst(E.PositionCm, 220.0f, PulseCol, 0.32f);
				}
			}
		}
	}

	// Remove actors no longer present in snapshot
	TArray<int64> StaleIds;
	for (const auto& Pair : UnitActors)
	{
		if (!SeenIds.Contains(Pair.Key))
		{
			StaleIds.Add(Pair.Key);
		}
	}
	for (int64 Id : StaleIds)
	{
		if (AMobaUnitActor* Actor = UnitActors[Id].Get())
		{
			Actor->Destroy();
		}
		UnitActors.Remove(Id);
	}

	UpdateTowerAggroBeams(LatestEntities, DeltaSeconds);
}

void AMobaArenaGameMode::ComputeFogOfWar(const TArray<FPopgunEntity>& Entities, int32 LocalTeam)
{
	VisibleEntityIds.Reset();
	FriendlyVisionSources.Reset();

	TArray<FMobaVisionCircle> MapVisionCircles;
	MapVisionCircles.Reserve(Entities.Num());
	FriendlyVisionSources.Reserve(Entities.Num());

	for (const FPopgunEntity& E : Entities)
	{
		if (E.bAlive && E.Hp > 0.0f && E.Team == LocalTeam)
		{
			const EPopgunMobaUnitKind Kind = UPopgunClientComponent::UnpackMobaUnitKind(E.Character);
			const float RadiusM = GetVisionRadiusMeters(Kind);
			const float SimX = static_cast<float>(E.RawServerPositionM.X);
			const float SimZ = static_cast<float>(E.RawServerPositionM.Z);
			FriendlyVisionSources.Add(FVector(SimX, SimZ, RadiusM));
			MapVisionCircles.Add({ SimX, SimZ, RadiusM });
		}
	}

	constexpr float EnemyVisibilitySlackM = 1.5f;
	for (const FPopgunEntity& E : Entities)
	{
		if (E.Team == LocalTeam)
		{
			VisibleEntityIds.Add(E.Id);
			continue;
		}

		for (const FMobaVisionCircle& C : MapVisionCircles)
		{
			const float Dx = static_cast<float>(E.RawServerPositionM.X) - C.SimX;
			const float Dz = static_cast<float>(E.RawServerPositionM.Z) - C.SimZ;
			const float EffectiveR = C.RadiusM + EnemyVisibilitySlackM;
			if (Dx * Dx + Dz * Dz <= EffectiveR * EffectiveR)
			{
				VisibleEntityIds.Add(E.Id);
				break;
			}
		}
	}

	if (MapActor)
	{
		const bool bMatchActive = PopgunClient && PopgunClient->IsConnected() && Entities.Num() > 0;
		MapActor->UpdateGroundFogOfWar(MapVisionCircles, bMatchActive);
	}
}

void AMobaArenaGameMode::UpdateTowerAggroBeams(const TArray<FPopgunEntity>& Entities, float DeltaSeconds)
{
	TowerBeamCooldown -= DeltaSeconds;
	if (TowerBeamCooldown > 0.0f)
	{
		return;
	}
	TowerBeamCooldown = 0.22f;

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	for (const FPopgunEntity& Target : Entities)
	{
		if (!Target.bAlive || (Target.Weapon & MobaFlagTowerAggro) == 0 || !VisibleEntityIds.Contains(Target.Id))
		{
			continue;
		}

		// Match authoritative tower attack range (12.0m + 0.6m hero radius = 1260cm, plus interpolation slack)
		const AMobaUnitActor* BestTower = nullptr;
		float BestDistSq = 1350.0f * 1350.0f;
		for (const FPopgunEntity& Cand : Entities)
		{
			if (!Cand.bAlive || Cand.Team == Target.Team)
			{
				continue;
			}
			if (UPopgunClientComponent::UnpackMobaUnitKind(Cand.Character) != EPopgunMobaUnitKind::Tower)
			{
				continue;
			}
			const float DistSq = FVector::DistSquared2D(Cand.PositionCm, Target.PositionCm);
			if (DistSq < BestDistSq)
			{
				if (const TObjectPtr<AMobaUnitActor>* Found = UnitActors.Find(Cand.Id))
				{
					BestDistSq = DistSq;
					BestTower = Found->Get();
				}
			}
		}

		if (BestTower)
		{
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			if (AMobaVfxActor* Beam = World->SpawnActor<AMobaVfxActor>(AMobaVfxActor::StaticClass(), BestTower->GetCrystalWorldLocation(), FRotator::ZeroRotator, Params))
			{
				const FLinearColor BeamCol = (BestTower->GetTeam() == 1)
					? FLinearColor(0.28f, 0.90f, 1.0f)
					: FLinearColor(1.0f, 0.30f, 0.16f);
				Beam->InitBeam(BestTower->GetCrystalWorldLocation(), Target.PositionCm + FVector(0.0f, 0.0f, 120.0f), BeamCol, 18.0f, 0.24f);
			}
		}
	}
}

void AMobaArenaGameMode::TickScreenshotCapture(float DeltaSeconds)
{
	if (!bScreenshotPending)
	{
		return;
	}

	if (!bScreenshotRequested)
	{
		const bool bConnectedReady = PopgunClient && PopgunClient->IsConnected() && LatestEntities.Num() > 0;
		const bool bMenuReady = bMenuOpen && !bPendingConnect;
		const bool bDemoMid = FParse::Param(FCommandLine::Get(), TEXT("popgun-demo-mid"))
			|| FParse::Param(FCommandLine::Get(), TEXT("-popgun-demo-mid"));
		if (bConnectedReady && bDemoMid)
		{
			if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
			{
				if (AMobaArenaPawn* P = Cast<AMobaArenaPawn>(PC->GetPawn()))
				{
					P->SetCameraLocked(true);
				}
			}
			if (FMath::FloorToInt(ScreenshotCountdown * 2.0f) != FMath::FloorToInt((ScreenshotCountdown - DeltaSeconds) * 2.0f))
			{
				PopgunClient->SendMobaMoveTo(AMobaArenaMapActor::SimToUeCm(-4.5f, 0.0f, -4.5f));
			}
		}

		if (bConnectedReady || bMenuReady)
		{
			ScreenshotCountdown -= DeltaSeconds;
			if (ScreenshotCountdown <= 0.0f)
			{
				bScreenshotRequested = true;
				PostScreenshotExitCountdown = 0.65f;
				UE_LOG(LogMobaArena, Log, TEXT("Requesting verification screenshot -> %s"), *LaunchConfig.ScreenshotPath);
				FScreenshotRequest::RequestScreenshot(LaunchConfig.ScreenshotPath, /*bInShowUI=*/true, /*bAddFilenameSuffix=*/false);
			}
		}
	}
	else
	{
		PostScreenshotExitCountdown -= DeltaSeconds;
		if (PostScreenshotExitCountdown <= 0.0f)
		{
			bScreenshotPending = false;
			QuitToDesktop();
		}
	}
}
