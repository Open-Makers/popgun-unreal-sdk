using UnrealBuildTool;

public class SpaceArenaEditorTarget : TargetRules
{
	public SpaceArenaEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("SpaceArena");
	}
}
