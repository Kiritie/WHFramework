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
				"ContentBrowser",
				"AssetDefinition",
				"AssetTools",
				"InterchangeCore",
				"InterchangeEngine",
				"InterchangeFactoryNodes",
				"InterchangeNodes",
				"InterchangePipelines",
				"InteractiveToolsFramework",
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
				"HTTP",
				"Json",
				"JsonUtilities",
				"ImageCore",
				"ImageWrapper",
				"MaterialEditor",
				"MeshDescription",
				"MeshReductionInterface",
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
				"AnimationWidgets",
				"ControlRig",
				"IKRig",
				"IKRigEditor",
				"SkeletalMeshDescription",
				"SkeletalMeshUtilitiesCommon",
				"TargetPlatform",
				"PhysicsUtilities"
			});
	}
}
