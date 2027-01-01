#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "PopgunTypes.h"
#include "PopgunBlueprintLibrary.generated.h"

class UPopgunClientComponent;

UCLASS()
class POPGUNSDK_API UPopgunBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintPure, Category = "PopGun")
	static bool IsNativeLibraryLoaded();

	UFUNCTION(BlueprintPure, Category = "PopGun|Coordinates")
	static FVector ServerToUnrealPositionCm(FVector ServerPositionM);

	UFUNCTION(BlueprintPure, Category = "PopGun|Coordinates")
	static FVector UnrealToServerPositionM(FVector UnrealPositionCm);

	UFUNCTION(BlueprintPure, Category = "PopGun|Coordinates")
	static FVector ServerToUnrealDirection(FVector ServerDirection);

	UFUNCTION(BlueprintPure, Category = "PopGun|Coordinates")
	static FVector UnrealToServerDirection(FVector UnrealDirection);

	UFUNCTION(BlueprintPure, Category = "PopGun|Coordinates")
	static FVector UnrealDirectionToSpaceThrust(FVector UnrealDirection);

	UFUNCTION(BlueprintPure, Category = "PopGun|Coordinates")
	static FRotator ServerAnglesToUnrealRotator(float YawRad, float PitchRad);

	UFUNCTION(BlueprintCallable, Category = "PopGun|Space")
	static TArray<FPopgunObstacle> GetSpaceObstacles(const UPopgunClientComponent* Client);
};
