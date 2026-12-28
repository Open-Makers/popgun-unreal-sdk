#include "Mac/SpaceArenaMacMouse.h"

#if PLATFORM_MAC

#include "HAL/CriticalSection.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Misc/CoreMisc.h"
#include "Misc/ScopeLock.h"
#include "Mac/MacSystemIncludes.h"
#include "Mac/CocoaThread.h"

#include <ApplicationServices/ApplicationServices.h>
#include <atomic>

struct FSpaceArenaMacMouse::FSharedState
{
	FCriticalSection Mutex;
	double AccumX = 0.0;
	double AccumY = 0.0;
	std::atomic<uint64> EventCount{0};
	std::atomic<bool> bCaptured{false};
	std::atomic<bool> bDisposed{false};

	// Cocoa main thread only (manual retain/release; UE compiles Private/Mac with -fno-objc-arc).
	id LocalMonitor = nil;

	// Game Thread only.
	bool bWasForegroundOnGameThread = false;
	bool bDisassociatedOnGameThread = false;
};

namespace
{
	void WarpCursorToActiveWindowCenterOnMainThread()
	{
		if (!NSApp || ![NSApp isActive])
		{
			return;
		}

		NSWindow* Win = [NSApp keyWindow];
		if (!Win)
		{
			Win = [NSApp mainWindow];
		}

		NSArray<NSScreen*>* Screens = [NSScreen screens];
		if (!Win || !Screens || [Screens count] == 0)
		{
			return;
		}

		const NSRect WinFrame = [Win frame];
		const CGFloat PrimaryHeight = [[Screens objectAtIndex:0] frame].size.height;
		const CGPoint CenterQuartz = CGPointMake(NSMidX(WinFrame), PrimaryHeight - NSMidY(WinFrame));
		CGWarpMouseCursorPosition(CenterQuartz);
	}
}

FSpaceArenaMacMouse::FSpaceArenaMacMouse()
	: State(MakeShared<FSharedState, ESPMode::ThreadSafe>())
{
	if (IsRunningCommandlet())
	{
		return;
	}

	TSharedRef<FSharedState, ESPMode::ThreadSafe> CapturedState = State;
	MainThreadCall(^{
		if (CapturedState->bDisposed.load(std::memory_order_relaxed))
		{
			return;
		}

		const NSEventMask Mask =
			NSEventMaskMouseMoved |
			NSEventMaskLeftMouseDragged |
			NSEventMaskRightMouseDragged |
			NSEventMaskOtherMouseDragged;

		id Monitor = [NSEvent addLocalMonitorForEventsMatchingMask:Mask handler:^NSEvent*(NSEvent* Event)
		{
			if (Event
				&& CapturedState->bCaptured.load(std::memory_order_relaxed)
				&& !CapturedState->bDisposed.load(std::memory_order_relaxed)
				&& NSApp && [NSApp isActive])
			{
				const double DX = static_cast<double>([Event deltaX]);
				const double DY = static_cast<double>([Event deltaY]);
				if (FMath::IsFinite(DX) && FMath::IsFinite(DY) && (DX != 0.0 || DY != 0.0))
				{
					const double ClampedDX = FMath::Clamp(DX, -250.0, 250.0);
					const double ClampedDY = FMath::Clamp(DY, -250.0, 250.0);
					{
						FScopeLock Lock(&CapturedState->Mutex);
						CapturedState->AccumX += ClampedDX;
						// NSEvent +deltaY is downward; negate so +Y = up, matching UE GetInputMouseDelta.
						CapturedState->AccumY -= ClampedDY;
					}
					CapturedState->EventCount.fetch_add(1, std::memory_order_relaxed);
				}
			}
			return Event;
		}];

		if (Monitor)
		{
			[Monitor retain];
			CapturedState->LocalMonitor = Monitor;
		}
	}, false);
}

