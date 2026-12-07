// Fill out your copyright notice in the Description page of Project Settings.

#include "Asset/AssetEditorTypes.h"

#include "Asset/Modifier/AssetModifierBase.h"

#define LOCTEXT_NAMESPACE "AssetEditorTypes"

//////////////////////////////////////////////////////////////////////////
// Commands
void FAssetModifierEditorCommands::RegisterCommands()
{
	UI_COMMAND(OpenAssetModifierEditorWindow, "Asset Modifier Editor", "Apply modifiers to selected assets.", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Control, EKeys::T));
	UI_COMMAND(OpenAssetCreatorWindow, "Asset Creator", "Create or update published assets.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(OpenImageGeneratorWindow, "Image Generator", "Generate images and import selected results as textures.", EUserInterfaceActionType::Button, FInputChord());
}

//////////////////////////////////////////////////////////////////////////
// ClassFilter
FAssetModifierClassFilter::FAssetModifierClassFilter()
{
	DisallowedClassFlags = CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_HideDropDown;
	AllowedChildrenOfClasses.Add(UAssetModifierBase::StaticClass());
	bIncludeBaseClasses = false;
	bIncludeParentClasses = false;
}

bool FAssetModifierClassFilter::IsClassAllowed(UClass* InClass)
{
	return FClassViewerFilterBase::IsClassAllowed(InClass);
}

#undef LOCTEXT_NAMESPACE
