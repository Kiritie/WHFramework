// Copyright Epic Games, Inc. All Rights Reserved.

#include "WHFrameworkEditor.h"
#include "Voxel/Task/VoxelTerrainWorkerProcess.h"
#include "Common/CommonTypes.h"

#include "AssetToolsModule.h"
#include "ISettingsModule.h"
#include "LevelEditor.h"
#include "Widgets/Docking/SDockTab.h"
#include "ToolMenus.h"
#include "ToolsetRegistry/UToolsetRegistry.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "UnrealEdGlobals.h"
#include "WHFrameworkCoreActions.h"
#include "WHFrameworkEditorActions.h"
#include "WHFrameworkEditorStyle.h"
#include "WHFrameworkEditorTypes.h"
#include "Achievement/AchievementEditor.h"
#include "Ability/AbilityLevelValueCustomization.h"
#include "Ability/InventoryMeshDataCustomization.h"
#include "Asset/AssetEditor.h"
#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "Camera/CameraEditor.h"
#include "Character/Base/CharacterBase.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterAssetDefinition.h"
#include "Character/Asset/CharacterAssetThumbnailRenderer.h"
#include "Editor/UnrealEdEngine.h"
#include "FSM/FSMEditor.h"
#include "Gameplay/WHGameMode.h"
#include "Main/MainEditorTypes.h"
#include "Main/MainManager.h"
#include "Parameter/ParameterEditor.h"
#include "Pawn/Base/PawnBase.h"
#include "Preferences/UnrealEdOptions.h"
#include "Procedure/ProcedureEditor.h"
#include "Scene/SceneEditor.h"
#include "Step/StepEditor.h"
#include "Task/TaskEditor.h"
#include "Dialogue/DialogueEditor.h"
#include "Widget/WidgetEditor.h"
#include "Voxel/VoxelModuleCustomization.h"
#include "Voxel/VoxelSceneEditorToolset.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Voxel/Voxels/Data/VoxelData.h"

#define LOCTEXT_NAMESPACE "FWHFrameworkEditorModule"

void FWHFrameworkEditorModule::StartupModule()
{
	// Register delegates
	BeginPIEDelegateHandle = FEditorDelegates::PostPIEStarted.AddRaw(this, &FWHFrameworkEditorModule::OnBeginPIE);
	EndPIEDelegateHandle = FEditorDelegates::EndPIE.AddRaw(this, &FWHFrameworkEditorModule::OnEndPIE);

	PostEngineInitDelegateHandle = FCoreDelegates::OnPostEngineInit.AddRaw(this, &FWHFrameworkEditorModule::OnPostEngineInit);

	// Register styles
	FWHFrameworkEditorStyle::Initialize();

	// Register commands
	FWHFrameworkEditorCommands::Register();

	// Startup modules
	StartupEditorModules();
	FAssetCreator::RegisterVoxelTemplate();
	RegisterVoxelAssetEditor();
	if (!IsRunningCommandlet())
	{
		UThumbnailManager::Get().RegisterCustomRenderer(UCharacterAsset::StaticClass(), UCharacterAssetThumbnailRenderer::StaticClass());
		if (UToolsetRegistry::IsAvailable())
		{
			RegisterVoxelSceneToolset();
		}
		else
		{
			VoxelSceneToolsetRegistrationHandle = FCoreDelegates::OnAllModuleLoadingPhasesComplete.AddRaw(this, &FWHFrameworkEditorModule::RegisterVoxelSceneToolset);
		}
	}

	// Register menus
	MenuStartupHandle = UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FWHFrameworkEditorModule::RegisterMenus));
}