FSpaceArenaMacMouse::~FSpaceArenaMacMouse()
{
	State->bDisposed.store(true, std::memory_order_relaxed);
	State->bCaptured.store(false, std::memory_order_relaxed);

	if (IsRunningCommandlet())
	{
		return;
	}

	CGAssociateMouseAndMouseCursorPosition(true);

	TSharedRef<FSharedState, ESPMode::ThreadSafe> CapturedState = State;
	MainThreadCall(^{
		if (CapturedState->LocalMonitor)
		{
			[NSEvent removeMonitor:CapturedState->LocalMonitor];
			[CapturedState->LocalMonitor release];
			CapturedState->LocalMonitor = nil;
		}
	}, false);
}

void FSpaceArenaMacMouse::SetCaptured(bool bCapture)
{
	if (IsRunningCommandlet())
	{
		return;
	}

	{
		FScopeLock Lock(&State->Mutex);
		State->AccumX = 0.0;
		State->AccumY = 0.0;
	}

	State->bCaptured.store(bCapture, std::memory_order_relaxed);
	const bool bForeground = FPlatformApplicationMisc::IsThisApplicationForeground();

	if (bCapture && bForeground)
	{
		// Disassociate before warping so macOS does not trigger its 250ms post-warp event suppression.
		CGAssociateMouseAndMouseCursorPosition(false);
		State->bDisassociatedOnGameThread = true;
		State->bWasForegroundOnGameThread = true;

		TSharedRef<FSharedState, ESPMode::ThreadSafe> CapturedState = State;
		MainThreadCall(^{
			if (CapturedState->bCaptured.load(std::memory_order_relaxed)
				&& !CapturedState->bDisposed.load(std::memory_order_relaxed)
				&& NSApp && [NSApp isActive])
			{
				CGAssociateMouseAndMouseCursorPosition(false);
				WarpCursorToActiveWindowCenterOnMainThread();
			}
		}, false);
	}
	else
	{
		CGAssociateMouseAndMouseCursorPosition(true);
		State->bDisassociatedOnGameThread = false;
		State->bWasForegroundOnGameThread = bForeground;
	}
}

void FSpaceArenaMacMouse::ConsumeDelta(float& OutPointsX, float& OutPointsY)
{
	{
		FScopeLock Lock(&State->Mutex);
		OutPointsX = static_cast<float>(State->AccumX);
		OutPointsY = static_cast<float>(State->AccumY);
		State->AccumX = 0.0;
		State->AccumY = 0.0;
	}

	if (IsRunningCommandlet())
	{
		return;
	}

	// Maintain disassociation on the Game Thread because CocoaWindow::windowDidBecomeMain
	// dispatches ReassociateMouseInput() -> CGAssociateMouseAndMouseCursorPosition(true) here.
	const bool bWantDisassociated = State->bCaptured.load(std::memory_order_relaxed)
		&& FPlatformApplicationMisc::IsThisApplicationForeground();

	if (bWantDisassociated)
	{
		CGAssociateMouseAndMouseCursorPosition(false);
		if (!State->bWasForegroundOnGameThread)
		{
			OutPointsX = 0.0f;
			OutPointsY = 0.0f;

			TSharedRef<FSharedState, ESPMode::ThreadSafe> CapturedState = State;
			MainThreadCall(^{
				if (CapturedState->bCaptured.load(std::memory_order_relaxed)
					&& !CapturedState->bDisposed.load(std::memory_order_relaxed)
					&& NSApp && [NSApp isActive])
				{
					CGAssociateMouseAndMouseCursorPosition(false);
					WarpCursorToActiveWindowCenterOnMainThread();
				}
			}, false);
		}
		State->bDisassociatedOnGameThread = true;
		State->bWasForegroundOnGameThread = true;
	}
	else
	{
		if (State->bDisassociatedOnGameThread)
		{
			CGAssociateMouseAndMouseCursorPosition(true);
			State->bDisassociatedOnGameThread = false;
		}
		State->bWasForegroundOnGameThread = false;
		OutPointsX = 0.0f;
		OutPointsY = 0.0f;
	}
}

uint64 FSpaceArenaMacMouse::GetConsumedEventCount() const
{
	return State->EventCount.load(std::memory_order_relaxed);
}

#endif // PLATFORM_MAC
