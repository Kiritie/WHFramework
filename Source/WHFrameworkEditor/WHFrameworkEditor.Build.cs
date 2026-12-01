// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class WHFrameworkEditor : ModuleRules
{
	public WHFrameworkEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		bLegacyPublicIncludePaths = false;

		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"DeveloperSettings",
				"WHFramework",
				"WHFrameworkCore",
				"WHFrameworkSlate"
			});
			
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Projects",
				"ToolsetRegistry",
				"DeveloperToolSettings",
				"DesktopPlatform",
				"GameplayTagsEditor",
				"InputCore",
				"Settings",
				"KismetCompiler",
				"BlueprintEditorLibrary",
				"UMGEditor",
				"ToolMenus",
				"ToolWidgets",
				"CoreUObject",
				"AssetRegistry",
				"AssetDefinition",
				"AssetTools",
				"Engine",
				"Kismet",
				"Slate",
				"SlateCore",
				"EditorStyle",
				"ApplicationCore",
				"PropertyEditor",
				"ClassViewer",
				"UnrealEd",
				"BlueprintGraph",
				"LevelEditor",
				"GraphEditor",
				"GameplayTags",
				"WorkspaceMenuStructure",
				"KismetWidgets",
				"EditorWidgets",
				"UMG",
				"CommonUI",
				"Json",
				"JsonUtilities",
				"ImageCore",
				"ImageWrapper",
				"MaterialEditor",
				"MeshDescription",
				"StaticMeshDescription",
				"MeshUtilities",
				"GeometryCore",
				"DynamicMesh",
				"RenderCore",
				"RHI",
				"AnimGraph",
				"AdvancedPreviewScene",
				"ProceduralMeshComponent",
				"AnimationCore",
				"IKRig",
				"IKRigEditor",
				"SkeletalMeshDescription",
				"SkeletalMeshUtilitiesCommon"
			});
	}
}
