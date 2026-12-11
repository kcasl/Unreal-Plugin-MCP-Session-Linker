using UnrealBuildTool;

public class ClaudeSessionLinker : ModuleRules
{
	public ClaudeSessionLinker(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"DeveloperSettings",
			"Engine",
			"Json",
			"MainFrame",
			"Projects",
			"Slate",
			"SlateCore",
			"Terminal",
			"ToolMenus",
			"UnrealEd",
		});
	}
}
