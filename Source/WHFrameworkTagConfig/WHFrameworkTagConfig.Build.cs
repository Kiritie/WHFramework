using UnrealBuildTool;

public class WHFrameworkTagConfig : ModuleRules
{
	public WHFrameworkTagConfig(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "GameplayTags", "Projects" });
	}
}