void FWHFrameworkEditorModule::ShutdownModule()
{
	FVoxelTerrainWorkerProcess::Stop();
	UVoxelSceneEditorToolset::CloseAllSceneReads();
	FCoreDelegates::OnAllModuleLoadingPhasesComplete.Remove(VoxelSceneToolsetRegistrationHandle);
	if (UToolsetRegistry::IsAvailable())
	{
		UToolsetRegistry::UnregisterToolsetClass(UVoxelSceneEditorToolset::StaticClass());
	}
	FEditorDelegates::PostPIEStarted.Remove(BeginPIEDelegateHandle);
	FEditorDelegates::EndPIE.Remove(EndPIEDelegateHandle);
	FCoreDelegates::OnPostEngineInit.Remove(PostEngineInitDelegateHandle);
	UToolMenus::UnRegisterStartupCallback(MenuStartupHandle);
	FTSTicker::GetCoreTicker().RemoveTicker(EndPIEResetHandle);
	if (GUnrealEd)
	{
		GUnrealEd->OnBlueprintCompiled().Remove(BlueprintCompiledHandle);
		GUnrealEd->OnLevelViewportClientListChanged().Remove(ViewportListChangedHandle);
		if (UUnrealEdOptions* Options = GUnrealEd->GetUnrealEdOptions(); Options && Options->OnGetNewAssetDefaultClasses().IsBoundToObject(this))
		{
			Options->OnGetNewAssetDefaultClasses().Unbind();
		}
	}
	UnRegisterMenus();

	FWHFrameworkEditorStyle::Shutdown();

	FWHFrameworkEditorCommands::Unregister();

	FAssetCreator::CloseWindows();
	if (!IsRunningCommandlet() && UObjectInitialized())
	{
		UThumbnailManager::Get().UnregisterCustomRenderer(UCharacterAsset::StaticClass());
	}
	FAssetCreator::UnregisterTargetAdapter(UVoxelData::StaticClass());
	FAssetCreationPlan::Unregister(TEXT("Voxel"));
	FAssetCreationPlan::Unregister(TEXT("Generic"));
	UnregisterVoxelAssetEditor();
	ShutdownEditorModules();
}

void FWHFrameworkEditorModule::RegisterVoxelSceneToolset()
{
	if (UToolsetRegistry::IsAvailable())
	{
		UToolsetRegistry::RegisterToolsetClass(UVoxelSceneEditorToolset::StaticClass());
	}
}

void FWHFrameworkEditorModule::StartupEditorModules()
{
	PluginCommands = MakeShareable(new FUICommandList);

	ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>(FName("Settings"));

	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();

	const EAssetTypeCategories::Type AssetCategory = AssetTools.RegisterAdvancedAssetCategory(FName("WHFramework"), FText::FromString(TEXT("WHFramework")));

	FPropertyEditorModule& PropertyEditorModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(FName("PropertyEditor"));

	#define STARTUP_MODULE(ModuleName) \
	{ \
		ModuleName::Get().StartupModule();\
		ModuleName::Get().RegisterSettings(SettingsModule); \
		ModuleName::Get().RegisterCommands(PluginCommands);\
		ModuleName::Get().RegisterAssetTypeAction(AssetTools, AssetCategory, CreatedAssetTypeActions);\
		ModuleName::Get().RegisterCustomization(PropertyEditorModule);\
	}

	STARTUP_MODULE(FAchievementEditorModule);
	STARTUP_MODULE(FAssetEditorModule);
	STARTUP_MODULE(FCameraEditorModule);
	STARTUP_MODULE(FFSMEditorModule);
	STARTUP_MODULE(FMainEditorModule);
	STARTUP_MODULE(FParameterEditorModule);
	STARTUP_MODULE(FProcedureEditorModule);
	STARTUP_MODULE(FSceneEditorModule);
	STARTUP_MODULE(FStepEditorModule);
	STARTUP_MODULE(FTaskEditorModule);
	STARTUP_MODULE(FDialogueEditorModule);
	STARTUP_MODULE(FWidgetEditorModule);
	PropertyEditorModule.RegisterCustomPropertyTypeLayout(TEXT("AbilityLevelValue"),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FAbilityLevelValueCustomization::MakeInstance));
	PropertyEditorModule.RegisterCustomPropertyTypeLayout(TEXT("InventoryMeshData"),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FInventoryMeshDataCustomization::MakeInstance));
	PropertyEditorModule.RegisterCustomClassLayout(
		TEXT("VoxelModule"),
		FOnGetDetailCustomizationInstance::CreateStatic(&FVoxelModuleCustomization::MakeInstance));

	PropertyEditorModule.NotifyCustomizationModuleChanged();
}

