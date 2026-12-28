#pragma once

#if PLATFORM_MAC

#include "CoreMinimal.h"
#include "Templates/SharedPointer.h"

class FSpaceArenaMacMouse
{
public:
	FSpaceArenaMacMouse();
	~FSpaceArenaMacMouse();

	FSpaceArenaMacMouse(const FSpaceArenaMacMouse&) = delete;
	FSpaceArenaMacMouse& operator=(const FSpaceArenaMacMouse&) = delete;
	FSpaceArenaMacMouse(FSpaceArenaMacMouse&&) = delete;
	FSpaceArenaMacMouse& operator=(FSpaceArenaMacMouse&&) = delete;

	void SetCaptured(bool bCapture);
	void ConsumeDelta(float& OutPointsX, float& OutPointsY);
	uint64 GetConsumedEventCount() const;

private:
	struct FSharedState;
	TSharedRef<FSharedState, ESPMode::ThreadSafe> State;
};

#endif // PLATFORM_MAC
