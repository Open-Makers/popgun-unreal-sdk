using UnrealBuildTool;

public class MobaArenaTarget : TargetRules
{
	public MobaArenaTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("MobaArena");
	}
}
