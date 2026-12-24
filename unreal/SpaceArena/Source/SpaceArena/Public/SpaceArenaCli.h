#pragma once

#include "CoreMinimal.h"

struct FSpaceArenaLaunchConfig
{
	FString ServerAddress = TEXT("127.0.0.1:7777");
	FString PlayerName;
	int32 InitialBots = 0;
};

FSpaceArenaLaunchConfig ParseSpaceArenaCommandLine(const TCHAR* CommandLine);
