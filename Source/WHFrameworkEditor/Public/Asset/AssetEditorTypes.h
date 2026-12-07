// Fill out your copyright notice in the Description page of Project Settings.

#pragma once
#include "WHFrameworkEditorStyle.h"
#include "WHFrameworkEditorTypes.h"

class UAssetModifierBase;


//////////////////////////////////////////////////////////////////////////
// Commands
class FAssetModifierEditorCommands : public TCommands<FAssetModifierEditorCommands>
{	  
public:
	FAssetModifierEditorCommands()
		: TCommands<FAssetModifierEditorCommands>(FName("AssetModifierEditor"),
			NSLOCTEXT("AssetModifierEditor", "Asset Modifier Editor", "Asset Modifier Editor Commands"),
			NAME_None, FWHFrameworkEditorStyle::GetStyleSetName())
	{}
	
public:
	virtual void RegisterCommands() override;

public:
	TSharedPtr< FUICommandInfo > OpenAssetModifierEditorWindow;
	TSharedPtr<FUICommandInfo> OpenAssetCreatorWindow;
	TSharedPtr<FUICommandInfo> OpenImageGeneratorWindow;
};

//////////////////////////////////////////////////////////////////////////
// ClassFilter
class FAssetModifierClassFilter : public FClassViewerFilterBase
{
public:
	FAssetModifierClassFilter();

public:
	virtual bool IsClassAllowed(UClass* InClass) override;
};
