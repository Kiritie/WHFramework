#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "UObject/UnrealType.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Misc/PackageName.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetPublication.h"
#include "Voxel/Authoring/VoxelWorldModelBuilder.h"
#include "Voxel/VoxelEditorAssetIO.h"
#include "Voxel/Voxels/Data/VoxelData.h"

namespace AssetCreatorAdapters
{
	TMap<UClass*, FAssetCreator::FAdapter> Adapters;
	TMap<UClass*, FAssetCreator::FAdapter> TargetAdapters;
}

bool FAssetCreator::RegisterAdapter(UClass* InSourceClass, FAdapter InAdapter)
{
	if (!IsInGameThread() || !InSourceClass || !InSourceClass->IsChildOf(UVoxelAsset::StaticClass()) || !InAdapter || AssetCreatorAdapters::Adapters.Contains(InSourceClass)) return false;
	AssetCreatorAdapters::Adapters.Add(InSourceClass, MoveTemp(InAdapter));
	return true;
}

void FAssetCreator::UnregisterAdapter(UClass* InSourceClass)
{
	check(IsInGameThread());
	AssetCreatorAdapters::Adapters.Remove(InSourceClass);
}

bool FAssetCreator::RegisterTargetAdapter(UClass* InTargetClass, FAdapter InAdapter)
{
	if (!IsInGameThread() || !InTargetClass || !InAdapter || AssetCreatorAdapters::TargetAdapters.Contains(InTargetClass)) return false;
	AssetCreatorAdapters::TargetAdapters.Add(InTargetClass, MoveTemp(InAdapter));
	return true;
}

void FAssetCreator::UnregisterTargetAdapter(UClass* InTargetClass)
{
	check(IsInGameThread());
	AssetCreatorAdapters::TargetAdapters.Remove(InTargetClass);
}

TArray<UClass*> FAssetCreator::GetPublicationAssetClasses()
{
	check(IsInGameThread());
	TArray<UClass*> Classes = { UVoxelAssetPublication::StaticClass() };
	for (const TPair<UClass*, FAdapter>& Adapter : AssetCreatorAdapters::TargetAdapters)
	{
		Classes.AddUnique(Adapter.Key);
	}
	return Classes;
}

