#include "Asset/Creator/VoxelAssetCreator.h"

#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Publication/AssetPublication.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelWorldModelBuilder.h"
#include "Voxel/Voxels/Data/VoxelData.h"

bool FVoxelAssetCreator::ValidateSource(const UVoxelAsset& InSource, FString& OutReport)
{
	OutReport.Reset();
	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		OutReport = TEXT("Publish from the editor with PIE stopped.");
		return false;
	}
	if (InSource.GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(InSource.GetOutermost()->GetName()))
	{
		OutReport = TEXT("Save the source and its build manifest before publishing.");
		return false;
	}
	if (!FVoxelAssetEditing::ValidateManagedPaths(InSource, OutReport) || !FVoxelAssetEditing::ValidateUniqueIdentity(InSource, OutReport)) return false;
	const FVoxelAssetBuild& Build = InSource.LastBuild;
	if (Build.SourceHash != FVoxelAssetBaker::SourceFingerprint(InSource) || !FVoxelAssetBaker::ValidateProducts(Build, OutReport, &InSource))
	{
		if (OutReport.IsEmpty()) OutReport = TEXT("Build and save the current source before publishing.");
		return false;
	}
	return true;
}

bool FVoxelAssetCreator::ValidateBuildSource(UObject& InSource, FAssetCreationSourceState& OutState, FString& OutReport)
{
	UVoxelAsset* Source = Cast<UVoxelAsset>(&InSource);
	if (!Source || !ValidateSource(*Source, OutReport)) return false;
	OutState.Revision = Source->Revision;
	OutState.Hash = Source->LastBuild.SourceHash;
	OutState.Build = Source->LastBuild.Id;
	return true;
}

