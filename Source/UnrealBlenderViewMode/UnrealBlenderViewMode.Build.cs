using UnrealBuildTool;

public class UnrealBlenderViewMode : ModuleRules
{
	public UnrealBlenderViewMode(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings"
		});

		PrivateDependencyModuleNames.AddRange(new[]
		{
			"ApplicationCore",
			"InputCore",
			"Slate",
			"SlateCore",
			"UnrealEd",
			"EditorFramework",
			"LevelEditor",
			"ToolMenus",
			"ControlRig",
			"ControlRigEditor"
		});
	}
}
