using UnrealBuildTool;

public class MonolithBlueprint : ModuleRules
{
	public MonolithBlueprint(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"MonolithCore", "UnrealEd", "BlueprintGraph", "BlueprintEditorLibrary",
			"SubobjectDataInterface", "Kismet", "KismetCompiler", "EditorScriptingUtilities",
			"EnhancedInput", "Json", "JsonUtilities",
			// Native Slate node measurement for content-aware graph layout.
			"GraphEditor", "Slate", "SlateCore",
			// ControlRig / RigVM native model position write-back and exec pin recognition.
			"RigVM", "RigVMDeveloper"
		});
	}
}
