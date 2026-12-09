#include "Voxel/Authoring/VoxelTemplateCreation.h"

#include "AssetToolsModule.h"
#include "Common/Asset/AssetTemplateDialog.h"
#include "Editor.h"
#include "Voxel/Authoring/VoxelAssetFactory.h"
#include "IAssetTools.h"
#include "Misc/PackageName.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelTemplate.h"

UVoxelTemplate* FVoxelTemplateCreation::CreateWithDialog(UVoxelAsset& InSource, FString& OutMessage)
{
	if (InSource.GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(InSource.GetOutermost()->GetName()))
	{
		OutMessage = TEXT("Save the voxel source before using it as a template.");
		return nullptr;
	}
	FString BaseName = InSource.GetName();
	BaseName.RemoveFromStart(TEXT("VA_"));
	TStrongObjectPtr<UVoxelTemplateFactory> Factory(NewObject<UVoxelTemplateFactory>());
	UObject* Created = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().CreateAssetWithDialog(
		TEXT("VT_") + BaseName, FAssetTemplateDialog::GetTemplateFolder(InSource, TEXT("Voxel")),
		UVoxelTemplate::StaticClass(), Factory.Get(), NAME_None, false);
	UVoxelTemplate* Template = Cast<UVoxelTemplate>(Created);
	if (!Template)
	{
		OutMessage = TEXT("Template creation cancelled or the asset could not be created.");
		return nullptr;
	}
	Template->Modify();
	const FGuid TemplateId = Template->Data.Id;
	Template->Data = InSource.Data;
	Template->Data.Id = TemplateId;
	Template->Data.Name = Template->GetFName();
	Template->SetManagedPaths(Template->Data);
	Template->DisplayName = FText::FromString(BaseName);
	Template->MarkPackageDirty();
	Template->PostEditChange();
	if (GEditor)
	{
		if (UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			Editors->OpenEditorForAsset(Template);
		}
	}
	OutMessage = TEXT("Template created. Configure and save its defaults for future assets.");
	return Template;
}
