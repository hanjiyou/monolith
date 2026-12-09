using UnrealBuildTool;

public class MonolithPIE : ModuleRules
{
	public MonolithPIE(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine", "Json" });
		PrivateDependencyModuleNames.AddRange(new[] { "MonolithCore", "UnrealEd", "InputCore", "ApplicationCore", "LevelEditor" });
	}
}