void FVoxelAssetCreator::RegisterTemplates()
{
	FAssetCreationTemplate Template;
	Template.Name = TEXT("Generic");
	Template.Root = GetDefault<UAssetPublicationSettings>()->DataAssetRoot.Path;
	Template.DefinitionClass = UAssetPublication::StaticClass();
	Template.SourceClass = UVoxelAsset::StaticClass();
	Template.bUsesBuild = true;
	Template.ValidateSource = &FVoxelAssetCreator::ValidateBuildSource;
	Template.GeneratedFields = {TEXT("SourceId"), TEXT("BuildId"), TEXT("Products")};
	Template.NormalizeRequest = [](FAssetCreationRequest& Request, FString& Error)
	{
		if (Request.Source.IsNull())
		{
			Error = TEXT("Choose a voxel asset with a saved build.");
			return false;
		}
		// Receipts from earlier versions supplied generated data as explicit fields.
		Request.Fields.Remove(TEXT("SourceId"));
		Request.Fields.Remove(TEXT("BuildId"));
		Request.Fields.Remove(TEXT("Products"));
		return true;
	};
	Template.ApplyGeneratedFields = [](UObject& Source, const FAssetCreationRequest& Request, UObject& Target, FString& Error)
	{
		const UVoxelAsset& Voxel = *CastChecked<UVoxelAsset>(&Source);
		if (!Request.Target.IsNull() && !Voxel.IsPublicationPath(Request.Target.GetLongPackageName()))
		{
			Error = TEXT("The publication target must belong to the voxel source content mount outside external assets.");
			return false;
		}
		UAssetPublication& Definition = *CastChecked<UAssetPublication>(&Target);
		Definition.SourceId = Voxel.Data.Id;
		Definition.BuildId = Voxel.LastBuild.Id;
		Definition.Products.Reset();
		for (const FVoxelAssetProduct& Entry : Voxel.LastBuild.Products)
		{
			UObject* Asset = Entry.Asset.TryLoad();
			if (!Asset)
			{
				Error = TEXT("Could not load voxel build product: ") + Entry.Asset.ToString();
				return false;
			}
			FAssetPublicationProduct& Product = Definition.Products.AddDefaulted_GetRef();
			Product.Source = Entry.Source;
			Product.Kind = Entry.Kind;
			Product.Asset = Asset;
		}
		return true;
	};
	FAssetCreationPlan::Register(MoveTemp(Template));

	FAssetCreationTemplate Voxel;
	Voxel.Name = TEXT("Voxel");
	Voxel.Root = GetDefault<UAssetPublicationSettings>()->DataAssetRoot.Path;
	Voxel.DefinitionClass = UVoxelData::StaticClass();
	Voxel.SourceClass = UVoxelAsset::StaticClass();
	Voxel.bUsesBuild = true;
	Voxel.ValidateSource = &FVoxelAssetCreator::ValidateBuildSource;
	Voxel.Fields = {TEXT("Name"), TEXT("Detail"), TEXT("Icon"), TEXT("Rarity"), TEXT("MaxCount"),
		TEXT("BlockName"), TEXT("RenderGroup"), TEXT("bSolid"), TEXT("bOccludes"),
		TEXT("bReplaceable"), TEXT("bRequiresFloorSupport"), TEXT("bBreakable"), TEXT("BreakMilliseconds"), TEXT("DropAssetID"), TEXT("DropCount"),
		TEXT("ModelOffsetCm")};
	Voxel.ProductSlots.Add(TEXT("Icon"), {TEXT("Icon")});
	Voxel.Validate = [](UObject& Target, FString& Error)
	{
		const UVoxelData* Definition = Cast<UVoxelData>(&Target);
		return Definition && Definition->ValidateDefinition(false, Error);
	};
	Voxel.GeneratedFields = {
		TEXT("Shape"),
		TEXT("FaceMaterials"),
		TEXT("BakedModel"),
		TEXT("WorldRenderMesh"),
		TEXT("BakedModelBuildId"),
		TEXT("SourceVoxelAsset")};
	Voxel.ApplyGeneratedFields = [](UObject& Source, const FAssetCreationRequest& Request, UObject& Target, FString& Error)
	{
		UVoxelAsset* VoxelSource = Cast<UVoxelAsset>(&Source);
		UVoxelData* Definition = Cast<UVoxelData>(&Target);
		if (!VoxelSource || !Definition) return false;
		if (!Request.Target.IsNull() && !VoxelSource->IsPublicationPath(Request.Target.GetLongPackageName()))
		{
			Error = TEXT("The publication target must belong to the voxel source content mount outside external assets.");
			return false;
		}
		const FVoxelAssetBuild& Build = VoxelSource->LastBuild;
		const FGuid SourceId = VoxelSource->Data.Id;
		// The voxel world shows the full assembly, including parts authored as separate meshes.
		const FVoxelAssetProduct* Product = Build.FindProduct(SourceId, TEXT("CombinedStaticMesh"));
		if (!Product) Product = Build.FindProduct(SourceId, TEXT("StaticMesh"));
		UStaticMesh* WorldMesh = Product ? Cast<UStaticMesh>(Product->Asset.TryLoad()) : nullptr;
		if (!WorldMesh)
		{
			Error = TEXT("Voxel model LOD publication requires a saved static mesh Build product.");
			return false;
		}
		TArray<FVoxelBakedModelSection> Model;
		if (!FVoxelWorldModelBuilder::Build(*VoxelSource, Model, Error)) return false;
		Definition->Shape = EVoxelShapeKind::Custom;
		Definition->FaceMaterials = FVoxelFaceMaterialSet();
		Definition->BakedModel = MoveTemp(Model);
		Definition->WorldRenderMesh = WorldMesh;
		Definition->BakedModelBuildId = Build.Id;
		Definition->SourceVoxelAsset = VoxelSource;
		return true;
	};
	FAssetCreationPlan::Register(MoveTemp(Voxel));
}

void FVoxelAssetCreator::UnregisterTemplates()
{
	FAssetCreationPlan::Unregister(TEXT("Voxel"));
	FAssetCreationPlan::Unregister(TEXT("Generic"));
}
