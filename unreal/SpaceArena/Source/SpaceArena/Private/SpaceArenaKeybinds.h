#pragma once

#include "CoreMinimal.h"

// Single source of the fixed control scheme shown by the menu KEYBINDS tab and the F1 HUD overlay.
// Keep in sync with the input handling in ASpaceArenaPawn::Tick.
namespace SpaceArenaKeybinds
{
	enum class ECategory : uint8
	{
		Flight,
		WeaponsTargeting,
		ShieldsOther,
	};

	struct FBinding
	{
		ECategory Category;
		const TCHAR* Keys;
		const TCHAR* Action;
		const TCHAR* CarriersAction = nullptr;
	};

	inline constexpr FBinding Bindings[] = {
		{ ECategory::Flight, TEXT("MOUSE"), TEXT("Aim - hold ring at edge to keep turning") },
		{ ECategory::Flight, TEXT("A / D"), TEXT("Strafe left / right") },
		{ ECategory::Flight, TEXT("W / S"), TEXT("Throttle up / down") },
		{ ECategory::Flight, TEXT("WHEEL"), TEXT("Throttle +/-10%"), TEXT("Secondary weapon") },
		{ ECategory::Flight, TEXT("X"), TEXT("Stop + tight turn (hold)") },
		{ ECategory::Flight, TEXT("L SHIFT"), TEXT("Afterburner") },
		{ ECategory::Flight, TEXT("Q / E"), TEXT("Roll") },
		{ ECategory::Flight, TEXT("SPACE / L CTRL"), TEXT("Strafe up / down") },
		{ ECategory::Flight, TEXT("L ALT"), TEXT("Drift") },
		{ ECategory::Flight, TEXT("M / ALT+M"), TEXT("Match speed / auto-match") },
		{ ECategory::Flight, TEXT("L"), TEXT("Land / launch (in hangar)") },
		{ ECategory::WeaponsTargeting, TEXT("LMB / F"), TEXT("Guns") },
		{ ECategory::WeaponsTargeting, TEXT("RMB / G"), TEXT("Missile / torpedo") },
		{ ECategory::WeaponsTargeting, TEXT("H / SHIFT+H"), TEXT("Nearest hostile / previous") },
		{ ECategory::WeaponsTargeting, TEXT("T / SHIFT+T"), TEXT("Next / previous ship") },
		{ ECategory::WeaponsTargeting, TEXT("Y"), TEXT("Target in reticle") },
		{ ECategory::WeaponsTargeting, TEXT("R"), TEXT("Next subsystem") },
		{ ECategory::WeaponsTargeting, TEXT("B"), TEXT("Bomber / torpedo threat") },
		{ ECategory::ShieldsOther, TEXT("ARROWS"), TEXT("Transfer shields to quadrant") },
		{ ECategory::ShieldsOther, TEXT("BACKSPACE"), TEXT("Equalize shields") },
		{ ECategory::ShieldsOther, TEXT("V"), TEXT("Camera") },
		{ ECategory::ShieldsOther, TEXT("I"), TEXT("Invert mouse Y") },
		{ ECategory::ShieldsOther, TEXT("F1"), TEXT("Controls overlay") },
		{ ECategory::ShieldsOther, TEXT("F3"), TEXT("Telemetry") },
		{ ECategory::ShieldsOther, TEXT("ESC"), TEXT("Menu") },
	};

	inline const TCHAR* ActionForMode(const FBinding& Binding, bool bCarriers)
	{
		return (bCarriers && Binding.CarriersAction) ? Binding.CarriersAction : Binding.Action;
	}

	inline const TCHAR* CategoryTitle(ECategory Category)
	{
		switch (Category)
		{
		case ECategory::Flight: return TEXT("FLIGHT");
		case ECategory::WeaponsTargeting: return TEXT("WEAPONS & TARGETING");
		case ECategory::ShieldsOther: return TEXT("SHIELDS & OTHER");
		}
		return TEXT("");
	}
}