void FWHFrameworkEditorModule::ShutdownEditorModules()
{
	ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>(FName("Settings"));

	FPropertyEditorModule& PropertyEditorModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>(FName("PropertyEditor"));

	#define SHUTDOWN_MODULE(ModuleName) \
	{ \
		ModuleName::Get().ShutdownModule();\
		ModuleName::Get().UnRegisterSettings(SettingsModule); \
		ModuleName::Get().UnRegisterCustomization(PropertyEditorModule);\
	}

	SHUTDOWN_MODULE(FAchievementEditorModule);
	SHUTDOWN_MODULE(FAssetEditorModule);
	SHUTDOWN_MODULE(FCameraEditorModule);
	SHUTDOWN_MODULE(FFSMEditorModule);
	SHUTDOWN_MODULE(FMainEditorModule);
	SHUTDOWN_MODULE(FParameterEditorModule);
	SHUTDOWN_MODULE(FProcedureEditorModule);
	SHUTDOWN_MODULE(FSceneEditorModule);
	SHUTDOWN_MODULE(FStepEditorModule);
	SHUTDOWN_MODULE(FTaskEditorModule);
	SHUTDOWN_MODULE(FDialogueEditorModule);
	SHUTDOWN_MODULE(FWidgetEditorModule);
	PropertyEditorModule.UnregisterCustomPropertyTypeLayout(TEXT("AbilityLevelValue"));
	PropertyEditorModule.UnregisterCustomPropertyTypeLayout(TEXT("InventoryMeshData"));
	PropertyEditorModule.UnregisterCustomClassLayout(TEXT("VoxelModule"));

	if(FModuleManager::Get().IsModuleLoaded(TEXT("AssetTools")))
	{
		IAssetTools& AssetTools = FModuleManager::GetModuleChecked<FAssetToolsModule>(FName("AssetTools")).Get();

		for(auto& AssetTypeAction : CreatedAssetTypeActions)
		{
			if(AssetTypeAction.IsValid())
			{
				AssetTools.UnregisterAssetTypeActions(AssetTypeAction.ToSharedRef());
			}
		}
	}
	CreatedAssetTypeActions.Empty();

	PropertyEditorModule.NotifyCustomizationModuleChanged();
}

void FWHFrameworkEditorModule::RegisterMenus()
{
	FToolMenuOwnerScoped OwnerScoped(this);
	UCharacterAssetDefinition::RegisterStartingTemplateMenu();

	UToolMenu* WindowMenu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Window");
	{
		FToolMenuSection& Section1 = WindowMenu->FindOrAddSection("Level Editor");
		{
			Section1.AddSubMenu(
				"WHFramework",
				LOCTEXT("WHFramework", "WHFramework"),
				LOCTEXT("WHFramework_ToolTip", "WHFramework"),
				FNewToolMenuDelegate(),
				false,
				FSlateIcon(FAppStyle::GetAppStyleSetName(), "Persona.AssetActions.CreateAnimAsset")
			);
		}
	}
	UToolMenu* FrameworkMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Window.WHFramework"));
	FToolMenuSection& AssetSection = FrameworkMenu->FindOrAddSection(TEXT("Asset"), LOCTEXT("AssetTools", "Asset"));
	AssetSection.AddMenuEntry(TEXT("OpenAssetCreator"), LOCTEXT("AssetCreator", "Asset Creator"),
		LOCTEXT("CreateDefinitions", "Create and update asset definitions"), FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([] { FAssetCreator::OpenWindow(); })));

	FAchievementEditorModule::Get().RegisterMenus(PluginCommands);
	FAssetEditorModule::Get().RegisterMenus(PluginCommands);
	FCameraEditorModule::Get().RegisterMenus(PluginCommands);
	FFSMEditorModule::Get().RegisterMenus(PluginCommands);
	FMainEditorModule::Get().RegisterMenus(PluginCommands);
	FProcedureEditorModule::Get().RegisterMenus(PluginCommands);
	FParameterEditorModule::Get().RegisterMenus(PluginCommands);
	FSceneEditorModule::Get().RegisterMenus(PluginCommands);
	FStepEditorModule::Get().RegisterMenus(PluginCommands);
	FTaskEditorModule::Get().RegisterMenus(PluginCommands);

	FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>(FName("LevelEditor"));
	LevelEditorModule.GetGlobalLevelEditorActions()->Append(PluginCommands.ToSharedRef());

	TSharedRef<FUICommandList> LevelEditorActions = LevelEditorModule.GetGlobalLevelEditorActions();

	FWHFrameworkEditorCommands::MapActions(LevelEditorActions);
}

