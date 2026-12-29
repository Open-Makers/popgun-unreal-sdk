#pragma once

#include "CoreMinimal.h"

struct FMobaArenaLaunchConfig
{
	FString ServerAddress = TEXT("127.0.0.1:7777");
	FString PlayerName = TEXT("Archmage");
	FString ScreenshotPath;
	float ScreenshotDelaySec = 4.5f;
	int32 InitialBots = 5;
	bool bAutoConnect = false;
	bool bHasServerAddressArg = false;
	bool bHasPlayerNameArg = false;
	bool bHasBotsArg = false;
};

FMobaArenaLaunchConfig ParseMobaArenaCommandLine(const TCHAR* CommandLine);