bool FAssetCreator::Publish(UVoxelAsset& InSource, FString& OutReport)
{
	if (!IsInGameThread())
	{
		OutReport = TEXT("Publish from the editor game thread.");
		return false;
	}
	for (UClass* Class = InSource.GetClass(); Class && Class->IsChildOf(UVoxelAsset::StaticClass()); Class = Class->GetSuperClass())
	{
		if (FAdapter* Adapter = AssetCreatorAdapters::Adapters.Find(Class)) return (*Adapter)(InSource, OutReport);
	}
	UClass* TargetClass = InSource.GenericPublication.TargetAsset ? InSource.GenericPublication.TargetAsset->GetClass() : InSource.GenericPublication.AssetClass.Get();
	if (!TargetClass || TargetClass->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
	{
		OutReport = TEXT("Choose a concrete publication target class.");
		return false;
	}
	if (UObject* Bound = InSource.GenericPublication.TargetAsset.Get())
	{
		if (!Bound->IsAsset() || Bound->GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(Bound->GetOutermost()->GetName()) || !InSource.IsPublicationPath(Bound->GetOutermost()->GetName()))
		{
			OutReport = TEXT("The bound publication target must be saved and belong to the source content mount outside external assets.");
			return false;
		}
	}
	for (UClass* Class = TargetClass; Class; Class = Class->GetSuperClass())
	{
		if (FAdapter* Adapter = AssetCreatorAdapters::TargetAdapters.Find(Class))
		{
			if (!ValidateSource(InSource, OutReport)) return false;
			return (*Adapter)(InSource, OutReport);
		}
	}
	if (TargetClass == UStaticMesh::StaticClass())
	{
		OutReport = TEXT("Meshes are build products. Choose a publication definition or a supported business asset instead.");
		return false;
	}
	if (TargetClass == USkeletalMesh::StaticClass() || TargetClass == USkeleton::StaticClass() || TargetClass == UAnimSequence::StaticClass())
	{
		OutReport = TEXT("Meshes, skeletons and animations are build products. Choose a publication definition or a supported business asset instead.");
		return false;
	}
	if (!TargetClass->IsChildOf(UVoxelAssetPublication::StaticClass()))
	{
		OutReport = TEXT("Choose a publication target class supported by a registered adapter.");
		return false;
	}
	return PublishGeneric(InSource, OutReport);
}

FString FAssetCreator::GetAssetName(const UVoxelAsset& InSource)
{
	return InSource.GetPublicationName(InSource.GenericPublication.AssetName);
}

FString FAssetCreator::GetTargetPackage(const UVoxelAsset& InSource)
{
	return GetTargetPackage(InSource, InSource.GenericPublication);
}

FString FAssetCreator::GetTargetPackage(const UVoxelAsset& InSource, const FVoxelAssetPublicationSettings& InSettings)
{
	const FString Root = InSource.ResolvePublicationRoot(GetDefault<UVoxelAssetPublicationDefaults>()->DataAssetRoot.Path);
	const FString& RelativePath = InSettings.RelativePath;
	if (Root.IsEmpty() || RelativePath.StartsWith(TEXT("/")) || RelativePath.Contains(TEXT("\\")) || RelativePath.Contains(TEXT(".."))) return FString();
	const FString Directory = RelativePath.IsEmpty() ? Root : Root / RelativePath;
	const FString Name = InSource.GetPublicationName(InSettings.AssetName);
	const FString Package = Directory / (TEXT("DA_") + Name);
	return InSource.IsPublicationPath(Package) ? Package : FString();
}

bool FAssetCreator::ValidateSource(const UVoxelAsset& InSource, FString& OutReport)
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

bool FAssetCreator::ValidateVoxelSource(UObject& InSource, FAssetCreationSourceState& OutState, FString& OutReport)
{
	UVoxelAsset* Source = Cast<UVoxelAsset>(&InSource);
	if (!Source || !ValidateSource(*Source, OutReport)) return false;
	OutState.Revision = Source->Revision;
	OutState.Hash = Source->LastBuild.SourceHash;
	OutState.Build = Source->LastBuild.Id;
	return true;
}

void FAssetCreator::RegisterVoxelTemplate()
{
	FAssetCreationTemplate Template;
	Template.Name = TEXT("Generic");
	Template.Root = GetDefault<UVoxelAssetPublicationDefaults>()->DataAssetRoot.Path;
	Template.DefinitionClass = UVoxelAssetPublication::StaticClass();
	Template.SourceClass = UVoxelAsset::StaticClass();
	Template.bUsesBuild = true;
	Template.ValidateSource = &FAssetCreator::ValidateVoxelSource;
	Template.Fields = {TEXT("SourceId"), TEXT("BuildId"), TEXT("Products")};
	FAssetCreationPlan::Register(MoveTemp(Template));

	FAssetCreationTemplate Voxel;
	Voxel.Name = TEXT("Voxel");
	Voxel.Root = GetDefault<UVoxelAssetPublicationDefaults>()->DataAssetRoot.Path;
	Voxel.DefinitionClass = UVoxelData::StaticClass();
	Voxel.SourceClass = UVoxelAsset::StaticClass();
	Voxel.bUsesBuild = true;
	Voxel.ValidateSource = &FAssetCreator::ValidateVoxelSource;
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
	Voxel.ApplyGeneratedFields = [](UObject& Source, UObject& Target, FString& Error)
	{
		UVoxelAsset* VoxelSource = Cast<UVoxelAsset>(&Source);
		UVoxelData* Definition = Cast<UVoxelData>(&Target);
		if (!VoxelSource || !Definition) return false;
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
	RegisterTargetAdapter(UVoxelData::StaticClass(), [](UVoxelAsset& Source, FString& Report)
	{
		FAssetCreationRequest Request;
		Request.Template = TEXT("Voxel");
		Request.Name = GetAssetName(Source);
		Request.RelativePath = Source.GenericPublication.RelativePath;
		Request.Source = FSoftObjectPath(&Source);
		Request.Target = FSoftObjectPath(Source.GenericPublication.TargetAsset.Get());
		Request.Build = Source.LastBuild.Id;
		FAssetCreationPlan Plan;
		return FAssetCreationPlan::Preview(Request, Plan, Report) && Plan.Execute(Report);
	});
}

FAssetCreationRequest FAssetCreator::RequestForVoxel(const UVoxelAsset& InSource)
{
	FAssetCreationRequest Request;
	Request.Template = TEXT("Generic");
	Request.Name = GetAssetName(InSource);
	Request.RelativePath = InSource.GenericPublication.RelativePath;
	Request.Source = FSoftObjectPath(&InSource);
	Request.Target = FSoftObjectPath(InSource.GenericPublication.TargetAsset.Get());
	Request.Build = InSource.LastBuild.Id;
	TStrongObjectPtr<UVoxelAssetPublication> Draft(NewObject<UVoxelAssetPublication>());
	Draft->SourceId = InSource.Data.Id;
	Draft->BuildId = Request.Build;
	for (const FVoxelAssetProduct& Entry : InSource.LastBuild.Products)
	{
		FVoxelPublishedProduct& Product = Draft->Products.AddDefaulted_GetRef();
		Product.Source = Entry.Source;
		Product.Kind = Entry.Kind;
		Product.Asset = Entry.Asset.TryLoad();
	}
	for (FName Name : {FName(TEXT("SourceId")), FName(TEXT("BuildId")), FName(TEXT("Products"))})
	{
		const FProperty* Field = FindFProperty<FProperty>(Draft->GetClass(), Name);
		Field->ExportText_InContainer(0, Request.Fields.Add(Name), Draft.Get(), nullptr, Draft.Get(), PPF_None);
	}
	return Request;
}

bool FAssetCreator::PublishGeneric(UVoxelAsset& InSource, FString& OutReport)
{
	FAssetCreationPlan Plan;
	return FAssetCreationPlan::Preview(RequestForVoxel(InSource), Plan, OutReport) && Plan.Execute(OutReport);
}
