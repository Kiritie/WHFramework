// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "IAssetTypeActions.h"

#include "Modules/ModuleManager.h"

struct FClassPickerDefaults;
class FToolBarBuilder;
class FMenuBuilder;

class FWHFrameworkEditorModule : public IModuleInterface
{
public:
	/** IModuleInterface implementation */
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

public:
	void StartupEditorModules();

	void ShutdownEditorModules();

	void RegisterMenus();

	void UnRegisterMenus();

protected:
	void OnPostEngineInit();

	void OnBeginPIE(bool bIsSimulating);

	void OnEndPIE(bool bIsSimulating);

protected:
	const TArray<FClassPickerDefaults>& GetNewAssetDefaultClasses();

	void OnBlueprintCompiled();

	void OnLevelViewportClientListChanged();

private:
	void RegisterVoxelSceneToolset();

	TArray<FClassPickerDefaults> DefaultClassPickers;

	TSharedPtr<class FUICommandList> PluginCommands;

	TArray< TSharedPtr<IAssetTypeActions> > CreatedAssetTypeActions;

	FDelegateHandle BeginPIEDelegateHandle;

	FDelegateHandle EndPIEDelegateHandle;
	FDelegateHandle PostEngineInitDelegateHandle;
	FDelegateHandle MenuStartupHandle;
	FDelegateHandle BlueprintCompiledHandle;
	FDelegateHandle ViewportListChangedHandle;
	FDelegateHandle VoxelSceneToolsetRegistrationHandle;
	FTSTicker::FDelegateHandle EndPIEResetHandle;
};
