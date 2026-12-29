using UnrealBuildTool;

public class MobaArenaEditorTarget : TargetRules
{
	public MobaArenaEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("MobaArena");
	}
}