void FWHFrameworkEditorModule::UnRegisterMenus()
{
	UToolMenus::UnRegisterStartupCallback(this);

	UToolMenus::UnregisterOwner(this);
}

void FWHFrameworkEditorModule::OnPostEngineInit()
{
	if(GUnrealEd)
	{
		GUnrealEd->GetUnrealEdOptions()->OnGetNewAssetDefaultClasses().BindRaw(this, &FWHFrameworkEditorModule::GetNewAssetDefaultClasses);
		
		BlueprintCompiledHandle = GUnrealEd->OnBlueprintCompiled().AddRaw(this, &FWHFrameworkEditorModule::OnBlueprintCompiled);

		ViewportListChangedHandle = GUnrealEd->OnLevelViewportClientListChanged().AddRaw(this, &FWHFrameworkEditorModule::OnLevelViewportClientListChanged);
	}
}

const TArray<FClassPickerDefaults>& FWHFrameworkEditorModule::GetNewAssetDefaultClasses()
{
	if(DefaultClassPickers.IsEmpty())
	{
		auto ClassPickerFunc = [this](const UClass* Class)
		{
			const FSoftClassPath ClassPath(Class);
			const FSoftClassPath AssetClassPath(UBlueprint::StaticClass());
			DefaultClassPickers.Add(FClassPickerDefaults(ClassPath.ToString(), AssetClassPath.ToString()));
		};
	
		ClassPickerFunc(AWHActor::StaticClass());
		ClassPickerFunc(APawnBase::StaticClass());
		ClassPickerFunc(ACharacterBase::StaticClass());
		ClassPickerFunc(AWHPlayerController::StaticClass());
		ClassPickerFunc(AWHGameMode::StaticClass());
		ClassPickerFunc(UActorComponent::StaticClass());
		ClassPickerFunc(USceneComponent::StaticClass());
	}
	
	return DefaultClassPickers;
}

void FWHFrameworkEditorModule::OnBlueprintCompiled()
{
	if(FWHFrameworkCoreDelegates::OnBlueprintCompiled.IsBound())
	{
		FWHFrameworkCoreDelegates::OnBlueprintCompiled.Broadcast();
	}
}

void FWHFrameworkEditorModule::OnLevelViewportClientListChanged()
{
	if(FWHFrameworkCoreDelegates::OnViewportListChanged.IsBound())
	{
		FWHFrameworkCoreDelegates::OnViewportListChanged.Broadcast();
	}
}

void FWHFrameworkEditorModule::OnBeginPIE(bool bIsSimulating)
{
	GIsPlaying = true;
	GIsSimulating = bIsSimulating;
}

void FWHFrameworkEditorModule::OnEndPIE(bool bIsSimulating)
{
	UVoxelSceneEditorToolset::CloseAllSceneReads();
	FTSTicker::GetCoreTicker().RemoveTicker(EndPIEResetHandle);
	EndPIEResetHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float InDeltaTime)
	{
		GIsPlaying = false;
		GIsSimulating = false;

		for(auto Iter : FMainManager::GetAllManager())
		{
			Iter->OnReset();
		}
		
		return false;
	}));
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FWHFrameworkEditorModule, WHFrameworkEditor)
