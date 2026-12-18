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
			"DeveloperSettings",
			"InputCore",
			"Slate"
		});

		PrivateDependencyModuleNames.AddRange(new[]
		{
			"ApplicationCore",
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
