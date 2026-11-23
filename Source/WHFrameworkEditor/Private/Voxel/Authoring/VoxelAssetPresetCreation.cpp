#include "Voxel/Authoring/VoxelAssetPresetCreation.h"

#include "AssetToolsModule.h"
#include "Editor.h"
#include "Factories/DataAssetFactory.h"
#include "IAssetTools.h"
#include "Misc/PackageName.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetPreset.h"

UVoxelAssetPreset* FVoxelAssetPresetCreation::CreateWithDialog(UVoxelAsset& InSource, FString& OutMessage)
{
	if (InSource.GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(InSource.GetOutermost()->GetName()))
	{
		OutMessage = TEXT("Save the voxel source before using it as a preset template.");
		return nullptr;
	}
	FString BaseName = InSource.GetName();
	BaseName.RemoveFromStart(TEXT("VA_"));
	TStrongObjectPtr<UDataAssetFactory> Factory(NewObject<UDataAssetFactory>());
	Factory->DataAssetClass = UVoxelAssetPreset::StaticClass();
	UObject* Created = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().CreateAssetWithDialog(
		TEXT("VP_") + BaseName, InSource.GetContentMount() / TEXT("DataAssets/Voxel/Preset"),
		UVoxelAssetPreset::StaticClass(), Factory.Get(), NAME_None, false);
	UVoxelAssetPreset* Preset = Cast<UVoxelAssetPreset>(Created);
	if (!Preset)
	{
		OutMessage = TEXT("Preset creation cancelled or the asset could not be created.");
		return nullptr;
	}
	Preset->Modify();
	Preset->TemplateAsset = &InSource;
	Preset->DisplayName = FText::FromString(BaseName);
	Preset->MarkPackageDirty();
	Preset->PostEditChange();
	if (GEditor)
	{
		if (UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			Editors->OpenEditorForAsset(Preset);
		}
	}
	OutMessage = TEXT("Preset created. Configure and save it, then apply it to a different source. Changes to its template source affect the preset.");
	return Preset;
}
