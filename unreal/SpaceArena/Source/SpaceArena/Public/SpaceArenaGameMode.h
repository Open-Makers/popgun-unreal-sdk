#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "SpaceArenaGameMode.generated.h"

UCLASS()
class SPACEARENA_API ASpaceArenaGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ASpaceArenaGameMode();

protected:
	virtual void BeginPlay() override;

private:
	void SpawnArenaLights();
	void SpawnSpaceObstacles();
};
