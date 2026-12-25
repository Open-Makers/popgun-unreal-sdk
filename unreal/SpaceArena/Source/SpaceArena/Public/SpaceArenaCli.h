#pragma once

#include "CoreMinimal.h"

struct FSpaceArenaLaunchConfig
{
	FString ServerAddress = TEXT("127.0.0.1:7777");
	FString PlayerName;
	FString ScreenshotPath;
	float ScreenshotDelaySec = 3.5f;
	int32 InitialBots = 0;
	bool bAutoConnect = false;
	bool bHasServerAddressArg = false;
	bool bHasPlayerNameArg = false;
	bool bHasBotsArg = false;
	bool bStartInCockpit = false;
};

FSpaceArenaLaunchConfig ParseSpaceArenaCommandLine(const TCHAR* CommandLine);
