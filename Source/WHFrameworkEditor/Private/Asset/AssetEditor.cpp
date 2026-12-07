// Copyright Epic Games, Inc. All Rights Reserved.

#include "Asset/AssetEditor.h"

#include "IAssetTools.h"
#include "WHFrameworkSlateStatics.h"
#include "Asset/AssetEditorTypes.h"
#include "Asset/Creator/AssetCreator.h"
#include "Asset/ImageGenerator/SImageGenerator.h"
#include "Asset/AssetSourceEditorToolset.h"
#include "Asset/Slate/SAssetModifierEditorWidget.h"
#include "Misc/CoreDelegates.h"
#include "ToolsetRegistry/UToolsetRegistry.h"

#define LOCTEXT_NAMESPACE "FAssetModifierEditor"

//////////////////////////////////////////////////////////////////////////
/// AssetEditorModule
IMPLEMENTATION_EDITOR_MODULE(FAssetEditorModule)

static const FName AssetModifierEditorTabName("AssetModifierEditor");

FAssetEditorModule::FAssetEditorModule()
{
	AppIdentifier = FName("AssetEditorApp");
}

void FAssetEditorModule::StartupModule()
{
	FAssetModifierEditorCommands::Register();
	if (!IsRunningCommandlet())
	{
		if (UToolsetRegistry::IsAvailable())
		{
			RegisterToolsets();
		}
		else
		{
			FCoreDelegates::OnAllModuleLoadingPhasesComplete.AddRaw(this, &FAssetEditorModule::RegisterToolsets);
		}
	}

	// Register tabs
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(AssetModifierEditorTabName, FOnSpawnTab::CreateRaw(this, &FAssetEditorModule::OnSpawnAssetModifierEditorTab))
		.SetDisplayName(LOCTEXT("FAssetModifierEditorTabTitle", "Asset Modifier Editor"))
		.SetMenuType(ETabSpawnerMenuType::Hidden);
}

void FAssetEditorModule::ShutdownModule()
{
	SImageGenerator::CloseWindow();
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(AssetModifierEditorTabName);
	FCoreDelegates::OnAllModuleLoadingPhasesComplete.RemoveAll(this);
	if (!IsRunningCommandlet() && UToolsetRegistry::IsAvailable())
	{
		UToolsetRegistry::UnregisterToolsetClass(UAssetSourceEditorToolset::StaticClass());
	}
	FAssetModifierEditorCommands::Unregister();
}

void FAssetEditorModule::RegisterToolsets()
{
	UToolsetRegistry::RegisterToolsetClass(UAssetSourceEditorToolset::StaticClass());
}

void FAssetEditorModule::RegisterCommands(const TSharedPtr<FUICommandList>& Commands)
{
	Commands->MapAction(
		FAssetModifierEditorCommands::Get().OpenAssetModifierEditorWindow,
		FExecuteAction::CreateRaw(this, &FAssetEditorModule::OpenAssetModifierEditor),
		FCanExecuteAction());
	Commands->MapAction(
		FAssetModifierEditorCommands::Get().OpenAssetCreatorWindow,
		FExecuteAction::CreateLambda([] { FAssetCreator::OpenWindow(); }));
	Commands->MapAction(
		FAssetModifierEditorCommands::Get().OpenImageGeneratorWindow,
		FExecuteAction::CreateStatic(&SImageGenerator::OpenWindow));
}

void FAssetEditorModule::RegisterMenus(const TSharedPtr<FUICommandList>& Commands)
{
	AddWindowMenu(FAssetModifierEditorCommands::Get().OpenAssetModifierEditorWindow, Commands, TEXT("Asset"), NSLOCTEXT("FrameworkWindowMenu", "Asset", "Asset"));
	AddWindowMenu(FAssetModifierEditorCommands::Get().OpenAssetCreatorWindow, Commands, TEXT("Asset"), NSLOCTEXT("FrameworkWindowMenu", "Asset", "Asset"));
	AddWindowMenu(FAssetModifierEditorCommands::Get().OpenImageGeneratorWindow, Commands, TEXT("AI"), NSLOCTEXT("FrameworkWindowMenu", "AI", "AI"));

	AddToolbarMenu(FAssetModifierEditorCommands::Get().OpenAssetModifierEditorWindow, Commands);
	AddToolbarMenu(FAssetModifierEditorCommands::Get().OpenAssetCreatorWindow, Commands);
	AddToolbarMenu(FAssetModifierEditorCommands::Get().OpenImageGeneratorWindow, Commands);
}

void FAssetEditorModule::RegisterAssetTypeAction(IAssetTools& AssetTools, EAssetTypeCategories::Type AssetCategory, TArray<TSharedPtr<IAssetTypeActions>>& AssetTypeActions)
{
}

void FAssetEditorModule::RegisterCustomization(FPropertyEditorModule& PropertyEditor)
{
	FEditorModuleBase::RegisterCustomization(PropertyEditor);
}

void FAssetEditorModule::UnRegisterCustomization(FPropertyEditorModule& PropertyEditor)
{
}

void FAssetEditorModule::OpenAssetModifierEditor()
{
	FGlobalTabmanager::Get()->TryInvokeTab(FName("AssetModifierEditor"));
}

TSharedRef<SDockTab> FAssetEditorModule::OnSpawnAssetModifierEditorTab(const FSpawnTabArgs& SpawnTabArgs)
{
	const TSharedRef<SDockTab> NomadTab = SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		.Label(NSLOCTEXT("AssetModifierEditor", "AssetModifierEditorTabTitle", "Asset Modifier Editor"));

	SAssignNewEd(AssetModifierEditorWidget, SAssetModifierEditorWidget, true, NomadTab);

	NomadTab->SetContent(AssetModifierEditorWidget->TakeWidget());
	
	return NomadTab;
}

#undef LOCTEXT_NAMESPACE
