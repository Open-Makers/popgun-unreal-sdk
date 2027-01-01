using System.IO;
using UnrealBuildTool;

public class PopgunSDK : ModuleRules
{
	public PopgunSDK(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		CppStandard = CppStandardVersion.Cpp20;

		string ThirdPartyRoot = Path.Combine(PluginDirectory, "Source", "ThirdParty", "popgun_ffi");
		PublicIncludePaths.Add(Path.Combine(ThirdPartyRoot, "include"));

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"HTTP",
			"Projects"
		});

		string PlatformSubdir = null;
		string LibFileName = null;

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PlatformSubdir = "Win64";
			LibFileName = "popgun_ffi.dll";
		}
		else if (Target.Platform == UnrealTargetPlatform.Mac)
		{
			PlatformSubdir = "Mac";
			LibFileName = "libpopgun_ffi.dylib";
		}
		else if (Target.Platform == UnrealTargetPlatform.Linux)
		{
			PlatformSubdir = "Linux";
			LibFileName = "libpopgun_ffi.so";
		}

		if (PlatformSubdir != null && LibFileName != null)
		{
			string NativeLibPath = Path.Combine(ThirdPartyRoot, "lib", PlatformSubdir, LibFileName);
			if (File.Exists(NativeLibPath))
			{
				RuntimeDependencies.Add("$(BinaryOutputDir)/" + LibFileName, NativeLibPath, StagedFileType.NonUFS);
				RuntimeDependencies.Add(NativeLibPath, StagedFileType.NonUFS);
			}
		}
	}
}
