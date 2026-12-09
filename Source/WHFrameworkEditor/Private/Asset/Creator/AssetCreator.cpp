#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Creator/VoxelAssetCreator.h"

#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterAssetEditorService.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBuildCommit.h"

void FAssetCreator::RegisterBuildSources()
{
	FAssetCreationPlan::SetPublicationFolderHidden(true);

	FAssetCreationSource Voxel;
	Voxel.GetId = [](const UObject& Source) { return CastChecked<UVoxelAsset>(&Source)->Data.Id; };
	Voxel.GetBuild = [](const UObject& Source) -> const FVoxelAssetBuild& { return CastChecked<UVoxelAsset>(&Source)->LastBuild; };
	Voxel.Validate = &FVoxelAssetCreator::ValidateBuildSource;
	Voxel.ResolveRoot = [](const UObject& Source, const FString& Root) { return CastChecked<UVoxelAsset>(&Source)->ResolvePublicationRoot(Root); };
	Voxel.IsPartProduct = [](const UObject& Source, const FVoxelAssetProduct& Product)
	{
		return Product.Kind == TEXT("PartMesh") && CastChecked<UVoxelAsset>(&Source)->Data.Parts.ContainsByPredicate([&Product](const FVoxelAssetPart& Part)
		{
			return Part.Id == Product.Source;
		});
	};
	Voxel.CleanupBuildOutputs = [](UObject& Source, FString& Error) { return FVoxelAssetBuildCommit::CleanupBuildOutputs(*CastChecked<UVoxelAsset>(&Source), Error); };
	FAssetCreationPlan::RegisterSource(UVoxelAsset::StaticClass(), MoveTemp(Voxel));

	FAssetCreationSource Character;
	Character.GetId = [](const UObject& Source) { return CastChecked<UCharacterAsset>(&Source)->Id; };
	Character.GetBuild = [](const UObject& Source) -> const FVoxelAssetBuild& { return CastChecked<UCharacterAsset>(&Source)->LastBuild; };
	Character.Validate = &FCharacterAssetEditorService::ValidateSource;
	Character.ResolveRoot = [](const UObject& Source, const FString& Root) { return CastChecked<UCharacterAsset>(&Source)->ResolvePublicationRoot(Root); };
	Character.CleanupBuildOutputs = [](UObject& Source, FString& Error) { return FCharacterAssetEditorService::CleanupBuildOutputs(*CastChecked<UCharacterAsset>(&Source), Error); };
	FAssetCreationPlan::RegisterSource(UCharacterAsset::StaticClass(), MoveTemp(Character));

	FAssetCreationSource Object;
	Object.GetId = [](const UObject& Source) { return CastChecked<UObjectAsset>(&Source)->Id; };
	Object.GetBuild = [](const UObject& Source) -> const FVoxelAssetBuild& { return CastChecked<UObjectAsset>(&Source)->LastBuild; };
	Object.Validate = &FObjectAssetEditorService::ValidateSource;
	Object.ResolveRoot = [](const UObject& Source, const FString& Root) { return CastChecked<UObjectAsset>(&Source)->ResolvePublicationRoot(Root); };
	Object.CleanupBuildOutputs = [](UObject& Source, FString& Error) { return FObjectAssetEditorService::CleanupBuildOutputs(*CastChecked<UObjectAsset>(&Source), Error); };
	FAssetCreationPlan::RegisterSource(UObjectAsset::StaticClass(), MoveTemp(Object));

	FObjectAssetEditorService::RegisterPublicationTemplate();
}

void FAssetCreator::UnregisterBuildSources()
{
	FAssetCreationPlan::SetPublicationFolderHidden(false);

	FAssetCreationPlan::Unregister(TEXT("Object"));
	FAssetCreationPlan::UnregisterSource(UObjectAsset::StaticClass());
	FAssetCreationPlan::UnregisterSource(UCharacterAsset::StaticClass());
	FAssetCreationPlan::UnregisterSource(UVoxelAsset::StaticClass());
}
